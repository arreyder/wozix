#!/usr/bin/env bash
# Fetch the upstream sources that ports/ builds, at pinned commits, into
# third_party/src (git-ignored). Provenance and licenses: ports/*/README.md.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
src=$ROOT/third_party/src
mkdir -p "$src"
# name | url | commit
pins=(
  "sbase|https://git.suckless.org/sbase|c546c3a5724c81cee9a11d816a38ccdf17472129"
)
for p in "${pins[@]}"; do
  IFS='|' read -r name url commit <<<"$p"
  d=$src/$name
  if [[ ! -d $d/.git ]]; then
    git clone -q "$url" "$d"
  fi
  if [[ $(git -C "$d" rev-parse HEAD) != "$commit" ]]; then
    git -C "$d" fetch -q origin
    git -C "$d" checkout -q "$commit"
  fi
  [[ $(git -C "$d" rev-parse HEAD) == "$commit" ]] || { echo "fetch-ports: $name not at $commit" >&2; exit 1; }
  [[ -z $(git -C "$d" status --porcelain) ]] || { echo "fetch-ports: $name has local changes" >&2; exit 1; }
  echo "$name $commit"
done
