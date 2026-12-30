#!/bin/sh
# A2-655 TUI & shell helpers: libtui (escape/box core, target library) and
# mktemp (template expansion + collision retry).
#
#   scripts/test-maux-tui.sh [--stage-only]
#
# HOST-only: compiles and runs both pure-C core unit tests, proves libtui costs
# a non-user 0 bytes by pinning anc.bin, builds the LLVM-MOS targets, and
# reports size and headroom. --stage-only stops before the emulator command,
# which it prints for the owner to run.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/maux-tui.log"
mkdir -p "$ROOT/build/reports"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

# Run one gcc host suite and fail the script unless its last line reports the
# exact failure count we expect.
run_suite() {
    name=$1; src=$2; inc=$3
    say "== $name (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
    gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$inc" \
        -o "$ROOT/build/$name.bin" "$src" 2>&1 | tee -a "$LOG"
    "$ROOT/build/$name.bin" > "$ROOT/build/$name.out" 2>&1 || true
    cat "$ROOT/build/$name.out" >> "$LOG"
    tail=$(tail -1 "$ROOT/build/$name.out")
    say "$tail"
    case "$tail" in *"0 failures") ;; *) say "test-maux-tui: $name failed"; exit 1;; esac
}

run_suite tui_core_host_test "$ROOT/apps/maux/tui_core_host_test.c" "$ROOT/sdk/maux/include"
run_suite mktemp_host_test  "$ROOT/apps/maux/mktemp_host_test.c"  "$ROOT/apps/maux"

say "== 0 B for non-users: anc.bin must be unchanged (libtui is a separate, GC-able object) =="
# The pin is the A2-652 build, made before libtui existed. libtui lives in
# libmaux.a as its own object with -ffunction-sections; --gc-sections drops it
# for a program that never calls it, so a change here means it leaked.
PIN=e5f474190df9323b9ef0a70401fe8729f29a88850407f0ce21e637f5c3715291
stage_make "bin/maux-llvm/anc.bin" >>"$LOG" 2>&1
GOT=$(sha256sum "$ROOT/build/bin/maux-llvm/anc.bin" | awk '{print $1}')
if [ "$GOT" != "$PIN" ]; then
    say "test-maux-tui: anc.bin changed ($GOT != $PIN): libtui is not free for non-users"
    exit 1
fi
say "  anc.bin unchanged: $GOT ($(stat -c %s "$ROOT/build/bin/maux-llvm/anc.bin") B)"

say "== target builds (LLVM-MOS, maux-llvm pattern rule) =="
for t in tuidemo mktemp; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
done

if [ "$STAGE" = 1 ]; then
    say "test-maux-tui: --stage-only PASS (0 MAME invocations)"
    exit 0
fi
say "== emulator command (owner-run; not executed here) =="
say "  scripts/emu-run.sh -p target -f 1800 -k 'tuidemo -n{CR}mktemp -p /tmp{CR}echo tui done{CR}'"
say "test-maux-tui: HOST preflight PASS"
