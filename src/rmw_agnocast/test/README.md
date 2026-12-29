# RMW contract tests

## Tests without a driver

The `driverless` label selects direct C API checks. These link the built
implementation and run without a preload or a kernel device. From a
sourced workspace after building with testing enabled, run

```bash
unset LD_PRELOAD
ctest --test-dir build/rmw_agnocast -L driverless --no-tests=error --output-on-failure
```

The options test deep-copies a peer list, security path and enclave,
fails each allocation in turn and retries with the same destination.
The unsupported test verifies the five unconditional stubs and their error
messages without loading a DynamicData provider.

## Integrated scenarios
Use a Lyrical workspace with the patched rcl and rclcpp, agnocast_buffer and the matching agnocast_transport.
The integrated scenarios use the real driver and heap hook. Choose an unused ROS domain
because some cases check exact endpoint counts. The domain isolation test
also uses the next domain modulo 101.

From the workspace root, source the ROS underlay and any dependency overlays.
Use the [3.0.0 hook and extended driver](../../../TUTORIAL.md#3-prepare-the-runtime) prepared in the tutorial. Adjust the checkout path if needed.

```bash
unset LD_PRELOAD
export ROS_DOMAIN_ID=73
export AGNOCAST_HOOK="$HOME/rmw_agnocast/build/libagnocast_heaphook.so"
test -f "$AGNOCAST_HOOK"
test -r /dev/agnocast
test -w /dev/agnocast
export CMAKE_BUILD_PARALLEL_LEVEL=1
colcon build --executor sequential --packages-up-to rmw_agnocast --cmake-args -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Release
source install/local_setup.bash
python3 src/rmw_agnocast/test/runtime_check.py "$(ros2 pkg prefix rmw_agnocast)/lib/rmw_agnocast/check_runtime" ready
```

Continue only if the diagnostic exits with status zero. Exit 77 means it skipped the check.

```bash
colcon test --packages-select rmw_agnocast --return-code-on-test-failure --ctest-args --output-on-failure
colcon test-result --test-result-base build/rmw_agnocast --verbose
```

For a different installation, export the absolute path to the matching hook.
An unset or empty `AGNOCAST_HOOK` skips the suite. A configured but invalid
path or inaccessible device fails it. Check the skip count before accepting
a run. The runner selects the build-tree RMW and preloads the hook only for
its child processes. It clears gateway configuration for local tests.

CTest runs the scenarios serially. To repeat one, append `-R '^topic_loan$'`
after `--output-on-failure`. The rosout test takes about 25 seconds because it
waits for real samples to expire. The lease test stops, resumes and kills
its own server. The deadline test counts C++ allocations inside its own
executable. The reader failure probe uses private reader state to inject
exceptions without adding fault switches to the middleware.

The `graph_churn` observer verifies complete endpoint snapshots during 20
cycles of node creation and destruction. The `late_reply` client removes
a pending request and exits. A new client reuses its sequence number and
must receive its own response even when the old response is sent first.

The `shared_layout` test takes a subscription loan after each publish. It
checks both payload equality and whether the received root has the same
address. It alternates fully shared messages with private strings, moved
vectors and empty containers retaining private capacity. ROS intra-process
delivery stays disabled.

The `topic_handoff` test moves fixed-size and String publisher loans to
a worker for publication and cancellation. A separate process checks the
long string allocated on the worker. Fixed-size loans use pool storage
directly. The worker can allocate the string outside the borrowing thread’s shared allocation scope. Publishing then requires a copy of private storage. Other dynamic loans can already be shared. Byte Buffer loans have a separate transfer path.

The `poll_default` test checks direct reception, descriptor lifetime and
mixed wakeups. The `poll_events` test hands a queued message to an event
executor, then moves the same subscription to a single-threaded executor.

The `dispatcher` test starts four workers with separate nodes and C message
handles. Each repeatedly creates and destroys publishers for Point and Image.
After shutdown, the test checks that both generated C++ libraries remain
loaded without opening a new copy. It repeats in a fresh ROS context.
The RMW retains one dispatcher per resolved library path so endpoint churn
can reuse its backend handles.

The Buffer tests require sensor_msgs and visualization_msgs. Run them
alone by adding `-R '^buffer_'` to the CTest arguments. Use
`--repeat until-fail:10` to repeat each case in a fresh process.

- `buffer_roundtrip` checks CPU copies, warm vector transfer, resizing,
  swapped loans, concurrent publication, cancellation and history rejection.
  It also replaces a backend whose deleter triggers a guard condition during
  single and batch reads.
- `buffer_loan_ipc` checks warm image addresses in a second process and
  keeps a view alive through history eviction and publisher exit.
- `buffer_loan_disabled` repeats delivery with rclcpp's local allocator.
- `buffer_ipc` checks nested fields, explicit and wildcard subscriptions,
  CPU and serialized readers, forwarding and reuse of the destination.
- `buffer_pressure` injects a failed second payload conversion after
  allocating the first payload. Each failure must leave shared allocation
  mode before the next publication. The subscriber acknowledges admission
  without taking samples, so KeepLast eviction is deterministic. It holds
  the first payload through publisher exit and releases it on another thread.

If three-process cases fail with `cannot watch local graph`, check the user's
available inotify instances. Containers sharing a host UID can share that
quota. An isolated test UID can avoid contention with desktop applications.

## Runtime diagnostic

Use a sourced build and set `AGNOCAST_HOOK` as above. Run the check once
per environment. Choose the expected state independently of the tool's
output. Use `ready` with the extended 3.0.0 driver or `missing` without the device.
The `ready` check requires deferred history support. An incompatible
driver can fail during preload before the diagnostic writes JSON.

```bash
probe="$(ros2 pkg prefix rmw_agnocast)/lib/rmw_agnocast/check_runtime"
python3 src/rmw_agnocast/test/runtime_check.py "$probe" ready
```

The check verifies JSON output and exit status for an inactive hook,
an unset middleware selection and the strict capability requirement. The
missing-device case runs without the hook so that initialization cannot
abort before the diagnostic starts. Exit 77 means the required hook path
was not supplied.
