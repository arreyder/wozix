#!/bin/sh
# A2-698: adversarial LCP/IPCP ConfReq option lengths under ASan + UBSan.
#
#   scripts/test-ppp-asan.sh
#
# A2-681 proved three stack-buffer overflows in the confreq option-copy paths
# at 66a3097. This gate drives the same over-long, zero-length and ack-tail
# vectors through ppp_input() and requires zero sanitizer diagnostics.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

LOG="$ROOT/build/reports/ppp-opt-asan.log"
mkdir -p "$ROOT/build/reports"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }

say "== ppp option ASan/UBSan suite (gcc -fsanitize=address,undefined) =="
gcc -std=c99 -Wall -Wextra -Werror -O1 -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer \
    -I "$ROOT/os/maux/netd" -o "$ROOT/build/ppp_opt_host_test" \
    "$ROOT/os/maux/netd/ppp_opt_host_test.c" "$ROOT/os/maux/netd/ppp_core.c" \
    2>&1 | tee -a "$LOG"

ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1 \
    "$ROOT/build/ppp_opt_host_test" > "$ROOT/build/ppp_opt_host_test.out" 2>&1 || true
cat "$ROOT/build/ppp_opt_host_test.out" >> "$LOG"
TAIL=$(tail -1 "$ROOT/build/ppp_opt_host_test.out")
say "$TAIL"
case "$TAIL" in *"0 failures") ;; *) say "test-ppp-asan: FAIL"; exit 1;; esac

if grep -qE 'ERROR: (Address|Leak)Sanitizer|runtime error' "$ROOT/build/ppp_opt_host_test.out"; then
    say "test-ppp-asan: sanitizer diagnostics found"
    exit 1
fi
say "test-ppp-asan: PASS (0 sanitizer errors)"
