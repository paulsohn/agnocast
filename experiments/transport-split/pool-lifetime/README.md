# Native pool lifetime investigation

On 19 December 2026, after Stage 5, the same Pilot 3 driver
(D4B462B6C139F3CCA296C16) and B install reproduced a missing pool with
only the preloaded heap hook and sleeping processes. No node, publisher,
subscription, ROS graph or executor was necessary.

## Evidence

In premature-unlink.log, the fifth private Docker launch, local process 31
created its pool and it appeared in the first snapshot. Process 56, the
cleanup daemon, successfully unlinked that name at 1797639909.717644.
Process 31 called exit_group at 1797639910.379238, 661.594 ms later.
The same daemon attempted that name again after exit and received ENOENT.
A reader trying to map the pool after the first unlink can no longer open
it. Existing mappings survive, so an early reader can still work.

In foreign-cleanup.log the only application pool was 22. Before it exited
the daemon tried names 208 and 207. Five of ten single-application fresh
containers produced such unmatched attempts. The ten IPC namespaces had
ten distinct NS_GET_ID values but all used inode 4026532821. Checking
the inode alone cannot distinguish these lifetimes on this kernel.

In 12 alternating fresh-container pairs, five plain launches had 11
ENOENT unlinks in total. None occurred in the traced workloads after
a preliminary cleanup. No live name disappeared between snapshots in
either arm of this follow-up. One plain launch registered only ten of
eleven applications. The journal reported an already registered global
PID (1827723). No earlier exit for that PID was confirmed. Local PIDs differed between arms, so these are diagnostics, not
an estimate of the probability of a collision. In a single container
the first of ten batches had two unmatched attempts and the next nine
had none. Each traced batch waited for its daemon to exit.

## Explanation and limits

The driver marks application records exited in agnocast_process_exit_cleanup.
It leaves them for a daemon. In agnocast_ioctl_get_exit_process the driver
compares the stored IPC namespace pointer against the caller's pointer
and returns the recorded local PID. A namespace can disappear before the
daemon drains the queue. The stored pointer does not hold a namespace
reference. A later namespace allocated at the same address can therefore
match old records. The userspace poll_for_unlink loop uses only the local
PID to construct the pool name. It sleeps for one second before polling,
consistent with the observed timing. A local PID collision can remove a
live pool. A stale global PID can also prevent new registration.

The successful premature unlink and unmatched names are observed. Pointer
reuse is the source-level explanation, not a measured kernel address.
The two optional kernel diagnostic sites were off, and enabling them
required sudo authentication. Even their inode fields cannot distinguish
the lifetimes above. Do not attribute the separate bridge timeout or
every individual benchmark failure to this cause without a trace.
The local AWF upstream/main snapshot de66a931 still compares IPC pointers
in agnocast_find_exited_process. These runs tested only the pilot driver.

## What to change

For measurements use a dedicated persistent container and wait for cleanup
before teardown. The temporary drain.py harness uses a Linux child subreaper
to wait for the orphaned daemon after a short preflight registration and
again after the application. It checks that the private pool directory is
empty. Six crop and six three-LiDAR regions launches passed with this
harness. Only use it with a timeout in an otherwise empty test container.
This is a functional test, not a replacement for timed qualification.

The durable solution belongs in the driver and cleanup protocol. Match
on a namespace lifetime identifier where available and reclaim records
even when their daemon disappears. Also protect the interval between
selecting an exited record and unlinking its name against same-namespace
PID reuse, for example with generation-specific pool names. Merely ignoring
ENOENT, comparing namespace inodes or pinning abandoned namespaces forever
would not resolve both cleanup and lifetime. Test namespace destruction,
same-namespace PID recycling and orderly last-process shutdown separately.

## Reproduction

Use the Stage 5 layout at /tmp/restore3 and run from its pool directory.
The scripts use B/launch, bench/env, B/ws/strace (a compatible strace binary),
and B/ws/{ns.py,drain.py} copied from here. Run sequentially with fresh
output names. The initial driver had already seen the benchmark's repeated
container teardown. A clean driver may have no queued old records.

    bash series test1 25
    bash pair probe 12
    bash check identities 10
    bash recheck graphs 6
    bash steady persistent.log

The series stops on the first missing live name. Review each trace for
registration errors and timestamps in addition to checking snapshots.
No driver reload, driver edits or system logging changes were made.

## Pilot impact

The tagged v0.1.0-pilot.3 sources have the same cleanup behavior. In
agnocast_kmod/agnocast_ioctl.c, ipc_eq compares pointers and
agnocast_ioctl_get_exit_process returns the local PID. In
src/agnocastlib/src/agnocast.cpp, poll_for_unlink differs from the split
transport in the logger name only. The driver commits the exit record
after copying the PID to userspace, before the daemon calls shm_unlink.
The issue therefore belongs below both clients. The reproducer did not
exercise an RMW workload or establish the incidence in other deployments.

Keep Pilot 3 as the comparison baseline. Treat rapid container replacement
on a shared driver as unqualified. Before recommending a successor, repeat
the fresh-namespace tests after both abrupt and graceful shutdown, check
that abandoned records are reclaimed, and verify that delayed cleanup
cannot remove a new pool after PID reuse. Exercise both native and RMW
clients with the proposed driver and matching userspace. A passing
[persistent benchmark session](../stage5/README.md#isolation-and-cleanup)
alone does not qualify that change.

The [guest experiment](guest/README.md) reproduces foreign records and
registration failures separately and compares two unadopted driver changes.
