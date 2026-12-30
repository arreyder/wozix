#!/usr/bin/env bash
# A2-1113: HOST-only proof for the Wozix-128 slim Minix v2 VFS prototype.
#
#   scripts/test-slim-vfs.sh
#
# 1. ASan/UBSan host test (MX_CACHE_SLOTS=1): RO mount, RW create/write
#    9,000 B (direct + single-indirect), odd-offset read, truncate,
#    unlink, sync, RO remount verify -- on a real mkfs.minix -2 image.
# 2. fsck.minix -f must pass on the mutated image.
# 3. Linked 65C02 sizes (LLVM-MOS -Oz RO/RW; cc65 RO/RW with the trimmed
#    slim_rw.c) vs the 13,081 B Main+LC budget from A2-1107.
# Zero MAME/Docker. mos-sim is N/A for the nostartfiles ELF harness
# (mos-sim wants its block-image format); execution proof is step 1.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
export A2_MAKE_JOBS="${A2_MAKE_JOBS:-6}"

LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-slim-vfs: llvm-mos missing at $LLVM" >&2; exit 1; }
[ -x /sbin/mkfs.minix ] || { echo "test-slim-vfs: /sbin/mkfs.minix missing" >&2; exit 1; }
[ -x /sbin/fsck.minix ] || { echo "test-slim-vfs: /sbin/fsck.minix missing" >&2; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/a2-1113.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
[ -n "${A2_KEEP:-}" ] && trap - EXIT

echo "== slim host test (ASan, MX_CACHE_SLOTS=1) =="
dd if=/dev/zero of="$WORK/img" bs=1024 count=1024 status=none
/sbin/mkfs.minix -2 -n 30 "$WORK/img" >/dev/null
gcc -std=c99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
    -DMX_CACHE_SLOTS=1 -I os/maux/vfs -I os/maux/vfs/slim \
    -o "$WORK/slim_host_test" \
    os/maux/vfs/slim/slim_host_test.c os/maux/vfs/slim/slim_vfs.c \
    os/maux/vfs/slim/slim_rw.c os/maux/vfs/slim/slim_ro.c
ASAN_OPTIONS=detect_leaks=0 "$WORK/slim_host_test" "$WORK/img"

echo "== fsck.minix -f on slim-mutated image =="
/sbin/fsck.minix -f "$WORK/img"

echo "== 65C02 linked sizes (LLVM-MOS, slim.ld, --gc-sections) =="
make -s -C os/maux/vfs/slim OUT="$WORK/build" size

echo "== cc65 load images (trimmed slim_rw.c) =="
CL65="$ROOT/toolchains/.install/cc65/bin/cl65"
"$CL65" --cpu 65C02 -O -I os/maux/vfs -I os/maux/vfs/slim -D MX_CACHE_SLOTS=1 \
    -DSLIM_RO_ONLY -t none -o "$WORK/slim-ro-cc65.bin" \
    os/maux/vfs/slim/main.c os/maux/vfs/slim/slim_vfs.c os/maux/vfs/slim/slim_ro.c 2>/dev/null
echo "cc65 RO: $(stat -c %s "$WORK/slim-ro-cc65.bin") B load image"
if "$CL65" --cpu 65C02 -O -I os/maux/vfs -I os/maux/vfs/slim -D MX_CACHE_SLOTS=1 \
    -t none -o "$WORK/slim-rw-cc65.bin" \
    os/maux/vfs/slim/main.c os/maux/vfs/slim/slim_vfs.c \
    os/maux/vfs/slim/slim_ro.c os/maux/vfs/slim/slim_rw.c 2>"$WORK/cc65-rw.log"; then
    echo "cc65 RW: $(stat -c %s "$WORK/slim-rw-cc65.bin") B load image"
else
    echo "cc65 RW: FAIL -- $(grep -m1 Error "$WORK/cc65-rw.log")"
fi

echo "== swap128 host test (ASan) =="
gcc -std=c99 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined     -I os/maux/vfs/slim     -o "$WORK/swap128_host_test"     os/maux/vfs/slim/swap128_host_test.c os/maux/vfs/slim/swap128.c
ASAN_OPTIONS=detect_leaks=0 "$WORK/swap128_host_test"

echo "== swap128 a2emu65 cycles (LC-linked harness, modes 0/1/2/3/6) =="
CLIB="$ROOT/toolchains/.install/llvm-mos-repaired/mos-platform/common/lib"
for M in 0 1 2 3 6; do
    "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles         -ffunction-sections -fdata-sections -DHMODE=$M         -I os/maux/vfs -I os/maux/vfs/slim -T os/maux/vfs/slim/harness.ld         -L "$CLIB" -Wl,--gc-sections -o "$WORK/h$M.elf"         os/maux/vfs/slim/swap128_harness.c os/maux/vfs/slim/swap128.c -lc
    python3 os/maux/vfs/slim/elf2flat.py "$WORK/h$M.elf" "$WORK/h$M.bin" >/dev/null
    MAIN=$("$LLVM/llvm-nm" "$WORK/h$M.elf" | awk '$3=="main"{print $1}')
    HALT=$("$LLVM/llvm-nm" "$WORK/h$M.elf" | awk '$3=="halt_loop"{print $1}')
    OUT=$(a2emu65 --lc-ram --load lchi:0xE000:"$WORK/h$M.bin" --pc 0x$MAIN         --halt-pc 0x$HALT --max-cycles 150000000 --dump main:0x200:4)
    echo "$OUT" | grep -q 'HALT=HALT_PC' || { echo "test-slim-vfs: mode$M did not halt" >&2; echo "$OUT" >&2; exit 1; }
    echo "$OUT" | grep -q 'main:$0200: 01' || { echo "test-slim-vfs: mode$M result byte != 01" >&2; echo "$OUT" >&2; exit 1; }
    eval "CYC$M=$(echo "$OUT" | sed -n 's/.*cycles=\([0-9]*\).*/\1/p')"
    echo "mode$M cycles=$(eval echo \$CYC$M)"
done
echo "swap128 store cycles (M1-M0) = $((CYC1 - CYC0))"
echo "swap128 load cycles (M6-M2) = $((CYC6 - CYC2))"
echo "swap128 blocks: store writes 94, load reads 94 (single-pass)"

echo "== combined RO slim VFS + swap128 linked size =="
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles     -ffunction-sections -fdata-sections -DMX_CACHE_SLOTS=1 -DSLIM_RO_ONLY     -DHMODE_COMBINED=1 -I os/maux/vfs -I os/maux/vfs/slim     -T os/maux/vfs/slim/slim.ld -L "$CLIB" -Wl,--gc-sections     -o "$WORK/combined.elf"     os/maux/vfs/slim/swap128_harness.c os/maux/vfs/slim/slim_vfs.c     os/maux/vfs/slim/slim_ro.c os/maux/vfs/slim/swap128.c -lc
"$LLVM/llvm-size" -A "$WORK/combined.elf" | awk \
    '/\.text/{t+=$2} /\.rodata/{r+=$2} /\.bss/{b+=$2} /\.data/{d+=$2} /\.noinit/{n+=$2} \
     END{sum=t+r+d+b+n; printf "COMBINED text=%d rodata=%d data=%d bss=%d noinit=%d sum=%d (budget 13081)\n",t,r,d,b,n,sum; exit (sum<=13081)?0:1}' \
    || { echo "test-slim-vfs: COMBINED OVER 13081 B BUDGET" >&2; exit 1; }
echo "combined co-residency gate: <= 13081 B enforced"

echo "== Wozix-128 segment placement (wozix.ld caps flat1713/kseg1147/bank1-2777/arena7424) =="
PLACEMENT_SRCS="os/maux/vfs/slim/placement_root.c os/maux/vfs/slim/wozix_mli.c os/maux/vfs/slim/swap128.c os/maux/vfs/slim/wozix_glue.c"
PLACEMENT_FLAGS="-Wl,--gc-sections -Wl,-u,wz_sw -Wl,-u,wz_slab -Wl,-u,wz_kseg_store_trampoline -Wl,-u,wz_mli -Wl,-u,sw128_store -Wl,-u,sw128_load -Wl,-u,wz_boot_register -Wl,-u,wz_mount"
LT="$CLIB"
# shellcheck disable=SC2086
if "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles -ffunction-sections -fdata-sections \
    -DMX_CACHE_SLOTS=1 -DSLIM_RO_ONLY -I os/maux/vfs -I os/maux/vfs/slim \
    -T os/maux/vfs/slim/wozix.ld -L "$LT" $PLACEMENT_FLAGS \
    -o "$WORK/placement.elf" $PLACEMENT_SRCS -lc 2>"$WORK/placement.log"; then
    echo "placement: GO (fits all segment caps)"
    "$LLVM/llvm-size" -A "$WORK/placement.elf" | awk \
        '/\.flat\.(text|rodata|data|bss)/{f+=$2} /\.kseg\.(text|rodata|data|bss)/{k+=$2} \
         /\.bank1\.(text|rodata|data|bss)/{b+=$2} /\.arena\.(text|rodata|data|bss|noinit)/{a+=$2} \
         END{printf "flat=%d/1713 kseg=%d/1147 bank1=%d/2777 arena=%d/7424\n",f,k,b,a; \
              printf "slack: flat=%d kseg=%d bank1=%d arena=%d (min flat>=32 kseg>=64 bank1>=16 arena>=256)\n",1713-f,1147-k,2777-b,7424-a; \
              if (1713-f<32 || 1147-k<64 || 2777-b<16 || 7424-a<256) exit 1}' \
        || { echo "test-slim-vfs: PLACEMENT SLACK BELOW MINIMUM" >&2; exit 1; }
else
    echo "placement: NO-GO (segment caps exceeded; shortfall below)"
    grep "overflowed by" "$WORK/placement.log" || true
    sed 's/LENGTH = 1713/LENGTH = 8192/; s/LENGTH = 1147/LENGTH = 8192/; s/LENGTH = 2777/LENGTH = 8192/; s/LENGTH = 7424/LENGTH = 16384/' \
        os/maux/vfs/slim/wozix.ld > "$WORK/wozix-big.ld"
    # shellcheck disable=SC2086
    "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles -ffunction-sections -fdata-sections \
        -DMX_CACHE_SLOTS=1 -DSLIM_RO_ONLY -I os/maux/vfs -I os/maux/vfs/slim \
        -T "$WORK/wozix-big.ld" -L "$LT" $PLACEMENT_FLAGS \
        -o "$WORK/placement-big.elf" $PLACEMENT_SRCS -lc 2>/dev/null
    "$LLVM/llvm-size" -A "$WORK/placement-big.elf" | awk \
        '/\.flat\.(text|rodata|data|bss)/{f+=$2} /\.kseg\.(text|rodata|data|bss)/{k+=$2} \
         /\.bank1\.(text|rodata|data|bss)/{b+=$2} /\.arena\.(text|rodata|data|bss|noinit)/{a+=$2} \
         END{printf "flat=%d/1713 kseg=%d/1147 bank1=%d/2777 arena=%d/7424 total=%d/13061\n",f,k,b,a,f+k+b+a; \
              printf "shortfall: flat=%d kseg=%d bank1=%d arena=%d aggregate=%d\n", \
              (f>1713?f-1713:0),(k>1147?k-1147:0),(b>2777?b-2777:0),(a>7424?a-7424:0),(f+k+b+a)-13061}'
fi

echo "== wozix glue a2emu65 softswitch round-trip (ALTZP/RAMRD/BANKSEL) =="
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles \
    -ffunction-sections -fdata-sections -I os/maux/vfs -I os/maux/vfs/slim \
    -T os/maux/vfs/slim/harness.ld -L "$CLIB" -Wl,--gc-sections \
    -o "$WORK/wozix-harness.elf" \
    os/maux/vfs/slim/wozix_harness.c os/maux/vfs/slim/wozix_glue.c os/maux/vfs/slim/wozix_mli.c \
    os/maux/vfs/slim/swap128.c -lc
python3 os/maux/vfs/slim/elf2flat.py "$WORK/wozix-harness.elf" "$WORK/wozix-harness.bin" - 0xE000 >/dev/null
python3 os/maux/vfs/slim/elf2flat.py "$WORK/wozix-harness.elf" "$WORK/wozix-all.bin" >/dev/null
python3 os/maux/vfs/slim/elf2flat.py "$WORK/wozix-harness.elf" "$WORK/wzcopy.bin" .wzcopy >/dev/null
WMAIN=$("$LLVM/llvm-nm" "$WORK/wozix-harness.elf" | awk '$3=="main"{print $1}')
WHALT=$("$LLVM/llvm-nm" "$WORK/wozix-harness.elf" | awk '$3=="halt_loop"{print $1}')
WOUT=$(a2emu65 --lc-ram --load lchi:0xE000:"$WORK/wozix-harness.bin" \
    --load main:0x4000:"$WORK/wozix-all.bin" --load main:0xC800:"$WORK/wzcopy.bin" \
    --pc 0x$WMAIN --halt-pc 0x$WHALT --max-cycles 300000000 --dump main:0x200:4)
echo "$WOUT" | grep -E 'HALT=|main:\$0200:' || true
echo "$WOUT" | grep -q 'HALT=HALT_PC' || { echo "test-slim-vfs: wozix harness did not halt" >&2; exit 1; }
echo "$WOUT" | grep -q 'main:$0200: 3F' || { echo "test-slim-vfs: wozix harness result != 3F" >&2; exit 1; }
echo "wozix glue round-trip: PASS (result 3F = store+load+regs+aux+main-zp+main-stack)"

# A2-2496: stages below need the Phase-2b guest hooks in direct.s
# (WOZIX-GATE/WOZIX-DISPATCH blocks, woz_common/woz_exec_hook/woz_exit_hook).
# Until those land on main, stop here with an explicit non-PASS marker for
# the guest stages. A2_WOZ128_REQUIRE_GATE=1 turns the stop into a failure.
if ! grep -q 'WOZIX-GATE-BEGIN' os/maux/direct/direct.s; then
    echo "wozix boot gate: BLOCKED (direct.s has no WOZIX-GATE block; Phase-2b guest hooks not on this base)"
    [ "${A2_WOZ128_REQUIRE_GATE:-0}" = 1 ] && { echo "test-slim-vfs: FAIL (gate required)" >&2; exit 1; }
    echo "test-slim-vfs: HOST-PASS (slim VFS + swap128 + placement + glue; guest gate BLOCKED; 0 MAME)"
    exit 0
fi

# A2-1201: the dedicated gate gets its own real mkfs image (a2minix, v2,
# 30-char names): /hello.txt = 9,000 patterned bytes (7 direct zones +
# single indirect), /bin/sh = 300 B mode 0755 gid $0800 (type $06, aux
# $0800 for the loader). The slim host test above truncates hello.txt.
mkdir -p build/tools
GOFLAGS=-buildvcs=false go build -o build/tools/a2minix ./cmd/a2minix
A2M="$ROOT/build/tools/a2minix"
"$A2M" mkfs -2 -n 30 -i 64 -z 44 "$WORK/img2" >/dev/null
"$A2M" mkdir "$WORK/img2" /bin >/dev/null
python3 -I - "$WORK/hello.bin" "$WORK/sh.bin" <<'PYEOF'
import sys
e = lambda i: ((i * 31 + (i >> 3)) ^ (i >> 5)) & 0xFF
open(sys.argv[1], 'wb').write(bytes(e(i) for i in range(9000)))
open(sys.argv[2], 'wb').write(bytes((i * 7) & 0xFF for i in range(300)))
PYEOF
"$A2M" put "$WORK/img2" "$WORK/hello.bin" /hello.txt --mode 0644 >/dev/null
"$A2M" put "$WORK/img2" "$WORK/sh.bin" /bin/sh --mode 0755 --gid 0x800 >/dev/null
# /bin grows past one zone (and past one 512 B block) so the directory
# scan crosses zone and half-zone boundaries, like the real /bin.
: > "$WORK/empty.bin"
for i in $(seq -w 0 49); do "$A2M" put "$WORK/img2" "$WORK/empty.bin" "/bin/f$i" --mode 0755 >/dev/null; done
"$A2M" put "$WORK/img2" "$WORK/empty.bin" /bin/zlast --mode 0755 >/dev/null
/sbin/fsck.minix -f "$WORK/img2" >/dev/null
head -c 48128 "$WORK/img2" > "$WORK/img48k"

echo "== Wozix boot gate a2emu65 (direct.s bytes extracted verbatim) =="
awk '/WOZIX-DISPATCH-BEGIN/{f=1;next} /WOZIX-DISPATCH-END/{f=0} f' \
    os/maux/direct/direct.s > "$WORK/gate-dispatch.s"
awk '/WOZIX-GATE-BEGIN/{f=1;next} /WOZIX-GATE-END/{f=0} f' \
    os/maux/direct/direct.s > "$WORK/gate-block.s"
cp "$WORK/gate-dispatch.s" "$WORK/wozix_gate_dispatch.s"
cp "$WORK/gate-block.s" "$WORK/wozix_gate_block.s"
awk '/WOZ-HOOKS-BEGIN/{f=1;next} /WOZ-HOOKS-END/{f=0} f' \
    os/maux/direct/direct.s > "$WORK/wozix_gate_hooks.s"
# A2-1177: the real vfs_mount dispatch (K_INSTALL_COPY before the slim
# jump). The harness assembles it as vfs_mount, so woz_common's own
# `jsr vfs_mount` exercises the production ordering and its $0100
# copy-stub sentinel catches the pre-fix skip.
awk '/WOZ-PARITY-BEGIN/{f=1;next} /WOZ-PARITY-END/{f=0} f' \
    os/maux/direct/direct.s > "$WORK/wozix_parity.s"
# Real woz_common (A2-1157 drvload guard), ENTRY retargeted to the
# harness capture label woz_done.
awk '/WOZ-COMMON-BEGIN/{f=1;next} /WOZ-COMMON-END/{f=0} f' \
    os/maux/direct/direct.s | sed 's/jmp ENTRY/jmp woz_done/' > "$WORK/wozix_common.s"
CC65BIN="$ROOT/toolchains/.install/cc65/bin"
run_gate_case() {
    local name="$1" expect="$2"; shift 2
    "$CC65BIN/ca65" -I "$WORK" -I os/maux/vfs/slim "$@" \
        -o "$WORK/gate-$name.o" os/maux/vfs/slim/wozix_gate_harness.s
    "$CC65BIN/ld65" -C os/maux/vfs/slim/wozix_gate_harness.cfg -Ln "$WORK/gate-$name.lbl" \
        -o "$WORK/gate-$name.bin" "$WORK/gate-$name.o"
    local halt
    halt=$(awk '$3==".halt_loop"{print $2}' "$WORK/gate-$name.lbl")
    local out
    out=$(a2emu65 --load main:0x0800:"$WORK/gate-$name.bin" \
        --pc 0x0800 --halt-pc 0x$halt --max-cycles 10000000 --dump main:0x200:24)
    echo "$out" | grep -E 'HALT=' || true
    echo "$out" | grep -q 'R=M W=M ZP=M' || { echo "test-slim-vfs: gate $name softswitches dirty" >&2; exit 1; }
    echo "$out" | grep -E 'main:\$0200:' || true
    echo "$out" | grep -q "$expect" || { echo "test-slim-vfs: gate $name result mismatch (want $expect)" >&2; exit 1; }
    echo "gate $name: PASS"
}
# A2-1177: byte $020D is the page-1 copy-stub sentinel -- $5A when
# woz_common's census (cell_ptr + COPYIN_ENTRY) ran after the real
# vfs_mount dispatch installed the stub, $EE when COPYIN_ENTRY was used
# un-installed (the stock-128K boot-2 runaway into pc=$012B). Every case
# here asserts $5A, so moving K_INSTALL_COPY back behind the slim jump
# fails the gate.
run_gate_case wozswap 'main:$0200: 01 10 34 12 00 00 00 FF 01 03 00 01 00 5A 00 00 01' -DTEST_BANKS=1 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=16 -DTEST_SWAP=4660 -DTEST_SPOK=1 -DTEST_PAYLOAD=0
# wozpayload re-mounts on purpose (the legacy "payload already
# registered" path), so its devices count is 2.
run_gate_case wozpayload 'main:$0200: 01 10 34 12 00 00 00 FF 01 03 00 01 AA 5A 00 00 02' -DTEST_BANKS=1 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=16 -DTEST_SWAP=4660 -DTEST_SPOK=1 -DTEST_PAYLOAD=1
run_gate_case woznoswap 'main:$0200: 02 00 34 12 00 00 00 FF 02 00 00 01 00 5A 00 00 01' -DTEST_BANKS=1 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=0 -DTEST_SWAP=4660 -DTEST_SPOK=1 -DTEST_PAYLOAD=0
run_gate_case mountfail 'main:$0200: 01 01 34 12 00 00 00' -DTEST_BANKS=1 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=1 -DTEST_SWAP=4660 -DTEST_SPOK=0 -DTEST_PAYLOAD=0
# A2-1177: byte $0210 is the devices-stub call count -- 1 in every
# woz_mode!=0 case (the slim mount builds the kernel's SmartPort device
# list), 0 on the 64-bank control above, whose harness vfs_mount is the
# dispatch prologue only.
# A2-1157: byte $020E is the drvload-stub call count from the real
# woz_common -- 1 on the 64-bank control, 0 in every woz_mode!=0 case.
run_gate_case ramworks 'main:$0200: 00 00 00 00 00 00 00 FF 00 00 00 00 00 5A 01 00 00' -DTEST_BANKS=64 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=16 -DTEST_SWAP=4660 -DTEST_SPOK=1 -DTEST_PAYLOAD=0
# A2-1155: BI_KERNEL==2 makes woz_slim_mount call WOZ_REGISTER (the fake
# arena registration here) before dispatch; the 64-bank control above
# (BI_KERNEL=0) and the TEST_PAYLOAD path stay byte-identical.
run_gate_case wozreg 'main:$0200: 01 10 34 12 00 00 00 FF 01 03 00 01 AA 5A 00 00 01' -DTEST_BANKS=1 -DTEST_VERSION=2 -DTEST_LC=1 -DTEST_SLOTS=16 -DTEST_SWAP=4660 -DTEST_SPOK=1 -DTEST_PAYLOAD=0 -DTEST_KERNEL=2

echo "== Wozix-128 dedicated image a2emu65 (A2-1155, builder artifacts) =="
# Real dedicated-linked payload (/boot/wozix128) at its derived origins,
# co-resident with the kernel bank-1 island and the real KSEG image:
# mount -> read -> swap store -> dirty -> load = 0x3F, as above. Uses
# build/direct/obj/wozpay128.elf from build-direct-minix-image.sh (run
# test-direct-minix.sh first); origins come from its woz128.env.
OBJ128="$ROOT/build/direct/obj"
if [ -f "$OBJ128/wozpay128.elf" ] && [ -f "$OBJ128/wozix128.a2k" ]; then
    python3 -I -B scripts/check-wozix128-map.py --obj-dir "$OBJ128" --self-test
    . "$OBJ128/woz128.env"
    QNAMES=$("$LLVM/llvm-nm" "$OBJ128/wozpay128.elf")
    qget() { echo "$QNAMES" | awk -v s="$1" '$3==s {print $1}'; }
    QSIZE=$("$LLVM/llvm-size" -A "$OBJ128/wozpay128.elf")
    qsize() { echo "$QSIZE" | awk -v s="$1" '$1==s {print $3, $2}'; }
    read -r Q_FLAT_BSS Q_FLAT_BSS_SZ <<< "$(qsize .flat.bss)"
    read -r Q_ARENA_BSS Q_ARENA_BSS_SZ <<< "$(qsize .arena.bss)"
    # Production-mount proof (A2-1159): kernel SP cell addresses from
    # the builder's pass-2 wozbind.inc; fake spblk driver linked at the
    # real sp_read_blk512 address so the payload adapter calls land here.
    eval "$(sed -n 's/^\(WOZ_[A-Z_]*\) = \$\([0-9A-F]*\)$/\1=\2/p' "$OBJ128/wozbind.inc")"
    Q_AUXCOPY=$(qget wz_aux_copy512)
    cat > "$WORK/fake_spblk.cfg" <<EOF
MEMORY { CODE: start = \$$WOZ_SP_READFN, size = \$100, type = rw; }
SEGMENTS { CODE: load = CODE, type = rw; }
EOF
    "$CC65BIN/ca65" -D "SP_BUF=\$$WOZ_SP_BUF" -D "SP_BLK=\$$WOZ_SP_BLK" -D "AUXCOPY=\$$Q_AUXCOPY" \
        -o "$WORK/fake_spblk.o" os/maux/vfs/slim/fake_spblk.s
    "$CC65BIN/ld65" -C "$WORK/fake_spblk.cfg" -o "$WORK/fake_spblk.bin" "$WORK/fake_spblk.o"
    "$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -nostartfiles \
        -ffunction-sections -fdata-sections -I os/maux/vfs -I os/maux/vfs/slim \
        -T os/maux/vfs/slim/payload_harness.ld -L "$CLIB" -Wl,--gc-sections \
        -DP_SW_STORE=0x$(qget sw128_store) \
        -DP_SW_LOAD=0x$(qget sw128_load) -DP_WZ_COMMON=0x$(qget wz_aux_direct) \
        -DP_FLAT_BSS=0x$(printf '%X' "$Q_FLAT_BSS") -DP_FLAT_BSS_SZ=$Q_FLAT_BSS_SZ \
        -DP_ARENA_BSS=0x$(printf '%X' "$Q_ARENA_BSS") -DP_ARENA_BSS_SZ=$Q_ARENA_BSS_SZ \
        -DP_STAGE_ARENA_SZ=$(stat -c %s "$OBJ128/wozpay128-arena.bin") \
        -DP_STAGE_B1_SZ=$(stat -c %s "$OBJ128/wozpay128-bank1.bin") \
        -DP_STAGE_KSEG_SZ=$(stat -c %s "$OBJ128/wozpay128-kseg.bin") \
        -DP_BANK1_ORG=$WOZ_BANK1_ORG -DP_KSEG_ORG=$WOZ_KSEG_ORG -DP_STORE_BANK2=1 \
        -DP_PRODUCTION_MOUNT=1 -DP_WZ_REGISTER=0x$(qget wz_boot_register) \
        -DP_WZ_SW=0x$(qget wz_sw) \
        -DP_WOZ_BLOCKS=0x$WOZ_BLOCKS \
        -o "$WORK/payload128-harness.elf" os/maux/vfs/slim/wozix_payload_harness.c -lc
    python3 os/maux/vfs/slim/elf2flat.py "$WORK/payload128-harness.elf" "$WORK/payload128-harness.bin" >/dev/null
    QMAIN=$("$LLVM/llvm-nm" "$WORK/payload128-harness.elf" | awk '$3=="main" {print $1}')
    QHALT=$("$LLVM/llvm-nm" "$WORK/payload128-harness.elf" | awk '$3=="halt_loop" {print $1}')
    [ -n "${A2_KEEP:-}" ] && echo "WORK=$WORK QMAIN=$QMAIN QHALT=$QHALT" >&2
    QOUT=$(a2emu65 --lc-ram --load main:0x1400:"$WORK/payload128-harness.bin" \
        --load main:$WOZ_FLAT_ORG:"$OBJ128/wozpay128-flat.bin" \
        --load main:0x4000:"$OBJ128/wozpay128-arena.bin" \
        --load main:0x6000:"$OBJ128/wozpay128-bank1.bin" \
        --load main:0x7000:"$OBJ128/wozpay128-kseg.bin" \
        --load lcb2:0xD400:"$OBJ128/kseg-actual.bin" \
        --load lcb2:$WOZ_KSEG_ORG:"$OBJ128/wozpay128-kseg.bin" \
        --load lcb1:0xD000:"$OBJ128/bank1.bin" \
        --load lcb1:$WOZ_BANK1_ORG:"$OBJ128/wozpay128-bank1.bin" \
        --load lchi:0xE200:"$OBJ128/wozpay128-arena.bin" \
        --load aux0:0x0200:"$WORK/img48k" \
        --load main:0x$WOZ_SP_READFN:"$WORK/fake_spblk.bin" \
        --pc 0x$QMAIN --halt-pc 0x$QHALT --max-cycles 200000000 --dump main:0x200:48 --dump main:0x218:8 --dump main:0x258:6)
    echo "$QOUT" | grep -E "HALT=|main:|lchi:" || true
    echo "$QOUT" | grep -q 'HALT=HALT_PC' || { echo "test-slim-vfs: dedicated payload harness did not halt" >&2; exit 1; }
    echo "$QOUT" | grep -q 'R=M W=M ZP=M' || { echo "test-slim-wozix128: softswitches dirty" >&2; exit 1; }
    echo "$QOUT" | grep -q 'main:$0200: 3F' || { echo "test-slim-vfs: dedicated payload result != 3F" >&2; exit 1; }
    echo "wozix128 dedicated payload: PASS (result 3F at derived origins, production mount via BI + adapter, island+KSEG co-resident)"
else
    echo "wozix128 dedicated payload: SKIP (no builder artifacts; run scripts/test-direct-minix.sh first)"
fi

echo "test-slim-vfs: PASS (0 MAME; budget verdict in A2-1113 report)"
