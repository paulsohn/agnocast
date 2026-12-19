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

## Long-lived reader follow-up

On 19 December 2026 the [retry probe](retry/retry.cpp) exercised the same
driver (7413BC55A0A9A120D73EFBF) with 16 pool slots. It registers via ioctl
without the heap hook, calls the actual transport receive_and_map, and
releases each granted message even after mapping errors. It touches one page
per writer. See the [transcript](retry/result.txt). VM_PASS means the
experiment finished and tmpfs free space recovered between cases. The
probe reports failures of automatic recovery as observations.

* Lowering the reader's soft descriptor limit to zero produced EMFILE.
  Restoring it allowed a direct open of the original grant and a successful
  read. Through the transport, a second publication from the same writer
  still raised EMFILE. A new writer succeeded in the same reader.
* Reserving the first writer's address caused EEXIST. Removing the
  reservation did not restore delivery on the second publication.
  Unlike EMFILE, this failure happens after open consumed the grant.
* With one reader alive, the sixteenth successive writer failed to register
  after 15 writers exited. Discarded grants, failed opens and successful
  mappings all retained 15 pages and occupied 15 slots. Free page counts
  recovered after reader exit in all seven scenarios. The small test limit
  exposes the lifetime rule and does not predict the time to exhaustion
  with a default configuration.

The transport caches failed ranges, and the driver advertises a mapping
only once. A future retry protocol must preserve access to the file through
mmap and distinguish an unused reservation from a successful mapping.
Reclaiming successful mappings needs separate evidence that no reader can
still dereference a loan. A publisher exit alone is insufficient.

To replay, copy retry/ as /ws/src/pool_retry and fixture.hpp to /ws/src/
in the Lyrical workspace above. With the transport overlay sourced, run

    colcon build --base-paths src --packages-select pool_retry --executor sequential --cmake-args -DCMAKE_BUILD_TYPE=Release

In a fresh scratch directory prepare init/generation.ko as above, then run

    bash "$scripts/../generation/run-clients" "$kernel" "$lyrical_root" "$workspace" "$hook" retry
