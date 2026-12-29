# Qualifying the local middleware

Start with the [tutorial](../TUTORIAL.md) for ordinary use. This directory
is for reviewers who want to repeat the checks in an isolated VM. Its
COLCON_IGNORE keeps fixtures out of application builds. Select the
fixture directories explicitly when building tests.

For an offline check of loan ownership, see the [TLA+ models](loans/README.md).
They cover reader retention, Buffer transfer and shutdown during publication.

## Shared transport

The full test workspace includes **both** clients. Use a fresh checkout
mounted at /ws in a Lyrical build environment. Follow the tutorial through
schema setup. Also install build and test dependencies for the native
examples and gateway, including rosbag2 with MCAP support.

```bash
cd /ws
source /opt/ros/lyrical/setup.bash
rosdep install --ignore-src --from-paths src vendor examples --rosdistro lyrical
bash qualification/environment/build/split-build
bash qualification/environment/build/extra-build
```

The first script builds the RMW before adding the native client. Its
link check verifies that both resolve the extracted libagnocast.so and
that neither loads the other. The second adds the gateway, examples and
recovery and cache fixtures. Use an isolated colcon install and avoid
host symlinks in the guest workspace.

## Disposable guest

Run the following on an x86-64 Linux host with KVM, QEMU, static BusyBox,
cpio and kmod. Set these environment variables to absolute paths except
for the two identifiers. Obtain the expected identifiers independently
from the build and package records.

| Variable | Input |
|---|---|
| WS | Full workspace built at /ws, including this qualification directory |
| LYRICAL_ROOT | Matching root filesystem with /usr, /etc and /opt/ros/lyrical |
| KERNEL | Guest vmlinuz with 9p, virtio, mqueue and module support |
| MODULES | Uncompressed agnocast, netfs, 9pnet, 9pnet_virtio and 9p .ko files for that kernel |
| DRIVER_ID | Expected srcversion of the extended 3.0.0 driver |
| HOOK | [Source-built or packaged 3.0.0 heap hook](../TUTORIAL.md#prepare-the-300-heap-hook) |
| HOOK_SHA256 | Expected SHA-256 of that file |

Build the driver against the guest kernel headers using the
[tutorial](../TUTORIAL.md#build-and-load-the-pilot-driver). Stop before
loading it on the host. The [launcher](environment/vm/vm) boots a
3 GiB guest with four vCPUs and loopback only. It checks available host
memory and records input hashes. Use a fresh output path per invocation.
Run one mode at a time from the checkout root.

```bash
bash qualification/environment/vm/vm build/check-smoke smoke
cat build/check-smoke/status
grep -x VM_PASS build/check-smoke/console
```

The smoke mode also works with the tutorial overlay and no native client.
A successful command writes `passed` after guest shutdown and input checks.
Preserve the console, logs and manifest on failure. The guest never loads
a module on the host.

Continue with [reliability](reliability/README.md), then
[endurance](endurance/README.md). Review [benchmark sources](benchmark/README.md) and [timings](performance/README.md)
separately. VM timings are unsuitable for latency comparisons.
