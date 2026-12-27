# Move a same-host ROS 2 project from Cyclone DDS to rmw_agnocast

> [Pilot 4](PILOT4.md) requires the matching **2.4.1+rmw.2** driver.
> Stock 2.4.1 and Pilot 3 drivers are incompatible despite the common protocol number.

Start with an ordinary ROS 2 Lyrical project that you normally run with Cyclone DDS. Build your application once against the middleware overlay, then select the RMW when you launch it. On this revision, every supported topic in that process uses native shared memory by default. Your node code, topic names, remappings, executor and launch descriptions can stay as they are.

Choose two processes on the same Linux host, running as the same user with the same ROS domain, IPC namespace, accessible /dev/agnocast and shared /dev/shm. Use matching builds on both ends. The worked example exchanges std_msgs/msg/String with ordinary rclcpp and then records it locally. Step 7 exports the same topic to a stock Cyclone recorder.

Upgrade all processes on a topic together, including recorders and gateways.
The shared-memory layout for messages containing Buffer fields has changed.
Default subscriptions still receive independent CPU data.

## 1. Get the middleware sources and build tools

Start in the root of this repository in a fresh Bash shell. The examples for subsequent terminals assume the checkout is at `$HOME/rmw_agnocast`. Substitute your checkout path there. The pilot.2 installation was tested on a clean Ubuntu 26.04.1 amd64 VM with ROS 2 Lyrical, Clang 21 and GCC 15’s standard library. Run each command separately.

```bash
source /opt/ros/lyrical/setup.bash
git rev-parse --short HEAD
```

Save the commit ID alongside your project's dependencies. Install the build tools on the development host if missing. These instructions assume your existing ROS apt repository and rosdep initialization.

```bash
sudo apt install clang-21 g++-15 curl python3-colcon-common-extensions python3-rosdep ros-lyrical-rmw-cyclonedds-cpp ros-lyrical-rmw-zenoh-cpp ros-lyrical-ros2bag ros-lyrical-rosbag2-storage-mcap ros-lyrical-rosbag2-storage-default-plugins
rosdep update --rosdistro lyrical
rosdep install --rosdistro lyrical --ignore-src -t build -t buildtool -t build_export -t buildtool_export -t exec --from-paths src/rcl src/rclcpp src/rclcpp_action src/rclcpp_lifecycle src/rclcpp_components src/agnocast_transport src/agnocast_buffer src/rmw_agnocast src/rmw_agnocast_gateway src/rmw_agnocast_discovery_msgs examples
```

Stage the two ROS package schemas locally so message generation can resolve them during the build. The catalog maps the schema URI used in package.xml to these files.

```bash
mkdir -p build/schema
curl -fL https://raw.githubusercontent.com/ros-infrastructure/rep/master/xsd/package_format3.xsd -o build/schema/package_format3.xsd
curl -fL https://raw.githubusercontent.com/ros-infrastructure/rep/master/xsd/package_common.xsd -o build/schema/package_common.xsd
echo '<catalog xmlns="urn:oasis:names:tc:entity:xmlns:xml:catalog"><uri name="http://download.ros.org/schema/package_format3.xsd" uri="package_format3.xsd"/></catalog>' > build/schema/catalog.xml
export XML_CATALOG_FILES="$PWD/build/schema/catalog.xml"
```

## 2. Build the overlay and the worked example

The overlay builds patched `rcl` and `rclcpp`, the middleware and its transport and Buffer packages, the gateway and its discovery messages, and two ROS examples. The generated CDR codecs are used for serialized ROS traffic. Generic ROS CMake packages also look for an installed RMW while configuring. This recipe selects Cyclone DDS for that lookup. The finished native processes do not need a Zenoh router or DDS participant.

```bash
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
export CC=/usr/bin/clang-21
export CXX=/usr/bin/clang++-21
export CMAKE_BUILD_PARALLEL_LEVEL=1
export MAKEFLAGS=-j1
export PYTHON_CPU_COUNT=1
colcon build --base-paths src examples --executor sequential \
  --packages-up-to rcl rclcpp rclcpp_action rclcpp_lifecycle rclcpp_components rmw_agnocast rmw_agnocast_gateway examples_rclcpp_minimal_publisher examples_rclcpp_minimal_subscriber \
  --cmake-args -DRMW_IMPLEMENTATION=rmw_cyclonedds_cpp -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release \
               -DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 \
               -DCMAKE_POLICY_VERSION_MINIMUM=3.5
source install/local_setup.bash
ros2 pkg prefix rcl
ros2 pkg prefix rclcpp
ros2 pkg prefix rmw_agnocast
ros2 pkg prefix agnocast_transport
ros2 pkg prefix agnocast_buffer
ldd "$(ros2 pkg prefix rmw_agnocast)/lib/librmw_agnocast.so"
```

