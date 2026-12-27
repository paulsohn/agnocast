#!/usr/bin/env bash
# Run inside a disposable Lyrical guest with its own matching driver.
set -eo pipefail
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_HOOK=/libagnocast_heaphook.so
export RMW_IMPLEMENTATION=rmw_agnocast OPENBLAS_NUM_THREADS=1
test "$(cat /sys/module/agnocast/srcversion)" = "$(cat /driver.id)"
LD_PRELOAD="$AGNOCAST_HOOK" build/agnocast_transport/test_ipc | tee /logs/transport.log
check=install/rmw_agnocast/lib/rmw_agnocast/check_runtime
grep -Fxq 'Deferred history returned exactly once after the final loan' /logs/transport.log
LD_PRELOAD="$AGNOCAST_HOOK" "$check" --json --require-deferred-history | tee /logs/runtime.json
# All paths in this CTest file are absolute. Keep test output off the read-only source mount.
cp build/rmw_agnocast/test/CTestTestfile.cmake /logs/
ctest --test-dir /logs -j1 --output-on-failure --no-tests=error --output-junit /logs/tests.xml
python3 - /logs/tests.xml /contracts <<'PY'
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

expected = set(Path(sys.argv[2]).read_text().splitlines())
expected.update({"init_options", "context_lifecycle", "queue_expiry", "queue_loans", "queue_all", "queue_last"})
expected.update({"admission_single", "admission_multi", "admission_events"})
expected.update({"graph_churn", "late_reply", "unsupported", "shared_layout"})
cases = list(ET.parse(sys.argv[1]).iter("testcase"))
names = {case.attrib["name"] for case in cases}
if len(names) != len(cases) or expected - names:
    sys.exit(f"Duplicate tests or missing contracts: {sorted(expected - names)}")
for case in cases:
    if case.get("status") != "run" or any(case.find(tag) is not None for tag in ("skipped", "error", "failure")):
        sys.exit(f"Did not pass: {case.get('name')}")
print(f"Passed {len(cases)} tests including all {len(expected)} required contracts")
PY
