# rmw_agnocast · Pilot 5

Can ordinary ROS 2 nodes share dynamically sized messages across processes
without adopting a new client API? This branch implements a local RMW over
Agnocast 3.0.0 for ROS 2 Lyrical. It keeps ROS publishers, subscriptions,
executors and tools. The native Agnocast client and the RMW both use the
extracted transport. Neither client depends on the other.

**This is an independent, AI-authored research pilot for evaluation in a
disposable Linux VM.** It has not undergone a full human design review or
safety qualification. It is unaffiliated with the upstream ROS and Autoware
projects. This branch has a separate history from the upstream Agnocast tree.

## Try it

```bash
git clone --single-branch --branch rmw https://github.com/paulsohn/agnocast.git "$HOME/rmw_agnocast"
cd "$HOME/rmw_agnocast"
git rev-parse HEAD
```

Follow the [migration tutorial](TUTORIAL.md) to run the included C++
talker, listener and service call. Start with a disposable x86-64 Linux
VM where you can load a kernel module. A container shares its host kernel.

1. Build the patched Lyrical overlay with colcon. Build your application
   against its headers. No Agnocast wrapper, CIE or Autoware checkout is required.
2. Use the released 3.0.0 heap hook and build this branch's extended
   3.0.0 driver. Stock 3.0.0 lacks deferred history reclamation.
3. Select `RMW_IMPLEMENTATION=rmw_agnocast` and preload the hook in each
   local process. Run the [strict check](TUTORIAL.md#check-the-ros-process)
   before starting the graph.

Local topics use shared memory by default. Data may still be copied during
publication or take. Read the [ownership guide](ARCHITECTURE.md) before
opting into [subscription loans](TUTORIAL.md#treat-loaned-messages-as-read-only-in-callbacks)
or [shared Buffer views](TUTORIAL.md#optional-read-only-access-to-shared-buffer-fields).
Treat borrowed data as read-only.

Nodes must share the device, IPC namespace, effective user, domain and
compatible message layouts. There is no implicit DDS fallback. An optional
[topic gateway](TUTORIAL.md#7-record-the-native-talker-from-a-cyclone-peer)
connects selected topics to Cyclone DDS or Zenoh. Services and actions
remain local. See the [API and QoS limits](TUTORIAL.md#8-decide-which-processes-to-migrate-together).

## Help evaluate the pilot

The [evaluation record](EVALUATION.md) separates the eight-hour guest
run from comparative measurements and lists open review questions.
Start by comparing the same application under its usual RMW and this
overlay. Include intra-process communication if your components can
share a process. We especially welcome independent reproduction on
other machines, review of loan ownership and examples of unexpected copies.

Please include the commit, kernel, strict diagnostic output, process layout,
executor, QoS, payload size and a minimal reproducer. For timings, report
the rate, warmup, missing samples and timestamp boundaries. Distinguish
first readable access from completion of a private copy.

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
