#!/usr/bin/env bash
# Opt-in runtime memory profiler for representative maux workloads in MAME 0.285.
#
# Combines two zero-production-overhead profiling methods:
#   1. Diagnostic -Wl,--wrap=malloc/free + stack-painting builds in build/memprof/
#      (exact software stack HWM, hardware stack HWM, peak live heap, peak heap
#      span/fragmentation, alloc/free/fail counts, KSTAT banks).
#   2. External MAME Lua observer (A2_MEMWATCH=1) on UNMODIFIED production
#      binaries (msh, awk, vi, sort, netd, multi-process pipelines).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

ACX="$ROOT/toolchains/.install/bin/acx"
OUT="$ROOT/build/memprof"
mkdir -p "$OUT"

WRAP="-Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=free"
PROF="sdk/maux/llvm-mos/memprof.c"

echo "=== Building diagnostic memprof binaries (production binaries untouched) ==="
MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz $WRAP -o "$OUT/pevi.bin" apps/maux/evi.c "$PROF"
MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Oz $WRAP -o "$OUT/pcc.bin" apps/maux/cc.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/pbsort.bin" apps/maux/bsort.c "$PROF"
MAUX_NOSTDIO=1 sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/prgrep.bin" apps/maux/rgrep.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/ptar.bin" apps/maux/tar.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/phex.bin" apps/maux/hexdump.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/pfree.bin" apps/maux/free.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os $WRAP -o "$OUT/pctcp.bin" apps/maux/ctcp.c "$PROF"
sdk/maux/bin/mos-maux-clang -Os -ffunction-sections -fdata-sections $WRAP \
    -o "$OUT/psha256.bin" build/ports/sbase/src/sha256sum.c "$PROF" build/ports/sbase/libutil.a

cp "$ROOT/build/disks/maux-system.po" "$OUT/memprof.po"
for b in pevi pcc pbsort prgrep ptar phex pfree pctcp psha256; do
    B=$(echo "$b" | tr a-z A-Z)
    "$ACX" import -d "$OUT/memprof.po" --raw -t BIN -a 0x0800 --dir=BIN -n "$B" "$OUT/$b.bin" >/dev/null
done

cat > "$OUT/hello.c" <<'EOF'
#include <stdio.h>
int main(void){printf("hi\n");return 0;}
EOF

# Short guest scripts (avoid 128-byte TTY cooked line limit)
cat > "$OUT/r1.sh" <<'EOF'
echo "BSORT:"
pbsort /tmp/w1 >/tmp/s.out
echo "RGREP:"
prgrep -c "^a" /tmp/w1 >/dev/null
echo "TAR:"
ptar cf /tmp/t.tar /tmp/hello.c /tmp/w1
echo "HEX:"
phex /tmp/hello.c >/tmp/h.out
echo "SHA:"
psha256 /tmp/w1 >/dev/null
echo "R1_DONE"
EOF

cat > "$OUT/r2.sh" <<'EOF'
echo "FREE:"
pfree >/dev/null
echo "CC:"
pcc >/dev/null
echo "CTCP:"
pctcp >/dev/null
echo "EVI:"
echo ":q!" | pevi /tmp/hello.c >/tmp/e.out
echo "R2_DONE"
EOF

cat > "$OUT/r3.sh" <<'EOF'
echo "AWK_MSH_PIPE:"
awk '{c++}END{print "AWKC=" c}' /tmp/w1
sort /tmp/w1 >/tmp/ss.out
msh -c 'x=0; for i in 1 2 3 4; do x=$((x+i)); done; echo MSHX=$x; rgrep a /tmp/w1 | bsort | wc -l'
free
echo "R3_DONE"
EOF

"$ACX" import -d "$OUT/memprof.po" --raw -t TXT --dir=TMP -n HELLO.C "$OUT/hello.c" >/dev/null
"$ACX" import -d "$OUT/memprof.po" --raw -t TXT --dir=TMP -n R1.SH "$OUT/r1.sh" >/dev/null
"$ACX" import -d "$OUT/memprof.po" --raw -t TXT --dir=TMP -n R2.SH "$OUT/r2.sh" >/dev/null
"$ACX" import -d "$OUT/memprof.po" --raw -t TXT --dir=TMP -n R3.SH "$OUT/r3.sh" >/dev/null
"$ROOT/build/tools/a2disk" normalize "$OUT/memprof.po"

echo "=== MAME Run 1: bsort, rgrep, tar, hexdump, sha256sum ==="
scripts/emu-run.sh -i "$OUT/memprof.po" -o "$OUT/run1" -f 8000 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=6800 -e A2_RW_BANKS=64 -e A2_MEMWATCH=1 \
    -k $'msh /tmp/r1.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/run1/snap.png" | tee "$OUT/run1/screen80.txt"
echo "memwatch run1: $(cat "$OUT/run1/memwatch.json")"

echo "=== MAME Run 2: free, cc, ctcp, evi ==="
scripts/emu-run.sh -i "$OUT/memprof.po" -o "$OUT/run2" -f 6000 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=4800 -e A2_RW_BANKS=64 -e A2_MEMWATCH=1 \
    -k $'msh /tmp/r2.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/run2/snap.png" | tee "$OUT/run2/screen80.txt"
echo "memwatch run2: $(cat "$OUT/run2/memwatch.json")"

echo "=== MAME Run 3 (unmodified production): awk, sort, msh pipeline, free ==="
scripts/emu-run.sh -i "$OUT/memprof.po" -o "$OUT/run3" -f 8500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=7200 -e A2_RW_BANKS=64 -e A2_MEMWATCH=1 \
    -k $'msh /tmp/r3.sh\r'
"$ROOT/build/tools/a2screen" "$OUT/run3/snap.png" | tee "$OUT/run3/screen80.txt"
echo "memwatch run3: $(cat "$OUT/run3/memwatch.json")"

echo "=== MAME Run 4 (unmodified netd): netprobe + netd startup ==="
scripts/emu-run.sh -i "$ROOT/build/disks/maux-netd.po" -o "$OUT/run4" -f 3500 \
    -e A2_CAPS=off -e A2_KEY_DELAY=900 -e A2_POST_FRAMES=2200 -e A2_RW_BANKS=64 -e A2_MEMWATCH=1 \
    -k $'netprobe; ps\r'
"$ROOT/build/tools/a2screen" "$OUT/run4/snap.png" | tee "$OUT/run4/screen80.txt"
echo "memwatch run4: $(cat "$OUT/run4/memwatch.json")"
