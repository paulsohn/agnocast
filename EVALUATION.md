# Pilot 5 evaluation and review guide

To try the middleware, start with the [tutorial](TUTORIAL.md).
To check the results without ROS or a driver, run the [offline analysis](qualification/performance/README.md).
Full performance replay requires external Autoware builds and sensor data.
The performance and endurance checks ended at `32fea6e1ed4035b0188917877916ed7f7680f1b6`.
The public branch reorganizes tests and documentation. See the
[source mapping](qualification/performance/README.md#provenance) for the corresponding commits.

## Performance assessment

**Pilot 5 is most promising when large messages cross process boundaries
on one host.** In the [broad comparison](qualification/performance/LATENCY.md#payload-delivery),
Pilot 5 with the standalone Callback Isolated Executor (CIE) had lower median
and p95 delivery latency than Cyclone DDS, Zenoh and Zenoh SHM in all 16
one-hop payload configurations. The result held when including producer
preparation. These configurations include different rates and two Image
view variants. They are not 16 independent applications.

**We missed our engineering goal of staying within 1.20× the Original
(coupled) Agnocast client on both percentiles.** Only one of 16 configurations
met it for delivery. Three met it for total time including preparation.

| Pilot 5 delivery time divided by | Median ratio | p95 ratio |
|---|---:|---:|
| Original Agnocast client | 1.35× | 1.32× |
| Cyclone DDS | 0.32× | 0.36× |
| Zenoh | 0.34× | 0.34× |
| Zenoh SHM | 0.33× | 0.35× |

For each percentile, we first took the median of six same-round ratios
per configuration, then the median across the 16 configurations. Lower
favors Pilot 5. Against the original client, individual delivery ratios
ranged from 1.09× to 3.58× for the median and 1.10× to 3.62× for p95.
The largest gaps came from the 4 MiB Image CPU path. The
[shared view](#what-does-the-shared-image-view-change) reduced that cost.

**Check the complete graph before choosing a deployment.**

- In the [three-LiDAR composition study](qualification/performance/pipeline/README.md#complete-groups-first-readable-bytes),
  Pilot 5 views beat all three network middleware configurations on steady
  median and p95 with separate processes or just the processing nodes
  composed. With all endpoints together, Zenoh using rclcpp intra-process
  communication took 1.52 / 1.73 ms versus 1.70 / 2.42 ms for Pilot 5 views.
  Try intra-process communication first if all components can share a process.
- The [broader synchronization tests](qualification/performance/LATENCY.md#three-lidar-synchronization)
  also show cases where Zenoh SHM was faster. In fine-grid road replay,
  tracker p95 was essentially tied with Zenoh SHM. In a separate
  [mixed cloud test](qualification/performance/LATENCY.md#cloud-with-cie),
  the 10 Hz recorder's p95 time to readable data reached 8.22× the original
  client's time, before the private copy or disk write.

These results describe one laptop and the tested executors and ownership
choices. The full comparison predates the [final client fixes](#what-changed-in-the-final-build).
It cannot establish how much of the gap came from the Agnocast 3.0.0
transition. It establishes no guarantee of fault isolation, real-time behavior
or performance on other machines.

## What passed on one laptop

### Fresh installation rehearsal

Both setups cloned [f1fddc3](https://github.com/paulsohn/agnocast/commit/f1fddc32989aa371e344e711045ab23a838a6d6d)
from GitHub. Each installed ROS 2 Lyrical from apt on Ubuntu 26.04.1
amd64, passed `rosdep check`, built the 14-package Release overlay with
Clang 21 and built the hook with Rust 1.93.1. The two hook binaries
matched byte for byte. Neither build mounted an existing ROS installation.

| Setup | Kernel and driver | Result |
|---|---|---|
| QEMU/KVM with a fresh Ubuntu cloud image | Guest `7.0.0-48-generic`. Built and loaded the pilot module inside the guest. | Passed, including unload and Cyclone DDS delivery after reboot with the driver absent. |
| Docker Engine with `ubuntu:26.04` | Ubuntu 24.04 host, `7.0.0-44-generic`. Used the already loaded pilot module via `--device=/dev/agnocast`. | Passed with one container, a private IPC namespace and 512 MiB of shared memory. |

Both drivers reported `EC5AE9753A89A370697274E` and passed the strict
deferred-history check. In each setup, the unprivileged listener received
messages and answered the parameter request. MCAP readback decoded nine
consecutive local messages and eight from the Cyclone DDS export. These
counts depend on the recording windows. The import delivered five of five
messages. The same two example binaries then exchanged messages with
Cyclone DDS selected and the hook unset.

The peer used stock Lyrical in the same VM or container. These checks
cover installation and loopback functionality. They do not measure
performance, test separate containers or qualify a physical network.

### Prebuilt heap hooks

The [tutorial](TUTORIAL.md#option-b--use-the-ubuntu-2604-package) uses
the Resolute amd64 package `agnocast-heaphook-v3.0.0` version `3.0.0-1`.
We verified the package against the signed PPA index and installed it in
a clean Ubuntu 26.04 container. The extracted library matched the installed
one and passed the strict runtime check, String delivery and a parameter
request in a Lyrical guest.

<details>
<summary>Reproduce the original benchmark and eight-hour run with the Noble hook</summary>

The original measurements used the Ubuntu 24.04 package. Its internal
`jazzy` directory comes from the [packaging rules](agnocast_heaphook/debian/rules).
The ROS environment remained Lyrical. No Jazzy installation is needed.
Use this block in place of the tutorial's hook selection in a fresh
checkout after building the overlay. Stop if either checksum fails.

```bash
curl -fL https://ppa.launchpadcontent.net/t4-system-software/agnocast/ubuntu/pool/main/a/agnocast-heaphook-v3.0.0/agnocast-heaphook-v3.0.0_3.0.0-1~bpo24.04.1~ppa1_amd64.deb -o build/hook.deb
echo 'cc563b2096295ad47cbba0af1e911ca69563475d6ab3a0801ea6ee51b64020c2  build/hook.deb' | sha256sum -c
dpkg-deb -x build/hook.deb build/hook
echo '2f3238e076266a3e498373fbf8ad1fcea10fd03c49fb31c27d20c3a32bc343e8  build/hook/opt/ros/jazzy/lib/libagnocast_heaphook.so' | sha256sum -c
install -m 0755 build/hook/opt/ros/jazzy/lib/libagnocast_heaphook.so build/libagnocast_heaphook.so
```

</details>

### Earlier qualification

- The [reliability checks](qualification/reliability/README.md) cover
  endpoint churn, peer recovery, deferred release and gateway behavior.
  During client integration the selected Cyclone DDS and Zenoh suites
  each passed 619 tests, skipped seven and had no failures.
- The [eight-hour guest run](qualification/endurance/soak-32fea6e.json) delivered
  572,435 of 572,435 messages on its continuous test stream. It completed
  480 loopback gateway rounds, 960 forced peer exits and 270,495 churn
  iterations. Intermittent recording windows yielded 70,607 samples on
  readback. Agnocast client examples also ran in the guest. No physical
  second host participated.

The [endurance guide](qualification/endurance/README.md) describes the
rehearsal and long run. The full suite requires the qualification build
with tests and the Agnocast client. The tutorial uses a smaller overlay.

## Where performance varied

[Compare every stack against the Original Agnocast client](qualification/performance/LATENCY.md)
for median and p95 latency by payload, pipeline and process layout.
In those tables **1.20×** means the selected stack took 20% longer than the original client.

The [broad comparison](qualification/performance/results/rounds-06d80e6.csv) predates the
last two rclcpp lifetime fixes. It used six rounds on one laptop. The
**Original (coupled) Agnocast client** uses the upstream 3.0.0 client
implementation. The **Split Agnocast client** uses the extracted transport.
Both used the extended pilot driver. These measurements cannot isolate the
effect of replacing the stock driver.

### What does the shared Image view change?

For a 4 MiB Image at 50 Hz, the following times are the median of six
per-run delivery medians, from just before publication to readable data.
Producer preparation and any later copy into private storage are excluded.

| Configuration | Delivery p50 |
|---|---:|
| Original Agnocast client | 79 µs |
| Split Agnocast client | 80 µs |
| Pilot 5 with an explicit shared view | 108 µs |
| Pilot 5 without the shared view | 268 µs |
| Zenoh SHM | 986 µs |

The two Pilot 5 runs used the standalone Callback Isolated Executor (CIE).
The faster path requires the subscriber to [request and check the shared view](TUTORIAL.md#optional-read-only-access-to-shared-buffer-fields).
The other path is a benchmark control. Neither time predicts the performance
of the tutorial’s String example or an arbitrary unmodified graph.

### How do the same-round comparisons differ?

Each value below is the median of six ratios computed **within each round**.
Values below one favor Pilot 5. Dividing the rounded times above gives a
different statistic.

| Pilot 5 time divided by the comparison time | Original Agnocast client | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
|---|---:|---:|---:|---:|---:|
| 4 MiB Image, shared view, 50 Hz delivery p50 | 1.35 | 1.37 | 0.041 | 0.051 | 0.112 |
| Path, 512 poses, 50 Hz delivery p50 | 1.09 | 1.41 | 0.216 | 0.280 | 0.290 |
| Fine-grid road replay, tracker p95 | 0.983 | 0.987 | 0.868 | 0.980 | 0.999 |

See the [payload definitions](qualification/performance/payload/README.md)
for the matching rows. The road result includes downstream computation.
The one-hop gains did not predict the tracker tail. The pilot and Zenoh SHM
were essentially tied at the end of that pipeline.

### What changed in the final build?

The [final paired check](qualification/performance/results/comparison-32fea6e.csv) compares
the earlier and final Pilot 5 builds. It does not repeat the entire matrix.
The new/old median paired ratio for three-LiDAR full readable p95 was
1.021, slower in all six pairs. The 50 Hz Path delivery p50 ratio was
1.122, ranging from 0.765 to 2.085. See the [individual pairs](qualification/performance/results/pairs-32fea6e.csv).
A [separate Path-only run](qualification/performance/results/path-only.csv)
found the new median slower in four of twelve pairs. Keep this separate
from the mixed workload. The [three-LiDAR composition study](qualification/performance/pipeline/README.md#complete-groups-first-readable-bytes)
compares process layouts with rclcpp intra-process communication enabled
and disabled. Putting all endpoints in one process changed the ranking.
We cannot claim consistent parity with the Agnocast clients or real-time bounds.

## Questions for reviewers

1. **Application migration.** Can you run an existing graph and switch
   back to its usual RMW? Which loan, copy or QoS behavior surprised you?
2. **Ownership.** Follow a held sample through [take](src/rmw_agnocast/src/sample_queue.cpp),
   [callback release](src/rclcpp/include/rclcpp/subscription.hpp) and
   [writer retirement](src/rmw_agnocast/src/endpoints.cpp). Try destroying
   the publisher or subscription first. Check that retained bytes remain
   intact and that resources return after the final owner releases them.
3. **Transport boundary.** Can the Agnocast client and RMW share this
   transport cleanly? [Compare the sources with upstream](qualification/upstream/README.md)
   to review the driver and transport independently of the ROS client patches. See the [design tradeoffs](ARCHITECTURE.md).
4. **Independent measurements.** Try an application with different
   allocation patterns, fanout or CPU placement. Report missed deliveries
   and tails alongside medians. For gateway testing, start with one explicit
   export and record the remote topic with the configured network RMW.

No evidence here establishes GPU completion after process loss, physical
multi-host operation, production readiness or vehicle safety.
