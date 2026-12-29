#!/usr/bin/env bash
# Verify source reconstruction without a ROS installation or driver.
set -euo pipefail
universe=$(realpath "${1:?path to an autoware_universe clone containing 0.53.2}")
cd "$(dirname "$0")"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for variant in U P L B R V native graph graph-native motion; do
  python3 materialize.py "$universe" "$variant" "$out/$variant"
done
(
  cd runner
  python3 restore.py
  cp campaign/previous.json "$out/"
  python3 - "$out" <<'PY'
import hashlib
import json
from pathlib import Path
import subprocess
import sys

here = Path.cwd()
out = Path(sys.argv[1])
subprocess.run([sys.executable, here / "campaign/plan.py"], cwd=out, check=True)
if hashlib.sha256((out / "measure.json").read_bytes()).hexdigest() != "d26b1f9481b0569802d7b040fb22a9016cc0d46514386eb606bcef13fa9f870a":
    sys.exit("Campaign plan differs from the sealed input")
jobs = json.loads((out / 'measure.json').read_text())
road = json.loads((here / 'road-replay/measure.json').read_text())
if len(jobs) != 1275 or len(road) != 357 or sorted(road) != sorted(
        row for row in jobs if row[3].startswith('road-')):
    sys.exit('Unexpected job matrix')
PY
)
