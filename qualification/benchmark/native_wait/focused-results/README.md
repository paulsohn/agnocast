# Three-LiDAR comparison with adaptive native waiting

The split Agnocast client already used a short wait in the synchronizer.
The experimental build starts with a 50 ms limit and shortens waits during
recent traffic. This can also *lengthen* waits relative to the split client.
Pilot 6 uses the same frozen binaries in all three rotations. The split
client was rebuilt, so compiler effects cannot be separated from the new
wait policy.

## What the clock includes

Times below start before source preparation and end when the combined
cloud is readable. The last column starts after preparation instead. A ratio
above one means Pilot 6 took longer. Each ratio compares medians across
three launches of the corresponding statistic. No ratio combines trials
from different campaigns.

| Replay | Pilot 6 median / p95 (ms) | vs adaptive split, including preparation | vs adaptive split, delivery only |
|---|---:|---:|---:|
| Fine, fresh | 2.57 / 7.19 | 1.04× / 1.18× | 1.05× / 1.26× |
| Fine, after traffic | 2.57 / 2.98 | 1.05× / 1.00× | 1.05× / 1.03× |
| Coarse, fresh | 3.24 / 7.24 | 1.07× / 1.16× | 1.06× / 1.07× |
| Motion, fresh | 2.98 / 7.55 | 1.00× / 1.14× | 1.00× / 1.19× |
| Motion, after traffic | 2.94 / 3.70 | 0.98× / 1.07× | 1.00× / 0.99× |

The replay matches input plans and point counts across the final 120
groups. Traffic runs have 32 preceding groups. The motion case also
changes the transform and compensates for staggered sensor timestamps.
The replay verifies output bytes against valid sensor permutations and
checks the recording. The [per-launch statistics](application-runs.csv)
retain both windows. In the [ratios](application.csv), use
`matched_readable_total` for the full interval and `matched_readable`
for delivery. Three rotations give limited precision for small differences.

[Library hashes and wait counts](application-inputs.csv) and
[launch guards](application-attempts.jsonl) cover the complete run.
It included earlier crop controls. Only the synchronizer and road replay
statistics are retained here. See the [corrected crop comparison](../adopted-results/crop/README.md)
for verified ownership at both endpoints.

## Repeat with the archived environment

The [benchmark helper](../../../README.md) is the entry point for a new
checkout. These additional commands require the retained lab with LAB
set to its root. Run from `qualification/benchmark/native_wait` with
fresh output directories. The last two commands replace the local
application evidence in this directory.

```bash
out=../../../build
bash build-application "$LAB" "$out/application-wait"
systemd-inhibit --what=idle:sleep python3 -Bu application.py "$LAB" "$out/application-run"
python3 -B focused.py application "$out/application-run"
python3 -B focused_audit.py "$out/application-run"
```
