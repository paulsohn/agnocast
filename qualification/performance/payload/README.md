# Payload measurements

In the [broad matrix](../results/rounds-06d80e6.csv), filter on
`section=payload`. The final two fields of a case identify its size
parameter and rate in Hz. Image uses bytes and Path uses poses.
Delivery starts immediately before publication. Preparation covers
producer work before that point. Total includes both. Latencies are in
microseconds. CPU time and loopback traffic have separate rows.

* `route` uses Pilot 5 with standalone CIE. `events` uses EventsCBGExecutor.
* `coupled` uses the original Agnocast client and `native` the split client.
  Both use the same extended driver as Pilot 5.
* `cyclone`, `zenoh` and `zenoh_shm` are separate ROS middleware configurations.

Compare the explicit `imageView` to the same size `image` in the controls.
Keep the Pilot 5 ordinary Image path separate. A consumer needing mutable
private bytes must account for any copy after the first readable view.

The final paired check used 60 samples per payload launch and discarded
the first ten for timing. The first Image can establish the connection.
Each subsequent Image had to match the expected storage identity.
