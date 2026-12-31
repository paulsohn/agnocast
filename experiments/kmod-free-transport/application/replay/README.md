# Qualification after the durable replay fixes

We repeated the [original application comparison](../README.md) at
f7ecbac6c. All seven workloads finished without a material warm latency
regression against kernel-backed Pilot 6. CPU overhead under pressure
and first-message latency remain open.

## Application performance

Each pair is the ratio of kernel-free to kernel-backed latency, median /
p95. The previous column comes from the earlier campaign. Each campaign
has four balanced blocks on the same laptop. We divided medians of the
four run-level statistics. CPU compares total launch CPU seconds with
the current kernel control. A ratio below one favors the adapter.

| Workload | Metric | Earlier median / p95 | After fix median / p95 | CPU ratio after fix |
| --- | --- | ---: | ---: | ---: |
| crop-branched-50 | -tap | 0.877 / 0.556 | 0.884 / 0.533 | 0.995 |
| crop-branched-50 | delivery | 0.899 / 0.577 | 0.855 / 0.567 | 0.995 |
| crop-straight-50 | delivery | 0.910 / 0.660 | 0.920 / 0.592 | 1.014 |
| road-coarse | cloud | 0.967 / 0.825 | 0.961 / 0.841 | 1.006 |
| road-coarse | cluster | 0.978 / 0.993 | 0.957 / 0.993 | 1.006 |
| road-coarse | private | 0.961 / 0.779 | 0.955 / 0.729 | 1.006 |
| road-coarse | readable | 0.959 / 0.617 | 0.952 / 0.613 | 1.006 |
| road-coarse | tracker | 0.975 / 0.987 | 0.954 / 0.996 | 1.006 |
| road-fine | cloud | 0.981 / 0.841 | 0.976 / 0.873 | 1.023 |
| road-fine | cluster | 0.978 / 1.004 | 0.994 / 0.991 | 1.023 |
| road-fine | private | 0.985 / 0.675 | 0.954 / 0.711 | 1.023 |
| road-fine | readable | 0.983 / 0.591 | 0.961 / 0.580 | 1.023 |
| road-fine | tracker | 0.981 / 0.998 | 1.001 / 0.989 | 1.023 |
| sync-fast | all | 0.970 / 0.975 | 0.976 / 0.973 | 1.041 |
| sync-fast | full | 0.592 / 0.711 | 0.558 / 0.731 | 1.041 |
| sync-fast | partial | 0.981 / 0.978 | 0.980 / 0.975 | 1.041 |
| sync-nominal | all | 0.976 / 0.974 | 0.971 / 0.975 | 1.024 |
| sync-nominal | full | 0.591 / 0.739 | 0.587 / 0.693 | 1.024 |
| sync-nominal | partial | 0.983 / 0.974 | 0.982 / 0.975 | 1.024 |
| sync-pressure | all | 1.009 / 1.005 | 1.012 / 1.007 | 1.052 |
| sync-pressure | full | 1.010 / 1.006 | 1.012 / 1.008 | 1.052 |
| sync-pressure | partial | 1.009 / 1.005 | 1.011 / 1.007 | 1.052 |

The [56 launches](graph.csv) followed 14 warmups and 14 qualification
launches. Each accepted qualification and timed workload reported zero
physical reads and writes, with no retry. See the [I/O data](guard.csv).
Only the experimental libagnocast.so changed among the [mapped
libraries](libraries.csv) compared with the previous run. The [ratio
comparison](comparison.csv) also includes the smallest and largest
matched-block ratios. These are descriptive numbers from separate
campaigns, without a randomized comparison between revisions.

Crop and full-set synchronization stayed faster after startup. Changing
the grid altered how much of the cloud gain remained at the tracker.
Slow-consumer backlog dominated the pressure case. These application
pipelines do not isolate the cost of scanning many durable writers.

### Startup

