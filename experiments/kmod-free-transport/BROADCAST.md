# Publisher fan-out on the kernel-free transport

Keep one broadcast per publication for this experiment. At eight readers
it cut median time to the last callback by 33% and writer CPU by 37%.
At sixteen readers it reduced median callback spread by 25 µs, but the
first callback arrived 6 µs later. A latency-sensitive subscriber that
previously received the first signal can lose out.

At sixteen readers the median last callback still trails kernel-backed
Pilot 6 by 22%. Combined CPU was 13% lower, while the writer alone used
38% more. For further work, measure queue submission and reclamation
separately from time spent waking readers inside the single write.

## Comparison

The [108 launch summaries](broadcast/comparison.csv) cover six orderings
on one laptop. Tables show the median across runs of each run's median,
inclusive p95 or CPU per publication. Each ratio divides the broadcast
result by Pilot 6. Lower is better. Only the scalar case varies fan-out.
These are separate-process probes, not a full application or endurance test.

### Last callback, median / p95 (µs)

| Case | Serial | Broadcast | Pilot 6 | Broadcast / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 14.94 / 22.65 | 13.24 / 18.87 | 15.24 / 21.14 | 0.87 / 0.89 |
| scalar-4 | 25.78 / 35.43 | 19.23 / 27.24 | 20.79 / 33.87 | 0.93 / 0.80 |
| scalar-8 | 41.87 / 55.39 | 28.11 / 41.93 | 26.40 / 39.05 | 1.06 / 1.07 |
| scalar-16 | 72.87 / 93.00 | 54.10 / 76.23 | 44.24 / 70.31 | 1.22 / 1.08 |
| path-1 | 18.33 / 26.98 | 16.53 / 22.73 | 18.63 / 26.69 | 0.89 / 0.85 |
| cloud-1 | 19.93 / 30.00 | 18.14 / 25.47 | 21.40 / 33.29 | 0.85 / 0.77 |

### First callback, median / p95 (µs)

| Case | Serial | Broadcast | Pilot 6 | Broadcast / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 14.94 / 22.65 | 13.24 / 18.87 | 15.24 / 21.14 | 0.87 / 0.89 |
| scalar-4 | 15.06 / 20.06 | 13.65 / 19.32 | 15.43 / 19.86 | 0.88 / 0.97 |
| scalar-8 | 15.13 / 20.96 | 16.36 / 21.87 | 16.37 / 20.07 | 1.00 / 1.09 |
| scalar-16 | 16.41 / 23.62 | 22.33 / 29.25 | 14.42 / 23.24 | 1.55 / 1.26 |
| path-1 | 18.33 / 26.98 | 16.53 / 22.73 | 18.63 / 26.69 | 0.89 / 0.85 |
| cloud-1 | 19.93 / 30.00 | 18.14 / 25.47 | 21.40 / 33.29 | 0.85 / 0.77 |

### Publish duration, median / p95 (µs)

| Case | Serial | Broadcast | Pilot 6 | Broadcast / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 6.71 / 10.85 | 6.17 / 10.75 | 4.32 / 9.74 | 1.43 / 1.10 |
| scalar-4 | 16.16 / 24.49 | 10.47 / 18.06 | 8.97 / 15.42 | 1.17 / 1.17 |
| scalar-8 | 29.98 / 42.39 | 18.31 / 27.36 | 14.21 / 19.80 | 1.29 / 1.38 |
| scalar-16 | 60.43 / 77.11 | 38.93 / 52.22 | 27.04 / 38.98 | 1.44 / 1.34 |
| path-1 | 15.15 / 18.83 | 14.06 / 15.67 | 12.87 / 15.10 | 1.09 / 1.04 |
| cloud-1 | 12.01 / 13.54 | 12.04 / 13.32 | 11.76 / 12.89 | 1.02 / 1.03 |

### CPU per publication, writer / combined (µs)

