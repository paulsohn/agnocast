set -eo pipefail
source install/local_setup.bash
for lib in agnocast_transport/lib/libagnocast.so agnocastlib/lib/libagnocast_client.so rmw_agnocast/lib/librmw_agnocast.so;do
  echo "$lib"
  deps=$(ldd "install/$lib")
  echo "$deps" |grep -E 'agnocast|librcl|libddsc|not found' || true
  if grep -Eq 'not found|librmw_agnocast\.so|libagnocast_client\.so' <<<"$deps"; then exit 1; fi
  if [[ $lib == agnocast_transport/* ]]; then
    if grep -Eq 'librcl(cpp)?\.so' <<<"$deps"; then exit 1; fi
  else
    grep -q 'libagnocast.so => .*/install/agnocast_transport/lib/libagnocast.so' <<<"$deps"
  fi
done
