# Native loan validation experiment

Based on Agnocast 3.0.0 (cf62796f). Set `AGNOCAST_VALIDATE_SHARED_MEMORY=1`
before starting the writer. The first typed publisher of each dynamic ROS
message type loads its existing C++ introspection library and caches a field
walk. Missing or incompatible metadata fails construction. Rebuild the typed
publisher against the updated headers and library. The class layout is unchanged.

An out-of-pool field throws `std::invalid_argument` with the topic and field
path before publication or loan invalidation. The caller can drop the loan
on the borrowing thread or replace the offending allocation and retry.
Copy assignment alone can reuse the private capacity. Construct fresh storage
during the loan and swap it in. No automatic deep copy occurs.

This diagnostic assumes valid generated C++ objects. It checks the writable
pool range, not individual allocation lifetimes. It checks strings and the
first and last live elements of contiguous sequences, then inspects nested
fields. An empty sequence exposes no element or capacity through ROSIDL.
Private spare capacity can therefore go undetected. Buffer fields, packed
boolean sequences and missing array accessors produce a warning and are
skipped. Fixed-size messages, non-ROS types, generic and type-erased
publishers bypass the check. There are no heaphook or kernel changes.

## Procedure

Use a disposable Lyrical guest with the 3.0.0 driver and hook. The disabled
control intentionally repeats the moved-vector example. The remote reader
only examines the mapping for that vector and never reads an unmapped element.
The guest has no external network. Cyclone DDS initializes the ROS node.
All test data uses native Agnocast typed publishers and take subscriptions.

The fixture is excluded from normal package discovery. In each of two clean
colcon workspaces, install the native packages and Autoware perception message
dependencies, then copy the package files from this directory to `check/`
without `COLCON_IGNORE`. Use the 3.0.0 tag for the control and this branch for
the candidate. Source the corresponding installation before building the probe.

```bash
export CMAKE_BUILD_PARALLEL_LEVEL=1
export ENABLE_AGNOCAST=1
colcon build --paths check --executor sequential --cmake-args -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
```

Mount the candidate workspace at `/ws`, put the stock `check_path` and
`libagnocast.so` under `/ws/stock/`, and provide a writable `/logs`.
The included guest script assumes the guest launcher supplies `/driver.id`,
`/libagnocast_heaphook.so` and the mounted Lyrical root. Run it once per
boot. Require clean pool teardown and a successful guest exit before marking
the run directory with a `status` file containing `passed`. Use
`python3 analyze.py run1 run2` with the two run directories.

## Measurements

Clang 21 Release (-O3), 4 vCPUs, 3 GiB KVM guests on kernel 7.0.0-44-generic.
Stock driver srcversion `68EDBA4928111204704F2F3`. Both candidate modes
use the same binary. Every boot runs all six permutations of stock (S),
disabled (D) and enabled (V). Each case warms up for 150 messages and measures
1,500. Two boots give 12 matched blocks and 18,000 measured messages per
mode per case. Each CSV reports the median of block statistics, with
differences and ratios computed within each block first.

The publisher measures just `publish()` and separately the interval from
before borrowing through filling and publication. Both exclude setup,
introspection loading, subscriber processing and acknowledgment. The IPC
reader takes each sample after the timer stops and confirms the shared
address over a pipe. This isolates sender overhead. It does not measure
callback latency or sustained throughput.

Use `shared-l3.csv` for the primary IPC comparison. The guest ran on host
CPUs 1, 3, 4 and 6, with the source and sink on guest CPUs 1 and 2.
In `mixed-l3.csv` the guest could move across two cache groups on host CPUs
4, 6, 8 and 10. Even the fixed integer control varied by about 250 ns there.
Both placements showed similar paired costs for nested messages.
`local.csv` measures the optimized publisher with a same-process take
subscription. `first.csv` used that same setup before moving the pool
lookup and repeated string-field decisions out of the inner loop. These
earlier fixtures predate the IPC option. The median extra time for 512
poses dropped from 2,134 to 642 ns in the local comparison.

## Findings

Across the two shared-L3 boots, stock and disabled each exposed 40 moved
vectors without a corresponding mapping in the receiver. Every enabled
attempt rejected the move before handoff. All 40 repairs arrived in the
shared pool and passed the value check. Copy and direct construction
passed in every arm. The enabled publisher also rejected 200 private
footprints and 200 private nested strings. The footprint test kept a
second loan reference alive, verified that no message arrived, then
checked the borrowed publisher counter after each release. All guests
cleaned up their pools.

For the twelve shared-L3 cases the paired median change from stock to
disabled was between -31 and +10 ns. Small changes are within the scale
of the controls. Enabling the check added about 10 ns for a 64 KiB
integer vector, 170 ns for 128 poses, 637 ns for 512 poses and 2,260 ns
for 100 detected objects with two classifications and four footprint
points each. Empty footprints still cost 2,019 ns extra at 100 objects.
The walk scales with nested fields, even when the strings fit inline.
The flat vector uses uint32 elements. These results say nothing about
the cost of validating opaque byte Buffers.

Prefer opt-in diagnostics during development and CI. Keep the default
off. A checked publisher may throw, and constructing one requires the
matching C++ introspection library. The experiment does not qualify
all supported ROS distributions, custom allocators, services or bridges.
