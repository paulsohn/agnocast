# Check the reported timings

The [December 31 candidate](updated/README.md) and the
[December 30 baseline](matched/README.md) share the same launch schedule.
Run `python3 -B qualification/performance/matched/check.py --updated`
for the candidate or omit `--updated` for the baseline.

See [benchmark sources and launch files](../benchmark/README.md) for the pinned Autoware
revisions, source reconstruction, launch files and measurement code.

From the checkout root, use Python 3 with its standard library.

```bash
python3 qualification/performance/check.py
```

The check recomputes [the summary](combined.csv) from the retained
[non-road](nonroad-launches.csv) and [road](road-launches.csv) launch
statistics. It checks the [attempt log](road-attempts.jsonl) for retries,
source reads and UDP errors. It cannot validate raw frames or repeat
Autoware execution. The original builds and recording are external.

Each case is one section, round, stack, workload, application configuration
and start condition. Several cases can run in one container. Each metric
has its own row. Times with the suffix `_us` are microseconds. CPU seconds
cover a complete launch. The summary takes the median across rounds of
each statistic independently. Do not add percentiles. A blank first value
means the fixture did not report it.

See [the evaluation](../../EVALUATION.md) for the application choices,
warmup periods and limitations. In payload tables, `coupled` means the
Original Agnocast client, `native` its split counterpart, `route` Pilot 6
with standalone CIE, and `events` Pilot 6 with EventsCBGExecutor. The
`old` prefix identifies the corresponding Pilot 5 run.
