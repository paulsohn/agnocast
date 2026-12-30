# Kernel-free transport on Autoware

The [replay follow-up](../REPLAY.md) fixes the two contract failures
reported below. All timings and failure analyses here describe the
earlier build at b07c5aafd.

Keep the iceoryx2 adapter experimental. All 56 timed launches met their
application checks, but the wider ROS tests still expose differences in
durable replay and graph readiness. Kernel-backed Pilot 6 is the control
throughout. Both arms run rmw_agnocast with the same application code.

- **First frame.** In all 16 road runs the first cloud was the slowest.
  Its latency rose by about 6.5 ms without the driver on both grids.
  No workload reads reached physical storage in qualification or timing.
  Page faults, mapping and allocator setup remain possible contributors.
- **Later frames.** Both crop pipelines and complete three-LiDAR sets
  were faster here. The gain mostly disappears when synchronization waits
  for a missing sensor or the consumer falls behind. On both road grids,
  cloud p95 improved, while whole-replay tracker p95 changed by under 2%.
  Excluding the first 32 groups changes some of the small differences,
  including the direction of the coarse tracker median.
- **CPU.** Aggregate launch CPU ranged from 0.992× to 1.047× the control.
  These data do not establish a CPU saving.

## Matched application runs

Each latency cell shows median / p95 latency in milliseconds. Each statistic
is the median of four per-launch values. Ratios divide the kernel-free
result by the kernel-backed Pilot 6 result. Smaller is better. CPU is
a single ratio for the whole launch, repeated for each stage. The four
blocks on one laptop describe these runs and cannot establish equivalence.

| Case | Metric | Kernel-free | Pilot 6 | Latency ratio | CPU ratio |
| --- | --- | ---: | ---: | ---: | ---: |
| crop-branched-50 | -tap | 0.276 / 0.304 | 0.314 / 0.547 | 0.877 / 0.556 | 1.043 |
| crop-branched-50 | delivery | 0.439 / 0.479 | 0.489 / 0.829 | 0.899 / 0.577 | 1.043 |
| crop-straight-50 | delivery | 0.276 / 0.372 | 0.303 / 0.563 | 0.910 / 0.660 | 0.992 |
| road-coarse | cloud | 6.755 / 8.331 | 6.985 / 10.100 | 0.967 / 0.825 | 1.014 |
| road-coarse | cluster | 23.017 / 29.101 | 23.546 / 29.316 | 0.978 / 0.993 | 1.014 |
| road-coarse | private | 2.575 / 4.144 | 2.680 / 5.317 | 0.961 / 0.779 | 1.014 |
| road-coarse | readable | 2.402 / 3.121 | 2.504 / 5.056 | 0.959 / 0.617 | 1.014 |
| road-coarse | tracker | 26.186 / 32.732 | 26.851 / 33.152 | 0.975 / 0.987 | 1.014 |
| road-fine | cloud | 5.534 / 6.803 | 5.639 / 8.093 | 0.981 / 0.841 | 1.023 |
| road-fine | cluster | 50.821 / 72.170 | 51.963 / 71.912 | 0.978 / 1.004 | 1.023 |
| road-fine | private | 2.153 / 3.137 | 2.185 / 4.649 | 0.985 / 0.675 | 1.023 |
| road-fine | readable | 2.004 / 2.534 | 2.040 / 4.286 | 0.983 / 0.591 | 1.023 |
| road-fine | tracker | 53.225 / 75.311 | 54.282 / 75.444 | 0.981 / 0.998 | 1.023 |
| sync-fast | all | 21.934 / 41.115 | 22.608 / 42.182 | 0.970 / 0.975 | 1.016 |
| sync-fast | full | 1.638 / 2.709 | 2.770 / 3.808 | 0.592 / 0.711 | 1.016 |
| sync-fast | partial | 40.979 / 41.312 | 41.788 / 42.245 | 0.981 / 0.978 | 1.016 |
| sync-nominal | all | 22.057 / 41.131 | 22.611 / 42.228 | 0.976 / 0.974 | 1.029 |
| sync-nominal | full | 1.677 / 2.833 | 2.835 / 3.835 | 0.591 / 0.739 | 1.029 |
| sync-nominal | partial | 40.993 / 41.217 | 41.695 / 42.300 | 0.983 / 0.974 | 1.029 |
| sync-pressure | all | 339.963 / 580.746 | 336.859 / 577.641 | 1.009 / 1.005 | 1.047 |
| sync-pressure | full | 327.258 / 556.570 | 324.144 / 553.438 | 1.010 / 1.006 | 1.047 |
| sync-pressure | partial | 352.667 / 581.959 | 349.574 / 578.820 | 1.009 / 1.005 | 1.047 |

### First sample and subsequent traffic

Here **each pair** is kernel-free / Pilot 6, in milliseconds. The first
sample starts with traffic, excluding launch and discovery. The later
window starts at index 10 for crop, 2 for full sync sets and 32 for road
replay. The [per-launch breakdown](startup.csv) includes maxima and
their indices. These are the same processes as the table above.

