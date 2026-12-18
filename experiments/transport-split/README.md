# Restoring the native client above the Pilot 3 transport

This experiment starts at AWF Agnocast 2.4.1 (a6034b52). The control at
7297b517 includes the Lyrical build adjustments for agnocastlib and the
CIE configurator. Both use the same live Pilot 3 driver and heap hook.
This isolates the userspace split. It does not compare driver versions.

## What changed

* The transport starts from the agnocastlib directory in standalone
  v0.1.0-pilot.3 (4cfc845bc74845a74a4fe25a50f29838b1bdf5dd).
  The driver and heaphook trees match that tag exactly. The driver already
  differs from the AWF release. The hook also matches AWF 2.4.1.
* The transport package and exported target are now agnocast_transport
  and agnocast_transport::agnocast_transport. The heap hook already links
  libagnocast.so and failed to load when the transport used a new filename.
  Keep that name for the transport. Native consumers still find agnocastlib
  and link agnocastlib::agnocast, now libagnocast_client.so. Rebuild them.
  Do not overlay an old libagnocast.so. The CLI looks up the transport for
  the library version. The companion patch changes only package, target,
  header and class names in the Pilot 3 RMW.
* The transport owns process registration, the heap entry point, pool cleanup,
  domain parsing, the mapping lock, the borrow counter, reference release and
  the smart pointer. Its logger and IPC publisher have distinct names to avoid
  collisions with native C++ definitions. Restore friend access for native
  publishers. The transport supplies one complete tracepoint provider. Native
  trace wrappers remain in the client.
* The new common registration and publish helpers take resolved names, QoS,
  bridge role and an event descriptor (negative for explicit take). Explicit
  take and callback batches share the Pilot mapping failure state because the
  driver reports a new pool once per process. Native code retains fatal error
  handling, cached takes, callback order, typed allocation and invalidation,
  eventfd ownership, endpoint removal and count queries. Some ioctls therefore
  remain in native code. This is a shared data path, not a fully opaque driver
  interface. The RMW keeps its own acquisition and history policies.
* The transport calls an optional weak ELF symbol after registration and
  before heap setup. Only the native library supplies the existing bridge
  and discovery fork logic. This preserves early fork without making the RMW
  link the native stack. A native library loaded only after heap initialization
  cannot retroactively start these daemons. Use a linked native executable
  or native component container. Late loading in a generic ROS container
  and mixing both clients in a single process remain outside this check.
