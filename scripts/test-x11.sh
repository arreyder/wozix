#!/bin/sh
# A2-666 remote-display X11 stretch: libx11-lite + xhello + xsysmon.
#
#   scripts/test-x11.sh [--stage-only]
#
# HOST-only: runs the libx11-lite suite with gcc (every request byte-checked,
# the event decoder, and a forked loopback mock X11 server driving a whole
# handshake + Expose + KeyPress exchange), then builds the two LLVM-MOS apps.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/x11.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
X="$ROOT/os/maux/x11"

say "== libx11-lite host suite (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -DX11_HOST -I "$X" \
    -o "$ROOT/build/x11_host_test" "$X/host_test.c" "$X/x11_proto.c" "$X/x11_client.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/x11_host_test" > "$ROOT/build/x11_host_test.out" 2>&1 || true
cat "$ROOT/build/x11_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/x11_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-x11: the suite failed"; exit 1;; esac

say "== target builds (LLVM-MOS) =="
for t in xhello xsysmon; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    [ "$((0xBE00 - 0x$end))" -lt 0 ] && { say "  $t.bin overflows \$BE00"; exit 1; }
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
done

if [ "$STAGE" = 1 ]; then
    say "test-x11: --stage-only PASS (0 MAME invocations; the owner runs it against a real X server)"
    exit 0
fi
say "test-x11: HOST gates PASS"
