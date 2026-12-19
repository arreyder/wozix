#!/usr/bin/env bash
# test-a21785-equivalence.sh -- A2-1785: jq's stdio -> raw-I/O conversion
# must not change a single byte of stdout, stderr or the exit code.
#
# The base is 562a60c7's apps/maux/jq.c (fopen/fread/fprintf, the A2-1770
# batched-output revision); the head is the worktree's.  Both are compiled
# for the HOST with the same flags and driven through jq_run() with the real
# argv, so the whole program -- argument parsing, filters, error text,
# exit codes -- is compared byte for byte over a fixture matrix that covers
# every branch of the new read path: file/stdin, the exact JQ_IN_MAX
# boundary (4096 accepted, 4097 rejected), empty input, a missing file, a
# directory, multi-file runs, -r/-c/-h/--help and an unknown flag.
#
# Usage: scripts/test-a21785-equivalence.sh [--base REV] [--keep]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
BASE=562a60c7
KEEP=0
while [ $# -gt 0 ]; do
    case "$1" in
        --base) BASE=$2; shift 2 ;;
        --keep) KEEP=1; shift ;;
        *) echo "usage: $0 [--base REV] [--keep]" >&2; exit 2 ;;
    esac
done

W=${TMPDIR:-/tmp}/a21785-equiv
rm -rf "$W"; mkdir -p "$W/base" "$W/head" "$W/fx" "$W/out"
cleanup() { [ "$KEEP" = 1 ] || rm -rf "$W"; }
trap cleanup EXIT

git show "$BASE:apps/maux/jq.c" > "$W/base/jq.c"
cp apps/maux/jq.c "$W/head/jq.c"

cat > "$W/driver.c" <<'EOF'
int jq_run(int argc, char *argv[]);
int main(int argc, char *argv[]) { return jq_run(argc, argv); }
EOF

CFLAGS="-std=c99 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L"
gcc $CFLAGS -c "$W/driver.c" -o "$W/driver.o"
# The base has no tinyfmt.h dependency; the head needs the SDK's quoted
# include root, exactly as scripts/test-host-scripts.sh passes it.
gcc $CFLAGS -Dmain=jq_main -I apps/maux -c "$W/base/jq.c" -o "$W/base/jq.o"
gcc $CFLAGS -Dmain=jq_main -iquote sdk/maux/include -I apps/maux -c "$W/head/jq.c" -o "$W/head/jq.o"
gcc "$W/driver.o" "$W/base/jq.o" -o "$W/jq-base"
gcc "$W/driver.o" "$W/head/jq.o" -o "$W/jq-head"

python3 - "$W/fx" <<'PY'
import os, sys
d = sys.argv[1]
docs = {
    'doc1.json': b'{"a":1}\n',
    'doc2.json': b'[1,2,3]\n',
    'doc3.json': b'{"a":[1,2,3],"b":"x y","c":{"d":null}}\n',
    'esc.json': b'{"s":"a\\"b\\\\c\\nd\\u00e9","n":-1.5e3}\n',
    'deep.json': b'[[[[[[[[[[1]]]]]]]]]]\n',
    'empty.json': b'',
    'utf.json': b'{"t":"caf\xc3\xa9"}\n',
    'ws.json': b'  {  "a" : 1 }  \n',
}
# The JQ_IN_MAX boundary: a JSON string is N+2 bytes for N filler chars.
for n in (4095, 4096, 4097):
    docs['exact%d.json' % n] = b'"' + b'a' * (n - 2) + b'"'
for k, v in docs.items():
    open(os.path.join(d, k), 'wb').write(v)
PY

checks=0; fails=0
run() {  # run <tag> <stdin-file-or-empty> args...
    local tag=$1 sin=$2; shift 2
    local side rc
    for side in base head; do
        # jq's own non-zero exits (bad filter, empty input, ...) are part of
        # the comparison, so the runner must not trip set -e on them.
        set +e
        if [ -n "$sin" ]; then
            "$W/jq-$side" "$@" <"$sin" >"$W/out/$tag.$side.out" 2>"$W/out/$tag.$side.err"
        else
            "$W/jq-$side" "$@" </dev/null >"$W/out/$tag.$side.out" 2>"$W/out/$tag.$side.err"
        fi
        rc=$?
        set -e
        echo "$rc" > "$W/out/$tag.$side.rc"
    done
    checks=$((checks + 1))
    local ext
    for ext in out err rc; do
        if ! cmp -s "$W/out/$tag.base.$ext" "$W/out/$tag.head.$ext"; then
            fails=$((fails + 1))
            echo "FAIL: $tag ($ext differs)"
            diff "$W/out/$tag.base.$ext" "$W/out/$tag.head.$ext" | head -4 || true
            return
        fi
    done
}

for doc in doc1.json doc2.json doc3.json esc.json deep.json empty.json \
           exact4095.json exact4096.json exact4097.json utf.json ws.json missing.json; do
    run "f-$doc-def" "" "$W/fx/$doc"
    run "f-$doc-dot" "" "." "$W/fx/$doc"
    run "f-$doc-r"   "" -r "." "$W/fx/$doc"
    run "f-$doc-c"   "" -c "." "$W/fx/$doc"
done
for filt in '.' '.a' '.a[1]' '.a[]' 'keys' 'length' '.[0]' '.c.d' '.s' '.n' \
            'bad..' '..' '.a.' '.a[99]'; do
    run "q-$(echo "$filt" | tr -c 'a-z0-9' '_')" "" "$filt" "$W/fx/doc3.json"
done
run "m-two-files"         "" "." "$W/fx/doc1.json" "$W/fx/doc2.json"
run "m-file-then-missing" "" "." "$W/fx/doc1.json" "$W/fx/missing.json"
run "s-doc3"              "$W/fx/doc3.json" "."
run "s-doc3-r"            "$W/fx/doc3.json" -r '.a[]'
run "s-empty"             "$W/fx/empty.json" "."
run "s-exact4097"         "$W/fx/exact4097.json" "."
run "h-dash-h"            "" -h
run "h-dash-dash-help"    "" --help
run "h-unknown-flag"      "" -x
run "h-filter-after-dashdash" "" -- -r
run "d-directory"         "" "." "$W/fx"

if [ "$fails" -eq 0 ]; then
    echo "A2-1785 jq equivalence: PASS ($checks cases, stdout/stderr/rc byte-identical)"
else
    echo "A2-1785 jq equivalence: FAIL ($checks cases, $fails with differences)"
    exit 1
fi