Pairs below are kernel-free / Pilot 6 milliseconds, using the [same
windows](../README.md#first-sample-and-subsequent-traffic) as before.
[Individual runs](startup.csv) show the maximum and its frame index.

| Case | Metric | First sample | Later median | Later p95 |
| --- | --- | ---: | ---: | ---: |
| crop-branched-50 | delivery | 4.787 / 3.736 | 0.432 / 0.505 | 0.487 / 0.859 |
| crop-straight-50 | delivery | 2.638 / 2.373 | 0.274 / 0.298 | 0.322 / 0.544 |
| road-coarse | cloud | 27.501 / 21.554 | 6.676 / 6.708 | 7.746 / 8.037 |
| road-coarse | tracker | 48.029 / 42.569 | 27.430 / 28.470 | 32.228 / 32.384 |
| road-fine | cloud | 27.449 / 20.722 | 5.171 / 5.266 | 5.983 / 6.518 |
| road-fine | tracker | 91.276 / 85.210 | 55.685 / 56.141 | 73.747 / 74.351 |
| sync-fast | full | 22.452 / 18.180 | 1.549 / 2.774 | 2.701 / 3.695 |
| sync-nominal | full | 21.587 / 18.166 | 1.619 / 2.758 | 2.697 / 3.891 |
| sync-pressure | full | 21.875 / 18.004 | 327.858 / 323.885 | 557.267 / 553.092 |

## Kernel-free endurance

The [runner](../../ros/endurance.py) completed 900.2 seconds
of continuous traffic and drained 17,884 verified messages without gaps.
It created and destroyed 8,804 ordinary endpoint pairs. It also completed
8,084 transient-local reader joins against three persistent writers.
The reader alternated between verifying all six messages in publication
order and leaving after one. Each join checked the immediate match count.

All 15 cycles passed the two peer-death cases, five selected contracts
and eleven mesh trials. The isolated mesh runner normally requires an
empty iceoryx2 namespace after every trial. That assertion fired during
setup because the separate stream was still live. In concurrent mode we
sample the count and check for zero experiment names at final drain.
The standalone mesh default is unchanged. A separate [recovery
check](recovery.txt) exercised 2,048 publisher replacements and both
peer deaths. The named-pool removal case does not apply to memfd.

[Resource samples](resources.csv) start five seconds into traffic and
repeat about every ten seconds. Stream indices start at zero. Limits
relative to the initial sample are 64 MiB RSS, four threads and 16 file
descriptors per persistent process. Pool RSS includes offset tables.
An initial attempt stopped at 547 seconds when an active join used
126 descriptors against a baseline of 101. Three extra connections were
visible. A [phase-matched check](joins.csv) records the count immediately
after matching and checks the unchanged growth limits 80 ms after every
teardown. It logs every hundredth cycle. The rejoin process uses that
idle check for acceptance. The slower sampler still includes active
snapshots for diagnosis. Measurements can miss short-lived peaks.

| Process | RSS KiB first / peak / last | Threads | FDs | Peak pool KiB |
| --- | ---: | ---: | ---: | ---: |
| reader | 59924 / 59948 / 59948 | 32–32 | 102–102 | 36 |
| writer | 59588 / 59600 / 59600 | 30–30 | 93–93 | 32 |
| churn | 59784 / 59872 / 59852 | 29–33 | 86–96 | 16 |
| rejoin | 70668 / 76248 / 70744 | 32–34 | 101–126 | 60 |

Use the [device-free Lyrical setup](../../README.md#reproduce-the-integration-checks)
with the test overlay, installed mesh and recovery probes, AGNOCAST_HOOK
set to an absolute path and no preload on the parent. Supply absolute
paths because workers run in temporary directories.

```bash
python3 "$EXP/ros/endurance.py" --seconds 900 \
  --probe "$PWD/install/v3_reliability/bin/reliability" \
  --mesh "$PWD/install/iox_ros_checks/bin" \
  --tests "$PWD/build/rmw_agnocast"
```

The additional recovery run used the [crash fixture](../../../../qualification/reliability/recovery/crash.py)
with its probe path set to the installed executable and the missing-pool
case omitted. The endurance check covers local RMW traffic. Eight-hour
stability, gateway recording and the original client remain unqualified.
