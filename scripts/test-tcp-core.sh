#!/bin/sh
# A2-711 minimal RFC 793 TCP core (tcp_core.c) host suite.
#
#   scripts/test-tcp-core.sh [--stage-only]
#
# HOST-only: builds tcp_host_test (two tcp_ctx instances wired through
# packet queues plus hand-built raw segments) with gcc -Werror and
# fortify, reruns it under ASan+UBSan, cross-compiles tcp_core.c with
# llvm-mos -Oz and reports object sizes and sizeof(tcp_ctx). Nothing here
# touches the emulator, a serial port, or the network.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

LOG="$ROOT/build/reports/tcp-core.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
NETD="$ROOT/os/maux/netd"

say "== tcp_core host suite (gcc -std=c99 -Wall -Wextra -Werror -O2 fortify) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -D_FORTIFY_SOURCE=3 -I "$NETD" \
    -o "$ROOT/build/tcp_host_test" \
    "$NETD/tcp_host_test.c" "$NETD/tcp_core.c" "$NETD/ipv4_core.c" \
    "$NETD/vjhc.c" "$NETD/slip_crc.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/tcp_host_test" > "$ROOT/build/tcp_host_test.out" 2>&1 || true
cat "$ROOT/build/tcp_host_test.out" >> "$LOG"
TTAIL=$(tail -1 "$ROOT/build/tcp_host_test.out")
say "$TTAIL"
case "$TTAIL" in *"0 failures") ;; *) say "test-tcp-core: host suite failed"; exit 1;; esac

say "== tcp_core host suite (ASan+UBSan) =="
gcc -std=c99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -I "$NETD" \
    -o "$ROOT/build/tcp_host_test_asan" \
    "$NETD/tcp_host_test.c" "$NETD/tcp_core.c" "$NETD/ipv4_core.c" \
    "$NETD/vjhc.c" "$NETD/slip_crc.c" 2>&1 | tee -a "$LOG"
# detect_leaks=0: LeakSanitizer cannot run under the sandbox ptrace and
# aborts at exit even on a clean run; ASan+UBSan checks still apply.
ASAN_OPTIONS=detect_leaks=0 "$ROOT/build/tcp_host_test_asan" > "$ROOT/build/tcp_host_test_asan.out" 2>&1 || true
cat "$ROOT/build/tcp_host_test_asan.out" >> "$LOG"
ATAIL=$(tail -1 "$ROOT/build/tcp_host_test_asan.out")
say "$ATAIL"
case "$ATAIL" in *"0 failures") ;; *) say "test-tcp-core: ASan/UBSan suite failed"; exit 1;; esac

say "== llvm-mos -Oz tcp_core.o (A2-712 targets: text <= 10240 B, sizeof(tcp_ctx) <= 3072 B) =="
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -fno-lto -ffunction-sections -fdata-sections \
    -c "$NETD/tcp_core.c" -o "$ROOT/build/tcp_core.mos.o" 2>>"$LOG"
"$LLVM/llvm-size" -A "$ROOT/build/tcp_core.mos.o" | awk '
    BEGIN{t=b=d=r=0}
    $1 ~ /^\.text/ {t+=$2} $1 ~ /^\.bss/ {b+=$2} $1 ~ /^\.data/ {d+=$2} $1 ~ /^\.rodata/ {r+=$2}
    END{printf "  tcp_core.o: text=%d bss=%d data=%d rodata=%d total=%d\n", t,b,d,r,t+b+d+r}' \
    | tee -a "$LOG"
say "  per-function attribution (llvm-nm --size-sort, largest last):"
"$LLVM/llvm-nm" --size-sort --print-size "$ROOT/build/tcp_core.mos.o" 2>/dev/null \
    | grep " [tT] " | tail -12 | tee -a "$LOG"

say "== 1-bank netd combined object budget (A2-712) =="
say "  (object .text sums at identical -Oz flags; no Apple II linker script ships in"
say "   this SDK install, so a linked LTO elf is not available -- sums are the budget)"
SUM4=0
for f in slip_crc ipv4_core vjhc tcp_core ppp_core; do
    "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -fno-lto -ffunction-sections -fdata-sections \
        -c "$NETD/$f.c" -o "$ROOT/build/$f.mos.o" 2>>"$LOG"
    T=$("$LLVM/llvm-size" -A "$ROOT/build/$f.mos.o" \
        | awk '$1 ~ /^\.text/ {t+=$2} END{print t}')
    say "  $f.o text=$T"
    SUM4=$((SUM4 + T))
    if [ "$f" = tcp_core ]; then
        say "  slip+ipv4+vjhc+tcp text=$SUM4"
    fi
done
say "  +ppp_core text=$SUM4 (1-bank ceiling ~46500 B before netd/IPC/libc)"

say "== sizeof(tcp_ctx) / sizeof(tcp_conn) (host; 6502 ints are 16-bit) =="
printf '#include <stdio.h>\n#include "tcp_core.h"\nint main(void){printf("ctx=%%zu conn=%%zu\\n",sizeof(tcp_ctx),sizeof(tcp_conn));return 0;}\n' \
    > "$ROOT/build/tcp_sizeof.c"
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$NETD" \
    -o "$ROOT/build/tcp_sizeof" "$ROOT/build/tcp_sizeof.c" \
    "$NETD/tcp_core.c" "$NETD/ipv4_core.c" "$NETD/vjhc.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/tcp_sizeof" | tee -a "$LOG"

say "test-tcp-core: PASS"
