"""Validate the retained December 30 matched-timeout replay without Docker."""
import csv
import hashlib
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "benchmark"))
from tools.campaign import summarize
from tools.io_guard import clean


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


plan = HERE / "measure.json"
metadata = json.loads((HERE / "provenance.json").read_text())
require(hashlib.sha256(plan.read_bytes()).hexdigest() == metadata["plan_sha256"], plan)
jobs = json.loads(plan.read_text())
records = list(map(json.loads, (HERE / "attempts.jsonl").read_text().splitlines()))
qualified = [r for r in records if r["phase"] == "qualify"]
require(len(qualified) == 148 and all(r["passed"] and clean(r["guard"]) for r in qualified), "qualification")
accepted = set()
for r in records:
    if r["phase"] not in ("measure", "retry", "retry-final"):
        continue
    i = r["index"]
    require(1 <= i <= len(jobs) and jobs[i-1] == r["job"], r)
    if r["passed"]:
        require(i not in accepted and clean(r["guard"]) and r["guard"].get("source_reads", 0) == 0, r)
        accepted.add(i)
require(len(accepted) == len(jobs) == 1323, "coverage")
with TemporaryDirectory() as tmp:
    dest = Path(tmp) / "summary.csv"
    summarize(HERE / "launches.csv", dest, extended=True)
    require(dest.read_text() == (HERE / "summary.csv").read_text(), "summary mismatch")

with (HERE / "summary.csv").open() as stream:
    table = {tuple(r[:6]): r[6:] for r in list(csv.reader(stream))[1:]}
with (HERE / "pilot6-native-latency.csv").open() as stream:
    ratios = list(csv.reader(stream))[1:]
require(len(ratios) == 660, "ratio count")
for row in ratios:
    b, case, start, arm, variant, metric, native, control, nv, comparison = row[:10]
    source = "payload" if b == "image" else b
    n, x, y, _ = table[b, case, start, arm, variant, metric]
    nr, u, v, _ = table[source, control, start, native, nv, metric]
    a, z = float(x)/float(u), float(y)/float(v)
    misses = "+".join(k for k, q in (("median", a), ("p95", z)) if q > 1.2) or "neither"
    require(row[10:] == [n, nr, x, u, str(round(a, 6)), y, v, str(round(z, 6)), misses], row)
print(f"Verified {len(accepted)} accepted launches, {len(table)} summary rows and {len(ratios)} ratios")
