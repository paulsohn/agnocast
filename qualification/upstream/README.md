# Reviewing the upstream differences

Review the first-parent commits in order. The two imports have full
upstream histories. The next commit splits the native client and transport
while retaining the AWF driver and ioctl header. This intermediate snapshot
is for source review and has no separate build qualification.

```bash
git log --first-parent --reverse --oneline cf62796f..HEAD
git diff cf62796f 8d2612c66 -- src
git diff 8d2612c66 HEAD -- agnocast_kmod src/agnocast_ioctl_wrapper
```

## Generate the patches

Run this from a full clone. All three pinned upstream revisions are
ancestors of HEAD. The script reads committed Git objects without changing
the checkout.

```bash
bash qualification/upstream/compare.bash
cd "build/upstream/$(git rev-parse HEAD)"
less runtime.patch
less transport.patch
less rcl.patch
less rclcpp.patch
```

The files show upstream on the left and the pilot on the right. Use them for
review. They omit the native client, new RMW packages and transport packaging.
They cannot reconstruct the whole workspace.

- `runtime.patch` covers the complete driver, heap hook and ioctl wrapper.
  The 3.0.0 heap hook has no changes.
- `transport.patch` aligns the five implementation files and eight source
  headers from `agnocastlib` with `agnocast_transport`. It renames the publisher,
  subscription and utils headers to `ipc_*` for comparison only. Two additional
  headers contain daemon and ioctl helpers. Mixed upstream files still show
  client code moving out of the transport. No source lines are filtered.
- `rcl.patch` covers the bundled `rcl` package. `rclcpp.patch` covers all four
  bundled C++ packages. Each C++ package carries a copy of the repository
  license. That is the only difference in `rclcpp_components`.

For a smaller second pass, run these commands from the checkout root with
branch history available. The first shows changes since the 3.0.0 port.
The second shows how the port adapted the existing transport. The third shows the verification fixture.

```bash
git diff 8d2612c66 HEAD -- src/agnocast_transport
git show 8d2612c66 -- src/agnocast_transport
git show HEAD:src/agnocast_transport/test/ipc.cpp
```

## How to read the patch list

Read **Pilot dependency** and **Upstream scope** independently. A fix can
be essential to the pilot and still belong in upstream ROS. For example,
remembering which allocator owns a loan matters to any middleware that lends messages.

- **Independent fix** addresses a failure in the pinned upstream implementation.
  It can be reviewed without adopting this RMW. Related fixes may need to land together.
- **Design proposal** needs agreement on an interface, ownership rule or
  synchronization strategy. The underlying problem can still exist upstream.
- **Pilot only** addresses behavior introduced by this implementation.
  There is no corresponding standalone fix to apply to the pinned source.
- **Cleanup** and **Optimization** have independent value without a correctness claim.

These are review recommendations. They imply no maintainer decision.
The last column distinguishes observed failures from consequences inferred
from the code. We tested the stack together and did not revert every change
in isolation. Commit IDs point to design history and may combine several changes.

## Agnocast 3.0.0

### Driver and ioctl wrapper

Review slot reuse in `d4c34a808`, retirement in `1afb99ef7` and its users in `efcb46f27` alongside the [ABI header](../../src/agnocast_ioctl_wrapper/include/agnocast_ioctl_wrapper/agnocast_ioctl_abi.h).
The slot fix can stand alone. The history changes require agreement between
the driver and userspace on who owns each payload.

| Change | Pilot dependency | Upstream scope | What happens without it? |
| --- | --- | --- | --- |
| Reuse subscriber reference slots | Reader churn | Independent fix | A live reader gets a bitmap slot independent of its external ID. On stock 3.0.0, registration 15,936 failed with `ENOSPC` while one publisher kept the topic alive. The revised driver completed 16,000 registrations. This fixes cumulative exhaustion, leaving the simultaneous reader limit in place. |
| Return unreferenced history in batches, ioctl 38 | Native client only | Design proposal | Stock removal discards entries without reporting payload addresses for destruction. Repeated publisher recreation grew pool usage even after readers released their samples. The native client uses this operation. It cannot by itself reclaim a sample still held by a reader. |
| Retire a publisher, ioctl 39 | Loans held past publisher teardown | Design proposal | Keep outstanding entries until the last reader releases them, then let userspace recover their addresses. Freeing everything at publisher teardown would invalidate held loans. Leaving everything allocated loses pool capacity. Both clients can use deferred retirement. |
| Probe deferred history, ioctl 40 | Detect retirement support | Design proposal | Stock and extended drivers both report 3.0.0. The probe lets the RMW reserve cleanup capacity and `check_runtime --require-deferred-history` reject an unsuitable driver. A successful basic exchange alone cannot establish this guarantee. |
| Drop the wrapper's rclcpp dependency, `437801990` | Optional build cleanup | Cleanup | The ioctl declarations need no C++ client library. Restoring the dependency pulls that layer into the transport build without adding runtime behavior. |

