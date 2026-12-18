#!/bin/sh
# A2-1374 shared Linux-style resolver + route table: sdk/maux cores, /bin/route,
# the ksockcli clients (httpget/nc) and host(1).
#
#   scripts/test-maux-resolve-route.sh [--stage-only]
#
# HOST-only, no MAME: the pure resolver/route cores under gcc, the A2-652
# /etc/hosts wrapper regression, then the LLVM-MOS targets with sizes,
# $BE00 headroom and the soft-stack gate. --stage-only is accepted for
# host-scripts symmetry; this suite has no emulator phase.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

[ "${1:-}" = "--stage-only" ] || :
LOG="$ROOT/build/reports/maux-resolve-route.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

say "== resolver core (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L \
    -o "$ROOT/build/resolve_core_host_test" "$ROOT/sdk/maux/common/resolve_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/resolve_core_host_test" > "$ROOT/build/resolve_core_host_test.out" 2>&1
cat "$ROOT/build/resolve_core_host_test.out" >> "$LOG"
RTAIL=$(tail -1 "$ROOT/build/resolve_core_host_test.out")
say "$RTAIL"
case "$RTAIL" in *"0 failures") ;; *) say "test-maux-resolve-route: resolve core failed"; exit 1;; esac

say "== route core (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -o "$ROOT/build/route_core_host_test" "$ROOT/sdk/maux/common/route_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/route_core_host_test" > "$ROOT/build/route_core_host_test.out" 2>&1
cat "$ROOT/build/route_core_host_test.out" >> "$LOG"
TTAIL=$(tail -1 "$ROOT/build/route_core_host_test.out")
say "$TTAIL"
case "$TTAIL" in *"0 failures") ;; *) say "test-maux-resolve-route: route core failed"; exit 1;; esac

say "== host(1) /etc/hosts wrapper regression (A2-652) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/host_core_host_test" "$ROOT/apps/maux/host_core_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/host_core_host_test" > "$ROOT/build/host_core_host_test.out" 2>&1
cat "$ROOT/build/host_core_host_test.out" >> "$LOG"
HTAIL=$(tail -1 "$ROOT/build/host_core_host_test.out")
say "$HTAIL"
case "$HTAIL" in *"0 failures") ;; *) say "test-maux-resolve-route: host core failed"; exit 1;; esac

say "== target builds (LLVM-MOS) =="
# A2-1614: the four wired clients join the size/headroom gate. A2-1626:
# a2xterm resolves too, its resolver compiled into the LC overlay; the extra
# check below keeps that overlay and its heap gate honest.
for t in route host httpget nc telnet gopher timesync a2xterm; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    if [ "$((0xBE00 - 0x$end))" -lt 256 ]; then
        say "  $t.bin has less than 256 B below \$BE00"; exit 1
    fi
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
    python3 -I -B "$ROOT/scripts/check-tool-stack.py" --selftest "$BIN.elf" >>"$LOG" 2>&1 ||
        { tail -5 "$LOG"; say "test-maux-resolve-route: $t's soft stack does not fit"; exit 1; }
    say "  $(tail -1 "$LOG")"
done

# A2-1626: a2xterm's resolver lives in .lc.text. The overlay must fit the
# 12,032 B LC window (the link asserts it) and the resolver must really be
# there, not silently back in the flat image; heap_start stays under $B700.
AMAP="$ROOT/build/bin/maux-llvm/a2xterm.map"
lcsz=$(awk '$NF==".lc" && $1=="d000" {print $3; exit}' "$AMAP")
hs=$(grep -m1 '__heap_start = ABSOLUTE' "$AMAP" | awk '{print $1}')
cd_at=$(awk '$NF=="chip_dns" {print $1; exit}' "$AMAP")
case "$cd_at" in d*|e*|f*) ;; *) say "  a2xterm: chip_dns is not in the LC overlay (\$${cd_at:-none})"; exit 1;; esac
[ "$((0x$hs))" -le "$((0xB700))" ] || { say "  a2xterm: __heap_start \$$hs is past \$B700"; exit 1; }
say "  a2xterm LC: $((0x$lcsz)) B of 12032 ($((12032 - 0x$lcsz)) B free), chip_dns at \$$(echo "$cd_at" | tr a-f A-F), heap_start \$$(echo "$hs" | tr a-f A-F) ($((0xB700 - 0x$hs)) B under \$B700)"

say "test-maux-resolve-route: HOST gates PASS (0 MAME invocations)"
