#!/usr/bin/env bash
# test-dhgrtest.sh -- HOST preflight for the diskless DHGR Rev A/B diagnostic.
#
#   bash scripts/test-dhgrtest.sh --stage-only
#
# Builds apps/diag/dhgrtest.s with the pinned cc65 toolchain (ca65 --cpu 6502 +
# ld65, NMOS 6502 only), then asserts:
#   * dhgrtest.bin is <= 2,048 B,
#   * its load/entry layout is $4000 (first opcode = the start routine),
#   * docs/hardware/dhgr-rev-a-b.md exists.
# Runs the whole check on the host with 0 MAME invocations.
#
# Full mode (no --stage-only) will, once a MAME slot is available, boot the
# binary in an emulated IIe and screenshot the DHGR output; that path is the
# same runner used by the N10 backlog item and is intentionally not exercised
# here (Agent 2 holds the MAME reservation).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TC="${CC65_BIN:-$ROOT/toolchains/.install/cc65/bin}"
CA65="$TC/ca65"
LD65="$TC/ld65"
SRC="$ROOT/apps/diag/dhgrtest.s"
CFG="$ROOT/apps/diag/dhgrtest.cfg"
DOC="$ROOT/docs/hardware/dhgr-rev-a-b.md"
OUTDIR="$ROOT/build/diag"
OBJ="$OUTDIR/dhgrtest.o"
BIN="$OUTDIR/dhgrtest.bin"
MAP="$OUTDIR/dhgrtest.map"
MAX=2048
STAGE_ONLY=0
[ "${1:-}" = "--stage-only" ] && STAGE_ONLY=1

fail() { echo "FAIL: $*" >&2; exit 1; }

echo "== dhgrtest preflight =="
[ -f "$SRC" ] || fail "missing $SRC"
[ -f "$CFG" ] || fail "missing $CFG"
[ -x "$CA65" ] || fail "ca65 not found at $CA65 (set CC65_BIN)"
[ -x "$LD65" ] || fail "ld65 not found at $LD65 (set CC65_BIN)"
[ -f "$DOC" ] || fail "missing $DOC (Rev A/B runbook)"
echo "toolchain: $("$CA65" --version 2>&1 | head -1)"

mkdir -p "$OUTDIR"
echo "-- ca65 --cpu 6502 $SRC"
"$CA65" --cpu 6502 -o "$OBJ" "$SRC"
echo "-- ld65 -C $CFG"
"$LD65" -C "$CFG" -o "$BIN" -m "$MAP" "$OBJ"

sz=$(stat -c '%s' "$BIN")
[ "$sz" -le "$MAX" ] || fail "dhgrtest.bin is $sz B, exceeds ${MAX} B"
echo "size: $sz B (<= $MAX)"

# Load/entry layout: the first opcode must be start's `lda #$44` ('D') and the
# CODE segment must be linked at $4000.
ops=$(od -An -tx1 -N2 "$BIN" | tr -d ' \n')
[ "$ops" = "a944" ] || fail "unexpected first opcode '$ops' (want a944)"
grep -qE '^CODE[[:space:]]+004000[[:space:]]' "$MAP" \
  || fail "CODE segment is not linked at \$4000"
echo "layout: CODE @ \$4000, entry opcode $ops"

echo "sha256: $(sha256sum "$BIN" | awk '{print $1}')"

if [ "$STAGE_ONLY" = "1" ]; then
  echo "PASS (stage-only): dhgrtest.bin $sz B @ \$4000, 0 MAME runs"
  exit 0
fi
echo "full MAME screenshot mode is deferred (MAME reservation held by Agent 2)" >&2
exit 2
