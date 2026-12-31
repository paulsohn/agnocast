# Reviewing rmw_agnocast

Pilot 6 is an independent ROS 2 Lyrical experiment for processes on one
Linux host. Start with the [tutorial](TUTORIAL.md) to try it in a VM.

## What does an RMW add to Agnocast?

Agnocast lets processes share C++ objects whose data can span many
allocations. Its original client supplies its own programming interface.
The pilot exposes the same transport through ROS middleware calls so a
project can keep ordinary ROS publishers, subscriptions and executors.
The split Agnocast client remains a separate way to use that transport.

## Does every message travel without a copy?

No. A shared transport can still carry serialized bytes. Even a C++
message in shared memory can point to a vector allocated privately.
Pilot 6 checks storage before sharing eligible messages and can copy
private data. Constructing the output in a publisher loan helps. For
large byte fields, a subscriber can explicitly request a
[read-only Buffer view](TUTORIAL.md#optional-read-only-access-to-shared-buffer-fields).
An ordinary CPU buffer can require a payload copy.

Treat received loans as read-only even when a callback signature permits
mutation. Another subscriber can still see the same storage. Make a private
copy before editing and keep the owner alive while using a view.
See the [ownership rules](ARCHITECTURE.md#application-contract-for-zero-copy-delivery).

## Why install a driver, heap hook and ROS overlay?

The driver tracks sample references across processes and helps reclaim
them on exit. The preloaded hook routes eligible allocations into a
shared pool, including allocations made by standard C++ containers.
The ROS overlay handles loan lifetime and synchronization in client code.
Some changes are in templates, so build consumers against the overlay.
The [upstream comparison](qualification/upstream/README.md) explains
which changes extend a contract and which address independent bugs.

The separate `rmw-iceoryx2` experiment moves reference tracking into
userspace. It keeps the heap hook and the same RMW identifier. Use
separate workspaces to compare them. Pilot 6 results use the driver.

## Do I need the Callback Isolated Executor?

No. Standalone CIE is our primary performance reference. A waiting
executor can help acquire samples directly. Event-driven executors
rely on a receiver worker to notify them. Both paths must let readers
make progress while callbacks are delayed. A separate
[adaptive wait policy](ARCHITECTURE.md#why-wake-before-a-message-arrives)
can add wakeups during recent traffic. We have no energy measurements.

## Can I migrate one node at a time?

Local endpoints use Agnocast by default. A Cyclone DDS or Zenoh process
needs a [configured topic gateway](TUTORIAL.md#gateway-qa) to exchange
samples across that boundary. Plan service clients and servers together.
The gateway tests used local peers. Physical multi-host behavior remains
unverified.

Check the [API and QoS limits](TUTORIAL.md#api-and-qos-limits-when-migrating-from-cyclone-dds)
first. In particular, history is bounded even for supported `KEEP_ALL`
cases, services and clients require `KEEP_LAST`, and reliable writers
cannot wait for per-reader acknowledgments.

## How should I interpret the latency ratios?

Compare the same endpoint, ownership, executor and timing boundary.
The [fine-grid table](EVALUATION.md#fine-grid-results) separates the
baseline application from processing changes, publisher loans and Buffer
helpers. The optimized three-LiDAR ratios use the split client's direct
loans. One-hop tables distinguish the original client from experimental
waiting policies. A pipeline can spend most of its time processing clouds
even when the cost of a single delivery differs substantially.

The measurements come from one x86-64 laptop. They establish neither
a latency bound nor suitability for a safety-critical system. Independent
reproduction on other hardware would be especially useful.
