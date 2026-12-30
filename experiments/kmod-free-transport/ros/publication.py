"""Run from the sourced Lyrical overlay in a private IPC namespace."""
import os
from pathlib import Path
import statistics
import subprocess
import sys
import tempfile


def measure(binary, label, kind, readers, depth, period, warm, count):
    with tempfile.TemporaryDirectory(dir="/dev/shm") as tmp:
        root = Path(tmp)
        children = []
        try:
            for i in reversed(range(readers + 1)):
                args = [binary, kind, *map(str, (i, readers, depth, period, warm, count))]
                children.append(subprocess.Popen(args, cwd=root,
                                env=dict(os.environ, LD_PRELOAD=os.environ["AGNOCAST_HOOK"])))
            for child in reversed(children):
                if child.wait(timeout=20):
                    raise RuntimeError((label, child.args, child.returncode))
        finally:
            for child in children:
                if child.poll() is None:
                    child.kill()
                child.wait()
        times = []
        cpu = []
        for i in range(readers + 1):
            header, *rows = (root / f"stats{i}").read_text().splitlines()
            used, reads = map(int, header.split())
            if reads:
                raise RuntimeError((label, i, "physical reads", reads))
            cpu.append(used / (1000 * count))
            times.append([list(map(int, line.split())) for line in rows])
            if len(rows) != warm + count:
                raise RuntimeError("short delivery")
        publish, delivery, total = [], [], []
        for i, (start, send, end, addr) in enumerate(times[0]):
            if not addr or any(t[i][3] != addr for t in times[1:]):
                raise RuntimeError((label, i, "address mismatch"))
            if i >= warm:
                publish.append((end - send) / 1000)
                if readers:
                    arrival = max(t[i][2] for t in times[1:])
                    delivery.append((arrival - send) / 1000)
                    total.append((arrival - start) / 1000)

        def stats(values):
            if not values:
                return ["", ""]
            return [round(statistics.median(values), 3),
                    round(statistics.quantiles(values, n=100, method="inclusive")[94], 3)]

        if readers:
            delays = []
            for i in range(warm, warm + count):
                callbacks = [t[i][2] for t in times[1:]]
                delays.append(((min(callbacks) - times[0][i][1]) / 1000,
                               (max(callbacks) - min(callbacks)) / 1000))
            first, spread = zip(*delays)
            print("arrival", label, count, *stats(first), *stats(spread), sep=",", flush=True)

        if sys.argv[2] in ("pulse", "pulse16"):
            pulses = [list(map(int, line.split())) for line in
                      (root / "pulses").read_text().splitlines()]
            width = readers if pulses[0][2] else 1
            if len(pulses) != width * (warm + count):
                raise RuntimeError("incomplete notification trace")
            by_pid = {children[readers - r].pid: times[r] for r in range(1, readers + 1)}
            marks = []
            last_wins = first_wins = 0
            for i in range(warm, warm + count):
                writes = pulses[i * width:(i + 1) * width]
                send, end = times[0][i][1:3]
                if not send <= writes[0][0] <= writes[-1][1] <= end:
                    raise RuntimeError("invalid notification interval")
                if width == readers:
                    if {w[2] for w in writes} != set(by_pid):
                        raise RuntimeError("missing reader")
                    ordered = [by_pid[w[2]][i][2] for w in writes]
                    last_wins += ordered[-1] == max(ordered)
                    first_wins += ordered[0] == min(ordered)
                marks.append(((writes[0][0] - send) / 1000,
                              (writes[-1][0] - writes[0][0]) / 1000,
                              (writes[-1][1] - writes[0][0]) / 1000,
                              sum(b - a for a, b, _ in writes) / 1000))
            setup, gap, window, busy = zip(*marks)
            print("pulse", label, count, width, *stats(setup), *stats(gap),
                  *stats(window), *stats(busy), first_wins, last_wins, sep=",", flush=True)

        if sys.argv[2] == "trace":
            # Each process admits and takes the verified sequence in order.
            # For fan-out, follow the reader that received this sample last.
            marks = {}
            for i in range(1, readers + 1):
                pid = children[readers - i].pid
                marks[i] = [list(map(int, line.split())) for line in
                            (root / f"phase{pid}").read_text().splitlines()]
                if len(marks[i]) != warm + count:
                    raise RuntimeError("incomplete admission trace")
            phases = []
            for i in range(warm, warm + count):
                last = max(marks, key=lambda r: times[r][i][2])
                admission, selection, same = marks[last][i]
                send, callback = times[0][i][1], times[last][i][2]
                if not send <= admission <= selection <= callback:
                    raise RuntimeError("out-of-order trace")
                phases.append(((admission - send) / 1000, (selection - admission) / 1000,
                               (callback - selection) / 1000, same))
            a, b, c, same = zip(*phases)
            print("phase", label, count, *stats(a), *stats(b), *stats(c), sum(same),
                  sep=",", flush=True)

        print(label, count, *stats(publish), *stats(delivery), *stats(total),
              round(cpu[0], 3), round(sum(cpu[1:]), 3), round(sum(cpu), 3), sep=",", flush=True)


binary = Path(sys.argv[1]).resolve(strict=True)
if sys.argv[2] in ("all", "history"):
    for depth in (1, 256, 4096):
        measure(binary, f"retain-{depth}", "scalar", 0, depth, 0, depth+128, 8000)
if sys.argv[2] in ("all", "live", "check", "trace"):
    for kind, readers, period in (("scalar", 1, 2000), ("scalar", 4, 2000),
                                  ("path", 1, 5000), ("cloud", 1, 10000)):
        measure(binary, f"{kind}-{readers}", kind, readers, 8, period, 20,
                20 if sys.argv[2] == "check" else 2000000//period)

if sys.argv[2] == "deep":
    measure(binary, "deep-1", "retained", 1, 4096, 500, 4200, 2000)

if sys.argv[2] in ("pairs", "scale"):
    for readers in ((1, 4) if sys.argv[2] == "pairs" else (2, 8)):
        measure(binary, f"scalar-{readers}", "scalar", readers, 8, 2000, 20, 1000)

if sys.argv[2] in ("pulse", "wide"):
    for readers in (4, 8):
        measure(binary, f"scalar-{readers}", "scalar", readers, 8, 2000, 20, 1000)

if sys.argv[2] == "fanout":
    for readers in (1, 4, 8, 16):
        measure(binary, f"scalar-{readers}", "scalar", readers, 8, 2000, 20, 1000)
    measure(binary, "path-1", "path", 1, 8, 5000, 20, 400)
    measure(binary, "cloud-1", "cloud", 1, 8, 10000, 20, 200)

if sys.argv[2] == "pulse16":
    measure(binary, "scalar-16", "scalar", 16, 8, 2000, 20, 1000)
