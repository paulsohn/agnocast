# Returning loans and signaling multiple readers

Keep inline returns and deferred collection on the kernel-free experiment.
Keep independent data notifications per connection. The changes are in
the experimental Agnocast transport. The iceoryx2 implementation, public
ROS APIs, RMW, CIE and kernel module are unchanged.

Int64 CPU per publication fell 37–39% across one, two, four and eight
readers. The updated combined CPU was within 5% of kernel-backed Pilot 6
in these four comparisons. Path CPU fell 28% and remained 9% higher than
the kernel control. In exchange, scalar delivery median rose by 4–11%
at one to four readers versus the previous experiment. At eight readers
median and p95 both improved by about 10%.

CPU fell in every matched Int64 and Path run. At two and four readers,
the updated median delivery time was also higher in all six blocks each.
At depth 4,096 with one reader, CPU fell 40% but delivery median rose
16% relative to the previous experiment. Cloud total p95 varied from
51 to 167 µs for the updated transport. Treat cloud preparation and the
CPU cost of byte validation separately from delivery latency.

Combined CPU can obscure work on the publisher's critical path. With
eight readers, the sender consumed 36.92 µs of CPU per publication versus
20.31 µs for the kernel control. Total CPU across all nine processes
was 286.19 versus 293.20 µs. Last-arrival median latency was 41.35
versus 23.83 µs. Median publish duration alone was 30.54 versus 12.43 µs.

In userspace each writer still submits a descriptor and writes an
eventfd for each reader in sequence. The driver signals its subscribers
within one publication ioctl. The similar gaps in publish duration and
last arrival motivate tracing first and last notifications separately.
Their medians cannot establish causation. Callback execution can overlap
publication. These results do not establish general kernel-free parity.

## Why two wakeups can go away

At e14661653 a released loan entered a C++ vector and signaled the route
thread. That thread pushed the slot to the iceoryx2 completion queue and
signaled the publisher thread. The publisher reclaimed it and signaled
completion space. The publishing thread also drained returns before
submitting another sample. This let the two extra threads run for nearly
every message even when reader and writer kept up.

The receiver now returns each slot directly under the existing inbox
mutex. A returned credit can immediately re-enable a paused connection.
Only final retirement needs a control wake. The writer drains each active
peer before collecting the next batch of addresses for typed destruction.
It also drains during retirement and disconnect. Death still uses
connection-specific recovery. An idle, connected writer can retain
returned slot metadata until its next publish. The RMW already collected
payload addresses in batches on publish or retirement. The application
does not need to send a final message for shutdown.

### Capacity argument

