#!/usr/bin/env bash
# Use a disposable Lyrical guest with loopback up and the Pilot driver.
set -eo pipefail
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_HOOK=/libagnocast_heaphook.so OPENBLAS_NUM_THREADS=1
export EXPECTED_DRIVER_ID=$(cat /driver.id)
export CYCLONEDDS_URI='<CycloneDDS><Domain><General><Interfaces><NetworkInterface name="lo"/></Interfaces><AllowMulticast>false</AllowMulticast></General></Domain></CycloneDDS>'
: "${AGNOCAST_HOOK:?absolute path to the heap hook}"
: "${EXPECTED_DRIVER_ID:?srcversion of the guest module}"
test "$(cat /sys/module/agnocast/srcversion)" = "$EXPECTED_DRIVER_ID"
test -z "${LD_PRELOAD:-}"
test -z "${RMW_AGNOCAST_GATEWAY_CONFIG:-}"
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
out=$(mktemp -d)
trap 'cp -r "$out" /logs/gateway' EXIT
cp build/rmw_agnocast_gateway/CTestTestfile.cmake "$out/"
ctest --test-dir "$out" -j1 --output-on-failure --no-tests=error \
  --output-junit "$out/tests.xml"
python3 - "$out/tests.xml" <<'PY'
import sys
import xml.etree.ElementTree as ET

cases = list(ET.parse(sys.argv[1]).iter("testcase"))
expected = {"export_sender", "gateway_config", "gateway_discovery", "gateway_frames"}
if len(cases) != len(expected) or {c.get("name") for c in cases} != expected:
    sys.exit("Unexpected gateway contract inventory")
for case in cases:
    if case.get("status") != "run" or any(case.find(tag) is not None for tag in ("skipped", "failure", "error")):
        sys.exit(f"Did not pass: {case.get('name')}")
PY
RMW_IMPLEMENTATION=rmw_agnocast LD_PRELOAD="$AGNOCAST_HOOK" \
  python3 -u qualification/reliability/gateway/gateway_lifecycle.py
python3 -u qualification/reliability/gateway/discovery.py
# Even a one-second budget completes the entire first recording and recovery cycle.
python3 -u qualification/endurance/endurance.py --workspace "$PWD" --output "$out/cycle" --seconds 1
