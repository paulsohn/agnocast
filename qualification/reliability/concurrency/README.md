# Coordinating access to the node type cache

The [upstream discussion](https://github.com/ros2/rcl/pull/1384) asks which
layer should serialize cache operations. We tested Sudarshan Sridhar’s
[client-side proposal](https://github.com/sudarshan-sridhar/rclcpp/commit/c8f54231d36b5e8be2d96c7ffb54403abd3138a8)
on Lyrical. The candidate retains his lock sites and unmodified concurrent
entity test. The pilot also calls C functions directly in its native
service bridge. Those calls need the same guard.

A node owns its registered types. Creating or destroying an endpoint
changes that set. Configuring service introspection can create or destroy
an internal publisher. The type-description service needs the guard until
it has copied both the description and sources. The same rule applies
when the last retained loan releases a subscription on another thread.
Ordinary publication, taking samples, waiting and application callbacks
do not acquire this guard.

## Why this version differs

The [node handle](../../../vendor/rclcpp/rclcpp/vendor/rclcpp/rclcpp/node_interfaces/node_base.cpp)
returned to callers aliases the NodeBase control block. Looking up the
inner handle’s deleter through that alias failed for two independently
created nodes. Both selected the fallback mutex. The pilot associates the
underlying node address with a lock from initialization to finalization.
The registry lock protects only lookup and membership. Release it before
waiting on the node or calling rcl. Foreign nodes share a fallback lock.

A static TF provider can create the first node after the provider itself
has been initialized. At exit it may still own a subscription when the
registry would normally be destroyed. Keep the registry and its fallback
alive until process exit. Its hash table can retain capacity. Each node
deleter still removes its entry after finalizing the node.

A thread repeatedly toggling introspection could reacquire an ordinary
mutex while creators waited. The [queued lock](../../../vendor/rclcpp/rclcpp/include/rclcpp/detail/rcl_node_mutex.hpp)
assigns tickets under a short mutex and blocks until the caller’s turn.
It orders requests after ticket assignment. It makes no guarantee about
OS scheduling or deadlines. Waking all waiters can cost CPU under
contention. Avoid calling back into the client layer with the guard held.
Build all consumers of client and service headers against this overlay.

## Reproduce the checks

Use the [full workspace](../../README.md) with test_msgs and the extended driver. The test
package here is a plain CMake project selected explicitly from the pilot
root. In the Lyrical shell use the same Clang 21 Release flags as the
split build.

```bash
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
export CC=clang-21 CXX=clang++-21 CMAKE_BUILD_PARALLEL_LEVEL=2
flags=(-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
colcon build --paths vendor/rclcpp/rclcpp --executor sequential --cmake-target test_node_type_cache_concurrency --cmake-args "${flags[@]}" -DBUILD_TESTING=ON
colcon build --paths qualification/reliability/concurrency --executor sequential --cmake-args "${flags[@]}"
stress=build/rclcpp/test/rclcpp/test_node_type_cache_concurrency
probe=install/client_cache_checks/bin/cache_checks
late=install/client_cache_checks/bin/late_subscription
timeout 125 "$stress"
timeout 125 "$stress" --gtest_repeat=3
timeout 50 "$probe"
timeout 20 "$probe" identity
timeout 15 "$late" scoped
timeout 15 "$late"
```

Repeat with rmw_zenoh_cpp and a local router through the `scoped` check.
Zenoh requires entities to be destroyed before returning from main.
Running the final static destruction check with Zenoh is a separate
negative control. Stock Lyrical also aborts when the Tokio runtime has
already shut down.

For rmw_agnocast, run in a fresh process with the verified hook path
available in HOOK.

```bash
export RMW_IMPLEMENTATION=rmw_agnocast
export ROS_DISABLE_LOANED_MESSAGES=0
timeout 125 env LD_PRELOAD="$HOOK" "$stress"
timeout 125 env LD_PRELOAD="$HOOK" "$stress" --gtest_repeat=3
timeout 50 env LD_PRELOAD="$HOOK" "$probe"
timeout 20 env LD_PRELOAD="$HOOK" "$probe" identity
timeout 15 env LD_PRELOAD="$HOOK" "$late" scoped
timeout 15 env LD_PRELOAD="$HOOK" "$late"
timeout 20 env LD_PRELOAD="$HOOK" "$probe" release
timeout 20 env LD_PRELOAD="$HOOK" "$probe" shutdown
timeout 20 env LD_PRELOAD="$HOOK" "$probe" observe
```

The identity check compares two live nodes. The [release probe](late.cpp)
observes both a node lock and the fallback through weak references.
They must survive until the subscription is destroyed. The node lock
must then expire after the final node reference is dropped. Both modes
shut down the context first. The default uses a static owner and
`scoped` releases the entities before leaving main.

The bridge exercise constructs actual vendored clients and services,
checks the last registration with all workers joined and queries a
changing type 300 times. Require both presence and absence. Successful
responses must include every source.

The three loan checks use a private context. Each retains the original
message after the executor and C++ node are gone and drops the caller’s
last context reference. A second thread returns the loan. Subscription
finalization must wait for the node guard and then release both the node
and its context.

* `release` checks normal teardown.
* `shutdown` shuts down the private context before returning the loan.
* `observe` keeps a weak reference to the C subscription handle. Its
  control block may keep the deleter alive after the subscription is
  finalized. The deleter must release the node at finalization, even if
  the observer remains in scope.
