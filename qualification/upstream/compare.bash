#!/usr/bin/env bash
# Compare committed sources without checking out any upstream branch.
set -euo pipefail
if [[ $# != 0 && $# != 3 ]]; then
  echo "Usage: bash $0 AGNOCAST_REPO RCL_REPO RCLCPP_REPO" >&2
  exit 2
fi
awf=cf62796f7b4953001584307b28033b1d982bccff
rcl=ca4e21909c8898e73d529dad04145e7736ffbe90
cpp=53681ba39c7c0bd2f889108bad85793c0ab39828
root=$(git -C "$(dirname "$0")" rev-parse --show-toplevel)
if [[ $# == 0 ]]; then set -- "$root" "$root" "$root"; fi
head=$(git -C "$root" rev-parse HEAD)
out="$root/build/upstream/$head"
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
mkdir -p "$tmp/upstream/src" "$tmp/pilot" "$out"

host=(agnocast_heaphook agnocast_kmod src/agnocast_ioctl_wrapper)
clients=(rclcpp rclcpp_action rclcpp_components rclcpp_lifecycle)
transport=src/agnocast_transport
git -C "$root" archive "$head" "${host[@]}" "$transport" vendor/rcl/rcl "${clients[@]/#/vendor/rclcpp/}" |
  tar -xf - -C "$tmp/pilot"
mv "$tmp/pilot/vendor/rcl/rcl" "$tmp/pilot/src/"
for pkg in "${clients[@]}"; do mv "$tmp/pilot/vendor/rclcpp/$pkg" "$tmp/pilot/src/"; done
git -C "$1" archive "$awf" "${host[@]}" src/agnocastlib | tar -xf - -C "$tmp/upstream"
git -C "$2" archive "$rcl" rcl | tar -xf - -C "$tmp/upstream/src"
git -C "$3" archive "$cpp" "${clients[@]}" | tar -xf - -C "$tmp/upstream/src"

# Align source paths only. Keep mixed client/IPC files intact on the AWF side.
cd "$tmp"
old=upstream/src/agnocastlib
new=upstream/$transport
mkdir -p "$new/src" "$new/include/agnocast"
cp "$old"/src/agnocast{,_publisher,_smart_pointer,_subscription,_utils}.cpp "$new/src/"
cp "$old"/include/agnocast/agnocast_{ioctl.hpp,public_api.hpp,smart_pointer.hpp,tracepoint_call.h,version.hpp.in} "$new/include/agnocast/"
for name in publisher subscription utils; do
  cp "$old/include/agnocast/agnocast_$name.hpp" "$new/include/agnocast/ipc_$name.hpp"
done

# A difference is normal (exit 1). Propagate comparison errors.
compare() {
  local file=$1 path
  shift
  for path in "$@"; do
    git diff --no-index --no-prefix --binary -- "upstream/$path" "pilot/$path" || test $? -eq 1
  done > "$file.patch"
  mv "$file.patch" "$out/"
  echo "$file.patch"
  if [[ -s "$out/$file.patch" ]]; then
    git apply --stat "$out/$file.patch"
  else
    echo "Identical"
  fi
}
compare runtime "${host[@]}"
compare transport "$transport/src" "$transport/include"
compare rcl src/rcl
compare rclcpp "${clients[@]/#/src/}"
echo "Review files in $out"
