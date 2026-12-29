# Pilot 6 benchmark sources and launch files

Start with the [portable processing patch](patches/portable-processing.patch), the
[standard publisher loans](patches/publisher-loans.patch) and the [Buffer changes](patches/buffer-aware.patch).
Compare U, P, L and B in the **apps** rows of [combined.csv](../performance/combined.csv).
The **graph** rows retain an earlier application configuration and have
different source and sink behavior. Comparing graph to B changes more than
the middleware.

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
| B | L + [B](patches/buffer-aware.patch) | Request capacity with `try_reserve`, select read-only Agnocast views on supported subscriptions and use `try_share`. Other middleware uses the CPU path. |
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
Only the crop and sync **libraries** and road edge were rebuilt per ROS
application variant. Registered executables and the synthetic crop endpoint
came from the existing overlay. The historical package manifests can still
mention Buffer even when the measured component does not include it.
See the [variant generator](runner/campaign/variant.py) for the original
compile-time switches. These are benchmark controls, not recommended
application conditionals.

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
residency. A future timing replay should use memory-backed logging and
verify physical I/O throughout the measurement.
