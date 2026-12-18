# Stage 5 native Agnocast benchmark, 19 December 2026

Compare A (coupled) with B (split), never with the RMW. Only the native
userspace client and its transport vary. The driver, heap hook, Lyrical ROS
overlay, configurator updates and workload sources are shared. This tests
the feasibility of a refactor on Pilot 3. Stock AWF deployments need a
separate comparison.

## Outcome

The split met both limits in 92 of 105 rows (96 medians, 100 p95s).
The initial complete pairs alone passed 91 rows. Eight rounds produced
320 first-attempt groups. A failed 8 of 160, B failed 6 of 160. Each micro
group contains 15 payload cases and each composition group four topologies.
The counts are per group, not per process or per message.

Thirteen of the 14 initial failures logged a missing shared-memory object.
One split bridge request timed out without a visible pool error. On the first
repeat three B runs failed to open pools. A final repeat (200+n) recovered
double and fast, but regions failed on A with missing pools, a sink SIGSEGV
and then a guard condition error during shutdown. Regions has seven usable
pairs, all other cases have eight. See failures.txt. Do not infer a
reliability advantage from these small counts.

Among first-attempt split failures, fast-5-B shows the crop process (25)
failing to open /agnocast@30 while the publisher (30) was still running.
The coupled log lacks the pool identifier. Short-lived private containers
reuse local PIDs. Test the teardown and unlink path in one long-lived IPC
namespace versus fresh namespaces before attributing these failures to
the client split. The logs do not establish who removed the pool.

Three-LiDAR full-cloud and all bridge cases met the latency gate. The largest
median miss was the three-hop 50 Hz scalar (1.1952). Both order strata
exceeded 1.19 there, though only five of eight pairs exceeded 1.05. The
largest tail miss was the second CIE fan-out reader at 10 Hz (1.1728).
The order strata were 0.9696 and 1.3034. The latter result is less stable.
The early 64-byte export difference did not persist. These measurements
support further evaluation, not a claim of performance equivalence.

## Interpretation

A is the coupled Lyrical control. B is the split client. Shared driver, hook,
ROS overlays, build settings and client compatibility changes. No bridge plugins.
Eight paired rounds. Swap order every round. Use median of paired B/A ratios
for each percentile separately, target 1.00, gate 1.05 on both. Retain failures.
Report delivery and preparation-inclusive latency, view and copied timings,
and synchronized full versus timeout-driven partial clouds separately.
Exclude 10 startup frames for payload/crop/composition, 20 requests for service
and bridge, and the first two source sequences for sync. Round 0 is preflight.

If either launch fails, preserve the failure and exclude the incomplete pair.
Repeat both arms in the original order in round 100+n after the scheduled
rounds. Never re-run a valid latency measurement to change the decision.

Read comparison.csv by row. A50_us through B95_us are medians of per-run
percentiles. paired50 and paired95 take the ratio inside each matched pair
before calculating the median, so dividing the displayed arm values can
give a different answer. A win includes equality. groups.csv summarizes
related rows and cannot substitute for checking individual cases. The 105
rows overlap. They include two measurements of each payload and reader,
multiple readers and three summaries of each synchronization configuration.
They are not 105 independent workloads. initial.csv
excludes incomplete first pairs and omits all retries. launch.csv keeps
valid individual measurements including unpaired launches. order.csv splits
by first arm and counts pairs over 1.05. cpu.csv uses shell child CPU seconds
per group, including setup and validation. That scope excludes some detached
daemon work. Treat CPU as diagnostic only.

* Payload delivery starts immediately before publish. Total starts before
  borrowing and filling. One or three hops at the indicated frequency.
  A path size denotes pose count. Image sizes are bytes. Sizes for scalar,
  Twist and IMU identify fixture variants, not measured wire lengths.
