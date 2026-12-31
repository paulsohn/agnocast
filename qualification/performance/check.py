"""Recompute the Pilot 6 summary from retained per-launch statistics."""
import csv
import json
from collections import defaultdict
from pathlib import Path
from statistics import median

HERE = Path(__file__).resolve().parent


def rows(name):
    with (HERE / name).open(newline="") as f:
        yield from csv.reader(f)


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def main():
    accepted = {}
    for line in (HERE / "road-attempts.jsonl").read_text().splitlines():
        attempt = json.loads(line)
        index = attempt["index"]
        previous = accepted.get(index)
        if previous:
            require(attempt["retry"] and previous["error"] and
                    previous["job"] == attempt["job"] and not previous["retry"], index)
        else:
            require(not attempt["retry"], index)
        require(not any(attempt["udp"][:3]), index)
        accepted[index] = attempt
    require(set(accepted) == set(range(1, 358)), "road manifest")
    valid = {tuple(map(str, a["job"])) for a in accepted.values()
             if not a["error"] and a["physical_bytes"] == 0}
    require(len(valid) == 357, "road reads or incomplete attempts")

    groups = defaultdict(dict)
    for campaign, name, expected in (("original", "nonroad-launches.csv", 1722),
                                     ("road-repeat", "road-launches.csv", 357)):
        cases = set()
        data = rows(name)
        next(data)
        for row in data:
            section, run, stack, case, app, start, metric, count, first, mid, tail = row
            cases.add(tuple(row[:6]))
            key = campaign, section, case, start, stack, app, metric
            require(run not in groups[key] and int(count) > 0, row)
            groups[key][run] = (float(mid), float(tail), float(first) if first else None)
        require(len(cases) == expected, name)
        if campaign == "road-repeat":
            require(cases == valid, "attempt identities")
        else:
            require(all(not row[3].startswith("road-") for row in cases), name)

    summary = rows("history/combined.csv")
    next(summary)
    for row in summary:
        group = groups.pop(tuple(row[:7]))
        values = [str(round(median(col), 5)) if None not in col else ""
                  for col in zip(*group.values())]
        require(row[7:] == [str(len(group)), *values], row)
    require(not groups, "missing aggregate rows")
    print("Verified 1,722 original and 357 replacement cases and their aggregates.")


if __name__ == "__main__":
    main()
