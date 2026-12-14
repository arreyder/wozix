#!/usr/bin/env bash
# HOST 65C02 zero-query startup bench (A2-1047): built-in keymap build
# over mos-sim, 0 wire bytes by construction.
set -euo pipefail
cd "$(dirname "$0")/.."
. scripts/lib/stage-preflight.sh
stage_preflight_env "$PWD"
L="$STAGE_TOOLCHAINS/llvm-mos-repaired/bin"
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
"$L/mos-sim-clang" -mcpu=mos65c02 -Os \
    -I sdk/maux/include -I os/maux/x11 -o "$W/startup-fast" \
    scripts/a2xterm-host/startup-fast-bench.c
"$L/mos-sim" --cmos --cycles "$W/startup-fast"
