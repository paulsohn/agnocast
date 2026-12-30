# Publication bookkeeping in the kernel-free transport

Keep the reclamation queue in the experiment. Kernel-backed Pilot 6 remains
the faster choice for delivery in every live case measured here.

At depth 4,096 with one active reader, median publish time fell from 11.02
to 3.42 µs, close to the kernel's 3.30 µs. Median delivery fell 27%, p95
fell 19% and combined CPU fell 12%. All six blocks improved on all three
measures. The remaining delivery gap warrants tracing the path from
notification to callback. These measurements alone cannot assign it to
scheduling, the transport or the executor.

At depth eight, delivery and combined CPU changed little. One-reader
Int64 publish time rose from 3.53 to 4.40 µs at the median and from 8.52
to 9.88 µs at p95. Cloud total p95 rose from 83 to 120 µs. Individual
cloud runs varied widely across all arms (76–183 µs previous, 71–186 µs
updated and 60–161 µs kernel). The delivery-only cloud p95 improved in
five of six blocks. Keep preparation and delivery separate when interpreting
this result.

## Reliability

Ten passes of the integration checks completed on the updated userspace
build. All 360 trials passed, including independent progress with a stopped
reader, overflow, 5,000 outstanding loans, writer and reader crashes,
writer replacement, local churn, nested messages and shared cloud views.
No connection names remained after the checks. All 144 timing cases passed
their applicable delivery, address and physical-read checks. These checks
cover short runs on one Ryzen 9 8940HX laptop running Linux 7.0.0-44-generic.

## Results

The first three CPU and publish rows have no readers. The deep live row
uses a different rate and durability from the ordinary one-reader row.
Compare across columns within a row.

### Delivery, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 24.18 / 43.06 | 23.32 / 44.99 | 15.57 / 19.91 | 1.50 / 2.26 |
| Int64, four | 43.57 / 53.86 | 44.92 / 55.32 | 19.56 / 31.27 | 2.30 / 1.77 |
| Path | 43.16 / 50.06 | 43.97 / 51.04 | 18.68 / 28.14 | 2.35 / 1.81 |
| Cloud | 48.14 / 56.55 | 46.94 / 53.09 | 20.74 / 31.30 | 2.26 / 1.70 |
| Int64, deep | 28.41 / 37.41 | 20.61 / 30.25 | 15.99 / 23.28 | 1.29 / 1.30 |

### CPU per publication, sender / all processes (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.91 / 0.91 | 0.90 / 0.90 | 1.99 / 1.99 | 0.45 / 0.45 |
| Depth 256 | 1.18 / 1.18 | 0.86 / 0.86 | 1.55 / 1.55 | 0.56 / 0.56 |
| Depth 4,096 | 5.21 / 5.21 | 0.61 / 0.61 | 1.54 / 1.54 | 0.40 / 0.40 |
| Int64, one | 21.34 / 70.53 | 24.56 / 69.78 | 17.01 / 44.59 | 1.44 / 1.57 |
| Int64, four | 41.35 / 250.78 | 41.59 / 251.53 | 16.35 / 142.37 | 2.54 / 1.77 |
| Path | 41.76 / 113.48 | 39.13 / 114.19 | 30.17 / 76.91 | 1.30 / 1.48 |
| Cloud | 54.58 / 472.93 | 60.70 / 470.24 | 54.26 / 424.52 | 1.12 / 1.11 |
| Int64, deep | 21.98 / 59.99 | 14.09 / 52.78 | 7.05 / 30.76 | 2.00 / 1.72 |

### Publish, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Depth 1 | 0.73 / 0.74 | 0.70 / 0.72 | 1.79 / 1.82 | 0.39 / 0.40 |
| Depth 256 | 1.03 / 1.05 | 0.70 / 0.71 | 1.41 / 1.50 | 0.49 / 0.47 |
| Depth 4,096 | 5.00 / 5.40 | 0.49 / 0.51 | 1.39 / 1.55 | 0.35 / 0.33 |
| Int64, one | 3.53 / 8.52 | 4.40 / 9.88 | 7.01 / 9.41 | 0.63 / 1.05 |
| Int64, four | 12.40 / 19.37 | 12.36 / 18.46 | 7.16 / 14.86 | 1.73 / 1.24 |
| Path | 11.33 / 15.72 | 11.39 / 16.29 | 13.10 / 18.25 | 0.87 / 0.89 |
| Cloud | 10.86 / 12.64 | 9.87 / 12.42 | 10.35 / 12.68 | 0.95 / 0.98 |
| Int64, deep | 11.02 / 12.37 | 3.42 / 3.72 | 3.30 / 3.66 | 1.04 / 1.02 |

### Total, median / p95 (µs)