| Case | Serial | Broadcast | Pilot 6 | Broadcast / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 15.92 / 43.21 | 15.77 / 41.19 | 13.99 / 43.73 | 1.13 / 0.94 |
| scalar-4 | 25.39 / 141.98 | 19.44 / 124.19 | 18.26 / 145.48 | 1.06 / 0.85 |
| scalar-8 | 40.32 / 284.47 | 25.28 / 253.82 | 22.88 / 291.52 | 1.10 / 0.87 |
| scalar-16 | 68.48 / 596.39 | 46.03 / 543.69 | 33.32 / 622.05 | 1.38 / 0.87 |
| path-1 | 33.73 / 81.58 | 29.17 / 71.46 | 28.52 / 73.78 | 1.02 / 0.97 |
| cloud-1 | 41.78 / 412.38 | 40.04 / 417.07 | 49.68 / 419.19 | 0.81 / 0.99 |

### First to last callback, median / p95 (µs)

| Case | Serial | Broadcast | Pilot 6 | Broadcast / Pilot 6 |
| --- | ---: | ---: | ---: | ---: |
| scalar-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |
| scalar-4 | 10.96 / 18.59 | 4.14 / 11.44 | 5.28 / 16.65 | 0.78 / 0.69 |
| scalar-8 | 25.62 / 36.46 | 10.80 / 22.41 | 10.90 / 21.36 | 0.99 / 1.05 |
| scalar-16 | 56.67 / 71.33 | 31.46 / 49.33 | 29.31 / 51.71 | 1.07 / 0.95 |
| path-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |
| cloud-1 | 0.00 / 0.00 | 0.00 / 0.00 | 0.00 / 0.00 | — / — |

## Protocol

Previously each reader received an eventfd private to its connection.
The publisher enqueued one offset and wrote one eventfd, then moved on
to the next reader. Serial fan-out let the first reader start early.

In [the broadcast transport](transport.cpp) the writer distributes one
shared eventfd. Each reader adds its copy to its own epoll set with
`EPOLLET`. The writer submits offsets into the independent CAL queues,
then writes once if any reader was active. Both the CAL work and Linux
wakeup work still scale with readers. Only the number of writes becomes
constant. The public ROS interfaces, RMW, CIE and iceoryx2 are unchanged.

Four details matter for progress on this Linux host.

- The counter starts at one and stays readable. No receiver reads it.
  A write causes a wake for each registered epoll instance. Only the
  per-reader readiness record is consumed. The initial registration and
  replay for another reader can produce harmless empty takes.
- Readiness coalesces. After a take with unread offsets, the reader
  rechecks readiness locally with `EPOLL_CTL_MOD`. If it runs out of loan
  credits it removes its own registration, then adds it back on return.
  Other readers can still take and return messages independently.
- If the writer exits before its write, the pidfd handler checks for
  committed offsets and rearms locally. This recovers committed samples.
  Fan-out is not atomic. A writer dying partway through the submissions
  can leave some queues without that publication.
- Older readers drained the counter. The new transport uses a separate
  route prefix to keep them out. It requires matching builds. A failed
  broadcast write cannot be ignored. Interrupted writes retry, and
  other errors including the theoretical eventfd counter saturation
  fail a consistency check.

These checks exercise Linux eventfd wakeups with a permanently readable
counter on this kernel. Repeat the burst, idle, delayed-reader and crash
tests on other target kernels before relying on this behavior.

## Notification timing

[Diagnostic runs](broadcast/pulses.csv) use three blocks at four and eight readers
and a separate three-block pass at sixteen.
A steady clock brackets each writer eventfd write. The issue gap is the
last write start minus the first write start. The window extends through
the end of the last write. These are userspace timestamps, so they include
time descheduled inside a write. They cannot show when Linux woke an
individual task inside a broadcast. No per-reader write order exists for
the broadcast.

| Readers | Method | Before first write | Issue gap | Write window | First to last callback |
| ---: | --- | ---: | ---: | ---: | ---: |
| 4 | Serial | 1.76 | 9.35 | 12.80 | 10.47 |
| 4 | Staged | 3.07 | 7.58 | 10.26 | 7.97 |
| 4 | Broadcast | 3.70 | 0 | 5.78 | 4.40 |
| 8 | Serial | 2.18 | 24.30 | 27.28 | 26.47 |
| 8 | Staged | 5.72 | 19.81 | 22.98 | 21.39 |
| 8 | Broadcast | 7.31 | 0 | 14.22 | 11.69 |
| 16 | Serial | 2.82 | 52.26 | 55.52 | 55.42 |
| 16 | Staged | 10.56 | 43.35 | 46.07 | 47.29 |
| 16 | Broadcast | 11.77 | 0 | 25.55 | 29.64 |

