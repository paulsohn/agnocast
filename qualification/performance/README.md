# Pilot 6 performance data

Read the [assessment](../../EVALUATION.md), [measurements by stack](combined.csv)
or [paired ratios against Agnocast](updated/pilot6-native-latency.csv).
The [measurement notes](updated/README.md) explain the controls and coverage.
From the repository root, check the published tables with Python 3, without ROS.

```bash
./qualification/benchmark/benchmark check
./qualification/benchmark/benchmark report > /tmp/pilot6.csv
```

The check validates the archived runs separately, then [rebuilds the public
tables](publish.py) from the retained statistics. It cannot repeat execution
or verify individual raw frames. See [benchmark sources](../benchmark/README.md)
for the build inputs and launch procedure.

## Read a row

Match the campaign, workload, start condition, stack, variant and metric.
Values ending in `_us` are microseconds. Take the median across launches
of each statistic independently. A blank first value means that statistic
is unavailable in this table. The two latency ratios divide Pilot 6 by the
native control for that same run. Lower is faster. The `exceeds_1.20` field
lists the statistics above the engineering target.

| Campaign | What it contributes |
|---|---|
| full | Application, motion, recording, other graph workloads, Image controls and payloads except Lane |
| lane | PathWithLaneId with generated storage inspection, six rounds |
| waiting | Additional payload comparisons against adaptive native, eight rounds |
| components | Reserved PointCloud2 loans and shared views, four rounds |

In payload rows, `route` means Pilot 6 with standalone CIE and `events`
means Pilot 6 with EventsCBGExecutor. Elsewhere `p6` identifies Pilot 6.
`coupled` is the Original (coupled) Agnocast client, `native` is the split
client, and `adaptive` is an experimental build of the original client.
The adaptive control changes receiver waiting. Compare each row with its
listed control. Do not divide values from different campaigns or average
the two controls together. Image rows marked cross-fixture are contextual
references and are excluded from the one-hop assessment.
