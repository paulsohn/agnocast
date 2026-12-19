# Separating namespace turnover from PID reuse

The Linux 6.12 guest used the same driver sources as v0.1.0-pilot.3
(tree b940b908d82e1fdce522063bbbdb2571603f0485). The module binary
differs from the host build. Only the guest loaded test modules. The
fixture exercises registration and cleanup ioctls with no heap hook,
pool files, ROS clients or latency measurements. It checks which PID a
daemon would receive before constructing a name for shm_unlink.

## Observations on 19 December 2026

| Case | Pilot 3 | Prune | Lifetime |
| --- | ---: | ---: | ---: |
| Orderly cleanup, correct records / 10 | 10 | 10 | 10 |
| Fresh namespace, foreign records / 60 | 48 | 0 | 0 |
| Changing namespaces, rejected registrations / 450 | 128 | 0 | 0 |
| Delayed daemon recovered the exit | Yes | No | Yes |
| Replacement daemon recovered the exit | Yes | No | Yes |
| One namespace, rejected registrations / 450 | 240 | 0 | 241 |

In turnover, a child creates a private IPC namespace and registers as
an application. Its daemon polls once while that application is alive.
There are no earlier exits in this namespace. Any positive PID belongs
to a different lifetime. The daemon exits before its parent, leaving the
parent's record without a consumer. This reproduces the mechanism behind
the [container observation](../README.md) without requiring Docker.

Recycle and same have no daemon, with guest pid_max set to 512. Each
iteration registers one child, waits for its exit and sleeps 2 ms.
Only recycle creates a fresh IPC namespace each time. Counts depend on
the starting PID, allocation and worker timing. A rejection counts EINVAL
from ADD_PROCESS. These forced conditions reveal a lifecycle defect,
not its probability in production. The two daemon recovery cases delay
registration until after an exit or stop the first daemon before it
can poll, then register a replacement in the still-live namespace.

## Decision

Both patches are diagnostic experiments. Do not ship either.

* Prune removes exited records when no live participant remains. This
  discards legitimate work, including when an application exits before
  its forked daemon registers. Passing the reuse cases masks a pool leak.
* Lifetime retains a reference to the IPC namespace's POSIX message queue
  mount. Linux 6.12 clears its superblock private pointer on namespace
  teardown (ipc/namespace.c and ipc/mqueue.c). This lets a subsequent
  registration collect obsolete records. The mount reference distinguishes
  reused namespace addresses without retaining the namespace. This relies
  on kernel implementation details, requires POSIX mqueues and scans the
  process table on registration. The host 7.0.0-44 headers also built this
  module, but host runtime behavior is unverified. It still leaves pending
  records competing with new registrations in a live namespace.

The next design should separate live registration from pending cleanup.
Give each pool an identity independent of PID reuse, carry it through
mapping and unlink, and bound or reclaim abandoned cleanup records.
Test the interval after dequeue but before unlink with actual pools.
A driver-only admission change cannot make a reused PID-only name safe.
Repeat with both clients before considering pilot adoption.

## Replay

Use a fresh directory and a built x86-64 Linux kernel output tree with
bzImage, Module.symvers, module unloading, tracepoints, IPC namespaces,
POSIX mqueues, procfs, sysfs, devtmpfs and initramfs support. This run used
the existing kmod-capacity/out tree. Install static BusyBox, static C++
runtime libraries, CMake, cpio, patch and QEMU. From this source directory

    script=$PWD/run
    kernel=/path/to/kernel/output
    cd "$(mktemp -d)"
    bash "$script" "$kernel"

The runner copies the driver sources for each variant, builds serially,
and boots a networkless 768 MiB TCG guest. The guest reloads the driver
between cases. Compare result.txt to the saved transcript. A successful
runner exit means the experiment completed, including expected negative
observations. The test requires neither host module replacement nor host
PID limit changes.
