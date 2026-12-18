logs=$(mktemp -d)
export AGNOCAST_NO_DISCOVERY_AGENT=1 AGNOCAST_BRIDGE_MODE=OFF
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
grep -m1 'subscribe message:' "$logs/sub"
before=$(grep -c 'subscribe message:' "$logs/sub")
RMW_IMPLEMENTATION=rmw_agnocast ctest --test-dir build/rmw_agnocast -j1 -R '^(buffer_ipc|deadline|graph_api)$' --no-tests=error --output-on-failure
after=$(grep -c 'subscribe message:' "$logs/sub")
echo "Native callbacks $before -> $after"
test "$after" -gt "$before"
kill -INT "$pub" "$sub"
trap - EXIT
wait "$pub"
wait "$sub"