| Case | Previous | Updated | Kernel | Updated / kernel |
| --- | ---: | ---: | ---: | ---: |
| Int64, one | 25.82 / 43.91 | 24.65 / 46.57 | 18.03 / 22.18 | 1.37 / 2.10 |
| Int64, four | 44.19 / 55.81 | 45.50 / 56.67 | 21.07 / 33.44 | 2.16 / 1.69 |
| Path | 49.92 / 61.02 | 50.19 / 61.86 | 26.14 / 35.57 | 1.92 / 1.74 |
| Cloud | 67.54 / 83.22 | 65.56 / 119.82 | 46.05 / 141.75 | 1.42 / 0.85 |
| Int64, deep | 28.84 / 37.88 | 21.02 / 30.64 | 16.39 / 23.67 | 1.28 / 1.29 |

## What changed

The previous publisher walked every outstanding payload on every publish
to find up to three reclaimable addresses. With transient-local history it
visited the entire retained prefix even when none of it could be freed.

[Ledger](transport.cpp) gives each publication an initial claim for fan-out.
History and individual connections acquire their own claims. The final
release appends the record once to a FIFO, whether it came from eviction,
a normal return, peer death or history retirement. Under the writer mutex,
each collection pops at most MAX_RELEASE_NUM addresses. The RMW still owns
typed destruction. Metadata has stable addresses and stays at the writer's
high-water mark for reuse. On this host 4,096 live records take about
128 KiB plus container overhead, history pointers and connection state.
This trades retained metadata for bounded collection work. Submitting to
all readers still costs work proportional to fan-out.

## Measurement

All arms use the same C++ probe, Lyrical overlay, standalone callback
isolated executor, heap hook and machine. The kernel control uses Pilot 6
at 3780a283f with extended driver 3.0.0, srcversion
`EC5AE9753A89A370697274E`. The normal driver path was built with the
experiment option off. Only the kernel containers received the device.
The previous and updated userspace libraries share a release build of the
same iceoryx2 CAL adapter. C++ builds used Clang 21 Release (-O3).
Each process verifies its RMW and checks that the userspace pool marker and
device presence are mutually exclusive. This compares complete endpoints,
including the different pool initialization and match-count paths.

[Raw block summaries](publication.csv) use old for d078f5b26, new for the
ledger and kernel for driver-backed rmw_agnocast. Each block runs all three
arms in sequence. The six orders are old/new/kernel, kernel/new/old,
new/kernel/old, old/kernel/new, kernel/old/new and new/old/kernel. The deep
live case uses a separate pass with that same order. Rows report per-run
median and inclusive p95 in microseconds. Tables summarize each metric
by its median over runs. Ratios divide those medians. No CPU affinity,
frequency limits or idle-state restrictions were applied by the runner.

- **Publish** measures the call to publish an already filled loan.
- **Delivery** runs from just before that call to callback entry, taking
  the last arrival for fan-out. **Total** starts before borrowing.
- **CPU** is the sum of process CPU times over the measured interval,
  divided by publications. It includes the sender, all reader processes,
  their workers and payload validation. It excludes startup and teardown.
  Cloud validation reads every byte and can dominate this number.
- Every reader checks sequence and contents. The runner compares the
  scalar object, Path pose array or cloud data address against the
  publisher for every sample. Cloud publication requires try_reserve
  and the reader requires try_share. A mismatch or physical read during
  the guarded interval fails the run. The guard reads /proc/self/io from
  midway through warmup to measurement end. Output files use /dev/shm.

Publisher-only cases send 8,000 Int64 samples as fast as possible after
filling transient-local history and warming for another 128 publications.
The live volatile cases use depth eight and discard 20 warmup messages.
They cover Int64 with one or four readers at 500 Hz, a Path with 128 poses
and 80-byte nested strings at 200 Hz and a 1 MiB PointCloud2 at 100 Hz.
Each measures two seconds of scheduled publications. The additional live
case retains 4,096 Int64 samples with one reader, warms for 4,200 messages
and measures 2,000 at 2 kHz. These are focused transport checks. They do
not measure a full Autoware graph or original Agnocast client.

## Repeating the comparison

Follow the [overlay setup](README.md#reproduce-the-integration-checks).
Build the adapter with `cargo build --offline --release --target-dir target`
in the configured B build directory and point AGNOCAST_IOX_ARCHIVE at
`target/release/libconnection_probe.a`. Build both userspace revisions
against that archive. Keep the prior libagnocast.so in a separate directory.
Build the default transport and RMW separately for the kernel control.
Use the same installed probe for every arm. Put each selected library
directory before the underlay on LD_LIBRARY_PATH. Set AGNOCAST_HOOK,
ROS_DOMAIN_ID, ROS_DISABLE_LOANED_MESSAGES=0 and RMW_IMPLEMENTATION as
in the integration checks. Use a fresh private container per arm and
check driver identity and deferred history before the kernel runs.

```bash
python3 "$EXP/ros/publication.py" "$PROBE" check
python3 "$EXP/ros/publication.py" "$PROBE" all
python3 "$EXP/ros/publication.py" "$PROBE" deep
```

PROBE is the absolute path to install/iox_ros_checks/bin/publication.
The check mode uses short runs for readiness. The other modes print the
CSV columns from case onward. Keep the block number and arm alongside
each summary. The added deep mode also checks the loaded library paths.
