#!/usr/bin/env bash
# HOST 65C02 setup-time transport benchmark. An optional source argument
# measures the unoptimized implementation without applying the read ceiling.
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/lib/stage-preflight.sh
stage_preflight_env "$PWD"
L="$STAGE_TOOLCHAINS/llvm-mos-repaired/bin"
SOURCE=${1:-os/maux/x11/x11_client.c}
FLAGS=()
if [ "$#" -gt 0 ]; then FLAGS+=(-DX11_BENCH_BASELINE); fi
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
"$L/mos-sim-clang" -mcpu=mos65c02 -Os "${FLAGS[@]}" \
    -I sdk/maux/include -I os/maux/x11 -o "$W/keyboard" \
    scripts/a2xterm-host/keyboard-bench.c "$SOURCE" os/maux/x11/x11_proto.c
"$L/mos-sim" --cmos --cycles "$W/keyboard"
