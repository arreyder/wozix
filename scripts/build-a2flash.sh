#!/usr/bin/env bash
# build-a2flash.sh [OUTDIR] -- A2-958: the SmartPort flasher payload, OUTDIR/a2flash.bin
# (default build/a2flash). Needs only the cc65 toolchain.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=${1:-build/a2flash}
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
TC="$ROOT/toolchains/.install/cc65/bin"
mkdir -p "$OUT"
"$TC/ca65" --cpu 65C02 -o "$OUT/a2flash.o" "$ROOT/os/maux/a2flash/a2flash.s"
"$TC/ld65" -C "$ROOT/os/maux/a2flash/a2flash.cfg" -o "$OUT/a2flash.bin" -m "$OUT/a2flash.map" \
    -Ln "$OUT/a2flash.lbl" "$OUT/a2flash.o"
rm -f "$OUT/a2flash.o"
printf '%6d B  %s  a2flash.bin\n' "$(stat -c %s "$OUT/a2flash.bin")" \
    "$(sha256sum "$OUT/a2flash.bin" | cut -d' ' -f1)"
