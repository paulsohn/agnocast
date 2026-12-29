#!/usr/bin/env bash
# Each application variant gets a separate ament index and library directory.
set -eo pipefail
ws=$1
layer=$2
shift 2
aw=$ws/aw
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp CC=clang-21 CXX=clang++-21
export CMAKE_BUILD_PARALLEL_LEVEL=1 MAKEFLAGS=-j1 PYTHON_CPU_COUNT=1 ENABLE_AGNOCAST=0
flags=(-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5
       -DCMAKE_CXX_STANDARD=20 "-DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 -Wno-error=unknown-warning-option")
source "$ws/install/local_setup.bash"
mkdir -p "$ws/common"
cd "$ws/common"
messages=("$aw/core/autoware_msgs/autoware_sensing_msgs")
if [[ $layer == full-road ]]; then
  messages+=("$aw"/core/autoware_msgs/{autoware_common_msgs,autoware_planning_msgs})
fi
colcon build --executor sequential --paths "$aw"/core/autoware_cmake/autoware_cmake \
  "$aw"/core/autoware_utils/autoware_utils_rclcpp \
  "$aw"/core/autoware_internal_msgs/{autoware_internal_debug_msgs,autoware_internal_msgs} \
  "${messages[@]}" \
  "$aw"/point_cloud_msg_wrapper "$aw"/universe/external/managed_transform_buffer/managed_transform_buffer \
  --cmake-args "${flags[@]}"
source install/local_setup.bash
for v in "$@"; do
  (
    arm=split
    native=OFF
    cie=ON
    if [[ $v == *native ]]; then
      export ENABLE_AGNOCAST=1
      native=ON
      cie=OFF
      if [[ $v == graph-native ]]; then arm=coupled; fi
    fi
    source "$ws/$arm-build/install/local_setup.bash"
    tree=$ws/$v
    mkdir -p "$tree/overlay"
    cd "$tree/overlay"
    colcon build --executor sequential --paths "$aw/core/autoware_core/common/autoware_agnocast_wrapper" \
      --cmake-args "${flags[@]}"
    source install/local_setup.bash
    # The native crop initializes only the Agnocast context. Its transform
    # listener must use the matching wrapper, even for identity transforms.
    if [[ $native == ON ]]; then
      colcon build --executor sequential --paths "$aw/universe/external/managed_transform_buffer/managed_transform_buffer" \
        --cmake-args "${flags[@]}"
      source install/local_setup.bash
      flags+=("-Dmanaged_transform_buffer_DIR=$PWD/install/managed_transform_buffer/share/managed_transform_buffer/cmake")
    fi
    flags+=("-DBENCH_AW=$aw" "-DBENCH_PRE=$tree/sensing/autoware_pointcloud_preprocessor"
            "-DBENCH_SYNC=$tree/fixture/universe_sync_benchmark" "-DSYNC_NATIVE=$native"
            "-DCROP_STANDALONE_CIE=$cie" "-DSYNC_STANDALONE_CIE=$cie")
    fixtures=("$tree"/fixture/{universe_crop_benchmark,universe_sync_benchmark})
    if [[ $layer != application ]]; then fixtures+=("$tree/fixture/edge"); fi
    colcon build --executor sequential --paths "${fixtures[@]}" \
      --cmake-args "${flags[@]}"
    if [[ $layer != application && $v == native ]]; then
      mkdir -p "$tree/producer"
      cd "$tree/producer"
      colcon build --executor sequential --paths "$tree/source" --cmake-args "${flags[@]}"
    fi
  )
done
