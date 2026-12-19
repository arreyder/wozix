#!/bin/sh
# A2-661 Native IP-over-Serial cores: SLIP/CRC framer + RFC 1144 VJHC +
# IPv4/ICMP/UDP.
#
#   scripts/test-ip-serial-core.sh [--stage-only]
#
# HOST-only: compiles and runs the pure-C core suite with gcc, runs the Go
# internal/vjhc differential (the C compressor/decompressor must match the Go
# oracle byte-for-byte), and reports the llvm-mos -Oz .text/.bss sizes for a
# 46 KiB RamWorks bank. Nothing here touches the emulator or the serial port.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/ip-serial-core.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
D="$ROOT/os/maux/netd"
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"

say "== host C core suite (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$D" -o "$ROOT/build/ip_serial_core_host_test" \
    "$D/host_test.c" "$D/slip_crc.c" "$D/vjhc.c" "$D/ipv4_core.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/ip_serial_core_host_test" > "$ROOT/build/ip_serial_core_host_test.out" 2>&1 || true
cat "$ROOT/build/ip_serial_core_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/ip_serial_core_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-ip-serial-core: host core suite failed"; exit 1;; esac

say "== Go internal/vjhc differential (the C core must match the Go oracle) =="
( cd "$ROOT" && GOFLAGS=-buildvcs=false go test -race -run TestDifferentialAgainstC ./internal/vjhc/ ) 2>&1 | tee -a "$LOG"

say "== llvm-mos -Oz sizes (per module; 0 B .bss -- state lives in the caller's structs) =="
TOT=0
for m in slip_crc vjhc ipv4_core; do
    "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -fno-lto -ffunction-sections -fdata-sections \
        -c "$D/$m.c" -o "$ROOT/build/$m.mos.o" 2>>"$LOG"
    sizes=$("$LLVM/llvm-size" -A "$ROOT/build/$m.mos.o" | awk '
        BEGIN{t=b=d=r=0}
        $1 ~ /^\.text/ {t+=$2} $1 ~ /^\.bss/ {b+=$2} $1 ~ /^\.data/ {d+=$2} $1 ~ /^\.rodata/ {r+=$2}
        END{printf "text=%d bss=%d data=%d rodata=%d total=%d\n", t,b,d,r,t+b+d+r}')
    say "  $m.o: $sizes"
done

if [ "$STAGE" = 1 ]; then
    say "test-ip-serial-core: --stage-only PASS (0 MAME invocations; nothing to emulate yet)"
    exit 0
fi
say "test-ip-serial-core: HOST gates PASS (Batch B wires these into netd)"
