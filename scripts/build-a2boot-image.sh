#!/usr/bin/env bash
# build-a2boot-image.sh -- A2-878: the Phase A boot volume.
#
#   scripts/build-a2boot-image.sh [--out FILE] [--cmdline "TEXT"]
#
# A Minix v2 volume that boots by itself: stage 1 in the boot block,
# /boot/a2boot (stage 2), and a stand-in kernel as /boot/maux and
# /boot/maux.old. Each kernel has a 12 KiB main segment at $2000 and a 2 KiB
# segment in aux bank 1, so that loading is exercised; /boot/maux also has an
# Apple LC bank-1 segment at $D000 ($C08B, version 2) while /boot/maux.old is
# version 1, so the new loader's old-image path is exercised too. HOST only:
# it writes a file and checks it; it boots nothing.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

OUT="$ROOT/build/disks/a2boot-phase-a.hdv"
CMDLINE=""
while [[ $# -gt 0 ]]; do
    case "$1" in
    --out) OUT=${2:?--out needs a file}; shift ;;
    --cmdline) CMDLINE=${2:?--cmdline needs text}; shift ;;
    -h|--help) sed -n '2,13p' "$0"; exit 0 ;;
    *) echo "build-a2boot-image: unknown argument '$1'" >&2; exit 2 ;;
    esac
    shift
done

B="$ROOT/build/a2boot"
mkdir -p "$B" "$(dirname "$OUT")"
make -s -j"$(stage_jobs)" "$B/stage1.bin" "$B/stage2.bin" "$B/stub.bin" "$B/stub-old.bin" "$B/stub-woz.bin"
go build -o "$ROOT/build/tools/a2minix" ./cmd/a2minix

# the stubs, padded to 12 KiB so the file needs an indirect block
python3 -I - "$B" <<'PY'
import sys
b = sys.argv[1]
pad = bytes((i * 7 + 3) & 255 for i in range(12288))
for name in ('stub', 'stub-old', 'stub-woz'):
    code = open('%s/%s.bin' % (b, name), 'rb').read()
    open('%s/%s.main' % (b, name), 'wb').write(code + pad[len(code):])
open(b + '/aux.seg', 'wb').write(bytes((i * 5 + 1) & 255 for i in range(2048)))
open(b + '/lc1.seg', 'wb').write(bytes((i * 11 + 7) & 255 for i in range(256)))
PY
for name in stub stub-old; do
    segs=("main:0x2000:$B/$name.main" "aux1:0x4000:$B/aux.seg")
    [ "$name" = stub-old ] || segs+=("lcb1:0xD000:$B/lc1.seg")
    python3 -I -B scripts/a2boot_image.py kernel --out "$B/$name.a2k" --entry 0x2000 \
        "${segs[@]}"
done

# a2minix stamps files with the host's mtime; fix it so volumes repeat
touch -d '2026-01-01 00:00:00 UTC' "$B/stage2.bin" "$B/stub.a2k" "$B/stub-old.a2k"
args=()
[[ -n $CMDLINE ]] && args+=(--cmdline "$CMDLINE")
python3 -I -B scripts/a2boot_image.py build --a2minix "$ROOT/build/tools/a2minix" \
    --stage1 "$B/stage1.bin" --stage2 "$B/stage2.bin" --out "$OUT" \
    --kernel "$B/stub.a2k" --old "$B/stub-old.a2k" "${args[@]}"
/sbin/fsck.minix -f "$OUT" >"$B/fsck.log" 2>&1 ||
    { cat "$B/fsck.log"; echo "build-a2boot-image: fsck.minix failed" >&2; exit 1; }

for f in "$B/stage1.bin" "$B/stage2.bin" "$B/stub.a2k" "$B/stub-old.a2k" "$OUT"; do
    printf '  %8d B  %s  %s\n' "$(stat -c %s "$f")" "$(sha256sum "$f" | cut -c1-64)" "$f"
done
