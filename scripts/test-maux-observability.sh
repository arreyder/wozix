#!/bin/sh
# M6 observability tools: utime(1) and iotop(1) -- HOST preflight (A2-631).
#
#   scripts/test-maux-observability.sh [--stage-only]
#
# HOST-only: compiles and runs the pure-C core unit test, builds both LLVM-MOS
# userland binaries with the maux-llvm pattern rule, reports their size and
# headroom, and asserts the 0-kernel-bytes property (the on-disk patch series
# is exactly what the branch committed: no added, removed or edited patch
# files and no other kernel-tree edits). `--stage-only` stops before the
# emulator command, which it prints for the owner to run.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
# A2-634: shared fresh-checkout preflight (build/, GOFLAGS, toolchain, absolute
# Makefile targets). See scripts/lib/stage-preflight.sh.
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1

LOG="$ROOT/build/reports/maux-observability.log"
: > "$LOG"

say() { echo "$@" | tee -a "$LOG"; }

say "== observability core unit tests (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/obs_host_test" "$ROOT/apps/maux/obs_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/obs_host_test" 2>&1 | tee -a "$LOG" >/dev/null
TAIL=$("$ROOT/build/obs_host_test" 2>&1 | tail -1)
say "$TAIL"
case "$TAIL" in
*"0 failures") ;;
*) say "test-maux-observability: core unit test failed"; exit 1 ;;
esac

say "== iotop main-path tests (drives iotop_run against stubbed KSTAT) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L -DIOTOP_TEST_MAIN \
    -I "$ROOT/apps/maux/test-double" -I "$ROOT/apps/maux" \
    -o "$ROOT/build/obs_iotop_main_test" \
    "$ROOT/apps/maux/obs_iotop_main_test.c" "$ROOT/apps/maux/iotop.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/obs_iotop_main_test" 2>&1 | tee -a "$LOG" >/dev/null
TAIL=$("$ROOT/build/obs_iotop_main_test" 2>&1 | tail -1)
say "$TAIL"
case "$TAIL" in
*"0 failures") ;;
*) say "test-maux-observability: iotop main-path test failed"; exit 1 ;;
esac

say "== target build (LLVM-MOS, maux-llvm pattern rule) =="
# The Makefile's $(BIN) is absolute (ROOT := $(abspath .)), so the target must
# be spelled absolutely or make reports "No rule to make target".
# stage_make resolves the target under build/, i.e. the absolute spelling
# $(BIN) requires (ROOT := $(abspath .) makes $(BIN)/bin absolute).
stage_make bin/maux-llvm/utime.bin >>"$LOG" 2>&1
stage_make bin/maux-llvm/iotop.bin >>"$LOG" 2>&1
for tool in utime iotop; do
    BIN="$ROOT/build/bin/maux-llvm/$tool.bin"
    MAP="$ROOT/build/bin/maux-llvm/$tool.map"
    [ -f "$BIN" ] || { say "test-maux-observability: $BIN missing"; exit 1; }
    size=$(stat -c %s "$BIN")
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    head=$((0xBE00 - 0x$end))
    say "  $tool.bin: $size B, image end \$$(echo "$end" | tr 'a-f' 'A-F'), headroom to \$BE00: $head B"
    [ "$head" -gt 0 ] || { say "test-maux-observability: $tool.bin over \$BE00"; exit 1; }
done

say "== 0 kernel bytes =="
PATCHES=$(ls "$ROOT"/third_party/patches/maux/*.patch | wc -l)
# A2-649: the M6 gate hardcoded 15 (the stage/a2-620-m6-manifest count), but a
# merged line legitimately carries more (e.g. the M7 0016-0022 on the card
# branch). What must hold is that the on-disk series is exactly what this
# branch committed: no added, removed or edited patch files and no other
# kernel-tree edits (an uncommitted kernel change is what would silently
# invalidate the tools' "0 kernel patches" property).
PINNED=$(git -C "$ROOT" ls-files 'third_party/patches/maux/*.patch' | wc -l)
say "  local maux patch series: $PATCHES patch(es) on disk, $PINNED committed"
[ "$PATCHES" -eq "$PINNED" ] || { say "test-maux-observability: patch series changed (uncommitted add/remove)"; exit 1; }
KDIFF=$(git -C "$ROOT" status --porcelain -- os/maux third_party/patches | wc -l)
say "  kernel/patch files modified in the worktree: $KDIFF"
[ "$KDIFF" -eq 0 ] || { say "test-maux-observability: kernel files changed"; exit 1; }

if [ "$STAGE" = 1 ]; then
    say "test-maux-observability: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

say "== emulator command (owner-run; not executed here) =="
say "  scripts/emu-run.sh -p target -f 1800 -k 'utime ls /bin{CR}iotop -b -n 3{CR}'"
say "test-maux-observability: HOST preflight PASS"
