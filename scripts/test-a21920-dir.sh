#!/usr/bin/env bash
# test-a21920-dir.sh -- the SDK directory reader against synthesized
# ProDOS directory blocks (A2-1920).
#
# sdk/maux/common/dir.c reads the 512-byte blocks a direct-boot kernel
# serves.  A Minix v2 directory holding a name longer than ProDOS's 15
# characters is synthesized with 56-byte entries (e[39] full length,
# e[40..54] the continuation), so the SDK must read the entry geometry from
# the block header instead of assuming 39 bytes.
#
# sdk/maux/common/test/dir_host_test.c builds narrow (39/13) and wide (56/9)
# fixtures in a temp file and reads them through the real opendir()/
# readdir()/closedir() and maux_opendir()/maux_readdir() paths, including
# the boundary lengths 1, 14, 15, 16, 17 ("cogs-ab-bench.msh"), 29, 30 and
# a two-block wide directory.
#
# Host-only.  This driver builds the head reader (plain + ASan/UBSan) and
# the base revision (fa9eb352) and requires:
#   * head: every check passes;
#   * base: the wide-name checks fail (the pre-fix reader truncates at 15).
# A2-3139 also covers SYS_VROOT op 5: success 0 is an ordinary path, while an
# error keeps the synthetic-directory fallback.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
W=${TMPDIR:-/tmp}/a21920-dir
rm -rf "$W"
mkdir -p "$W"
trap 'rm -rf "$W"' EXIT

CC=${CC:-cc}
BASE=${BASE:-fa9eb352}
TEST=sdk/maux/common/test/dir_host_test.c
INC=(-I sdk/maux/include -I sdk/maux/common)
# dir.c reads maux_path as a 16-bit address; on the host that is a pointer
# cast (the test never takes the synthetic-directory path).
WARN=(-Wno-pointer-to-int-cast -Wno-int-to-pointer-cast)

build() { # tag source flags...
    local tag=$1 src=$2; shift 2
    "$CC" -std=c99 -Wall -Wextra -Werror "${WARN[@]}" "$@" "${INC[@]}" \
        "$TEST" "$src" -o "$W/$tag"
}

echo "== head dir.c (plain + ASan/UBSan) =="
build head sdk/maux/common/dir.c
build asan sdk/maux/common/dir.c \
    -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all

echo "== base dir.c ($BASE) =="
git show "$BASE:sdk/maux/common/dir.c" >"$W/dir-base.c"
build base "$W/dir-base.c"

fail=0
"$W/head" >"$W/head.log" 2>&1 || fail=1
tail -1 "$W/head.log"
ASAN_OPTIONS=detect_leaks=0 "$W/asan" >"$W/asan.log" 2>&1 || fail=1
tail -1 "$W/asan.log"
if grep -qE 'AddressSanitizer|runtime error|LeakSanitizer' "$W/asan.log"; then
    echo "FAIL: sanitizer finding" >&2
    fail=1
fi

set +e
"$W/base" >"$W/base.log" 2>&1
brc=$?
set -e
tail -1 "$W/base.log"
if [ "$brc" = 0 ]; then
    echo "FAIL: base dir.c passed -- the wide-name regression is not covered" >&2
    fail=1
fi

if [ "$fail" = 0 ]; then
    echo "A2-1920 dir reader: PASS (head green, base red, plain + ASan/UBSan)"
fi
exit "$fail"
