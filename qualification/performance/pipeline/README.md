# Three LiDAR inputs, composition and road replay

**Keep the explicit Buffer subscriptions.** Pilot 5 beat Zenoh SHM on
steady three-LiDAR delivery with separate processes and with just the
processing nodes combined. In both layouts it still trailed the Agnocast
client on median latency. Composing every endpoint changed the ranking.
The original road replay favored Zenoh SHM at p95 when startup counted,
and Pilot 5 after warm-up.

These are laptop measurements at `06d80e6` with the hybrid storage visitors.
All stacks used the same extended 3.0.0 kernel module
`EC5AE9753A89A370697274E` and frozen Lyrical rcl and rclcpp libraries.
The Original (coupled) Agnocast client used the AWF 3.0.0 implementation.
The Split Agnocast client used the extracted transport. Neither control tested the stock DKMS driver.
The measured builds used colcon, Clang 21 and Release optimization.
The [binary hashes](composition/binaries.csv) identify the main artifacts.

## How to read the timings

All tables report milliseconds. Each cell summarizes per-launch percentiles
using the median across rotations. Percentiles use inclusive interpolation.
Keep launch order, failures, first arrivals and maxima in view when
interpreting small differences. The fixed warm-up boundary is ten groups.
The [summary](composition/summary.csv) and [per-launch data](composition/timing.csv)
include startup, all groups and steady results separately. Each run has
120 groups. No warm-up exclusions apply to correctness, recording or CPU.

The synthetic source precomputes 32,768 16-byte points per sensor. It
publishes left and right at 10 Hz and top at 5 Hz. The real Universe crop
components keep 16,384 points per input and the synchronizer transforms
and concatenates the results. Time starts immediately before publishing
the group. Preparation is reported separately. The top-publisher timestamp
also lets us measure from the last input's release. Even groups have all
three sensors. Odd groups intentionally time out at 40 ms. Keep them
separate. Each launch contributes 55 steady complete groups.

### Complete groups, first readable bytes

Cells show steady median / p95 across six rotations. The crop components
share a single-thread executor. Synchronization uses standalone CIE for ROS
and bundled CIE for Agnocast. The synthetic sink uses a single ROS
executor thread or the native CIE, respectively. The component fixture loads the actual
node factories in a static container with fixed executor assignments.
TF and the Zenoh router stay external.

Composition determines which nodes share a process. The separate
**ROS 2 intra-process communication** setting (`use_intra_process_comms`)
lets rclcpp deliver eligible samples directly within that process.
With it disabled, composed ROS nodes still use their selected middleware.
The two Agnocast clients use the Agnocast transport in every layout.

[Compare each time with the Original Agnocast client](../LATENCY.md#three-lidar-composition)
in the same layout. The table below reports absolute times in milliseconds.

| Stack | rclcpp intra-process | Separate | Crop + sync | All endpoints |
| --- | --- | ---: | ---: | ---: |
| Original Agnocast client | N/A | 1.34 / 2.04 | 1.36 / 1.84 | 1.13 / 2.28 |
| Split Agnocast client | N/A | 1.32 / 2.01 | 1.36 / 1.80 | 1.13 / 2.30 |
| Pilot 5 views | Disabled | 1.78 / 2.27 | 1.83 / 2.22 | 1.70 / 2.42 |
| Pilot 5 | Enabled | — | 1.94 / 2.43 | 2.00 / 2.45 |
| Cyclone DDS | Disabled | 3.08 / 3.30 | 2.68 / 2.84 | 2.50 / 2.68 |
| Cyclone DDS | Enabled | — | 2.60 / 2.85 | 1.58 / 1.78 |
| Zenoh | Disabled | 2.87 / 3.16 | 2.58 / 2.81 | 1.81 / 2.01 |
| Zenoh | Enabled | — | 2.54 / 2.77 | 1.52 / 1.73 |
| Zenoh SHM | Disabled | 2.35 / 3.03 | 2.23 / 2.58 | 1.79 / 1.98 |
| Zenoh SHM | Enabled | — | 2.21 / 3.26 | 1.54 / 1.72 |

In the CSV files, `mode=ipc` marks the three-LiDAR runs with rclcpp
intra-process communication enabled. Road replay uses `layout=process_ipc`
for the same setting. Here, `ipc` does not mean inter-process communication.

Pilot 5 beat Zenoh SHM on steady p95 in 6/6 separate and 6/6 processing-only
rotations with middleware delivery. With every node together, Zenoh used
a local session even with intra-process communication disabled. When we
enabled it with all endpoints together, all four ROS configurations recorded
zero cloud publications through rcl. Those timings cannot measure the
throughput of shared memory between processes.

## Coverage and failures

The road replay completed 72/72 original, 58/60 composed and 42/42 typed
launches after retries. Cyclone DDS missed two fine-grid rounds, one with rclcpp
intra-process communication enabled and one with it disabled. The [rejected attempts](composition/retries.csv)
include 34 Cyclone DDS road runs, three split and three coupled. Report
delivery failures separately from successful-run percentiles.

These measurements come from the follow-up LiDAR experiment at
`6b2cc67f39c58aed9d5d1d3170ffb86340184d07` on the 06d80e6 runtime.
The [broader campaign](../results/rounds-06d80e6.csv) and the final
six-pair check have different coverage. Keep their samples separate.
