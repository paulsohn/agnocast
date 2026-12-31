# Pilot 6 benchmark sources and launch files

Start with the [portable processing patch](patches/portable-processing.patch), the
[standard publisher loans](patches/publisher-loans.patch) and the [Buffer changes](patches/buffer-aware.patch).
Compare U, P, L and B in the **apps** rows of [combined.csv](../performance/combined.csv).
The **graph** rows retain an earlier application configuration and have
different source and sink behavior. Comparing graph to B changes more than
the middleware.

## Run a local comparison

Start in `qualification/benchmark` in a full Git clone. Choose the smallest
layer that answers your question. Each build includes the preceding layers. Each run selects one layer.

| Layer | Workloads | Additional inputs |
|---|---|---|
| middleware | Scalar, IMU, 512-pose Path, 64 KiB and 4 MiB Image | Standalone CIE, fetched by the helper |
| application | Universe crop, branched crop and synthetic three-LiDAR synchronization | Two Git snapshots and one small release archive |
| replay | Recorded LiDAR through three crop components, synchronization and handoff | Sample bag and map, or verified prepared data |
| replay with `--full-road` | Adds fine and coarse clustering, tracking, gyro odometry, stop filtering and MCAP readback | Additional ROS packages and more RAM |

**Reading results needs no ROS installation.** The first command verifies
the runner archives and recalculates the published aggregates. The second
prints the current comparison CSV. Local runs write to a new directory.
They never replace the published results.

```bash
./benchmark check
./benchmark report > /tmp/pilot6-published.csv
python3 -B test_helper.py
```

### Benchmark container on a Linux host

**Ubuntu 24.04 with Jazzy installed is a suitable Docker host.** The recorded
Pilot 6 runs used an Ubuntu 24.04 host kernel with Ubuntu 26.04 and ROS 2
Lyrical userspace mounted into Docker. The helper builds a dedicated
image from a pinned [official ROS base](tools/Dockerfile) and current apt
packages. Package versions can differ from the historical filesystem.
Jazzy stays on the host. The benchmark applications require Lyrical.

Use local Docker Engine on Linux amd64 and a dedicated full Git clone.
Allow space for the image (about 7 GB here), build cache and colcon outputs.
A linked worktree points to Git metadata outside the mount. A shallow
clone may lack the original Agnocast commit. Avoid reusing a checkout
with an existing Jazzy build. Run these commands on the **host** from
`qualification/benchmark`. You need Python 3 and access to Docker.
Leave the host driver alone during preparation.

```bash
./benchmark container build
./benchmark container check
./benchmark container shell
```

The image build sends only the Dockerfile. The check runs offline without
a driver, verifies the ROS packages, shared memory, locked memory limit,
Git history and archived results. The shell starts at `/pilot` with Lyrical
sourced. It has network access for fetching dependencies. Pass `--offline`
to use loopback only. Use `--image NAME` on all three commands to select
a different local tag.

