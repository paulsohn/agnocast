# Experimental iceoryx2 transport for rmw_agnocast

Can two ROS processes share Agnocast messages without installing a custom
kernel module? This branch tests that idea on top of Pilot 6. The experimental
build keeps the Agnocast heap hook and maps each writer’s pool at the same
address in readers. It uses iceoryx2 connections to send descriptors and
track returns. The ROS middleware identifier remains `rmw_agnocast`.

Start with the [experimental setup](experiments/kmod-free-transport/README.md#reproduce-the-integration-checks)
and [limitations](experiments/kmod-free-transport/README.md#limits).
Use isolated Linux processes with private IPC and network namespaces.
Selecting the adapter requires a build with `AGNOCAST_IOX_ARCHIVE`.
The default build and the Pilot 6 tutorial below still use the kernel driver.

**[Focused comparison](experiments/kmod-free-transport/application/replay/README.md).**
Across four blocks on one laptop, complete three-LiDAR sets at 10 and 20 Hz
took 0.56–0.59× the kernel-backed median and 0.69–0.73× its p95.
With a slow consumer the gain disappeared. On two road replays, tracker
p95 changed by about 1% and the first cloud took 6–7 ms longer.
The adapter passed a separate 15-minute local endurance test.
Pilot 6’s eight-hour check covers only the kernel-backed build.

---

## Pilot 6 with the kernel driver

A perception pipeline can pass a multi-megabyte image through several processes on one computer. Copying the pixels at every step costs time and memory bandwidth. Even placing a C++ message in shared memory can leave its variable-length data in memory only the publisher can read.

[Agnocast](https://github.com/autowarefoundation/agnocast) is an Autoware Foundation project that lets processes on one Linux host share ROS messages, including dynamically allocated data. The [Agnocast design paper](https://arxiv.org/abs/2506.16882) explains how shared allocation and lifetime tracking let multiple readers use the same data.

This project makes Agnocast 3.0.0 available through ROS 2’s middleware interface (RMW). This is Pilot 6. You can build ordinary C++ nodes against the supplied ROS overlay, keep your executor and select `rmw_agnocast` at launch. The pilot also includes a refactored Agnocast C++ client using the same transport. Neither client depends on the other.

**What changes for your application?** Local communication uses shared memory by default. Ordinary subscriptions still receive private data. To read shared image bytes directly, opt into the Agnocast Buffer view and keep the data read-only. Other eligible C++ messages can use ROS loans. Both paths can still copy.

**What changes for deployment?** You need the pilot kernel driver, a preloaded allocation library and patched ROS client libraries. Start in a disposable Ubuntu 26.04 VM. Docker also requires the driver on its host. Communication with Cyclone DDS or Zenoh needs a topic gateway.

**This is an independent, AI-authored research pilot for evaluation on isolated test systems.** It has not undergone a full human design review or
safety qualification. It is unaffiliated with the upstream ROS and Autoware
projects. The branch starts at AWF Agnocast 3.0.0. The first two merges
import the pinned Lyrical repositories with their histories.

**Performance and readiness.** On one laptop, all five optimized three-LiDAR
comparisons were within 1.20× of the split Agnocast client at both median
and p95. Individual deliveries varied with the executor, message ownership
and receiver wait policy. For example, separate-process PointCloud2 delivery
to one reader at 10 Hz with standalone Callback Isolated Executor (CIE) took 1.52× the Original Agnocast median
and 1.90× its p95. Read the [evaluation](EVALUATION.md) for the matched
controls and [installation rehearsal](EVALUATION.md#fresh-installation-rehearsal).
The kernel-backed build passed an [eight-hour endurance test](EVALUATION.md#eight-hour-endurance-test)
in a single VM, including peer crashes and restarts.

**Executor choice.** Keep your existing executor for initial migration.
Standalone CIE is the primary performance
reference. Pilot 6 can reduce handoffs during a blocking wait and also
uses short timed waits during recent traffic. The latter costs extra
wakeups. See [how reception and waiting differ](ARCHITECTURE.md#who-receives-the-sample).

## Where to start

| Goal | First step |
|---|---|
| Decide whether the pilot fits your project | [Reviewer FAQ and limitations](FAQ.md) |
| Understand how a message travels | [Follow a sample](ARCHITECTURE.md#follow-a-sample) from the publisher to the callback. |
| Compare latency with both Agnocast clients | [Median and p95 by workload, middleware and process layout](EVALUATION.md#fine-grid-results) |
| Inspect the benchmark implementation | [Reconstruct the application patches and launch files](qualification/benchmark/README.md). |
| Check the published results without installing ROS | [Run the offline Python check](qualification/performance/README.md) or read the [evaluation](EVALUATION.md). |
| Try an existing ROS project | [Run two nodes and a service call](TUTORIAL.md) and [switch back to Cyclone DDS](TUTORIAL.md#9-check-your-migration-and-roll-back). |
| Read shared image bytes | [Compare the Buffer view with CPU fallback](TUTORIAL.md#optional-read-only-access-to-shared-buffer-fields) in your application. |
| Review the changes to Agnocast or ROS | [Generate the upstream diffs](qualification/upstream/README.md) and [check that the two clients build independently](qualification/README.md#shared-transport). |

## Try it

For a fresh installation, start with [environment setup](TUTORIAL.md#1-choose-where-to-run-the-example).
To inspect the source first, clone the `rmw` branch.

```bash
git clone --single-branch --branch rmw https://github.com/paulsohn/agnocast.git "$HOME/rmw_agnocast"
cd "$HOME/rmw_agnocast"
git rev-parse HEAD
```

Follow the [migration tutorial](TUTORIAL.md) to run the included C++
talker, listener and service call. Use ROS 2 Lyrical on Ubuntu 26.04 (amd64) in a
[disposable VM](TUTORIAL.md#ubuntu-vm) or a
[Docker container](TUTORIAL.md#docker-engine-on-linux). The extended driver
runs in the VM kernel or on the Docker host. Build the heap hook and ROS
overlay where the nodes run.

1. Build the patched Lyrical overlay with colcon. Build your application
   against its headers. No Agnocast wrapper, special executor or Autoware checkout is required.
2. [Build the 3.0.0 heap hook or extract the pinned package](TUTORIAL.md#prepare-the-300-heap-hook).
   Build this branch's extended driver. Stock 3.0.0 lacks deferred history reclamation.
3. Select `RMW_IMPLEMENTATION=rmw_agnocast` and preload the hook in each
   local process. Run the [strict check](TUTORIAL.md#check-the-ros-process)
   before starting the graph.

Read the [ownership guide](ARCHITECTURE.md#application-contract-for-zero-copy-delivery)
before [enabling subscription loans](TUTORIAL.md#treat-loaned-messages-as-read-only-in-callbacks).
Treat borrowed data as read-only.

Nodes must share the device, IPC namespace, effective user, domain and
compatible message layouts. There is no implicit DDS fallback. An optional
[topic gateway](TUTORIAL.md#7-record-the-local-talker-from-a-cyclone-peer)
connects selected topics to Cyclone DDS or Zenoh. Services and actions
remain local. See the [API and QoS limits](TUTORIAL.md#8-decide-which-processes-to-migrate-together).

## Help evaluate the pilot

The [evaluation record](EVALUATION.md) explains the timing boundaries and outstanding checks.
The [qualification guide](qualification/README.md) explains how to repeat the guest checks.
Start by comparing the same application under its usual RMW and this
overlay. If your components can share a process, compare [composition with and without
rclcpp intra-process communication](EVALUATION.md#fine-grid-results). We especially welcome independent reproduction on
other machines, review of loan ownership and examples of unexpected copies.

Please include the commit, kernel, strict diagnostic output, process layout,
executor, QoS, payload size and a minimal reproducer. For timings, report
the rate, warmup, missing samples and timestamp boundaries. Distinguish
first readable access from completion of a private copy.

## Source layout and provenance

Use the [pilot tutorial](TUTORIAL.md) for installation. The inherited
`docs/` and `scripts/` describe the original Agnocast project. Package
maintainer fields preserve upstream attribution. Direct pilot feedback
to [this fork](CONTRIBUTING.md).

See the [repository license](LICENSE), the licenses in [rcl](vendor/rcl/LICENSE)
and [rclcpp](vendor/rclcpp/LICENSE), and individual source notices.
For example, the [kernel module entry point](agnocast_kmod/agnocast_main.c)
carries its own SPDX expression.

[Review the upstream differences](qualification/upstream/README.md) to generate the patches, see why each change exists and check what would happen without it.

| Location | Contents and source |
|---|---|
| `vendor/rcl/rcl` | [Lyrical 10.4.7](https://github.com/ros2/rcl/tree/ca4e21909c8898e73d529dad04145e7736ffbe90/rcl) with a [lifecycle extension](qualification/loans/README.md#publisher-shutdown) for returning outstanding publisher loans after context shutdown. |
| `vendor/rclcpp/rclcpp`, `rclcpp_action`, `rclcpp_lifecycle`, `rclcpp_components` | [Lyrical 32.0.8 branch snapshot](https://github.com/ros2/rclcpp/tree/53681ba39c7c0bd2f889108bad85793c0ab39828) with [client-side cache synchronization](qualification/reliability/concurrency/README.md), loan lifetime fixes and sequential wait changes. |
| `agnocast_heaphook/`, `agnocast_kmod/` | Host runtime sources from [AWF Agnocast 3.0.0](https://github.com/autowarefoundation/agnocast/tree/cf62796f7b4953001584307b28033b1d982bccff). The pilot driver adds subscriber slot reuse and publisher history reclamation. Both host components sit outside the colcon overlay. |
| `src/agnocast_transport` | Shared transport and heap hook entry point using 3.0.0 named pools and the ioctl header from agnocast_ioctl_wrapper. |
| `src/agnocast_ioctl_wrapper` | Shared ioctl definitions required by the transport. |
| `src/rosidl_storage_cpp` | Build-time support for generated storage inspection and relocation. |
| `src/agnocast_buffer` | Required by the RMW. C++ subscribers can opt into read-only shared Buffer views. |
| `src/rmw_agnocast` | ROS 2 middleware implementation. |
| `src/rmw_agnocast_gateway`, `src/rmw_agnocast_discovery_msgs` | Optional gateway, network configurations and discovery interfaces. |
| `examples/` | Member-function talker and listener from [ros2/examples](https://github.com/ros2/examples/tree/cc721964a79192e46db0111c0ba9f6a831fc9395/rclcpp/topics). Each example builds one executable. |

To review the transport extraction before the driver changes, inspect
`git show 8d2612c66`. Use `git log --first-parent --reverse cf62796f..HEAD`
for the review sequence. The full ROS histories are accessible through
the second parent of each import. The overlay selects five packages.
The other three rcl repository packages carry COLCON_IGNORE markers
so that colcon uses the installed Lyrical versions.

### Which packages can I omit?

The [tutorial](TUTORIAL.md) builds ten local ROS 2 overlay
packages from `src/` and `vendor/`, two gateway packages and two examples.
Keep the patched ROS client overlay, the transport and its ioctl definitions,
`agnocast_buffer`, `rosidl_storage_cpp` and `rmw_agnocast`. The kernel needs the extended driver. Each local ROS process needs the heap hook.

You can omit all eleven packages below when building only the RMW and its
optional gateway. They support the separate Agnocast client and its tests.

| Purpose | Packages |
|---|---|
| Agnocast client, executors, bridge and components | `agnocastlib`, `agnocast_components` |
| Callback Isolated Executor (CIE) configuration | `agnocast_cie_config_msgs`, `agnocast_cie_thread_configurator` |
| Agnocast CLI and discovery | `ros2agnocast`, `ros2agnocast_discovery_agent`, `ros2agnocast_discovery_msgs` |
| Agnocast examples and tests | `agnocast_sample_application`, `agnocast_sample_interfaces`, `agnocast_e2e_test` |
| Distribution metapackage | `agnocast` |

Keep `agnocast_transport` even when omitting `agnocastlib`. The transport
provides the `libagnocast.so` required by the heap hook. Local graph queries
use the RMW registry. The gateway uses `rmw_agnocast_discovery_msgs` for
cross-island discovery.
