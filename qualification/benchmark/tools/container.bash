#!/usr/bin/env bash
# Runs inside the container. Keep generated files owned by the invoking user.
set -eo pipefail
source /etc/os-release
[[ $ID == ubuntu && $VERSION_ID == 26.04 ]]
source /opt/ros/lyrical/setup.bash
[[ $ROS_DISTRO == lyrical ]]
mkdir -p "$HOME"
if [[ -f build/schema/catalog.xml ]]; then
  export XML_CATALOG_FILES="$PWD/build/schema/catalog.xml"
fi
if [[ -f install/local_setup.bash ]]; then
  source install/local_setup.bash
fi
if [[ $2 == device ]]; then
  test -r /dev/agnocast
  test -w /dev/agnocast
  echo "Host driver $(cat /sys/module/agnocast/srcversion)"
else
  test ! -e /dev/agnocast
fi
echo "$PRETTY_NAME, ROS $ROS_DISTRO, $2"
if [[ $1 == shell ]]; then
  exec bash --norc
fi

for tool in git colcon clang-21 g++-15 cargo rustc proj; do
  command -v "$tool"
done
python3 - <<'PY'
import resource
import shutil
import numpy
import yaml
import rosbag2_py
from ament_index_python.packages import get_package_prefix

for name in ('rmw_cyclonedds_cpp', 'rmw_zenoh_cpp', 'rosbag2_storage_mcap',
             'logging_demo', 'pcl_ros', 'pcl_conversions', 'diagnostic_updater'):
    print(name, get_package_prefix(name))
limit = resource.getrlimit(resource.RLIMIT_MEMLOCK)[0]
size = shutil.disk_usage('/dev/shm').total
print(f'/dev/shm {size >> 20} MiB, memlock {limit >> 20} MiB')
if size < 4 << 30 or limit < 512 << 20:
    raise SystemExit('Insufficient shared memory or memlock allowance')
PY
git rev-parse HEAD
git cat-file -e 'cf62796f7b4953001584307b28033b1d982bccff^{commit}'
if [[ -d /data ]]; then
  test -r /data/recordings/bags/sample-rosbag/sample-rosbag_0.db3
  test -r /data/maps/sample-map-rosbag/lanelet2_map.osm
fi
if (( $(cat /proc/sys/net/core/rmem_max) < 8388608 )); then
  echo 'Warning: check the socket receive limit before Cyclone DDS or native benchmarks.' >&2
fi
cd qualification/benchmark
./benchmark check
