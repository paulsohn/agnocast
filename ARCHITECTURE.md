# How rmw_agnocast works

This ROS 2 Lyrical pilot asks whether ordinary ROS applications can share
whole messages on one Linux host while keeping their existing message types,
executors and tools. **Shared memory is the default transport. Whether a
particular operation copies data depends on the message and who owns it.**

The [tutorial](TUTORIAL.md) covers deployment and API limits. This guide
explains the current design, where it came from and what to challenge before
adopting it. It describes a research implementation. It makes no claim of
production readiness or real-time guarantees.

## Component boundaries

```text
ROS application or tool
    rclcpp or rclpy
    rcl
    rmw_agnocast ── graph records and wait sets
        │         └─ optional read-only agnocast_buffer views
        agnocast_transport ← Agnocast client (agnocastlib)
        shared pools, heap hook and /dev/agnocast

Optional topic gateway
    local RMW worker ── framed serialized data ── network RMW worker
    rmw_agnocast                                Cyclone DDS or Zenoh
```

| Component | Responsibility |
|---|---|
| [rcl](vendor/rcl/rcl) and [rclcpp](vendor/rclcpp/rclcpp) | The C layer permits outstanding publisher loan returns after context shutdown. The C++ layer remembers each loan’s original owner, coordinates per-node type-cache access, retains subscription loans through final release and clears notification callbacks before destruction. |
| [rmw_agnocast](src/rmw_agnocast/src) | Own ROS handles, graph, QoS matching, message conversion, wait sets, services and events. |
| [agnocast_transport](src/agnocast_transport) | Register endpoints, map publisher pools, acquire loans and report readiness. |
| [agnocastlib](src/agnocastlib) | Provide the Agnocast C++ API, executors and bridge independently of the RMW. |
| [Heap hook](agnocast_heaphook) and [driver](agnocast_kmod) | Direct allocations into shared pools during transport operations and track cross-process references and history. |
| [Gateway](src/rmw_agnocast_gateway) | Supervise separate local and network processes, translate serialized topics and optionally discover routes. |

