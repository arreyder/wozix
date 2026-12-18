#!/usr/bin/env bash
# A2-1696: seq and hexdump C changes vs the base commit, on the host, byte for
# byte.
#
# Builds the base (git show) and the working-tree source of each tool with
# gcc, then runs a battery of argument vectors / binary fixtures / output
# modes and compares stdout, stderr and exit status byte for byte.  seq is
# also compared against the host coreutils seq where the semantics agree, and
# hexdump -C against a small golden set, so a shared bug cannot pass as
# "identical".
#
# Usage: scripts/test-a21696-equivalence.sh [BASE_COMMIT]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BASE="${1:-2ebd6c96}"
W="$(mktemp -d)"
trap 'rm -rf "$W"' EXIT
fail=0

for v in base new; do
    for tool in seq hexdump; do
        if [ "$v" = base ]; then
            git -C "$ROOT" show "$BASE:apps/maux/$tool.c" >"$W/$tool-$v.c"
        else
            cp "$ROOT/apps/maux/$tool.c" "$W/$tool-$v.c"
        fi
        gcc -O1 -Wall -Wextra -I "$ROOT/apps/maux" -o "$W/$tool-$v" "$W/$tool-$v.c"
    done
done

run() { # run <tool> <tag> [args...]
    local tool=$1 tag=$2; shift 2
    _run_each "$tool" "$tag" "" "$@"
}

runin() { # runin <tool> <tag> <stdin-file> [args...]
    local tool=$1 tag=$2 stdin_file=$3; shift 3
    _run_each "$tool" "$tag" "$stdin_file" "$@"
}

_run_each() {
    local tool=$1 tag=$2 stdin_file=$3; shift 3
    local v
    for v in base new; do
        set +e
        if [ -n "$stdin_file" ]; then
            "$W/$tool-$v" "$@" <"$stdin_file" >"$W/$tool-$tag-$v.out" 2>"$W/$tool-$tag-$v.err"
        else
            "$W/$tool-$v" "$@" >"$W/$tool-$tag-$v.out" 2>"$W/$tool-$tag-$v.err"
        fi
        echo "$?" >"$W/$tool-$tag-$v.rc"
        set -e
        # argv[0] appears in usage/getopt errors; normalize the build path only
        sed -i "s|$W/$tool-$v|$tool|g" "$W/$tool-$tag-$v.err"
    done
    for part in out err rc; do
        if ! cmp -s "$W/$tool-$tag-base.$part" "$W/$tool-$tag-new.$part"; then
            echo "FAIL: $tool $tag ($part) base != new"
            diff "$W/$tool-$tag-base.$part" "$W/$tool-$tag-new.$part" | head -6 || true
            fail=1
        fi
    done
    echo "ok: $tool $tag"
}

# ---------------------------------------------------------------- seq -------
run seq plain 1 100
run seq zero 0
run seq one 7
run seq down 5 -2 -7
run seq upstep 1 3 10
run seq negatives -10 -3
run seq w1 -w 1 10
run seq w2 -w 1 10 99
run seq w3 -w 1 100
run seq w4 -w 0 1 12345
run seq wneg -w -12 1 -3
run seq wbig -w 9990 1 10010
run seq wbig2 -w 65000 1 65600
run seq wnegbig -w -2147483630 5 -2147483600
run seq sep1 -s , 1 10
run seq sep2 -s " " 1 3 10
run seq sepempty -s "" 1 3
run seq sepjoin -s, 1 3
run seq big1 1000000 1000010
run seq big2 2147483600 2147483610
run seq big3 999999 1000001
run seq big4 -1 1
run seq big5 -2147483647 3 -2147483640
run seq big6 4294967000 4294967010
run seq big7 -100000 12345 100000
run seq big8 2000000000 2000000010
run seq bad1 abc
run seq bad2 1 0 5
run seq bad3 1 2 3 4
run seq bad4 -x 5
run seq bad5
run seq dash - 3
run seq dashdash -- 1 3

# coreutils oracle for seq (same syntax subset; -w and -s included)
if command -v seq >/dev/null 2>&1; then
    for spec in "1 100" "-w 1 10" "-w 0 1 12345" "-s , 1 10" "5 -2 -7" "-2147483647 3 -2147483640"; do
        # shellcheck disable=SC2086
        host_seq=$(seq $spec)
        new_seq=$("$W/seq-new" $spec)
        if [ "$host_seq" != "$new_seq" ]; then
            echo "FAIL: seq coreutils oracle '$spec'"
            fail=1
        else
            echo "ok: seq oracle '$spec'"
        fi
    done
fi

# ------------------------------------------------------------- hexdump ------
head -c 4096 /dev/urandom >"$W/rand4k"
head -c 1 /dev/urandom >"$W/rand1"
head -c 16 /dev/urandom >"$W/rand16"
head -c 17 /dev/urandom >"$W/rand17"
head -c 15 /dev/urandom >"$W/rand15"
head -c 100000 /dev/urandom >"$W/rand100k"
: >"$W/empty"
printf 'ABC\n' >"$W/text"
printf 'The quick brown fox jumps over the lazy dog.\n' >"$W/fox"
# 64 zero bytes: two identical rows + a final short row exercise the '*' path
head -c 64 /dev/zero >"$W/zeros"
# every byte value once, plus escapes (NUL, BEL, TAB, LF, VT, FF, CR, DEL, high)
python3 - "$W/allbytes" <<'PY'
import sys
open(sys.argv[1], 'wb').write(bytes(range(256)))
PY
head -c 48 /dev/zero >"$W/zeros48"

for f in rand4k rand1 rand16 rand17 rand15 rand100k empty text fox allbytes zeros zeros48; do
    for m in "" -C -b -c -x -d -o; do
        # shellcheck disable=SC2086
        run hexdump "m${m:-def}-$f" $m "$W/$f"
    done
    run hexdump "mv-$f" -v "$W/$f"
    run hexdump "mn-$f" -n 7 "$W/$f"
    run hexdump "ms-$f" -s 5 "$W/$f"
    run hexdump "mns-$f" -n 20 -s 10 "$W/$f"
    run hexdump "mnbig-$f" -n 999999999 "$W/$f"
done
run hexdump multi "$W/rand16" "$W/rand17"
runin hexdump stdin "$W/allbytes"
runin hexdump stdin-C "$W/fox" -C
runin hexdump stdin-dash "$W/rand17" -
run hexdump missing "$W/does-not-exist" "$W/text"
run hexdump usage -Z
run hexdump help -h

# golden -C output for a known 4-byte input (offset, one space, hex groups,
# short-row column padding, ASCII gutter)
printf 'ABC\n' >"$W/golden-in"
"$W/hexdump-new" -C "$W/golden-in" >"$W/golden.out"
cat >"$W/golden.exp" <<'EOF'
00000000  41 42 43 0a                                       |ABC.|
00000004
EOF
if ! cmp -s "$W/golden.exp" "$W/golden.out"; then
    echo "FAIL: hexdump -C golden output"
    diff "$W/golden.exp" "$W/golden.out" || true
    fail=1
else
    echo "ok: hexdump -C golden"
fi

echo "== equivalence: $([ "$fail" = 0 ] && echo PASS || echo FAIL)"
exit "$fail"
