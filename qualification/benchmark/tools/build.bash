#!/usr/bin/env bash
# Run after sourcing the Lyrical and Pilot 6 overlays.
set -eo pipefail
tools=$(dirname "$(realpath "$0")")
cd "$1"
export RMW_IMPLEMENTATION=rmw_cyclonedds_cpp
export CC=clang-21 CXX=clang++-21 CMAKE_BUILD_PARALLEL_LEVEL=1 MAKEFLAGS=-j1
flags=(-DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DCMAKE_POLICY_VERSION_MINIMUM=3.5
       -DCMAKE_CXX_FLAGS=--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15)
colcon build --executor sequential --paths src/cie/{cie_config_msgs,cie_thread_configurator,callback_isolated_executor} \
  --cmake-args "${flags[@]}" -DCIE_EXPERIMENT_EVENT_WORKER=OFF
source install/local_setup.bash
colcon build --executor sequential --paths "$tools/standard_payload" --cmake-args "${flags[@]}"
ws=$PWD
for arm in "${@:2}"; do
  (
    mkdir -p "$ws/$arm-build"
    cd "$ws/$arm-build"
    src="$ws/coupled"
    if [[ $arm == split ]]; then src=$(realpath "$tools/../../../src"); fi
    packages=("$src"/{agnocast_cie_config_msgs,agnocast_cie_thread_configurator,ros2agnocast_discovery_msgs,agnocastlib})
    if [[ $arm == coupled ]]; then packages+=("$src/agnocast_ioctl_wrapper"); fi
    colcon build --executor sequential --paths "${packages[@]}" --cmake-args "${flags[@]}"
    source install/local_setup.bash
    colcon build --executor sequential --paths "$tools/standard_payload" --cmake-args "${flags[@]}" -DNATIVE=ON
    deps=$(ldd install/benchmark_payload/bin/native_path)
    if grep 'not found' <<<"$deps"; then exit 1; fi
    if [[ $arm == coupled ]]; then
      grep -F "$PWD/install/agnocastlib/lib/libagnocast.so" <<<"$deps"
    else
      grep -F "$PWD/install/agnocastlib/lib/libagnocast_client.so" <<<"$deps"
      grep -F '/agnocast_transport/lib/libagnocast.so' <<<"$deps"
    fi
  )
done