For a route of depth D, the receiver can hold D + 2 loans. The fixed
table holds D unread slots, D + 2 loan slots and one spare, totaling
2D + 3. The pinned CAL [completion queue](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cal/src/zero_copy_connection/common.rs#L388-L390)
has exactly that capacity. A returned slot cannot be sent again until
reclaimed. An unread evicted slot is never returned by the reader.
Consequently each distinct slot contributes at most one pending return.
Even if the writer stops, the final outstanding loan has a place to go.

This argument depends on the fixed descriptor count and the pinned
implementation. It does not extend to the earlier expandable segment
fixture. Changing the queue size or increasing the number of usable
descriptors requires revisiting backpressure. An unexpected release
failure trips a consistency check. The wire handshake now transfers four
descriptors instead of six. Use matching endpoints within each run.

## Controlled comparisons

### Returning loans

[Four balanced blocks](fan-returns.csv) used Int64 at 500 Hz with one
and four readers. The intermediate builds retained the extra control
descriptors to isolate which wakeup mattered. Inline returned directly
when credits were available and left the writer notification in place.
Deferred retained the reader thread and collected at publish time,
keeping a signal for a full queue. Both combined the two changes.
The final build removed the unused descriptors and retry vector as well.

| Variant | One reader CPU | Four readers CPU | Four readers sender CPU | Four readers delivery median / p95 |
| --- | ---: | ---: | ---: | ---: |
| Baseline | 68.32 | 240.61 | 47.53 | 26.27 / 36.57 |
| Inline | 55.80 | 177.84 | 51.44 | 27.59 / 37.74 |
| Deferred | 61.14 | 192.58 | 20.79 | 23.36 / 32.43 |
| Both | 42.54 | 139.52 | 25.52 | 25.93 / 35.23 |

CPU is process CPU in µs per publication, summed across endpoints unless
specified. Delivery is in µs to callback entry at the last reader. Values
are medians of run summaries. The savings overlap and need not add up.

### Sharing a notification across writers

[Four paired blocks](fan-signals.csv) compared the cleaned-up return
path (clean) with a single eventfd per subscription route (route).
In the alternative, the reader passed that descriptor to each writer
on connection. A rotating scan selected a ready writer and checked
for more work after clearing the shared event. Both designs still
signal each reader independently. This tests the cost of routing a
signal through epoll, without reducing the number of subscribers woken.

| Readers | Per-writer CPU | Shared CPU | Per-writer delivery median / p95 | Shared delivery median / p95 |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 41.80 | 41.17 | 13.47 / 19.04 | 14.43 / 21.07 |
| 2 | 73.59 | 70.81 | 17.63 / 24.40 | 17.68 / 24.13 |
| 4 | 142.91 | 135.95 | 24.94 / 35.20 | 27.31 / 34.89 |
| 8 | 288.48 | 263.89 | 40.10 / 50.98 | 40.61 / 53.58 |

The shared signal saved 8.5% of combined CPU at eight readers, but
sender CPU rose from 35.82 to 40.28 µs and p95 delivery increased.
All these timing cases had one writer. The scan cost with many writers
is unmeasured. Keep per-writer readiness to avoid scanning idle writers.

## Reliability and reproduction

The release build passed ten rounds of the [integration tests](README.md#multiple-endpoints-and-history)
on a Lyrical overlay. The 370 trials comprised 260 ROS cases, 100 mesh
cases and ten local churn and credit checks. Three extra idle probes with
1, 4 and 12 writers each observed zero background voluntary switches and
zero read calls in a one-second window. All 20 [writer exits before
notification](HANDOFF.md#reliability-checks) passed using a separate fault
build.

The new mesh case stops the writer while two readers each hold 5,000
loans. Both readers return every loan in reverse order before the writer
resumes. One reader is killed with the returns outstanding. The other
disconnects normally. The writer must observe both departures and shut
down with no leftover experiment names. The existing stopped-reader cases
cover independent subscriber progress at depths one and seven.

In the configured Rust adapter build directory, run the following check
before accepting a CAL update.

```bash
cargo test --lib --offline --release --target-dir target
```

At depths 1, 8, 5,000 and 65,536 it cycles through every descriptor
without reclaiming once. The test then collects every completion exactly
once, in order, followed by an empty collection. This tests the fixed
table's capacity assumption separately from the ROS tests.

## Comparison with kernel-backed Pilot 6

Follow the [publication procedure](PUBLICATION.md#measurement) with the
same laptop, Lyrical overlay, CIE, Clang 21 Release builds and 3.0.0 hook.
Use this revision's probe and runner for all arms. Run `all`, `scale`
and `deep` as separate passes in the same six balanced orders. The
additional scale pass sends Int64 samples at 500 Hz to two and eight
readers. Each receives 20 warmup and 1,000 measured messages. The four
and eight reader times measure the last callback, as does the two-reader
case. A missed sample, incorrect payload, address mismatch or physical
read inside the guarded interval fails the run.

[Block summaries](fanout.csv) label e14661653 as base, this revision as
final and kernel-backed Pilot 6 at 3780a283f as kernel. Only the kernel
control gets /dev/agnocast. The extended 3.0.0 driver reported
`EC5AE9753A89A370697274E`. Cells below summarize each metric by its
median over six runs. Ratios divide these medians. CPU includes reader
validation of every byte in the cloud case. No manual affinity or power
tuning was applied. This is a focused single-host transport comparison.

### Delivery, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 13.62 / 19.61 | 14.10 / 21.65 | 13.78 / 19.00 | 1.02 / 1.14 |
| Int64, two | 16.48 / 25.14 | 17.99 / 28.08 | 16.70 / 24.19 | 1.08 / 1.16 |
| Int64, four | 24.43 / 34.39 | 27.00 / 35.80 | 19.96 / 31.09 | 1.35 / 1.15 |
| Int64, eight | 45.72 / 59.34 | 41.35 / 53.42 | 23.83 / 40.64 | 1.74 / 1.31 |
| Path | 18.07 / 22.53 | 18.29 / 23.74 | 18.47 / 25.01 | 0.99 / 0.95 |
| Cloud | 19.82 / 27.90 | 20.70 / 30.56 | 20.69 / 31.32 | 1.00 / 0.98 |
| Int64, deep | 12.69 / 23.77 | 14.67 / 24.45 | 16.56 / 23.21 | 0.89 / 1.05 |

### CPU per publication, sender / all processes (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.88 / 0.88 | 0.88 / 0.88 | 1.99 / 1.99 | 0.44 / 0.44 |
| Depth 256 | 0.83 / 0.83 | 0.77 / 0.77 | 1.78 / 1.78 | 0.43 / 0.43 |
| Depth 4,096 | 0.61 / 0.61 | 0.62 / 0.62 | 1.56 / 1.56 | 0.40 / 0.40 |
| Int64, one | 24.16 / 67.90 | 14.30 / 41.89 | 13.44 / 41.21 | 1.06 / 1.02 |
| Int64, two | 31.12 / 121.03 | 18.50 / 74.15 | 17.29 / 71.16 | 1.07 / 1.04 |
| Int64, four | 46.39 / 231.63 | 25.85 / 145.03 | 16.08 / 143.78 | 1.61 / 1.01 |
| Int64, eight | 79.08 / 471.06 | 36.92 / 286.19 | 20.31 / 293.20 | 1.82 / 0.98 |
| Path | 42.94 / 108.85 | 32.65 / 78.11 | 25.25 / 71.44 | 1.29 / 1.09 |
| Cloud | 64.84 / 450.66 | 41.23 / 421.00 | 43.66 / 412.25 | 0.94 / 1.02 |
| Int64, deep | 15.02 / 47.89 | 7.72 / 28.97 | 7.21 / 30.88 | 1.07 / 0.94 |

### Publish, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.71 / 0.72 | 0.71 / 0.72 | 1.80 / 1.83 | 0.39 / 0.39 |
| Depth 256 | 0.67 / 0.70 | 0.61 / 0.71 | 1.61 / 1.67 | 0.38 / 0.42 |
| Depth 4,096 | 0.50 / 0.51 | 0.49 / 0.52 | 1.41 / 1.58 | 0.35 / 0.33 |
| Int64, one | 4.88 / 10.86 | 5.34 / 10.64 | 4.42 / 9.39 | 1.21 / 1.13 |
| Int64, two | 8.18 / 14.73 | 9.16 / 14.89 | 7.56 / 10.87 | 1.21 / 1.37 |
| Int64, four | 15.19 / 19.84 | 17.31 / 23.95 | 7.90 / 13.44 | 2.19 / 1.78 |
| Int64, eight | 31.70 / 40.04 | 30.54 / 39.20 | 12.43 / 20.55 | 2.46 / 1.91 |
| Path | 14.37 / 18.74 | 15.01 / 18.37 | 11.52 / 14.13 | 1.30 / 1.30 |
| Cloud | 11.44 / 13.57 | 12.29 / 13.61 | 9.14 / 12.36 | 1.35 / 1.10 |
| Int64, deep | 3.91 / 4.77 | 3.71 / 4.13 | 3.29 / 3.93 | 1.13 / 1.05 |

### Total, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 14.22 / 21.88 | 14.73 / 23.63 | 14.70 / 21.41 | 1.00 / 1.10 |
| Int64, two | 17.05 / 26.92 | 19.50 / 30.08 | 18.37 / 26.09 | 1.06 / 1.15 |
| Int64, four | 25.06 / 36.24 | 28.85 / 38.51 | 21.13 / 33.52 | 1.37 / 1.15 |
| Int64, eight | 46.39 / 60.36 | 41.97 / 55.12 | 24.52 / 41.83 | 1.71 / 1.32 |
| Path | 28.83 / 33.94 | 28.06 / 34.23 | 25.20 / 34.04 | 1.11 / 1.01 |
| Cloud | 40.28 / 121.63 | 40.75 / 58.03 | 45.11 / 66.12 | 0.90 / 0.88 |
| Int64, deep | 13.11 / 24.40 | 15.10 / 24.82 | 16.95 / 23.67 | 0.89 / 1.05 |
