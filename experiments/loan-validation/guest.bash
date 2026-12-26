#!/usr/bin/env bash
# Run only in the disposable VM with a read-only /ws mount and writable /logs.
set -eo pipefail
test -f /driver.id
test "$(cat /sys/module/agnocast/version)" = 3.0.0
test "$(cat /sys/module/agnocast/srcversion)" = "$(cat /driver.id)"
cd /ws
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export AGNOCAST_NO_DISCOVERY_AGENT=1 AGNOCAST_BRIDGE_MODE=off ENABLE_AGNOCAST=1
export ARM=coupled OPENBLAS_NUM_THREADS=1
cd /logs
stock=/ws/stock/check_path
candidate=/ws/install/loan_check/lib/loan_check/check_path
hook=/libagnocast_heaphook.so
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
orig=$LD_LIBRARY_PATH
select_mode(){
  unset AGNOCAST_VALIDATE_SHARED_MEMORY EXPECT_REJECTION
  export LD_LIBRARY_PATH=$orig
  exe=$candidate
  case $1 in
    S) exe=$stock; export LD_LIBRARY_PATH=/ws/stock:$orig;;
    D) ;;
    V) export AGNOCAST_VALIDATE_SHARED_MEMORY=1 EXPECT_REJECTION=1;;
    *) exit 7;;
  esac
}
for mode in S D V; do
  select_mode "$mode"
  echo "checking $mode"
  ldd "$exe" | grep libagnocast.so
  python3 /ws/check/run.py "$exe" "$hook"
done
LD_PRELOAD="$hook" "$exe" mixed
echo correctness_passed
for order in SDV VDS DVS SVD VSD DSV; do
  for i in 0 1 2; do
    mode=${order:i:1}
    select_mode "$mode"
    echo "$order $mode"
    python3 /ws/check/ipc.py "$exe" "$hook" >"$order.$mode"
    test "$(grep -c '^result,' "$order.$mode")" -eq 12
  done
done
