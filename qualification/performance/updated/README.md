# Updated Pilot 6 candidate, December 31, 2026

The [schedule](../matched/measure.json) matches the [December 30 baseline](../matched/README.md).
The [provenance](provenance.json) identifies the source checkout at 3780a283f,
the candidate RMW binary and the unchanged transport. The runner was committed
as 258ce964b after measurement. This campaign used a single Linux laptop.
The baseline endurance result does not qualify the new binary.

## Latency relative to Agnocast

Each ratio divides the median across launches of one Pilot 6 statistic by
the corresponding native statistic. Lower is faster. The 1.20× reference
is an engineering target. [All ratios](pilot6-native-latency.csv) include
the raw values in microseconds, round counts and the control used.

| Time to a readable combined cloud, versus split native direct loans | Median | p95 |
|---|---:|---:|
| Coarse grid, fresh | 1.07× | 1.16× |
| Fine grid, fresh | 1.03× | 1.17× |
| Fine grid, after traffic | 1.03× | 1.06× |
| Motion compensation, fresh | 1.02× | 1.15× |
| Motion compensation, after traffic | 1.01× | 1.02× |

These intervals include preparation. The application uses publisher loans
and Buffer helpers. With ordinary publication the fresh fine-grid ratios
were 3.38× and 1.78×. After traffic, the optimized fine-grid median and p95
were 2.59 and 3.07 ms versus 2.51 and 2.91 ms with native direct loans,
5.86 and 7.37 ms with Zenoh SHM, 7.47 and 8.40 ms with Zenoh and 11.05
and 13.37 ms with Cyclone DDS.

For one-hop steady delivery, compare standalone CIE with the Original
(coupled) Agnocast client using bundled CIE. Take each payload configuration
once and exclude the first ten frames per launch. Across all 16 cases the
median of median ratios was 0.59× and the median of p95 ratios was 0.77×.
Excluding the three ordinary CPU Image rows gives 0.54× and 0.70×.
Twelve of these 13 cases met both targets. The 4 MiB shared Image at 10 Hz
missed p95 at 1.33×. The private CPU Image at that rate took 5.41× and
5.22×. In the separate 1 MiB cloud fixture at 50 Hz, time to a readable
view with a publisher loan was 1.18× and 0.85× with CIE, 1.28× and 1.28×
single-threaded. These results include executor and waiting behavior.

## Coverage and exclusions

Run `python3 -B qualification/performance/matched/check.py --updated` from
the checkout root. It verifies the [attempts](attempts.jsonl), recomputes
[summary.csv](summary.csv) from [launches.csv](launches.csv) and checks
the ratio arithmetic. Raw frames and the host installation remain external.

All 148 configurations qualified. Of 1,323 launches, 1,314 passed on
the first pass. The first recovery pass recovered all nine remaining
measurements. Four attempts hit the application memory guard and a further
[three launches](deferred.json) waited for requalification after the same
guard fired. A Zenoh SHM crop run exceeded the paired loopback traffic
limit. A process in the Cyclone DDS single-threaded cloud run exited with
SIGSEGV during shutdown. Its cause remains unresolved. The retry supplies
a timing sample but does not erase that failure.

Accepted workloads reported zero physical reads, writes and UDP errors.
The checks cover monitored processes. Other host activity was possible.