Expect twelve packages finished and all five prefixes under your checkout’s install directory. Check ldd for missing libraries. The native RMW and transport libraries should load without `librclcpp`, `librcl`, `librmw_cyclonedds_cpp` or `libddsc`.

Keep the whole client overlay in your build. The patched `rcl` permits returning a publisher loan after shutdown. The C++ packages coordinate access to each node’s type cache and keep subscription loans alive until the last shared reference is released. Build your C++ components and application against these headers. Client and service templates contain part of the synchronization, so changing only the runtime library can leave older callers unprotected.

The cache guard covers C++ endpoint creation, destruction, introspection changes and type-description queries. If you call `rcl` directly on the same node, coordinate access with the C++ owner. The guard does not cover independent C or Python clients.

Use a fresh prefix. The heap hook loads `libagnocast.so` from
`agnocast_transport`. Keep upstream installations with that library name
out of the search path. Ordinary ROS nodes need neither `agnocastlib`
nor CIE. See [native applications](PILOT4.md#build-a-native-application)
for the other client of this transport.

## 3. Install the host runtime

Use the released **2.4.1 heap hook** and the **patched driver** for
publisher history reclamation. Build the driver and middleware from
the same checkout. The driver is shared by every container on the host.
Colcon builds only the ROS overlay.

Only `2.4.1+rmw.2` from this checkout is supported. Stock and Pilot 3
drivers report the same protocol number but use a different pool interface.
With the wrong module, preload can exit before any ROS diagnostic appears.
Compare the loaded source fingerprint with the module you built.

### Install the heap hook

Choose one method for your host. Keep sourcing Lyrical. The hook's
installation directory is selected when the Debian package is built.
The Jammy package installs under `/opt/ros/humble/lib` and the Noble
package under `/opt/ros/jazzy/lib`. Neither requires installing that ROS
distribution. See the [packaging rule](https://github.com/autowarefoundation/agnocast/blob/a6034b52ef9ce798a668fbafba9ce15e46436846/agnocast_heaphook/debian/rules#L15-L22).

On Ubuntu 24.04 with the Agnocast PPA configured, use apt.

```bash
apt-cache policy agnocast-heaphook-v2.4.1 agnocast-kmod-v2.4.1
sudo apt install agnocast-heaphook-v2.4.1
```

On Ubuntu 26.04 amd64, the [PPA](https://ppa.launchpadcontent.net/t4-system-software/agnocast/ubuntu/dists/)
had no Resolute package on 2026-12-17. For this pilot we tested the
Noble hook on a clean Resolute VM. Download just that package. Leave
your system's apt sources on Resolute. Stop if checksum verification fails.

```bash
curl -fL https://ppa.launchpadcontent.net/t4-system-software/agnocast/ubuntu/pool/main/a/agnocast-heaphook-v2.4.1/agnocast-heaphook-v2.4.1_2.4.1-1_amd64.deb -o agnocast-hook.deb
echo '962cfb7e74c9921a11bae88e54153d1cf9b70da73a5a67888e0bd38b6210cd77  agnocast-hook.deb' | sha256sum -c
sudo apt install ./agnocast-hook.deb
```

### Build and install the patched driver

Use headers for your running kernel. On Secure Boot hosts, arrange DKMS
module signing and key enrollment according to your host's policy.

From the checkout root, run each command separately.

```bash
sudo apt install build-essential debhelper dh-dkms dkms "linux-headers-$(uname -r)"
git rev-parse HEAD
cd agnocast_kmod
dpkg-buildpackage -us -uc -b -j1
cd ..
sha256sum rmw-agnocast-kmod_2.4.1+rmw.2-1_all.deb
```

Keep the commit ID, package hash and previous working package. Schedule
a maintenance window and stop every Agnocast process, including recorders,
containers and gateways. Review apt's proposed replacement of the stock
driver. The two packages provide the same module and cannot coexist.

```bash
sudo apt install ./rmw-agnocast-kmod_2.4.1+rmw.2-1_all.deb
dkms status -m agnocast
modinfo -F version agnocast
```

Confirm DKMS reports the expected module installed for the running kernel.
If compilation failed, reinstall the saved working package and verify it
before unloading the active driver or rebooting. A working module in memory
does not guarantee that a working module is installed on disk.

### Activate and verify

If a driver is already loaded, unload it after stopping all users.

```bash
sudo modprobe -r agnocast
```

Stop if the device is busy. Never force removal. For a fresh installation
or after successful removal, load the installed driver.

```bash
sudo modprobe agnocast
sudo udevadm settle
cat /sys/module/agnocast/version
modinfo -F srcversion agnocast
cat /sys/module/agnocast/srcversion
ls -l /dev/agnocast
test -r /dev/agnocast
test -w /dev/agnocast
```

Check for `2.4.1+rmw.2` and matching source fingerprints before starting
a client. Repeat this check after reboot or a kernel upgrade. Successful
guest installation does not establish automatic loading on the host.

For rollback, stop both clients and their gateways. Restore the previous
driver package and matching userspace together. Verify the loaded module
again before restarting any applications.

### Check the ROS process

Use the absolute hook path from the package listing below. In a container
with a mounted or copied hook, use its path inside the container instead.

In a sourced Lyrical terminal with the overlay from step 2, run the
diagnostic with the same environment as the application.

```bash
export RMW_IMPLEMENTATION=rmw_agnocast
export AGNOCAST_HOOK="$(dpkg-query -L agnocast-heaphook-v2.4.1 | grep '/libagnocast_heaphook[.]so$')"
test -f "$AGNOCAST_HOOK"
LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime
LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime --json --require-deferred-history
```

Expect `ready`. A missing hook, inaccessible device, failed query or wrong RMW
selection returns an error. If the preload itself prevents startup,
unset `LD_PRELOAD` and run the diagnostic to inspect the device alone.
The tool reports the kernel source fingerprint and the actual hook
registration in this process. Check all other processes separately.

## 4. Build your ordinary ROS project once

In a fresh shell, source Lyrical and then the new middleware overlay **before the first application build**. This gives typed subscriptions the overlay's rclcpp headers, including support for callbacks that retain loans. Keep your project's existing packages, source and launch files. There is no Agnocast-specific application build flag to set.

For the bundled talker and listener, proceed directly to step 5. For your own project, from its clean workspace root, run your usual colcon build. For example:

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
export CMAKE_BUILD_PARALLEL_LEVEL=1
export MAKEFLAGS=-j1
export PYTHON_CPU_COUNT=1
colcon build --executor sequential
```

## 5. Run the same nodes with shared memory

In **each terminal**, source the overlay before setting the hook. For your own project, also source its application overlay after the middleware overlay. Keep the same ROS_DOMAIN_ID in every terminal participating in this stream. To run another domain, launch separate processes with that domain in their environment. The heap hook registers the process domain at startup. All ROS contexts in that process must use the registered domain. Requesting another domain fails during context initialization and reports both IDs. Changing ROS_DOMAIN_ID in an already running process does not change its registration. Set LD_PRELOAD to the absolute hook path you verified in step 3.

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
export RMW_IMPLEMENTATION=rmw_agnocast
AGNOCAST_HOOK="$(dpkg-query -L agnocast-heaphook-v2.4.1 | grep '/libagnocast_heaphook[.]so$')"
test -f "$AGNOCAST_HOOK"
export LD_PRELOAD="$AGNOCAST_HOOK"
```

In terminal A, start the listener.

```bash
ros2 run examples_rclcpp_minimal_subscriber subscriber_member_function
```

In terminal B, start the talker.

```bash
ros2 run examples_rclcpp_minimal_publisher publisher_member_function
```

Expect successive `I heard: 'Hello, world! …'` lines in terminal A. For your own project, launch the nodes from the configured environment. Every participating process inherits the middleware choice. Topic selection lists, a handoff file, native ROS CLI shims and bridge-mode flags are unnecessary. The old handoff file was benchmark instrumentation. CYCLONEDDS_URI applies only to processes you launch with Cyclone.

To check a service call, keep the listener running. In a third terminal
with the same environment, request its clock setting.

```bash
ros2 service call /minimal_subscriber/get_parameters rcl_interfaces/srv/GetParameters '{names: [use_sim_time]}'
```

The example returns a Boolean value of `false` with its default settings.

### If a node fails to start

`rmw_agnocast` stops at startup if either prerequisite is missing. It never switches to another RMW.

**`Agnocast heap hook is not initialized`** means ROS initialization failed before the node could start. Check the launch environment in the terminal or service that starts the node. Setting `AGNOCAST_HOOK` alone does not load the library. With the path from step 3, run

```bash
test -r "$AGNOCAST_HOOK"
export LD_PRELOAD="$AGNOCAST_HOOK"
```

Restart the process. If the loader says the library `cannot be preloaded`, check that the path exists inside the process's container or host. An uncaught C++ `RCLError` can end in `SIGABRT`. Python reports the error at `rclpy.init()`.

**`Failed to open /dev/agnocast: Device not found`** means the hook loaded but could not open the device. The process exits before ROS can raise an exception. Check the device on the host first, then inside the container if applicable.

```bash
ls -l /dev/agnocast
test -r /dev/agnocast
test -w /dev/agnocast
```

If the host device is missing, follow step 3 to install the matching module and run `sudo modprobe agnocast` on the host. If only the container lacks the device, recreate it with `--device=/dev/agnocast` for Docker. For `Permission denied`, check read and write access as the account running the node.

If both prerequisites are missing, fix the hook first. The device error appears on the next launch.

### Hand a publisher loan to another thread

Keep the publisher alive until the worker publishes or returns the loan.
Move the loan to one worker and stop using it on the original thread.
If shutdown starts first, let the loan go out of scope before destroying
the publisher. Build consumers with the overlay headers because the
patched LoanedMessage records which allocator owns its storage.

Fixed-size C++ messages can use shared storage directly. For a dynamic
message such as String or Path, borrow and fill on the same thread when
possible. Publishing on another thread can still transfer that storage.
Filling on another thread or moving an existing vector into a loan may
require a copy. The middleware checks the storage when you publish.
For supported types built with the [storage generator](src/rosidl_storage_cpp/README.md),
the writer can keep shared fields and replace private ones. If all dynamic
storage is private, it can copy the entire value into the same loan.
Keeping the loan address does not guarantee that nested data stayed in
place. Existing message packages still work without the generator and
may require a new loan and a whole-message copy.
Byte Buffers follow the [separate transfer path](#fill-a-byte-buffer-through-a-publisher-loan).

**Keep the loan interval short.** While a routed loan is open, other
allocations on the borrowing thread may also use shared memory. Moving
the loan to a worker leaves that behavior on the original thread until
its last routed loan is published or returned. Allocate scratch buffers
and caches outside that interval. Keep sensitive data out of the pool.
Handle allocation failures and let unpublished loans go out of scope.
Build with the overlay headers so loan cleanup can run even if the pool
is full.

### Recover from a publisher pool mapping error

If a reader reports `publisher pool unavailable`, check the preceding
`shm_open` or `mmap` error. For `Too many open files`, inspect the
reader process's open descriptors and its soft limit. Correct the
underlying problem, then **restart the reader process**. Recreating a
subscription or restarting a ROS context in that process cannot restore
access to the pool.

The middleware rejects the entire receive batch if any sample uses the
unavailable pool. Other readers can continue using unaffected pools.
Handle the error at the application boundary so an uncaught exception
does not stop the process. If the error says `restart after incomplete
mapping`, the middleware cannot identify all affected ranges and blocks
new receives throughout the process.

Automatic recovery is future work. It requires the driver to identify
the original pool across publisher restarts and let readers request
the mapping again. A reused process ID alone cannot establish identity.

### Handle a publication error

Catch publication exceptions at the application boundary. A kernel
history allocation failure rejects the write before delivery. A later
write can use the same publisher. A submitted loan is consumed even on
failure, so borrow a fresh message for another attempt.

If you see `IPC publication outcome unknown`, subscribers may already
have received the message. Avoid automatic retries unless consumers
can tolerate duplicates. Repeated failures can strand shared storage.
Stop the affected workload and investigate before restarting it.

### Treat loaned messages as read-only in callbacks

Before enabling subscription loans with `ROS_DISABLE_LOANED_MESSAGES=0`,
check your callback signatures. On supported topics, rclcpp can pass the
original loan even to a deprecated callback taking `Msg::SharedPtr`.
Writing through that pointer can change what another reader sees in the
same process or crash a subscriber that maps the publisher's pool read-only.

Use `const Msg &` for immediate reads or `Msg::ConstSharedPtr` to keep the
sample. With `const Msg::SharedPtr &`, only the pointer is const. The
message is still mutable.

If you need to edit the data, copy the field first. For the
`std_msgs::msg::String` example, use `auto text = msg->data;` and edit
`text`. For a [shared Buffer](#optional-read-only-access-to-shared-buffer-fields),
copy the bytes into your own storage before modifying them.

### Keep a received sample after removing its subscription

A retained typed subscription loan keeps its reader alive. Removing the
C++ subscription clears its arrival notification, but publishers can still
count a match and the reader can still queue messages until the last loan
is returned. A background reader also keeps its worker thread.

Release cached loans before replacing subscriptions if the old readers
must disappear immediately. For longer retention, copy the fields you
need into application-owned storage. If a field is a shared Buffer view,
copy its bytes to make the snapshot independent.

### Fill a byte Buffer through a publisher loan

For a C++ image producer, borrow the message and fill its bytes directly.
The same code works when rclcpp falls back to a local allocation.

```cpp
// publisher is an rclcpp::Publisher<sensor_msgs::msg::Image>::SharedPtr.
auto loan = publisher->borrow_loaned_message();
auto & image = loan.get();
image.width = width;
image.height = height;
image.encoding = "mono8";
image.step = width;
image.data.resize(static_cast<size_t>(image.step) * height);
read_pixels(image.data.data(), image.data.size());
publisher->publish(std::move(loan));
```

Finish writing before publishing. Do not use the message or its storage
after handing it back. A successful loaned publish tells the next borrow
how much shared space to reserve for the first direct byte Buffer. The
writer can transfer that allocation when the payload fills at least half
the capacity and the storage is unchanged. The first publication,
outgrown reservations, other backends and additional fields use copies.
Metadata is serialized in either case.

Each publisher budgets 8 MiB for outstanding speculative reservations.
Larger payloads still use the normal copy path, subject to available pool
space. Retained publications also use pool space outside this budget.
Set `ROS_DISABLE_LOANED_MESSAGES=1` in the producer to exercise the local
fallback. The reader can choose its delivery mode independently.

### Optional read-only access to shared Buffer fields

Use the [zero-copy application contract](ARCHITECTURE.md#application-contract-for-zero-copy-delivery)
when choosing where to share data. Keep default subscription options
if you need ordinary vector access.
For read-only processing of a large byte field, add `agnocast_buffer`
to your application's package.xml and CMakeLists.txt.

```xml
<depend>agnocast_buffer</depend>
```

Replace `image_node` with your target name.

```cmake
find_package(agnocast_buffer REQUIRED)
target_link_libraries(image_node PRIVATE agnocast_buffer::agnocast_buffer)
```

For example, inside a node that already processes images, keep the returned
subscription as a member and pass the bytes to your own processing function.

```cpp
// Include <agnocast_buffer/agnocast_buffer.hpp> and <sensor_msgs/msg/image.hpp>.
rclcpp::SubscriptionOptions options;
options.acceptable_buffer_backends = "agnocast";
image_sub_ = create_subscription<sensor_msgs::msg::Image>(
  "image", 4, [this](sensor_msgs::msg::Image::ConstSharedPtr msg) {
    if (auto bytes = agnocast_buffer::try_share(msg->data)) {
      process(*bytes);
    } else {
      process(static_cast<const std::vector<uint8_t> &>(msg->data));
    }
  }, options);
```

The fallback above reads CPU storage directly inside the callback.
The shared pointer pins the entire publication, including sibling fields.
Keep it alive while reading and release it promptly. Copy the message
before editing. Ordinary C++ publication by const reference copies the payload.
C and serialized publishers send complete CDR, so allow for CPU fallback.
The gateway and recorder receive ordinary serialized data. No separate
Buffer plugin or backend registration is required.

## 6. Record the topic on the same host

Leave the talker running. Open terminal C with the step 5 environment. The stock recorder joins the native graph through the same device and hook and writes serialized CDR to disk. Choose a fresh bag directory.

```bash
ros2 bag record -o migration-topic-bag --topics /topic
```

After several publications press Ctrl-C, then inspect the bag.

```bash
ros2 bag info migration-topic-bag
```

Lyrical uses MCAP by default. In the bag information, look for storage ID `mcap`, topic `/topic`, type `std_msgs/msg/String`, and a positive message count. Local delivery and disk recording have different costs. A C++ subscription can take a native loan. C-layout consumers convert the message and recording requires serialization.

A stock `ros2 bag record` process subscribes through the RMW selected in its own terminal. With `RMW_IMPLEMENTATION=rmw_agnocast` and the hook loaded, it records the original local topic directly. For the export in step 7, a Cyclone recorder sees the gateway publisher on `/from_robot/topic`; the native recorder still sees the talker on `/topic`. If you omit the remap, both sides use `/topic`, and the recorder’s RMW still selects which publisher it sees. The same rule applies to Zenoh exports and to `ros2 bag record --all`. To capture both observations, run one recorder on each side with distinct bag directories. The network bag can have gaps during a gateway outage while the native bag continues recording.

## 7. Record the native talker from a Cyclone peer

Keep the talker from step 5 running. On the host with the Agnocast device, open a fresh gateway terminal. Use the same ROS domain as the talker and your usual working Cyclone network configuration for the peer. Install the message package on both sides. The gateway loads the installed type by name.

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
cd "$HOME/rmw_agnocast"
unset LD_PRELOAD
AGNOCAST_HOOK="$(dpkg-query -L agnocast-heaphook-v2.4.1 | grep '/libagnocast_heaphook[.]so$')"
test -f "$AGNOCAST_HOOK"
ros2 run rmw_agnocast_gateway topic_gateway export std_msgs/msg/String /topic /from_robot/topic --network-rmw rmw_cyclonedds_cpp --heaphook "$AGNOCAST_HOOK"
```

Use the absolute hook path from step 3. The command starts a native reader and a Cyclone writer in separate processes. The gateway advertises the DDS topic immediately. Watch for both endpoint readiness lines. The native subscription arms when a compatible DDS reader appears.

On the peer, open a stock Lyrical terminal with your working Cyclone discovery configuration and matching domain. The peer needs only Cyclone, rosbag2 and the message package.

```bash
source /opt/ros/lyrical/setup.bash
unset LD_PRELOAD
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
ros2 bag record --topics /from_robot/topic -o robot-topic-bag
```

Wait for `source armed` in the gateway terminal. After several messages, press Ctrl+C in the recorder terminal, then inspect the bag.

```bash
ros2 bag info robot-topic-bag
```

Expect a positive count on /from_robot/topic. The gateway releases its native subscription after the last match disappears. Recording begins after discovery and activation. Stopping the gateway creates a gap in a volatile stream. Local subscribers continue receiving.

For the reverse direction, set `AGNOCAST_HOOK` as above in another gateway terminal with the project overlay sourced. This example imports a distinct peer topic into the local graph.

```bash
ros2 run rmw_agnocast_gateway topic_gateway import std_msgs/msg/String /from_peer/topic /local/peer_topic --network-rmw rmw_cyclonedds_cpp --heaphook "$AGNOCAST_HOOK"
```

Run a listener on /local/peer_topic with the native setup from step 5. Publish on /from_peer/topic from the Cyclone peer. An import subscribes immediately. Each positional command above owns one route until Ctrl+C. Both routes use volatile history, depth 10, best-effort input and reliable output. Use `--input-reliability reliable` for a reliable source when the bridge must request retransmission, or set `--output-reliability best_effort` for compatible readers. Use `--depth` for queue depth. Each serialized sample must fit within 64 MiB.

For an explicitly typed export, install the message package with its generated Python bindings and C++ type support. The gateway loads them at runtime. Custom interfaces use the same configuration as standard messages. An export with the type omitted discovers it at runtime and uses the Python destination.

The source tries one nonblocking write per sample when the channel is free. A worker finishes a partial write. When the network destination stalls, an export keeps the sample being sent plus the newest waiting sample. New arrivals replace older waiting samples. On shutdown, the native worker reports the number replaced as `export overwritten`. A reliable DDS output covers samples the gateway publishes. For a complete archive through a peer outage, record on the native host as well. This release has laptop-to-isolated-container evidence in both directions. Two physical hosts still need qualification.

For a JSON configuration, use the same format for one or more topics. Put the native-to-network topic names under `exports` and the network-to-native names under `imports` in one JSON file. Start with the installed example and edit the heap hook path for your host. Keep its required `"dynamic_discovery": false` for configured routes only. Set it to `true` on both native islands for additional matching topics. An ordinary network subscriber can trigger a route without installing Agnocast. Keep a configured export for topics a remote stock recorder should discover, including with `ros2 bag record -a`. An optional `discovery_namespace` limits the discovery scope. Use matching discovery namespaces on the participating gateways.

Use the top-level `qos` object for fixed route defaults. Each export or import
can override individual fields in its own `qos` object. For example,
`"qos": {"depth": 5, "input_reliability": "reliable"}` changes the queue depth
and input policy while keeping the output policy. Both reliability fields
(`input_reliability` and `output_reliability`) accept only `reliable` or
`best_effort`. Discovered routes use the top-level depth and follow the
writer's reliability on both sides. The gateway validates all fields at
startup, even when there are no fixed routes.

Discovery matches visible volatile topics with the same name, type and
type hash. It requires compatible reliability and a single forwarding
direction. A best-effort publisher cannot satisfy a reliable reader.
The gateway skips hidden topics, `/rosout` and `/parameter_events`.
Configured routes take precedence. For remapping or an ambiguous direction,
declare the route explicitly.

If the local endpoint list exceeds 64 KiB when serialized, the gateway logs
a pause and withdraws its discovered routes. Configured routes keep running.
Discovery resumes automatically once the list fits again. Volatile samples
missed during the gap are lost. Narrow `discovery_namespace` if this happens
frequently, or configure critical routes explicitly.

```bash
cp "$(ros2 pkg prefix --share rmw_agnocast_gateway)/config/cyclonedds.json" ./gateway.json
export RMW_AGNOCAST_GATEWAY_CONFIG="$PWD/gateway.json"
```

The `topic` field always names the local Agnocast topic. An entry such as `{"topic": "/commands"}` keeps the same topic name on both sides. The gateway waits for exactly one distinct source publisher type before activating that route. Export `{"topic":"/status","remap_to":"/robot/status","type":"std_msgs/msg/String"}` to rename it and advertise the destination before the source starts. To receive network `/to_robot/commands` on local `/commands`, add `{"topic":"/commands","remap_from":"/to_robot/commands"}` to `imports`. Volatile samples sent during discovery can be missed.

For manual startup, use the gateway terminal.

```bash
ros2 run rmw_agnocast_gateway topic_gateway --config "$RMW_AGNOCAST_GATEWAY_CONFIG"
```

For automatic startup, set the configuration path in the native application's terminal before launching the node. Use the same configuration path for applications sharing the gateway.

```bash
export RMW_AGNOCAST_GATEWAY_CONFIG="$(realpath gateway.json)"
ros2 run examples_rclcpp_minimal_publisher publisher_member_function
```

The installed `zenoh.json` selects a Zenoh worker. Start your Zenoh router before launching that gateway. [Cyclone configuration](src/rmw_agnocast_gateway/config/cyclonedds.json) · [Zenoh configuration](src/rmw_agnocast_gateway/config/zenoh.json)

Automatic startup locates the installed gateway through the sourced ROS package index. With a gateway configuration selected, a missing gateway package or executable causes ROS context initialization to fail.

### Gateway Q&A

**Which RMW should I select in each terminal?**

| Terminal | What to set |
|---|---|
| Local Agnocast application or local recorder | Set `RMW_IMPLEMENTATION=rmw_agnocast` and preload the heap hook as in step 5. Keep these settings when the application starts the gateway automatically. |
| Manually launched gateway | Source the overlay and unset `LD_PRELOAD`. You can leave `RMW_IMPLEMENTATION` unset. Select the network transport with `network_rmw` in the JSON, or with `--network-rmw` on a positional export or import command. An explicit network RMW is required. Install the selected backend on the gateway host. |
| Network peer or network-side recorder | Select the configured network RMW in this terminal, for example `RMW_IMPLEMENTATION=rmw_zenoh_cpp` for the Zenoh example. Use the usual peer or router configuration for that middleware. |

The gateway launches a separate ROS process for each side of a route and sets each worker’s RMW explicitly. For an export, the Agnocast worker subscribes locally and the network worker publishes. An import reverses those roles. The gateway supplies the configured heap hook to the Agnocast worker only. Setting `RMW_IMPLEMENTATION` in the gateway terminal does not override `network_rmw`.

**What happens if the gateway stops?**

Local communication can continue. Forwarding pauses, and the gateway
does not replay volatile samples missed during the outage.

- If you started the gateway manually, rerun the same command. An application
  that joins a manually started gateway leaves restart responsibility with you.
- For an automatically started gateway, each ROS context has three recovery
  attempts over its lifetime. A successful rejoin uses one attempt. If you see
  `gateway recovery exhausted three attempts in this context`, check the
  gateway logs and configuration, then restart the application to create a
  fresh context or start the gateway manually.

After recovery, verify delivery from the receiving side with the listener
from this step. A local publisher can keep running throughout the outage.

**Do I need a different gateway for each network RMW?**

Use the same `rmw_agnocast_gateway` executable for Cyclone DDS (`rmw_cyclonedds_cpp`) and Zenoh (`rmw_zenoh_cpp`). Install the selected network RMW where its worker runs. These are the two supported network choices in this revision. An additional RMW needs explicit support and validation of discovery, QoS matching and message delivery.

## 8. Decide which processes to migrate together

| Project requirement | Behavior in this revision |
|---|---|
| A local node uses services or parameters | Native request/reply and graph discovery support ordinary ROS nodes. The stock check exercised get_parameters across processes. |
| A stock Cyclone process needs the same topic | The transports are isolated even with identical names and ROS_DOMAIN_ID. Use the explicit topic route in step 7 or migrate the communicating ends together. |
| A recorder or node lives on another host | Cross-host delivery requires a separate gateway. Use the gateway in step 7 with a reachable peer and compatible QoS. |
| A cluster subscription reports “unsupported Buffer wire type” | The older standalone library rejected enclosing types such as DetectedObjectsWithFeature when creating the endpoint. Check the sourced middleware prefix in both processes. Use the revision with generated CDR support for enclosing Buffer fields. |
| Two local nodes start but no samples arrive | Check the resolved topic, compatible QoS, domain, effective user, IPC namespace and shared /dev/shm. Verify both can access the device and resolve the same middleware overlay and hook. Start the worked String pair to isolate application-specific problems. |

### API and QoS limits when migrating from Cyclone DDS

Use `KEEP_LAST` for rolling topic histories. The experimental `KEEP_ALL` publisher supports reliable, transient-local topics with default or infinite lifespan, such as CIE callback group announcements. Services and clients still require `KEEP_LAST`.

- Each `KEEP_ALL` publisher retains up to 5,000 samples for its lifetime. Further writes fail explicitly. Draining a reader cannot free that history because future subscribers can still request it.
- Each transient-local `KEEP_ALL` subscription queues up to 5,000 unread samples across all matched writers. A volatile one queues up to 256. When the queue fills, the reader keeps the oldest pending samples and reports new arrivals it rejects via `MESSAGE_LOST`. Taking messages frees reader slots. Samples already evicted at a `KEEP_LAST` writer cannot be recovered.
- To change the transient-local budget, set `RMW_AGNOCAST_TRANSIENT_HISTORY_LIMIT` to a positive 32-bit sample count before starting the process. For example, a late subscriber to two writers with 3,000 samples each needs a budget of at least 6,000 to queue the full replay. Account for payload size and available shared memory when picking this value. The limit counts samples and reserves no memory.

Ordinary topic endpoints support automatic liveliness with a default or infinite lease. For a persistent recording, use the local rosbag2 recorder in step 6. Its subscription must keep up with the stream.

Five low-level calls return `RMW_RET_UNSUPPORTED` in both this middleware and the Lyrical Cyclone DDS build used for the rehearsal. They are the DynamicData calls `rmw_take_dynamic_message`, `rmw_take_dynamic_message_with_info` and `rmw_serialization_support_init`, and the publisher preallocation calls `rmw_init_publisher_allocation` and `rmw_fini_publisher_allocation`. Ordinary typed subscriptions, serialized rosbag2 recording, and gateway discovery using installed message types work independently of these calls.

Some calls depend on endpoint capabilities. Check loan availability on
each endpoint. Subscription preallocation requires fixed-size fields
and C++ introspection. A maximum serialized size requires a generated
codec with a finite bound. Content filters require a typed wire format.
Reliable publishers have no per-reader acknowledgment, so waiting for
all acknowledgments returns `RMW_RET_UNSUPPORTED`. Best-effort publishers
return immediately. Use an application reply when completion matters.

#### Shutting down with work in flight

Keep the service alive while clients still need their replies. Sending a reply
can succeed before the client middleware acquires it. Destroying the service
in that interval can discard the reply, even with reliable QoS. For a one-shot
service, have the client signal completion before stopping the server. A fixed
sleep cannot guarantee delivery. Give the client a timeout and check whether
the operation already ran before retrying it.

If you register low-level message notifications, return promptly. Releasing
the last subscription owner can destroy its stored callback and captures.
Keep any state needed afterwards outside the subscription. Prefer finalizing
the context on an application thread. If the receiving worker releases the
last context owner itself, cleanup finishes after the callback returns and
the middleware library stays loaded until process exit. Keep application
plugins loaded until their callbacks have finished.

## 9. Check your migration and roll back

To return the example to Cyclone, stop the native processes and any manually started gateway. Open fresh shells, source the same Lyrical, middleware and application overlays, and run the same executables.

```bash
unset LD_PRELOAD
unset RMW_AGNOCAST_GATEWAY_CONFIG
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
```

Launch the listener and talker from step 5 again and check that their sequence advances. Use the same installed executables for the native run and the Cyclone rollback.

If this was a fresh installation on a dedicated test host, you can also
remove the pilot runtime. Stop all users of the driver and hook first,
including containers and recorders. In a fresh terminal run these commands
only if no other applications need either package. Stop if unloading fails.

```bash
sudo modprobe -r agnocast
sudo apt purge rmw-agnocast-kmod agnocast-heaphook-v2.4.1
dkms status
test ! -e /dev/agnocast
```

Expect no Agnocast entry in the DKMS listing. Repeat the Cyclone example
to verify that the same application binaries work without the pilot runtime.