A local **island** is a group of processes sharing a device, IPC namespace, effective user and accessible
`/dev/shm`. Use compatible builds and message layouts throughout it.
[Context initialization](src/rmw_agnocast/src/context.cpp) checks the
preloaded hook and the process's registered ROS domain. A context requesting
a different domain must run in another process. The driver capability check
reports deferred history support. Both drivers report 3.0.0. Check the
[loaded module against the local build](TUTORIAL.md#build-and-load-the-pilot-driver).

**Can an Agnocast client subscribe directly to an RMW topic?** The two
clients share a transport library but use different endpoint conventions.
The RMW constructs versioned routes from the domain, name, type, layout
and QoS. Matching the ROS topic name alone cannot connect the two APIs.
The optional gateway connects the RMW graph to Cyclone DDS or Zenoh.

## Follow a sample

1. [Endpoint creation](src/rmw_agnocast/src/endpoints.cpp) resolves the
   generated type and selects a versioned route using the domain, topic,
   type and representation. The writer advertises its reliability and
   durability through route suffixes. A reader attaches to compatible
   variants. C clients also need the generated C++ type support.
2. [Publication](src/rmw_agnocast/src/publisher.cpp) constructs a shared sample.
   The [message codec](src/rmw_agnocast/src/message_codec.cpp) determines which allocations can move with it.
3. A [transport worker](src/rmw_agnocast/src/transport.cpp) normally blocks
   on native descriptors. The [reader](src/rmw_agnocast/src/reader.cpp)
   checks expiry, deadline compatibility and filters, applies [queue policy](src/rmw_agnocast/src/sample_queue.cpp)
   and wakes waiters. A slow executor can therefore leave samples queued.
4. The executor [takes a sample](src/rmw_agnocast/src/subscription_take.cpp) through the RMW. A copy belongs to the
   recipient. A loan keeps the underlying storage alive until returned.
   A low-level arrival notification can run on the receiving worker itself,
   which matters when it drops the last subscription reference.

| Operation | Where the bytes go |
|---|---|
| Ordinary typed C++ publish without Buffer fields | The writer copies the object into shared storage. An eligible subscriber can take a loan on that object. |
| C++ publisher loan without Buffer fields | Inline-only layouts use shared storage directly. For supported dynamic layouts the writer routes allocations to the shared pool and checks the finished object before transfer. Other layouts use local staging. |
| Typed C++ message containing byte Buffers | The writer serializes metadata and stores payloads separately. Ordinary readers receive independent CPU bytes. Readers accepting the [agnocast backend](src/agnocast_buffer/include/agnocast_buffer/agnocast_buffer.hpp) can retain a read-only view of shared payloads. |
| C clients, serialized tools and service traffic | Generated codecs or serialized frames handle conversion. Fast CDR and generated Fast RTPS type support provide codecs. They do not start a Fast DDS participant. |

The Buffer path uses field introspection across message types.
For eligible C++ messages the endpoint [prepares a plan](src/rmw_agnocast/src/metadata_plan.hpp)
for primitive spans, strings and nested message sequences. Each sequence
stores a count followed by element records. The plan caches field offsets
and accessors. It never retains a message address. The writer keeps the
byte payloads separate. If a payload location depends on the sequence
index, the endpoint uses the generic recursive conversion instead.
A serialized reader reconstructs the message and emits ordinary CDR.
Both endpoints must agree on the private Buffer frame format.

A publisher loan can reserve shared capacity for the first direct byte
Buffer. The writer estimates capacity from the last four successful
payload sizes. A fresh [explicit request](src/agnocast_buffer/include/agnocast_buffer/reserve.hpp)
uses the requested size directly. After a successful hinted publication
the next borrow skips prediction so that the application can supply a new
size. Omitting that request may cost one copy. Completion revokes the loan's
reservation callback. The application can still reserve ordinary CPU storage
without a live callback. Transfer requires the original CPU allocation and capacity.
For automatic predictions, the writer copies when less than half the
capacity is used. An accepted explicit reservation allows transfer at
any fill level. The writer may reuse an existing prediction larger than
the explicit request. A retained frame keeps that entire allocation. The [loan examples](TUTORIAL.md#fill-a-byte-buffer-through-a-publisher-loan)
explain the budget. This optimization must remain optional for correctness.
It provides no direct GPU memory transport.

### Who receives the sample?

A subscription worker can receive messages while an executor is busy in a
callback. That lets the reader enforce history and queue limits independently
of executor progress. Pilot 6 also lets a waiting executor help. These are
two ways into the same queue.

**Direct acquisition** avoids a scheduling handoff. When a blocking
[`rmw_wait`](src/rmw_agnocast/src/wait.cpp) has one eligible subscription
and nothing is already ready, it can monitor the transport descriptors
alongside the worker. Whichever thread claims a sample first admits it
through the same [reader](src/rmw_agnocast/src/reader.cpp). If the worker
already owns admission, the waiter can sleep on a queue signal. A successful
receive leaves the sample queued for a later `rmw_take` or loaned take.
Waiting never grants the application a loan or runs its subscription callback.

Eligibility depends on the wait set, not the executor name. Other entities
such as guards can share the wait. Readers with deadline or admission-loss
tracking stay on the worker path. Registering an
[arrival callback](src/rmw_agnocast/src/rmw.cpp) also selects worker-only
delivery for the rest of the reader's lifetime. This allows EventsCBGExecutor
to receive notifications even when no thread calls `rmw_wait`. The separate
experimental `AGNOCAST_RMW_POLL_TOPIC` mode starts a selected reader without
its usual worker. It is outside the default behavior described here.

### Why wake before a message arrives?

**Adaptive waiting** is a separate latency and power tradeoff. Direct
acquisition works with an ordinary blocking wait. Pilot 6 additionally
requests short timed waits during recent traffic on the competing path.
Each wait set estimates the period from successive observations of ready
subscriptions. Intervals outside 1–250 ms reset the estimate. Otherwise it
requests waits of up to 1 ms for one estimated period plus 4 ms. An incoming
event can wake the thread immediately. After silence the waiter resumes
ordinary blocking.

A short internal timeout triggers a readiness check, never an early timeout
reported to the caller. The caller's deadline takes precedence. A readiness
result may be reused under the context lock and must be checked again after
unlocking to poll. The [bounded model](qualification/loans/README.md#competing-waits)
checks the handoff, progress and timeout rules under its stated assumptions.
It does not prove timing or energy behavior.

These intervals are pilot tuning choices, not ROS requirements. Repeated
wakeups can reduce time spent in deep CPU idle states and can cost CPU time
and energy, especially with many active wait sets. Pilot 6 enables the
policy by default on eligible waits and exposes no runtime selector.
For upstream review, evaluate acquisition independently and consider a
selectable waiting policy after measuring energy and scaling on target hardware.
No change to the [ROS wait contract](https://github.com/ros2/rmw/blob/lyrical/rmw/include/rmw/rmw.h#L2561-L2636)
is proposed.

## What guided the design

The project began with a loan experiment that delegated discovery and waits
to Cyclone DDS. That was useful for isolating costs, but it made the choice
of transport depend on which topic an application used. The standalone
design removed that dependency. These principles guide further work.

- **Keep the ROS application interface.** Build against the overlay, select
  the RMW at launch and use ordinary ROS endpoints. No application topic
  list is required. Unsupported operations should fail explicitly.
- **Zero-copy whenever possible.** Let eligible local readers use the same
  storage the publisher filled. Share only when ownership, lifetime and
  layout are compatible. Preserve ROS semantics and minimize the time
  allocations are routed to shared memory. When a reader needs a private
  copy or a different representation, isolate that work to its delivery
  path so other readers can still share the sample.
- **Separate delivery from scheduling.** The middleware acquires samples
  and reports readiness. The executor decides when to run subscription
  callbacks. A callback-isolated executor is optional.
- **Make networking explicit.** A local process can operate without a
  network RMW. An optional gateway owns communication across islands.

The lifetime rules below emerged later through failures involving retained
loans, endpoint destruction and shutdown. They are the current contracts to
preserve. The mechanisms that implement them are open to redesign.

### Application contract for zero-copy delivery

An ordinary ROS application can use the middleware without opting into
shared Buffer views. For performance-sensitive paths, use the ROS loan
and Buffer interfaces where the application can honor these rules.

- Request the Agnocast backend for read-only byte fields. Keep the owner
  returned by [`try_share`](TUTORIAL.md#optional-read-only-access-to-shared-buffer-fields)
  through the last read. If the view is unavailable, process the CPU
  representation with the same semantics.
- Write into storage you own. If a conversion already creates a private
  result, transform it in place once the original values are no longer
  needed. Never modify a borrowed read-only view.
- Keep [publisher loans](TUTORIAL.md#hand-a-publisher-loan-to-another-thread)
  short. Unrelated allocations on the borrowing thread can enter the
  shared pool while a routed dynamic loan is open. Allocate scratch space
  outside that interval. Fixed-layout loans and byte Buffer reservations
  do not route all application allocations into the pool.

A successful loan or publish does not guarantee copy-free delivery.
Applications must tolerate a copy. Performance tests should check which
storage the consumer actually received.

## Ownership and shutdown

For background, see the Agnocast authors’ [ipc_shared_ptr paper](https://arxiv.org/abs/2605.04226)
on tracking ownership across processes. The following sections describe
the pilot’s handling of ROS loans and endpoint teardown.

Three lifetimes can end at different times. A ROS handle can disappear
while a worker is inside a notification. A reader can retain a sample after
the writer closes. The code needed to destroy a message can live in a
library the application is ready to unload.

### When a publisher loan changes threads

The heap hook consults a thread-local counter to choose where allocations
go. A publisher loan can outlive the borrow call and move to another thread.
Leaving the counter raised across that interval could put unrelated
allocations in shared memory. For an inline loan the RMW closes the
allocation scope before returning the pointer, tracks the loan at the
writer, and restores the scope on the thread that publishes or cancels it.
The application must keep the publisher alive until then. See
[loan handoff](src/rmw_agnocast/test/topic_check.cpp) and the
[transport counter](src/agnocast_transport/src/agnocast_publisher.cpp).

For a dynamic loan the transport keeps a separate count for the borrowing
thread. Each registered loan owns one allocation scope. Removing the loan
from the writer ends that scope, even on another thread. The counter
survives until the last owner releases it. The heap hook reads the count
without allocating. Unrelated allocations on the borrowing thread can
enter the pool during this interval. See the
[application guidance](TUTORIAL.md#hand-a-publisher-loan-to-another-thread).

The writer [plans the storage checks](src/rmw_agnocast/src/shared_layout.hpp)
once from C++ introspection. On supported dynamic layouts it also looks for
a [generated visitor](src/rosidl_storage_cpp/README.md) matching the message
type hash and size. Without one it checks the enclosing range of live fields.
An empty sequence can hide private capacity, so this path copies the message
if a sequence is empty or a field lies outside the pool.

A generated visitor can inspect capacity. After the writer takes exclusive
ownership, it obtains the [local pool range](src/agnocast_transport/include/agnocast/ipc_utils.hpp)
for this operation. A shared message passes directly. Otherwise the writer
enables shared allocation for the repair. The visitor preserves reusable
allocations and replaces private ones. When nothing can be reused, it
can copy-construct the value and move it into the original loan. The
writer then inspects the result again. Failed repair or revalidation
falls back to a fresh shared copy while the source is still alive. If
that allocation also fails, publication can fail. The caller
must stop using the loan at handoff. A range check cannot prove ownership
or allocation lifetime.

The transport supplies the range without knowing message types. The
generator accepts a predicate without depending on Agnocast. The RMW
chooses how to recover. The split Agnocast client uses the same transport
and retains its own publication behavior.

### When a reader destroys itself

Ordinary destruction stops and joins the worker. If the last handle is
released inside that worker's notification, joining itself would deadlock.
Deleting the reader immediately would invalidate the receive stack.

1. [destroy_endpoint](src/rmw_agnocast/src/rmw.cpp) transfers deletion to
   the worker. [ReaderRetirement](src/rmw_agnocast/src/rmw_agnocast.hpp)
   records a pending join and marks the calling thread.
2. After the receive stack unwinds, the worker saves its thread handle and
   retirement reference. Deleting the reader destroys its transport too.
   Only saved locals are safe afterward.
3. Each retiring worker joins its predecessor. An external context finalizer
   waits for pending retirements and joins the last worker.
4. If a retiring worker finalizes its own context, the last worker deletes
   the private context and hands its thread to a process-wide join slot.
   The [implementation](src/rmw_agnocast/src/transport.cpp) keeps the
   middleware library resident so that cleanup can finish safely.

A blocked notification can delay shutdown. Application callbacks must keep
any state they need after subscription destruction alive independently.
A retained typed subscription loan can keep a reader matched. A shared
Buffer view pins the sample and registrations without requiring a running
reader worker.

### When a writer closes first

A remote reader may still hold a sample. The driver knows when the last
reference disappears. Userspace knows how to destroy the C++ object.
[HistoryReturns](src/rmw_agnocast/src/endpoints.cpp) connects those two
responsibilities. With the patched driver the RMW reserves a cleanup worker
before lending samples. While retired history remains, it retries every
5 ms. It retains the required message finalizer and pins the middleware
library when cleanup becomes asynchronous. Stock compatibility mode can
retain history until process exit.

**An acquired loan and a pending delivery have different guarantees.**
[Services](src/rmw_agnocast/src/services.cpp) use private request and reply
routes. Destroying the server before the client acquires its final reply
can discard it. Reliable publication has no per-reader acknowledgment here.
Keep the server alive until the client confirms completion when that matters.
A grace period cannot cover an arbitrarily delayed client or server exit.

## Discovery and recovery

The [local graph](src/rmw_agnocast/src/graph_registry.cpp) uses locked records under
`/dev/shm`, a cache and filesystem notifications. ROS tools query these
records. The driver separately manages actual transport registrations.
During churn a graph observation alone cannot prove sample delivery.

[Gateway startup](src/rmw_agnocast/src/gateway_start.cpp) is opt-in.
A context may join an existing manual owner or supervise an automatic one.
Manual owners require manual restart. Each automatic context has three
recovery attempts over its lifetime, including successful rejoins.
The [route supervisor](src/rmw_agnocast_gateway/gateway.py) keeps the two
RMWs in separate processes. Topic payloads cross that boundary as serialized frames.
Services and actions have no general gateway contract.

[Dynamic discovery](src/rmw_agnocast_gateway/gateway_discovery.py) exchanges
island snapshots and also observes ordinary network endpoints. Explicit
routes take precedence. If a local snapshot exceeds 64 KiB, announcing an
empty inventory withdraws discovered routes until the list fits. A partial
list could conceal an ambiguity. Configured routes continue. The separate
payload limit is 64 MiB. Recovery cannot replay missed volatile samples.

## What deserves redesign

These are review priorities, not a list of planned features. Each replacement
must preserve the behavior that motivated the workaround.

| Current compromise | Why it exists | What a replacement must demonstrate |
|---|---|---|
| Thread-local allocation counter managed partly by the RMW | A loan can move to another thread while heap interception is thread-local. | A transport-owned allocation scope restores the previous state on success, cancellation and exceptions, including cross-thread handoff. |
| Reader join chain and library retention | The last owner can disappear inside a notification. | Independent worker state survives callback teardown, external finalization still waits, and no worker executes unloaded code. |
| Periodic publisher reclamation | The writer can close before the last remote loan returns. | A transport completion signal permits exactly-once destruction after release or peer death without polling. |
| [Failed pool tracking](src/agnocast_transport/src/agnocast_subscription.cpp) | The driver reports a named pool mapping once per process. | Mapping failure rejects affected batches. Uncertain mapping state can stop new receives process-wide until restart. |
| Fatal transport count queries | Some inherited ioctl failure paths terminate the process. | Propagate an explicit unknown result without confusing a failed query with zero peers or a ready service. |
| Separate graph records and driver registrations | ROS needs richer metadata than the transport exposes. | Define and test how observations converge after creation, teardown, descriptor exhaustion and process death. |
| Experimental direct polling by topic | A wait set can sometimes avoid a worker handoff. | Preserve acquisition under slow callbacks, multiple waiters and notification registration before considering a different default. |

## How to review a change

Prefer designs where ownership types, scoped cleanup and explicit state
transitions enforce the rules. A fix that depends on every caller remembering
to pair two operations deserves extra scrutiny, even if it is short.

Start with the failure or measurable cost. Identify the layer that owns it,
the invariant that must survive and the test that would fail if the change
were removed. Ask who owns every resource on cancellation and shutdown,
which peers an error can affect, and what bounds memory, threads and retries.
Record when a workaround can be retired. Evaluate portability separately.
The shared C++ layout, Linux driver, allocator interposition and loader
extensions tie this implementation to a coordinated deployment. An
unchanged ROS application API does not imply binary compatibility.

Keep fixes to ROS client libraries independently reviewable. For example,
returning an outstanding publisher loan during shutdown belongs in the
client libraries. Choosing a safe shared allocation for that loan belongs
in the transport. A new executor policy should require changes to neither.

Use the [RMW contract suite](src/rmw_agnocast/test/README.md) for loan
handoff, reader retirement, history, QoS and failure paths. The
[gateway tests](src/rmw_agnocast_gateway/test) cover configuration,
matching, retries and framing. Use [guest checks](qualification/README.md)
for the installed stack. A passing local test does not qualify physical
multi-host delivery.

Verify zero-copy independently of latency. Trace storage from construction
through publication and take to the callback. A **whole-message** claim
covers the root object and every nested allocation, including vectors
and strings. A **payload-only** claim names the shared fields and accounts
for any metadata copied or reconstructed. A subscriber can borrow a
shared sample even when the publisher copied into it first.

For each supported path, test storage identity and retained contents
across processes and after cross-thread loan handoff. Test fallback with
private nested storage and empty containers that retain private capacity.
Check which threads route allocations into the pool and when routing
ends, including cancellation and exceptions. Record where each copy
occurs, why it was needed and how many bytes it moved. Treat an unexpected
copy on a path that promises sharing as a regression even when latency
improves.

For performance changes, compare equivalent ownership and delivery
semantics. Measure shared-view availability and completed copying
separately. Report sample loss, CPU and memory alongside latency. Separate
transport wakeup from executor dispatch and application work. Preserve a
slower control when it reveals a guarantee that a faster path drops.
