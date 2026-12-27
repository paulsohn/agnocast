"""Render the archived latency comparisons as GitHub tables."""
import csv
import math
from collections import defaultdict
from pathlib import Path
from statistics import median

ROOT = Path(__file__).resolve().parents[1]
NAMES = {
    "coupled": "Original Agnocast client", "native": "Split Agnocast client",
    "p5": "Pilot 5", "route": "Pilot 5 CIE", "events": "Pilot 5 EventsCBG",
    "cyclone": "Cyclone DDS", "zenoh": "Zenoh", "zenoh_shm": "Zenoh SHM",
}


def rows(path):
    with (ROOT / path).open(newline="") as stream:
        yield from csv.DictReader(stream)


def add(runs, row, fields):
    number = int(row["round"])
    values = tuple(float(row[field]) for field in fields)
    if number in runs or not all(math.isfinite(x) and x > 0 for x in values):
        raise ValueError(f"Invalid or duplicate measurement: {row}")
    runs[number] = values


def cell(runs, baseline, first=1, absolute=False):
    if set(baseline) != set(range(first, first + 6)) or runs.keys() != baseline.keys():
        raise ValueError("Expected six matched rounds")
    values = []
    for i in range(len(baseline[first])):
        value = median(runs[n][i] if absolute else runs[n][i] / baseline[n][i] for n in runs)
        values.append(f"{value:,.2f}" if absolute else f"{value:.2f}×")
    return " / ".join(values)


def table(headers, body):
    yield "| " + " | ".join(headers) + " |"
    yield "| --- |" + " ---: |" * (len(headers) - 1)
    for row in body:
        yield "| " + " | ".join(row) + " |"
    yield ""


def composition():
    data = defaultdict(dict)
    for r in rows("pipeline/composition/timing.csv"):
        if r["test"] == "measure" and r["stage"] == "full_readable":
            add(data[r["layout"], r["arm"], r["mode"]], r, ("steady50", "steady95"))
    body = []
    for arm in ("coupled", "native", "p5", "cyclone", "zenoh", "zenoh_shm"):
        modes = ["view" if arm == "p5" else "plain"]
        if arm not in ("coupled", "native"):
            modes.append("ipc")
        for mode in modes:
            name = NAMES[arm] + (" views" if mode == "view" else "")
            setting = "N/A" if len(modes) == 1 else ("Enabled" if mode == "ipc" else "Disabled")
            row = [name, setting]
            for layout in ("separate", "process", "all"):
                if mode == "ipc" and layout == "separate":
                    row.append("—")
                else:
                    row.append(cell(data[layout, arm, mode], data[layout, "coupled", "plain"], 0))
            body.append(row)
    yield from table(["Stack", "rclcpp intra-process", "Separate", "Crop + sync", "All endpoints"], body)


def reference(case):
    if case.endswith(("-view", "-loan")):
        return case.rsplit("-", 1)[0] + "-plain"
    return case.replace("imageView-", "image-")


def case_name(case, metric, payload):
    if payload:
        kind, size, hz = case.split("-")
        if kind in ("image", "imageView"):
            variant = "shared view" if kind == "imageView" else "CPU"
            size = {"4194304": "4 MiB", "65536": "64 KiB"}[size]
            return f"Image {size}, {hz} Hz, {variant}"
        if kind == "imu":
            return f"IMU, {hz} Hz"
        name = "Path (short strings)" if kind == "pathShort" else kind.capitalize()
        return f"{name} {size}, {hz} Hz"
    if case.startswith("cloud-"):
        _, _, hz, variant = case.split("-")
        path = metric.replace("ipc/", "intra-process/").replace("/", " · ")
        return f"{hz} Hz · {variant} · {path}"
    if case.startswith("crop-"):
        _, layout, hz = case.split("-")
        return f"{layout.capitalize()}, {hz} Hz · {metric.lstrip('-')}"
    return case.split("-", 1)[1].capitalize() + " · " + metric


def broad():
    data = defaultdict(dict)
    cases = defaultdict(set)
    for r in rows("results/rounds-06d80e6.csv"):
        section, case, metric = r["section"], r["case"], r["metric"]
        if section == "record" or metric in ("cpu_s", "peak_child_kib", "loopback_bytes"):
            continue
        cases[section].add((case, metric))
        add(data[case, metric, r["arm"], r["statistic"]], r, ("value",))

    for section, category, title in (
        ("payload", "delivery", "Payload delivery"),
        ("payload", "total", "Payload total"),
        ("payload", "prepare", "Payload preparation"),
        ("graph", "crop", "Crop filters"),
        ("graph", "sync", "Three-LiDAR synchronization"),
        ("graph", "road", "Road replay"),
        ("graph", "cloud-cie", "Cloud with CIE"),
        ("graph", "cloud-single", "Cloud with a single thread"),
    ):
        payload = section == "payload"
        arms = ("route", "events") if payload else ("p5",)
        arms += ("native", "cyclone", "zenoh", "zenoh_shm")
        body = []
        for case, metric in sorted(cases[section]):
            matches = metric == category if payload else case.startswith(category + "-")
            if not matches:
                continue
            cases[section].remove((case, metric))
            ref = reference(case)
            label = case_name(case, metric, payload)
            row = [label]
            for arm in ("coupled", *arms):
                if ref != case and arm not in ("coupled", "route", "events", "p5"):
                    row.append("—")
                    continue
                ratios = []
                for stat in ("p50", "p95"):
                    baseline = data[ref, metric, "coupled", stat]
                    runs = data[case, metric, arm, stat] if arm != "coupled" else baseline
                    ratios.append(cell(runs, baseline, absolute=arm == "coupled"))
                row.append(" / ".join(ratios))
            body.append(row)
        if not body:
            raise ValueError(f"No rows for {title}")
        yield "## " + title
        yield ""
        yield from table(["Case", "Original (µs)", *(NAMES[a] for a in arms)], body)
    if any(cases.values()):
        raise ValueError(f"Unreported latency cases: {cases}")


def render():
    return INTRO + "\n".join(composition()) + NOTES + "\n".join(broad())


INTRO = """# Latency relative to the Original Agnocast client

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

"""

NOTES = """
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

"""

if __name__ == "__main__":
    print(render(), end="")