See the [native publisher tests](../../src/agnocastlib/test/integration/test_agnocast_publisher_counts.cpp)
for the two removal protocols and the [transport test](../../src/agnocast_transport/test/ipc.cpp)
for the shared path.

### Shared transport

The [transport sources](../../src/agnocast_transport/src) serve two consumers.
Use `transport.patch` for the first four rows. The last three changes can
be reviewed separately with `git show`.

| Change | Pilot dependency | Upstream scope | What happens without it? |
| --- | --- | --- | --- |
| IPC initialization and endpoints | Required by the RMW | Design proposal | The RMW needs pool setup, an unlink worker, type-erased endpoints and eventfd notifications without starting native discovery or constructing a native node. A late subscriber must also check retained history if the publisher stays idle. The coupled library lacks this standalone entry path. |
| Close pool descriptors after mapping | Descriptor limits under churn | Independent fix | The mapping outlives the descriptor. Keeping one open per mapped pool can exhaust the descriptor limit as peers restart. In a stock 3.0.0 test, descriptor counts rose from four to five to six as two views were mapped. Closing after mapping kept the count at four and both views usable. |
| Isolate failed mappings | Continue after mapping errors | Pilot only | Upstream already serializes receive through mapping and exits on a failed map. The pilot keeps that lock and records unavailable ranges so unrelated readers can continue. The driver reports a mapping once per process. Simply returning an error could expose an unmapped address later. If a record may have been lost, stop further receives until restart. |
| Distinguish rejected publication from uncertain completion | Recover publication errors safely | Pilot only | In this driver `ENOMEM` rejects before delivery. Copying the result back can fail after delivery. Treating both as rejection could free a live payload or duplicate it on retry. Recheck this assumption when changing the driver. |
| Receive `ENOMEM`, `0d6cb9b3a` | Keep unrelated readers running | Pilot only | The pilot introduced a process-wide stop for uncertain receive errors. A receive scratch allocation failure precedes cursor advancement and mapping grants. Without this exception, one such failure disables unrelated readers for the process lifetime. Other ambiguous failures still stop reception. |
| Thread allocation scope, `6038148fe` | Current loan implementation | Design proposal | `PublisherAllocationScope` routes allocations on the borrowing thread and supports release elsewhere. A process-wide borrow count can redirect unrelated workers' allocations. Private children can still enter a message, so allocation routing alone cannot establish provenance. |
| Pool range, `a0105343c` | Replaceable fast path | Design proposal | `local_pool_range()` lets [storage inspection](../../src/rmw_agnocast/src/shared_layout.hpp) reuse one range per traversal. Removing the API requires adapting its caller. Repeated checks or a conservative deep copy preserve correctness. Skipping validation could expose a private child to another process. |

## ROS 2 Lyrical

