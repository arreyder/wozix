#!/usr/bin/env bash
# build-direct-drivers.sh OUTDIR -- A2-929: every micro-driver of os/maux/direct/drv
# (NAME.s next to drv.inc) as OUTDIR/NAME.drv: ca65 --cpu 65C02, linked at $E200
# with drv.cfg. Emits matching .dbg files for code/data spans and prints pins.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
OUT=${1:?usage: build-direct-drivers.sh OUTDIR}
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
TC="$ROOT/toolchains/.install/cc65/bin"
D="$ROOT/os/maux/direct/drv"
mkdir -p "$OUT"
rm -f "$OUT"/*.drv "$OUT"/*.o "$OUT"/*.dbg
for src in "$D"/*.s; do
    name=$(basename "$src" .s)
    base=$(sed -n 's/^; link: \$\([0-9A-F]\{4\}\)$/\1/p' "$src")
    "$TC/ca65" -g --cpu 65C02 -I "$D" -o "$OUT/$name.o" "$src"
    "$TC/ld65" -C "$D/drv.cfg" -S "0x${base:-E200}" --dbgfile "$OUT/$name.dbg" -o "$OUT/$name.drv" "$OUT/$name.o"
    rm -f "$OUT/$name.o"
    printf '%6d B  %s  %s.drv\n' "$(stat -c %s "$OUT/$name.drv")" \
        "$(sha256sum "$OUT/$name.drv" | cut -d' ' -f1)" "$name"
done
# Resident drivers stay where they are linked, so no two may share a page: __init would
# refuse the one that comes second.
python3 -I - "$OUT"/*.drv <<'PY'
import sys

resident = []
for path in sys.argv[1:]:
    head = open(path, 'rb').read(12)
    load, size = head[8] | head[9] << 8, head[10] | head[11] << 8
    if head[5] & 1:
        resident.append((load, load + (size + 255 & ~255), path.rsplit('/', 1)[-1]))
resident.sort()
for (_, end, first), (load, _, second) in zip(resident, resident[1:]):
    if load < end:
        sys.exit('build-direct-drivers: %s (to $%04X) overlaps %s at $%04X' % (first, end, second, load))
PY
