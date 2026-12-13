#!/usr/bin/env bash
# build-direct-drivers.sh OUTDIR -- A2-929: every micro-driver of os/maux/direct/drv
# (NAME.s next to drv.inc) as OUTDIR/NAME.drv: ca65 --cpu 65C02, linked at $E100
# with drv.cfg. Prints "size sha256 name" for each. Needs only the cc65 toolchain.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=${1:?usage: build-direct-drivers.sh OUTDIR}
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
TC="$ROOT/toolchains/.install/cc65/bin"
D="$ROOT/os/maux/direct/drv"
mkdir -p "$OUT"
rm -f "$OUT"/*.drv "$OUT"/*.o
for src in "$D"/*.s; do
    name=$(basename "$src" .s)
    base=$(sed -n 's/^; link: \$\([0-9A-F]\{4\}\)$/\1/p' "$src")
    "$TC/ca65" --cpu 65C02 -I "$D" -o "$OUT/$name.o" "$src"
    "$TC/ld65" -C "$D/drv.cfg" -S "0x${base:-E100}" -o "$OUT/$name.drv" "$OUT/$name.o"
    rm -f "$OUT/$name.o"
    printf '%6d B  %s  %s.drv\n' "$(stat -c %s "$OUT/$name.drv")" \
        "$(sha256sum "$OUT/$name.drv" | cut -d' ' -f1)" "$name"
done
