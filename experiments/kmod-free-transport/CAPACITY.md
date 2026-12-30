# How many outstanding messages can the writer tolerate?

The four-slot result depends on one stalled reader, two retained loans and
depth one. Keep it as a test fixture. Size descriptor storage separately
from the allocator's payload budget.

## Direct connections

Let S be the number of stalled readers, H their maximum outstanding takes
per connection and D the unread depth. Assume one writer constructing one
sample at a time, no publisher history, safe overflow, one cooperative
reader that drains, and eventual collection of every return.

- For one common stream, budget **1 + S × H + D** slots to keep the
  cooperative reader progressing. At a completed fan-out boundary, unread
  samples are subsets of the same last D publications. Old held samples
  can all differ. The extra slot lets the writer construct the next sample
  before replacing the oldest unread one.
- With independently selected streams, budget **1 + S × (H + D)** under
  the same assumptions. Unread sets can now be disjoint too.
- These are progress budgets. Short bursts can still find all slots busy.
  They exclude multiple concurrent publisher loans, history, old connections
  overlapping replacement, extra application queues and payload exhaustion.

[capacity.cpp](capacity.cpp) opens real iceoryx2-cal IPC connections in one
process through the [private adapter](connection.rs). One reader immediately
takes and returns every publication. Each other reader holds two distinct
old samples. The writer checks every displaced offset and then drains all
connections. In the selective test only one stalled reader gets each
publication, in round-robin order. No application payload was timed.

| Total readers | Depth 1 | Depth 2 | Depth 4 | Depth 8 |
| ---: | ---: | ---: | ---: | ---: |
| 2 | 4 | 5 | 7 | 11 |
| 3 | 6 / 7 | 7 / 9 | 9 / 13 | 13 / 21 |
| 4 | 8 / 10 | 9 / 13 | 11 / 19 | 15 / 31 |
| 8 | 16 / 22 | 17 / 29 | 19 / — | 23 / — |

Each cell gives common / selective slot counts. With one stalled reader
the two schedules coincide. Dashes exceed the fixture's 31-bit mask.
All 16 common and 10 additional selective cases sustained 128 publications
at the listed count and stalled with one fewer. The harness checks the
union of occupied offsets before loaning. This is deterministic replay,
not an exhaustive proof for arbitrary schedules. The [TLA+ check](models/README.md)
covers both send orders for the two-reader, depth-one case.

The [upstream iceoryx2 publisher](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2/src/service/static_config/publish_subscribe.rs#L79-L87)
reserves for **all** configured subscribers, plus publisher history and
concurrent loans. Our direct connection adapter bypasses that policy.
Use the upstream conservative budget for admission until a shared suffix
is guaranteed. Count each distinct connection that can still hold claims.

### Return capacity

The [completion queue](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cal/src/zero_copy_connection/common.rs#L388-L390)
holds D + H + 1 returns. With collection deliberately withheld, the next
return failed after 4, 5, 7 and 11 returns at the four depths. Collecting
and retrying the same loan succeeded each time. Increasing the descriptor
table alone does not increase that limit. The [autonomous manager](README.md#autonomous-growth-and-return-pressure)
now distinguishes a full queue from a failed release, retains the claim
and waits for a collection notification. Budget for posted returns,
pending retries and unsent descriptors awaiting mapping acknowledgements
in addition to the held and queued samples in the table above.

## Kernel-backed Agnocast in this tree

This part is source inspection and a reference calculation. No live driver
test was run. The [publisher](../../src/agnocast_transport/include/agnocast/ipc_publisher.hpp#L75)
constructs the object first. The [driver](../../agnocast_kmod/agnocast_ioctl.c#L1048)
inserts a new entry, then searches outside publisher history and skips
referenced entries. It returns at most three old addresses per publish.
[Receiving](../../agnocast_kmod/agnocast_ioctl.c#L1275) pins individual
entries. [Returning](../../agnocast_kmod/agnocast_ioctl.c#L647) clears a
reference bit. An active publisher may still hold that allocation until
a later publish or retirement. Subscriber bitmap slots name subscribers,
not a fixed number of payloads.

For one publisher, depth P and equally sized samples, a trace with L
distinct old pinned messages plus a newer history needs P + L + 1 live
allocations at construction. The pinned set and history can overlap in
other traces. A stopped subscriber that never receives adds no pins.
The [RMW queue](../../src/rmw_agnocast/src/sample_queue.cpp#L25) can pin
unread messages independently of the application. KEEP_LAST bounds the
pending queue, but the held-loan map has no equivalent two-loan limit.
A batch in transit can also hold references before admission.

[history.py](history.py) computes example peaks with the checked-in ABI
limits. For two stalled readers and equal depth one, history alone peaks
at two messages. Two distinct old loans each raise this to six. One old
pending sample per reader raises it to eight, and one additional pinned
sample in transit each raises it to ten. These constructed traces assume
disjoint old pins, a drained cooperative reader and no additional backlog.
They are neither measurements nor universal upper bounds. The process
pool must also accommodate other publishers, nested allocations, allocator
overhead and temporary storage. No fixed count follows from its byte size.

## Reproduce

Use the [build-b setup](README.md) in an isolated IPC namespace, then run
from this directory.

```bash
cmake --build build-b
ctest --test-dir build-b -V -R capacity
python3 history.py
```

The full five-test suite passed in the private container with no Agnocast
device. The historical four-slot fixture and both client APIs are unchanged.
