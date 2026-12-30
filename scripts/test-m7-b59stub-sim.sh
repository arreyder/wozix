#!/usr/bin/env bash
# A2-579: HOST-only mos-sim unit harness for the Bank-59 stubs (b59stub.s).
#
#   scripts/test-m7-b59stub-sim.sh
#
# Assembles the REAL os/maux/vfs/b59stub.s for mos-sim (the stub's own
# `.ifndef` hooks point P1_MAINCALL and SP_BOUNCE at the fakes in
# os/maux/vfs/sim/b59stub_sim_fake.s) and runs the harness in
# os/maux/vfs/sim/b59stub_sim_test.c. mos-sim is a host-side 6502 simulator:
# zero MAME/Docker.
#
# Also builds the PRE-FIX stub (A2-578 F1: the block high byte was loaded
# before bufchk and clobbered) and requires that build to FAIL the block
# checks, so the harness is shown to be able to catch the bug.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-sim-clang" ] || { echo "test-m7-b59stub-sim: mos-sim-clang missing at $LLVM" >&2; exit 1; }
[ -x "$LLVM/mos-sim" ] || { echo "test-m7-b59stub-sim: mos-sim missing at $LLVM" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-579.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
V="$ROOT/os/maux/vfs"
SIM="$V/sim"

# 1. the pre-fix stub: move `lda ZR4 / sta ZR10` back in front of `jsr bufchk`.
python3 - "$V/b59stub.s" "$WORK/b59stub_old.s" <<'PY'
import sys
s = open(sys.argv[1]).read()
fixed = """        lda     ZR5
        bne     bfault          ; block >= 2^24
        jsr     bufchk          ; bufchk uses ZR10/ZR11 as its own pointer
        bcs     bfault          ; scratch, so load blk hi AFTER it (A2-579)
        lda     ZR4
        sta     ZR10
"""
old = """        lda     ZR4
        sta     ZR10
        lda     ZR5
        bne     bfault          ; block >= 2^24
        jsr     bufchk
        bcs     bfault
"""
assert fixed in s, "cannot find the fixed b59_read_blk512 prologue"
open(sys.argv[2], "w").write(s.replace(fixed, old, 1))
PY

build() { # build <asm> <out-elf>
    "$LLVM/mos-sim-clang" -mcpu=mos65c02 -Oz -Wall -Wextra \
        -Wa,--defsym,P1_MAINCALL=0x0300 \
        -Wa,--defsym,SP_BOUNCE=0x0A00 \
        -T "$SIM/b59stub_sim.ld" -Wl,-Map="$WORK/$2.map" \
        -o "$WORK/$2" "$SIM/b59stub_sim_test.c" "$SIM/b59stub_sim_fake.s" "$1"
}

echo "== build: fixed stub (feat/a2-579) =="
build "$V/b59stub.s" fixed.elf
"$LLVM/mos-sim" --cmos "$WORK/fixed.elf" >"$WORK/fixed.out" 2>&1 || true
cat "$WORK/fixed.out"
echo
echo "== build: pre-fix stub (A2-578 F1, /tmp only) =="
build "$WORK/b59stub_old.s" old.elf
"$LLVM/mos-sim" --cmos "$WORK/old.elf" >"$WORK/old.out" 2>&1 || true
cat "$WORK/old.out"
echo

grep -q '^sim: PASS' "$WORK/fixed.out" || {
    echo "test-m7-b59stub-sim: the fixed stub FAILED its own harness" >&2; exit 1; }
if grep -q '^sim: PASS' "$WORK/old.out"; then
    echo "test-m7-b59stub-sim: the pre-fix stub also passed -- the harness cannot see F1" >&2
    exit 1
fi
grep -q 'FAIL read .*blk=\$010000' "$WORK/old.out" || {
    echo "test-m7-b59stub-sim: the pre-fix build failed for the wrong reason" >&2; exit 1; }

echo "fixed:  $(grep -c '^ok ' "$WORK/fixed.out") ok / $(grep -c '^FAIL ' "$WORK/fixed.out") FAIL"
echo "pre-fix: $(grep -c '^ok ' "$WORK/old.out") ok / $(grep -c '^FAIL ' "$WORK/old.out") FAIL"
echo "test-m7-b59stub-sim: PASS (fixed passes, pre-fix fails on blk >= \$10000; 0 MAME)"
