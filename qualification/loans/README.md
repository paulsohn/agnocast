# Who owns a loan?

A callback can keep a message after it returns. Can the publisher reuse the
storage in the meantime? The CPU model says **only after the last claim is
gone**. Two additional models examine what happens before a sample reaches
that protocol, when a publisher transfers a Buffer or shuts down with an
outstanding loan. A separate model checks how a waiting executor learns
that a worker has admitted a sample.

## Repeat the checks

Use Linux, Bash and Java 21. From the repository root run

```bash
mkdir -p build/tla
curl -fL https://github.com/tlaplus/tlaplus/releases/download/v1.8.0/tla2tools.jar -o build/tla/tla2tools.jar
bash qualification/loans/check
```

The [runner](check) checks the jar's SHA-256, runs TLC with one worker and
writes each configuration and trace under a fresh directory in `build/tla`.
Set `TLA_JAR` and `TLA_OUT` to absolute paths to use other locations.
No ROS installation, kernel module or live endpoints are needed.

A successful run includes **11 passing configurations and 25 expected
counterexamples**. The runner checks the exit status and diagnostic of each
negative control. For example, read `ros-rcl-only.log` to see why allowing
late returns alone is insufficient.

| Model | Bounds | Distinct states explored |
| --- | --- | ---: |
| Typed loan | 2 readers, 2 slots | 97,760 |
| Buffer view | 2 readers, 2 slots | 104,464 |
| Typed fan-out | 3 readers, 1 slot | 42,848 |
| Overlapping views | 1 reader, 3 slots | 12,928 |
| Pinned Lyrical, strict shutdown | 1 loan, at most 1 move | 28 |
| Pilot 6, shutdown allowed during a loan | 1 loan, at most 1 move | 52 |
| Buffer handoff | 2 local loans, 1 reservation unit | 2,208 |
| Blocking, with and without readiness reuse | 1 worker, 1 waiter, 1 sample | 187 each |
| Adaptive, with and without readiness reuse | 1 worker, 1 waiter, 1 sample | 418 each |

TLC checked all reachable states within each of these bounds. Each model
checks a separate part of the protocol. Their composition and the C++
implementation still require review and runtime tests.

## Shared CPU storage

[CpuOwnership](CpuOwnership.tla) describes a slot that a writer borrows,
then either cancels or seals for readers. A sealed slot can be reclaimed
only when no reader claims it. [PilotLoans](PilotLoans.tla) checks that
the more detailed protocol preserves those rules when projected onto the
abstract one. Both models and the base configuration carry over unchanged
from Pilot 5.

* A notification alone grants no ownership. A successful receive pins the
  sample, including the interval before it enters the local queue.
* Each reader can hold a sample in transit, in the queue, after a take,
  during a callback or through a retained reference. Multiple references
  from one reader to one sample share one driver pin. Queue eviction or
  callback return can release only the claims that actually ended.
* A typed loan keeps its subscription alive. A retained byte view can
  outlive the reader while keeping the registration and sample alive.
  Retirement removes a sample from history without revoking those claims.
* With cooperative release and weak fairness for cleanup, crashed readers
  are reaped, eligible retired slots are reclaimed and coordinated stop
  eventually drains. Weak fairness means a continuously enabled cleanup
  step eventually runs. There is no deadline or forced release of a live
  application's retained reference.

Compare the [queue](../../src/rmw_agnocast/src/sample_queue.cpp),
[reader](../../src/rmw_agnocast/src/reader.cpp),
[take path](../../src/rmw_agnocast/src/subscription_take.cpp) and
[driver](../../agnocast_kmod/agnocast_ioctl.c). Ten controls exercise
lost or leaked pins, premature release, continued writer access and
missing cleanup progress.

## Publisher shutdown

[PublisherShutdown](PublisherShutdown.tla) asks whether a successful
borrow has exactly one final disposition, with the correct owner.
An allocator allocation goes back to its allocator. A middleware loan
must be consumed by publication or returned to the middleware. Shutdown
can occur between selecting a publish path, releasing the C++ wrapper,
validating the publisher and entering the RMW.

