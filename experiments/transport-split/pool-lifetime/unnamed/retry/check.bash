source /opt/ros/lyrical/setup.bash
source install/local_setup.bash
export GUEST_TEST=1
probe=install/pool_retry/bin/pool_retry
baseline=$("$probe" pages)
for mode in raw control fd collision discard pressure mapped; do
  echo "Testing $mode"
  "$probe" "$mode"
  for i in {1..30}; do
    if [[ $("$probe" pages) == "$baseline" ]]; then break; fi
    sleep .1
  done
  test "$("$probe" pages)" = "$baseline"
  echo "$mode pages recovered after reader exit"
done