Inside the **preparation shell**, follow the tutorial from
[dependency checks](../../TUTORIAL.md#get-the-source-and-check-dependencies)
through [building the overlay](../../TUTORIAL.md#2-build-the-overlay-and-the-worked-example).
Skip the tutorial clone and use `cd /pilot` as the checkout root.
The image already includes the Lyrical toolchain, Rust and replay packages.
Then run the following for a middleware comparison.

```bash
cd /pilot/qualification/benchmark
./benchmark build-heaphook
./benchmark prepare --native
./benchmark build
exit
```

For application or replay workloads, also follow the preparation and
build steps for the desired layer below **before exiting**. Run smoke
checks in the runtime shell. For replay add `--data "$HOME/autoware_data"`
to the host's `container check` and `container shell` commands. The input
directory mounts read-only at `/data`. Use `--autoware-data /data` inside
the container.

Each shell starts a fresh container as your host UID and GID. Changes in
`/pilot` persist in the host clone, including the container home under
`build/container-home`. Store workspaces and results there or elsewhere
under `/pilot`. Files under `/tmp` disappear on exit. The next shell sources
the local overlay and uses its schema catalog when present.

For Agnocast, build and manually activate the matching module **on the
host** following the [driver instructions](../../TUTORIAL.md#build-and-load-the-pilot-driver).
Wait for other Agnocast users to exit. Then open one runtime shell from
the host and run the whole comparison in that container.

```bash
./benchmark container shell --with-driver
```

Inside the **runtime shell** run the delivery check.

```bash
cd /pilot/qualification/benchmark
./benchmark smoke --middleware coupled,split,rmw_agnocast,rmw_cyclonedds_cpp,rmw_zenoh_cpp,zenoh_shm
```

The runtime option checks that the driver is idle, passes `/dev/agnocast`
and its group, and limits networking to loopback. Each container has
private IPC, 4 GiB of shared memory and a 512 MiB per-process memlock
allowance. The helper leaves host settings unchanged. For a Cyclone DDS
or Zenoh comparison without Agnocast, use `container shell --offline`.
The [timing checks](#collect-and-read-a-comparison) still apply.

### Prepare the middleware layer

Follow the [driver instructions](../../TUTORIAL.md#build-and-load-the-pilot-driver)
on the **host** or inside the VM. With the running kernel's headers,
`make`, a compiler and `modinfo` installed, run once from this directory.

```bash
./benchmark build-driver
```

The command builds `build/module/agnocast.ko` under the checkout root as
your regular user. To keep separate builds, pass `--output DIRECTORY`.
Activate the module manually as described in the tutorial. Skip this step
if you already verified the matching driver. The benchmark requires deferred
history support for Pilot 6, so [compatibility mode](../../TUTORIAL.md#compatibility-mode)
is insufficient.

Build the heap hook in the same Lyrical environment as the ROS overlay
and applications. For Docker this means inside the container. Run from
the benchmark directory without `LD_PRELOAD`. Skip this command if you
already built the hook from this checkout.

```bash
./benchmark build-heaphook
```

This uses Cargo and the [locked dependencies](tools/heaphook/Cargo.lock).
Use `--offline` with cached crates. No Agnocast package is required.
The default output is `build/libagnocast_heaphook.so` at the checkout root.
To compare builds, use `--output DIRECTORY` and pass the resulting library
path to `smoke` and `run` with `--hook`. Existing libraries are never
overwritten. Timed comparisons using Agnocast record the hook SHA-256
in `plan.json`.

Follow the [tutorial](../../TUTORIAL.md) to build the ROS overlay. The helper never loads a module, changes
host settings or installs packages. Keep the tutorial compiler and schema
settings. Use the same absolute workspace path
for preparation, build and execution, including inside a container.

```bash
source /opt/ros/lyrical/setup.bash
source ../../install/local_setup.bash
./benchmark prepare --native
./benchmark build
./benchmark smoke --middleware rmw_agnocast,rmw_cyclonedds_cpp
```

Preparation fetches [standalone CIE](https://github.com/autowarefoundation/callback_isolated_executor/commit/06713baf54be962afe041b2b256671310489fd32),
applies the [Lyrical patch](patches/standalone-cie-lyrical.patch) and verifies
the resulting Git tree. For offline use add `--cie-repo /path/to/local/clone`.
The default workspace is `build/benchmark` at the checkout root. Repeating
preparation verifies the same configuration. Choose a new `--workspace`
to change inputs. The build uses sequential colcon, Clang 21, GCC 15 headers
and Release mode on Linux x86-64.

`--native` adds both Agnocast client comparisons. The original source
comes from the 3.0.0 ancestor of this checkout. The helper checks native
library resolution in separate install directories. Both clients use
the same extended host driver and hook. This compares client stacks
on a common host. It does not measure the stock kernel module.

| `--middleware` entry | What runs |
|---|---|
| `coupled` | Original (coupled) Agnocast client 3.0.0 with bundled CIE where applicable |
| `split` | Split Agnocast client over the pilot transport, including direct construction for recorded LiDAR |
| `rmw_agnocast` | Pilot 6 with ordinary ROS APIs and standalone CIE where applicable |
| `rmw_cyclonedds_cpp` | Cyclone DDS on loopback |
| `rmw_zenoh_cpp` | Zenoh with its default session settings |
| `zenoh_shm` | The same Zenoh RMW with shared memory enabled and a 16 MiB optimization pool |

Use a dedicated machine or isolated network namespace with no competing
router, graph or driver users. Install the Lyrical Cyclone DDS and Zenoh
RMW packages for those comparisons. The helper starts and stops a local
Zenoh router. For Zenoh SHM, check `ulimit -l` in the launching shell.
The reference container allowed 512 MiB of locked memory per process.
The helper rejects a limit below the 16 MiB pool size and known provider
initialization failures in the logs. The SHM label records a configuration. It does not prove
that every payload took the shared-memory path.

```bash
./benchmark smoke --middleware coupled,split,rmw_agnocast,rmw_cyclonedds_cpp,rmw_zenoh_cpp,zenoh_shm
```

The helper requests `SocketReceiveBufferSize min="16MB"` on every layer
using Cyclone DDS, including the native clients. Check
`cat /proc/sys/net/core/rmem_max` if the runtime cannot meet the minimum.
The helper leaves host settings unchanged. Large images can overflow the
default UDP receive queue even when every frame eventually arrives.

The default middleware smoke uses 12 messages per case. For 4 MiB Images
on Pilot 6, `default` uses a private CPU buffer, `view` requests a shared
view and `reserved-view` also calls `try_reserve` before resizing the
publisher loan. The last variant requires identical payload addresses
from the first frame. The automatic view checks identity from frame two.
Other middleware and the 64 KiB control keep their existing configurations.

To compare the shared variants after building the middleware layer, run

```bash
./benchmark run --layer middleware --middleware coupled,rmw_agnocast \
  --cases image-10,image-50 --rounds 6 --output "$HOME/image-comparison" --dry-run
```

Remove `--dry-run` for timing with the usual workspace and driver options.
The [retained comparison](native_wait/adopted-results/image/README.md)
also includes EventsCBGExecutor and adaptive native.

The 4 MiB smoke
uses 10 Hz because a 50 Hz Cyclone DDS delivery check intermittently failed
in a four-vCPU guest. The timing matrix retains both rates.
Use `--hook /absolute/path/to/libagnocast_heaphook.so` to override the
tutorial path. Only Agnocast processes need the hook.

### Add Autoware applications

Use the following source inputs even if ROS is already installed. The
helper extracts a subset at the pinned revisions without changing your
clones. The Autoware snapshot supplies the Lyrical-compatible Core wrapper,
message packages, utility headers, managed transform buffer and calibration.
Universe supplies the measured preprocessor. The helper verifies the release
archive before extraction. Install the ROS dependencies for the selected
packages, including PCL ROS, PCL conversions, diagnostic updater and tf2 ROS.
Use the [source table](#provenance) to review the baseline.

```bash
git clone --depth 1 --branch 0.53.2 https://github.com/autowarefoundation/autoware_universe.git "$HOME/universe-0532"
git clone --filter=blob:none --no-checkout --single-branch --branch experiment/const-inputs https://github.com/paulsohn/autoware.git "$HOME/aw-input"
curl -fL https://github.com/ros2-gbp/point_cloud_msg_wrapper-release/archive/refs/tags/release/lyrical/point_cloud_msg_wrapper/1.0.7-6.tar.gz -o "$HOME/point-wrapper.tar.gz"
./benchmark prepare --workspace "$HOME/apps" --layer application --native --variants U,P,L,B \
  --universe "$HOME/universe-0532" --autoware "$HOME/aw-input" --point-wrapper "$HOME/point-wrapper.tar.gz"
./benchmark build --workspace "$HOME/apps"
./benchmark smoke --workspace "$HOME/apps" --layer application --middleware rmw_agnocast --cases crop-10,sync
```

For original and split native comparisons the transform listener and
wrapper are built together with native support. A ROS-only transform
listener needs an initialized ROS context and can abort the native crop
container at startup.

The default variant is B. Use `--variants U,P,L,B` on both preparation and
execution for the unmodified baseline, portable processing, loans and
Buffer-aware path. The helper builds the split client for the crop fixture
headers even when you omit native comparisons. Each native control runs
once per case and round, independent of the ROS variants. The synthetic
synchronizer verifies 24 outputs and metadata, including deliberately
partial groups. A loaded guest can miss the 40 ms collection window.
A verifier failure invalidates that launch.

### Add recorded input

Supply your own Autoware sample rosbag and corresponding map. The helper
expects `recordings/bags/sample-rosbag/sample-rosbag_0.db3` and
`maps/sample-map-rosbag/lanelet2_map.osm` below `--autoware-data`.
Preparation uses NumPy, PyYAML and the `proj` command. Alternatively replace
`--autoware-data "$HOME/autoware_data"` with `--recording /directory`
containing the [two verified files](#limits-of-reproduction). Keep that
directory available at the same path when running.

```bash
./benchmark prepare --workspace "$HOME/road" --layer replay --native --variants U,P,L,B \
  --universe "$HOME/universe-0532" --autoware "$HOME/aw-input" --point-wrapper "$HOME/point-wrapper.tar.gz" \
  --autoware-data "$HOME/autoware_data"
./benchmark build --workspace "$HOME/road"
./benchmark smoke --workspace "$HOME/road" --layer replay --middleware rmw_agnocast
```

The smaller replay ends at the cloud handoff. It checks frame stamps and
reports time from the start of input preparation to readable bytes and to
completion of the private copy. This excludes downstream load. A handoff pass
only establishes delivery order and copy completion. A partial cloud can have
the expected timestamp. Use the full graph for point-content validation.

For the full
graph add `--full-road` during preparation **and** execution in a new workspace.
Install the Lyrical `logging_demo` interface, rosbag2 with MCAP and the
dependencies of the [downstream packages](tools/downstream.bash).
If the ROS installation lacks `logging_demo`, supply
`--logging-demo /path/to/demos/logging_demo` during preparation. Use the
[0.37.9 sources](https://github.com/ros2/demos/tree/0.37.9/logging_demo).
The helper checks the service digest and builds only the ConfigLogger
interface used by the gyro odometer.

```bash
./benchmark prepare --workspace "$HOME/road-full" --layer replay --full-road --native --variants U,P,L,B \
  --universe "$HOME/universe-0532" --autoware "$HOME/aw-input" --point-wrapper "$HOME/point-wrapper.tar.gz" \
  --recording "$HOME/road/build/road"
./benchmark build --workspace "$HOME/road-full"
./benchmark smoke --workspace "$HOME/road-full" --layer replay --full-road --cases fine-fresh
```

The tracker and gyro odometer depend on `autoware_utils_geometry`, which
pulls in `autoware_internal_planning_msgs`. Its `CandidateTrajectory` includes
a vehicle turn-indicator command. This explains the vehicle interfaces in
the full-road build. The recorder also checks a synthetic reference trajectory.
No planning, control or vehicle interface nodes run in this graph.

The driver uses the archived [output checks](runner/application/scripts/check.py)
for point content, trajectories and MCAP. Temporary bags stay in RAM
through validation and are discarded afterwards. The helper keeps the
logs and per-launch summaries. The cloud, cluster and tracker measurements
all start at input preparation.

The synchronizer has an 80 ms collection timeout. In a virtual machine
we observed repeated first-group timestamps and incomplete point content
under concurrent load. The checker rejects either condition. On failure,
`missing` and `repeated` identify zero-based group indices at shutdown.
A group may still be in flight when a callback aborts. Check the first
error in the node logs before attributing a failure to the transport.

### Collect and read a comparison

`--dry-run` prints a JSON plan without loading ROS or starting a process.
Select cases with `--cases`. Omit it to see all cases in that layer.
The following example previews one comparison. Remove `--dry-run` to
collect the selected workload. Use a quiet host with swap disabled and an idle
driver. If your verified local driver has a different source ID, pass
`--driver-id` with the **built** ID from the tutorial. Never substitute
a value read solely from the running driver.

```bash
./benchmark run --workspace "$HOME/apps" --layer application --variants U,P,L,B \
  --middleware coupled,split,rmw_agnocast,rmw_cyclonedds_cpp,rmw_zenoh_cpp,zenoh_shm \
  --cases crop-50 --rounds 3 --output "$HOME/crop-comparison" --dry-run
```

After the actual run completes, summarize the new directory.

```bash
./benchmark report "$HOME/crop-comparison" > "$HOME/crop-summary.csv"
```

The report command refuses incomplete runs.
The helper rotates launch order between rounds and reports the median
of per-launch medians and p95s in microseconds. Ratios divide each statistic
by the original client's matching statistic. A blank ratio means there was
no matching baseline. `first_us` always describes the first frame.
`all` retains startup. `warm` skips ten samples, two for synthetic sync or
32 for traffic replay. Traffic starts 32 groups earlier than fresh.
The middleware layer separates preparation, delivery and total time.

The helper stages logs and replay data in tmpfs. Allow at least 1,200 MiB
free in `/dev/shm` for replay or 2,400 MiB for the full graph, plus space
for middleware pools. Timed launches reject physical reads or writes
accounted to the runner and reaped children, and increases in UDP error
counters in the current network namespace. These checks cover process
startup and shutdown. Warm the filesystem with smoke checks first.
A failure leaves diagnostic logs in the new output directory. Use a
fresh output directory for a repeat.

This local comparison covers a subset of the historical campaign. It
does not recreate the original job order, motion, composition, recording
stress or all message-size sweeps. See the archived runners below for
the exact historical workloads.

## Repeat the complete matrix with retained builds

The `campaign` command is for the original measurement host. A fresh clone
can use the layered comparisons above. The full campaign also needs the
external, checksum-pinned install trees, input manifests, original Docker
image, Zenoh calibration records and laptop-specific host checks. These
inputs are absent from a fresh clone. The campaign reuses the binaries so
a build change cannot explain a timing difference.

Run from `qualification/benchmark` on the host. Set `LAB` to the original
benchmark directory containing both input manifests. Choose fresh output
paths on a disk with at least 15 GiB free. The first command checks the
inputs, regenerates the schedule and checks the launch scripts offline.

```bash
./benchmark campaign --lab "$LAB" --output "$LAB/plan-check"
```

Reserve a quiet host with the original driver, AC power, display on, no
swap and at least 12 GiB free in host `/dev/shm`. The measurement command
requires an idle driver. The full benchmark and eight-hour endurance run
can run in either order. Require both to pass on the same candidate before
promotion. Compare the RMW digest in the campaign provenance with the
rehearsal and overnight input manifests.
It uses the same exclusive lock as endurance. Create a file named `STOP`
in the output directory to request a stop. A stopped campaign is incomplete.

```bash
./benchmark campaign --lab "$LAB" --output "$LAB/guarded-results" --measure
```

To qualify an updated RMW, append `--candidate-rmw "$WS/install/rmw_agnocast/lib/librmw_agnocast.so"`
to **both** commands. Use the isolated install tree from the endurance
rehearsal. This mode requires the archived transport and preserves the
control binaries. The runner copies the nine Pilot 6 overlays, replaces
the RMW library in each and uses the same replacement for motion replay.
Check `candidate_rmw` in `provenance.json` for the old and new hashes.
Omitting the option reproduces the archived benchmark.

The 1,323 scheduled launches cover 2,127 case, stack and round combinations.
One container can run multiple payload sizes. The schedule retains motion,
composition, recording, startup conditions, both Agnocast clients, Pilot 5
controls, Pilot 6, Cyclone DDS and both Zenoh configurations. The campaign uses the road
runner's Cyclone DDS receive minimum (`16MB`) for payload, image and
recording launches as well as graph, application and motion launches.
The generated scripts preserve the original discovery settings. The
earlier payload and recording measurements used the default receive size.
Account for this difference when comparing against the archived results.

### Component and Lane measurements

The [published tables](../performance/README.md) use the focused runs for
PointCloud2 components and PathWithLaneId. The full schedule alone cannot
reproduce those rows. See the [measurement boundaries](../performance/updated/README.md)
for loan, view, recorder and executor checks.

With the retained lab, set `LAB` to its root and `MSG` to the source directory
for autoware_internal_planning_msgs 1.16.0. Start with fresh build destinations.
The [focused runner](native_wait/run-affected) requires the same quiet host
and driver as the campaign. It runs diagnostic controls as well as the
published configurations.

```bash
cd qualification/benchmark/native_wait
bash build "$LAB" ../../../build/wait
bash build-audit "$LAB" ../../../build/audit "$MSG"
bash build "$LAB" ../../../build/component-wait component
bash build-cloud "$LAB" ../../../build/reserved-cloud adopted
systemd-inhibit --what=idle:sleep ./run-affected "$LAB" ../../../build/focused
```

### What a passing campaign establishes

- The first pass warms 148 configurations, including application variants
  on all stacks, separate single-threaded and CIE cloud launches and the
  extra crop processes in the region synchronizer.
  Only this pass and explicit rewarming allow physical reads. Functional,
  UDP and zero-write checks still apply. The second pass qualifies each
  configuration with fresh processes and zero physical reads. Finish the
  pass before revisiting rejected configurations. Each of two retry passes
  rewarms only pending cases before a fresh strict attempt. A failed warmup
  or qualification defers the launches that share that configuration.
  Other configurations can proceed in their original order. Neither
  preparation pass contributes samples.
- Before warmup, the supervisor copies the mounted runtime, overlays,
  scripts and road parameters to host tmpfs. It skips static archives and
  selected development directories. SHA-256 hashes and paths are in
  `runtime-files.jsonl`. Identical read-only files can share storage.
  The motion runner gets separate writable copies for its library changes.
  The additional runtime snapshot has a 4 GiB file data limit. Allow
  extra memory for filesystem metadata and running applications.
- Docker normally supplies fresh, disk-backed `/etc/hosts` and
  `/etc/resolv.conf` for every container. Warming one container cannot
  guarantee residency in the next. Snapshot both from the same image with
  `--network none`, together with the account, name service and OpenSSL
  configuration listed in [the monitor](tools/io_guard.py). Mount those
  files read-only from tmpfs for all stacks. Only hashes and paths go
  into the manifest. The snapshot does not change resolver settings.
- Each container checks its runtime, input and output mounts against
  `/proc/self/mountinfo` before launching the workload. The resulting
  `tmpfs` flag is required for acceptance. The container root filesystem
  and host supervisor still use disk. The workload I/O checks below
  therefore apply even when the mount check succeeds.
- Each measured launch starts new processes.
  First-frame and warm statistics keep the original workload-specific cuts.
  Process-local first touch, minor faults and allocator work remain visible.
- The recording and index are copied once to tmpfs, checked by SHA-256 and
  mounted read-only. The host checks residency before and after each launch.
  Logs, recorder outputs and container temporary files use memory. The
  supervisor persists attempt records and diagnostics between launches.
- The [container monitor](tools/io_guard.py) records its own bootstrap I/O
  separately. Strict launches reject any physical read or write charged to the workload
  from before launching the original command until its descendants have
  been reaped. It also rejects increases in UDP error counters. Road launches
  also record source reads and require zero on strict launches. This does not establish
  that the entire host was free of disk activity.
- Failed launches and both preparation passes stay in `attempts.jsonl` and `excluded/`.
  After the first measurement pass, each of two recovery passes retries
  blocked configurations with fresh warmup and strict qualification. Only
  qualified configurations can contribute measurements. Failed measurements
  get a rewarm and fresh strict attempt. When default Zenoh runs late, the
  runner checks the matching SHM traffic reduction again.
- The [host monitor](tools/host_guard.py) samples before and after each launch
  and every three seconds while it runs. Inspect `health`, `attempts.jsonl`
  and rejection rates alongside latency estimates. A quiet interval between
  launches is also where the runner copies checkpoints to disk.

| Observation | Action and reason |
|---|---|
| Physical I/O, UDP errors, missing evidence, failed workload or provider check | Exclude that attempt. Continue independent configurations and retry later. |
| Dispatcher exceeds 240 seconds | Terminate its process group and remove only containers carrying that launch's unique label. Continue if cleanup can be verified. |
| Suspend during execution | Exclude the affected launch because its timing crosses a clock discontinuity. |
| AC disconnected, display off, under 6 GiB available RAM, under 15 GiB free disk, or temperature at least 95 °C | Exclude any affected launch. Before starting more work, wait for the host to recover. Require three consecutive healthy samples when waiting. A busy driver between launches also delays the next start. |
| Under 4 GiB available RAM, under 5 GiB free disk, or temperature at least 98 °C | Stop to protect the host and leave room to archive results. |
| Driver drift, swap enabled, missing replay pages, insufficient tmpfs, failed cleanup or unavailable monitoring | Stop because isolation or measurement validity can no longer be verified. |
| STOP in the lab or output directory, or the eight-hour deadline | End the reservation, including any recovery wait. |

- Require the final `passed` marker. Check `provenance.json`, `launches.csv`,
  `summary.csv` and `raw/`. The summary checks coverage against the
  historical metric keys plus the single-threaded counterparts and computes the median of each per-run statistic.
  No historical timing values enter the new estimates.

### Resume a partially qualified benchmark

Check `deferred.json` for initially blocked configurations. The first accepted
measurement triggers a checkpoint. Further checkpoints run between launches
after 25 more successes or five minutes with new results, and at the end of
measurement. The runner copies completed evidence out of tmpfs, verifies its
hashes, then atomically replaces `checkpoint/incomplete.json`. Unpaired Zenoh
SHM results wait for a valid control. Warmups and qualifications are repeated
for missing configurations.

If recovery finishes with gaps, the command exits unsuccessfully. The root
`resumable` marker identifies the final partial archive. After interruption,
`checkpoint/resumable` identifies a recoverable snapshot even if the final
archive is missing. Pass the original output directory in either case.
Work after the last checkpoint may need to be repeated. A checkpoint alone
cannot qualify a campaign. Keep the original inputs and fix any host issue
before resuming.

Use a **new output directory** and the same candidate option as before.
For example, for an updated RMW run:

```bash
./benchmark campaign --lab "$LAB" --output "$LAB/recovery" --measure \
  --candidate-rmw "$WS/install/rmw_agnocast/lib/librmw_agnocast.so" \
  --resume-from "$LAB/guarded-results"
```

The runner verifies the schedule, provenance, staged runtime files and
retained data including launch logs. It warms and qualifies only the groups
with missing work. `resumed.json` identifies the prior directory and reused
indices. Keep both directories for the full attempt history and disclose
the separate measurement windows. A failed paired traffic check can still
invalidate a retained SHM result. Only a fully checked campaign gets
`passed`. An incomplete recovery can itself be resumed.

## Reconstruct the source

Use Git, Python 3, tar and GNU patch. Run these commands in this directory.
The script reads the pinned commit from a local clone, leaves the checkout
alone and writes each configuration to a new directory. No ROS installation
or loaded driver is needed.

```bash
git clone --depth 1 --branch 0.53.2 https://github.com/autowarefoundation/autoware_universe.git /tmp/universe-0532
python3 materialize.py /tmp/universe-0532 U /tmp/crop-U
python3 materialize.py /tmp/universe-0532 B /tmp/crop-B
diff -ru /tmp/crop-U /tmp/crop-B
bash verify.bash /tmp/universe-0532
```

Expect differences from `diff` (exit 1). The verifier reconstructs ten
source configurations, checks file contents against [the retained source
hashes](provenance/sources.json), checks the archived runner inputs and regenerates
the original 1,275-job plan. It checks that exactly its 357 road jobs were
selected for replacement. Native patch application may report offset or
fuzz. The generated files must still match the original build directory
byte for byte. Hashes in each configuration override or extend U.

## Provenance

The experiment's [Autoware manifest](https://github.com/autowarefoundation/autoware/blob/468e13cddad1ec93a0ae6fe6e88a3e8e35d58b70/repositories/autoware.repos)
has the same Git blob as release **2.1.0** (`3992009323ca49ba4d6e248cf23934f5b2efb70f`).
This identifies the dependency selection. The experiment built selected
components with local changes and a Lyrical overlay.

| Input | Revision | Local changes |
|---|---|---|
| [Universe 0.53.2](https://github.com/autowarefoundation/autoware_universe/tree/62a5739d4d5a34f27f6aa15702c8ff59fa4d862c) | `62a5739d4d5a34f27f6aa15702c8ff59fa4d862c` | [Common baseline](patches/universe-baseline.patch) |
| [Core 1.10.0](https://github.com/autowarefoundation/autoware_core/tree/384bcd47e6d2fd21e5954a915153aa5303b34a53) | `384bcd47e6d2fd21e5954a915153aa5303b34a53` | [Wrapper build, executor selection, message filters and tests](patches/core-wrapper.patch), including Agnocast 3.0.0 lookup |
| [Experiment checkout](https://github.com/paulsohn/autoware/tree/b763134de64b33019eb978c07eb82ec4496263a5) | `b763134de64b33019eb978c07eb82ec4496263a5` | Common source and [road preparation](prepare.py) |
| Middleware | `4c03599bdee52f64e3143d13cd1c1e69556f284b` | [Disclosure source identity](../upstream/README.md) |

The imported Universe tree matches the full upstream tag tree
`ae82e59c756b2142eed84a433ec30c1806581965`. The common patch includes
Lyrical message-filter compatibility, native CPU cloud access, removal of
unused synchronizer includes and the collector ownership fix. **U means
no additional application optimization.** Apply the Core patch separately
at the root of Core if reviewing the wrapper. The materializer needs only
Universe and extracts just `sensing/autoware_pointcloud_preprocessor`.

## Which implementation ran?

| Key | Starting point | What changes |
|---|---|---|
| U | Universe + common patch + [fixture](fixture) | Baseline crop and synchronizer, ordinary ROS publication |
| P | U + [P](patches/portable-processing.patch) | Reuse output storage, combine into the caller's output and transform owned points in place. Loan branches are compiled out with constant false predicates. |
| L | P + [L](patches/publisher-loans.patch) | Use standard publisher loans when available at the road source, crop and synchronizer. Keep ordinary CPU access. |
| B | L + [B](patches/buffer-aware.patch) + [crop endpoints](patches/crop-endpoints.patch) | Request capacity with `try_reserve`, select read-only Agnocast views on supported subscriptions and use `try_share`. Other middleware uses the CPU path. |
| R or V | L + [R](patches/reservation-only.patch) or [V](patches/views-only.patch) | Optional diagnostic controls for reservation alone or views alone |
| graph | U + [historical fixture](graph) | Earlier ROS graph with its own view adapters and handoff |
| graph-native | graph with native crop and sync wiring | Original (coupled) and split native graph controls |
| native | graph-native + [direct construction](native/universe_sync_benchmark/direct.py) | Split native loans. [Source](native/edge/edge.cpp) and [handoff](graph/edge/edge.cpp) use different executables. |
| motion | B + [motion stimulus](patches/motion-stimulus.patch) | Matched geometry probe with synthetic timing and transformation input after matching |

For the direct native arm, see also the [preparation edits](native/universe_sync_benchmark/edit.py).
The materializer places configured C++ files in `crop/` and `loan-input/`
for graph and native variants. The motion comparison has its own
[selection logic](runner/road-replay/motion.py), including an earlier
experimental control. Its numbers are separate from the apps comparison.

The [component build commands](compile) used C++20, Clang 21 and Release.
The lab mounted the selected preprocessor sources as `/reference`, the
Autoware source collection as `/aw` and fixture packages as `/ws/src`.
In the original campaign only the crop and sync **libraries** and road edge were rebuilt per ROS
application variant. Registered executables and the synthetic crop endpoint
came from the existing overlay. The historical package manifests can still
mention Buffer even when the measured component does not include it.
See the [variant generator](runner/campaign/variant.py) for the original
compile-time switches. These are benchmark controls, not recommended
application conditionals.

## Reproduce the optimized crop path

Use the application layer after building the B and native overlays.
Rebuild B if it predates the [endpoint patch](patches/crop-endpoints.patch).
From this directory, preview the schedule, then omit `--dry-run` to execute.

```bash
./benchmark run --layer application --variants B --middleware split,rmw_agnocast \
  --cases crop-10,crop-50,branched-10,branched-50 --rounds 6 \
  --output /tmp/crop-comparison --dry-run
```

In B with Pilot 6 the source borrows a publisher loan, requests the known
byte capacity and fills it directly. Each filter reads a shared view and
constructs its output in a loan. Both the final reader and the branch tap
request a shared view. The source fails if a loan or reservation is
unavailable and the readers fail if the view is missing. Other RMWs keep
their standard publication and CPU access. The native client already uses
its own loan API. The [focused comparison](native_wait/adopted-results/crop/README.md)
also includes an experimental adaptive client, diagnostic address checks
and partial optimizations. Those require the retained campaign environment.

## Launch and measurement code

- [Accepted road launch](runner/application/scripts/road.launch.py),
  [native launch](runner/application/scripts/native.py),
  [driver and downstream nodes](runner/application/scripts/drive.py),
  [input pacing](runner/application/scripts/source.py) and
  [output checks](runner/application/scripts/check.py).
  The `-ipc` suffix places the synchronizer with the crop components and
  enables ROS intra-process communication. The source and handoff still
  cross process boundaries. Fresh uses 120 groups starting at index 165.
  Traffic starts at 133 and precedes those same groups with 32 more.
- [Three-LiDAR synthetic launch](fixture/universe_sync_benchmark/launch/three_lidar.launch.py),
  [crop driver](runner/application/bench/run_case.py) and
  [composition probe](graph/probe/probe.cpp).
- [One-hop payloads](payload), [Image controls](image) and
  [recording trials](runner/recording/trial.py).
- [Original job selection](runner/campaign/plan.py) and [road replacement](runner/road-replay/run.py).
  Use the original campaign for the 1,722 retained non-road cases and the road replay
  for the 357 replacement cases. The latter requested a minimum 16 MB
  Cyclone DDS socket receive buffer. See the [attempt log](../performance/road-attempts.jsonl).
  Internal `p5` can name a mutable install slot. Follow the stack and
  variant columns in the results to identify a run.

## Restore the archived runners

The [application runner](runner/application) holds the accepted road replay
scripts once. The [graph](runner/graph) and [motion](runner/motion) directories
contain their distinct launch files and changes to that runner. The two
[original campaign patches](runner/campaign) restore the earlier measurement
and socket settings. The [Image patch](runner/image.patch) adapts the
[payload runner](runner/payload).

To inspect a complete historical directory, choose an unused output path.
This command reconstructs files without launching nodes or Docker.

```bash
python3 runner/restore.py /tmp/pilot6-runners
```

The [path map](provenance/paths.json) restores the original lab names in
the scripts and directory layout. The [campaign](provenance/campaign.sha256)
and [road replay](provenance/road-replay.sha256) manifests cover 85 distinct
files, with one shared guard. The [supplemental hashes](provenance/additional.sha256)
cover the inherited plan and variant generator as archived for disclosure.
The output contains all 87 files and both original manifests. Running the
command without an output path verifies the archive in temporary storage.

## Limits of reproduction

The runner files are archival. They expect lab-specific install prefixes,
Docker mounts and process controls. They can overwrite local build outputs.
Use the verifier above for source review. [Selected binary fingerprints](provenance/binaries.sha256)
identify historical inputs, including inherited binaries. They are not
expected to match a fresh link. The source hashes were collected afterwards from retained workspaces.

A timing replay also needs the external sample rosbag, calibration,
generated data, standalone CIE, transitive ROS and Autoware builds,
clustering, tracking, localization and recording tools. The prepared
`clouds.bin` SHA-256 was `18f9f65bbdcfbc017fc5b560d62c23d5dd5d57b21ac4d1483e307d4162ddaed4`.
The retained `index.json` hashes to `e9e02b482a4e27dd52770d47d1f1c6e40f62aaf28b364873a745a30de52cc3f3`.
Neither data file, historical install trees nor compiled probes are bundled.
The historical private mapping check alone did not prove continuous file
residency. The local helper checks physical I/O separately on each timed launch.
