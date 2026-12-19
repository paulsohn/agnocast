# rmw_agnocast

> **Pilot 4 development branch.** See [reconstruction and guest tests](PILOT4.md).
> The Pilot 3 installation and compatibility instructions apply only to the tagged release.
> Do not use the Pilot 3 driver with this checkout.

Run ordinary ROS 2 Lyrical nodes in separate processes on one Linux host
using Agnocast shared memory. Select `RMW_IMPLEMENTATION=rmw_agnocast`
after installing the host runtime and building against the overlay. Local
topics use shared memory by default. The middleware has no DDS fallback.

**Pilot 3 is an independent, AI-assisted research implementation for
evaluation on a test machine.** It has not had a production design review
or safety qualification. It is unaffiliated with the upstream ROS and
Autoware projects.

## Try the tagged Pilot 3 release

[Clone the standalone tag](PILOT.md#pilot-3-evaluation-notes) to try the bundled examples without Autoware.
Start with a pair of C++ nodes that already communicate over Cyclone DDS.
The [tutorial](TUTORIAL.md) walks through the included talker and listener,
a service call, recording and rollback. You need an amd64 Linux test host
with administrative access for a kernel module. A container shares that
module with its host.

1. Build the patched `rcl`, `rclcpp` and middleware with colcon. Build your
   project against that overlay. Keep your existing ROS publishers,
   subscriptions and executor. No Agnocast wrapper or CIE is required.
2. Install the matching patched driver and the released 2.4.1 heap hook.
   The driver reclaims publisher history after outstanding references drain.
   Load the hook with `LD_PRELOAD` in each local ROS process.
3. Run the [strict runtime check](TUTORIAL.md#check-the-ros-process) before
   starting both ends with the same build, user, domain and IPC namespace.
   Use a separate overlay for applications using the upstream Agnocast API.

For the smallest possible graph, also try ROS intra-process communication
if the nodes can share a process. For graphs that need process isolation,
compare the same workload with the pilot. Shared transport alone does not
eliminate application copies. The [ownership guide](ARCHITECTURE.md) explains
when a loan or an optional read-only Buffer view can avoid one.

## Evaluation and limits

A fresh Lyrical build passed all 31 middleware tests, four gateway tests
and the [15-minute rehearsal](PILOT.md#standalone-rehearsal). The continuous
subscriber verified all 17,871 messages on one laptop.

- [Pilot 3 evidence and limitations](PILOT.md) covers deployment assumptions,
  latency tradeoffs, failed runs and the scope of testing.
- [RMW tests](src/rmw_agnocast/test/README.md) and the
  [standalone rehearsal](qualification/README.md) exercise a local install
  without Autoware. [Driver lifecycle tests](DEPLOYMENT_TESTS.md) cover
  packaging and recovery in a guest.
- [Topic gateway](TUTORIAL.md#7-record-the-native-talker-from-a-cyclone-peer)
  connects selected topics to Cyclone DDS or Zenoh. A network peer cannot
  directly subscribe to the local shared-memory graph.

For feedback, include the commit, ROS distribution, kernel and driver
versions, strict diagnostic output, endpoint QoS, process layout and a
minimal reproducer. For timing comparisons, include payload size, rate,
executor, warmup, missing messages and what each timestamp measures.

## Source layout and provenance

| Location | Contents and source |
|---|---|
| `src/rcl` | Patched [ros2/rcl Lyrical 10.4.6](https://github.com/ros2/rcl/tree/3266126f461b1f6774769d632f75248b4cd50179/rcl). A per-node lock protects type registrations and type-description responses. |
| `src/rclcpp` | Patched rclcpp package from [ros2/rclcpp 32.0.3](https://github.com/ros2/rclcpp/tree/9a1e199abeea7ac07363d5c890bdf9078d2d3b3d/rclcpp), including shared ownership for retained subscription loans. |
| `agnocast_heaphook/`, `agnocast_kmod/` | Host runtime sources from [AWF Agnocast 2.4.1](https://github.com/autowarefoundation/agnocast/tree/a6034b52ef9ce798a668fbafba9ce15e46436846). The kernel module includes local patches for publisher history reclamation. Both host components sit outside the colcon overlay. |
| `src/agnocast_transport` | Shared transport and heap hook entry point derived from AWF Agnocast 2.4.1 and the memfd work in #1663. |
| `src/agnocastlib` | Native C++ client, executors and bridge. Native discovery, CLI tools and components are sibling packages. |
| `src/agnocast_buffer` | Optional read-only access to shared ROS Buffer payloads for C++ subscribers. |
| `src/rmw_agnocast` | Native RMW implementation. |
| `src/rmw_agnocast_gateway`, `src/rmw_agnocast_discovery_msgs` | Gateway, installed network configurations and discovery interfaces. |
| `examples/` | Member-function talker and listener from [ros2/examples](https://github.com/ros2/examples/tree/cc721964a79192e46db0111c0ba9f6a831fc9395/rclcpp/topics). Each example builds one executable. |

The original overlay history was extracted with `git filter-repo` from [the tested colcon revision](https://github.com/paulsohn/autoware/commit/1592a744da2d46b06ea10fa0a8b9646f4c9bf64b). History follows the selected packages and migration guide, with package directories moved to their current paths. Original commit IDs changed during filtering. The source experiment retains the benchmark fixtures and journal.

The host runtime history was filtered separately from the same upstream release. It includes the earlier paths `kmod/`, `src/agnocast_heaphook_rust/` and `src/agnocast_heaphook/`. To follow an individual file across renames, run `git log --follow -- agnocast_kmod/agnocast_main.c` or `git log --follow -- agnocast_heaphook/src/lib.rs`.

Both clients depend on `agnocast_transport`. Applications using the ROS middleware can omit the native client and its tools. Local graph queries use the RMW graph registry. Cross-island route discovery uses the gateway and `rmw_agnocast_discovery_msgs`. Native observer tools do not receive endpoint annotations from the RMW.
