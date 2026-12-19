#!/bin/sh
# A2-1942 (F4): host regression for du on a relative nested directory
# (the A2-1928 `tarin` shape: tarin/a.txt, tarin/sub/b.txt).
# Builds the shipped apps/maux/du.c with host headers via a shim dir
# (tinyfmt.h + cli_help.h are header-only), then runs:
#   du tarin        -> rc 0, prints tarin/sub and tarin totals
#   du -s tarin     -> rc 0, one total line naming tarin
#   du tarin/sub    -> rc 0
#   du missing-dir  -> rc 1 (POSIX error exit preserved)
# HOST only: no MAME, no emulator. Exit 0 iff all checks pass.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/a2-1942-du.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM
mkdir -p "$TMP/shim" "$TMP/work/tarin/sub"
cp "$ROOT/sdk/maux/include/tinyfmt.h" "$ROOT/apps/maux/cli_help.h" \
   "$ROOT/apps/maux/du_core.h" "$TMP/shim/"
printf 'one\n' > "$TMP/work/tarin/a.txt"
printf 'two\n' > "$TMP/work/tarin/sub/b.txt"
gcc -std=gnu99 -Wall -Wextra -O0 -I "$TMP/shim" \
    -o "$TMP/du-host" "$ROOT/apps/maux/du.c"
fails=0
check() { # name, condition-result(0/1)
    if [ "$2" -eq 0 ]; then echo "ok: $1"; else echo "FAIL: $1"; fails=1; fi
}
cd "$TMP/work"
out=$("$TMP/du-host" tarin 2>"$TMP/err"); rc=$?
echo "$out"
[ "$rc" -eq 0 ]; check "du tarin rc=0" $?
case "$out" in *tarin/sub*) ok=0;; *) ok=1;; esac
check "du tarin prints tarin/sub total" $ok
case "$out" in *tarin) ok=0;; *) ok=1;; esac
check "du tarin prints tarin total" $ok
out=$("$TMP/du-host" -s tarin 2>/dev/null); rc=$?
echo "$out"
[ "$rc" -eq 0 ]; check "du -s tarin rc=0" $?
case "$out" in *tarin*) ok=0;; *) ok=1;; esac
check "du -s tarin prints a total naming tarin" $ok
"$TMP/du-host" tarin/sub >/dev/null 2>&1; rc=$?
[ "$rc" -eq 0 ]; check "du tarin/sub rc=0" $?
rc=0; "$TMP/du-host" no-such-dir >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 1 ]; check "du missing operand rc=1 (POSIX)" $?
if [ "$fails" -eq 0 ]; then echo "test-a21942-du: PASS"; else echo "test-a21942-du: FAIL"; exit 1; fi
