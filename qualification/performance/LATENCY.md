# Latency relative to the Original Agnocast client

Each cell shows **median / p95**. Read **1.20× / 1.05×** as 20% longer
median latency and 5% longer p95 than the Original (coupled) Agnocast client.
Lower is faster. For each percentile, divide the tested time by the original
client’s time in the same round, then take the median of six ratios.
Both Agnocast clients ran on the extended pilot driver.

[Composition](#three-lidar-composition) · [Delivery](#payload-delivery) ·
[Total](#payload-total) · [Preparation](#payload-preparation) ·
[Crop](#crop-filters) · [Synchronization](#three-lidar-synchronization) ·
[Road](#road-replay) · [Cloud with CIE](#cloud-with-cie) ·
[Single-thread cloud](#cloud-with-a-single-thread)

These laptop measurements used `06d80e6` before the final rclcpp lifetime
fixes. See the [final paired check](../../EVALUATION.md#what-changed-in-the-final-build)
for the narrower comparison of Pilot 5 revisions.

## Three-LiDAR composition

Each column uses the original client **in that same process layout**.
These are steady complete groups, timed to first readable bytes.
See [absolute times and layout definitions](pipeline/README.md#complete-groups-first-readable-bytes)
and [per-launch data](pipeline/composition/timing.csv). Enabling rclcpp
intra-process communication can bypass middleware for local deliveries.
The separate-process layout has no such variant.

| Stack | rclcpp intra-process | Separate | Crop + sync | All endpoints |
| --- | ---: | ---: | ---: | ---: |
| Original Agnocast client | N/A | 1.00× / 1.00× | 1.00× / 1.00× | 1.00× / 1.00× |
| Split Agnocast client | N/A | 0.99× / 0.99× | 1.00× / 0.97× | 1.00× / 1.00× |
| Pilot 5 views | Disabled | 1.35× / 1.10× | 1.32× / 1.19× | 1.53× / 1.06× |
| Pilot 5 | Enabled | — | 1.40× / 1.30× | 1.76× / 1.08× |
| Cyclone DDS | Disabled | 2.30× / 1.64× | 1.98× / 1.56× | 2.20× / 1.17× |
| Cyclone DDS | Enabled | — | 1.92× / 1.53× | 1.40× / 0.79× |
| Zenoh | Disabled | 2.15× / 1.53× | 1.90× / 1.52× | 1.60× / 0.89× |
| Zenoh | Enabled | — | 1.88× / 1.50× | 1.35× / 0.77× |
| Zenoh SHM | Disabled | 1.77× / 1.47× | 1.66× / 1.36× | 1.58× / 0.86× |
| Zenoh SHM | Enabled | — | 1.60× / 1.78× | 1.36× / 0.76× |

## Reading the broad campaign

The remaining tables use [the broad campaign](results/rounds-06d80e6.csv),
separate from the composition study. **Original (µs)** gives the original
client’s absolute median and p95 in microseconds, each summarized across
six runs. All other columns are ratios. A dash means that variant was
not run for that stack. Recording trials have no original client baseline.

- [Payload](payload/README.md) cases include the publication rate. Delivery
  excludes preparation. Total includes it. The shared Image view (`imageView`) uses the same-size
  `image` control. Compare the other stacks on the matching CPU row. CIE means Callback Isolated Executor. EventsCBG means
  EventsCBGExecutor.
- Crop `-tap` is the additional branch. Synchronization `full` includes
  complete groups and `partial` includes timed-out groups. Road `readable`
  and `private` measure the handoff. Tracker time includes processing.
- Cloud names include the rate in Hz. `ready` ends at readable access and
  `copy` at completion of a private copy. Both start at the source.
  Each `loan` or `view` variant uses the `plain` separate-reader baseline at
  the same rate. Grouped ROS runs use rclcpp intra-process communication
  for local readers. The mixed recorder runs separately. The CSV calls the
  single local reader `ipc/reader`. Agnocast clients use their own transport.

## Payload delivery

| Case | Original (µs) | Pilot 5 CIE | Pilot 5 EventsCBG | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Image 4 MiB, 10 Hz, CPU | 78.83 / 92.33 | 3.58× / 3.62× | 4.24× / 4.34× | 0.97× / 1.00× | 35.67× / 34.62× | 27.19× / 26.36× | 12.77× / 12.08× |
| Image 4 MiB, 50 Hz, CPU | 79.08 / 89.99 | 3.38× / 3.45× | 3.85× / 3.93× | 0.99× / 0.99× | 33.69× / 31.27× | 26.82× / 27.66× | 12.57× / 11.71× |
| Image 64 KiB, 50 Hz, CPU | 95.86 / 117.83 | 1.52× / 1.37× | 1.90× / 1.69× | 1.19× / 1.01× | 3.30× / 2.91× | 3.96× / 3.45× | 3.26× / 3.30× |
| Image 4 MiB, 10 Hz, shared view | 78.83 / 92.33 | 1.42× / 1.38× | 2.00× / 1.82× | — | — | — | — |
| Image 4 MiB, 50 Hz, shared view | 79.08 / 89.99 | 1.35× / 1.39× | 2.07× / 2.01× | — | — | — | — |
| IMU, 10 Hz | 101.15 / 115.21 | 1.29× / 1.30× | 1.53× / 1.62× | 0.97× / 0.96× | 2.06× / 1.98× | 3.43× / 3.23× | 3.56× / 3.33× |
| IMU, 50 Hz | 111.22 / 119.57 | 1.28× / 1.25× | 1.50× / 1.46× | 0.87× / 0.93× | 1.78× / 1.90× | 3.25× / 3.35× | 3.18× / 3.24× |
| Lane 128, 50 Hz | 88.13 / 117.26 | 1.35× / 1.30× | 1.81× / 1.77× | 1.18× / 1.14× | 3.61× / 2.95× | 4.11× / 3.52× | 3.97× / 3.67× |
| Lane 512, 50 Hz | 96.51 / 115.45 | 1.36× / 1.20× | 1.63× / 1.59× | 1.05× / 1.02× | 5.60× / 5.22× | 4.84× / 4.38× | 4.05× / 4.07× |
| Path 512, 10 Hz | 81.07 / 97.91 | 1.65× / 1.42× | 1.94× / 1.85× | 1.01× / 1.04× | 7.13× / 6.37× | 5.57× / 4.99× | 5.15× / 4.42× |
| Path 512, 50 Hz | 108.58 / 118.59 | 1.09× / 1.10× | 1.21× / 1.32× | 0.79× / 0.85× | 5.14× / 5.27× | 3.91× / 3.86× | 3.83× / 3.83× |
| Path (short strings) 512, 50 Hz | 99.86 / 116.12 | 1.24× / 1.29× | 1.50× / 1.63× | 0.79× / 0.79× | 5.00× / 4.99× | 3.26× / 3.85× | 3.90× / 3.91× |
| Scalar 8, 10 Hz | 109.02 / 117.32 | 1.20× / 1.26× | 1.53× / 1.62× | 0.97× / 0.99× | 1.71× / 1.88× | 3.26× / 3.33× | 3.07× / 3.36× |
| Scalar 8, 50 Hz | 97.54 / 118.06 | 1.14× / 1.24× | 1.69× / 1.52× | 1.05× / 0.93× | 2.26× / 1.97× | 3.39× / 3.06× | 3.19× / 3.24× |
| Trajectory 128, 50 Hz | 109.05 / 116.21 | 1.29× / 1.33× | 1.50× / 1.67× | 0.90× / 0.96× | 2.27× / 2.18× | 3.27× / 3.38× | 3.42× / 3.59× |
| Trajectory 512, 50 Hz | 86.65 / 99.91 | 1.50× / 1.50× | 1.65× / 1.72× | 1.30× / 1.16× | 3.47× / 3.37× | 4.55× / 4.44× | 4.61× / 4.42× |

## Payload total

| Case | Original (µs) | Pilot 5 CIE | Pilot 5 EventsCBG | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Image 4 MiB, 10 Hz, CPU | 237.85 / 269.58 | 1.94× / 1.92× | 2.16× / 2.22× | 1.02× / 1.09× | 12.51× / 12.58× | 9.69× / 9.95× | 4.96× / 5.03× |
| Image 4 MiB, 50 Hz, CPU | 238.02 / 276.70 | 1.85× / 1.78× | 2.02× / 1.97× | 0.99× / 0.98× | 11.92× / 10.87× | 9.38× / 9.68× | 4.83× / 4.48× |
| Image 64 KiB, 50 Hz, CPU | 102.70 / 124.97 | 1.61× / 1.46× | 1.96× / 1.79× | 1.18× / 1.01× | 3.19× / 2.84× | 3.82× / 3.36× | 3.18× / 3.22× |
| Image 4 MiB, 10 Hz, shared view | 237.85 / 269.58 | 1.18× / 1.17× | 1.40× / 1.37× | — | — | — | — |
| Image 4 MiB, 50 Hz, shared view | 238.02 / 276.70 | 1.17× / 1.15× | 1.40× / 1.40× | — | — | — | — |
| IMU, 10 Hz | 104.51 / 118.64 | 1.37× / 1.39× | 1.59× / 1.68× | 0.97× / 0.97× | 2.07× / 1.99× | 3.39× / 3.20× | 3.52× / 3.30× |
| IMU, 50 Hz | 114.55 / 123.01 | 1.34× / 1.32× | 1.57× / 1.52× | 0.87× / 0.94× | 1.80× / 1.91× | 3.23× / 3.32× | 3.16× / 3.21× |
| Lane 128, 50 Hz | 97.78 / 128.20 | 1.40× / 1.36× | 1.83× / 1.77× | 1.17× / 1.13× | 3.43× / 2.84× | 3.85× / 3.32× | 3.76× / 3.47× |
| Lane 512, 50 Hz | 116.60 / 139.72 | 1.33× / 1.22× | 1.57× / 1.57× | 1.07× / 1.00× | 4.78× / 4.52× | 4.05× / 3.79× | 3.61× / 3.55× |
| Path 512, 10 Hz | 99.53 / 119.58 | 1.65× / 1.45× | 1.89× / 1.81× | 0.97× / 1.01× | 6.08× / 5.41× | 4.78× / 4.28× | 4.30× / 3.91× |
| Path 512, 50 Hz | 124.88 / 139.87 | 1.14× / 1.15× | 1.25× / 1.33× | 0.83× / 0.85× | 4.64× / 4.50× | 3.56× / 3.50× | 3.53× / 3.31× |
| Path (short strings) 512, 50 Hz | 107.75 / 124.68 | 1.29× / 1.39× | 1.54× / 1.66× | 0.81× / 0.83× | 4.74× / 4.75× | 3.12× / 3.69× | 3.72× / 3.74× |
| Scalar 8, 10 Hz | 112.99 / 120.54 | 1.27× / 1.33× | 1.59× / 1.68× | 0.97× / 0.99× | 1.72× / 1.94× | 3.23× / 3.26× | 3.05× / 3.29× |
| Scalar 8, 50 Hz | 100.65 / 121.34 | 1.21× / 1.30× | 1.76× / 1.57× | 1.05× / 0.93× | 2.25× / 1.97× | 3.37× / 3.03× | 3.16× / 3.21× |
| Trajectory 128, 50 Hz | 113.70 / 120.89 | 1.37× / 1.43× | 1.56× / 1.72× | 0.91× / 0.96× | 2.25× / 2.17× | 3.23× / 3.33× | 3.37× / 3.53× |
| Trajectory 512, 50 Hz | 92.44 / 105.54 | 1.55× / 1.57× | 1.71× / 1.77× | 1.28× / 1.15× | 3.35× / 3.29× | 4.37× / 4.32× | 4.44× / 4.28× |

## Payload preparation

| Case | Original (µs) | Pilot 5 CIE | Pilot 5 EventsCBG | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Image 4 MiB, 10 Hz, CPU | 158.13 / 192.54 | 1.06× / 1.07× | 1.09× / 1.12× | 1.02× / 1.08× | 1.04× / 1.01× | 1.05× / 1.10× | 1.09× / 1.04× |
| Image 4 MiB, 50 Hz, CPU | 162.91 / 203.87 | 1.04× / 1.05× | 1.05× / 1.03× | 1.00× / 1.01× | 0.85× / 0.88× | 0.99× / 0.94× | 0.99× / 0.93× |
| Image 64 KiB, 50 Hz, CPU | 6.97 / 8.22 | 2.91× / 2.64× | 2.94× / 2.87× | 1.04× / 1.09× | 1.86× / 1.75× | 1.85× / 1.78× | 1.77× / 1.85× |
| Image 4 MiB, 10 Hz, shared view | 158.13 / 192.54 | 1.08× / 1.03× | 1.08× / 0.99× | — | — | — | — |
| Image 4 MiB, 50 Hz, shared view | 162.91 / 203.87 | 1.06× / 1.03× | 1.04× / 1.05× | — | — | — | — |
| IMU, 10 Hz | 3.34 / 3.78 | 3.59× / 3.55× | 3.58× / 3.48× | 1.00× / 0.97× | 2.23× / 2.16× | 2.29× / 2.26× | 2.29× / 2.23× |
| IMU, 50 Hz | 3.35 / 4.03 | 3.50× / 3.32× | 3.52× / 3.25× | 1.01× / 1.00× | 2.20× / 2.07× | 2.30× / 2.20× | 2.42× / 2.15× |
| Lane 128, 50 Hz | 9.54 / 12.63 | 1.90× / 1.60× | 1.93× / 1.73× | 1.00× / 0.97× | 1.55× / 2.29× | 1.40× / 1.20× | 1.66× / 1.43× |
| Lane 512, 50 Hz | 20.75 / 29.70 | 1.42× / 1.34× | 1.41× / 1.37× | 1.00× / 0.95× | 1.14× / 1.10× | 1.05× / 0.86× | 1.14× / 0.99× |
| Path 512, 10 Hz | 15.98 / 18.68 | 1.55× / 1.49× | 1.53× / 1.51× | 1.00× / 0.99× | 1.22× / 1.20× | 1.21× / 1.18× | 1.23× / 1.20× |
| Path 512, 50 Hz | 15.85 / 20.68 | 1.54× / 1.44× | 1.54× / 1.38× | 0.99× / 0.92× | 1.21× / 1.04× | 1.20× / 1.16× | 1.27× / 1.08× |
| Path (short strings) 512, 50 Hz | 7.86 / 9.05 | 2.00× / 2.00× | 2.09× / 2.07× | 1.05× / 1.09× | 1.49× / 1.47× | 1.49× / 1.51× | 1.52× / 1.48× |
| Scalar 8, 10 Hz | 3.18 / 3.59 | 3.54× / 3.50× | 3.65× / 3.64× | 0.98× / 0.97× | 2.12× / 2.08× | 2.12× / 2.08× | 2.17× / 2.06× |
| Scalar 8, 50 Hz | 3.04 / 3.48 | 3.63× / 3.45× | 3.75× / 3.50× | 1.01× / 1.00× | 2.24× / 2.16× | 2.22× / 2.14× | 2.15× / 2.08× |
| Trajectory 128, 50 Hz | 4.40 / 5.13 | 2.97× / 3.25× | 2.96× / 3.45× | 0.95× / 1.00× | 1.92× / 1.92× | 1.97× / 1.94× | 1.95× / 1.90× |
| Trajectory 512, 50 Hz | 5.82 / 6.88 | 2.45× / 2.37× | 2.41× / 2.27× | 0.97× / 0.98× | 1.69× / 1.62× | 1.66× / 1.60× | 1.73× / 1.61× |

## Crop filters

| Case | Original (µs) | Pilot 5 | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Branched, 10 Hz · tap | 426.31 / 655.49 | 1.42× / 1.05× | 1.03× / 1.00× | 3.43× / 2.38× | 2.82× / 2.05× | 2.36× / 1.71× |
| Branched, 10 Hz · delivery | 728.18 / 1,053.41 | 1.28× / 1.01× | 0.97× / 1.01× | 2.64× / 1.97× | 2.47× / 1.87× | 2.13× / 1.57× |
| Branched, 50 Hz · tap | 414.77 / 636.33 | 1.18× / 1.03× | 1.01× / 0.96× | 3.29× / 2.46× | 2.39× / 2.12× | 2.39× / 1.76× |
| Branched, 50 Hz · delivery | 687.47 / 1,033.01 | 1.11× / 1.00× | 0.98× / 1.02× | 2.66× / 2.04× | 1.97× / 1.75× | 2.14× / 1.58× |
| Straight, 10 Hz · delivery | 408.01 / 647.83 | 1.46× / 1.05× | 1.05× / 1.00× | 3.19× / 2.25× | 3.01× / 2.02× | 2.52× / 1.71× |
| Straight, 50 Hz · delivery | 421.66 / 651.08 | 1.37× / 1.04× | 1.03× / 1.06× | 2.97× / 2.23× | 2.80× / 2.07× | 2.28× / 1.67× |

## Three-LiDAR synchronization

| Case | Original (µs) | Pilot 5 | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Fast · all | 22,482.44 / 42,381.14 | 1.01× / 1.00× | 1.00× / 1.00× | 1.05× / 1.02× | 1.03× / 1.01× | 1.00× / 1.00× |
| Fast · full | 2,604.02 / 3,502.00 | 1.09× / 1.02× | 1.02× / 1.02× | 1.45× / 1.19× | 1.24× / 1.14× | 0.95× / 0.88× |
| Fast · partial | 41,674.33 / 42,476.33 | 1.01× / 1.00× | 1.00× / 1.00× | 1.03× / 1.02× | 1.02× / 1.01× | 1.01× / 1.00× |
| Nominal · all | 22,491.42 / 42,350.65 | 1.02× / 1.00× | 1.00× / 1.00× | 1.03× / 1.01× | 1.01× / 1.00× | 1.00× / 1.00× |
| Nominal · full | 2,565.85 / 3,446.69 | 1.25× / 1.16× | 1.00× / 1.03× | 1.27× / 1.10× | 1.17× / 0.96× | 0.96× / 0.83× |
| Nominal · partial | 41,724.14 / 42,397.29 | 1.01× / 1.01× | 1.00× / 1.00× | 1.02× / 1.01× | 1.02× / 1.01× | 1.01× / 1.00× |
| Pressure · all | 338,659.05 / 578,762.38 | 1.01× / 1.01× | 1.00× / 1.00× | 1.02× / 1.01× | 1.01× / 1.01× | 1.10× / 1.06× |
| Pressure · full | 325,999.88 / 554,620.12 | 1.01× / 1.01× | 1.00× / 1.00× | 1.02× / 1.01× | 1.01× / 1.01× | 1.10× / 1.06× |
| Pressure · partial | 351,318.22 / 579,925.76 | 1.01× / 1.01× | 1.00× / 1.00× | 1.02× / 1.01× | 1.01× / 1.01× | 1.09× / 1.06× |
| Regions · all | 22,484.07 / 42,392.59 | 1.02× / 1.01× | 1.00× / 1.00× | 1.05× / 1.02× | 1.04× / 1.01× | 1.02× / 1.00× |
| Regions · full | 2,543.20 / 3,503.40 | 1.25× / 1.09× | 1.05× / 0.99× | 1.49× / 1.25× | 1.34× / 1.18× | 1.00× / 1.00× |
| Regions · partial | 41,755.48 / 42,443.07 | 1.01× / 1.00× | 1.00× / 1.00× | 1.03× / 1.02× | 1.02× / 1.02× | 1.01× / 1.00× |

## Road replay

| Case | Original (µs) | Pilot 5 | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Coarse · cloud | 9,275.49 / 13,447.20 | 0.75× / 0.90× | 1.00× / 1.03× | 2.14× / 1.71× | 1.16× / 0.93× | 0.89× / 0.84× |
| Coarse · cluster | 25,289.11 / 29,211.94 | 0.91× / 0.96× | 1.00× / 1.02× | 1.42× / 1.33× | 1.06× / 0.99× | 0.96× / 0.94× |
| Coarse · private | 2,946.21 / 7,942.30 | 1.07× / 0.98× | 1.00× / 1.06× | 4.27× / 1.94× | 2.41× / 1.09× | 1.76× / 1.00× |
| Coarse · readable | 2,819.67 / 7,453.62 | 1.09× / 0.95× | 0.99× / 1.06× | 4.42× / 2.05× | 2.52× / 1.15× | 1.82× / 1.04× |
| Coarse · tracker | 28,898.76 / 32,324.05 | 0.92× / 0.97× | 1.00× / 1.03× | 1.37× / 1.32× | 1.05× / 1.00× | 0.97× / 0.98× |
| Fine · cloud | 7,327.50 / 10,423.70 | 0.77× / 0.95× | 0.98× / 0.98× | 2.07× / 1.65× | 1.15× / 0.96× | 0.90× / 0.87× |
| Fine · cluster | 49,781.31 / 53,614.72 | 0.97× / 0.99× | 1.00× / 1.00× | 1.15× / 1.14× | 1.02× / 0.99× | 0.98× / 0.98× |
| Fine · private | 2,304.29 / 6,177.15 | 1.11× / 1.11× | 1.00× / 0.96× | 4.11× / 1.87× | 2.35× / 1.11× | 1.73× / 1.04× |
| Fine · readable | 2,197.04 / 5,999.02 | 1.12× / 1.04× | 1.00× / 0.96× | 4.28× / 1.91× | 2.44× / 1.13× | 1.80× / 1.05× |
| Fine · tracker | 52,604.21 / 56,367.03 | 0.97× / 0.98× | 1.00× / 0.99× | 1.14× / 1.13× | 1.02× / 1.00× | 0.99× / 0.98× |

## Cloud with CIE

| Case | Original (µs) | Pilot 5 | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 Hz · group · fanout · reader · copy | 126.13 / 156.64 | 1.10× / 1.09× | 1.01× / 1.06× | 0.87× / 0.87× | 0.83× / 0.96× | 0.86× / 0.79× |
| 10 Hz · group · fanout · reader · ready | 77.21 / 101.85 | 1.00× / 1.06× | 1.01× / 1.07× | 0.71× / 0.75× | 0.65× / 0.71× | 0.67× / 0.57× |
| 10 Hz · group · fanout · second · copy | 128.13 / 163.62 | 1.05× / 1.02× | 1.01× / 1.01× | 0.82× / 0.86× | 0.83× / 0.87× | 0.81× / 0.69× |
| 10 Hz · group · fanout · second · ready | 81.95 / 109.83 | 0.93× / 0.98× | 1.02× / 1.00× | 0.65× / 0.71× | 0.60× / 0.61× | 0.61× / 0.53× |
| 10 Hz · group · intra-process · reader · copy | 109.53 / 139.03 | 1.01× / 1.01× | 0.98× / 1.06× | 0.90× / 0.87× | 0.79× / 0.75× | 0.80× / 0.82× |
| 10 Hz · group · intra-process · reader · ready | 70.51 / 92.08 | 1.02× / 1.03× | 0.96× / 1.03× | 0.79× / 0.79× | 0.66× / 0.64× | 0.70× / 0.70× |
| 10 Hz · group · mixed · reader · copy | 120.48 / 137.96 | 0.98× / 1.03× | 0.98× / 0.99× | 0.79× / 0.81× | 0.79× / 0.77× | 0.78× / 0.82× |
| 10 Hz · group · mixed · reader · ready | 66.49 / 80.96 | 1.08× / 1.08× | 0.98× / 0.99× | 0.78× / 0.73× | 0.74× / 0.74× | 0.73× / 0.73× |
| 10 Hz · group · mixed · recorder · copy | 123.14 / 153.31 | 2.56× / 7.79× | 1.00× / 0.99× | 7.61× / 7.19× | 6.91× / 7.45× | 4.49× / 4.25× |
| 10 Hz · group · mixed · recorder · ready | 72.36 / 85.49 | 3.79× / 8.22× | 1.00× / 0.96× | 12.41× / 11.58× | 11.26× / 12.55× | 7.09× / 6.88× |
| 10 Hz · loan · separate · reader · copy | 115.05 / 150.97 | 1.47× / 1.30× | — | — | — | — |
| 10 Hz · loan · separate · reader · ready | 76.06 / 91.44 | 1.60× / 1.58× | — | — | — | — |
| 10 Hz · plain · separate · reader · copy | 115.05 / 150.97 | 2.21× / 1.79× | 1.01× / 1.01× | 7.95× / 7.42× | 6.95× / 6.25× | 4.50× / 3.79× |
| 10 Hz · plain · separate · reader · ready | 76.06 / 91.44 | 2.86× / 2.53× | 0.99× / 1.03× | 11.43× / 11.54× | 10.29× / 9.98× | 6.54× / 6.00× |
| 10 Hz · view · separate · reader · copy | 115.05 / 150.97 | 1.79× / 1.54× | — | — | — | — |
| 10 Hz · view · separate · reader · ready | 76.06 / 91.44 | 2.12× / 1.96× | — | — | — | — |
| 50 Hz · group · fanout · reader · copy | 120.23 / 151.19 | 1.05× / 1.03× | 0.97× / 0.97× | 1.08× / 0.94× | 1.04× / 0.86× | 0.87× / 0.75× |
| 50 Hz · group · fanout · reader · ready | 70.86 / 102.07 | 0.97× / 0.97× | 1.01× / 0.96× | 0.92× / 0.79× | 0.84× / 0.73× | 0.71× / 0.57× |
| 50 Hz · group · fanout · second · copy | 129.71 / 163.01 | 0.92× / 1.05× | 1.02× / 1.00× | 0.83× / 0.92× | 0.76× / 0.69× | 0.80× / 0.70× |
| 50 Hz · group · fanout · second · ready | 82.69 / 109.94 | 0.83× / 0.93× | 1.06× / 1.00× | 0.65× / 0.74× | 0.60× / 0.52× | 0.62× / 0.53× |
| 50 Hz · group · intra-process · reader · copy | 107.00 / 124.51 | 1.04× / 1.08× | 1.01× / 0.97× | 0.88× / 0.89× | 0.82× / 0.80× | 0.80× / 0.80× |
| 50 Hz · group · intra-process · reader · ready | 68.65 / 82.89 | 1.02× / 1.08× | 1.02× / 0.95× | 0.79× / 0.84× | 0.70× / 0.68× | 0.71× / 0.71× |
| 50 Hz · group · mixed · reader · copy | 118.36 / 140.81 | 0.96× / 0.97× | 1.01× / 1.05× | 0.83× / 0.91× | 0.78× / 0.88× | 0.77× / 0.80× |
| 50 Hz · group · mixed · reader · ready | 68.86 / 83.29 | 1.03× / 1.03× | 1.01× / 0.99× | 0.80× / 0.82× | 0.68× / 0.80× | 0.70× / 0.67× |
| 50 Hz · group · mixed · recorder · copy | 123.06 / 158.29 | 2.51× / 7.03× | 1.01× / 1.03× | 7.11× / 5.95× | 6.60× / 6.14× | 4.57× / 3.94× |
| 50 Hz · group · mixed · recorder · ready | 71.04 / 85.84 | 3.69× / 7.16× | 1.00× / 0.94× | 11.73× / 10.47× | 10.86× / 10.25× | 7.36× / 6.67× |
| 50 Hz · loan · separate · reader · copy | 113.09 / 144.82 | 1.53× / 1.33× | — | — | — | — |
| 50 Hz · loan · separate · reader · ready | 73.74 / 92.28 | 1.65× / 1.48× | — | — | — | — |
| 50 Hz · plain · separate · reader · copy | 113.09 / 144.82 | 2.15× / 1.94× | 1.03× / 0.99× | 7.53× / 6.32× | 6.81× / 6.17× | 4.64× / 3.91× |
| 50 Hz · plain · separate · reader · ready | 73.74 / 92.28 | 2.74× / 2.61× | 1.02× / 1.06× | 11.07× / 9.62× | 10.20× / 9.12× | 6.82× / 6.02× |
| 50 Hz · view · separate · reader · copy | 113.09 / 144.82 | 1.86× / 1.62× | — | — | — | — |
| 50 Hz · view · separate · reader · ready | 73.74 / 92.28 | 2.15× / 1.92× | — | — | — | — |

## Cloud with a single thread

| Case | Original (µs) | Pilot 5 | Split Agnocast client | Cyclone DDS | Zenoh | Zenoh SHM |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 10 Hz · group · fanout · reader · copy | 114.46 / 134.44 | 4.66× / 4.20× | 1.00× / 1.01× | 4.64× / 4.21× | 4.59× / 4.36× | 4.58× / 4.19× |
| 10 Hz · group · fanout · reader · ready | 77.82 / 90.00 | 0.71× / 0.86× | 0.99× / 1.01× | 0.68× / 0.68× | 0.66× / 0.67× | 0.66× / 0.66× |
| 10 Hz · group · fanout · second · copy | 304.07 / 343.57 | 2.12× / 1.99× | 1.00× / 1.05× | 2.11× / 2.01× | 2.10× / 2.10× | 2.10× / 1.99× |
| 10 Hz · group · fanout · second · ready | 279.73 / 313.77 | 2.22× / 2.09× | 1.00× / 1.06× | 2.21× / 2.12× | 2.20× / 2.20× | 2.20× / 2.11× |
| 10 Hz · group · intra-process · reader · copy | 113.24 / 133.35 | 4.67× / 4.09× | 1.00× / 1.03× | 4.59× / 4.16× | 4.64× / 4.30× | 4.63× / 4.31× |
| 10 Hz · group · intra-process · reader · ready | 76.43 / 92.36 | 0.71× / 0.78× | 1.00× / 1.07× | 0.67× / 0.63× | 0.67× / 0.66× | 0.67× / 0.62× |
| 10 Hz · group · mixed · reader · copy | 119.00 / 141.63 | 5.57× / 5.23× | 0.99× / 1.00× | 13.74× / 12.32× | 5.21× / 4.92× | 1.94× / 1.84× |
| 10 Hz · group · mixed · reader · ready | 72.44 / 90.34 | 1.83× / 1.77× | 0.98× / 0.98× | 15.49× / 13.83× | 7.59× / 7.08× | 2.63× / 2.43× |
| 10 Hz · group · mixed · recorder · copy | 128.79 / 610.16 | 2.24× / 1.20× | 0.95× / 0.96× | 10.52× / 2.37× | 6.70× / 2.01× | 4.33× / 1.00× |
| 10 Hz · group · mixed · recorder · ready | 68.91 / 85.65 | 3.41× / 3.08× | 0.97× / 0.94× | 18.54× / 16.15× | 11.66× / 13.78× | 7.41× / 6.50× |
| 10 Hz · plain · separate · reader · copy | 100.57 / 135.29 | 11.52× / 9.50× | 0.99× / 1.06× | 17.72× / 14.19× | 7.82× / 6.92× | 5.04× / 4.07× |
| 10 Hz · plain · separate · reader · ready | 62.90 / 77.47 | 10.70× / 9.84× | 0.99× / 0.99× | 20.90× / 18.72× | 12.19× / 11.89× | 7.81× / 7.06× |
| 50 Hz · group · fanout · reader · copy | 46.00 / 62.31 | 10.86× / 9.17× | 1.02× / 1.12× | 11.39× / 8.88× | 11.07× / 9.15× | 11.42× / 9.10× |
| 50 Hz · group · fanout · reader · ready | 21.04 / 31.69 | 2.11× / 2.50× | 1.03× / 1.13× | 2.52× / 1.77× | 2.42× / 1.74× | 2.41× / 1.76× |
| 50 Hz · group · fanout · second · copy | 226.03 / 274.47 | 2.82× / 2.48× | 1.01× / 1.12× | 2.82× / 2.45× | 2.83× / 2.46× | 2.82× / 2.50× |
| 50 Hz · group · fanout · second · ready | 202.17 / 241.98 | 3.03× / 2.72× | 1.01× / 1.14× | 3.03× / 2.68× | 3.04× / 2.69× | 3.03× / 2.73× |
| 50 Hz · group · intra-process · reader · copy | 43.78 / 60.36 | 11.97× / 9.42× | 1.01× / 0.95× | 11.93× / 9.48× | 11.94× / 9.53× | 12.19× / 9.12× |
| 50 Hz · group · intra-process · reader · ready | 19.78 / 31.87 | 2.71× / 2.46× | 1.01× / 0.96× | 2.58× / 1.96× | 2.54× / 1.83× | 2.55× / 1.73× |
| 50 Hz · group · mixed · reader · copy | 54.92 / 72.29 | 11.70× / 9.52× | 0.99× / 0.96× | 13.32× / 11.27× | 10.92× / 9.55× | 4.14× / 3.50× |
| 50 Hz · group · mixed · reader · ready | 24.45 / 35.19 | 5.15× / 4.09× | 0.92× / 0.99× | 27.45× / 21.56× | 22.06× / 17.58× | 7.72× / 6.26× |
| 50 Hz · group · mixed · recorder · copy | 56.87 / 417.01 | 4.69× / 1.62× | 1.01× / 0.93× | 15.34× / 2.31× | 14.44× / 2.22× | 9.44× / 1.50× |
| 50 Hz · group · mixed · recorder · ready | 20.07 / 51.46 | 11.08× / 5.18× | 0.99× / 1.24× | 41.56× / 18.45× | 38.97× / 17.44× | 25.02× / 11.13× |
| 50 Hz · plain · separate · reader · copy | 45.36 / 81.17 | 23.44× / 15.82× | 0.96× / 0.89× | 37.61× / 22.48× | 17.13× / 11.14× | 11.30× / 7.00× |
| 50 Hz · plain · separate · reader · ready | 17.00 / 30.38 | 33.98× / 24.79× | 1.03× / 0.94× | 71.18× / 46.18× | 44.50× / 28.63× | 29.11× / 17.06× |
