#!/usr/bin/env bash
set -eo pipefail
[[ $$ -ne 1 ]]
test -e /driver.id
cd /ws
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_HOOK=/libagnocast_heaphook.so AGNOCAST_NO_DISCOVERY_AGENT=1 AGNOCAST_BRIDGE_MODE=OFF ENABLE_AGNOCAST=1 OPENBLAS_NUM_THREADS=1 CYCLONEDDS_URI='<CycloneDDS><Domain><General><Interfaces><NetworkInterface name="lo"/></Interfaces><AllowMulticast>false</AllowMulticast></General></Domain></CycloneDDS>'
duration=$(cat /duration)
bin=install/agnocast_sample_application/lib/agnocast_sample_application
LD_PRELOAD="$AGNOCAST_HOOK" "$bin/listener" >/tmp/listener 2>&1 &
sub=$!
LD_PRELOAD="$AGNOCAST_HOOK" "$bin/talker" >/tmp/talker 2>&1 &
pub=$!
cleanup(){
  kill -INT "$pub" "$sub" 2>/dev/null || true
  tail -5 /tmp/listener
  tail -5 /tmp/talker
  if test -d /tmp/result;then cp -r /tmp/result /logs/;fi
  cp /tmp/listener /tmp/talker /logs/
}
trap cleanup EXIT
for i in {1..80};do grep -q 'subscribe message:' /tmp/listener && break; sleep .2;done
grep -m1 'subscribe message:' /tmp/listener
unset ENABLE_AGNOCAST
export RMW_IMPLEMENTATION=rmw_agnocast
python3 -u qualification/endurance/endurance.py --seconds "$duration" --output /tmp/result &
runner=$!
prev=0
bad=0
while kill -0 "$runner" 2>/dev/null;do
  n=$(grep -c 'subscribe message:' /tmp/listener || true)
  echo "$(date -Is) $n $(awk '/MemAvailable/{print $2}' /proc/meminfo)" >>/logs/native
  if ! kill -0 "$pub" "$sub" || ((n<=prev)); then bad=1; touch /tmp/result/STOP;fi
  prev=$n
  if test -f /logs/STOP;then touch /tmp/result/STOP;fi
  sleep 15
done
wait "$runner"
test "$bad" = 0
kill -INT "$pub" "$sub"
wait "$pub"
wait "$sub"
python3 - <<'PYTHON'
from pathlib import Path
import json
rows = [json.loads(line) for line in Path('/tmp/result/events.jsonl').read_text().splitlines()]
assert rows[0]['srcversion'] == Path('/driver.id').read_text().strip()
for role in ('writer', 'reader', 'churn'):
    assert any(row['pool_kib'][role] > 0 for row in rows if row['event'] == 'sample'), role
PYTHON
python3 qualification/endurance/review.py /tmp/result/events.jsonl --seconds "$duration"