| Case | Metric | First sample | Later median | Later p95 |
| --- | --- | ---: | ---: | ---: |
| crop-branched-50 | delivery | 4.867 / 3.617 | 0.439 / 0.489 | 0.479 / 0.829 |
| crop-straight-50 | delivery | 2.774 / 2.419 | 0.276 / 0.303 | 0.372 / 0.563 |
| road-coarse | cloud | 27.926 / 21.480 | 7.031 / 7.032 | 8.152 / 8.708 |
| road-coarse | tracker | 48.384 / 42.177 | 28.626 / 27.853 | 32.658 / 33.028 |
| road-fine | cloud | 28.310 / 21.718 | 5.575 / 5.683 | 6.503 / 7.009 |
| road-fine | tracker | 92.836 / 86.038 | 55.600 / 56.980 | 75.199 / 74.813 |
| sync-fast | full | 21.857 / 18.232 | 1.638 / 2.770 | 2.709 / 3.808 |
| sync-nominal | full | 21.118 / 17.989 | 1.677 / 2.835 | 2.833 / 3.835 |
| sync-pressure | full | 21.253 / 18.060 | 327.258 / 324.144 | 556.570 / 553.438 |

## Evidence

- [Process I/O](guard.csv) and [mapped library hashes](libraries.csv).
  Rounds 4 and 5 are warmup and qualification. Rounds 10–13 correspond
  to measured blocks 1–4. Bootstrap reads precede workload accounting.
- [Contract outcomes](contracts.csv) in order of investigation. The
  columns follow the RPC fix, local join, graph-only counts, capped
  counts and the repeat with automatic device selection.

## Reliability

This is an experimental comparison. The kernel-free implementation still
fails two Pilot 6 contracts and should stay on its own branch.

The [RMW tests](../../../src/rmw_agnocast/test) ran sequentially under
Lyrical, with the hook and no device in a private container. The runner
checked for device absence instead of requiring access. The original
C++ expectations remained in force. On the first broader check, 24 of 47
contracts passed **after** fixing the initial RPC response race. The final
result was 45 of 47 twice with no skips. The kernel control passed the five
targeted checks for history, rosout, deadline, late reply and concurrent
clients. Only the kernel-free build ran the full 47 here.

### Failure analysis

- **Service startup.** The first three-LiDAR launch timed out waiting
  for discovery. The component manager constructed its first crop node
  but the launcher never got the load response. A trace found zero
  active readers on the newly created per-client reply writer. Sending
  a volatile response before the handshake discarded it. Private RPC
  sends now check for a registered reader when none is connected.
  They wait for the control thread for at most one second if a reader
  has already announced itself. A client which exits during setup can
  still cause a timeout. This wait does not apply to topic publication.
- **Local first sample.** A constructor used to return before earlier
  local peers could exchange descriptors. Several tests immediately
  published a volatile message and missed it. LocalJoin registers before
  discovery. The later constructor waits for earlier local peers on its
  route to acknowledge the connection or leave. It times out after two
  seconds. Readers ignoring local publications opt out. Already connected
  routes do no extra work per sample. The additional reader identity in
  the handshake requires matching experiment builds on both sides.
- **QoS.** The kernel's durable KEEP_ALL reader sentinel requested
  UINT32_MAX descriptors per writer. Each kernel-free writer has its
  own queue. The experiment requests the largest supported writer
  history of 65,536 slots per connection, leaving bounded admission and
  excess-sample loss reporting to the RMW. This costs more metadata for
  small histories. The two backends still have different replay ordering.
- **Discovery.** Using graph counts alone passed the immediate rosout
  check but counted a suspended writer that had never answered its
  handshake. That broke the independent progress test. Counting only
  connections included deadline-incompatible peers. The experiment now
  caps compatible graph counts by connected route counts. This is an
  upper bound on the intersection, not an identity-level match. In a
  mixed graph an incompatible connected peer and a still-connecting
  compatible peer can still yield a premature match.

### Open contracts at measurement time

1. **history** failed in all twelve focused repeats. With a two-sample
   total budget a late reader must retain the first writer's first and
   second messages. The second writer's message (named `overflow` by
   the test) can arrive in either position. All four additional payload
   traces showed this. Per-writer FIFO and reporting one excess sample
   do not establish a global publication order. No total order across
   writers is claimed for this experiment. Designing ordered replay or
   defining a narrower contract is an open decision.
2. **rosout** received the fresh record and excluded the expired record.
   The second late reader queried its match count immediately and saw
   zero. A diagnostic version allowing up to two seconds for discovery
   passed the complete delayed-take expiry check. The original count
   expectation remains unsatisfied.

### Additional checks

