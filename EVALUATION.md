# Pilot 6 evaluation

Pilot 6 is a research candidate for local communication on one Linux host.
The main benefit appeared when large messages crossed process boundaries
and the application could consume read-only views. First access, making a
private copy and finishing the application workload answer different
questions. No single ratio describes all three.

## Updated candidate, December 31

See the [repeat on the same schedule](qualification/performance/updated/README.md)
and [all 660 ratios](qualification/performance/updated/pilot6-native-latency.csv).
With standalone CIE, 12 of 13 steady delivery cases using shared views
where available met both 1.20× targets. All five optimized three-LiDAR
comparisons in the updated report also stayed within both targets.

The rest of this page reports earlier binaries, including the prior soak.

## What Pilot 6 achieved

The [matched replay](qualification/performance/matched/pilot6-native-latency.csv)
compares latency on one laptop. Each ratio divides the Pilot 6 result by
the native result for the same statistic, using the median across launches.
The 1.20× engineering target held for **time from starting preparation to a
readable combined cloud** in the optimized three-LiDAR cases below. It did
not hold across all applications or isolated deliveries.

| Application and start condition | Median | p95 |
|---|---:|---:|
| Coarse grid, fresh | 1.08× | 1.14× |
| Fine grid, fresh | 1.10× | 1.18× |
| Fine grid, after traffic | 1.10× | 1.15× |
| Motion compensation, fresh | 1.06× | 1.19× |
| Motion compensation, after traffic | 1.05× | 1.09× |

These cases compare Buffer-aware Pilot 6 applications using publisher loans
with the split native client constructing outputs directly in loans. The
baseline fine-grid application without those optimizations took 3.41× median
and 1.83× p95 against native direct construction on a fresh start. Even a
shorter straight crop pipeline at 10 Hz took 1.35× median and 1.01× p95
against the Original (coupled) Agnocast client.

For **one-hop delivery**, the original client used its bundled executor.
Pilot 6 used standalone CIE for the payload suite. Across 13 configurations
the median of the median ratios was **1.28×** and the median of the p95
ratios was **1.40×**. Each configuration counts once. This selection uses
shared Image views and excludes all three ordinary CPU Image rows. Across
all 16 configurations the corresponding figures were 1.29× and 1.43×.
All 16 exceeded 1.20× at p95.

| One-hop case | Median | p95 |
|---|---:|---:|
| Path, 512 poses, 50 Hz | 1.25× | 1.37× |
| Shared Image, 4 MiB, 10 Hz | 1.31× | 1.43× |
| Private CPU Image, 4 MiB, 10 Hz | 5.35× | 5.56× |
| Separate cloud processes, CIE, 1 MiB, 50 Hz | 2.90× | 1.64× |
| Separate cloud processes, single-threaded, 1 MiB, 50 Hz | 3.04× | 2.05× |

The separate cloud fixture measures time to a readable view before a private
copy. Pilot 6 used a publisher loan and shared view. Both native cloud
executors used a 1 ms wait timeout. Pilot 6 retained its ordinary blocking
wait. At 50 Hz the CIE medians were 53.13 and 18.31 µs respectively.
These comparisons include wakeup policy and executor work. The cloud
fixture is outside the 16 payload configurations. The earlier campaign
below used different native timeout settings.

## Fresh installation rehearsal

The benchmark used the experimental checkout at `4c03599bdee52f64e3143d13cd1c1e69556f284b`
on an AMD Ryzen 9 8940HX laptop with Linux 7.0.0-44-generic, a Lyrical
container and the extended Agnocast 3.0.0 driver.

On 30 December 2026, the [tutorial](TUTORIAL.md) overlay built from a clean
archive of `0a7508c67`. All 14 packages finished in Release mode with
Clang 21. The five package prefixes resolved to the new install tree and
`librmw_agnocast.so` had no missing dependencies. This used an existing
Ubuntu 26.04.1 Lyrical environment in Docker. OS installation and dependency
provisioning were outside this rehearsal.

Two disposable KVM guests ran the new overlay with a separately built
driver (`EC5AE9753A89A370697274E`) and the checksum-verified Resolute
heap hook from option B. The first driver link failed with a missing
`agnocast_main.o`. Repeating the same build succeeded without source changes.

- The [smoke test](qualification/environment/vm/smoke.bash) verified
  deferred history, example message delivery and a parameter service call.
- The second guest recorded eight local messages and eight exported through
  the Cyclone DDS gateway. Both MCAP files decoded with consecutive sequence
  numbers. All five messages sent in the reverse direction arrived. The
  same example nodes also exchanged messages after switching to Cyclone DDS.
  Both gateway endpoints ran on guest loopback. Physical hosts remain untested.

The [eight-hour endurance test](qualification/endurance/README.md) passed
on the experimental binaries with 573,170 messages sent and received,
64,508 recorded messages and 480 restart rounds.

## One-hop delivery

Steady delivery from publication to callback access in microseconds,
median / p95. Six launches per case, 60 frames each, excluding the first
ten frames. The Agnocast clients use their bundled executor and the Pilot 6
rows use standalone CIE. This compares configurations including executors.

| Configuration | Image 4 MiB at 10 Hz | Path 512 poses at 50 Hz |
|---|---:|---:|
| Original (coupled) Agnocast client | 43.35 / 52.69 | 38.90 / 44.27 |
| Split native client | 40.28 / 51.19 | 39.41 / 44.98 |
| Pilot 6, CPU Image | 224.29 / 270.74 | 48.77 / 61.72 |
| Pilot 6, shared Image view | 54.72 / 75.99 | — |
| Cyclone DDS | 2956.09 / 3385.95 | 429.62 / 495.96 |
| Zenoh | 2273.80 / 2691.47 | 240.03 / 277.41 |
| Zenoh SHM | 1110.90 / 1287.83 | 224.63 / 266.21 |

