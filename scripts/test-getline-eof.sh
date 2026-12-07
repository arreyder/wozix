#!/bin/sh
# A2-450: HOST driver for the L4 fgetc-after-EOF reproducer and the lab
# getline() guard check. Self-contained: builds and runs entirely inside a
# mktemp scratch dir (cleaned up by trap), needs only the repo tree and a
# working llvm-mos toolchain. No MAME, no serial, no network.
#
# Usage: bash scripts/test-getline-eof.sh
#   LLVM_MOS_BIN=/path/to/llvm-mos-repaired/bin bash scripts/test-getline-eof.sh
set -u
REPO_ROOT=$(cd "$(dirname "$0")/.." && pwd)
LLVM_MOS_BIN=${LLVM_MOS_BIN:-$REPO_ROOT/toolchains/.install/llvm-mos-repaired/bin}
L4_DIR=$REPO_ROOT/docs/upstream/L4-llvm-mos-fgetc-eof
if [ ! -d "$L4_DIR" ]; then
  echo "test-getline-eof: SKIP (docs/upstream fixture not shipped in public tree)"
  exit 0
fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/getline-eof.XXXXXX")
trap 'rm -rf "$WORK"' EXIT INT TERM
pass=0
fail=0
ok() { pass=$((pass + 1)); echo "PASS: $1"; }
bad() { fail=$((fail + 1)); echo "FAIL: $1"; }

for tool in mos-sim-clang mos-sim; do
  if [ ! -x "$LLVM_MOS_BIN/$tool" ]; then
    echo "test-getline-eof: missing $LLVM_MOS_BIN/$tool (set LLVM_MOS_BIN to a built llvm-mos tree)" >&2
    exit 2
  fi
done

echo "== L4 reproducer (expects ferror + errno=EBADF after EOF) =="
if "$LLVM_MOS_BIN/mos-sim-clang" -o "$WORK/repro.elf" "$L4_DIR/repro_fgetc_eof.c" "$L4_DIR/sim_file_shim.c" >"$WORK/cc.log" 2>&1; then
  out=$("$LLVM_MOS_BIN/mos-sim" "$WORK/repro.elf" 2>&1)
  printf '%s\n' "$out"
  case "$out" in
    *"L4: REPRODUCED"*) ok "fgetc-after-EOF defect reproduces" ;;
    *) bad "reproducer did not show the filed behavior" ;;
  esac
else
  bad "reproducer build failed:"; cat "$WORK/cc.log"
fi

echo "== getline guard check (expects ALL PASS, ferror stays clear) =="
if "$LLVM_MOS_BIN/mos-sim-clang" -I "$REPO_ROOT/sdk/maux/include" -o "$WORK/getline.elf" "$L4_DIR/test_getline_eof.c" "$L4_DIR/sim_file_shim.c" >"$WORK/cc.log" 2>&1; then
  out=$("$LLVM_MOS_BIN/mos-sim" "$WORK/getline.elf" 2>&1)
  printf '%s\n' "$out"
  case "$out" in
    *"ALL PASS"*) ok "guarded getline: unterminated input clean, errors still surface" ;;
    *) bad "getline guard check failed" ;;
  esac
else
  bad "getline test build failed:"; cat "$WORK/cc.log"
fi

echo "test-getline-eof: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
