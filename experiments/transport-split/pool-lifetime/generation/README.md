# Pool generations and acknowledged cleanup

Experimental branch based on f31d0d92. The [original guest](../guest/README.md)
reproduced both a foreign cleanup request after IPC namespace turnover and
a blocked registration when a PID was reused in a live namespace.

## Protocol

The exit worker removes the process from the live PID table and moves its
record to a separate cleanup queue. Registration assigns a 64-bit pool ID
under the same lock, starting from a random offset. A publisher creates
`/agnocast@g<ID>`. Readers receive that ID alongside the mapped range.
An old unlink can therefore never target a new registration merely because
the PID was reused. A publisher retained by outstanding subscriber
references loses its dead owner PID.

The namespace's unlink daemon polls the same queue head until it acknowledges
that ID. It acknowledges only after successful unlink or ENOENT. If it dies,
a replacement can retry either case. A mismatched acknowledgement leaves the
head intact. The idle poll checks for live users under the registration lock
before deregistering the daemon.

This changes the kernel/userspace ABI. Use a matching driver and rebuilt
transport, including the native bridge's pool initialization. The receive
and take commands have new numbers because the array element size changed.
No change to the heap hook, RMW implementation or rclcpp was needed.

## Guest checks on 19 December 2026

Linux 6.12, driver srcversion D5BC561C44533FA6226978F. The baseline counts
are from the earlier [Pilot 3 run](../guest/result.txt). These are stress
fixtures with pid_max set to 512 inside the guest, not failure rates for
normal workloads.

| Observation | Pilot 3 | Candidate |
| --- | ---: | ---: |
| Foreign cleanup requests across 60 fresh IPC namespaces | 48 | 0 |
| Rejected registrations across 450 changing namespaces | 128 | 0 |
| Rejected registrations across 450 exits in one namespace | 240 | 0 |

The [probe](result.txt) drained all 450 outstanding exits. With two real
POSIX shared memory objects for successive owners of PID 490, unlinking the
old ID left the new one readable. Both a wrong acknowledgement and a
replayed acknowledgement left the correct work pending. A new daemon
recovered the original ID after SIGKILL before unlink and after unlink
but before acknowledgement.

A separate KVM guest used normal PID limits and the matching driver. The
transport IPC check passed. The native listener continued receiving while
graph_api, buffer_ipc and deadline ran under rmw_agnocast. The full serial
RMW suite passed 31/31 after the native pair stopped. No generation-named
pool remained after three seconds. The graph files and type registry are
separate objects. Discarded an initial run started before the build finished.

KUnit passed 282/282 with no skips. The test kernel has KUnit without GCOV,
so a scratch Makefile omitted the GCOV requirement and coverage flags.
KUnit uses simulated namespaces. The real mount identity path runs in the
unmodified guest module. The first run failed a lookup that used the exited
caller's domain. The revised fixture registers the same PID in that domain
again, checks the referenced publisher is retained and verifies the old
node stays absent from discovery.

## Replay

Use the [guest prerequisites](../guest/README.md#replay). From this directory
with a fresh scratch directory and an x86-64 kernel output tree, run

    scripts=$PWD
    cd "$(mktemp -d)"
    bash "$scripts/run" "$kernel"

For real clients, also enable KVM, virtio 9p and networking for loopback.
Prepare the [split installation](../../README.md) with the Pilot 3 heap
hook and patched ROS dependencies. Build at /ws in the Lyrical environment
using colcon, Release, Clang 21 and one build job. Build agnocast_transport
with tests, then agnocastlib and agnocast_sample_application with
ENABLE_AGNOCAST=1, then the split-adapted rmw_agnocast with tests.
Source the install between builds. From the same scratch directory run

    bash "$scripts/run-clients" "$kernel" "$lyrical_root" "$workspace" "$hook"

This mounts usr, ROS and the completed workspace read-only. Neither runner
loads a host driver. The host Linux 7.0.0-44 module compiled only, after
retrying an initial missing agnocast_main.o link failure.

## Before adoption

* The driver pins the POSIX mqueue mount and checks its superblock's
  s_fs_info on later registrations to identify dead IPC namespaces.
  This relies on Linux implementation details. Validate the lifetime
  rules on supported kernels or replace this mechanism.
* IPC namespaces and /dev/shm mounts can have different lifetimes.
  Retiring dead namespace metadata cannot remove a file left on a
  surviving shared mount. Separate mounts within one IPC namespace can
  also make ENOENT ambiguous. Require a common pool mount per live island
  and test mount teardown explicitly.
* A global scan on registration can become expensive with a large backlog.
  Live and pending non-daemon records share a 65,536 entry budget. A
  persistent unlink error blocks that namespace's queue. Exercise capacity,
  recovery and repeated concurrent shutdown before deployment.
* The kernel exit worker still receives numeric PIDs. The probe tests reuse
  after worker cleanup, not reuse while exit events are in flight. Validate
  that race separately. No latency qualification or host adoption yet.

## Delayed worker follow-up

After running the named generation probe, run `bash "$scripts/run-delayed" "$kernel"`
in the same scratch directory with KVM. A scratch-only two-second delay
after the first dequeue permits real PID reuse before processing. The new
owner registered immediately, survived the stale notification, rejected
duplicate registration while alive, and left exactly two generations for
cleanup. The tracepoint now marks registrations before queueing PID hints.
A full ring requests a scan of marked registrations.

KUnit passed 283/283, including repeated delayed hints for an application
and a discovery agent. The guest also confirmed a remaining limitation.
When an IPC namespace died and the tmpfs mount survived, its named file
remained. The probe explicitly removed it. This is a negative control for
testing unnamed pools. The earlier result.txt records the initial version.
