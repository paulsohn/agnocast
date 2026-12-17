# rmw_agnocast

A ROS 2 Lyrical middleware for same-host communication using Agnocast shared memory. Ordinary ROS applications select it with `RMW_IMPLEMENTATION=rmw_agnocast`. Use the released Agnocast 2.4.1 heap hook and the patched kernel module in this checkout. The stock driver supports short compatibility tests but can retain publisher history until process exit. An optional gateway connects selected topics to a Cyclone DDS or Zenoh network.

[Build the overlay, run the examples, record locally, and configure a gateway](TUTORIAL.md).
[Read the architecture, ownership rules and design tradeoffs](ARCHITECTURE.md).

## Source layout and provenance

| Location | Contents and source |
|---|---|
| `src/rcl` | Patched [ros2/rcl Lyrical 10.4.6](https://github.com/ros2/rcl/tree/3266126f461b1f6774769d632f75248b4cd50179/rcl). A per-node lock protects type registrations and type-description responses. |
| `src/rclcpp` | Patched rclcpp package from [ros2/rclcpp 32.0.3](https://github.com/ros2/rclcpp/tree/9a1e199abeea7ac07363d5c890bdf9078d2d3b3d/rclcpp), including shared ownership for retained subscription loans. |
| `agnocast_heaphook/`, `agnocast_kmod/` | Host runtime sources from [AWF Agnocast 2.4.1](https://github.com/autowarefoundation/agnocast/tree/a6034b52ef9ce798a668fbafba9ce15e46436846). The kernel module includes local patches for publisher history reclamation. Both host components sit outside the colcon overlay. |
| `src/agnocastlib` | IPC transport derived from [AWF Agnocast 2.4.1](https://github.com/autowarefoundation/agnocast/tree/a6034b52ef9ce798a668fbafba9ce15e46436846), including the Lyrical and standalone middleware changes. |
| `src/agnocast_buffer` | Optional read-only access to shared ROS Buffer payloads for C++ subscribers. |
| `src/rmw_agnocast` | Native RMW implementation. |
| `src/rmw_agnocast_gateway`, `src/rmw_agnocast_discovery_msgs` | Gateway, installed network configurations and discovery interfaces. |
| `examples/` | Member-function talker and listener from [ros2/examples](https://github.com/ros2/examples/tree/cc721964a79192e46db0111c0ba9f6a831fc9395/rclcpp/topics). Each example builds one executable. |

The original overlay history was extracted with `git filter-repo` from [the tested colcon revision](https://github.com/paulsohn/autoware/commit/1592a744da2d46b06ea10fa0a8b9646f4c9bf64b). History follows the selected packages and migration guide, with package directories moved to their current paths. Original commit IDs changed during filtering. The source experiment retains the benchmark fixtures and journal.

The host runtime history was filtered separately from the same upstream release. It includes the earlier paths `kmod/`, `src/agnocast_heaphook_rust/` and `src/agnocast_heaphook/`. To follow an individual file across renames, run `git log --follow -- agnocast_kmod/agnocast_main.c` or `git log --follow -- agnocast_heaphook/src/lib.rs`.

This agnocastlib provides kernel registration, shared pools, event notifications and message loans. It omits the native node API, bundled executors, bridge and discovery agent. Use a separate overlay for applications built against the upstream Agnocast C++ API. Local graph queries use the RMW graph registry. Cross-island route discovery uses the gateway and `rmw_agnocast_discovery_msgs`. Native observer tools that read the upstream type files cannot obtain those endpoint annotations from this build.

## Performance regression benchmark

The Autoware colcon experiment hosts the native Agnocast, standalone RMW, Cyclone DDS and Zenoh workload suite. From the provisioned experiment checkout, run the following command with the path to this repository. The historical crop and synchronizer fixtures expect the old PointCloud2 backend. Use the pinned revision below to reproduce that matrix. For the current Buffer layout, see the [RMW contract tests](src/rmw_agnocast/test/README.md).

```bash
bash experiments/rmw-agnocast/standalone/benchmark.sh full build/replay-main ../rmw_agnocast f9a71798315b55eacff4b1673545be3fd594ecb6
```

Use `smoke` in place of `full` for the four-stack Path check. The optional fourth argument selects a Git revision. The command pins the historical standalone commit directly. See the [benchmark guide](https://github.com/paulsohn/autoware/blob/b8fd77b8c70f06d1be972b1322ae77dc68959840/experiments/rmw-agnocast/standalone/BENCHMARK.md).
