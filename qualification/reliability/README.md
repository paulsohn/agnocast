# Reliability checks

Use the [full workspace and guest environment](../README.md). From the
checkout root run each command separately. Require a successful exit and
a passed status file before continuing.

```bash
bash qualification/environment/vm/vm build/check-rmw rmw
bash qualification/environment/vm/vm build/check-recovery reliability
bash qualification/environment/vm/vm build/check-gateway gateway
bash qualification/environment/vm/vm build/check-pressure pressure
```

| Mode | What to inspect |
|---|---|
| rmw | Final loan release in transport.log, strict readiness in runtime.json and the required CTest cases in tests.xml under logs. A skipped test fails this mode. |
| reliability | Peer exits, publisher teardown and missing pool handling in the [recovery probe](recovery/crash.py). |
| gateway | Four gateway contracts, lifecycle, loopback discovery and one recording and recovery cycle. |
| pressure | Three pairs of RMW and native lifetime checks while guest memory is reserved. This checks progress, not allocator fragmentation. |

The [cache and late-loan probes](concurrency/README.md) are separate.
To check a clean ROSIDL build, source the overlay in the Lyrical build
environment and run the storage test without a heap hook.

```bash
colcon build --paths qualification/reliability/storage/smoke --executor sequential
build/storage_test_msgs/check_repair
```

The [fault fixtures](storage/faults) require an external Autoware message
build under /out. They modify generated companion sources for isolated
failure tests. Keep their install prefix separate from applications.
