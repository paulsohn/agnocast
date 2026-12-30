# When can a descriptor or address be reused?

A live reader can lose its control socket while still dereferencing an
ordinary C++ pointer. **Keep the claim until an orderly drain or confirmed
exit.** This protects the reader, but an abandoned connection can retain
memory indefinitely. A timeout alone cannot resolve this tradeoff.

## Run the checks

Use the same pinned TLC jar as the [CPU loan checks](../../../qualification/loans/README.md).
From this directory, set TLA_JAR to the absolute jar path and run

```bash
bash check
```

The script checks the jar digest, copies the models to a temporary directory
and runs one low-priority worker with a 256 MiB Java heap. It verifies
the exit status and expected diagnostic for each counterexample. Keep the
directory printed at startup to inspect full traces.

| Configuration | Distinct states | Result |
| --- | ---: | --- |
| Two slots growing to four, two readers | 56,483 | Safety and progress passed |
| Two to four slots, one completion entry | 258 | Safety and progress passed |
| Three to six slots, four completion entries | 30,394 | Safety and progress passed |
| Four slots, cooperative reader first | 56,116 | Safety and progress passed |
| Four slots, cooperative reader second | 56,116 | Progress passed |
| Descriptor handoff, cooperative endpoints | 7,065 | Safety and progress passed |
| Lost control socket, no fairness | 11,989 | Safety passed |
| Lost control socket, abandoned peers eventually exit | 11,989 | Safety and progress passed |
| Address leases and writer exit | 869 | Safety and progress passed |

The two socket configurations explore the same reachable states with
different constraints on infinite executions. Twenty-nine additional checks
reproduced the expected counterexamples. The silent-reader counterexample
below is a limitation of the protocol even when implemented correctly.

## Descriptor handoff

[DescriptorHandoff](DescriptorHandoff.tla) checks a single reusable slot,
two independent readers and two successive connections per reader. It
refines [CpuOwnership](../../../qualification/loans/CpuOwnership.tla).
Submitting a descriptor establishes a claim before waking the reader.
Returning the sample ends application access. The writer retains its
ownership bit until collection or confirmed retirement. The projection
treats a sealed message still being distributed as sealed and preserves
the claim through queueing, wakeup and the application loan.

The model separates enqueue from wakeup and return from notification.
A crash may interrupt either pair or race an orderly drain. The ghost
variable `delayed` records earlier returns for testing replay against a
replacement. It requires no implementation storage.

- Losing a socket and dropping its claim immediately violates protection.
  Replaying an old completion against a reused index or clearing all
  readers' claims on one exit also violates protection.
- Keeping a silent reader's claim preserves safety. TLC can nevertheless
  leave a held loan outstanding forever after the socket disappears.
  Requiring eventual exit of that abandoned peer restores progress in
  this model. No such requirement is made for healthy peers.
- Disabling death observation leaves a dead connection registered.
  Suppressing return notifications can strand a completed sample while
  the writer is idle.

Progress assumes weak fairness for sealing, submission, service, retirement
and reclamation. This includes a live cooperative application eventually
releasing a held sample. An indefinitely paused reader has no such bound.
A successful drain abstracts the final control exchange in
[autonomous.cpp](../autonomous.cpp). Confirmed death abstracts pidfd readiness.
A separate wakeup flag represents each notification interval rather than
the Linux counter value.

## Address leases

[PoolLease](PoolLease.tla) follows one surviving reader and up to three
successive writers using two virtual ranges. Every writer uses the same
descriptor offset. A lease starts at the offer, including when the socket
still holds the file description. Writer exit can occur before mapping,
after enqueue but before notification, or while a reader holds a loan.
Under weak fairness for reader service and unmapping, each committed
message reaches the reader and each dead writer's leased range is released.

Dropping a lease on writer exit, ignoring a lease at replacement or
releasing the current mapping for an old return breaks safety. Missing
the exit wakeup strands a committed sample. Waiting for a dead writer to
collect a return prevents local release.

## How much headroom lets a reader keep receiving?

