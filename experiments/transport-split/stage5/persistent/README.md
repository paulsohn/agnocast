# Paired rerun, 19 December 2026

Use the [Stage 5 procedure](../README.md#replay-notes) at 1b762fcd.
The two native installs matched the original A.sha256 and B.sha256.
The split transport hash is in transport.sha256. Both arms used the same
Pilot 3 hook and driver D4B462B6C139F3CCA296C16. No implementation changed.

Two preflights stopped before timing. In /tmp/restore3/paired19 the split
regions verifier passed all 24 clouds but one detached child exited 1.
In /tmp/restore3/paired19-2 the coupled import8 bridge connection was refused,
the workload timed out and one detached child exited 1. The host logged
a duplicate process registration at each startup (registration.log).
This is consistent with stale records. We did not establish the identity
of either previous registrant or directly match host and guest PIDs.

After reloading the identical driver at 10:02:51 JST, bash queue ran
10:03:02–11:01:30 in /tmp/restore3/paired19-3/bench. All 34 preflight
and 320 measured groups succeeded in one session with no retries. The
prime and all groups reported clean teardown. Minimum available memory
was 19,430 MiB. Run python3 report.py and python3 summarize.py from the
raw directory to regenerate the tables. Each of 105 rows has eight
complete pairs. Counts overlap across metrics and readers.

| Split / coupled, limit 1.05 | Original | Persistent |
| --- | ---: | ---: |
| Median passes | 96 | 96 |
| p95 passes | 100 | 80 |
| Both pass | 92 | 75 |

All 21 crop and synchronization rows passed both limits. Composition
passed 30/48, payload 20/30 and services plus topic bridges 4/6.
Only five rows missed either limit in both runs. Comparing like metrics,
no p95 miss repeated. Two median misses repeated, both for the second
reader in bundled CIE fan-out at 50 Hz. Ready was 1.0875 then 1.1194,
and copy completion was 1.1383 then 1.0532. The new ready median ratio
exceeded 1.05 in six pairs and in both order strata (1.1813 and 1.1057).
Investigate that reader first. The largest median miss, 64-pose Path
delivery, reversed from 0.7492 to 1.2022. The three-hop 50 Hz scalar
delivery miss switched from median to p95. These results do not establish
a uniform split cost or meet the per-row equivalence goal.

Reload and harness changes cannot be separated by this comparison.
A clean session does not resolve the driver lifetime issue.
