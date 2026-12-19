# Comparing the AWF memfd proposal with unnamed tmpfs pools

On 19 December 2026 [PR 1663](https://github.com/autowarefoundation/agnocast/pull/1663)
was open at 445d5cbbe1c00c9b199323e74b075f2a93ac9518. It addresses
[issue 643](https://github.com/autowarefoundation/agnocast/issues/643).
The earlier 407f2510 commit is only one part of that series. The Rust
heap hook diff is in its test initializer.

Use the [guest prerequisites](../generation/README.md#replay) with KVM.
Fetch the PR head into the local Agnocast repository if missing. From
this directory run the following in a fresh scratch directory.

    scripts=$PWD
    cd "$(mktemp -d)"
    bash "$scripts/run" "$kernel"

The runner builds the unchanged PR driver against Linux 6.12, then a
static C++ ioctl probe against the matching headers. It loads modules only
in the guest. The probe reproduces the owner's memfd creation, size, mapping,
seals and registration. It does not run upstream ROS clients or the heap
hook. DONE means the observations completed, including negative cases.

## Findings

* [Transcript](result.txt), driver 6CCA46528AE270587150D33. Normal receive
  delivered a descriptor once. A reader could map and read the data after
  the writer had exited. Separate /dev/shm tmpfs mounts in one IPC namespace
  worked. A series of 450 registrations across fresh IPC namespaces with
  225 forced exits finished without registration failures.
* With 16 pool slots a persistent reader successfully mapped 15 successive
  publishers, released all samples and closed each descriptor. The next
  writer registration failed with ENOMEM. The mappings intentionally stay
  live until reader exit. This matches the [unnamed control](../unnamed/README.md).
  The test measures slot availability, not anonymous page consumption.
* With the soft descriptor limit set to zero for the first delivery,
  receive and take both failed with EMFILE. After restoring the limit and
  publishing another sample both calls succeeded with an address and zero
  mapping descriptors. The probe never dereferences that address.
  reference_memory records the reader before export_publisher_shm_info_to_user
  reserves descriptors. The export error path releases the descriptor
  reservations without undoing the mapping record. Native callback and
  take handlers at this revision exit on the first error. Continuing is
  an experiment for recoverable clients, not observed native behavior.

## Direction

Prefer testing a transport adapter for the AWF proposal before expanding
the local ABI. Direct descriptor delivery avoids a separate open operation
per new mapping. This is a design observation, not a latency result.
The local O_TMPFILE implementation uses the caller's /dev/shm mount and
its capacity limit. memfd changes that deployment contract. Confirm how
operators should bound memory before switching.

For recovery, make first mapping delivery retryable after descriptor
allocation fails. Account for cursor advancement and message references
as well as mapping state. Distinguish descriptor delivery from successful
mmap. Reclaiming successful mappings is separate and requires accounting
for live loans in the reader.
