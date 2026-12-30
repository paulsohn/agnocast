# Descriptor submission and reclamation

Keep a single pool lookup per publication on the experimental branch.
At sixteen readers the first callback arrived 8.80 µs earlier and the
last arrived 9.20 µs earlier, comparing medians across runs. All six
blocks improved median first and last arrival versus the previous
broadcast. The spread barely moved. This change removes work before
the notification. It does not make the wakeup itself faster.

At eight readers the last callback improved at the median in five
blocks. There is no clear p95 improvement. Combined CPU increased
3% versus the previous broadcast at eight readers and fell 1% at
sixteen. Both remained below kernel-backed Pilot 6. At sixteen readers
the publisher still used 11% more CPU than Pilot 6 and took 14% longer
to publish. Treat delivery as comparable in these probes. A small
advantage in a single laptop campaign does not establish superiority.

## Measurements

[108 runs](comparison.csv) compare the previous broadcast, one pool
snapshot (Once) and kernel-backed Pilot 6. Lower ratios are better.
Only the Int64 scalar probes vary reader count. Path and shared
PointCloud2 are single-reader controls.

### Last callback, median / p95 (µs)

| Case | Previous | Once | Pilot 6 | Once / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 14.56 / 22.08 | 12.99 / 15.96 | 15.19 / 21.86 | 0.86 / 0.73 |
| scalar-4 | 19.72 / 31.59 | 17.50 / 26.10 | 19.55 / 30.20 | 0.90 / 0.86 |
| scalar-8 | 27.34 / 39.48 | 24.28 / 39.78 | 26.06 / 40.11 | 0.93 / 0.99 |
| scalar-16 | 53.82 / 72.09 | 44.62 / 66.69 | 46.42 / 68.75 | 0.96 / 0.97 |
| path-1 | 16.87 / 22.48 | 15.21 / 22.14 | 18.48 / 27.69 | 0.82 / 0.80 |
| cloud-1 | 18.32 / 26.13 | 18.07 / 26.06 | 20.93 / 29.28 | 0.86 / 0.89 |

### First callback, median / p95 (µs)

| Case | Previous | Once | Pilot 6 | Once / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 14.56 / 22.08 | 12.99 / 15.96 | 15.19 / 21.86 | 0.86 / 0.73 |
| scalar-4 | 13.43 / 19.90 | 12.98 / 16.89 | 14.63 / 18.95 | 0.89 / 0.89 |
| scalar-8 | 16.78 / 22.93 | 12.97 / 18.91 | 15.29 / 20.67 | 0.85 / 0.91 |
| scalar-16 | 23.56 / 29.48 | 14.76 / 21.52 | 16.00 / 23.08 | 0.92 / 0.93 |
| path-1 | 16.87 / 22.48 | 15.21 / 22.14 | 18.48 / 27.69 | 0.82 / 0.80 |
| cloud-1 | 18.32 / 26.13 | 18.07 / 26.06 | 20.93 / 29.28 | 0.86 / 0.89 |

### Publish duration, median / p95 (µs)

| Case | Previous | Once | Pilot 6 | Once / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 7.94 / 11.57 | 6.62 / 9.91 | 4.82 / 9.85 | 1.37 / 1.01 |
| scalar-4 | 10.17 / 17.79 | 9.84 / 15.20 | 10.06 / 14.31 | 0.98 / 1.06 |
| scalar-8 | 19.05 / 26.86 | 14.16 / 23.26 | 13.10 / 20.69 | 1.08 / 1.12 |
| scalar-16 | 39.78 / 50.62 | 30.95 / 44.08 | 27.06 / 38.55 | 1.14 / 1.14 |
| path-1 | 14.37 / 18.75 | 12.22 / 14.27 | 11.90 / 13.85 | 1.03 / 1.03 |
| cloud-1 | 10.89 / 13.80 | 11.08 / 13.19 | 12.21 / 12.64 | 0.91 / 1.04 |

### CPU per publication, writer / combined (µs)

| Case | Previous | Once | Pilot 6 | Once / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 18.07 / 42.77 | 15.27 / 39.62 | 14.95 / 43.89 | 1.02 / 0.90 |
| scalar-4 | 19.80 / 126.05 | 19.37 / 121.92 | 19.30 / 138.60 | 1.00 / 0.88 |
| scalar-8 | 26.88 / 246.27 | 21.86 / 254.15 | 22.16 / 291.83 | 0.99 / 0.87 |
| scalar-16 | 46.10 / 532.78 | 38.52 / 525.21 | 34.83 / 621.00 | 1.11 / 0.85 |
| path-1 | 30.91 / 74.89 | 26.59 / 69.97 | 25.15 / 70.28 | 1.06 / 1.00 |
| cloud-1 | 87.32 / 455.24 | 48.68 / 416.04 | 48.54 / 412.20 | 1.00 / 1.01 |

### First to last callback, median / p95 (µs)

