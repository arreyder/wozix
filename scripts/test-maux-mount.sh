#!/bin/sh
# A2-1391 mount table suite: the Bank-59 mount core, the /bin/mount +
# /bin/umount pure core, and the two LLVM-MOS tools (size, $BE00 headroom,
# soft-stack gate). HOST-only, no MAME.
#
#   scripts/test-maux-mount.sh [--stage-only]
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

LOG="$ROOT/build/reports/maux-mount.log"
mkdir -p "$ROOT/build/reports" "$ROOT/build"
: > "$LOG"
say() { echo "$@" | tee -a "$LOG"; }
tail1() { tail -1 "$1"; }

say "== Bank-59 mount core (gcc -std=c99 -Wall -Wextra -Werror) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -o "$ROOT/build/mount_core_host_test" \
    "$ROOT/os/maux/direct/mount_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/mount_core_host_test" >"$ROOT/build/mount_core_host_test.out" 2>&1
cat "$ROOT/build/mount_core_host_test.out" >>"$LOG"
case "$(tail1 "$ROOT/build/mount_core_host_test.out")" in
    *"0 failures") say "  $(tail1 "$ROOT/build/mount_core_host_test.out")" ;;
    *) say "test-maux-mount: bank mount core failed"; exit 1 ;;
esac

say "== /bin/mount + /bin/umount core (gcc) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/direct" \
    -I "$ROOT/sdk/maux/include" -o "$ROOT/build/mount_tool_host_test" \
    "$ROOT/apps/maux/mount_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/mount_tool_host_test" >"$ROOT/build/mount_tool_host_test.out" 2>&1
cat "$ROOT/build/mount_tool_host_test.out" >>"$LOG"
case "$(tail1 "$ROOT/build/mount_tool_host_test.out")" in
    *"0 failures") say "  $(tail1 "$ROOT/build/mount_tool_host_test.out")" ;;
    *) say "test-maux-mount: tool core failed"; exit 1 ;;
esac
say "  sample mount output:"
grep '^row: ' "$ROOT/build/mount_tool_host_test.out" | sed 's/^row: /    /' | tee -a "$LOG"

say "== tools (LLVM-MOS) =="
for t in mount umount; do
    stage_make "bin/maux-llvm/$t.bin" >>"$LOG" 2>&1
    BIN="$ROOT/build/bin/maux-llvm/$t.bin"
    MAP="$ROOT/build/bin/maux-llvm/$t.map"
    [ -f "$BIN" ] || { say "  $t.bin missing"; exit 1; }
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    if [ "$((0xBE00 - 0x$end))" -lt 256 ]; then
        say "  $t.bin has less than 256 B below \$BE00"; exit 1
    fi
    say "  $t.bin: $(stat -c %s "$BIN") B, image end \$$(echo "$end" | tr a-f A-F), headroom $((0xBE00 - 0x$end)) B"
done
python3 -I -B "$ROOT/scripts/check-tool-stack.py" --selftest \
    "$ROOT/build/bin/maux-llvm/mount.bin.elf" \
    "$ROOT/build/bin/maux-llvm/umount.bin.elf" >>"$LOG" 2>&1 ||
    { say "test-maux-mount: soft-stack gate failed"; tail -5 "$LOG"; exit 1; }
say "  soft-stack gate PASS (mount, umount)"

say "test-maux-mount: PASS"
