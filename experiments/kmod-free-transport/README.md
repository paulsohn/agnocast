# Experiment: Agnocast transport without a custom kernel module

Can the original Agnocast client and rmw_agnocast keep their application
APIs, message layouts and loan lifetimes on a host without /dev/agnocast?
The original baseline was febdb4fcf. ROS integration uses 3780a283f. Keep the heap hook, TLSF, ROSIDL,
rcl and rclcpp fixed. No privileged setup or mandatory daemon. This is a
feasibility study. The [latest application results](application/replay/README.md) compare
the two builds after the durable replay fixes. For setup, start with the
[connection adapter](#reproduce) and then [build the ROS overlay](#reproduce-the-integration-checks).

### Finding the measured revisions

The reports preserve the original experiment commit IDs. The same changes
were replayed on the disclosure branch. To locate a measured revision after
the replay, search this branch’s history by the unique commit subject below.
The transport and middleware sources were compared at each step.

| Recorded ID | Commit subject |
| --- | --- |
| `b46ac446b` | feat(transport): negotiate per-reader history and multiplex independent iceoryx2 writers |
| `d078f5b26` | feat(transport): multiplex iceoryx2 sessions and wake discovery on writer startup |
| `7d652066c` | perf(transport): reclaim released iceoryx2 payloads without scanning history |
| `e14661653` | perf(transport): let RMW readers consume iceoryx2 notifications directly |
| `ebfa80192` | perf(transport): return iceoryx2 slots inline and reclaim on publication |
| `52f98902c` | perf(transport): broadcast publication readiness once per iceoryx2 writer |
| `b07c5aafd` | fix(transport): synchronize local endpoints and first RPC replies in the iceoryx2 experiment |
| `f7ecbac6c` | fix(transport): coordinate late joins and merge durable iceoryx2 histories |

## Driver responsibilities

The [driver ABI](../../agnocast_kmod/agnocast_ioctl_abi.h) defines 39
commands. The table groups them by the behavior a replacement must preserve.
Names omit AGNOCAST_ and _CMD. The last row covers asynchronous behavior.

| Commands | Proposed userspace responsibility |
| --- | --- |
| GET_VERSION, HAS_DEFERRED_HISTORY | Validate protocol compatibility and retirement capability before accepting loans. |
| ADD_PROCESS, GET_EXIT_PROCESS | Reserve a distinct pool range, advertise the backing object and retain old mappings across process replacement. |
| ADD_PUBLISHER, ADD_SUBSCRIBER, REMOVE_SUBSCRIBER, REMOVE_PUBLISHER | Register unique port identities, establish connections and detach safely on closure. |
| PUBLISH_MSG, RECEIVE_MSG, TAKE_MSG, RELEASE_SUB_REF | Track outstanding samples per connection, preserve ordering and overflow behavior, notify sleeping readers and collect final returns. |
| REMOVE_PUBLISHER_AND_RELEASE, RETIRE_PUBLISHER | Retain borrowed samples across publisher teardown. Return reclaimable objects to their owning allocator exactly once. |
| GET_SUBSCRIBER_NUM, GET_PUBLISHER_NUM, GET_SUBSCRIBER_QOS, GET_PUBLISHER_QOS | Derive match counts and QoS from consistent endpoint records. |
| GET_TOPIC_LIST, GET_TOPIC_SUBSCRIBER_INFO, GET_TOPIC_PUBLISHER_INFO, GET_NODE_SUBSCRIBER_TOPICS, GET_NODE_PUBLISHER_TOPICS, GET_NODE_NAMES, GET_TOPIC_ENDPOINTS | Supply native graph queries with namespace and domain isolation. |
| ADD_BRIDGE, REMOVE_BRIDGE, CHECK_AND_REQUEST_BRIDGE_SHUTDOWN, NOTIFY_BRIDGE_SHUTDOWN, SET_ROS2_SUBSCRIBER_NUM, SET_ROS2_PUBLISHER_NUM, SET_BRIDGE_ROUTE, SET_BRIDGE_QOS, SET_BRIDGE_WRITER_MATCHED | Coordinate native bridge ownership, lifecycle, direction, matching and QoS. |
| ADD_DOMAIN_BRIDGE, ADD_DOMAIN_BRIDGE_PREFIX, DISCOVERY_AGENT_SHOULD_EXIT, ADD_DISCOVERY_AGENT, DISCOVERY_AGENT_EXISTS | Preserve explicit native domain rules and agent lifecycle when these features are used. |
| Process exit and wakeups | Monitor process lifetime, retire dead connections and wake blocked peers. Ensure maintenance progresses even if no new data arrives. |

The first prototype only needs process registration and local publication,
receipt, return and cleanup. Native graph and bridge parity are separate
integration gates. Do not claim a complete replacement based on pairwise
delivery alone.

## Integration boundaries

- [Pool initialization](../../src/agnocast_transport/src/agnocast.cpp)
  runs during heap-hook startup. Preserve the returned pool address and size.
  Avoid recursive allocation while the hook initializes. Reserve mappings
  without overwriting existing ones. A collision must fail cleanly.
- [Endpoint registration](../../src/agnocast_transport/include/agnocast/ipc_endpoints.hpp),
  [publication](../../src/agnocast_transport/src/agnocast_publisher.cpp),
  [receipt](../../src/agnocast_transport/src/agnocast_subscription.cpp)
  and [final release](../../src/agnocast_transport/src/agnocast_smart_pointer.cpp)
  need a shared internal transport boundary. Keep blocking readiness and
  independent acquisition when an executor stalls.
- [RMW context](../../src/rmw_agnocast/src/context_lifecycle.cpp) and
  [runtime checks](../../src/rmw_agnocast/src/check_runtime.cpp) inspect the
  driver directly. Report the selected transport and its real capabilities.
  The [gateway](../../src/rmw_agnocast_gateway/gateway.py) also uses the
  device number in its control address. Define an equivalent island identity.
  Audit native clients and the [ioctl wrapper](../../src/agnocast_ioctl_wrapper)
  separately before enabling those integrations.

## First design to test

At iceoryx2 revision 600b2d80, [try_send](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cal/src/zero_copy_connection/common.rs#L676)
indexes a chunk by offset divided by sample size. Use a bounded array of
fixed-size descriptors. Each slot identifies the publisher pool incarnation,
publication and message location. Submit the descriptor slot offset with a
constant stride. Leave variable-sized TLSF allocations in their existing
pool. A relocatable descriptor alone cannot relocate embedded C++ pointers.

Hold the slot and its payload while history or any connection needs them.
A submission creates an obligation before the receiver takes the sample.
Overflow cancels only the displaced queued claim. A return goes to the
issuing connection. A slot may be recycled only after all claims end.
Measure how this earlier acquisition changes memory use relative to the
driver's receive-time pinning.

[Connection retirement](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cal/src/zero_copy_connection/mod.rs#L372)
requires proof that the receiver no longer holds data and that further
submissions are excluded. A stalled executor or a missing heartbeat cannot
supply that proof. Test process monitoring and graceful closure separately.
A surviving reader must keep the original mapping alive after a writer
crash. Replacement writers must avoid that range while it remains in use.

If the connection API cannot satisfy these rules with bounded resources,
compare an independent userspace queue against the same contract.

## Validation sequence

See [capacity and overflow](CAPACITY.md) for reader-count and depth limits.

See the [bounded ownership checks](models/README.md) for the protocol assumptions, counterexamples and reproduction steps.

1. Extend the [CPU ownership models](../../qualification/loans/README.md)
   with connection ownership, history, delayed returns and mapping reuse.
   Include negative controls for early reuse and a stale completion.
2. Test pool registration and nested pointer readability in isolated Linux
   processes without the device. Verify cleanup and address collisions.
3. Send a single descriptor, then test fan-out, overflow, blocking wakeups,
   delayed execution and outstanding samples across restart. Verify bounded
   exhaustion behavior and idle reclamation.
4. Attach each client independently. Check the public graph, shutdown and
   gateway paths. Verify no fallback to the kernel driver.
5. Compare median and p95 against matched Pilot 6 configurations. Aim for
   parity with 1.05× as an engineering reference. Report CPU, memory,
   drops and cold versus warm behavior. Repeat endurance before adoption.

## Choosing the connection API

**Continue with B for the experiment.** A descriptor names an allocation in
a separate C++ pool. Its owner needs to learn when each reader has finished,
including when publishing has stopped. Neither probe links ROS, opens the
Agnocast device or changes either client API.

### A. Public iceoryx2 C++ publisher

The [publisher API](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2-cxx/include/iox2/publisher.hpp)
reports recipient counts. The [sender](https://github.com/eclipse-iceoryx/iceoryx2/blob/600b2d80c2d44e3a7d938e15689a7e222ca6ac8d/iceoryx2/src/port/details/sender.rs#L497)
collects returned chunks internally. The C++ application has no corresponding
per-slot completion callback or drain operation for external allocations.

[reloan.cpp](reloan.cpp) compared publisher-local addresses of fresh loans
without dereferencing old addresses. The held address never recurred in 64
sends. In an initial single-release control it recurred on all 64 subsequent
loans. In the retained two-release test, the first address recurred zero
times and the second 64 times after both samples were released
by the same subscriber. Even a busy publisher could retain an external
allocation indefinitely if it relied on reborrowing that address.
This says nothing adverse about reclamation of iceoryx2's own samples.
An explicit acknowledgement protocol would still need to handle unread
overflow, disconnects and death.

### B. Thin private adapter to iceoryx2-cal

[connection.rs](connection.rs) wraps one single-producer, single-consumer
connection per reader. Four 16-byte slots keep the test small. Results are
bit sets of slot numbers, with -1 indicating failure. C++ retains the pool
and determines when every connection and any publisher history have let
go. The adapter knows neither the C++ message layout nor its allocator.
The Rust dependency is internal to iceoryx2 and must be requalified on update.

[lifetime.cpp](lifetime.cpp) passed 32 controlled reader deaths. Each trial
held one loan, displaced an unread slot at depth one, returned another and
left a fourth queued. Half collected the normal return before retirement.
The rest recovered it during retirement. Both paths accounted for each
outstanding slot once. A second connection in the publisher process held
the original slot across cleanup, then returned it without another send.
The test also rejected duplicate sends, duplicate returns and reuse of
a retired connection. A separate writer exited without cleanup while a
reader held a readable descriptor and could still release it. The private
container's /dev/shm was empty afterward.

The test uses waitpid on a known child, fresh connection names and an
inherited anonymous shared mapping. It does not solve independent startup,
same-address mapping, generation checks on stale releases, peer monitoring,
concurrent shutdown, crash during a queue operation or allocator cleanup.
The probe aborts on invariant failure. Its tiny masks and raw handles are
test fixtures. The next probe below exercises independent processes retaining a real
nested C++ allocation through writer replacement and address collisions.

### Reproduce

Use Linux with CMake, a C++20 compiler, Rust 1.89 or newer, libclang and
the iceoryx2 checkout above. Set IOX_ROOT to its absolute path and
IOX_PREFIX to its installed C++ SDK. Populate Cargo's registry cache before
the offline build. Run from this directory in a private IPC namespace.

```bash
cmake -S . -B build-a -DPROBE_CPP=ON -DCMAKE_PREFIX_PATH="$IOX_PREFIX"
cmake --build build-a
ctest --test-dir build-a -V
cmake -S . -B build-b -DIOX_ROOT="$IOX_ROOT"
cmake --build build-b
ctest --test-dir build-b -V
```

A used Clang 21 and the existing Lyrical SDK environment. B built on the
host with GCC 13 and Rust 1.99. Its executable ran directly under a ten
second timeout in a separate container because CTest recorded the host
build path. Both containers had private IPC, no network, half a CPU and a
1 GiB memory limit. No latency measurements were taken.

### Independent process replacement

[replacement.py](replacement.py) starts separate executables in both orders.
Each participant runs the unmodified 3.0.0 heap hook. Its dynamic dependency
on libagnocast.so requires a shared library even when the executable exports
the two callbacks. [pool.cpp](pool.cpp) supplies those callbacks in a private
fixture library that is never installed. The fixture simulates the loan
counter around construction. TLSF allocates the real C++ object, its vector
of rows, long strings and nested vectors. The small frame string lives inline.

Each process reserves one of three 1 MiB ranges before main. A file lock
protects each address range. The writer sends a memfd, a duplicate of the
lock descriptor and a pidfd over a Unix socket. Keeping the lock descriptor
open preserves the reservation after the writer exits. All peers use the
same temporary directory and never explicitly unlock a shared lease.

[replacement.cpp](replacement.cpp) maps the incoming pool read-only at
the writer's address. MAP_FIXED_NOREPLACE must reject a conflicting mapping
and leave its sentinel intact. The fixture then removes its own sentinel
and retries. A real conflict would require rejecting that connection or
negotiating another address before allocating pointer-bearing data.

The first writer dies by SIGKILL with a loan outstanding. The reader checks
the pidfd before retiring the connection and reads the old message again
while holding the replacement writer's message. With all three ranges
occupied, another process must exit with code 71 before main. Once the
old loan is released, a third writer reuses its address. A stale generation
must fail before a return reaches the Rust connection. The surviving
writers each collect one completion and destroy their own message.

To include this test, configure B with an absolute path to the heap hook.
Run in a disposable Linux IPC namespace without /dev/agnocast. The test
requires pidfd_open, memfd_create and MAP_FIXED_NOREPLACE.

```bash
cmake -S . -B build-b -DIOX_ROOT="$IOX_ROOT" -DHEAPHOOK="$HEAPHOOK"
cmake --build build-b
ctest --test-dir build-b --repeat until-fail:3 --output-on-failure
```

All three repetitions passed. Across them, 48 writer deaths exercised
144 nested messages, 144 rejected mapping collisions, 48 exhausted address
tables and 48 rejected stale returns. The earlier lifetime test also passed
three times. The container had no Agnocast device and /dev/shm was empty
afterward. Heap hook SHA-256 was
`2f3238e076266a3e498373fbf8ad1fcea10fd03c49fb31c27d20c3a32bc343e8`.

This is a controlled Linux ABI experiment with matching C++ builds.
Each writer sends one publication. Its generation and connection identity
are assigned by the harness. The socket sequences the test. The next
step is multiple publications per writer with independently progressing
readers, delayed returns, and death during setup or handoff. Production
discovery, generation rollover, ROS client integration and latency remain
open. Dropping a dead writer's memfd reclaims storage without running C++
destructors. Types that own external resources need a separate policy.

### Repeated publication with two independent readers

Continue with iceoryx2-cal. Defer the Zenoh provider comparison. This test
reuses the heap-hook fixture and build-b commands above. It additionally
requires Linux SO_PEERPIDFD to bind exit monitoring to the accepted peer.

[stream.py](stream.py) launches a writer and two readers independently.
[stream.cpp](stream.cpp) assigns one connection per reader. A writer-local
ledger holds the message until both connections have returned, displaced
or retired their references. Only the writer destroys C++ objects. Each
trial uses four reusable slots, a depth-one queue per connection and 288
publications. The fast reader acknowledges each sample. The second reader
participates for at most 256 publications. The final 32 check progress
after disconnect.

- A delayed reader retains the first loan, misses 254 queued samples and
  takes the last. The writer verifies both remaining references before
  destroying their messages.
- A concurrent reader retains the first loan while draining newer samples
  at its own pace. It verifies increasing sequence numbers and every nested
  value. Its receive count plus displaced slots must equal 256.
- Five separate SIGKILL cases stop the second reader after mapping, after
  opening its connection before acknowledgement, with a queued sample,
  while holding a loan, or after returning one sample with another held.
  The writer waits for pidfd readiness before retiring the connection.
  The first two death points deliberately give the writer the same missing
  acknowledgement. Neither has published data on that connection.

All three tests passed three successive times in the isolated container.
The stream test covered 21 trials, 15 forced reader exits and 6,048 nested
publications delivered to the fast reader. All 6,048 objects were destroyed
and the container's /dev/shm was empty afterward. No throughput inference
is possible from the socket acknowledgements. Death points are between
operations. Mid-operation failure, detection without scripted handshakes,
reconnection during publication and blocking readiness remain open.

### Autonomous connections and blocking notification

[autonomous.cpp](autonomous.cpp) accepts two concurrent readers on a known
Unix socket. Each connection gets a new identity, queue and three eventfds
for data, returns and newly available completion space.
The writer polls the listener, control sockets, peer pidfds, return eventfds
and a timerfd that generates test publications. Readers block in poll with
no timeout. Each side clears the relevant event counter before draining the
queue. Counters can coalesce. The queue determines which slots changed.

The writer sends only after the mapping and receiver are ready. On a clean
disconnect the writer stops sending to that reader, the reader drains and
closes its end, and the writer collects returns before confirming retirement.
This last acknowledgement lets a still-running process reconnect without
racing cleanup. An unexpected socket closure suspends sends. Only confirmed
process exit permits forced recovery. This can pin resources if a live peer
abandons the protocol. A full slot table skips a publication opportunity.
Neither behavior has been qualified for a production QoS policy.

[autonomous.py](autonomous.py) launches the processes and requests progress
reports. No publication waits for a reader acknowledgement. One reader
continues across these changes in the second connection.

- Stop a reader during setup, verify progress on the first and kill the
  stopped reader. Also kill a reader after opening but before announcing
  readiness, after take and after release before notification.
- Stop a reader holding a loan. The first reader advances by at least 12
  sequence numbers. Resume the stopped reader and revalidate the original
  nested payload before returning it.
- Connect the same live reader process six times with increasing identities.
  Each session validates at least eight samples and drains cleanly.

Two single-publication controls disarm the publisher timer. The normal
return notification must release the object while the reader is still
connected. If the reader dies after release before notification, its pidfd
must trigger retirement with no subsequent publication. In a third case
the writer dies after enqueue before notification. The blocked reader
drains and validates the committed message on the exit wakeup.

Run with the build-b configuration above.

```bash
ctest --test-dir build-b -R autonomous --repeat until-fail:12 --output-on-failure
ctest --test-dir build-b --output-on-failure
```

The original fixed-size manager passed 12 repeats and all four initial tests. The
private container had no Agnocast device and /dev/shm was empty at exit.
The surviving writers checked that every constructed object was destroyed.
This covers failures between handoff steps. It does not inject failures
inside an iceoryx2 atomic operation. The harness starts the listener first,
uses a private directory and assigns a fresh test identity range. Automatic
rediscovery after writer restart, arbitrary process identity reuse and ROS
integration are still open. These are functional checks, not timings.

### Growing the descriptor table while returns are stalled

[growth.cpp](growth.cpp) tests the [segment and return models](models/README.md)
against the pinned iceoryx2 connection. Two independent processes use the
unchanged heap hook for nested C++ messages. No Agnocast device is mounted.
A socket pair provides setup and test barriers. The data queue carries
iceoryx2 offsets. No C++ containers cross the Rust call boundary.

Each endpoint configures a ceiling of two segments of three descriptors.
Only the first descriptor memfd exists initially. When the writer needs a
fourth slot, it creates another memfd and waits for mapping acknowledgement
before sending an offset in that segment. The reader holds the first
message throughout growth and checks it again while holding the message
at the same offset in segment two. The payload pool stays fixed.

The writer withholds collection until the receiver has released six
samples. Four fit in the completion queue. Two stay in a local FIFO and
continue to consume both borrow credits. Only a full queue is retryable.
The reader clears the space eventfd before retrying. The writer signals
after collection so a notification between a failed retry and poll
remains visible. A surviving writer checks the exact set of offsets and
destroys every object once. No seventh publication is needed.

[growth.py](growth.py) exercises five schedules.

- Collect before the reader starts draining retries.
- Race collection with the transition to sleep.
- Force collection and notification after a failed retry and before poll.
- Kill the reader with four posted and two pending returns.
- Kill the reader with two pending returns after collecting the first four.

Run in the same isolated build-b environment as above.

```bash
ctest --test-dir build-b -R growth --repeat until-fail:100 --output-on-failure
ctest --test-dir build-b --repeat until-fail:5 --output-on-failure
```

The focused run passed 500 schedules, including 200 confirmed reader
exits. All six tests then passed five times. The private shared-memory
directory was empty after each command. This is a functional check.
The single reader thread owns the FIFO.

### Autonomous growth and return pressure

[The manager](autonomous.cpp) negotiates three pages of three descriptors
per connection. [Pages](segments.hpp) starts with one descriptor memfd
and adds another only when every existing slot is occupied. The heap hook
continues to allocate nested messages in the original fixed-address pool.
Each reader acknowledges its own mappings in order. Acknowledging a page
authorizes offsets in that page only for that connection.

If one peer is late, the writer can still publish to a mapped reader.
The writer retains one claim on the newest unsent descriptor for the
late peer. A newer publication replaces that claim. An acknowledgement
submits it immediately, even when no further publication occurs. A claim
that never reached iceoryx2 belongs to the writer alone. The writer
releases it separately when retiring the link. This staging slot can
coexist with an older queued sample. It is not a strict ROS history policy.

[Returns](returns.hpp) is a bounded FIFO owned by the receiver thread.
Only a full completion queue allows deferral. An application release
does not wait for collection. When a return is pending, the reader
stops ordinary takes and polls for space, control messages and process
exit. The writer signals space after collecting offsets. An eventfd
preserves a signal between the failed retry and poll. After clearing
the counter the reader retries the oldest entry, then checks for data
even if the old data notification has already been consumed.

The depth-one queue and two borrow credits matter. Pausing after one
deferred return leaves a credit to drain the last committed sample on
writer exit. Only after pidfd readiness, an empty submission queue and
an exact match between outstanding offsets and the reader's deferred
returns can the reader retire an orphaned connection. This does not
return memory to a dead writer or run its destructors. Local mappings
remain valid until the reader closes them. A live writer instead
checks every object was destroyed once before it exits.

#### Reliability checks

The pressure fixture withholds collection on the second link only.
It stops that reader before acknowledging page two and requires at least
20 further sequence numbers on the first reader. In trials that continue
to return pressure, four posted returns and one deferred return occupy
five slots. A queued descriptor can occupy a sixth. The cooperative
reader must advance another 32 sequence numbers. These are progress
checks, not a guarantee of delivery of every intervening sample.

| Schedule | Required outcome |
| --- | --- |
| Resume collection | Both readers advance and a new reader can connect after growth. |
| Reader exits during mapping | The writer retires the connection including any unsent claim. |
| Reader exits during pressure | The writer recovers outstanding offsets and can accept a new reader. |
| Writer exits during pressure | Both readers validate the final published sequence. The stalled reader retires two pending returns. |
| Idle during activation | The delayed reader receives the final sample on mapping acknowledgement. |
| Idle during pressure | Both readers release every claim while connected, without another publication. |
| Close during pressure | The reader receives the stop acknowledgement, completes pending work and drains cleanly. |

Run in the isolated build-b environment.

```bash
ctest --test-dir build-b -R autonomous --repeat until-fail:100 --output-on-failure
ctest --test-dir build-b --repeat until-fail:5 --output-on-failure
```

The fixture assumes cooperating peers, bounded control traffic and a
single receiver thread. A full table can still skip a publication tick.
Simultaneous stalls on all connections, arbitrary reader-held loans,
larger queues, failure inside an atomic operation and writer death before
a deferred descriptor is submitted need separate treatment. The tests
do not establish ROS QoS semantics or full driver replacement.

#### Results on the updated Pilot 6 base

All 100 repetitions of the autonomous test passed. Each ran the four
original scenarios and seven pressure schedules. A separate container
restricted to CPU 4 passed another 20 repetitions with an empty private
/dev/shm after each. The complete six-test suite then passed five times.
The containers had no Agnocast device and used the unchanged 3.0.0 heap
hook. To repeat the scheduling check, restrict the container to one
available CPU and run the following from the build directory.

```bash
for trial in {1..20}; do
  timeout 25 python3 "$SOURCE/autonomous.py" "$PWD/autonomous" "$HEAPHOOK" || exit 1
  test -z "$(ls -A /dev/shm)" || exit 1
done
```

Set SOURCE to this experiment directory and HEAPHOOK to the absolute
library path. Use an otherwise empty private IPC namespace.

The [bounded checks](models/README.md) reproduced nine successful
configurations and 29 expected counterexamples. They cover underlying
protocols separately. The combined handoff and exit behavior above was
checked by process tests.

## ROS pub/sub through agnocast_transport

This [experimental implementation](transport.cpp) builds into libagnocast.so
on the updated Pilot 6 base (3780a283f). The stock 3.0.0 heap hook initializes
a writable memfd pool in each process. A socket lease reserves its virtual
address while any reader holds the mapping. The writer transfers file
descriptors over a local socket. The reader maps the pool read-only at
the same address, so nested C++ pointers remain valid. An iceoryx2 CAL
connection carries descriptor offsets and returns per reader. Payloads
remain in the Agnocast allocator.

The transport implements IpcPublisher, IpcSubscription and the final
ipc_shared_ptr return. The RMW keeps its usual message construction,
admission, loan registry, Buffer handling and deferred destructor paths.
Its experimental build caps compatible graph counts by connected peer
counts and enables the userspace retirement ledger without a driver ioctl.
ROS graph
registration alone allowed a first publication before the reader had
mapped its descriptor page. The runtime diagnostic reports the selected
protocol and device absence.

### Reproduce the integration checks

Use an isolated Linux container with private IPC and networking, no
/dev/agnocast, a kernel supporting SO_PEERPIDFD, a sourced Lyrical Pilot 6
underlay including the patched rclcpp and agnocast_buffer, and the same
3.0.0 heap hook. Set HEAPHOOK to its absolute path. Complete the B build
above first. In a fresh overlay, set ROOT to the repository root and
ARCHIVE to the absolute path of build-b/target/debug/libconnection_probe.a.
Keep the hook out of the build and test launcher processes.

```bash
export EXP="$ROOT/experiments/kmod-free-transport"
colcon build --paths "$ROOT/src/agnocast_transport" "$ROOT/src/rmw_agnocast" \
  --executor sequential --cmake-args -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=OFF -DAGNOCAST_IOX_ARCHIVE="$ARCHIVE"
source install/local_setup.bash
colcon build --paths "$EXP/ros" --cmake-args -DCMAKE_BUILD_TYPE=Release
export LD_LIBRARY_PATH="$PWD/install/agnocast_transport/lib:$PWD/install/rmw_agnocast/lib:$LD_LIBRARY_PATH"
export RMW_IMPLEMENTATION=rmw_agnocast
export ROS_DOMAIN_ID=73
export AGNOCAST_HOOK="$HEAPHOOK"
LD_PRELOAD="$HEAPHOOK" install/rmw_agnocast/lib/rmw_agnocast/check_runtime --json --require-deferred-history
python3 "$EXP/ros/run.py" install/iox_ros_checks/bin
```

The diagnostic should report iceoryx2-experiment, device false and ready.
Use a separate build directory without AGNOCAST_IOX_ARCHIVE for the
driver implementation. The two builds share a library name.

### What the checks establish

- The existing String test uses ordinary publication, publisher loans
  and cross-thread loan completion with a single-threaded ROS executor.
- The [loan checks](ros/loan_check.cpp) compare publisher and subscriber
  addresses for a Path, its 32 poses and a long nested frame string. They
  verify every pose after delivery and keep the final loan across writer
  exit. A replacement can start before that loan returns. The same
  subscription accepts the replacement without reusing the old connection.
- A PointCloud2 writer reserves 512 KiB per sample. The shared-view reader
  checks byte identity and the original payload address. A simultaneous
  CPU reader requires a separate copy. The first view survives eleven
  further publications, subscription reset and writer exit.
- The [runner](ros/run.py) checks clean shutdown, SIGKILL after writer
  acknowledgement, and death of a reader retaining a view. The other
  reader must finish and the writer must observe a single remaining match.
  Both launch orders run. The Path and cloud cases explicitly wait for
  endpoint creation before starting the other side.

One early repeated run left a named iceoryx2 connection after the payload
checks passed. Closing the receiver before sender retirement left a window
where writer exit could strand the connection. The receiver now waits for
the sender's completion acknowledgement or pidfd exit before closing.
Each trial checks for remaining iceoryx2 experiment names in /dev/shm.
The separate ROS graph and LTTng files can persist across trials.

### Multiple endpoints and history

Each writer listens on a unique abstract Unix socket. The subscriber binds
a datagram socket before enumerating matching writers in `/proc/net/unix`.
A writer announces itself to matching readers after it starts listening.
The reader drains notifications before taking another snapshot, so one
queued notification covers simultaneous arrivals. This removes the 50 ms
discovery timer. Both sides still need procfs at startup. The writer checks
the complete route before transferring file handles.

One blocking epoll loop per subscription route handles all its writers,
including setup, final acknowledgements and process exit. Each
publisher also dispatches ready events through epoll. A session ID lets
the loop ignore stale events after a file descriptor has been reused.
Readers [return slots inline](FANOUT.md). The next publication or
retirement drains completed slots without a per-loan notification.
The writer [validates its pool once](submission/README.md) for all readers.
The [RMW handoff](HANDOFF.md) now uses [one broadcast per writer
publication](BROADCAST.md). Each reader watches the shared eventfd through
its own edge-triggered epoll registration and leaves the counter unread.
Each admission delivers one sample at most. A durable reader may hold
one additional queue head per writer within its existing credit budget.
A writer with exhausted credits leaves this set until a
return succeeds. The control thread keeps handling other events.

Each writer-reader pair has a separate iceoryx2 queue and independent
completion accounting. The reader requests its ROS `KEEP_LAST` depth D.
One table maps D unread positions, D + 2 borrowed positions and one spare
for a submission that can evict an unread entry. Each connection maps its
table once. Linux backs the pages on demand. This replaces incremental
three-slot page offers in the ROS path. The original segmented protocol
remains a standalone fixture. The Rust adapter tracks individual offsets
and exposes the old small-mask API only for the bounded fixtures.

One application publication can occupy different descriptor slots on
different connections. The writer holds a single payload until all those
claims and any transient-local history claim have gone. The reader gives
each admitted sample a local token identifying its connection and slot.
Its RMW queue enforces the depth across all writers in admission order.
[Durable replay](REPLAY.md) merges available heads by publication time.
This does not establish a total order across concurrent writers.
A transient-local reader joining late receives up to the smaller of its
depth and each writer's retained history before live delivery on that
connection. Volatile readers skip that replay.

Run the following checks in the same isolated environment as above.

```bash
python3 "$EXP/ros/mesh.py" install/iox_ros_checks/bin
LD_PRELOAD="$HEAPHOOK" install/iox_ros_checks/bin/local_history
```

[Process tests](ros/mesh.py) exchange loaned Strings with dynamically
allocated contents. Readers retain the entire expected sequence, verify
per-writer order and return loans in reverse order.

| Exercise | Check |
| --- | --- |
| Three writers and eight readers | Each reader gets all 60 messages. |
| Three writers and four readers | Kill one reader holding 120 loans, wait for its removal, kill one writer and verify every survivor's match count and payloads. |
| Stopped reader at depths 1 and 7 | Other readers finish 128 and 512 messages respectively before the stopped process resumes and checks the newest suffix. |
| Depth 5,000 | Hold 5,000 loans simultaneously and verify them after publisher exit. |
| Writer stopped with 10,000 loans | Two readers return 5,000 each. Kill one before the writer resumes, disconnect the other and check cleanup. |
| Late join with one writer | Publish 120 messages with retained depth 64. Readers at depths 1, 4, 64 and 128 receive 1, 4, 64 and 64. |
| Late join with three writers | Each of four readers gets 16 retained messages from each writer. |
| Writer paused before handshake | Two other writers deliver 128 messages to each of two readers before the paused writer is killed. |
| Suspended durable writer | Two readers receive 16 samples each from both responsive writers before the suspended writer exits. |
| Discovery paused | Suspend the reader while 16 writers start. Resume and verify all 64 messages. |

The [same-process check](ros/local.cpp) alternates two writers sharing one
pool. A single depth-five reader must observe the last five admissions
across both writers. The test retains two loans per round across ten
publisher replacements, verifies all 20 old values and then returns them.

### Limits

Use cooperating processes in a private network and IPC namespace. This
experiment requires Linux procfs, pidfds, matching binaries and up to 64
process pools of 32 MiB each. The queue guard accepts reader and retained
history depths through 65,536. Payload space, shared memory, file
descriptors and threads can limit capacity much earlier. Each route still
has a worker, and each connection needs descriptors and table storage.
The writer visits every active reader. Its [reclamation queue](PUBLICATION.md)
eliminates the history scan and retains reusable metadata at peak capacity.
A live peer that stays suspended can delay shutdown. A closed control socket alone cannot establish process death.

The transport uses safe overflow for unread entries. Application loans
can still consume all receiver credits and stall that connection.
Unbounded KEEP_ALL, general reliable delivery, simultaneous loss of both
peers and recovery from failed mappings remain outside qualification.
The focused mesh tests disable rosout and parameter services. The
[broader qualification](application/README.md) covers RMW contracts,
component loading, crop, synchronization and road replay.
The [durable replay follow-up](REPLAY.md)
covers history and immediate rosout matching. Native client graph
operations, gateways and endurance remain open.
Normal builds still select the driver.


### Integration results

Ten repetitions on the Lyrical overlay passed in isolated containers
without /dev/agnocast. The 360 trials comprise 260 original ROS cases,
90 multi-process cases and ten same-process replacement runs. No
iceoryx2 experiment names remained after the checks. The unchanged
standalone protocol fixtures previously passed five times each at
b46ac446b. The Rust archive used the development profile.

### Idle resource check

Run the same harness with each transport library first on LD_LIBRARY_PATH.
The check uses a single ROS reader and verifies delivery after the idle
interval. It waits 200 ms after matching, then samples for one second.

```bash
python3 "$EXP/ros/mesh.py" install/iox_ros_checks/bin --idle
```

Three alternating pairs compared b46ac446b with the event loops. Counts
below are medians for the reader process. Voluntary context switches
exclude the test main thread, which waits on a file gate. Read calls use
the process-wide Linux `syscr` counter and include procfs reads.

| Writers | Threads before / after | Background switches before / after | Read calls before / after |
| ---: | ---: | ---: | ---: |
| 1 | 10 / 9 | 40 / 0 | 80 / 0 |
| 4 | 13 / 9 | 40 / 0 | 80 / 0 |
| 12 | 21 / 9 | 40 / 0 | 120 / 0 |

These samples measure idle activity only. They establish no bound on CPU
time spent delivering messages or discovering a changing graph.
