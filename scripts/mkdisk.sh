#!/usr/bin/env bash
# Build a bootable ProDOS 8 volume.
#
#   mkdisk.sh -o OUT.po -n VOLNAME [-s SIZE] [--basic] ITEM...
#
# ITEM forms (imported in order; ProDOS 2.4 launches the FIRST file whose
# name ends in .SYSTEM, so put the autostart program first):
#   sys:PATH:NAME        raw ProDOS SYS image (type $FF, aux $2000)
#   as:PATH:NAME         AppleSingle (cc65 output; type/aux from header)
#   bin:PATH:NAME:ADDR   raw binary (type $06, aux ADDR)
#   txt:PATH:NAME        text file (ProDOS low ASCII, CR line endings)
#   bas:PATH:NAME        Applesoft source, tokenized by AppleCommander
#
# --basic copies BASIC.SYSTEM from the pinned ProDOS 2.4.3 image (after
# the items, so it never pre-empts an item's .SYSTEM autostart).
# File dates are normalized afterwards (a2disk normalize) so identical
# inputs produce byte-identical images.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ACX="${ACX:-$ROOT/toolchains/.install/bin/acx}"
PRODOS_IMG="${PRODOS_IMG:-$ROOT/third_party/cache/ProDOS_2_4_3.po}"
A2DISK="${A2DISK:-$ROOT/build/tools/a2disk}"

out="" vol="" size="4M" basic=0
items=()
while (($#)); do
  case "$1" in
    -o) out=$2; shift 2 ;;
    -n) vol=$2; shift 2 ;;
    -s) size=$2; shift 2 ;;
    --basic) basic=1; shift ;;
    -h|--help) sed -n 2,20p "$0"; exit 0 ;;
    *) items+=("$1"); shift ;;
  esac
done
[[ -n $out && -n $vol ]] || { echo "mkdisk: -o and -n are required" >&2; exit 2; }
[[ $vol =~ ^[A-Za-z][A-Za-z0-9.]{0,14}$ ]] || { echo "mkdisk: invalid ProDOS volume name '$vol'" >&2; exit 2; }
[[ -f $PRODOS_IMG ]] || { echo "mkdisk: missing $PRODOS_IMG (run make bootstrap)" >&2; exit 1; }

tmp="$out.tmp"
rm -f "$tmp"
mkdir -p "$(dirname "$out")"
acx() { "$ACX" --quiet "$@"; }
# create -f copies the boot blocks plus PRODOS and BASIC.SYSTEM; drop
# BASIC.SYSTEM so the first .SYSTEM file is ours.
acx create -d "$tmp" --prodos -s "$size" -n "$vol" -f "$PRODOS_IMG" >/dev/null
acx delete -d "$tmp" BASIC.SYSTEM >/dev/null

for it in "${items[@]}"; do
  IFS=: read -r kind path name addr <<<"$it"
  # ProDOS names: 1-15 chars, letter first, letters/digits/period. acx would
  # silently truncate, which breaks .SYSTEM autostart.
  [[ $name =~ ^[A-Za-z][A-Za-z0-9.]{0,14}$ ]] || { echo "mkdisk: invalid ProDOS name '$name' (max 15 chars)" >&2; exit 2; }
  case "$kind" in
    sys) acx import -d "$tmp" --raw -t SYS -a 0x2000 -n "$name" "$path" ;;
    as)  acx import -d "$tmp" --as -n "$name" "$path" ;;
    bin) acx import -d "$tmp" --raw -t BIN -a "$addr" -n "$name" "$path" ;;
    txt) acx import -d "$tmp" --text-low -n "$name" "$path" ;;
    bas) acx import -d "$tmp" --basic -n "$name" "$path" ;;
    *) echo "mkdisk: bad item $it" >&2; exit 2 ;;
  esac >/dev/null
done
((basic)) && acx copy -d "$tmp" -s "$PRODOS_IMG" BASIC.SYSTEM >/dev/null

if [[ -x $A2DISK ]]; then "$A2DISK" normalize "$tmp"; fi
mv "$tmp" "$out"
