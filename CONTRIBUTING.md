# Reviewing the rmw_agnocast pilot

This branch is an independent experiment. Please reply to the announcement
with pilot feedback or send a change against the fork's `rmw` branch.
For work on the original project, see the [AWF contribution guide](https://github.com/autowarefoundation/agnocast/blob/cf62796f7b4953001584307b28033b1d982bccff/CONTRIBUTING.md).

- Start with the [review questions](README.md#help-evaluate-the-pilot)
  or [inspect the changes to each upstream project](qualification/upstream/README.md).
- To check the published numbers without installing a driver, use the
  [offline checks](qualification/performance/README.md).
- For runtime tests, use a disposable VM as described in the
  [tutorial](TUTORIAL.md). Docker shares its host's kernel.
- Include your commit, ROS distribution, kernel and driver version,
  message type, executor, QoS, process layout and the smallest reproducer
  you can share. For latency reports include payload size, rate, ownership
  and timing boundaries. Remove private recordings and machine identifiers.

The inherited GitHub workflows may request upstream release labels.
Those checks do not qualify the pilot. Include the relevant
[verification steps](qualification/README.md) and any untested cases
in your review. Please keep changes to upstream projects separate from
pilot-specific changes.
