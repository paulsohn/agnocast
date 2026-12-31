# Straight and branched crop ownership

January 1, 2027. The question was whether a shared input at the crop
filter proved that publication and downstream reception avoided copying.
It did not. The graph runner disabled ROS publisher loans, the source
used an ordinary message and the final reader requested CPU storage.
A shared view at the filter could refer to a copy made during publication.

## What changed

The [source and sink patch](../../../patches/crop-endpoints.patch) applies
to the B application fixture. The source borrows a publisher loan and
reserves 524,288 bytes before filling 32,768 points. The reader requests
the Agnocast backend and opens a read-only view before taking the time.
The filter uses the [same B implementation](../../../patches/buffer-aware.patch)
as road replay. Filtering produces a different cloud. Payload identity
is required across each transport edge, never across a transformation.

| Arm | Source and sinks | Filter |
|---|---|---|
| pilot | Previous fixture | Previous filter with input views |
| endpoints | Loaned source and shared sinks | Previous filter with input views |
| filter | Previous fixture | B with output loan and reservation |
| direct | Loaned source and shared sinks | B with output loan and reservation |
| native | Split Agnocast client | Native client |
| adaptive | Split client with experimental waiting | Same experimental client |

All four ROS arms use the same Pilot 6 middleware and standalone CIE.
The two split controls use bundled CIE. The filter comparison changes
the whole filter implementation and loan enablement. It cannot isolate
the cost of a single API call.

## Ownership checks

The [interposer](../../crop_check.cpp) sampled payload addresses before
publication and after a successful take. The [identity table](identity.csv)
counts equal addresses for the same timestamp within an edge. The source
edge is i, the intermediate edge is m and the final edge is o. The branch
tap and second filter both read m. Each 50 Hz diagnostic sends 60 frames.
The previous fixture matched 0/120 straight and 0/240 branched receptions.
The direct configuration matched 120/120 and 240/240 from frame one.
These checks cover the cloud bytes, not metadata allocations. Native
controls use a different API and were excluded from this instrumentation.

In the first straight [diagnostic](diagnostic.csv), median source publish
time fell from 30.9 to 7.5 µs, filter publish from 16.3 to 6.1 µs and
sink take from 11.2 to 2.2 µs. Time from filter take completion to output
publication entry rose from 170.8 to 194.3 µs. These are instrumented
intervals in one launch per arm. They include scheduling and cannot be
summed to explain a percentile.

## Measurement

Latency starts at the source timestamp after filling the input, before
publication. It ends at the final sink before point verification. The tap
is reported separately. Every launch verifies all 60 sequences and point
contents. The [launch statistics](launches.csv) retain all frames, the
original frames 11–60 window and a post hoc frames 21–60 sensitivity check.
[Main output samples](frames.csv) use one-based frame numbers. Compute
inclusive p95 and median per launch, take the median of each across six
rotations, then divide by the corresponding control. CPU seconds cover
the whole launch. The [schedule](schedule.jsonl) gives the arm order.

An early preflight expected a log counter specific to the previous filter.
The updated runner checks the B library hash and performs the separate
ownership audit. During measurement the library monitor could cache the
process map before the plugin loaded. Launch 23 passed on retry. Launch
128 failed a subsequent hash check even though its process guard passed.
The monitor now waits for the plugin before caching. We kept complete
rotations 1–4, discarded the partial fifth, repeated all address checks,
warmups and qualifications, then ran rotations 5–6. Both address audits
agreed. The monitor change applies only to the second session.

See the [first session](original-attempts.jsonl), [restart](resumed-attempts.jsonl),
[attempts for retained rotations](attempts.jsonl) and [library hashes](inputs.json).
A process guard alone does not establish acceptance. The report also checks
runtime identities, frame sequences and rates. All timed launches exclude
the diagnostic interposer.

## Results

Main output latency in µs, median / p95 for frames 11–60.

| Graph | Previous fixture | Endpoints only | Filter only | Both | Split native | Adaptive split |
|---|---:|---:|---:|---:|---:|---:|
| Straight 10 Hz | 359 / 462 | 306 / 429 | 358 / 610 | 305 / 533 | 352 / 567 | 275 / 497 |
| Straight 50 Hz | 300 / 377 | 281 / 396 | 309 / 564 | 277 / 525 | 314 / 540 | 256 / 480 |
| Branched 10 Hz | 569 / 730 | 516 / 652 | 560 / 932 | 523 / 868 | 578 / 918 | 483 / 818 |
| Branched 50 Hz | 505 / 624 | 479 / 597 | 503 / 843 | 462 / 837 | 553 / 907 | 433 / 763 |

Endpoint changes account for most of the median improvement. Keeping
the B filter as well preserves shared addresses across all edges and
matches road replay. It does cost more at p95 than changing endpoints
alone under the original cutoff. Across all 60 frames the combined change
reduced p95 relative to the previous fixture in all four workloads.

The three slowest retained frames were 11–13 in 24/24 direct, 24/24 filter,
24/24 native and 24/24 adaptive launches, versus 2/24 pilot and 0/24
endpoints launches. The 50-sample inclusive p95 interpolates the third
and fourth largest samples. This makes it sensitive to one extra slow
frame. The evidence locates the effect in startup without determining
its cause. For straight 10 and 50 Hz, p95 in frames 21–60 fell to 383
and 338 µs with both changes, versus 441 and 338 µs with neither.
Median launch CPU time for the combined change ranged from 0.816 to
1.381 CPU seconds, within 1.3% of the previous fixture in each case.

All 144 retained timed launches had zero monitored physical reads, writes
and UDP errors. They covered 8,640 main deliveries and 4,320 branch taps.
The [paired ratios](../../../../performance/updated/pilot6-native-latency.csv)
identify these results with campaign `crop`.

## Repeat

The [public helper](../../../README.md#reproduce-the-optimized-crop-path)
covers the primary pair. For the six-arm comparison use the retained lab
and build the [experimental client](../../focused-results/README.md) first.
Run from `qualification/benchmark/native_wait` with LAB set to that lab.

```bash
bash build-crop "$LAB" ../../../build/crop-edges
systemd-inhibit --what=idle:sleep python3 -Bu crop_direct.py "$LAB" ../../../build/crop-run
python3 -B crop_report.py ../../../build/crop-run
python3 -B ../../performance/publish.py --write
```

For an interrupted rotation, pass its number as the third argument to
`crop_direct.py` with a new output directory. Give both directories in
chronological order to `crop_report.py`. The report requires six complete
rotations and compares the address checks across sessions.
