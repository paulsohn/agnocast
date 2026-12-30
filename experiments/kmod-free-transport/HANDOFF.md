# Direct receiver notification

The baseline (7d652066c) woke a route thread for every publication.
That thread pulled one offset out of iceoryx2, parked a sample in a
local queue and signaled an eventfd for the RMW. Admission signaled the
route thread again to fetch another offset.

The experiment exposes a pollable epoll descriptor through the existing
subscription fd. Each writer's data eventfd is a member. Whoever wins
the RMW acquisition lock can consume one offset directly. The RMW worker
still runs independently of the executor. The route thread handles
discovery, returns, shutdown and peer death. This removes a scheduling
step and a wake after admission. It preserves the threads needed for
independent progress. No executor, public API or driver change is needed.

## Progress and lifetime

- The inbox mutex serializes access to the CAL receiver and connection
  table. It is released before RMW admission. Control operations including
  a new pool mapping can now contend with acquisition on that route.
- Readiness is a hint. Clear the writer's event before taking, then check
  the CAL queue and signal again if more data remains. A concurrent publish
  also signals. A stale notification can yield an empty take.
- One admission consumes one ready writer. epoll rotates the ready set.
  At the credit limit, remove only that writer from the set. Reinsert it
  when the transport accepts a return. A pending event survives removal.
- Writer death triggers a queue check even when the last event was never
  sent. Existing loans keep the mapping alive. After the consumer stops,
  the control thread discards any unread offsets and completes shutdown.

## Results

Delivery median and p95 both improved in all six matched blocks for
each of the five live cases. The largest gain was Path median (43.21 to
17.99 µs). All four single-reader delivery medians were lower than the
corresponding kernel medians on this machine. Four-reader last arrival remains slower.

Sender cost rose. For both scalar workloads all six blocks had a slower
median publish call. Combined CPU rose 7% with one scalar reader and
fell 5% with four. Against the kernel, combined CPU is still 49–68%
higher for Path and scalar workloads including deep history. With four
readers, sender CPU alone was 2.64 times the kernel value. The sender
now signals a descriptor visible to multiple RMW waiters. Measuring wake
fan-out and return processing separately would help explain this tradeoff.

Cloud delivery improved but preparation varied sharply. Total cloud p95
rose from 80.79 to 91.71 µs, with individual updated runs spanning 48–140
µs. The kernel control had especially variable construction cost here.
Avoid extrapolating a total cloud speedup or a general CPU advantage
from these measurements.

### Delivery, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 23.41 / 44.26 | 13.91 / 19.14 | 15.23 / 22.39 | 0.91 / 0.85 |
| Int64, four | 42.38 / 56.94 | 25.24 / 37.67 | 19.98 / 31.44 | 1.26 / 1.20 |
| Path | 43.21 / 50.65 | 17.99 / 23.94 | 18.82 / 26.32 | 0.96 / 0.91 |
| Cloud | 42.74 / 55.10 | 19.78 / 28.18 | 21.78 / 29.06 | 0.91 / 0.97 |
| Int64, deep | 22.98 / 29.97 | 12.38 / 23.40 | 16.43 / 22.79 | 0.75 / 1.03 |

### CPU per publication, sender / all processes (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.89 / 0.89 | 0.87 / 0.87 | 2.00 / 2.00 | 0.43 / 0.43 |
| Depth 256 | 0.76 / 0.76 | 0.80 / 0.80 | 1.61 / 1.61 | 0.50 / 0.50 |
| Depth 4,096 | 0.62 / 0.62 | 0.63 / 0.63 | 1.58 / 1.58 | 0.40 / 0.40 |
| Int64, one | 19.31 / 65.60 | 26.38 / 70.43 | 14.94 / 43.45 | 1.77 / 1.62 |
| Int64, four | 39.93 / 248.02 | 45.71 / 235.21 | 17.29 / 139.97 | 2.64 / 1.68 |
| Path | 41.16 / 113.49 | 44.47 / 112.41 | 30.12 / 75.36 | 1.48 / 1.49 |
| Cloud | 55.45 / 471.18 | 60.62 / 452.94 | 120.39 / 482.96 | 0.50 / 0.94 |
| Int64, deep | 14.30 / 53.10 | 15.02 / 46.81 | 7.27 / 30.55 | 2.07 / 1.53 |

### Publish, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.71 / 0.73 | 0.70 / 0.71 | 1.79 / 1.83 | 0.39 / 0.39 |
| Depth 256 | 0.61 / 0.72 | 0.65 / 0.66 | 1.43 / 1.74 | 0.45 / 0.38 |
| Depth 4,096 | 0.50 / 0.52 | 0.51 / 0.54 | 1.43 / 1.60 | 0.36 / 0.34 |
| Int64, one | 3.71 / 9.59 | 6.61 / 10.78 | 5.69 / 9.56 | 1.16 / 1.13 |
| Int64, four | 11.32 / 18.35 | 15.34 / 23.48 | 7.88 / 13.74 | 1.95 / 1.71 |
| Path | 11.31 / 17.28 | 13.30 / 17.55 | 13.36 / 15.91 | 1.00 / 1.10 |
| Cloud | 10.74 / 12.47 | 11.30 / 13.40 | 11.31 / 13.48 | 1.00 / 0.99 |
| Int64, deep | 3.42 / 3.79 | 3.84 / 4.39 | 3.30 / 4.04 | 1.16 / 1.09 |