The comparison uses the [pinned Lyrical sources](../upstream/README.md#ros-2-lyrical)
at `rcl` ca4e21909 and `rclcpp` 53681ba39. These are model traces for
those source paths. Later upstream revisions may differ.

**Strict shutdown.** The application stops borrowing, settles every loan
and only then shuts down the context. [PublisherStrict.cfg](PublisherStrict.cfg)
uses the pinned behavior with all patch switches off. It checks that the
loan has completed at shutdown and that shutdown eventually occurs. The
application must enforce this ordering across threads, including any
signal handler that initiates shutdown. This is a possible application
contract. The model assumes the ordering rather than deriving it from ROS.

**Shutdown during a loan.** Pilot 6 allows context shutdown while the
publisher still exists and a loan is outstanding. This distinguishes two
questions. Which owner should reclaim the storage? Can the client still
reach that owner after shutdown? The first concerns allocator correctness.
The second requires a lifecycle policy. The pinned
[`rcl_shutdown` contract](../../vendor/rcl/rcl/include/rcl/init.h)
invalidates derived objects and permits calls on them to fail.

The first two rows below use identical implementation switches. Only
the allowed shutdown ordering changes. The remaining rows allow shutdown
during a loan.

| Configuration | What TLC found |
| --- | --- |
| Pinned pair, strict shutdown (`ros-strict`) | All paths settle the loan correctly and reach shutdown. |
| Pinned pair (`ros-lyrical`) | Borrow from the RMW, shut down, destroy the wrapper. Asking about current loan support selects the allocator for a middleware loan. |
| Only the rcl change | Allowing a late return cannot help if the wrapper chooses the allocator instead. |
| Only the rclcpp change | The wrapper remembers the owner, but rcl rejects the return after shutdown. The loan remains outstanding. |
| Both changes without recovery on rejected publication | Select loaned publish, shut down, release the wrapper, fail validation. The RMW never received the loan and the wrapper's deleter does nothing. |
| Return on every publish error | The RMW can consume the loan and then report an error. Returning it again gives two dispositions. |
| Bundled pair | All modeled paths complete with exactly one disposition at the right owner. |

See [LoanedMessage](../../vendor/rclcpp/rclcpp/include/rclcpp/loaned_message.hpp),
[Publisher](../../vendor/rclcpp/rclcpp/include/rclcpp/publisher.hpp) and
[rcl publisher validation](../../vendor/rcl/rcl/src/rcl/publisher.c).
The corresponding tests cover [late return](../../vendor/rcl/rcl/test/rcl/test_publisher.cpp#L975)
and [ownership and rejected publication](../../vendor/rclcpp/rclcpp/test/rclcpp/test_loaned_message.cpp#L148).

The publisher and allocator stay alive. Loan support stays stable until
shutdown. A move preserves origin. The application never manually releases
a raw loan. A valid return succeeds once admitted. A valid submission
entering this pilot's RMW consumes the loan even on a later send failure.
Check that assumption separately for other middleware.

## Buffer handoff

[BufferHandoff](BufferHandoff.tla) expands the publisher step that the
CPU model treats as atomic. Two loans compete for one unit of reservation
budget. One can finish publication or cancel while the other tries to reserve.

* Keep the charge through extraction from the publisher's loan table until
  the local loan is destroyed. This budget covers local reservations only.
  Published history and readers can still hold memory.
* Transfer only matching shared storage and leave no local owner of the
  transferred vector. Growth or replacement that invalidates the match
  requires a copy. A successful [reservation](../../src/agnocast_buffer/include/agnocast_buffer/reserve.hpp)
  alone cannot establish storage identity.
* Honor an explicit reservation even when the final payload occupies less
  than half the capacity, provided the storage still matches and the send
  proceeds. This last check is a performance policy. Copying would be safe.

The four controls release credit early, retain an alias, trust a stale
hint or ignore a valid hint. Compare [loan accounting](../../src/rmw_agnocast/src/publisher.cpp),
[transfer eligibility](../../src/rmw_agnocast/src/endpoints.cpp),
[move or copy](../../src/rmw_agnocast/src/message_codec.cpp) and
[Buffer tests](../../src/rmw_agnocast/test/buffer_check.cpp).

## Competing waits

[WaitHandoff](WaitHandoff.tla) models one eligible, non-expiring sample.
The worker and executor compete to acquire it. A single claim grants
admission. The executor can be absent indefinitely before registering.
Once registered, it may receive an event token, see a readable route or
wake internally during recent traffic. An old token can survive a prior
wait. Registration drains it and checks readiness under the context lock.

The model checks that a cached predicate stays valid while locked, a
successful wait has a ready queue or shutdown, and an internal wake
cannot cause an early timeout. It also checks eventual wakeup for a
persistent sample or shutdown, completion of finite waits, and worker
progress without executor registration while the context remains live.
Weak fairness assumes enabled worker steps and an active executor
eventually run, finite deadlines expire and the traffic window closes.
The model allows an idle executor outside a wait to stay idle.

The six controls drop the lock prematurely, report an internal timeout
to the caller, admit twice, omit the worker signal, omit the shutdown
signal or require a registered executor for worker acquisition.
See [wait](../../src/rmw_agnocast/src/wait.cpp),
[notification](../../src/rmw_agnocast/src/wait_registry.hpp) and
[paired waits](../../src/rmw_agnocast/test/admission_check.cpp).

The model abstracts the admission mutex as an exclusive claim and
coalesces signals into one token. It does not model competing takes,
sample expiry, descriptor errors, actual time intervals or CPU cost.
The four configurations compare protocol choices within the model.
They are independent of the runtime build.

## Limits

The models assume read-only access after publication, valid handles,
correct storage identification and atomicity of the indicated transitions.
They cannot enforce C++ callback constness, verify allocator provenance,
detect stale addresses after reuse or establish memory ordering. Reader
reaping abstracts the driver's cleanup. Publisher process crashes, delayed
raw returns across generations, counter wraparound, GPU work, payload
contents, latency and throughput are outside these checks.
