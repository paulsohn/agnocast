set -eo pipefail
source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export RMW_IMPLEMENTATION=rmw_agnocast
export AGNOCAST_HOOK=/libagnocast_heaphook.so
LD_PRELOAD="$AGNOCAST_HOOK" ros2 run rmw_agnocast check_runtime --json --require-deferred-history
export LD_PRELOAD="$AGNOCAST_HOOK"
ros2 run examples_rclcpp_minimal_subscriber subscriber_member_function >/tmp/sub 2>&1 &
reader=$!
ros2 run examples_rclcpp_minimal_publisher publisher_member_function >/tmp/pub 2>&1 &
writer=$!
for step in {1..30}; do if grep -q 'I heard:' /tmp/sub;then break;fi;sleep 0.5;done
cat /tmp/sub
grep -q 'I heard:' /tmp/sub
timeout 15 ros2 service call /minimal_subscriber/get_parameters rcl_interfaces/srv/GetParameters '{names: [use_sim_time]}' >/tmp/service
cat /tmp/service
grep -q 'bool_value=False' /tmp/service
kill -INT "$reader" "$writer"
wait "$reader" || true
wait "$writer" || true
