#!/usr/bin/env bash
# build-a2boot-floppy.sh -- A2-932: a bootable 140 KB Disk II floppy of a2boot.
#
#   scripts/build-a2boot-floppy.sh [--out FILE.dsk]
#
# Track 0 sector 0 (boot0, 256 B, the whole GCR 6-and-2 decoder), boot1 (physical
# sectors 2 and 4: seek, retry, handoff) and stage 2 (stage2.bin, up to 8.5 KiB) in the
# layout scripts/a2floppy.py documents. Writes FILE.dsk (DOS order, 143,360 B) and
# FILE.nib (35 x 6,656 nibbles, for the CPU harness), builds both twice and requires the
# same bytes. HOST only: it writes files and checks them; it boots nothing.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

OUT="$ROOT/build/disks/a2boot-floppy.dsk"
while [[ $# -gt 0 ]]; do
    case "$1" in
    --out) OUT=${2:?--out needs a file}; shift ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "build-a2boot-floppy: unknown argument '$1'" >&2; exit 2 ;;
    esac
    shift
done

B="$ROOT/build/a2boot"
F="$ROOT/build/a2boot-floppy"
TC="$ROOT/toolchains/.install/cc65/bin"
SRC="$ROOT/os/maux/a2boot/floppy"
mkdir -p "$B" "$F" "$(dirname "$OUT")"
make -s -j"$(stage_jobs)" "$B/stage2.bin"

build_once() { # directory
    local d=$1
    mkdir -p "$d"
    "$TC/ca65" --cpu 6502 -l "$d/boot0.lst" -o "$d/boot0.o" "$SRC/boot0.s"
    "$TC/ld65" -C "$SRC/boot0.cfg" -m "$d/boot0.map" -Ln "$d/boot0.lbl" -o "$d/boot0.bin" "$d/boot0.o"
    # boot1 calls boot0's rdsec and nib: their addresses from the label file
    awk '$3 == ".rdsec" || $3 == ".nib" { printf "%s = $%s\n", substr($3, 2), substr($2, 3) }' \
        "$d/boot0.lbl" | sort >"$d/boot0.inc"
    local pages=$(( ($(stat -c %s "$B/stage2.bin") + 255) / 256 ))
    "$TC/ca65" --cpu 6502 -D NPAGES=$pages -I "$d" -l "$d/boot1.lst" -o "$d/boot1.o" "$SRC/boot1.s"
    "$TC/ld65" -C "$SRC/boot1.cfg" -m "$d/boot1.map" -o "$d/boot1.bin" "$d/boot1.o"
    python3 -I -B scripts/a2floppy.py build --boot0 "$d/boot0.bin" --boot1 "$d/boot1.bin" \
        --stage2 "$B/stage2.bin" --out "$d/floppy.dsk"
    python3 -I -B scripts/a2floppy.py nibble "$d/floppy.dsk" "$d/floppy.nib"
}
build_once "$F/one"
build_once "$F/two"
for f in boot0.bin boot1.bin floppy.dsk floppy.nib; do
    cmp "$F/one/$f" "$F/two/$f" || { echo "build-a2boot-floppy: $f is not reproducible" >&2; exit 1; }
done
cp "$F/one/floppy.dsk" "$OUT"
cp "$F/one/floppy.nib" "${OUT%.dsk}.nib"

# byte budgets: where the code ends (the listings' last address), and the sizes
end() { awk '/^[0-9A-F]{6}/ { last = $1 } END { print last }' "$1"; }
b0=$(( 0x$(end "$F/one/boot0.lst") - 0x0800 ))
b1=$(( 0x$(end "$F/one/boot1.lst") - 0x0900 ))
echo "  boot0: $b0 of 256 B used ($((256 - b0)) free); boot1: $b1 of 512 B used ($((512 - b1)) free)"
for f in "$F/one/boot0.bin" "$F/one/boot1.bin" "$B/stage2.bin" "$OUT" "${OUT%.dsk}.nib"; do
    printf '  %8d B  %s  %s\n' "$(stat -c %s "$f")" "$(sha256sum "$f" | cut -c1-64)" "${f#"$ROOT"/}"
done
