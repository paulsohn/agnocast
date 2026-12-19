source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_HOOK=/libagnocast_heaphook.so AGNOCAST_NO_DISCOVERY_AGENT=1 AGNOCAST_BRIDGE_MODE=OFF ENABLE_AGNOCAST=1 OPENBLAS_NUM_THREADS=1 CYCLONEDDS_URI='<CycloneDDS><Domain><General><Interfaces><NetworkInterface name="lo"/></Interfaces><AllowMulticast>false</AllowMulticast></General></Domain></CycloneDDS>'
LD_PRELOAD="$AGNOCAST_HOOK" build/agnocast_transport/test_ipc
mkdir /tmp/contracts
cp build/rmw_agnocast/test/CTestTestfile.cmake /tmp/contracts/
logs=$(mktemp -d)
bin=install/agnocast_sample_application/lib/agnocast_sample_application
LD_PRELOAD="$AGNOCAST_HOOK" "$bin/listener" >"$logs/sub" 2>&1 &
sub=$!
LD_PRELOAD="$AGNOCAST_HOOK" "$bin/talker" >"$logs/pub" 2>&1 &
pub=$!
trap 'kill -INT "$pub" "$sub" || true' EXIT
for i in {1..50}; do
  if grep -q 'subscribe message:' "$logs/sub"; then break; fi
  sleep 0.1
done
ls /dev/shm
grep -m1 "subscribe message:" "$logs/sub"
before=$(grep -c 'subscribe message:' "$logs/sub")
RMW_IMPLEMENTATION=rmw_agnocast ctest --test-dir /tmp/contracts -j1 -R '^(buffer_ipc|deadline|graph_api)$' --no-tests=error --output-on-failure
after=$(grep -c 'subscribe message:' "$logs/sub")
echo "Native callbacks $before -> $after"
test "$after" -gt "$before"
kill -INT "$pub" "$sub"
trap - EXIT
wait "$pub"
wait "$sub"
unset ENABLE_AGNOCAST
export RMW_IMPLEMENTATION=rmw_agnocast
ctest --test-dir /tmp/contracts -j1 --no-tests=error --output-on-failure
