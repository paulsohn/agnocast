# Pilot 5 evaluation and review guide

The [tutorial](TUTORIAL.md) is the entry point for this 3.0.0 branch.
The current runtime was tested at `32fea6e1ed4035b0188917877916ed7f7680f1b6`.
The public branch reorganizes tests and documentation. See the
[source mapping](qualification/performance/README.md#provenance) for the corresponding commits.

## What passed on one laptop

- A clean Release export built 14 colcon packages with Clang 21. Two
  disposable guests ran the strict driver check, delivered a String
  between separate processes and answered the listener parameter request.
  The rehearsal used cached Lyrical dependencies. A fresh dependency
  installation and other kernels still need independent verification.
- The [reliability checks](qualification/reliability/README.md) cover
  endpoint churn, peer recovery, deferred release and gateway behavior.
  During client integration the selected Cyclone DDS and Zenoh suites
  each passed 619 tests, skipped seven and had no failures.
- The [eight-hour guest run](qualification/endurance/soak-32fea6e.json) delivered
  572,435 of 572,435 messages on its continuous test stream. It completed
  480 loopback gateway rounds, 960 forced peer exits and 270,495 churn
  iterations. Intermittent recording windows yielded 70,607 samples on
  readback. Native Agnocast examples also ran in the guest. No physical
  second host participated.

The [endurance guide](qualification/endurance/README.md) describes the
rehearsal and long run. The full suite requires the qualification build
with tests and the native client. The tutorial uses a smaller overlay.

## Where performance varied

The [broad comparison](qualification/performance/results/rounds-06d80e6.csv) predates the
last two rclcpp lifetime fixes. It used six rounds on one laptop. The
following ratios are medians of paired run ratios. Smaller favors the RMW.
Both Agnocast clients used the pilot driver. The coupled reference uses
the original client implementation and the split reference uses the
extracted native client.

| Pilot 5 time divided by the comparison time | Coupled Agnocast | Split Agnocast | Cyclone DDS | Zenoh | Zenoh SHM |
|---|---:|---:|---:|---:|---:|
| 4 MiB Image, shared view, 50 Hz delivery p50 | 1.35 | 1.37 | 0.041 | 0.051 | 0.112 |
| Path, 512 poses, 50 Hz delivery p50 | 1.09 | 1.41 | 0.216 | 0.280 | 0.290 |
| Fine-grid road replay, tracker p95 | 0.983 | 0.987 | 0.868 | 0.980 | 0.999 |

For payloads compare `route` against the same payload and rate in each
reference. Pair `imageView` with `image`. Delivery excludes producer
preparation. The Image case ends with readable shared data. If a consumer
needs a private copy, measure the copy too. The road result includes
downstream computation. The one-hop gains did not predict the tracker tail.

The [final paired check](qualification/performance/results/comparison-32fea6e.csv) compares
the earlier and final Pilot 5 builds. It does not repeat the entire matrix.
The new/old median paired ratio for three-LiDAR full readable p95 was
1.021, slower in all six pairs. The 50 Hz Path delivery p50 ratio was
1.122, ranging from 0.765 to 2.085. See the [individual pairs](qualification/performance/results/pairs-32fea6e.csv).
A [separate Path-only run](qualification/performance/results/path-only.csv)
found the new median slower in four of twelve pairs. Keep this separate
from the mixed workload. In the [composition study](qualification/performance/pipeline/README.md),
putting all endpoints in one process changed the ranking.
We cannot claim consistent parity with native Agnocast or real-time bounds.

## Questions for reviewers

1. **Application migration.** Can you run an existing graph and switch
   back to its usual RMW? Which loan, copy or QoS behavior surprised you?
2. **Ownership.** Follow a held sample through [take](src/rmw_agnocast/src/sample_queue.cpp),
   [callback release](src/rclcpp/include/rclcpp/subscription.hpp) and
   [writer retirement](src/rmw_agnocast/src/endpoints.cpp). Try destroying
   the publisher or subscription first. Check that retained bytes remain
   intact and that resources return after the final owner releases them.
3. **Transport boundary.** Can the native client and RMW share this
   transport cleanly? Review the extended driver and released heap hook independently
   of the ROS client patches. See the [design tradeoffs](ARCHITECTURE.md).
4. **Independent measurements.** Try an application with different
   allocation patterns, fanout or CPU placement. Report missed deliveries
   and tails alongside medians. For gateway testing, start with one explicit
   export and record the remote topic with the configured network RMW.

No evidence here establishes GPU completion after process loss, physical
multi-host operation, production readiness or vehicle safety.
