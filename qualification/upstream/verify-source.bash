#!/usr/bin/env bash
# Compare the committed overlay, including executable bits and symlink targets.
set -euo pipefail
cd "$(dirname "$0")/../.."
git ls-tree HEAD src/ >/dev/null
while read -r tree path; do
  actual=$(git rev-parse "HEAD:$path")
  if [[ "$actual" != "$tree" ]]; then
    echo "Different tree at $path" >&2
    exit 1
  fi
done < qualification/upstream/source-trees.txt
echo 'All recorded source trees match.'