Ten rounds of [integration checks](../FANOUT.md#reliability-and-reproduction)
passed, 370 trials including a stopped writer, stalled consumers, held
loans, returns under pressure, restart, history and private and shared
buffer paths. Three idle checks with one, four and twelve writers observed
zero background voluntary context switches and zero reads.

The [recovery fixture](../../../qualification/reliability/recovery/crash.py)
completed 2,048 writer replacements with 256 KiB samples, checked held
loans after publisher removal, and passed the owner and reader death
cases. The named-pool removal scenario does not apply to memfd mappings
and was omitted. This is not an endurance or full gateway qualification.

To repeat the suite, configure the transport with AGNOCAST_IOX_ARCHIVE,
build the RMW with BUILD_TESTING=ON and source the resulting Lyrical
overlay in a fresh container without the device. Set AGNOCAST_HOOK to the
absolute hook path. The application probe uses the same hook. Run

```bash
ctest --test-dir build/rmw_agnocast -j1 --output-on-failure
```

For diagnosis, repeat the history case with the expected and received
strings printed before the equality check in qos_contract_check.cpp.
For rosout, in a separate test build wait up to two seconds for the
delayed reader's first publisher match instead of testing immediately.
Keep the original run as the conformance result.

## How to repeat this focused comparison

Use the [application layer](../../../qualification/benchmark/README.md)
on Linux with ROS 2 Lyrical. Start from the same Buffer-aware Autoware
application build for both treatments. In the private experiment workspace
the shared input was the previously built full6-B install tree. The
[runner](../../../qualification/benchmark/runner/application) calls the
standalone RMW stack `p5` for historical reasons. Neither treatment
used Pilot 5.

1. Copy the application runner to a private work directory. Provide
   its rootfs, image and road-prefix inputs and the external recording.
   Make two copies of the B overlay under `ros/ws/install` and
   `kernel-control/ws/install`. In each copy replace the transport
   and RMW libraries with the respective Release libraries. Use the
   [kernel-free build](../README.md#reproduce-the-integration-checks)
   here and 3780a283f for kernel-control. Keep the generated message
   support libraries, rcl, rclcpp, hook, CIE and application binaries
   identical. Use the extended 3.0.0 driver EC5AE9753A89A370697274E only
   for kernel-control. Isolate each launch with private IPC and networking.
2. Stage the runtime using [Snapshot](../../../qualification/benchmark/tools/residency.py)
   on a private host tmpfs. Copy the recording and index with hash
   verification. Put logs and MCAP output in tmpfs too. Use the
   [I/O guard](../../../qualification/benchmark/tools/io_guard.py) as
   container PID 1. Check device exposure in the child before starting
   the graph. Verify the mapped libraries against the selected install
   tree with graph.py. The build manifest in this directory identifies
   the libraries by SHA-256.
3. Use the existing `SOURCE_LOAN=1`, `APP_CASE=C`, `STARTUP=traffic`,
   `P6_VIEWS=1` and `P6_CACHE=0` paths. In bench/work set
   `ROS_DISABLE_LOANED_MESSAGES=0` for the sync case as well as crop.
   The road launcher enables loans for the LiDAR source, crops and
   synchronizer individually. Require direct source construction and
   successful shared-view capture by the handoff probe. Leave unrelated
   road nodes on their original settings.
4. Run the following workloads in order for block 1 and 3, in reverse
   for block 2 and 4. Alternate which backend goes first after each
   workload, starting kernel-free in odd blocks and kernel in even blocks.
   Use graph.launch with the selected overlay as `p5` and frames=60.
   Warm and qualify each backend and workload first with frames=6
   (short road replay). Only warmup permits physical reads. Repeat an
   I/O-contaminated launch with new processes. Fail on graph errors,
   UDP errors, writes, suspension or driver mismatch.

       crop-straight-50 crop-branched-50 sync-nominal sync-fast
       sync-pressure road-coarse road-fine

The [launch data](graph.csv) use ros for kernel-free and kernel-control
for Pilot 6. Crop measures the final sink and, on the branched graph,
the intermediate tap after ten of sixty frames. Sync verifies 24 sets
and excludes the first two. Full sets use three sensors. Partial sets
intentionally wait for a missing sensor. Pressure adds a slow consumer.
Road uses 152 groups per run including startup. The source clock starts
before construction for cloud, cluster and tracker, and after preparation
for the readable and private handoff timestamps. The checker verifies
the recorded cloud payloads, timestamps and stage coverage before removing
each bag. CPU seconds are aggregate child usage for the launch including
startup and verification. Peak child RSS is not total graph memory.

### Fixture issues found during preparation

The optional crop runner's legacy `--host-loan` check expected a log
line for 59 filter loans. Neither backend emitted it with the B build.
Use the B application's ordinary output loans, reservation and shared
input support with the standard `--host-view` runner. This does not
prove zero private copies on every edge. The road handoff explicitly
rejects a missing shared view. Setting loans globally for unrelated
road nodes also exposed a missing legacy `share_dispatched_loan` symbol
in the cached gyro odometer library on both stacks. The comparison uses
the original per-process road settings. These preparation failures are
excluded from timing.