### Total, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 24.28 / 45.98 | 15.14 / 21.78 | 17.22 / 24.32 | 0.88 / 0.90 |
| Int64, four | 43.12 / 58.98 | 25.80 / 39.52 | 21.44 / 33.71 | 1.20 / 1.17 |
| Path | 50.19 / 63.56 | 25.49 / 34.31 | 25.83 / 34.96 | 0.99 / 0.98 |
| Cloud | 61.53 / 80.79 | 40.35 / 91.71 | 124.60 / 160.78 | 0.32 / 0.57 |
| Int64, deep | 23.46 / 30.38 | 12.79 / 23.81 | 16.83 / 23.20 | 0.76 / 1.03 |

## Where the time went

Median intervals in µs across three diagnostic blocks. Each cell lists the previous transport, direct notification and kernel-backed Pilot 6, in that order. [Phase measurements](phases.csv) include p95 and thread identity counts. Percentiles of separate intervals do not add up to a delivery percentile.

| Case | Publish start to admission | Admission to sample selection | Selection to callback |
| --- | ---: | ---: | ---: |
| Int64, one | 23.75 / 11.50 / 14.60 | 1.72 / 1.66 / 0.75 | 0.16 / 0.19 / 0.18 |
| Int64, four | 32.98 / 20.30 / 16.51 | 2.28 / 2.50 / 2.67 | 0.24 / 0.27 / 0.28 |
| Path | 42.45 / 16.87 / 18.68 | 0.95 / 0.86 / 0.87 | 0.20 / 0.23 / 0.19 |
| Cloud | 33.04 / 17.26 / 18.96 | 2.10 / 1.71 / 1.44 | 1.31 / 1.04 / 0.90 |

Most of the reduction occurred before admission. With direct notification
the thread admitting the message also selected it for 1,178 of 1,200 Path
samples and 589 of 600 clouds. That fraction fell to 2,307 of 3,000 for
the last scalar reader in fan-out. The roughly 4 µs median gap against
the kernel for fan-out was already visible at admission. This evidence
favors investigating the sender and notification path before changing CIE.

## Measurement and reproduction

Use the [publication procedure](PUBLICATION.md#measurement) with the same
machine, driver, heap hook, compiler settings, CIE, workloads, warmups and
six balanced block orders. Here old means 7d652066c and new means direct
notification. Both use their own release builds of the Rust adapter.
Kernel means Pilot 6 at 3780a283f. No poll-topic override was used.
All delivery numbers include the RMW and executor. The four-reader
measurement ends on the last arrival. Combined CPU includes validation,
which scans every byte of the 1 MiB cloud. [Block summaries](handoff.csv)
report per-run values. Each table cell uses the median across the six runs
and ratios divide those medians.

For separate diagnostic runs, apply [the timing patch](ros/handoff.patch)
to a disposable source copy of each RMW build. From the repository root
run the following command before rebuilding rmw_agnocast with colcon.

```bash
git apply experiments/kmod-free-transport/ros/handoff.patch
```

Run the probe with `trace` in place of `all`. The patch assumes exactly
one reader per process on /publication, bounded to 8,192 samples, with
ordered delivery and no loss. It records entry to Reader::admit and the
point at which take_locked has selected the sample, before copy or loan
transfer. It writes timestamps after stopping the RMW worker. The runner
matches these to the verified sequence and chooses the last reader for
each fan-out sample. Trace runs use three orders (old/new/kernel,
kernel/old/new, new/kernel/old). They are separate from the main timing
results. These intervals include scheduling delay and execution time.
They cannot identify a particular syscall's cost.

## Reliability checks

The release adapter passed ten rounds of the previous local, mesh and
ROS checks (360 trials) plus the idle trials with one, four and twelve
writers. All three idle windows recorded zero background voluntary
switches and zero reads. The expanded [local check](ros/local.cpp)
passed 30 runs. It holds all three credits at depth one, overflows the
unread queue, admits from a second writer and then returns one loan.
The first writer's newest sample must arrive without another publish.

All 20 forced exits between commit and notification passed.
To test loss of the final signal, use a separate transport build with
`_exit(86);` immediately after `auto old = stream_send(tx, i);` in
Outgoing::submit. Run `python3 "$EXP/ros/silent.py"` from the sourced
test overlay with that library selected. The harness waits for the
reader to match before starting the writer. It requires delivery of the
committed String, observes writer removal while holding the loan and
verifies payload and cleanup on release. Never use the fault build for
normal applications or timing.

These tests exercise the experimental ROS subset. Endurance, complete
application graphs and unbounded reliability remain open.
