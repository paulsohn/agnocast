# Pilot 6 evaluation

On this laptop, five optimized three-LiDAR workloads took **1.01–1.07×
native median and 1.02–1.17× native p95** from input preparation to a
readable combined cloud. That result depends on the application using
publisher loans and shared views. Individual messages and multiple readers
show a wider range. The kernel-backed build passed the [eight-hour endurance test](#eight-hour-endurance-test).

[All measurements by stack](qualification/performance/combined.csv) ·
[Paired native ratios](qualification/performance/updated/pilot6-native-latency.csv) ·
[Methods and limitations](qualification/performance/updated/README.md)

Each pair below gives median / p95. A ratio divides Pilot 6 latency by
the corresponding Agnocast latency in the same run. Lower is faster.
The 1.20× reference is an engineering target. These measurements come
from one Linux laptop running ROS 2 Lyrical.

## Interpreting executor results

Standalone CIE is our primary performance reference for Pilot 6. It uses
ordinary ROS wait sets. A waiting thread can help receive an eligible
message, and Pilot 6 also shortens internal waits during recent traffic.
The [two mechanisms](ARCHITECTURE.md#who-receives-the-sample) serve different
purposes. The first can avoid a thread handoff. The second trades wakeups
for latency. The adaptive native comparisons change the native wait policy
while keeping Pilot 6 fixed. They do not isolate the cost of the RMW interface
or establish a power benefit. The tables include EventsCBGExecutor where
measured. Experimental executor modifications are excluded.

## Fine-grid results

The [Autoware workload](qualification/benchmark/README.md) uses Universe
0.53.2 with Lyrical and correctness fixes. Three LiDAR streams pass through
crop filters and a synchronizer. The table ends when the combined cloud
is readable, before downstream tracking. Each value is in milliseconds.
Fresh starts include startup frames. The traffic runs process the same
120 groups after 32 preceding groups.

| Stack and application | Fresh | After traffic |
|---|---:|---:|
| Split Agnocast client, direct loans | 2.51 / 6.18 | 2.51 / 2.91 |
| Pilot 6, baseline application | 8.47 / 11.02 | 7.13 / 10.45 |
| Pilot 6, portable processing | 5.05 / 8.39 | 3.42 / 6.76 |
| Pilot 6, standard publisher loans | 4.85 / 8.65 | 3.76 / 5.90 |
| Pilot 6, loans and Buffer helpers | 2.59 / 7.22 | 2.59 / 3.07 |
| Pilot 6, plus intra-process communication | 3.11 / 6.40 | — |
| Cyclone DDS | 12.53 / 14.28 | 11.05 / 13.37 |
| Cyclone DDS, plus intra-process communication | 9.86 / 12.39 | — |
| Zenoh | 7.47 / 8.93 | 7.47 / 8.40 |
| Zenoh, plus intra-process communication | 6.62 / 8.01 | — |
| Zenoh SHM | 5.92 / 8.63 | 5.86 / 7.37 |
| Zenoh SHM, plus intra-process communication | 5.18 / 7.60 | — |

Cyclone DDS and Zenoh used the same Buffer-aware application with portable
fallbacks. Intra-process communication places crop filters and the
synchronizer together. Input and handoff still cross processes. A dash
means that configuration was not measured. Portable processing, standard
loans and intra-process rows have three rounds. Other rows have six.

| Optimized Pilot 6 vs split native direct loans | Fresh | After traffic |
|---|---:|---:|
| Coarse grid | 1.07× / 1.16× | — |
| Fine grid | 1.03× / 1.17× | 1.03× / 1.06× |
| Motion compensation | 1.02× / 1.15× | 1.01× / 1.02× |

In a [three-round follow-up](qualification/benchmark/native_wait/focused-results/README.md)
with experimental adaptive waiting in the split native client, those five
readable-cloud comparisons ranged from **0.98–1.07× median and 1.00–1.18×
p95**. Each comparison uses the same 120 groups. These results include
source preparation and filter work. For fresh fine-grid replay, starting
after preparation raises the p95 ratio from 1.18× to 1.26×. The 1.20×
target therefore depends on which interval is measured.

### Would `point_cloud_view` change the comparison?

In a separate three-LiDAR test we adapted only the XYZIRC path from
[Universe PR #13810](https://github.com/autowarefoundation/autoware_universe/pull/13810).
We used [`point_cloud_view`](https://github.com/autowarefoundation/point_cloud_view/tree/b1df727b51f0f03fa54c0fc52ea1045eab8b2495)
to validate the layout and append matching rows directly. Pilot 6 read
the Agnocast Buffer through a test-specific read-only adapter. At 10 and
20 Hz, Pilot 6 median latency fell 3.4% and 6.6% respectively, while
the split native median rose 3.4% and 1.9%. Both changes narrowed the
gap. Always projecting into an intermediate cloud slowed both stacks.
Each result uses six launches with 11 complete sets each. The main
benchmark retains the original application.

## Synthetic crop graphs

The source fills a 512 KiB cloud before starting the clock. The straight
graph filters once. The branched graph adds a second filter and a reader
of the intermediate output. Times end at the final reader. These results
include filtering, so they describe application latency. Each row uses
six rotations and frames 11–60, with both split native clients in the
same rotation.

| Main output | Pilot 6 µs | vs split native | vs adaptive split native |
|---|---:|---:|---:|
| Straight 10 Hz | 304.81 / 532.99 | 0.87× / 0.94× | 1.11× / 1.07× |
| Straight 50 Hz | 276.91 / 524.69 | 0.88× / 0.97× | 1.08× / 1.09× |
| Branched 10 Hz | 523.14 / 868.42 | 0.91× / 0.95× | 1.08× / 1.06× |
| Branched 50 Hz | 462.29 / 837.15 | 0.84× / 0.92× | 1.07× / 1.10× |

The [ownership audit](qualification/benchmark/native_wait/adopted-results/crop/README.md)
verified shared payloads at every edge. The first ten frames did not
exhaust startup effects. Frames 11–13 were the slowest retained frames
in all 24 optimized Pilot 6 launches and all 48 split native launches.
Using frames 21–60 instead gave 1.06–1.12× median and 1.03–1.19× p95
against adaptive split native. This later window is a sensitivity check.

## One-hop delivery

Steady delivery starts at publication and ends at callback access.
Each launch excludes the first ten of 60 frames. Pilot 6 used standalone
Callback Isolated Executor (CIE). The Original (coupled) Agnocast client
used bundled CIE. The experimental adaptive build shortens its wait after
recent traffic. The two columns use separately paired runs except for
Lane and shared Images, where both controls ran in the same rotation.

| Message | vs Original Agnocast | vs adaptive native |
|---|---:|---:|
| Path, 512 poses, 50 Hz | 0.54× / 0.68× | 1.28× / 1.29× |
| PathWithLaneId, 128 entries, 50 Hz | 0.50× / 0.53× | 1.16× / 1.04× |
| PathWithLaneId, 512 entries, 50 Hz | 0.56× / 0.67× | 1.24× / 1.31× |
| Reserved shared Image, 4 MiB, 10 Hz | 0.86× / 1.25× | 1.30× / 1.51× |
| Reserved shared Image, 4 MiB, 50 Hz | 0.68× / 1.07× | 1.18× / 1.71× |
| Private CPU Image, 4 MiB, 10 Hz | 5.41× / 5.22× | 6.89× / 5.64× |

With a known Image size, calling `try_reserve` before resizing the loan
preserved payload identity on the first frame in all 12 CIE launches.
Median first delivery across both rates fell from 2.63 ms to 159 µs.
The hint did not consistently improve steady delivery.
[Image controls and first-frame checks](qualification/benchmark/native_wait/adopted-results/image/README.md)

Across 13 configurations using reserved shared Image views where available,
**12 met both targets against original native and two against adaptive
native**. The median across the 13 median / p95 ratios was 0.54× / 0.69×
and 1.24× / 1.31× respectively. This selection excludes three CPU Image
cases. Including them gives 0.56× / 0.72× and 1.26× / 1.36× across 16.
Wait policy accounts for much of the apparent advantage over the original
client. Applications needing private CPU storage should use the private
Image rows. Executor choice also matters. With EventsCBGExecutor, Lane 512
took 61.87 / 74.22 µs versus 21.40 / 30.84 µs with standalone CIE.

## PointCloud2 components

This separate 1 MiB test measures when **all readers can access a frame**.
Pilot 6 reserved a publisher loan and every subscriber requested a shared
view. Co-located components used the RMW with ROS intra-process communication
disabled. In mixed runs an external recorder also received each frame.
Readiness precedes copying and MCAP writing. A single-threaded executor
can run the first reader's verification work before starting the second.

| Executor, rate and readers | Pilot 6 µs | vs Original Agnocast | vs adaptive native |
|---|---:|---:|---:|
| CIE 50 Hz, local reader and recorder | 30.47 / 48.09 | 1.41× / 1.40× | 1.35× / 1.25× |
| CIE 50 Hz, two local | 36.79 / 51.35 | 1.27× / 1.27× | 1.35× / 1.21× |
| CIE 50 Hz, two separate | 29.81 / 58.79 | 1.44× / 1.73× | 1.43× / 1.82× |
| CIE 50 Hz, separate reader and recorder | 32.51 / 57.50 | 1.40× / 1.51× | 1.48× / 1.97× |
| CIE 10 Hz, one separate | 34.34 / 61.86 | 1.52× / 1.90× | 1.52× / 1.76× |
| Single 10 Hz, one local | 43.39 / 74.59 | 1.60× / 1.84× | 1.53× / 1.76× |
| Single 50 Hz, two local | 326.34 / 383.12 | 0.96× / 1.00× | 0.96× / 0.97× |
| Single 50 Hz, one separate | 21.86 / 33.02 | 1.01× / 0.54× | 1.02× / 0.48× |

With two separate CIE readers at 50 Hz, even the earliest reader took
23.45 / 35.66 µs versus 17.70 / 22.64 µs for adaptive native. Both readers
had finished private copies at 67.11 / 96.09 µs versus 59.95 / 82.46 µs.
The delay is already visible before waiting for the second reader.
[Per-launch timings](qualification/benchmark/native_wait/adopted-results/cloud/completion.csv)

Across 24 layouts, rates and executors, four medians and six p95s exceeded
1.50× original native. Five medians and seven p95s exceeded 1.50× with the
adaptive build. Separate-process CIE tails and single-threaded local
one-reader delivery deserve attention. The single-threaded container
kept its 1 ms wait limit when servicing the publisher timer, so that local
comparison does not isolate adaptation. Four rotations per configuration
give limited precision for tail differences.

## Eight-hour endurance test

On 1 January 2027 the kernel-backed Pilot 6 build from `3780a283f` passed
the [endurance procedure](qualification/endurance/README.md) in one KVM guest.
The test used the same inputs as its one-minute rehearsal. The installed
source trees match those in the disclosure checkout. See the
[source checks](qualification/upstream/README.md) and the
[final event](qualification/endurance/pilot6-summary.json).

The continuous reader received all 573,388 messages sent during 28,801 seconds.
Alongside that stream, the test completed 480 rounds of peer replacement and
gateway checks, deliberately killed 960 peer processes and counted 73,467
recorded messages. The harness reported no errors. The delivery count covers
the continuous stream only. This run tests local recovery under the exercised
workload and says nothing about physical network failures.

## Fresh installation rehearsal

On 1 January 2027, the [tutorial](TUTORIAL.md) overlay built from a clean
archive of `447544c09`. All 14 packages finished in Release mode with
Clang 21. The five package prefixes resolved to the new install tree and
`librmw_agnocast.so` had no missing dependencies. This used an existing
Ubuntu 26.04.1 Lyrical environment in Docker. OS installation and dependency
provisioning were outside this rehearsal.

Two disposable KVM guests ran the new overlay with a separately built
driver (`EC5AE9753A89A370697274E`) and the checksum-verified Resolute
heap hook from option B.

- The [smoke test](qualification/environment/vm/smoke.bash) verified
  deferred history, example message delivery and a parameter service call.
- The second guest recorded eight local messages and eight exported through
  the Cyclone DDS gateway. Both MCAP files decoded with consecutive sequence
  numbers. All five messages sent in the reverse direction arrived. The
  same example nodes also exchanged messages after switching to Cyclone DDS.
  Both gateway endpoints ran on guest loopback. Physical hosts remain untested.
