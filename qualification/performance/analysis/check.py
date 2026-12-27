"""Recompute the selected ratios and verify all six-pair summary rows."""
import csv
from collections import defaultdict
from pathlib import Path
from statistics import median

RESULTS = Path(__file__).resolve().parents[1] / "results"


def rows(name):
    with (RESULTS / name).open(newline="") as stream:
        yield from csv.DictReader(stream)


def check_final():
    groups = defaultdict(dict)
    for row in rows("pairs-32fea6e.csv"):
        key = row["case"], row["metric"]
        number = int(row["pair"])
        if number in groups[key]:
            raise ValueError(f"Duplicate pair {number} for {key}")
        old, new = float(row["old"]), float(row["new"])
        if new / old != float(row["ratio"]):
            raise ValueError(f"Incorrect ratio for {key}")
        groups[key][number] = old, new, new / old

    for row in rows("comparison-32fea6e.csv"):
        key = row["case"], row["metric"]
        points = groups.pop(key)
        if sorted(points) != list(range(1, 7)):
            raise ValueError(f"Missing pair for {key}")
        old, new, ratios = zip(*points.values())
        expected = dict(pairs=6, old=median(old), new=median(new),
                        ratio=median(new) / median(old), paired_median=median(ratios),
                        slower=sum(r > 1 for r in ratios), minimum=min(ratios), maximum=max(ratios))
        for column, value in expected.items():
            if round(value, 5) != float(row[column]):
                raise ValueError(f"Mismatch for {key} in {column}")
    if groups:
        raise ValueError("Missing summary rows")


def paired_ratio(measurements, section, case, metric, stat, arm, control):
    reference = case.replace("imageView", "image")
    pilot = measurements[section, case, metric, stat, arm]
    other = measurements[section, reference, metric, stat, control]
    if sorted(pilot) != list(range(1, 7)) or pilot.keys() != other.keys():
        raise ValueError(f"Incomplete comparison for {case} against {control}")
    return median(pilot[i] / other[i] for i in pilot)


def assess_payloads(measurements):
    """Summarize per-case paired ratios without rounding before the 1.20× check."""
    cases = sorted({case for section, case, _, _, arm in measurements
                    if section == "payload" and arm == "route"})
    if len(cases) != 16:
        raise ValueError("Expected 16 payload configurations")
    for metric in ("delivery", "total"):
        for control in ("coupled", "cyclone", "zenoh", "zenoh_shm"):
            pairs = []
            for case in cases:
                ratios = []
                for stat in ("p50", "p95"):
                    ratios.append(paired_ratio(
                        measurements, "payload", case, metric, stat, "route", control))
                pairs.append(ratios)
            summary = [f"{median(col):.2f} ({min(col):.2f}–{max(col):.2f})"
                       for col in zip(*pairs)]
            count = sum(max(pair) <= 1.20 if control == "coupled" else max(pair) < 1
                        for pair in pairs)
            criterion = "within 1.20x" if control == "coupled" else "faster"
            print(metric, control, *summary, f"{count}/{len(cases)} {criterion} on both")


def compare():
    measurements = defaultdict(dict)
    for row in rows("rounds-06d80e6.csv"):
        key = tuple(row[k] for k in ("section", "case", "metric", "statistic", "arm"))
        number = int(row["round"])
        if number in measurements[key]:
            raise ValueError(f"Duplicate round for {key}")
        measurements[key][number] = float(row["value"])

    assess_payloads(measurements)
    controls = ("coupled", "native", "cyclone", "zenoh", "zenoh_shm")
    print("4 MiB Image at 50 Hz, median of run p50s (microseconds)")
    for arm, variant in (
        ("coupled", "image"), ("native", "image"), ("route", "imageView"),
        ("route", "image"), ("zenoh_shm", "image"),
    ):
        case = f"{variant}-4194304-50"
        runs = measurements["payload", case, "delivery", "p50", arm]
        if sorted(runs) != list(range(1, 7)):
            raise ValueError(f"Incomplete Image series for {case} and {arm}")
        print(arm, variant, f"{median(runs.values()):.2f}")

    print("Pilot time / control time", *controls)
    for section, case, metric, statistic, arm in (
        ("payload", "imageView-4194304-50", "delivery", "p50", "route"),
        ("payload", "path-512-50", "delivery", "p50", "route"),
        ("graph", "road-fine", "tracker", "p95", "p5"),
    ):
        ratios = [paired_ratio(measurements, section, case, metric, statistic, arm, control)
                  for control in controls]
        print(case, metric, statistic, *(f"{r:.5f}" for r in ratios))


if __name__ == "__main__":
    from relative import render

    if (RESULTS.parent / "LATENCY.md").read_text() != render():
        raise ValueError("Regenerate LATENCY.md with analysis/relative.py")
    print("Original Agnocast comparison tables match both archives")
    check_final()
    compare()
