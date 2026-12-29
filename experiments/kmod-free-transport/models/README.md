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
| Descriptor handoff, cooperative endpoints | 7,065 | Safety and progress passed |
| Lost control socket, no fairness | 11,989 | Safety passed |
| Lost control socket, abandoned peers eventually exit | 11,989 | Safety and progress passed |
| Address leases and writer exit | 869 | Safety and progress passed |

The two socket configurations explore the same reachable states with
different constraints on infinite executions. Eleven additional checks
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

## Limits

These bounded projections share design rules with the probes. Only the
descriptor model checks refinement of the CPU contract. Neither checks the
composition of both projections or proves the C++ and Rust code correct.
The models assume atomic queue operations, fresh identities and reliable
exit observation. They omit allocator internals, address negotiation,
generation wraparound, multiple outstanding slots per connection, overflow
and OS scheduling. In particular, the single-slot model cannot establish
continued throughput for another reader while a loan is retained.
