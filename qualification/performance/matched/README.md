# Matched cloud timeouts, 30 December 2026

The [guarded replay](../../benchmark/README.md#repeat-the-complete-matrix-with-retained-builds)
used the retained Pilot 6 binaries. The [provenance](provenance.json) records
the checkout before the runner changes were committed. Its script hashes
identify the actual runner, committed as 5f7d91b3a. The [schedule](measure.json)
adds 48 single-threaded cloud comparisons. The native cloud containers
used a 1 ms wait timeout on both executors and at both rates.

Run `python3 -B qualification/performance/matched/check.py` from the repository
root. It checks the [attempts](attempts.jsonl), recomputes [summary.csv](summary.csv)
from [launches.csv](launches.csv) and verifies the arithmetic and thresholds
in the [latency ratios](pilot6-native-latency.csv). The original raw frames
and host overlays remain external.

All 148 configurations qualified. Of 1,323 scheduled launches, 1,316
passed immediately. Six had physical reads and one Zenoh SHM Image
case exceeded the loopback traffic limit. All seven passed after rewarming
and retry. No accepted workload recorded physical reads or writes. Five
accepted containers recorded reads during monitor bootstrap, outside the
workload interval. This does not exclude minor page faults or host activity.

Ratios divide the median across launches of each Pilot 6 statistic by
the corresponding native statistic. The 1.20 reference applies to latency.
The graph and payload controls use the original client. Application and
motion controls use the split client with direct loans. Separate Image
variants refer to a different fixture as marked. The EventsCBG rows change
the executor too. The recording suite has no native control. No ratio
isolates the cost of an individual layer.

For 1 MiB at 50 Hz with standalone CIE, a loan and shared view took
53.13 µs median to reader readiness versus 18.31 µs with native bundled
CIE. All 16 standalone CIE payload delivery p95 ratios exceeded 1.20.
The optimized fine-grid application reached a readable cloud in 1.10×
the split native median and 1.18× its p95 from a fresh start. This longer
interval includes preparation. The ordinary application took 3.41× and
1.83× respectively. Keep these comparisons separate.
