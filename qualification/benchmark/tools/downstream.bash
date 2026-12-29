#!/usr/bin/env bash
# Extra packages for the concurrent road load. Source the tutorial first.
set -eo pipefail
ws=$1
aw=$ws/aw
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp ENABLE_AGNOCAST=0
export CMAKE_BUILD_PARALLEL_LEVEL=1 MAKEFLAGS=-j1 PYTHON_CPU_COUNT=1
source "$ws/install/local_setup.bash"
source "$ws/common/install/local_setup.bash"
mkdir -p "$ws/downstream"
cd "$ws/downstream"
flags=(-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5)
if [[ -d $aw/logging_demo ]]; then
  CC=clang-21 CXX=clang++-21 colcon build --executor sequential --paths "$aw/logging_demo" \
    --cmake-args "${flags[@]}" -DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15
  source install/local_setup.bash
fi
ros2 pkg prefix logging_demo
CC=gcc CXX=g++ colcon build --executor sequential --paths "$aw/universe/external/muSSP" \
  --cmake-args "${flags[@]}"
source install/local_setup.bash
export CC=clang-21 CXX=clang++-21
flags+=("-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 -Wno-error=unknown-warning-option")
colcon build --executor sequential --paths "$aw"/core/autoware_msgs/{autoware_perception_msgs,autoware_vehicle_msgs} \
  "$aw"/core/autoware_internal_msgs/autoware_internal_planning_msgs \
  "$aw"/universe/external/tier4_autoware_msgs/tier4_perception_msgs "$aw/universe_detection_replay" \
  "$aw/core/autoware_core/common/autoware_agnocast_wrapper" \
  "$aw"/core/autoware_utils/autoware_utils_{system,debug,math,geometry} \
  "$aw/universe/autoware_universe/perception/autoware_multi_object_tracker" \
  --cmake-args "${flags[@]}" -DCMAKE_CXX_STANDARD=17
source install/local_setup.bash
colcon build --executor sequential --paths "$aw"/core/autoware_utils/autoware_utils_{diagnostics,logging,tf} \
  "$aw"/core/autoware_core/localization/autoware_{localization_util,gyro_odometer,stop_filter} \
  --cmake-args "${flags[@]}" -DCMAKE_CXX_STANDARD=20
