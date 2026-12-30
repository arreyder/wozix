#!/usr/bin/env bash
# A2-1519: deterministic getty-off variant of a workstation card (folded from
# the per-task a21473/a21486/a21497/a21512 helpers).
#
# The deterministic ws.hdv's /etc/rc.conf says ENABLE_GETTY=AUTO, which starts
# getty on SSC2; a live X11/PTY qualification run then sees the 'Wozix' login
# banner on the SYS_NET wire and the session can never open (the serial tee
# says so).  This variant changes only /etc/rc.conf to ENABLE_GETTY=NO and is
# reproducible byte-for-byte from the deterministic card.
#
#   scripts/make-gettyoff-card.sh [SRC] [DST]
#
# SRC defaults to build/workstation-test/ws.hdv; DST to
# build/disks/ws-gettyoff.hdv.  A2MINIX overrides the tool path
# (default build/tools/a2minix).  Prints the DST sha256.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC="${1:-$ROOT/build/workstation-test/ws.hdv}"
DST="${2:-$ROOT/build/disks/ws-gettyoff.hdv}"
A2MINIX="${A2MINIX:-$ROOT/build/tools/a2minix}"
[ -f "$SRC" ] || { echo "make-gettyoff-card: no card $SRC" >&2; exit 1; }
[ -x "$A2MINIX" ] || { echo "make-gettyoff-card: no a2minix at $A2MINIX" >&2; exit 1; }
mkdir -p "$(dirname "$DST")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp "$SRC" "$DST"
"$A2MINIX" cat "$DST" /etc/rc.conf > "$tmp/rc.conf"
grep -qx 'ENABLE_GETTY=AUTO' "$tmp/rc.conf" ||
    { echo "make-gettyoff-card: /etc/rc.conf is not ENABLE_GETTY=AUTO" >&2; exit 1; }
sed -i 's/^ENABLE_GETTY=AUTO$/ENABLE_GETTY=NO/' "$tmp/rc.conf"
"$A2MINIX" rm "$DST" /etc/rc.conf
"$A2MINIX" put "$DST" "$tmp/rc.conf" /etc/rc.conf --mode 0644
"$A2MINIX" cat "$DST" /etc/rc.conf | cmp - "$tmp/rc.conf" ||
    { echo "make-gettyoff-card: staged rc.conf differs" >&2; exit 1; }
"$A2MINIX" fsck "$DST" >/dev/null
echo "make-gettyoff-card: only /etc/rc.conf ENABLE_GETTY changed; fsck clean"
sha256sum "$DST"
