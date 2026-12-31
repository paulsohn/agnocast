"""Validate the retained matched-timeout replays without Docker."""
import argparse
import csv
import hashlib
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[1] / "benchmark"))
from tools.campaign import configuration, preflight, summarize
from tools.io_guard import clean


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--updated", action="store_true", help="Check the December 31 candidate")
args = parser.parse_args()
plan = HERE / "measure.json"
if args.updated:
    HERE = HERE.parent / "updated"
metadata = json.loads((HERE / "provenance.json").read_text())
require(hashlib.sha256(plan.read_bytes()).hexdigest() == metadata["plan_sha256"], plan)
jobs = json.loads(plan.read_text())
records = list(map(json.loads, (HERE / "attempts.jsonl").read_text().splitlines()))
selected = preflight(jobs)
qualified = set()
accepted = set()
for r in records:
    if r["phase"].startswith("qualify") and r["passed"]:
        require(1 <= r["index"] <= len(selected) and selected[r["index"]-1] == r["job"], r)
        require(clean(r["guard"]) and r["guard"].get("source_reads", 0) == 0, r)
        qualified.add(configuration(r["job"]))
        continue
    if r["phase"] == "traffic":
        accepted.remove(r["index"])
        continue
    if r["phase"] not in ("measure", "retry", "retry-final"):
        continue
    i = r["index"]
    require(1 <= i <= len(jobs) and jobs[i-1] == r["job"], r)
    if r["passed"]:
        require(i not in accepted and clean(r["guard"]) and r["guard"].get("source_reads", 0) == 0, r)
        require(configuration(r["job"]) in qualified, r)
        accepted.add(i)
require(len(qualified) == len(selected) == 148, "qualification")
require(len(accepted) == len(jobs) == 1323, "coverage")
archive = HERE / "history" if args.updated else HERE
with TemporaryDirectory() as tmp:
    dest = Path(tmp) / "summary.csv"
    summarize(HERE / "launches.csv", dest, extended=True)
    require(dest.read_text() == (archive / "summary.csv").read_text(), "summary mismatch")

with (archive / "summary.csv").open() as stream:
    table = {tuple(r[:6]): r[6:] for r in list(csv.reader(stream))[1:]}
with (archive / "pilot6-native-latency.csv").open() as stream:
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
