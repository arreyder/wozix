#!/bin/sh
# A2-663 Native IP-over-Serial Batch B: netd + ifconfig/route/nslookup/a2dump.
#
#   scripts/test-ip-serial-tools.sh [--stage-only]
#
# HOST-only: runs the Batch B core suite with gcc (netd_ipc, ifconfig, dns_core,
# a2dump_core and the framed end-to-end ICMP/UDP/DNS pipeline), then builds the
# five LLVM-MOS targets and reports their sizes and headroom below $BE00.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/ip-serial-tools.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
D="$ROOT/os/maux/netd"

say "== Batch B core suite (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$D" -I "$ROOT/apps/maux" \
    -o "$ROOT/build/ip_serial_tools_host_test" \
    "$D/netd_host_test.c" "$D/slip_crc.c" "$D/vjhc.c" "$D/ipv4_core.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/ip_serial_tools_host_test" > "$ROOT/build/ip_serial_tools_host_test.out" 2>&1 || true
cat "$ROOT/build/ip_serial_tools_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/ip_serial_tools_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-ip-serial-tools: core suite failed"; exit 1;; esac

say "== target builds (LLVM-MOS) =="
for t in netd ifconfig route nslookup a2dump; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    if [ "$((0xBE00 - 0x$end))" -lt 0 ]; then
        say "  $t.bin overflows \$BE00"; exit 1
    fi
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
done

if [ "$STAGE" = 1 ]; then
    say "test-ip-serial-tools: --stage-only PASS (0 MAME invocations; Batch C owns the emulator run)"
    exit 0
fi
say "test-ip-serial-tools: HOST gates PASS"
