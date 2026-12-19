# Bundled CIE fan-out at 50 Hz, 19 December 2026

Two earlier comparisons showed a median miss for the second reader.
Recomputing from matched raw frames puts the difference before the
private copy. Split/coupled median ratios for callback entry were 1.086
and 1.119, almost identical to view readiness (1.088 and 1.119).
The copy alone varied from 1.141 to 1.004. Entry includes publication,
notification, scheduling and receive. These timestamps cannot distinguish
them. Both arms use the same CIE executor source and both hold the process
mapping mutex during receive. The split moved that code to receive_and_map.

## Controls

Same binaries, Pilot 3 driver and harness as the [rerun](../persistent/README.md).
All 64 isolated and 32 original-sequence groups passed, with at least
19,939 MiB host memory available. Each group uses fresh processes, 60
one-MiB clouds and two readers. Discard the first 10 clouds. Compare A
(coupled) with B (split) twice each in every four-launch block. Balance
ABBA, BAAB, AABB and BBAA. In the isolated test, reverse reader loading
in odd blocks and label readers by load position. The sequence test
preserves the usual order and runs separate, ipc, fanout, mixed.
It does not replay the other preceding Stage 5 workloads.

| Second loaded reader, B/A | Isolated | Original sequence |
| --- | ---: | ---: |
| Callback entry median | 0.960 | 1.057 |
| View median | 0.961 | 1.058 |
| View p95 | 0.995 | 1.048 |
| Copy duration median | 1.014 | 0.965 |
| Copy completion median | 0.983 | 0.995 |
| Copy completion p95 | 0.967 | 0.983 |
| Both views median / p95 | 0.998 / 0.974 | 1.006 / 1.037 |
| Both copies median / p95 | 1.008 / 0.979 | 0.994 / 0.980 |

The second reader's view median exceeded 1.05 in 5/16 isolated blocks
and 4/8 sequence blocks. Isolated with normal registration alone gave
0.994, reversed 0.885. The sequence estimate of 1.058 has a descriptive
95% block bootstrap interval of 0.786–1.339. A/A repeats differed by more
than a factor of 1.05 in 13/16 and 8/8 blocks respectively, B/B in 14/16
and 8/8. Those are individual repeat differences, not the uncertainty of
the aggregate estimate.

In sequence runs the second loaded reader entered later on 12–98% of
frames depending on launch. The split increased median absolute spacing
between entries by 1.43 us in paired blocks, but the last view moved
only 0.24 us. In isolation the corresponding changes were +1.21 and
−0.07 us. The earlier suites did not consistently show wider spacing.
Use both-reader completion as a supplementary workload metric. It does
not replace per-reader limits. Keep the sequence median miss open.
These data do not justify changing transport locking or the executor.
For causal attribution record thread wake, CPU placement and receive
lock timing in a separate diagnostic build.

## Reproduction

Use fresh Stage 5 layouts with the same launch scripts and check logs.
From each bench directory source the replay environment and verify the
parent A.sha256, B.sha256 and persistent/transport.sha256 files. For
isolation run bash focus on disposable copies of matrix, work and both
compose.py files. For sequence use the original work and compose.py,
copy the resulting isolated matrix and replace its orders line with
`orders=(ABBA BAAB AABB BBAA BBAA AABB BAAB ABBA)`. Run bash matrix.
Both scripts redirect to progress in the recorded runs. From this directory
with raw trees under /tmp/restore3 run

    python3 compare.py /tmp/restore3/fan19 /tmp/restore3 /tmp/restore3/paired19-3
    python3 compare.py /tmp/restore3/sequence19
    python3 joint.py isolated/skew.csv sequence/skew.csv

The first two commands write CSVs in the respective raw bench directories.
Copies are saved here. runs.csv records per-launch percentiles in us.
skew.csv includes the per-frame maximum across both readers before taking
percentiles. Summary ratios use the median of within-block B/A ratios
of two-launch averages. Bootstrap resamples whole blocks 20,000 times
within each load order. AA and BB compare later to earlier identical
launches. Rows with block −1 are historical single pairs in joint.txt.
