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

## Split transport and retry follow-up, 19 December 2026

Each run loaded a module in a fresh Linux 6.12 guest. The exact AWF
control and the independent fix used a direct ioctl probe. Only the
integrated build ran the split native and RMW clients.

| Driver source | Guest srcversion | Evidence |
| --- | --- | --- |
| AWF #1663, 445d5cbb unchanged | 6CCA46528AE270587150D33 | [Original control](result.txt) |
| Same head plus 09e3cff4 only | 396ECB0238E86BB1EC08D6F | [Reservation rollback](patched.txt), KUnit 271/271 |
| Split port 41030dc1 before rollback | B5326C8E70B08F58F731F88 | Reproduced missing descriptors on both paths, KUnit 272/272 |
| Split port with rollback and capability query | 187F756DA940B0C0B85AE7E | [Driver](split.txt), [clients](clients.txt), KUnit 272/272 |

The integrated driver keeps Pilot subscriber slot recycling, deferred
history, marked exit processing and queue overflow recovery. It uses the
PR's raw spinlock and simple wait queue. The additional kernel test covers
delayed exit notifications. The scratch KUnit build disabled the coverage
requirement and flags. The live ioctl probes exercise real descriptor
allocation outside KUnit. The host 7.0 module compiled on retry but was
never loaded. The existing Pilot 3 heap hook was used for client checks.

The driver now reserves all required descriptors before changing the
cursor or taking message references. On EMFILE it cancels only reservations
and new mapping records for this call. Both receive and take retried the
same two original publications after 32 failures with one free descriptor.
A dup after each failure confirmed the available slot was returned.
The split transport checks a pilot-only capability on EMFILE before
permitting a later call. The independent AWF fix leaves the ABI unchanged.
No callback worker retry loop was added. The linked transport probe
explicitly retries receive_and_map and take_and_map. Native callbacks
continued during three concurrent RMW checks, then 31/31 RMW tests passed.

This covers descriptor reservation, not failures in copy_to_user or mmap.
Successful mappings still occupy slots for the reader lifetime. Review
the larger kernel scratch array and descriptor allocation under the read
locks before performance qualification. No latency claim is made.

### Replay

In separate fresh directories use the script above with no extra argument
for AWF, or one of these variants with the commit in the local object store.

    bash "$scripts/run" "$kernel" patched 09e3cff4
    bash "$scripts/run" "$kernel" split

For the integrated guest, use the [split workspace prerequisites](../generation/README.md#replay)
with the memfd branch. Copy probe.cpp and CMakeLists.txt into
/ws/src/memfd_retry and source the built transport. Build with the same
compiler as the workspace. In the Lyrical environment use

    colcon build --base-paths src/memfd_retry --executor sequential --cmake-args -DCMAKE_BUILD_TYPE=Release -DTEST_TRANSPORT=ON

From the split runner output directory on the host use

    cp init/agnocast.ko init/generation.ko
    bash "$scripts/../generation/run-clients" "$kernel" "$lyrical_root" "$workspace" "$hook" memfd
