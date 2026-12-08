#!/usr/bin/env bash
# A2-548: HOST-only runner for the read-only ProDOS core + pdcp tool.
#
#   scripts/test-prodos-ro-pdcp.sh
#
# Builds a real ProDOS .po with scripts/mkprodos_test_image.py, validates it
# with two independent readers (acx + Go internal/prodos), runs the gcc
# differential host test and the pdcp CLI E2E, builds the maux-llvm pdcp.bin
# and records its $BE00 headroom + the prodos_ro.o llvm-mos footprint.
# Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
ACX="$ROOT/toolchains/.install/bin/acx"
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-prodos-ro-pdcp: llvm-mos missing at $LLVM" >&2; exit 1; }
[ -x "$ACX" ] || { echo "test-prodos-ro-pdcp: acx missing at $ACX" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-548.XXXXXX)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/src"

echo "== build ProDOS test image =="
python3 scripts/mkprodos_test_image.py "$WORK/test.po" --src-dir "$WORK/src"

echo "== independent oracle: acx (AppleCommander) =="
"$ACX" info -d "$WORK/test.po" | sed -n '1,9p'
"$ACX" list -r -d "$WORK/test.po" | sed -n '1,20p'

echo "== independent oracle: Go internal/prodos ReadFile =="
mkdir -p build/pdcpcheck
cat > build/pdcpcheck/main.go <<'GO'
package main

import (
	"crypto/sha256"
	"encoding/hex"
	"fmt"
	"os"

	"apple2-lab/internal/prodos"
)

func main() {
	data, err := os.ReadFile(os.Args[1])
	if err != nil {
		panic(err)
	}
	im := &prodos.Image{Data: data}
	es, err := im.Walk()
	if err != nil {
		panic(err)
	}
	for _, e := range es {
		switch e.StorageType {
		case prodos.StorageSeedling, prodos.StorageSapling, prodos.StorageTree:
			b, err := im.ReadFile(e)
			if err != nil {
				panic(err)
			}
			h := sha256.Sum256(b)
			fmt.Printf("%s %d %s\n", e.Path, len(b), hex.EncodeToString(h[:]))
		}
	}
}
GO
go run ./build/pdcpcheck "$WORK/test.po" | tee "$WORK/go.txt"
python3 - "$WORK" <<'PY'
import hashlib, os, sys
work = sys.argv[1]
ok = True
n = 0
for line in open(os.path.join(work, "go.txt")):
    parts = line.split()
    if len(parts) != 3:
        continue
    path, size, sha = parts
    fn = os.path.join(work, "src", path.replace("/", "_"))
    if not os.path.exists(fn):
        print("MISSING src", fn)
        ok = False
        continue
    d = open(fn, "rb").read()
    if hashlib.sha256(d).hexdigest() != sha or int(size) != len(d):
        print("go-oracle MISMATCH", path)
        ok = False
    else:
        n += 1
print("go internal/prodos oracle: %d files byte-exact" % n)
sys.exit(0 if ok and n == 7 else 1)
PY

echo "== gcc differential host test =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/prodos_ro_host_test" \
    "$ROOT/os/maux/vfs/prodos_ro_host_test.c" "$ROOT/os/maux/vfs/prodos_ro.c"
"$WORK/prodos_ro_host_test" "$WORK/test.po" "$WORK/src"

echo "== pdcp host CLI E2E =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/pdcp_host" "$ROOT/apps/maux/pdcp.c" "$ROOT/os/maux/vfs/prodos_ro.c"
"$WORK/pdcp_host" ls "$WORK/test.po" /BIN
"$WORK/pdcp_host" cat "$WORK/test.po" /ETC/RC.CONF | cmp - "$WORK/src/ETC_RC.CONF" && echo "cli cat RC.CONF ok"
"$WORK/pdcp_host" cat "$WORK/test.po" /BIN/BIG.BIN | cmp - "$WORK/src/BIN_BIG.BIN" && echo "cli cat BIG.BIN (tree) ok"
"$WORK/pdcp_host" cat "$WORK/test.po" /BIN/MID.BIN | cmp - "$WORK/src/BIN_MID.BIN" && echo "cli cat MID.BIN (sapling) ok"
"$WORK/pdcp_host" cp "$WORK/test.po" /USR/LOG/MESSAGES "$WORK/out_msgs" && cmp "$WORK/out_msgs" "$WORK/src/USR_LOG_MESSAGES" && echo "cli cp MESSAGES ok"

echo "== maux-llvm pdcp.bin =="
mkdir -p "$ROOT/build"
timeout 2400 make maux-sdk "$ROOT/build/bin/maux-llvm/pdcp.bin" >"$WORK/maux-build.log" 2>&1
echo "maux build warnings=$(grep -icE ': warning:' "$WORK/maux-build.log") errors=$(grep -icE ': error:' "$WORK/maux-build.log")"
grep -iE ': (warning|error):' "$WORK/maux-build.log" | head || true
python3 - "$ROOT" <<'PY'
import hashlib, sys, os
root = sys.argv[1]
p = os.path.join(root, "build/bin/maux-llvm/pdcp.bin")
mp = os.path.join(root, "build/bin/maux-llvm/pdcp.map")
size = os.path.getsize(p)
top = 0
for line in open(mp):
    if "__maux_image_end" in line:
        top = int(line.split()[0], 16)
sha = hashlib.sha256(open(p, "rb").read()).hexdigest()
print("pdcp.bin %d B end=$%04X headroom_to_$BE00=%d sha=%s" % (size, top, 0xBE00 - top, sha))
PY

echo "== llvm-mos prodos_ro.o footprint =="
for OPT in -Os -Oz; do
    OUT="$WORK/prodos_ro${OPT}.o"
    "$LLVM/mos-common-clang" -mcpu=mos65c02 "$OPT" -fno-lto -Wall -Wextra -Werror \
        -ffunction-sections -fdata-sections -c -o "$OUT" "$ROOT/os/maux/vfs/prodos_ro.c"
    echo "--- $OPT ---"
    "$LLVM/llvm-size" -A "$OUT"
    "$LLVM/llvm-size" -A "$OUT" | awk -v O="$OPT" '
        /\.text/   { t += $2 }
        /\.rodata/ { r += $2 }
        /\.bss/    { b += $2 }
        END { printf "TOTAL(%s prodos_ro): .text=%d .rodata=%d .bss=%d\n", O, t, r, b }'
done

echo "test-prodos-ro-pdcp: PASS (0 MAME)"
