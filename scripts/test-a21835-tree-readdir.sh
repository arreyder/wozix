#!/usr/bin/env bash
# test-a21835-tree-readdir.sh -- tree must not hold a `struct dirent *`
# across a readdir() call.
#
# sdk/maux dir.c hands back one shared per-DIR slot (&d->ent.p) from every
# readdir(); glibc returns a distinct buffer per entry, so the A2-1822
# lookahead peek in tree.c listed the *next* entry's name on guest (shifted
# list, duplicated last entry) while the host differential stayed green.
#
# apps/maux/tree_readdir_host_test.c links the real tree.c against a mock
# opendir/readdir/closedir with SDK single-slot semantics.  This driver
# builds it plain and under ASan/UBSan and checks two things:
#   * the current tree.c prints OK for both fixture roots (dots and no dots);
#   * the base revision ($BASE, default 57d3ba43) prints MISMATCH and exits 3
#     -- the regression test really does catch the pre-fix bug.
#
# Host-only: no MAME, no image build.  Exit 0 only when both hold.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
W=$(mktemp -d "${TMPDIR:-/tmp}/a21835.XXXXXX")
trap 'rm -rf "$W"' EXIT

CC=${CC:-cc}
BASE=${BASE:-57d3ba43}
INC=(-I apps/maux -idirafter sdk/maux/include)
HOSTTEST=apps/maux/tree_readdir_host_test.c

git show "$BASE:apps/maux/tree.c" >"$W/tree-base.c"

build() { # variant tag source.c
    local v=$1 tag=$2 src=$3
    local flags=(-std=gnu99 -g -Wall -Wextra -Werror "${INC[@]}")
    if [ "$v" = asan ]; then
        flags+=(-O1 -fno-sanitize-recover=all -fsanitize=address,undefined)
    else
        flags+=(-O2)
    fi
    "$CC" "${flags[@]}" -c "$HOSTTEST" -o "$W/test-$v.o"
    "$CC" "${flags[@]}" -Dmain=tree_main -c "$src" -o "$W/tree-$tag-$v.o"
    "$CC" "${flags[@]}" -o "$W/tree-$tag-$v" \
        "$W/tree-$tag-$v.o" "$W/test-$v.o"
}

fail=0
for v in plain asan; do
    build "$v" fixed apps/maux/tree.c
    build "$v" base "$W/tree-base.c"

    for root in /a21835 /nodots; do
        echo "== $v: fixed $root (must print OK) =="
        ASAN_OPTIONS=detect_leaks=0 "$W/tree-fixed-$v" "$root" || fail=1
    done

    for root in /a21835 /nodots; do
        echo "== $v: base $root (must reproduce the bug) =="
        set +e
        out=$(ASAN_OPTIONS=detect_leaks=0 "$W/tree-base-$v" "$root" 2>&1)
        rc=$?
        set -e
        printf '%s\n' "$out" | tail -2
        if [ "$rc" != 3 ] || ! printf '%s\n' "$out" | grep -q '^MISMATCH$'; then
            echo "FAIL: $v $root: base revision did not reproduce (rc=$rc)" >&2
            fail=1
        fi
    done
done

if [ "$fail" = 0 ]; then
    echo "A2-1835 tree readdir: PASS (fixed OK, base mismatched, plain + ASan/UBSan)"
fi
exit "$fail"
