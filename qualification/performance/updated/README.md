# Pilot 6 measurement notes

The [evaluation](../../../EVALUATION.md) summarizes [latency relative to
Agnocast](pilot6-native-latency.csv). [Measurements by stack](../combined.csv)
include absolute values, rounds and campaign labels. See the
[offline verification instructions](../README.md) and [benchmark sources](../../benchmark/README.md).

## What was measured

The December 31 measurements used one AMD Ryzen 9 8940HX laptop running
Linux 7.0.0-44-generic, ROS 2 Lyrical in a container and the extended
Agnocast 3.0.0 driver. The [provenance](provenance.json) identifies the
candidate at `3780a283f` and the exact RMW and transport libraries.
The same candidate binaries were used in the focused runs.

For the full campaign all 148 configurations qualified. Of 1,323 launches,
1,314 passed on the first attempt. Four hit the memory guard, three waited
for requalification, one Zenoh SHM crop exceeded the loopback traffic
limit and a Cyclone DDS single-threaded cloud process exited with SIGSEGV
during shutdown. All nine retries completed. The shutdown cause remains
unresolved. Accepted launches had zero monitored physical reads, writes and
UDP errors. These checks cover the measured processes, not all host activity.

## Matched follow-ups

Each published ratio uses paired launches from one campaign.
The [shared Image rerun](../../benchmark/native_wait/adopted-results/image/README.md)
paired both native controls with both Pilot 6 executors. The assessment
uses `reserved-view`. The automatic `view` rows show the effect of omitting
the hint. The private CPU cases keep their original measurements.

The Lane publisher
loaded the generated storage visitor for both Pilot 6 executors.
The PointCloud2 probe required a real loan, explicit capacity reservation,
shared ownership on reception and identical payload addresses from frame
one. Each ordinary callback reused its own private verification vector.
The external recorder copied into independently owned memory, wrote MCAP,
and replayed every message for validation. The separate ROS bag trial
uses the standard command-line recorder.

All 56 Lane and 192 component blocks passed, including qualification and
warmup. The component measurements cover 128 groups of three layouts and
128 verified recordings. Each launch sends 60 frames. Steady statistics
exclude the first ten. In each frame, take the latest reader timestamp
before computing the launch median and p95. In component rows, `ready`
ends at readable access, `copy` at the private copy, and `end` after byte
verification and any recorder write call. No metric establishes disk durability.

The Original Agnocast client uses its bundled CIE with a 50 ms timeout in
the payload suite. The original PointCloud2 components use 1 ms to support
a 50 Hz ROS timer. The experimental [payload](../../benchmark/native_wait/receiver.patch)
and [component](../../benchmark/native_wait/component.patch) receivers start at
50 ms and shorten waits to 1 ms during recent traffic. In a single-threaded
container hosting the publishing timer, the receiver keeps the 1 ms limit.
That comparison cannot isolate adaptation. Independent recorder and
separate-process readers can still adapt. The full application campaign used the split native client with direct
construction. The [application follow-up](../../benchmark/native_wait/focused-results/README.md)
adds a split adaptive control. The [January 1 crop rerun](../../benchmark/native_wait/adopted-results/crop/README.md)
replaces earlier Pilot 6 baseline graph and B crop timings with measurements
of both endpoints and the filter using the intended shared path. Other
application variants remain separate controls.
