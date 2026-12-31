# Move a same-host ROS 2 project from Cyclone DDS to rmw_agnocast

**Use ROS 2 Lyrical on Ubuntu 26.04 LTS (amd64).** Choose a disposable VM
or a single Docker container on a Linux test host. Both paths use the
extended Agnocast 3.0.0 driver. For a trial with stock 3.0.0, see
[compatibility mode](#compatibility-mode). The driver tracks references across processes.
The pilot extension lets a publisher close while readers still hold its data
and lets the process reclaim that storage after the last release. Stock 3.0.0
lacks this retirement protocol. A preloaded library called the *heap hook*
routes eligible allocations into shared memory.

Build the example once, then switch between `rmw_agnocast` and Cyclone
DDS at launch. The talker and listener use ordinary rclcpp. You will
check a service call, record the shared-memory topic and forward it to
a stock Cyclone DDS recorder.

Run the local processes as the same user in the same ROS domain and IPC
namespace, with access to the same `/dev/agnocast` and `/dev/shm`. Use
matching message definitions and builds. Shared memory is the default for
supported local topics. Default subscriptions still receive independent
CPU data.

**Before migrating a graph**, check the [API and QoS limits](#8-decide-which-processes-to-migrate-together).
Each process uses one ROS domain. Services and actions stay local.
The gateway forwards topics only. Reliable publication has no per-reader
completion acknowledgment, and `KEEP_ALL` histories have explicit limits.

## 1. Choose where to run the example

Choose one setup. See the [rehearsal status](EVALUATION.md#fresh-installation-rehearsal) before starting.

| Setup | Where to build and load the driver | Where to build the overlay and hook |
|---|---|---|
| Ubuntu VM | Inside the VM, against its running kernel | In the same VM |
| Docker Engine on Linux | On the Docker host, against the host kernel | Inside one Ubuntu 26.04 container |

### Ubuntu VM

Start with a disposable Ubuntu 26.04 VM where you can install matching
kernel headers and load a custom module. Keep your normal user account
for building and running nodes. Continue with [Lyrical setup](#lyrical-setup).

### Docker Engine on Linux

A container shares the host kernel. Use a test host where loading the
pilot driver is acceptable. If the matching extended driver is already running,
keep it loaded. Otherwise follow
[the driver procedure](#build-and-load-the-pilot-driver) on the **host**
before creating the container. The host needs kernel build tools and Git.
The Pilot 6 benchmark used an Ubuntu 24.04 host with ROS 2 Lyrical
inside Docker. For benchmarking use the [benchmark container setup](qualification/benchmark/README.md#benchmark-container-on-a-linux-host)
instead of the small tutorial container below. It supplies the replay
dependencies, a larger shared-memory mount and a higher memlock limit.

On the host, verify that the device exists and create one container.

```bash
ls -l /dev/agnocast
docker run -d --name pilot6 --device=/dev/agnocast --shm-size=512m ubuntu:26.04 sleep infinity
docker exec -it pilot6 bash
```

The last command opens the container's root shell for package installation.
Run all local nodes in this same container. Separate containers can have
different IPC namespaces and /dev/shm mounts even when both see the device.
No privileged container or host IPC sharing is needed for this example.

### Lyrical setup

Use a root shell for this subsection only. In the VM, open one with
`sudo -i`. In Docker, use the shell opened above. On an existing Lyrical
installation with the ROS apt repository already configured, skip the
repository setup.

```bash
apt-get update
apt-get install ca-certificates curl git build-essential
curl -fL https://github.com/ros-infrastructure/ros-apt-source/releases/download/1.3.0/ros2-apt-source_1.3.0.resolute_all.deb -o /tmp/ros2-apt-source.deb
apt-get install /tmp/ros2-apt-source.deb
apt-get update
apt-get install ros-lyrical-ros-base
```

Install the build tools and the middleware and recording packages used
below. Skip the Rust packages if your build user already has `rustc` and
`cargo`, or if you plan to use the prebuilt hook. Run `rosdep init` only
on a system where it has not already been initialized.

```bash
apt-get install clang-21 g++-15 python3-colcon-common-extensions python3-rosdep
apt-get install ros-lyrical-rmw-cyclonedds-cpp ros-lyrical-rmw-zenoh-cpp ros-lyrical-ros2bag ros-lyrical-rosbag2-storage-mcap ros-lyrical-rosbag2-storage-default-plugins
apt-get install rustc cargo
rosdep init
exit
```

For Docker, open a regular user shell from the host. Repeat this command
for each additional terminal in the tutorial.

```bash
docker exec -it --user ubuntu pilot6 bash
```

### Get the source and check dependencies

In the VM or container, switch to your regular user for the build. Skip the clone if you already have the checkout from the README in
this environment. If you built the driver on the Docker host, compare the commit IDs
from both checkouts before proceeding.

```bash
git clone --single-branch --branch rmw https://github.com/paulsohn/agnocast.git "$HOME/rmw_agnocast"
cd "$HOME/rmw_agnocast"
git rev-parse HEAD
source /opt/ros/lyrical/setup.bash
rosdep update --rosdistro lyrical
rosdep check --rosdistro lyrical --ignore-src -t build -t buildtool -t build_export -t buildtool_export -t exec --from-paths vendor/rcl/rcl vendor/rclcpp/rclcpp vendor/rclcpp/rclcpp_action vendor/rclcpp/rclcpp_lifecycle vendor/rclcpp/rclcpp_components src/agnocast_ioctl_wrapper src/agnocast_transport src/agnocast_buffer src/rosidl_storage_cpp src/rmw_agnocast src/rmw_agnocast_gateway src/rmw_agnocast_discovery_msgs examples
```

Expect `All system dependencies have been satisfied`. If any are missing,
install them in the environment where you will run colcon.

Stage the two ROS package schemas locally so message generation can resolve them during the build. The catalog maps the schema URI used in package.xml to these files.

```bash
mkdir -p build/schema
curl -fL https://raw.githubusercontent.com/ros-infrastructure/rep/master/xsd/package_format3.xsd -o build/schema/package_format3.xsd
curl -fL https://raw.githubusercontent.com/ros-infrastructure/rep/master/xsd/package_common.xsd -o build/schema/package_common.xsd
echo '<catalog xmlns="urn:oasis:names:tc:entity:xmlns:xml:catalog"><uri name="http://download.ros.org/schema/package_format3.xsd" uri="package_format3.xsd"/></catalog>' > build/schema/catalog.xml
export XML_CATALOG_FILES="$PWD/build/schema/catalog.xml"
```

## 2. Build the overlay and the worked example

The overlay builds patched `rcl` and `rclcpp`, the middleware and its transport and Buffer packages, the gateway and its discovery messages, and two ROS examples. The generated CDR codecs are used for serialized ROS traffic. Generic ROS CMake packages also look for an installed RMW while configuring. This recipe selects Cyclone DDS for that lookup. Local `rmw_agnocast` processes do not need a Zenoh router or DDS participant.

```bash
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
export CC=/usr/bin/clang-21
export CXX=/usr/bin/clang++-21
colcon build --base-paths src vendor examples \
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

Expect fourteen packages finished and all five prefixes under your checkout’s install directory. Check ldd for missing libraries. The `rmw_agnocast` and transport libraries should load without `librclcpp`, `librcl`, `librmw_cyclonedds_cpp` or `libddsc`.

Build your C++ components and application against the whole client overlay.
Client and service templates contain part of the synchronization for each
node’s type cache. Replacing only the runtime library can leave older
callers unprotected.

Keep the publisher alive until its loans are settled. The C++ wrapper
remembers whether the middleware or local allocator supplied the storage.
If the context shuts down first, the patched `rcl` still lets the wrapper
return an outstanding loan to the middleware before publisher finalization.
Lyrical already keeps typed subscription loans alive until the last shared
reference is released. See the [patch list](qualification/upstream/README.md#ros-2-lyrical).

The cache guard covers C++ endpoint creation, destruction, introspection changes and type-description queries. If you call `rcl` directly on the same node, coordinate access with the C++ owner. The guard does not cover independent C or Python clients.

Use a fresh prefix. The heap hook loads `libagnocast.so` from
`agnocast_transport`. Keep upstream installations with that library name
out of the search path. Ordinary ROS nodes need neither `agnocastlib`
nor the Callback Isolated Executor (CIE). See [the split build](qualification/README.md#shared-transport)
for the other client of this transport.

### Do I need to switch executors?

Keep your existing executor for the first run. The examples work without
CIE. For latency comparisons we primarily used standalone CIE with one
subscription per mutually exclusive group. The middleware can acquire
a message directly while waiting for that subscription. It also requests
short timed waits during recent traffic. You may see more wakeups even
when there are no additional messages. Neither behavior requires CPU
affinity settings or an application API change.

EventsCBGExecutor receives notifications through the subscription worker.
Expect different latency and CPU usage. Compare your own workload before
changing executors. See the [waiting policy](ARCHITECTURE.md#why-wake-before-a-message-arrives)
and [one-hop results](EVALUATION.md#one-hop-delivery).

## 3. Prepare the runtime

Build the hook in the same environment as the ROS application. For Docker,
keep using the regular user shell inside the container. Start in the checkout
root with the overlay sourced.

### Prepare the 3.0.0 heap hook

Choose **option A** to build from source or **option B** for the prebuilt
Ubuntu 26.04 package. Both make the hook available at
`build/libagnocast_heaphook.so` so the remaining commands are identical.
For Docker, skip the driver build if it was already completed on the host.

#### Option A — Build from the bundled source

Use the hook from the same checkout as the transport. Run this command
from the checkout root in the ROS application's environment, without
`LD_PRELOAD`. You need a Rust toolchain (`cargo` and `rustc`) and a native
linker. No Agnocast PPA package or administrator privileges are required.

```bash
./qualification/benchmark/benchmark build-heaphook
```

The helper stages the bundled source with a [Cargo lockfile](qualification/benchmark/tools/heaphook/Cargo.lock)
and builds in release mode. This avoids the Debian packaging configuration
that expects vendored crates. The first build needs access to the crate
registry unless the dependencies are cached. Add `--offline` to require
a fully cached build.

The helper exports only `build/libagnocast_heaphook.so`. The temporary
`libagnocast.so` is a link-time stub. At runtime the sourced overlay supplies
the real library from `agnocast_transport`. A local build can have a different
checksum from the prebuilt package below. Keep the fingerprint printed by
the helper for your own run.

#### Option B — Use the Ubuntu 26.04 package

Download the amd64 Resolute heap hook from the t4-system-software Agnocast
PPA. Run these commands from the checkout root inside the VM or container.
Stop if either checksum fails. Only the heap hook comes from the PPA.
Keep the extended kernel driver from this branch.

```bash
curl -fL https://ppa.launchpadcontent.net/t4-system-software/agnocast/ubuntu/pool/main/a/agnocast-heaphook-v3.0.0/agnocast-heaphook-v3.0.0_3.0.0-1_amd64.deb -o build/hook-resolute.deb
echo '04d2cd8d1a5ab0ab8c8d98c604cec7f7233abb65488aa30141767c7ebb445287  build/hook-resolute.deb' | sha256sum -c
```

For this tutorial, extract the library locally. This needs no root access
and leaves the system ROS installation untouched.

```bash
dpkg-deb -x build/hook-resolute.deb build/hook-resolute
echo '134ed243a60ccd3fb6571da5a8423f89764ea0f0b4bd2c63615d5a6e51937c1b  build/hook-resolute/opt/ros/lyrical/lib/libagnocast_heaphook.so' | sha256sum -c
install -m 0755 build/hook-resolute/opt/ros/lyrical/lib/libagnocast_heaphook.so build/libagnocast_heaphook.so
```

<details>
<summary>Alternative: install the verified package system-wide</summary>

Instead of extracting it, install the downloaded package in the ROS
environment. In the VM, run the following from the checkout root.

```bash
sudo apt-get install ./build/hook-resolute.deb
```

For Docker, run this on the host for the container created in step 1.

```bash
docker exec -it pilot6 apt-get install /home/ubuntu/rmw_agnocast/build/hook-resolute.deb
```

In either case, return to the regular user's checkout and link the
installed library to the path used in the remaining steps.

```bash
echo '134ed243a60ccd3fb6571da5a8423f89764ea0f0b4bd2c63615d5a6e51937c1b  /opt/ros/lyrical/lib/libagnocast_heaphook.so' | sha256sum -c
ln -s /opt/ros/lyrical/lib/libagnocast_heaphook.so build/libagnocast_heaphook.so
```

</details>

#### Check the selected hook

Record the fingerprint of the hook you chose for your test report.

```bash
sha256sum build/libagnocast_heaphook.so
```

### Build and load the pilot driver

Run these commands inside the **Ubuntu VM** or, for **Docker**, on the
Linux host before creating the container. Skip this section if
the matching pilot driver is already loaded. If a different module is in
use, choose a fresh test machine. Follow the kernel's module signing policy.

Use the same revision as the ROS build. On a Docker host without
a checkout, install Git and clone the branch first.

```bash
sudo apt install git
git clone --single-branch --branch rmw https://github.com/paulsohn/agnocast.git "$HOME/rmw_agnocast"
```

Build the bundled module as your regular user. Only package installation
and activation require administrator privileges. This step needs no ROS
environment. Start in a shell without `LD_PRELOAD`.

```bash
cd "$HOME/rmw_agnocast"
git rev-parse HEAD
sudo apt install python3 build-essential kmod "linux-headers-$(uname -r)"
./qualification/benchmark/benchmark build-driver
```

The helper checks the module version, kernel release and source fingerprint
before saving `build/module/agnocast.ko`. It refuses to overwrite an existing
file. **Stop if the build fails.** If a driver is already loaded, leave it
in place. Skip activation for a matching fingerprint. If it differs, use
a fresh test host for the extended driver.

Only when no Agnocast module is loaded, activate the new build manually.

```bash
sudo insmod "$PWD/build/module/agnocast.ko"
sudo udevadm settle
```

Verify the active driver against the file you built.

```bash
cat /sys/module/agnocast/version
cat /sys/module/agnocast/srcversion
built_id="$(modinfo -F srcversion build/module/agnocast.ko)"
if [[ -n "$built_id" && "$(cat /sys/module/agnocast/srcversion)" == "$built_id" ]]; then
  echo "Loaded driver matches the build"
else
  echo "STOP: driver fingerprint missing or mismatched"
fi
ls -l /dev/agnocast
test -r /dev/agnocast
test -w /dev/agnocast
```

Continue only if you see `Loaded driver matches the build` and the device is readable and writable. Both stock and pilot drivers report `3.0.0`. Compare the loaded fingerprint
with the file you built, then check deferred history support below.
This procedure does not change the boot configuration. After reboot,
check the driver again. If you came here from the Docker instructions, return to
[container setup](#docker-engine-on-linux). Run the ROS checks below
inside the container after building the overlay and hook.

### Check the ROS process

In a sourced Lyrical terminal with the overlay from step 2, run the
diagnostic with the same environment as the application.

```bash
export RMW_IMPLEMENTATION=rmw_agnocast
export AGNOCAST_HOOK="$HOME/rmw_agnocast/build/libagnocast_heaphook.so"
test -f "$AGNOCAST_HOOK"
LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime
LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime --json --require-deferred-history
```

Expect `ready`. A missing hook, inaccessible device, failed query or wrong RMW
selection returns an error. If the preload itself prevents startup,
unset `LD_PRELOAD` and run the diagnostic to inspect the device alone.
The tool reports the kernel source fingerprint and the actual hook
registration in this process. Check all other processes separately.

### Compatibility mode

If the host already runs stock Agnocast 3.0.0, you can try ordinary
publish and subscribe without replacing the driver. Keep the overlay
and heap hook from this tutorial. Skip driver activation and run the
[ROS process checks](#check-the-ros-process).

The same `rmw_agnocast` binary probes the driver once per ROS context.
Both drivers report version `3.0.0`. The probe checks whether the driver
can return publisher history after outstanding readers release their loans.
There is no build option or environment variable to select this mode.

| Diagnostic status | What to expect |
|---|---|
| `ready` | Deferred reclamation is available. The strict check passes. |
| `compatibility` | The driver lacks deferred reclamation. The ordinary check succeeds. The strict check with `--require-deferred-history` exits nonzero. |
| `error` | Check the hook, device access, RMW selection and driver query before continuing. |

In compatibility mode the RMW warns once per process. Eligible messages
still use zero-copy shared memory. When a publisher closes, the stock
driver unregisters it without returning all the storage needed for cleanup.
Repeatedly creating and destroying publishers in a long-lived process can
exhaust its shared pool. Use the extended driver for endurance tests and
benchmark comparisons. See the [driver changes](qualification/upstream/README.md#driver-and-ioctl-wrapper)
for details.

## 4. Build your ordinary ROS project once

In a fresh shell, source Lyrical and then the new middleware overlay **before the first application build**. This gives typed subscriptions the overlay's rclcpp headers, including support for callbacks that retain loans. Keep your project's existing packages, source and launch files. There is no Agnocast-specific application build flag to set.

For the bundled talker and listener, proceed directly to step 5. For your own project, from its clean workspace root, run your usual colcon build. For example:

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
colcon build
```

## 5. Run the same nodes with shared memory

In **each terminal**, source the overlay before setting the hook. For your own project, also source its application overlay after the middleware overlay. Keep the same ROS_DOMAIN_ID in every terminal participating in this stream. To run another domain, launch separate processes with that domain in their environment. The heap hook registers the process domain at startup. All ROS contexts in that process must use the registered domain. Requesting another domain fails during context initialization and reports both IDs. Changing ROS_DOMAIN_ID in an already running process does not change its registration. Set LD_PRELOAD to the absolute hook path you verified in step 3.

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
export RMW_IMPLEMENTATION=rmw_agnocast
AGNOCAST_HOOK="$HOME/rmw_agnocast/build/libagnocast_heaphook.so"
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

Expect successive `I heard: 'Hello, world! …'` lines in terminal A. For your own project, launch the nodes from the configured environment. Every participating process inherits the middleware choice. Use ordinary ROS CLI commands. No topic list is required. `CYCLONEDDS_URI` applies only to processes you launch with Cyclone DDS.

To check a service call, keep the listener running. In a third terminal
with the same environment, request its clock setting.

```bash
ros2 service call /minimal_subscriber/get_parameters rcl_interfaces/srv/GetParameters '{names: [use_sim_time]}'
```

The example returns a Boolean value of `false` with its default settings.

**First check complete.** The String exchange and service reply verify local
communication. They do not establish zero-copy delivery. Keep the talker running
to [record locally](#6-record-the-topic-on-the-same-host) or
[try the gateway](#7-record-the-local-talker-from-a-cyclone-peer).
To finish here, [switch back to Cyclone DDS](#9-check-your-migration-and-roll-back).

## Application reference

| What the subscriber needs | What to choose |
|---|---|
| Independent data it can edit | Keep the default subscription options and leave `ROS_DISABLE_LOANED_MESSAGES` unset. |
| Read-only access to an eligible typed message | [Check callback signatures](#treat-loaned-messages-as-read-only-in-callbacks) before enabling subscription loans. |
| Read-only image bytes | [Request the Agnocast Buffer backend](#optional-read-only-access-to-shared-buffer-fields) and check `try_share` for each message. |

Publisher borrowing is a separate decision. A publisher can borrow storage
even if the subscriber needs a private copy.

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

If the device is missing, repeat the [driver checks](#build-and-load-the-pilot-driver) in the VM or on the Docker host. If only the container lacks the device, recreate it with `--device=/dev/agnocast` for Docker. For `Permission denied`, check read and write access as the account running the node.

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

### Build an output directly in its publisher loan

Keep ordinary publishing for code that already owns a completed message.
For a large result that your node constructs itself, borrow **before**
processing. Let the algorithm take an output reference so it can also
run with an ordinary application-owned message.

```cpp
// Cloud is sensor_msgs::msg::PointCloud2. The publisher outlives the loan.
// combine_into fills the metadata and appends points directly to output.data.
auto loan = publisher->borrow_loaned_message();
auto & output = loan.get();
if (!combine_into(inputs, output)) {
  return;  // The unpublished loan goes back to the publisher.
}
publisher->publish(std::move(loan));
```

**Ownership and correctness**

- Finish all writes before publishing. Never use the message, a span,
  iterator or pointer into it after handing it back. Reacquire pointers
  after a resize that might reallocate. Keep one writer per loan.
- [Read received loans as immutable](#treat-loaned-messages-as-read-only-in-callbacks).
  Keep the owning reference while reading. Bound queues of retained
  samples and copy what you need for long-term storage.
- Prepare scratch space before borrowing. Keep outstanding loans short
  and handle allocation failures. For [routed typed loans](#hand-a-publisher-loan-to-another-thread)
  even unrelated allocations on the borrowing thread may use pool space.

**Getting the performance benefit**

- Fill dynamic members in place. Assigning a finished message or swapping
  in a private vector can discard the reserved storage. Growing beyond
  capacity can do the same, even if you shrink the result afterwards.
  Reserve what you need for correctness and avoid oversized temporary
  results. Never truncate valid data to fit a reservation.
- Check `publisher->can_loan_messages()` when diagnosing the path.
  Enabling loans does not rewrite ordinary `publish()` calls. A loan can
  still require a payload copy. Keep the same behavior on local fallback.
- For [shared byte fields](#optional-read-only-access-to-shared-buffer-fields),
  check the receive view separately. A reader can get a shared view of a
  payload that the publisher copied into the pool.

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
after handing it back. By default the writer predicts capacity for the first
direct byte Buffer from recent successful publications. The first unhinted
publication normally copies. With automatic prediction, transfer requires
the original allocation and a payload that fills at least half its capacity.

If you know the byte count before filling, you can request shared capacity
even on the first loan. Add the [Buffer dependency](#optional-read-only-access-to-shared-buffer-fields)
and include `<agnocast_buffer/reserve.hpp>`. Replace the resize line above
with the following code.

```cpp
const auto bytes = static_cast<size_t>(image.step) * height;
(void)agnocast_buffer::try_reserve(image.data, bytes);
image.data.resize(bytes);
```

The helper reserves capacity without changing length. It falls back to
ordinary CPU reservation when the loan declines or another middleware is
selected. Success guarantees capacity only. This example treats reservation
as optional and relies on resize for allocation failure handling. A second
reserve call is unnecessary.

For a filter, reserve a realistic upper bound before writing and resize
to the actual result. An accepted shared reservation can transfer even
when the result is empty or much smaller than that bound. Keep the
original allocation. Replacing the field or growing beyond its capacity
can force a copy.

Readers and history can retain the entire capacity, including a larger
allocation predicted before your request. For example, sixteen retained
1 MiB reservations still hold 16 MiB when each result uses only 10 KiB.
Omit the hint if limiting retained capacity matters more than avoiding
a copy after a steep size drop.

Each publisher budgets 8 MiB for outstanding shared reservations.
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

To check the path, count successes and fallbacks separately and compare
frame IDs and checksums with a default CPU subscriber. A successful
`try_share` confirms a shared receive view. The producer may still have
copied bytes during publication.

The fallback above reads CPU storage directly inside the callback.
The shared pointer pins the entire publication, including sibling fields.
Keep it alive while reading and release it promptly. Copy the message
before editing. Ordinary C++ publication by const reference copies the payload.
C and serialized publishers send complete CDR, so allow for CPU fallback.
The gateway and recorder receive ordinary serialized data. No separate
Buffer plugin or backend registration is required.

## 6. Record the topic on the same host

Leave the talker running. Open terminal C with the step 5 environment. The stock recorder joins the local graph through the same device and hook and writes serialized CDR to disk. Choose a fresh bag directory.

```bash
cd "$HOME"
ros2 bag record -o migration-topic-bag --topics /topic
```

After several publications press Ctrl-C, then inspect the bag.

```bash
ros2 bag info migration-topic-bag
```

Lyrical uses MCAP by default. In the bag information, look for storage ID `mcap`, topic `/topic`, type `std_msgs/msg/String`, and a positive message count. Local delivery and disk recording have different costs. A C++ subscription can take a typed loan. C-layout consumers convert the message and recording requires serialization.

A stock `ros2 bag record` process subscribes through the RMW selected in its own terminal. With `RMW_IMPLEMENTATION=rmw_agnocast` and the hook loaded, it records the original local topic directly. For the export in step 7, a Cyclone recorder sees the gateway publisher on `/from_robot/topic`; the local recorder still sees the talker on `/topic`. If you omit the remap, both sides use `/topic`, and the recorder’s RMW still selects which publisher it sees. The same rule applies to Zenoh exports and to `ros2 bag record --all`. To capture both observations, run one recorder on each side with distinct bag directories. The network bag can have gaps during a gateway outage while the local bag continues recording.

## 7. Record the local talker from a Cyclone peer

**Recording limit.** If forwarding stalls, new samples can replace queued
ones before the gateway publishes them. Reliable network output cannot
recover these samples. For a more complete archive, also record locally
and check that the recorder keeps up.

Keep the talker from step 5 running. Open a fresh gateway terminal in the same VM or container as the talker. Use the same ROS domain as the talker and your usual working Cyclone network configuration for the peer. Install the message package on both sides. The gateway loads the installed type by name.

```bash
source /opt/ros/lyrical/setup.bash
source "$HOME/rmw_agnocast/install/local_setup.bash"
cd "$HOME/rmw_agnocast"
unset LD_PRELOAD
AGNOCAST_HOOK="$HOME/rmw_agnocast/build/libagnocast_heaphook.so"
test -f "$AGNOCAST_HOOK"
ros2 run rmw_agnocast_gateway topic_gateway export std_msgs/msg/String /topic /from_robot/topic --network-rmw rmw_cyclonedds_cpp --heaphook "$AGNOCAST_HOOK"
```

Use the absolute hook path from step 3. The command starts a local reader and a Cyclone writer in separate processes. The gateway advertises the DDS topic immediately. Watch for both endpoint readiness lines. The local subscription arms when a compatible DDS reader appears.

For a local check, open another shell in the same VM or container and source only stock Lyrical. For a network test, open a stock Lyrical terminal on the peer with your working Cyclone discovery configuration and matching domain. The peer needs only Cyclone, rosbag2 and the message package.

```bash
source /opt/ros/lyrical/setup.bash
unset LD_PRELOAD
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
cd "$HOME"
ros2 bag record --topics /from_robot/topic -o robot-topic-bag
```

Wait for `source armed` in the gateway terminal. After several messages, press Ctrl+C in the recorder terminal, then inspect the bag.

```bash
ros2 bag info robot-topic-bag
```

Expect a positive count on /from_robot/topic. The gateway releases its local subscription after the last match disappears. Recording begins after discovery and activation. Stopping the gateway creates a gap in a volatile stream. Local subscribers continue receiving.

For the reverse direction, stop the export with Ctrl+C and reuse the gateway shell with the same `AGNOCAST_HOOK`. This example imports a distinct peer topic into the local graph.

```bash
ros2 run rmw_agnocast_gateway topic_gateway import std_msgs/msg/String /from_peer/topic /local/peer_topic --network-rmw rmw_cyclonedds_cpp --heaphook "$AGNOCAST_HOOK"
```

With the step 5 environment in a new terminal, start a listener on the
imported topic.

```bash
ros2 run examples_rclcpp_minimal_subscriber subscriber_member_function --ros-args -r /topic:=/local/peer_topic
```

In the stock Cyclone terminal used for the remote recorder, publish five
samples. The publisher exits by itself.

```bash
ros2 topic pub --times 5 -r 3 /from_peer/topic std_msgs/msg/String '{data: from_peer}'
```

Check for `I heard: 'from_peer'` in the listener. Stop the listener and
gateway with Ctrl+C. An import subscribes immediately. Each positional command above owns one route until Ctrl+C. Both routes use volatile history, depth 10, best-effort input and reliable output. Use `--input-reliability reliable` for a reliable source when the bridge must request retransmission, or set `--output-reliability best_effort` for compatible readers. Use `--depth` for queue depth. Each serialized sample must fit within 64 MiB.

For an explicitly typed export, install the message package with its generated Python bindings and C++ type support. The gateway loads them at runtime. Custom interfaces use the same configuration as standard messages. An export with the type omitted discovers it at runtime and uses the Python destination.

The source tries one nonblocking write per sample when the channel is free. A worker finishes a partial write. When the network destination stalls, an export keeps the sample being sent plus the newest waiting sample. New arrivals replace older waiting samples. On shutdown, the local worker reports the number replaced as `export overwritten`. A reliable DDS output covers samples the gateway publishes. For a complete archive through a peer outage, record on the local host as well. The installation checks cover both directions on loopback. Two physical hosts still need qualification.

### Configure a gateway for one or more topics

In the gateway terminal from this step, use the template from your checkout to create
a configuration with the absolute hook path you verified. For Zenoh, use
`zenoh.json` in place of `cyclonedds.json` and start the router first.
The command creates a new file. If it already exists, review it before reuse.

```bash
export RMW_AGNOCAST_GATEWAY_CONFIG="$HOME/rmw_agnocast/gateway.json"
template="$HOME/rmw_agnocast/src/rmw_agnocast_gateway/config/cyclonedds.json"
python3 - "$template" "$AGNOCAST_HOOK" "$RMW_AGNOCAST_GATEWAY_CONFIG" <<'PY'
import json
from pathlib import Path
import sys

template, hook, output = map(Path, sys.argv[1:])
config = json.loads(template.read_text())
config["heaphook"] = str(hook.resolve(strict=True))
with output.open("x") as stream:
    json.dump(config, stream, indent=2)
PY
```

Use the same format for one or more topics. Put the local-to-network topic names under `exports` and the network-to-local names under `imports` in one JSON file. Keep the required `"dynamic_discovery": false` for configured routes only. Set it to `true` on both local graphs for additional matching topics. An ordinary network subscriber can trigger a route without installing Agnocast. Keep a configured export for topics a remote stock recorder should discover, including with `ros2 bag record -a`. An optional `discovery_namespace` limits the discovery scope. Use matching discovery namespaces on the participating gateways.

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

The `topic` field always names the local `rmw_agnocast` topic. An entry such as `{"topic": "/commands"}` keeps the same topic name on both sides. The gateway waits for exactly one distinct source publisher type before activating that route. Export `{"topic":"/status","remap_to":"/robot/status","type":"std_msgs/msg/String"}` to rename it and advertise the destination before the source starts. To receive network `/to_robot/commands` on local `/commands`, add `{"topic":"/commands","remap_from":"/to_robot/commands"}` to `imports`. Volatile samples sent during discovery can be missed.

Choose one startup method. For **manual startup**, use the gateway terminal.

```bash
ros2 run rmw_agnocast_gateway topic_gateway --config "$RMW_AGNOCAST_GATEWAY_CONFIG"
```

For **automatic startup**, stop the original talker and any manually started gateway. In the talker terminal with the step 5 environment, set the configuration path before relaunching the node. Use the same configuration path for applications sharing the gateway.

```bash
export RMW_AGNOCAST_GATEWAY_CONFIG="$HOME/rmw_agnocast/gateway.json"
ros2 run examples_rclcpp_minimal_publisher publisher_member_function
```

Templates use a placeholder hook path. Generate your own file as shown above before launching either configuration. [Cyclone configuration](src/rmw_agnocast_gateway/config/cyclonedds.json) · [Zenoh configuration](src/rmw_agnocast_gateway/config/zenoh.json)

Automatic startup locates the installed gateway through the sourced ROS package index. With a gateway configuration selected, a missing gateway package or executable causes ROS context initialization to fail.

### Gateway Q&A

**Which RMW should I select in each terminal?**

| Terminal | What to set |
|---|---|
| Local ROS application or local recorder | Set `RMW_IMPLEMENTATION=rmw_agnocast` and preload the heap hook as in step 5. Keep these settings when the application starts the gateway automatically. |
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
| A local node uses services or parameters | Local request/reply and graph discovery support ordinary ROS nodes. The stock check exercised get_parameters across processes. |
| A stock Cyclone process needs the same topic | The transports are isolated even with identical names and ROS_DOMAIN_ID. Use the explicit topic route in step 7 or migrate the communicating ends together. |
| A recorder or node lives on another host | Cross-host delivery requires a separate gateway. Use the gateway in step 7 with a reachable peer and compatible QoS. |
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

To return the example to Cyclone, stop the local processes and any manually started gateway. Open fresh shells, source the same Lyrical, middleware and application overlays, and run the same executables.

```bash
unset LD_PRELOAD
unset RMW_AGNOCAST_GATEWAY_CONFIG
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
```

Launch the listener and talker from step 5 again and check that their sequence advances. Use the same installed executables for both runs.

Stop all nodes, gateways and recorders. For Docker only, exit the container
shells and stop the container from the host. This preserves your checkout
and bags inside the container.

```bash
docker stop pilot6
```

Only unload the driver if you loaded it for this exercise. Run the following
on the kernel owner (the VM or Docker host). If the device is busy, identify
the remaining users. Never force removal.

```bash
sudo rmmod agnocast
test ! -e /dev/agnocast
```

The source build and local extraction leave the hook under the checkout.
If you chose the system-wide installation, switching back to Cyclone DDS
only requires leaving the hook out of `LD_PRELOAD`.
