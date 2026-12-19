# Unnamed pool lifetime experiment

19 December 2026, Linux 6.12 x86-64 guest. The normal driver for both
client and lifecycle tests was 7413BC55A0A9A120D73EFBF. This branch is
experimental. Rebuild the driver and both client stacks together.

## Why change the backing file?

Generation IDs prevent an old unlink from deleting a replacement's pool.
They cannot clean up a named file when its daemon and IPC namespace vanish
while the tmpfs survives. The [named control](../generation/README.md)
reproduced that orphan again on this driver.

The transport now requests an unnamed tmpfs file under /dev/shm. It uses
the mount's existing capacity limit. The kernel holds a file reference
for the live owner and reserves a reference for each first mapping grant.
The reader exchanges the grant for a read-only descriptor. Its mapping
then retains the pages. Reader exit releases unused grants. There is no
pool pathname or unlink daemon on this path. Named registration remains
in this test driver as a control, including its Linux mqueue dependency.

Two failed experiments shaped the protocol.

* Looking up the live owner at open time failed with ENOENT if the writer
  exited between receive and open. Holding the file at grant time closed
  that window.
* A one-page file passed while the real 16 GiB sparse file failed to
  truncate with EINVAL. Adding O_LARGEFILE to creation alone then failed
  with EOVERFLOW on reader open. Both opens now use it. The probe truncates
  to the driver's full configured size and touches one page per pool.

## Results and replay

Use the [kernel and client prerequisites](../generation/README.md#replay).
Run from this directory with the same variables, a completed /ws colcon
build using this branch, and KVM available.

    scripts=$PWD
    cd "$(mktemp -d)"
    bash "$scripts/run" "$kernel"
    cp init/normal.ko init/generation.ko
    bash "$scripts/../generation/run-clients" "$kernel" "$lyrical_root" "$workspace" "$hook"

Run the generation runner and its run-delayed companion in another fresh
directory. The [delayed worker](delayed.txt) slept two seconds after its
first dequeue. A new registration with the recycled PID survived the old
event. That probe uses named registration to observe both generations.
The worker marks the exiting registration before enqueueing. Registration
can drain that mark early. A stale PID notification cannot drain an
unmarked replacement.

[Lifecycle transcript](result.txt)

* Both kill points around reader open preserved the granted data. All
  pages returned after 20 reader crashes with outstanding grants.
* 450 fresh IPC namespaces shared a surviving tmpfs. Another 450 owners
  ran in one namespace while eight unacknowledged named exits blocked
  further named registrations in a reduced-capacity driver. Each series
  included 225 SIGKILL exits and restored the original free page count.
* With a ring of eight entries, a two-second worker delay and 16 slots,
  the seventeenth live allocation failed with ENOMEM as expected. The
  overflow rescan ran and both bursts of 16 slots were reclaimed.

[Client transcript](clients.txt) includes the transport IPC check,
native callbacks during three RMW scenarios, and all 31 serial RMW checks.
KUnit passed 283/283 using the earlier scratch coverage adjustment.
The host 7.0.0-44 module compiled after retrying a missing agnocast_main.o
link failure. It was never loaded.

## Decision

Keep unnamed pools for further testing. Drop the named control and its
mqueue assumptions from any proposed production implementation. A full
named queue remains blocked for named clients. Mixed clients are outside
this experiment. The control code is not a compatibility promise.

Before adoption, test first-map failures and retry semantics, including
descriptor exhaustion, mount mismatches and unconsumed grants in a
long-lived reader. Readers currently require the same tmpfs superblock.
The first-open lookup scans allocator slots. Measure startup and steady
state separately. Run longer integrated churn before host qualification.
