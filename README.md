# rmw_agnocast

> **Pilot 5 development on Agnocast 3.0.0.** Follow the [isolated build and guest checks](qualification/v3/README.md#shared-transport) for this branch. See the [3.0.0 journal](qualification/v3/JOURNAL.md) for results. The evaluation instructions below describe the tagged Pilot 4 reference.

> [Pilot 4](PILOT4.md) requires the matching **2.4.1+rmw.2** driver.
> Stock 2.4.1 and Pilot 3 drivers are incompatible despite the common protocol number.

Run ordinary ROS 2 Lyrical nodes in separate processes on one Linux host
using Agnocast shared memory. Select `RMW_IMPLEMENTATION=rmw_agnocast`
after installing the host runtime and building against the overlay. Local
topics use shared memory by default. The middleware has no DDS fallback.

**Pilot 4 is an independent, AI-assisted research implementation for
evaluation on a test machine.** It has not had a production design review
or safety qualification. It is unaffiliated with the upstream ROS and
Autoware projects.

## Try Pilot 4

Use a disposable Linux guest. The tag contains only the standalone workspace.

```bash
git clone --depth 1 --branch v0.1.0-pilot.4 https://github.com/paulsohn/autoware.git "$HOME/rmw_agnocast"
cd "$HOME/rmw_agnocast"
git describe --tags --exact-match
```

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

The [Pilot 4 qualification record](PILOT4.md) covers both clients, their
shared driver, the eight-hour guest run and the limits of the native timing
comparison. The [experiment archive](https://github.com/paulsohn/autoware/tree/experiment/rosidl-buffer-clean/experiments/rmw-agnocast/pilot4) contains the timing scripts and compact results.

- [Pilot 3 evidence and limitations](PILOT.md) covers deployment assumptions,
  latency tradeoffs, failed runs and the scope of testing.
- [RMW tests](src/rmw_agnocast/test/README.md) and the
  [standalone rehearsal](qualification/README.md) exercise a local install
  without Autoware. [Pilot 3 lifecycle tests](DEPLOYMENT_TESTS.md) covered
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
| `src/rcl` | [Lyrical 10.4.7](https://github.com/ros2/rcl/tree/ca4e21909c8898e73d529dad04145e7736ffbe90/rcl) with the publisher loan return fix for shutdown. |
| `src/rclcpp`, `rclcpp_action`, `rclcpp_lifecycle`, `rclcpp_components` | [Lyrical 32.0.8 branch snapshot](https://github.com/ros2/rclcpp/tree/53681ba39c7c0bd2f889108bad85793c0ab39828) with [client-side cache synchronization](qualification/v3/client-cache/README.md), loan lifetime fixes and sequential wait changes. |
| `agnocast_heaphook/`, `agnocast_kmod/` | Host runtime sources from [AWF Agnocast 3.0.0](https://github.com/autowarefoundation/agnocast/tree/cf62796f7b4953001584307b28033b1d982bccff). The pilot driver adds subscriber slot reuse and publisher history reclamation. Both host components sit outside the colcon overlay. |
| `src/agnocast_transport` | Shared transport and heap hook entry point using 3.0.0 named pools and the ioctl header from agnocast_ioctl_wrapper. |
| `src/agnocastlib` | Native C++ client, executors and bridge. Native discovery, CLI tools and components are sibling packages. |
| `src/agnocast_buffer` | Optional read-only access to shared ROS Buffer payloads for C++ subscribers. |
| `src/rmw_agnocast` | Native RMW implementation. |
| `src/rmw_agnocast_gateway`, `src/rmw_agnocast_discovery_msgs` | Gateway, installed network configurations and discovery interfaces. |
| `examples/` | Member-function talker and listener from [ros2/examples](https://github.com/ros2/examples/tree/cc721964a79192e46db0111c0ba9f6a831fc9395/rclcpp/topics). Each example builds one executable. |

The original overlay history was extracted with `git filter-repo` from [the tested colcon revision](https://github.com/paulsohn/autoware/commit/1592a744da2d46b06ea10fa0a8b9646f4c9bf64b). History follows the selected packages and migration guide, with package directories moved to their current paths. Original commit IDs changed during filtering. The source experiment retains the benchmark fixtures and journal.

The host runtime history was filtered separately before the 3.0.0 refresh. It includes the earlier paths `kmod/`, `src/agnocast_heaphook_rust/` and `src/agnocast_heaphook/`. To follow an individual file across renames, run `git log --follow -- agnocast_kmod/agnocast_main.c` or `git log --follow -- agnocast_heaphook/src/lib.rs`.

Both clients depend on `agnocast_transport`. Applications using the ROS middleware can omit the native client and its tools. Local graph queries use the RMW graph registry. Cross-island route discovery uses the gateway and `rmw_agnocast_discovery_msgs`. Native observer tools do not receive endpoint annotations from the RMW.