| Case | Previous | Once | Pilot 6 | Once / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |
| scalar-4 | 4.99 / 15.21 | 4.39 / 12.41 | 4.39 / 13.52 | 1.00 / 0.92 |
| scalar-8 | 10.25 / 19.41 | 10.59 / 23.38 | 10.48 / 21.38 | 1.01 / 1.09 |
| scalar-16 | 29.89 / 44.17 | 29.53 / 47.78 | 30.07 / 50.19 | 0.98 / 0.95 |
| path-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |
| cloud-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |

## Where the time went

[Initial timings](phases.csv) suggested reclaiming returns was cheaper
than submitting descriptors. [Three rotated blocks](pid.csv) repeated
the measurement with an extra control. In the one-snapshot implementation,
add `CHECK(getpid() > 0);` immediately before the live peer submission
to restore just the process ID query and a branch, keeping offset arithmetic
unchanged. The rows for each arm and case follow launch order.

For these diagnostics only, record steady-clock timestamps in a fixed
writer-local array after acquiring the payload record, after draining
all peers, before the submission loop, immediately before broadcast,
and after the write. Dump after joining the writer thread. Drop the 20
warmups and compute per-launch medians and inclusive p95 in nanoseconds.
The ledger interval includes history maintenance, which is inactive for
these volatile samples. Wall time includes any preemption. Use the same
eight- and sixteen-reader cases as the screen, in the orders ABC, CAB,
BCA for previous (baseprobe), once (savedprobe) and restored process ID
query (pidprobe). In the initial pass trace and oncetap denote previous
and once. Diagnostic runs are separate from the delivery comparison.

Median duration across three launch medians in µs follows.

| Readers | Method | Drain returns | Ledger | Submit | Broadcast |
| ---: | --- | ---: | ---: | ---: | ---: |
| 8 | Previous | 1.03 | 0.03 | 4.51 | 12.62 |
| 8 | Once | 1.13 | 0.03 | 0.55 | 13.39 |
| 8 | Once plus PID query | 0.92 | 0.03 | 4.19 | 12.35 |
| 16 | Previous | 1.76 | 0.03 | 9.11 | 25.80 |
| 16 | Once | 1.78 | 0.03 | 0.97 | 28.86 |
| 16 | Once plus PID query | 1.64 | 0.03 | 8.32 | 26.19 |

Restoring the query and branch brought back about 90% of the submission
cost removed at sixteen readers. The broadcast write dominates the
remaining measured time. These intervals cannot distinguish kernel work
from time the publishing thread spent off CPU.

## What changed

[The writer](../transport.cpp) validates an address in the local pool
before admitting a publication. In 52f98902c each reader submission then
called [local_pool_range](../../../src/agnocast_transport/src/agnocast.cpp)
again to encode the very same address. Each lookup rechecks the process ID
because an inherited mapping does not authorize a forked child to publish.

Take one snapshot under the writer mutex. Use its bounds for validation
and its base for all offsets in this publication. Likewise take one fresh
snapshot for a history replay. No range survives a call or crosses between
writers. The descriptor format, queue, credit limit, reaping, ordering of
releases and broadcast protocol remain unchanged.

## Reclamation

The writer drains returned offsets from each active reader, updates
ownership and hands a bounded batch of retired addresses to the RMW.
It then submits one descriptor per active reader. We also tested
interleaving collection and submission by moving each peer's collect
immediately before its submit and draining the ledger after broadcast.
That allowed the batch to include addresses retired during the current
history update and submission. It changed which publication pays for
destruction.

The [three-block screen](screen.csv) compared the previous broadcast
(current), one snapshot (once) and interleaving on top of it (fuse).
With sixteen readers, interleaving changed median last arrival from 47.25
to 46.29 µs and p95 from 64.30 to 67.19 µs. With eight readers the median
went from 21.30 to 27.80 µs. Keep the existing reclamation order.
The small screen did not show a consistent advantage to changing it.

## Reproduction

Use the [broadcast setup](../BROADCAST.md#reproduction) with the same
publication probe, extended driver and isolated kernel-free containers.
Use 52f98902c for current, this revision for once, and 3780a283f for
kernel. Run fanout in these six orders, where A is current, B is once and
K is kernel.

    ABK KBA BKA AKB KAB BAK

For the screen use the 8- and 16-reader scalar cases only and the orders
current/once/fuse, fuse/current/once, once/fuse/current. All comparison
runs use uninstrumented Release builds. Reader processes verify message
contents. The runner checks sample count, matching addresses and zero
reported physical reads per process. The CPU columns include validation.
The ratios divide the median across six launches for once by the
corresponding median for kernel. P95 uses inclusive per-launch quantiles.
First and last are ordered by callback time for each publication.

## Reliability

Ten rounds of the [integration checks](../FANOUT.md#reliability-and-reproduction)
passed on the one-snapshot build. Each round included 26 ROS delivery and
restart cases, ten multi-endpoint tests, and the local churn and credit
test. Coverage included held loans, delayed readers, writer death, nested
messages, shared views, and transient history replay. Idle checks with
one, four and twelve writers reported zero background voluntary context
switches and zero reads. These checks exercise the experiment on this
laptop. They do not qualify other kernels or sustained application load.
