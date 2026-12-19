#!/bin/sh
# M7+ Minix userland pack: chmod/chown/ln/readlink/sync/df -- HOST
# preflight (A2-697).
#
#   scripts/test-maux-minix-userland.sh [--stage-only]
#
# HOST-only: compiles and runs the pure-C core unit test (chmod octal +
# symbolic, chown passwd/group + numeric, df superblock/bitmap/usage,
# ln/readlink/sync/df arg parsing), builds all six LLVM-MOS -Oz target
# binaries (chmod.bin, chown.bin, ln.bin, readlink.bin, sync.bin, df.bin),
# reports exact sizes and headroom below $BE00, and asserts the
# 0-kernel-bytes property (patch series exactly as committed, no kernel
# tree edits). `--stage-only` stops before the emulator command, which it
# prints for the owner to run. Zero MAME/Docker invocations either way.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1   # A2-701: env links the toolchain itself
STAGE=0
[ "${1:-}" = "--stage-only" ] && STAGE=1
# A2-743 HOST guard: this suite never invokes MAME/Docker itself -- the
# emulator command it prints at the end is owner/Flash-run. Without
# --stage-only the HOST preflight below still runs unchanged; pass
# --stage-only to stop after the preflight.
if [ "$STAGE" = 0 ]; then
    echo "test-maux-minix-userland: HOST preflight only (no MAME/Docker invocations;" >&2
    echo "  the emulator command printed at the end is owner/Flash-run)" >&2
fi

LOG="$ROOT/build/reports/maux-minix-userland.log"
: > "$LOG"

say() { echo "$@" | tee -a "$LOG"; }

say "== minix userland core unit tests (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/minix_userland_host_test" \
    "$ROOT/apps/maux/minix_userland_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/minix_userland_host_test" > "$ROOT/build/reports/minix-userland-host-test.txt" 2>&1
TAIL=$(tail -1 "$ROOT/build/reports/minix-userland-host-test.txt")
cat "$ROOT/build/reports/minix-userland-host-test.txt" >> "$LOG"
say "$TAIL"
case "$TAIL" in
*"0 failures") ;;
*) say "test-maux-minix-userland: core unit test failed"; exit 1 ;;
esac

say "== fsck core unit checks (gcc -std=c99 -Wall -Wextra -Werror -O2) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/apps/maux" \
    -o "$ROOT/build/fsck_host_test" "$ROOT/apps/maux/fsck_host_test.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/fsck_host_test" > "$ROOT/build/reports/fsck-host-test.txt" 2>&1
FTAIL=$(tail -1 "$ROOT/build/reports/fsck-host-test.txt")
cat "$ROOT/build/reports/fsck-host-test.txt" >> "$LOG"
say "$FTAIL"
case "$FTAIL" in
*"0 failures") ;;
*) say "test-maux-minix-userland: fsck unit test failed"; exit 1 ;;
esac

say "== fsck differential vs Go a2minix (A2-699) =="
mkdir -p "$ROOT/build/tools"
(cd "$ROOT" && GOFLAGS="${GOFLAGS}" go build -o build/tools/a2minix ./cmd/a2minix) >>"$LOG" 2>&1
DOUT=$(python3 "$ROOT/scripts/fsck_differential.py" "$ROOT/build/tools/a2minix" \
    "$ROOT/build/fsck_host_test" "$ROOT/build/fsck-diff" 2>&1)
printf "%s\n" "$DOUT" >> "$LOG"
DTAIL=$(printf "%s\n" "$DOUT" | tail -1)
say "$DTAIL"
case "$DTAIL" in
*"PASS"*) ;;
*) say "test-maux-minix-userland: fsck differential failed"; exit 1 ;;
esac

say "== pwd/grp parser host tests (A2-705) =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/sdk/maux/common" \
    -o "$ROOT/build/pwd_host_test" "$ROOT/sdk/maux/common/pwd_host_test.c" \
    "$ROOT/sdk/maux/common/pwd_parse.c" 2>&1 | tee -a "$LOG"
"$ROOT/build/pwd_host_test" > "$ROOT/build/reports/pwd-host-test.txt" 2>&1
PTAIL=$(tail -1 "$ROOT/build/reports/pwd-host-test.txt")
cat "$ROOT/build/reports/pwd-host-test.txt" >> "$LOG"
say "$PTAIL"
case "$PTAIL" in
*"0 failures") ;;
*) say "test-maux-minix-userland: pwd parser test failed"; exit 1 ;;
esac

say "== fsck repair differential vs Go a2minix + fsck.minix (A2-710) =="
ROUT=$(python3 "$ROOT/scripts/fsck_repair_differential.py" "$ROOT/build/tools/a2minix" \
    "$ROOT/build/fsck_host_test" "$ROOT/build/fsck-repair-diff" 2>&1)
printf "%s\n" "$ROUT" >> "$LOG"
say "$(printf "%s\n" "$ROUT" | tail -1)"
case "$(printf "%s\n" "$ROUT" | tail -1)" in
*"PASS"*) ;;
*) say "test-maux-minix-userland: fsck repair differential failed"; exit 1 ;;
esac

say "== target builds (LLVM-MOS -Oz, explicit A2-697 rules) =="
for tool in chmod chown ln readlink sync df fsck du touch lsx id whoami groups; do
    stage_make "bin/maux-llvm/$tool.bin" >>"$LOG" 2>&1
done
for tool in chmod chown ln readlink sync df fsck du touch lsx id whoami groups; do
    BIN="$ROOT/build/bin/maux-llvm/$tool.bin"
    MAP="$ROOT/build/bin/maux-llvm/$tool.map"
    [ -f "$BIN" ] || { say "test-maux-minix-userland: $BIN missing"; exit 1; }
    size=$(stat -c %s "$BIN")
    end=$(grep -m1 '__data_end' "$MAP" | awk '{print $1}')
    head=$((0xBE00 - 0x$end))
    say "  $tool.bin: $size B, image end \$$(echo "$end" | tr 'a-f' 'A-F'), headroom to \$BE00: $head B"
    [ "$head" -gt 0 ] || { say "test-maux-minix-userland: $tool.bin over \$BE00"; exit 1; }
done

say "== 0 kernel bytes =="
PATCHES=$(ls "$ROOT"/third_party/patches/maux/*.patch | wc -l)
PINNED=$(git -C "$ROOT" ls-files 'third_party/patches/maux/*.patch' | wc -l)
say "  local maux patch series: $PATCHES patch(es) on disk, $PINNED committed"
[ "$PATCHES" -eq "$PINNED" ] || { say "test-maux-minix-userland: patch series changed (uncommitted add/remove)"; exit 1; }
# A2-1411: doc-only edits under os/maux (README/markdown) are not kernel
# changes; sources and the patch series still block the qualification.
KDIFF=$(git -C "$ROOT" status --porcelain -- os/maux third_party/patches |
    grep -vE '\.md$' | wc -l)
say "  kernel/patch files modified in the worktree: $KDIFF"
[ "$KDIFF" -eq 0 ] || { say "test-maux-minix-userland: kernel files changed"; exit 1; }

if [ "$STAGE" = 1 ]; then
    say "test-maux-minix-userland: --stage-only PASS (0 MAME invocations)"
    exit 0
fi

say "== emulator command (owner-run; not executed here) =="
say "  scripts/emu-run.sh -p target -f 1800 -k 'chmod 755 /bin{CR}df{CR}sync{CR}'"
say "test-maux-minix-userland: HOST preflight PASS"