[ReaderProgress](ReaderProgress.tla) uses the [adapter's](../connection.rs)
depth-one queue, two simultaneous loans per reader and four reusable slots.
One writer offers each publication to two connections in sequence. A reader
can take a queued sample and return any held sample while fan-out is in
progress. The writer keeps the current slot reserved until both submissions
finish. Overflow displaces only that connection's unread sample.

**Four slots suffice for progress in this model.** A stalled reader may
hold two loans and leave a third sample unread. The writer needs a fourth
slot to construct the publication that displaces that unread sample. With
three slots, TLC reaches the following state even after the cooperative
reader returns everything.

| Reader | Held | Queued | Awaiting collection |
| --- | --- | --- | --- |
| Cooperative | None | None | None |
| Stalled | 1, 2 | 3 | None |

The writer cannot borrow, so it never reaches the overwrite operation.
This is a capacity limit specific to these bounds. Extra readers, deeper
queues, history, multiple simultaneous writers or lack of payload memory
can change it.

The two positive runs place the cooperative reader first and second in
the send order. Neither run requires the other reader to take or return
anything. Both assume continuous demand and weak fairness for the writer,
the cooperative reader's takes and returns, and collection of completed
returns from **both** connections. An enabled action that stays enabled
must eventually run. Queue replacement preserves a nonempty queue. Only
a take empties it. Repeated transitions between empty and nonempty thus
establish infinitely many successful takes, with no latency bound or
promise to deliver every publication.

The projection onto CpuOwnership counts held loans as abstract claims.
The separate Protected invariant checks both held and queued references.
Accounting checks that every slot on a connection has exactly one reason
to remain reserved. Returned slots are modeled as a set until collected.
This abstracts completion order and notifications. The
[underlying completion queue](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cal/src/zero_copy_connection/common.rs#L388-L390)
holds four entries at these bounds.

Five counterexamples distinguish capacity, safety and progress.

- Three slots permit the stall above.
- Removing every reader's claim on overflow violates protection.
- Keeping the displaced claim violates accounting.
- Blocking on a full queue lets the stalled reader stop publication.
- Failing to collect reader 2's returns can occupy all four slots even
  when neither reader holds a message. The earlier handoff model examines
  the wakeups required to collect those returns.

## Can the writer grow while a reader is stopped?

[SegmentGrowth](SegmentGrowth.tla) starts ReaderProgress with slots 1 and
2 active. When both are occupied, the writer can activate slots 3 and 4
in a second segment. The connection already allows two segments. Growth
preserves existing identities and requires no acknowledgement from the
stalled reader. A take includes successful local resolution of the segment.

TLC checks the CPU ownership projection, stable live slots, accounting
and repeated takes by reader 1 under the same fairness assumptions as
ReaderProgress. Moving old slots breaks stability. Disabling growth or
waiting for every reader to acknowledge growth can stop reader 1.

**Keep borrow credits separate from segment capacity.** Granting reader 2
a third loan on growth lets it hold three slots and leave the fourth
queued. This recreates the original stall at a larger size. The experiment
supports activating storage up to a negotiated ceiling while preserving
room to publish. It gives no guarantee for unlimited outstanding loans.

## What if the return queue fills?

[ReturnPressure](ReturnPressure.tla) isolates one connection. A take
combines allocation and delivery. Each slot has an identity equivalent to
a segment and an offset. Both segments reuse the same range of offsets.

1. Application release posts a completion immediately when there is space
   and no older retry. Otherwise it appends to a private FIFO and returns
   without waiting for the writer.
2. Held loans and pending retries share two borrow credits. Posting a
   completion restores a credit. Only writer collection or confirmed exit
   permits descriptor reuse.
3. The retry worker services the oldest pending return first. If the queue
   is full, it registers for notification and rechecks space before sleep.
   A collection after registration wakes a sleeping worker.
4. On confirmed reader exit the writer recovers all outstanding slots from
   its own ledger, including returns that only existed in the reader's FIFO.

TLC checks exact accounting, unique ownership within the connection and
both queue bounds. Every released slot eventually becomes reusable and
confirmed exit drains the ledger under weak fairness for retry, wait
registration, collection and reaping. No further publication or release
of other held loans is required.

The small configuration forces pressure with one completion entry.
[ReturnBurst](ReturnBurst.cfg) uses the adapter's four completion entries
and deliberately grows from three to six descriptors to exceed that
capacity. The current four-descriptor fixture alone cannot generate a
fifth distinct outstanding return.

Two progress failures reproduce at both capacities. If the writer collects
between a failed retry and wait registration, sleeping without a recheck
can strand the return. If newer releases can bypass the FIFO, they can
consume every free entry before the oldest retry runs. Other controls
detect discarded or duplicate returns, premature credit reuse, collecting
the same offset from the wrong segment and missing pending claims on exit.

## Limits

These are bounded protocol checks for the experimental iceoryx2 adapter.
The [growth probe](../growth.cpp) exercises segment activation and
deferred returns on one connection. The [autonomous manager](../autonomous.cpp)
combines both mechanisms for two readers. It reserves a borrow credit
for an exit drain and retains an unsent claim during page activation.
The models do not cover those combined transitions. DescriptorHandoff, ReaderProgress and
SegmentGrowth check refinement of the CPU contract. ReturnPressure checks
the return path separately. Their composition and the C++ and Rust code
remain unverified. Queue operations and registration with a space recheck
are abstract atomic steps. Mapping failures, payload exhaustion, allocator
internals, generation wraparound and OS scheduling remain outside these
checks.
