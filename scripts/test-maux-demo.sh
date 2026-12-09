#!/bin/sh
# A2-670 Fun & Demo batch: httpd (+ /metrics) + banner + fortune.
# A2-674 Batch 2: gopher (+ gopherd, ask).
#
#   scripts/test-maux-demo.sh [--stage-only]
#
# HOST-only: runs the pure-C core suites (HTTP parsing/routing/response building,
# the banner font, the fortune cookie parser, the Gopher menu parser and the
# ask JSON/wrap helpers), then builds the targets.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
LOG="$ROOT/build/reports/maux-demo.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

say "== tinyfmt helpers (A2-672; verdict is the exit code) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/sdk/maux/include" \
    -o "$ROOT/build/tinyfmt_host_test" "$ROOT/apps/maux/tinyfmt_host_test.c" 2>&1 | tee -a "$LOG"
if "$ROOT/build/tinyfmt_host_test"; then
    say "  tinyfmt: all helper checks passed (exit 0)"
else
    say "  tinyfmt: FAILED"; exit 1
fi

say "== Fun & Demo cores (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/demo_core_host_test" "$ROOT/apps/maux/demo_core_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/demo_core_host_test" > "$ROOT/build/demo_core_host_test.out" 2>&1 || true
cat "$ROOT/build/demo_core_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/demo_core_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-maux-demo: the core suite failed"; exit 1;; esac

say "== Batch 2 cores (gopher + ask) (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/gopher_ask_host_test" "$ROOT/apps/maux/gopher_ask_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/gopher_ask_host_test" > "$ROOT/build/gopher_ask_host_test.out" 2>&1 || true
cat "$ROOT/build/gopher_ask_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/gopher_ask_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-maux-demo: the Batch 2 core suite failed"; exit 1;; esac

say "== target builds (LLVM-MOS) =="
for t in httpd banner fortune gopher gopherd ask; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    [ "$((0xBE00 - 0x$end))" -lt 0 ] && { say "  $t.bin overflows \$BE00"; exit 1; }
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom to \$BE00: $((0xBE00 - 0x$end)) B"
done

if [ "$STAGE" = 1 ]; then
    say "test-maux-demo: --stage-only PASS (0 MAME invocations)"
    exit 0
fi
say "test-maux-demo: HOST gates PASS"