Times are medians in µs. The serial publisher's last signaled reader
was last into the callback on 2,722 of 3,000 four-reader publications
and 2,367 of 3,000 eight-reader publications. The first signaled reader
was first into the callback on 2,740 and 2,692 respectively. For the
single write, both match counts in the CSV are inapplicable (zero).

At sixteen readers, the serial publisher signaled the last callback's
reader last 2,361 times in 3,000 publications. The first signal matched
the first callback 2,456 times. Broadcasting added about 9 µs before the
first write and shortened the write window by about 30 µs. The single
write still took 25.55 µs at the median.

## Alternatives

[Four uninstrumented blocks](broadcast/wide.csv) compared serial, staged, broadcast
and kernel-backed endpoints. Staging all enqueues before writing each
reader's individual eventfd delayed the first callback without improving
the last arrival. At eight readers, staged last arrival was 41.24 µs at
the median versus 40.74 serial and 28.84 broadcast. First arrival was
18.32, 14.41 and 17.13 µs respectively.

[Four more paired blocks](broadcast/early.csv) tried a dedicated signal for the
first connection immediately after submitting its offset, then one
broadcast for the rest. At eight readers this reduced median first arrival
from 16.66 to 12.12 µs but increased last arrival from 27.89 to 30.78 µs
and p95 from 42.41 to 45.13 µs. It gave one connection implicit priority.
Keep a single broadcast for the experiment.

## Reproduction

Follow the [publication setup](PUBLICATION.md#measurement) and use the
current Python runner across all libraries. Serial uses ebfa80192.
Candidate uses the broadcast transport. Kernel uses 3780a283f and the
extended 3.0.0 driver (EC5AE9753A89A370697274E). Only kernel runs get the
device. Each launch uses a fresh container, matching endpoints and the
same installed C++ publication probe. These are separate processes with
standalone CIE, the same heap hook and no explicit affinity tuning.

Run `python3 "$EXP/ros/publication.py" "$PROBE" fanout` for each arm using
the six orders in the publication setup. Int64 uses depth eight, 500 Hz,
20 warmups and 1,000 measured samples with 1, 4, 8 and 16 readers. Path
and shared PointCloud2 retain their single-reader controls. The optional
`wide` mode selects only the four- and eight-reader cases. The first and
last callback times are measured from publish entry. Spread is calculated
per message before taking percentiles. CPU includes payload validation.

For diagnostic timing only, include `ros/pulse.hpp` from transport.cpp
in a disposable build. Add a `PulseTrace trace;` data member to Writer
and call `trace.dump();` after joining the writer thread. For broadcast
replace the live `broadcast(signal)` with `trace.pulse(signal, 0)`.
For serial, record the reader PID once per connection using SO_PEERCRED on
the accepted socket. Move the live notify from Outgoing::submit to
immediately after each successful submit in Writer::publish and use
`trace.pulse(peer.data, peer.creds.pid)`. For staged, put those writes in
a second loop over the same active connections. Keep history replay
notifications separate. Rebuild with colcon and run `pulse` for four and eight readers
or `pulse16` for sixteen. The diagnostic helper holds at most 16,384 writes for a single
probe publisher. Match PIDs inside one container. The four- and eight-reader
builds inlined the helper fields and methods in Writer. No timestamps inside
the transport are enabled in the main timing comparison.

## Reliability

The broadcast candidate passed 370 [integration
trials](FANOUT.md#reliability-and-reproduction) across ten rounds. These include
delayed and stopped readers, multiple writers, late joins, held loans,
crash recovery and replacement. The three idle probes recorded zero
background voluntary switches and zero reads with one, four and twelve
writers. In a separate fault build replace `if (submitted) broadcast(signal);`
with `if (submitted) _exit(86);`. Run `ros/silent.py` from the overlay as
in [the handoff experiment](HANDOFF.md#reliability-checks), then repeat
with `--batch` for eight readers. Both sets of 20 exits passed. Each
reader verified the committed sample, removal of the writer and the
loan contents after exit. The final check required cleanup of all
experiment connection names.
