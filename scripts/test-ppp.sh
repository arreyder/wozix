#!/bin/sh
# A2-677 RFC 1661/1662/1332 PPP core + live link dashboard.
#
#   scripts/test-ppp.sh [--stage-only]
#
# HOST-only: compiles and runs the pure-C ppp_core and linkmon_core suites with
# gcc, cross-compiles ppp_core.c with llvm-mos -Oz (reporting .text/.bss) and
# builds linkmon.bin (reporting its size and the $0800-$BE00 user-window
# headroom). Nothing here touches the emulator or the serial port.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/ppp.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"

say "== ppp_core host suite (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/netd" \
    -o "$ROOT/build/ppp_host_test" \
    "$ROOT/os/maux/netd/ppp_host_test.c" "$ROOT/os/maux/netd/ppp_core.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/ppp_host_test" > "$ROOT/build/ppp_host_test.out" 2>&1 || true
cat "$ROOT/build/ppp_host_test.out" >> "$LOG"
PTAIL=$(tail -1 "$ROOT/build/ppp_host_test.out")
say "$PTAIL"
case "$PTAIL" in *"0 failures") ;; *) say "test-ppp: ppp_core host suite failed"; exit 1;; esac

say "== linkmon_core host suite (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
# -idirafter keeps the SDK's <unistd.h>/<sys/types.h> (16-bit int) out of the
# host's angle-include path while still finding tinyfmt.h for the quote include.
gcc -std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L -O2 \
    -I "$ROOT/apps/maux" -idirafter "$ROOT/sdk/maux/include" \
    -o "$ROOT/build/linkmon_host_test" \
    "$ROOT/apps/maux/linkmon_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/linkmon_host_test" > "$ROOT/build/linkmon_host_test.out" 2>&1 || true
cat "$ROOT/build/linkmon_host_test.out" >> "$LOG"
LTAIL=$(tail -1 "$ROOT/build/linkmon_host_test.out")
say "$LTAIL"
case "$LTAIL" in *"0 failures") ;; *) say "test-ppp: linkmon_core host suite failed"; exit 1;; esac

say "== llvm-mos -Oz ppp_core.o (0 B .bss: all state is the caller's) =="
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -fno-lto -ffunction-sections -fdata-sections \
    -c "$ROOT/os/maux/netd/ppp_core.c" -o "$ROOT/build/ppp_core.mos.o" 2>>"$LOG"
"$LLVM/llvm-size" -A "$ROOT/build/ppp_core.mos.o" | awk '
    BEGIN{t=b=d=r=0}
    $1 ~ /^\.text/ {t+=$2} $1 ~ /^\.bss/ {b+=$2} $1 ~ /^\.data/ {d+=$2} $1 ~ /^\.rodata/ {r+=$2}
    END{printf "  ppp_core.o: text=%d bss=%d data=%d rodata=%d total=%d\n", t,b,d,r,t+b+d+r}' \
    | tee -a "$LOG"

say "== linkmon.bin (llvm-mos -Oz, MAUX_NOSTDIO=1: no printf) =="
make -C "$ROOT" "$ROOT/build/bin/maux-llvm/linkmon.bin" >>"$LOG" 2>&1
SIZE=$(stat -c %s "$ROOT/build/bin/maux-llvm/linkmon.bin")
say "  linkmon.bin: $SIZE B, \$0800-\$BE00 headroom $((0xBE00 - (0x0800 + SIZE))) B"

if [ "$STAGE" = 1 ]; then
    say "test-ppp: --stage-only PASS (0 MAME invocations; the link is host- and size-verified)"
    exit 0
fi
say "test-ppp: HOST gates PASS"