The [publisher shutdown model](../loans/README.md#publisher-shutdown)
checks two contracts. Pinned Lyrical passes when the application settles
all loans before shutdown. Pilot 6 also allows a shutdown request to
arrive while a loan is outstanding. Under that ordering, C++ must preserve
the allocation source and the C layer must allow cleanup to reach the RMW.
The existing [shutdown contract](../../vendor/rcl/rcl/include/rcl/init.h)
allows calls on invalidated objects to fail. Rejecting a late return is
therefore a lifecycle limitation. Passing middleware storage to the local
allocator is an ownership error.

The registry lifetime fix depends on the pilot’s cache design. The other
client changes can be evaluated independently of Agnocast.
A basic talker and listener can miss all the shutdown and concurrency cases.
The following PR links identify related proposals, without assuming their
merge status or exact equivalence to the bundled code.

| Change | Pilot dependency | Upstream scope | What happens without it? |
| --- | --- | --- | --- |
| `rcl` publisher return, `631b81b71` · [#1394](https://github.com/ros2/rcl/pull/1394) | Return loans after shutdown | Design proposal | Allow outstanding loans to reach the RMW after context shutdown and before publisher finalization. New borrows and publications remain blocked. The RMW can still reject the return. See [test_publisher.cpp](../../vendor/rcl/rcl/test/rcl/test_publisher.cpp). |
| C++ publisher ownership, `fed97e6d4` · [#3551](https://github.com/ros2/rclcpp/pull/3551) | Return loans to the right owner | Independent fix for allocation origin | Preserve the original owner across moves and destruction. Current loan support cannot identify the original allocator. Recovery when shutdown prevents publication before RMW entry additionally depends on the lifecycle proposal above. See [test_loaned_message.cpp](../../vendor/rclcpp/rclcpp/test/rclcpp/test_loaned_message.cpp). |
| Destructor diagnostics, `fed97e6d4` | Loan cleanup under allocation pressure | Independent fix | Constructing a logger before returning the loan adds a potentially throwing allocation to cleanup. Only log on failure. Allocation pressure reproduced termination in the upstream destructor with the pilot allocator. See the [isolated fix](https://github.com/paulsohn/rclcpp/commit/31d4d1ec). |
| Node type cache, `4f65f862f` | Concurrent use of a node | Design proposal | Concurrent endpoint creation, finalization and description queries can race upstream. The per-node registry and ticket queue are one proposed solution. Guard all participants, including generic endpoints, action, lifecycle and the native service bridge. Removing the guard also requires adapting that bridge. Direct C callers remain responsible for synchronization. The pilot adds no mutex in rcl. |
| Registry lifetime, `40a5f32fd` | Static teardown with this registry | Pilot only | A static TF provider released its subscription after registry teardown and aborted. Keep the registry and fallback lock alive for process lifetime. This refinement is specific to the chosen locking design. See [proposal, tradeoffs and tests](../reliability/concurrency/README.md). |
| Subscription deleter, `d101fe81f` | Timely release of the node | Independent fix | Release the captured node after guarded finalization. Weak handles can otherwise prolong node ownership through the deleter. Unmodified Lyrical reproduced delayed release three times on Cyclone DDS without loans. The isolated reset passed on Cyclone DDS and Zenoh. No separate context pin is required. |
| EventsCBGExecutor shutdown, `2a16c9940` · [#3550](https://github.com/ros2/rclcpp/pull/3550) | EventsCBGExecutor only | Independent fix | Unregister the shutdown callback before destroying timer resources. Concurrent shutdown could otherwise access released state. See the [shutdown test](../../vendor/rclcpp/rclcpp/test/rclcpp/executors/test_events_cbg_executor_shutdown.cpp). |
| Sequential wait, `150ba8d64` | Optional wait optimization | Optimization | Pass callables directly and avoid redundant retry bookkeeping. Restoring the original wait path costs extra work on this path. No loan guarantee depends on it. Check [wait-set tests](../../vendor/rclcpp/rclcpp/test/rclcpp/test_wait_set.cpp) for timeout behavior. |

Lyrical at the pinned revision already includes shared subscription loan
return and notification cleanup. Reviewers do not need to carry the earlier
subscription backports. The extra `type_description_interfaces` dependency
is test-only.

## Check source identity

The [manifest](source-trees.txt) records the kernel-backed Pilot 6 sources
at benchmark commit `3780a283f304bdd023e0cdb4b94aa19aef132565`.
The original reconstruction at `0a7508c67` matched the experimental tree
`4c03599bdee52f64e3143d13cd1c1e69556f284b`. Of the 26 recorded entries,
only `src/rmw_agnocast` changed between reconstruction and measurement.

From a full checkout of the pilot branch, compare the committed files with
the measured tree IDs. The separate iceoryx2 experiment changes the transport
and cannot use this check to claim source identity with Pilot 6.

```bash
bash qualification/upstream/verify-source.bash
```

This checks the host runtime, every selected source package and the
examples, including filenames, executable bits and symlink targets.
The comparison excludes repository infrastructure, unused upstream
packages, qualification scripts and documentation outside those trees.
Matching sources do not establish that a new build has identical binaries.
