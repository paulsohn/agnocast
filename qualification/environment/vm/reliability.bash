#!/usr/bin/env bash
set -eo pipefail
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export RMW_IMPLEMENTATION=rmw_agnocast
export AGNOCAST_HOOK=/libagnocast_heaphook.so
LD_PRELOAD="$AGNOCAST_HOOK" install/rmw_agnocast/lib/rmw_agnocast/check_runtime --json --require-deferred-history
python3 -u /ws/qualification/reliability/recovery/crash.py