* Node, executors, TF, message filters, service/client logic and bridge routing
  remain native. Separate Lyrical adaptations use exported CMake targets
  (AWF #1730), replace logger.warn (#1717) and isolate ROS contexts in
  the CIE configurator (#1718, including a new multi-domain launch case).
  The last change affects configurator execution independently of the split.

## Reproduction

Use separate colcon workspaces for the control, the split native stack and
the RMW. Use a fresh Lyrical shell for each. All runs used a private IPC
namespace, loopback networking, ROS_DOMAIN_ID=87, Clang 21 Release (-O3),
one build job and a 3 GiB container limit. The active driver reported
2.4.1+rmw.1, srcversion D4B462B6C139F3CCA296C16. The hook SHA-256 was
cedeec37b527823fa1340e5b5ad3250562d2382ad37cbb1b367077471a502634.
Set AGNOCAST_HOOK to the absolute path of libagnocast_heaphook.so.
Make it discoverable by basename for native launches. Check the actual
driver and hook before running. No performance measurements here.

Use verify.bash from this directory for each mode below. Run the script
from the workspace root. These are condensed replay commands. The original
runs used separate shell fragments. The native test definitions expect the
hook inside the installed agnocastlib prefix. The script copies it there if
absent. Use disposable workspaces and the normal isolated colcon layout.

1. Run control in the 7297b517 checkout. Run native and then tools in the
   split checkout. The native path needs no RMW pilot sources. The bridge
   must be on for the CIE announcement test because it uses a ROS subscriber.
2. Run bridge, then plugin, then bridge again. The first pass exercises
   dynamic handling. Use a clean plugin install and check the process maps
   for libagnocast_bridge_plugins.so during the second pass. Loading the
   library alone does not prove which callback handled every message.
3. For the RMW-only workspace copy src/agnocast_transport alone under src.
   Export src/rcl, src/rclcpp, src/agnocast_buffer and src/rmw_agnocast from
   the standalone tag into consumer/. In consumer/ run git apply with the
   absolute path to pilot.patch. Run rmw. The build selects Zenoh during
   bootstrap. The tests explicitly select rmw_agnocast.
4. For the combined run put the same consumer/ sources in the split workspace.
   Reuse the installed rcl, rclcpp and agnocast_buffer prefixes from step 3
   at the same absolute paths (each workspace was mounted at /ws). Rebuild
   the RMW against the native workspace's transport with combined. Run
   links.bash, coexist and retest. This checks runtime overlay compatibility.
   It is not a full source rebuild of the native suite with patched ROS headers.
5. Compare the control and split build/agnocastlib/test_results/agnocastlib
   directories with python3 compare.py CONTROL_DIR SPLIT_DIR.

The replay requires the usual Lyrical development dependencies and an
available package.xml schema cache when offline. The native test path uses
Cyclone DDS for the ordinary ROS endpoints. The sample bridge launch checks
are scoped to default 1:1 and 2:2 plus reversed 1:1 and the service matrix.

## Scope of the control

Both sides already share 6196c151 and 7297b517. These adapt rclcpp shared
pointer signatures in CIE, logging and generic services, use a shared
notification guard for NodeBase, support re-enabling parameter changes,
update trace macro spelling, TF and message-filter headers and callback
binding, and use Lyrical CMake targets. The two newer NodeGraph queries
for client/server information by service throw unsupported. Native tests
adapt guard expectations, TF includes and a subscriber-side approximate
time fixture. No additional native core tests were changed for the split.
Pilot 3 also supplies a nonallocating topic comparison in the smart pointer
and stricter domain parsing. The typed publisher continues to use its native
loan implementation. No attempt was made to replace it with RMW loans.

## Functional evidence

* Raw transport test passed with the hook and device, including retained
  history, alias invalidation, cancellation and exceptional admission.
* Control and split each passed 20 native CTest programs. XML identities
  and outcomes matched for 667 completed and five skipped cases. All skips
  concern late timer creation in CIE (existing AWF #1263).
* The full native build covered 12 packages. Configurator 5/5, CIE launch
  8/8, CLI 93/93 and agent 147/147 passed. The discovery script verified
  auto-start, graph and type registry. One earlier launch shutdown failed
  with a string-capacity diagnostic and passed on repeat after applying
  the context fix. The cause of that individual failure remains uncertain.
* Dynamic handling and the generated Int64 and SumIntArray plugin install
  both passed the 1:1, 2:2 and nine service cases. Process maps confirmed
  the plugin loaded. Disabling the bridge breaks mixed ROS/native cases as
  expected. These tests used local ROS peers, not a second host.
* The RMW-only workspace passed the strict deferred-history runtime check
  and all 31 CTests without the native client in the workspace.
* The wrapper mode uses autoware_agnocast_wrapper, autoware_utils_rclcpp,
  autoware_cmake and autoware_lint_common under aw/ from the Autoware
  experiment a39a3587894c6b613db8e16a4b3fa96531149f4a. Enable Agnocast
  at build and runtime. Clang flagged braced scalar initializers and a
  write-only counter in wrapper tests. With CMAKE_COMPILE_WARNING_AS_ERROR
  off for those packages, the launch frontend test and 37 C++ tests passed
  without changing the wrapper.
* The combined install passed the same readiness check and 31 RMW tests.
  ldd resolved both clients to /ws/install/agnocast_transport/lib/libagnocast.so.
  Neither client linked the other. The transport loaded neither rcl nor
  rclcpp. Native code resolved the overlay copies of both. With the native
  talker and listener running, the callback count grew from 1 to 25 while
  graph_api, buffer_ipc and deadline passed in separate RMW processes. This
  demonstrates coexistence on separate topics. It does not establish
  native-to-RMW wire or object compatibility.
* The final native retest under the combined overlay passed 20/20 and
  matched the same 667 completed and five skipped identities. The condensed
  link and coexistence scripts also passed a second run. Other replay modes
  were syntax checked and assembled from the original individual runs.

## Stage 5 remains open

Target 1.00x and gate both median and p95 separately at 1.05x relative
to the coupled control. Use clean matched prefixes, identical ROS headers,
the same driver and hook, equivalent configurator fixes and either the same
plugin set or none on both sides. Alternate order in repeated quiet runs.
Compare callback entry and completed work separately. Check sample counts,
drops, CPU and memory alongside latency. The functional runs above are
unsuitable for estimating any of these ratios.
