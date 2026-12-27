# Reading the performance evidence

[Compare all stacks against the Original Agnocast client](LATENCY.md)
for median and p95 latency. In those tables a ratio below one favors the
stack being measured. The [evaluation overview](../../EVALUATION.md#how-do-the-same-round-comparisons-differ)
uses a different numerator and divides Pilot 5 time by each control.

From the repository root, run this offline check with Python 3.

```bash
python3 qualification/performance/analysis/check.py
```

It verifies the [latency tables](LATENCY.md) against the two archives and each row in the [final comparison](results/comparison-32fea6e.csv)
against the [individual pairs](results/pairs-32fea6e.csv), then regenerates
the [16-case assessment](../../EVALUATION.md#performance-assessment), five Image delivery medians and three ratios per control in the [evaluation](../../EVALUATION.md).
Each comparison matches the same round before taking the median.
To regenerate the latency tables after changing their source or presentation, run

```bash
python3 qualification/performance/analysis/relative.py > qualification/performance/LATENCY.md
```

## Which runs answer which questions?

* [Broad matrix](results/rounds-06d80e6.csv). Six rounds with 612 payload
  launches, 30 recording trials and 672 graph blocks. A grouped block can
  cover several topologies. See the [payload definitions](payload/README.md).
* [Composition study](pipeline/README.md). A separate campaign with the same
  middleware revision, explicit shared inputs and different process layouts.
  Its per-launch data, failed attempts and binary hashes are included.
* **Final client checks.** Six alternating pairs after the rclcpp lifetime
  fixes. A [separate 12-pair Path check](results/path-only.csv) tested
  whether the observed slowdown repeated without intervening graph runs.
  Keep those schedules separate.

## Provenance

Measurements predate the public history rewrite. The table identifies
the matching implementation in this branch by source content. The
final test-only commit disappeared when the journal was removed.

| Campaign | Archived source | Corresponding public runtime |
|---|---|---|
| Broad and composition | [06d80e6](https://github.com/paulsohn/autoware/commit/06d80e65fff388ef6134aeb531f94762737cb12b) | `9cb3d1b90fdbeb926794d6b5efcd6a429a3cf275` |
| Final pairs and endurance | [32fea6e](https://github.com/paulsohn/autoware/commit/32fea6e1ed4035b0188917877916ed7f7680f1b6) | `0d6691debb71cfceb2376d62d2db36cadbd077d0` |

The [research archive](https://github.com/paulsohn/autoware/tree/49d2defa72f8077d0971af5c2cc5ab9932987e52/qualification/v3)
contains earlier methods and development notes. Replaying the original
graphs requires external Autoware builds, sensor data and host setup.
This distribution supports offline analysis of the recorded results.
It does not recreate the laptop benchmark environment.