The view avoids materializing a private Image. Even with this choice,
the pilot missed the 1.20× engineering reference against the original
client on both of these one-hop workloads. Path has no byte Buffer to
select. Treat the reference as a diagnostic and consider absolute latency
and the full workload.

## Fine-grid results

[Inspect the measured application sources, launch files and patches](qualification/benchmark/README.md).
The common baseline starts from Autoware 2.1.0's Universe 0.53.2 plus
Lyrical and correctness fixes. Compare U → P → L → B to distinguish
processing changes, standard publisher loans and Buffer-aware access.

The application comparison uses standard loans where available. B requests
shared capacity on publication and reads shared Buffer views on reception.
The portable fallback runs the same component sources on other middleware.
U uses baseline application sources. V uses loans and views without explicit
reservation. Native direct constructs outputs in native loans. The split
native client is a separate control from the original coupled client.

For a common graph baseline before these application variations, the
Original Agnocast client measured 2.51 / 6.42 ms fresh, the split client
2.53 / 6.31 ms and Pilot 6 2.85 / 6.23 ms.
Time from beginning preparation to the first readable combined cloud,
in milliseconds. Each cell gives the median across launches of their
individual median / p95. Fresh includes the first frames. Traffic
uses the same 120 groups after 32 preceding groups. The first column
of timings gives the median first frame after discovery. The last
column includes downstream processing through tracking after warmup.
Each row has six rounds.

| Configuration | First | Fresh | Traffic | Traffic through tracking |
|---|---:|---:|---:|---:|
| Split native direct | 8.42 | 2.36 / 5.95 | 2.34 / 2.79 | 57.79 / 76.43 |
| Pilot 6 B | 11.62 | 2.60 / 7.02 | 2.55 / 3.18 | 55.24 / 74.92 |
| Cyclone DDS B | 18.26 | 12.32 / 14.07 | 10.93 / 13.40 | 66.57 / 85.69 |
| Zenoh B | 20.62 | 7.41 / 8.85 | 7.31 / 8.28 | 60.22 / 78.51 |
| Zenoh SHM B | 45.41 | 5.79 / 8.30 | 5.60 / 7.24 | 57.95 / 76.88 |

Pilot 6 B divided by native direct was 1.10× / 1.18× fresh and
1.09× / 1.14× after traffic. The first frame alone cost 1.38×.
Five seconds idle still gave 11.76 ms on Pilot 6. Processing traffic
mattered more than elapsed time. CPU over all 152 groups was 13.30 s
for Pilot 6 B, 14.61 s native, 16.36 s Cyclone DDS, 15.41 s Zenoh
and 14.51 s Zenoh SHM. The cloud advantage narrowed through tracking.

- Application changes matter. Pilot 6 U took 7.17 / 10.10 ms after
  traffic, slower than Zenoh SHM B. Pilot 6 V took 2.69 / 4.24 ms after
  traffic and 2.76 / 6.28 ms fresh. Retain B for its warm performance,
  with a higher fresh p95 than V. V has three rounds.
- In three fresh rounds with intra-process communication between crop
  and synchronization, B took 3.11 / 6.01 ms on Pilot 6, 9.83 / 12.78
  on Cyclone DDS, 6.63 / 7.77 on Zenoh and 5.17 / 7.42 on Zenoh SHM.
- With matched placement and motion compensation, Pilot 6 took
  2.95 / 7.32 ms fresh and 2.96 / 3.79 ms after traffic. Native direct
  took 2.83 / 6.23 and 2.80 / 3.27 ms. The warm p95 ratio was 1.16×
  across six rounds and 1.21× across the four pairs without retries.
- Coarse fresh p95 missed the reference at 7.44 versus 5.96 ms
  (1.25×, three rounds). The original 512-pose Path at 50 Hz also
  remains a gap at 48.77 / 61.72 µs steady delivery versus native
  39.41 / 44.98 µs. Avoid a general claim of native parity.
- In the unchanged fine-grid graph, Pilot 5 and Pilot 6 were nearly
  tied at 2.84 / 6.22 and 2.85 / 6.23 ms fresh. The original coupled
  client took 2.51 / 6.42 ms. Keep this comparison separate from the
  application changes and split native direct construction above.

### Validation limits

The [attempt log](qualification/performance/road-attempts.jsonl) contains 332 clean
first attempts, 24 with 8 KiB of source reads and one with 4 KiB.
All 25 retries passed. Every [accepted launch](qualification/performance/road-launches.csv)
had zero physical bytes read charged to the publisher during the monitored
interval. All attempts had zero recorded UDP errors. The rerun used a
16 MB minimum Cyclone DDS receive buffer. All 60 Zenoh SHM pairs used
3.97–8.04% of ordinary Zenoh loopback bytes. All 99,926 original input
hashes still matched.

The first campaign mixed disk reads into preparation and had 23 failed
road launches plus an unverified SHM control. We replaced its entire road
matrix. The [combined data](qualification/performance/README.md) retain
1,722 non-road cases and 357 replacement road cases. The first input lock
protected a private copy and a later helper stopped early. Continuous
file residency was therefore unverified. The rerun checked physical reads
charged to the publisher, without ruling out all host I/O. Keep logging
in memory and verify file-backed residency throughout future timings.

This is one laptop with repeated launches. Independent hosts, workloads,
a human review of lifetime and shutdown behavior and a multi-host gateway
test would strengthen the evidence. The results do not qualify a driving
system or guarantee deadlines.
