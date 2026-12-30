#!/bin/sh
# A2-648 bench/workstation diagnostics pack: hostname, lsslot, lsblk, nc.
#
#   scripts/test-maux-diag-pack.sh [--stage-only]
#
# HOST-only: compiles and runs the pure-C core unit test for all four tools,
# builds the LLVM-MOS .bin targets, and reports size and headroom. --stage-only
# stops before the emulator command, which it prints for the owner to run.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/maux-diag-pack.log"
mkdir -p "$ROOT/build/reports"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

say "== diagnostics cores (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/diag_core_host_test" "$ROOT/apps/maux/diag_core_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/diag_core_host_test" 2>&1 | tee -a "$LOG" >/dev/null
TAIL=$("$ROOT/build/diag_core_host_test" 2>&1 | tail -1)
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-maux-diag-pack: core unit test failed"; exit 1;; esac

say "== host(1) /etc/hosts + reply core (A2-652) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/host_core_host_test" "$ROOT/apps/maux/host_core_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/host_core_host_test" 2>&1 | tee -a "$LOG" >/dev/null
HTAIL=$("$ROOT/build/host_core_host_test" 2>&1 | tail -1)
say "$HTAIL"
case "$HTAIL" in *"0 failures") ;; *) say "test-maux-diag-pack: host core unit test failed"; exit 1;; esac

say "== diag pack 2 cores: sscstat / ramtest / blkbench (A2-653) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/diag_pack2_host_test" "$ROOT/apps/maux/diag_pack2_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/diag_pack2_host_test" 2>&1 | tee -a "$LOG" >/dev/null
DTAIL=$("$ROOT/build/diag_pack2_host_test" 2>&1 | tail -1)
say "$DTAIL"
case "$DTAIL" in *"0 failures") ;; *) say "test-maux-diag-pack: diag pack 2 core unit test failed"; exit 1;; esac

say "== target builds (LLVM-MOS, maux-llvm pattern rule) =="
for t in hostname lsslot lsblk nc host sscstat ramtest blkbench; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
done

if [ "$STAGE" = 1 ]; then
    say "test-maux-diag-pack: --stage-only PASS (0 MAME invocations)"
    exit 0
fi
say "== emulator command (owner-run; not executed here) =="
say "  scripts/emu-run.sh -p target -f 1800 -k 'hostname{CR}lsslot{CR}lsblk{CR}host apple2e{CR}hostname lab1{CR}hostname{CR}'"
say "test-maux-diag-pack: HOST preflight PASS"
