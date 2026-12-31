# Shared 4 MiB Image delivery

December 31, 2026 – January 1, 2027, JST. The frozen Pilot 6 middleware
ran on the same laptop and driver as the [main campaign](../../../../performance/updated/README.md).
Only the benchmark publisher and measurement configuration changed.

The publisher borrows the Image, calls `try_reserve(m.data, size)` for
`reserved-view`, then resizes and fills the buffer. A failed reservation
fails that test. The `view` control omits the hint. Both request the
Agnocast backend and check all bytes in the current and previous frame.
The original coupled native and adaptive native controls use their
own loan API. The private CPU test is a separate workload.

## First frame

Medians across 12 launches per configuration, six at each rate. Identity
compares the publisher and receiver payload addresses before verification.

| Configuration | Same address | Delivery | Including preparation |
|---|---:|---:|---:|
| Original Agnocast | 12/12 | 140 µs | 2.69 ms |
| Adaptive native | 12/12 | 130 µs | 2.75 ms |
| Pilot 6 CIE, view | 0/12 | 2,629 µs | 4.47 ms |
| Pilot 6 CIE, reserved-view | 12/12 | 159 µs | 2.85 ms |
| Pilot 6 EventsCBGExecutor, view | 0/12 | 2,576 µs | 4.29 ms |
| Pilot 6 EventsCBGExecutor, reserved-view | 12/12 | 174 µs | 2.74 ms |

All 4,248 later frames preserved address identity. The hint avoids the
first delivery copy. Initial preparation still takes milliseconds.

## Steady delivery

Median / inclusive p95 in µs, frames 11–60. Take each statistic per
launch and then its median over six rotations. Presentation rounds to
one decimal place. A shorter first delivery did not imply a faster tail.

| Configuration | 10 Hz | 50 Hz |
|---|---:|---:|
| Original Agnocast | 42.8 / 52.9 | 34.7 / 45.0 |
| Adaptive native | 28.3 / 43.8 | 19.9 / 28.1 |
| Pilot 6 CIE, view | 36.8 / 64.0 | 24.2 / 42.7 |
| Pilot 6 CIE, reserved-view | 36.8 / 66.2 | 23.5 / 48.0 |
| Pilot 6 EventsCBGExecutor, view | 76.7 / 94.6 | 67.4 / 81.2 |
| Pilot 6 EventsCBGExecutor, reserved-view | 76.8 / 95.3 | 59.5 / 78.6 |

See the [launches](launches.csv), [input hashes](inputs.json),
[order](schedule.jsonl) and [guards](attempts.jsonl). All 48 groups passed
without retries, physical workload I/O or monitored UDP errors. Six groups
warmed the workload, six qualified and 36 timed both rates. Minimum observed
host MemAvailable was 11,208 MiB. For the steady metrics in launches.csv,
`first` is frame 11. Use `delivery_us` for the actual first frame.

## Reproduce the retained comparison

From qualification/benchmark/native_wait with the [retained lab](../../../README.md)
and a fresh output directory, reuse the adaptive build or create it once.
Rebuild the Image executable even if an older automatic-view build exists.

```bash
bash build "$LAB" ../../../build/wait
bash build-image "$LAB" ../../../build/image-matrix
systemd-inhibit --what=idle:sleep python3 -Bu image_hint.py "$LAB" ../../../build/image-matrix-run --matrix
python3 -B image_report.py ../../../build/image-matrix-run
python3 -B ../../performance/publish.py --write
python3 -B ../../performance/publish.py
```

The [public helper](../../../README.md) also runs both shared configurations
with standalone CIE. It does not need the adaptive native build.
