# Durable replay and initial publisher matching

The [application comparison](application/README.md) exposed two differences
between the iceoryx2 adapter and kernel-backed Pilot 6. Both involved a
late transient-local reader. The original tests and their timing and
message expectations are unchanged.

## What changed

- The adapter previously returned a subscription before the initial
  discovery scan completed. A second rosout subscriber saw zero matches
  even though the writer was present. Now the writer acknowledges its
  replay after enqueueing retained samples, including the empty case.
  The reader waits once for the initial snapshot with a 100 ms budget
  shared by all remote writers. This bounds the condition wait, excluding
  scheduling and lock contention. The separate local handshake still
  applies. An unresponsive writer can connect later. We never count an
  unconnected peer just to satisfy discovery.
- Rotating among ready writers could displace an older retained sample
  with a later publication when the reader had a two-sample budget.
  Durable writers now stamp a descriptor with Linux monotonic time under
  the publication lock. A multi-writer durable reader compares available
  queue heads before admission. The oldest wins. A displaced head keeps
  one CAL credit until delivery or shutdown. The reader restores the
  signaled edge when another writer wins. This costs a scan per admission
  across durable writers. No extra payload copy or descriptor space is
  needed. Volatile readers keep the rotating path without the initial
  replay wait.

This orders distinct timestamps visible at admission in a shared clock
domain. Tied timestamps, racing publications, unavailable credits and
writers joining after the deadline preclude a global ordering guarantee.
Matched counts still cap compatible graph counts by connected counts
without checking the intersection by identity. Both peers must use the
new handshake. The kernel driver, iceoryx2 library, RMW implementation and
public APIs are unchanged.

## Verification

Both transports passed [48 of 48 tests](application/replay.csv) under
Lyrical, including delayed rosout expiry and a loss count of exactly one
for bounded replay. We used the same probe executables and changed the
runtime library paths and device check for the kernel control. The control
used driver EC5AE9753A89A370697274E and the same transport and RMW builds
as the application comparison. The experimental container had no device.

The new interleaved case publishes six strings from writers B, A, A, C,
B, C. The first reader leaves after taking one sample. Two subsequent
readers must each receive all six in order. Both history tests passed 20
additional runs each per backend. Five rounds of the kernel-free
[mesh](ros/mesh.py) passed all 55 trials, including two active writers
replaying data while a third remained suspended. Five local history and
credit checks also passed.

Use the [contract setup](application/README.md#additional-checks) for
each backend with the new test sources. For Pilot 6 use its original
libraries, expose the device and omit AGNOCAST_IOX_ARCHIVE. Run

```bash
ctest --test-dir build/rmw_agnocast -j1 --output-on-failure
ctest --test-dir build/rmw_agnocast -R '^(history|interleaved)$' --repeat until-fail:20 --output-on-failure
```

The earlier application timings predate this fix. No new latency or
endurance claims follow from these contract checks.

The [post-fix comparison and 15-minute endurance run](application/replay/README.md)
repeat the application matrix and exercise persistent readers, churn,
retained sample ordering, crashes and final reclamation.
