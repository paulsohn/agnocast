#!/usr/bin/env bash
# Run from a Lyrical workspace root. Each mode gets a fresh shell.
set -eo pipefail
: "${AGNOCAST_HOOK:?Set the absolute heap hook path}"
test -r "$AGNOCAST_HOOK"
test -w /dev/agnocast
export ROS_DOMAIN_ID=87 RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
export CC=clang-21 CXX=clang++-21 CMAKE_BUILD_PARALLEL_LEVEL=1 MAKEFLAGS=-j1 PYTHON_CPU_COUNT=1
export LD_LIBRARY_PATH="$(dirname "$AGNOCAST_HOOK"):$LD_LIBRARY_PATH"
export CYCLONEDDS_URI='<CycloneDDS><Domain><General><Interfaces><NetworkInterface name="lo"/></Interfaces><AllowMulticast>false</AllowMulticast></General><Discovery><ParticipantIndex>auto</ParticipantIndex><MaxAutoParticipantIndex>80</MaxAutoParticipantIndex><Peers><Peer Address="127.0.0.1"/></Peers></Discovery></Domain></CycloneDDS>'

build() {
  colcon build --executor sequential "$@" --cmake-args -DCMAKE_BUILD_TYPE=Release \
    -DBUILD_TESTING="$testing" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
    -DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15 "${extra[@]}"
}

tests() {
  ctest --test-dir "build/$1" -j1 --output-on-failure --no-tests=error
}

extra=()
testing=ON
case "$1" in
  control|native)
    export ENABLE_AGNOCAST=1
    build --base-paths src --packages-up-to agnocastlib
    ;;
  wrapper)
    extra=(-DCMAKE_COMPILE_WARNING_AS_ERROR=OFF)
    source install/local_setup.bash
    export ENABLE_AGNOCAST=1
    testing=OFF
    build --base-paths aw --packages-up-to autoware_agnocast_wrapper \
      --packages-skip autoware_agnocast_wrapper
    testing=ON
    build --base-paths aw --packages-select autoware_agnocast_wrapper
    source install/local_setup.bash
    export AGNOCAST_BRIDGE_MODE=OFF AGNOCAST_NO_DISCOVERY_AGENT=1
    ctest --test-dir build/autoware_agnocast_wrapper -R '^test_autoware_node$' \
      --no-tests=error --output-on-failure
    LD_PRELOAD="$AGNOCAST_HOOK" build/autoware_agnocast_wrapper/test_autoware_agnocast_wrapper
    exit
    ;;
  tools)
    export ENABLE_AGNOCAST=1
    build --base-paths src --packages-up-to agnocast_e2e_test agnocast_sample_application ros2agnocast
    source install/local_setup.bash
    tests agnocast_cie_thread_configurator
    python3 -m pytest -q src/ros2agnocast/test
    python3 -m pytest -q src/ros2agnocast_discovery_agent/test
    tests agnocast_e2e_test
    bash scripts/test/e2e_test_discovery_agent.bash
    exit
    ;;
  plugin)
    source install/local_setup.bash
    ros2 agnocast generate-bridge-plugins --output-dir plugins --message-types std_msgs/msg/Int64 \
      --service-types agnocast_sample_interfaces/srv/SumIntArray
    build --base-paths plugins
    exit
    ;;
  bridge)
    source install/local_setup.bash
    export AGNOCAST_BRIDGE_MODE=ON AGNOCAST_NO_DISCOVERY_AGENT=1
    suite=src/agnocast_e2e_test/test
    launch_test "$suite/test_service.py"
    launch_test "$suite/test_2to2.py"
    launch_test "$suite/test_1to1.py"
    config=$(mktemp --suffix=.yaml)
    trap 'rm -f "$config"' EXIT
    sed -e 's/use_agnocast_pub: true/use_agnocast_pub: false/' \
      -e 's/use_take_sub: true/use_take_sub: false/' "$suite/config_test_1to1.yaml" >"$config"
    E2E_CONFIG_PATH="$config" launch_test "$suite/test_1to1.py"
    exit
    ;;
  rmw|combined)
    if [[ $1 == rmw ]]; then
      export RMW_IMPLEMENTATION=rmw_zenoh_cpp
      testing=OFF
      build --base-paths consumer/src src/agnocast_transport --packages-up-to rmw_agnocast rclcpp --packages-skip rmw_agnocast
      testing=ON
    else
      source install/local_setup.bash
    fi
    build --base-paths consumer/src src/agnocast_transport --packages-select rmw_agnocast
    source install/local_setup.bash
    export RMW_IMPLEMENTATION=rmw_agnocast
    LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime --json --require-deferred-history
    tests rmw_agnocast
    exit
    ;;
  coexist)
    source install/local_setup.bash
    source "$(dirname "$0")/coexist.bash"
    exit
    ;;
  retest) ;;
  *) echo "Select control, native, wrapper, tools, bridge, plugin, rmw, combined, coexist or retest" >&2; exit 2 ;;
esac

source install/local_setup.bash
export AGNOCAST_BRIDGE_MODE=ON AGNOCAST_NO_DISCOVERY_AGENT=1
hook=install/agnocastlib/lib/libagnocast_heaphook.so
if [[ ! -e $hook ]]; then cp "$AGNOCAST_HOOK" "$hook"; fi
cmp "$AGNOCAST_HOOK" "$hook"
tests agnocastlib