* Composition uses 1 MiB clouds. Ready ends at reader access. Copy ends at
  completion of the reader's private copy. The ipc label means a single
  native container. It does not enable rclcpp intra-process delivery.
  Mixed adds a recorder in another process and verifies MCAP contents.
  Single and cie select native single-threaded and bundled CIE containers.
* Service measures native round trips. Bridge uses an ordinary Cyclone
  client and native server. Each request sums 100 integers. Export/import
  are dynamic native-to-Cyclone and Cyclone-to-native topic transfers.
  The suffix counts 64-bit elements. No generated plugins were installed.
* Straight and branched are Universe crop pipelines. Tap measures the
  intermediate output. Nominal, double, regions, jitter and fast are three
  LiDAR launches, with fast combining regions and double rate. Partial
  includes intentional synchronization timeouts. Full-cloud p95 uses very
  few observations per launch, especially under jitter.

## Replay notes

This is a lab fixture, not a portable installer. Use the private Lyrical
Docker setup in the parent report with separate directories A/ws and B/ws
mounted at /ws, and this directory at the same level as A and B on the host.
Each arm's executable shell wrapper named launch runs its argument as a
Bash script from /ws with Lyrical sourced, the driver identity checked,
the same hook at /libagnocast_heaphook.so and AGNOCAST_HOOK set. Mount
the Autoware src tree read-only at /aw and CUDA 13 at /usr/local/cuda-13.0.
Use a fresh private IPC and PID namespace per launch group. Keep the same
3 GiB limit and monitor host memory. Leave enough disk for the MCAP files.

Use b152ca90 for both source trees. In A replace src/agnocastlib with
7297b517 and omit src/agnocast_transport. Seed both isolated install trees
with the same Pilot 3 rcl, rclcpp and agnocast_buffer from Stage 4 including
colcon setup scripts. Use the experiment checkout at
278ef17b0f5ff5e71191312107324262aab749a5 under experiments/rmw-agnocast
for the following inputs.

1. Copy composition/probe to ws/compose and replace the 100ms timer argument
   in probe.cpp with std::chrono::milliseconds(std::stoi(std::getenv("PERIOD"))).
   In composition/check.py change /hook/libagnocast_heaphook.so to
   /libagnocast_heaphook.so and set the main result root to Path(os.environ['RESULT']).
   Install that script as ws/compose.py. Run core in both containers.
2. Use standalone/workload-results/final-19183e3/scripts/probe/sample.cpp
   alongside this CMakeLists.txt, server.cpp, client.cpp and topic.cpp in
   ws/payload. Put micro.py and preflight in ws/. Use the same aw/ packages as
   Stage 4. The companion Autoware working tree at a39a3587894c6b613db8e16a4b3fa96531149f4a
   supplies the installed managed_transform_buffer, point_cloud_msg_wrapper,
   autoware_sensing_msgs, autoware_internal_msgs and autoware_internal_debug_msgs.
3. Copy src/universe_crop_benchmark and src/universe_sync_benchmark to
   ws/univ. In both CMake files set aw to /aw. Supply the same historical
   rmw_agnocast/host_cloud_view.hpp under ws/univ/include and set
   rmw_agnocast_INCLUDE_DIRS to /ws/univ/include instead of finding the RMW.
   This is a benchmark-only input adapter. Use the included crop.py, adapted from run_detail.py
   from build/early/generic/dec18 at ws/crop.py with /ws/src changed to /aw.
   Create ws/out/sweep. Run bash prepare A B on the host.
4. Run bash queue on the host. If the failed file contains entries, preserve
   comparison.csv as initial.csv and run bash matrix retry. Regenerate
   with python3 report.py and python3 summarize.py. Keep raw logs and
   .ok files in the run directory. Never reuse this directory for a new
   experiment. The saved scripts consolidate the original shell fragments.
   For failed repeats only, use bash matrix retry retry-failures last-failures
   before regenerating the reports. The script adds 100 to the input round
   number each time. The raw workspace for this run is /tmp/restore3/bench.
