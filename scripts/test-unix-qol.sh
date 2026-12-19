#!/usr/bin/env bash
# test-unix-qol.sh -- A2-1070: the Unix admin/daily-driver QoL pack on the
# HOST (no MAME, no Docker): every new tool's pure core under ASan/UBSan, the
# ZX02 CLI decoder against the Go reference (internal/zx02), and the userdb
# editor against a scratch /etc/passwd.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export PYTHONDONTWRITEBYTECODE=1
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
export GOCACHE="${GOCACHE:-$ROOT/build/gocache}"
export GOPATH="${GOPATH:-$ROOT/build/gopath}"
W=$(mktemp -d "${TMPDIR:-/tmp}/a2-qol.XXXXXX")
trap 'rm -rf "$W"' EXIT
CFLAGS="-std=gnu99 -g -Wall -Wextra -Werror -fsanitize=address,undefined -I apps/maux/test/hostinc -I apps/maux"

echo "== unix-qol: pure cores (ASan/UBSan) =="
gcc $CFLAGS -o "$W/pgrep" apps/maux/pgrep_host_test.c
"$W/pgrep"
gcc $CFLAGS -o "$W/nice" apps/maux/nice_host_test.c   # A2-1619
"$W/nice"
gcc $CFLAGS -o "$W/which" apps/maux/which_host_test.c
"$W/which"
gcc $CFLAGS -o "$W/watch" apps/maux/watch_host_test.c
"$W/watch"
gcc $CFLAGS -o "$W/free" apps/maux/free_host_test.c
"$W/free"
gcc $CFLAGS -o "$W/rc_login" apps/maux/rc_login_host_test.c
"$W/rc_login"
gcc $CFLAGS -o "$W/tree" apps/maux/tree_host_test.c
"$W/tree"
# A2-1835: tree.c against a single-slot readdir mock (sdk/maux semantics).
gcc $CFLAGS -idirafter sdk/maux/include -Dmain=tree_main -c apps/maux/tree.c -o "$W/tree-walk.o"
gcc $CFLAGS -idirafter sdk/maux/include -c apps/maux/tree_readdir_host_test.c -o "$W/tree-walk-test.o"
gcc $CFLAGS -o "$W/tree-readdir" "$W/tree-walk.o" "$W/tree-walk-test.o"
"$W/tree-readdir" /a21835
"$W/tree-readdir" /nodots
gcc $CFLAGS -o "$W/doas" apps/maux/doas_host_test.c
"$W/doas"
gcc $CFLAGS -o "$W/userdb" apps/maux/userdb_host_test.c
mkdir "$W/db"
"$W/userdb" "$W/db"

echo "== unix-qol: ZX02 CLI decoder against the Go reference =="
mkdir -p build/qol/zx02ref
cat >build/qol/zx02ref/main.go <<'GO'
// zx02ref -- test-only reference for the unzx02 host test: encode stdin or
// decode stdin with the same internal/zx02 the lab tooling uses.
package main

import (
	"io"
	"os"

	"apple2-lab/internal/zx02"
)

func main() {
	if len(os.Args) != 2 {
		os.Exit(2)
	}
	data, err := io.ReadAll(os.Stdin)
	if err != nil {
		os.Exit(1)
	}
	switch os.Args[1] {
	case "enc":
		os.Stdout.Write(zx02.Compress(data))
	case "dec":
		out, err := zx02.Decode(data, 4*1024*1024)
		if err != nil {
			os.Stderr.WriteString(err.Error())
			os.Exit(1)
		}
		os.Stdout.Write(out)
	default:
		os.Exit(2)
	}
}
GO
go build -o "$W/zx02ref" ./build/qol/zx02ref
gcc $CFLAGS -o "$W/unzx02" apps/maux/unzx02_host_test.c
python3 - "$W" <<'PY'
import os, random, sys

w = sys.argv[1]
r = random.Random(20261214)
vecs = [
    b"hello world\n",
    (b"apple2-lab zx02 " * 400)[:5000],
    bytes(r.randrange(256) for _ in range(3000)),
    b"\x00" * 4096,
    b"abcd" * 2500,
    bytes(r.choice(b"the quick brown fox") for _ in range(6000)),
    bytes((i // 64) & 0xFF for i in range(10000)),
    bytes((i // 16) & 0xFF for i in range(8192)),  # period 4096: a window-edge match
]
for i, v in enumerate(vecs):
    with open(os.path.join(w, "in%d" % i), "wb") as f:
        f.write(v)
PY
n=0
raw=0
for f in "$W"/in*; do
    [ -f "$f" ] || continue
    "$W/zx02ref" enc <"$f" >"$f.zx02"
    if [ ! -s "$f.zx02" ]; then
        raw=$((raw + 1))            # the encoder chose the raw-block fallback
        continue
    fi
    "$W/zx02ref" dec <"$f.zx02" >"$f.go"
    cmp "$f" "$f.go"
    "$W/unzx02" "$f.zx02" "$f"
    n=$((n + 1))
done
echo "unix-qol: $n ZX02 streams decode bit-exactly both ways ($raw raw-fallback inputs skipped)"

echo "test-unix-qol: PASS"
