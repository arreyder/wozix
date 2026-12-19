#!/usr/bin/env bash
# Fetch and build the host compressors used by the compression benchmark
# and the compressed-write tests, at the pinned upstream commits listed in
# third_party/decoders/README.md. Output: build/tools/comp/{lzsa,zx02,
# dzx02,tscrunch}. Network access to codeload.github.com is required once;
# the tarballs are cached in build/tools/comp/dl.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
out=$ROOT/build/tools/comp
mkdir -p "$out/dl" "$out/src"
# Upstream TSCrunch ships Go sources: a nested module keeps them out of
# this repository's go ./... patterns.
printf 'module upstreamsrc\n' > "$out/src/go.mod"
fetch() { # name repo commit
  local tgz=$out/dl/$1-$3.tgz
  [[ -s $tgz ]] || curl -fsSL -o "$tgz" "https://codeload.github.com/$2/tar.gz/$3"
  rm -rf "$out/src/$1" && mkdir -p "$out/src/$1"
  tar -xzf "$tgz" -C "$out/src/$1" --strip-components=1
}
fetch lzsa emmanuel-marty/lzsa 15ee2dfe118eeb8f7683ca44f64821c3a61ca1e5
fetch zx02 dmsc/zx02 7ffa0e782c9f5718a8d77ba021c6babc78c7fe19
fetch tscrunch tonysavon/TSCrunch 16f7376d04c91b71477cd2159b4dedf0f1d8995c
make -s -C "$out/src/lzsa" >/dev/null
cp "$out/src/lzsa/lzsa" "$out/lzsa"
make -s -C "$out/src/zx02" >/dev/null
cp "$out/src/zx02/build/zx02" "$out/src/zx02/build/dzx02" "$out/"
cc -O2 -o "$out/tscrunch" "$out/src/tscrunch/tscrunch.c" -lm
sha256sum "$out"/lzsa "$out"/zx02 "$out"/dzx02 "$out"/tscrunch
