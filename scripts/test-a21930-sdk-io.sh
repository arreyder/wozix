#!/usr/bin/env bash
# test-a21930-sdk-io.sh -- A2-1930 HOST gate (no MAME): SDK disk/stdout
# amplification fixes from the A2-1924 audit.
#   1. pwd.c/grp.c: 10 getpwuid + 10 getgrgid = 2 opens (was 20), and the
#      setpwent/endpwent/endgrent invalidation contract.
#   2. ministdio.c: an 80-col screen of printf/putc lines = 1 write(1) per
#      line (was 2 with the 64 B buffer), byte-identical output; the 255 B
#      default and the MAUX_STDIO_BUF=64 opt-out build are both checked.
#   3. which: the single-stat predicate (apps/maux/which_host_test.c).
# Base (pre-fix) counts are measured from the A2-1924 base blobs when
# git can see A21930_BASE (default fa9eb352) and printed for comparison.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BASE=${A21930_BASE:-fa9eb352df61f741ee295286de5349151a6ee5d8}
W=$(mktemp -d "${TMPDIR:-/tmp}/a2-1930.XXXXXX")
trap 'rm -rf "$W"' EXIT
CC=${CC:-gcc}
CF="-std=gnu99 -O1 -U_FORTIFY_SOURCE -Wall -Wextra -Wno-unused-parameter -Wno-nonnull-compare"
FAKE="-Dopen=t_open -Dread=t_read -Dclose=t_close"

build_pwd() { # $1 = dir holding pwd.c grp.c
    $CC $CF -I sdk/maux/common $FAKE -o "$W/pwd-$2" \
        sdk/maux/common/pwd_cache_host_test.c "$1/pwd.c" "$1/grp.c" sdk/maux/common/pwd_parse.c
}
build_stdio() { # $1 = dir holding ministdio.c, $2 = tag, $3 = extra cflags
    $CC $CF ${3:-} -I sdk/maux/llvm-mos/test/hostinc -Dwrite=t_write -c -o "$W/ms-$2.o" "$1/ministdio.c"
    $CC $CF -I sdk/maux/llvm-mos/test/hostinc -o "$W/ms-$2" sdk/maux/llvm-mos/ministdio_host_test.c "$W/ms-$2.o"
}

echo "== A2-1930: pwd/grp open() count =="
if git cat-file -e "$BASE:sdk/maux/common/pwd.c" 2>/dev/null; then
    mkdir -p "$W/base"
    for f in sdk/maux/common/pwd.c sdk/maux/common/grp.c sdk/maux/llvm-mos/ministdio.c; do
        git show "$BASE:$f" > "$W/base/$(basename "$f")"
    done
    build_pwd "$W/base" base
    printf 'base:  '; "$W/pwd-base" | grep '^opens'
fi
build_pwd sdk/maux/common new
printf 'fixed: '; "$W/pwd-new" --expect-opens 2 | tee "$W/pwd.out" | grep '^opens'
tail -1 "$W/pwd.out"

echo "== A2-1930: ministdio write(1) count =="
if [ -f "$W/base/ministdio.c" ]; then
    build_stdio "$W/base" base
    printf 'base:  '; "$W/ms-base"
fi
build_stdio sdk/maux/llvm-mos new
printf 'fixed: '; "$W/ms-new" --expect-writes 25
# The MAUX_STDIO_BUF=64 opt-out (ping, fsck) behaves exactly like the base.
build_stdio sdk/maux/llvm-mos b64 -DOUT_BUF_SIZE=64u
printf 'opt64: '; "$W/ms-b64" --expect-writes 49

echo "== A2-1930: which single-stat predicate =="
$CC -std=gnu99 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I apps/maux/test/hostinc -I apps/maux -o "$W/which" apps/maux/which_host_test.c
"$W/which"
echo "test-a21930-sdk-io: PASS"
