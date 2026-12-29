#!/usr/bin/env bash
# POSIX-sh guard (A2-1574): this script uses bash arrays; under sh/dash it
# would die with a cryptic syntax error. Keep this POSIX-clean and first.
case "${BASH_VERSION:-}" in
    "") echo "error: run via bash: bash scripts/build-direct-minix-image.sh [...]" >&2; exit 2 ;;
esac
# build-direct-minix-image.sh [--out FILE] [--cmdline "..."] [options] --
# A2-879: a Minix v2 volume that boots maux with no ProDOS:
#   block 0    a2boot stage 1        /boot/a2boot  stage 2
#   /boot/maux, /boot/maux.old       the direct kernel (A2K1)
#   /bin /etc  from the patched maux release volume
# Options (A2-882, used by build-direct-workstation-image.sh):
#   --tools DIR    every file in DIR installed as /bin/<name>, replacing the
#                  release tool of that name
#   --etc DIR      likewise for /etc (files go in as they are)
#   --usr          also copy the release /usr (manual pages)
#   --drv DIR      every file in DIR installed as /lib/drv/<name>, mode 0644
#                  (A2-929: boot-time micro-drivers; see os/maux/direct/README.md)
#   --zones N, --inodes N, --mkdir PATH (repeatable)
#   --rebuild      ignore the stage stamps and rebuild the kernel and the
#                  VFS/LC banks (A2-1191); `rm -rf build` is the clean path
# Needs os/maux/build.sh patched to have run (third_party/src/maux-patched).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/card-summary.sh"
OUT="$ROOT/build/disks/maux-direct.hdv"
CMDLINE=
TOOLS_DIR=
ETC_DIR=
DRV_DIR=
USR=
TMPFS=
REBUILD=0
ZONES=8192
INODES=512
DIRS=()
while [ $# -gt 0 ]; do
    case "$1" in
        --out) OUT=$2; shift 2 ;;
        --cmdline) CMDLINE=$2; shift 2 ;;
        --tools) TOOLS_DIR=$2; shift 2 ;;
        --etc) ETC_DIR=$2; shift 2 ;;
        --drv) DRV_DIR=$2; shift 2 ;;
        --usr) USR=1; shift ;;
        --tmpfs) TMPFS=1; shift ;;
        --rebuild) REBUILD=1; shift ;;
        --zones) ZONES=$2; shift 2 ;;
        --inodes) INODES=$2; shift 2 ;;
        --mkdir) DIRS+=(--mkdir "$2"); shift 2 ;;
        *) echo "usage: $0 [--out F] [--cmdline T] [--tools D] [--etc D] [--drv D] [--usr]" \
                "[--zones N] [--inodes N] [--mkdir P]... [--rebuild]" >&2; exit 2 ;;
    esac
done
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1

D="$ROOT/build/direct"
B="$ROOT/build/a2boot"
MP="$ROOT/third_party/src/maux-patched"
K="$D/maux"                         # the direct kernel's own tree
V="$D/vfs-src/os/maux/vfs"
O="$D/obj"
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
TC="$ROOT/toolchains/.install/cc65/bin"
export PATH="$ROOT/toolchains/.install/maux-tools/bin:$PATH"
export PYTHONDONTWRITEBYTECODE=1
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
[ -f "$MP/build/play.po" ] || {
    echo "build-direct-minix-image: run os/maux/build.sh patched first" >&2; exit 1; }
mkdir -p "$O" "$ROOT/build/disks" "$ROOT/build/tools"

# A2-1191: stage stamps. The kernel and the VFS/LC-bank builds are pure
# functions of their sources, the patch stacks and the toolchain binaries;
# hashing exactly those lets an unchanged rebuild skip the work and restage
# the volume directly. --rebuild (or `rm -rf build`) forces everything.
stamp_input() { # stamp_input LABEL PATH...  -> sorted "sha256 path" lines
    printf '== %s ==\n' "$1"
    shift
    for p in "$@"; do
        if [ -d "$p" ]; then
            find "$p" -type f -print | LC_ALL=C sort | while IFS= read -r f; do
                printf '%s %s\n' "$(sha256sum "$f" | cut -d' ' -f1)" "$f"
            done
        elif [ -e "$p" ]; then
            printf '%s %s\n' "$(sha256sum "$p" | cut -d' ' -f1)" "$p"
        fi
    done
}

cache_hit() { # cache_hit STAMPFILE STAMP OUTPUT...
    [ "$REBUILD" = 0 ] || return 1
    [ -f "$1" ] || return 1
    [ "$(cat "$1")" = "$2" ] || return 1
    shift 2
    for f in "$@"; do
        [ -e "$f" ] || return 1
    done
    return 0
}

echo "== a2boot and a2minix =="
make -s -j"$(stage_jobs)" "$B/stage1.bin" "$B/stage2.bin"
go build -o "$ROOT/build/tools/a2minix" ./cmd/a2minix
A2M="$ROOT/build/tools/a2minix"

# A2-1547: a seed whose maux-patched .git dangles (a worktree pointer
# into a deleted donor clone) fails every git step below with a cryptic
# error; name the fix up front.
git -C "$MP" rev-parse --git-dir >/dev/null 2>&1 || {
    echo "kernel: $MP is not a usable git repo (re-run scripts/seed-worktree.sh $ROOT)" >&2
    exit 1
}

kernel_stamp=$(
    {
        stamp_input "kernel-build" "$ROOT/scripts/build-direct-minix-image.sh"
        printf 'base %s\n' "$(git -C "$MP" rev-parse HEAD)"
        merlin=$(command -v merlin32)
        printf 'merlin32 %s %s\n' "$merlin" "$(sha256sum "$merlin" | cut -d' ' -f1)"
        stamp_input "kernel-patches" "$ROOT"/os/maux/direct/kernel/0*.patch
        stamp_input "kernel-island" "$ROOT"/os/maux/direct/bank1*.{s,inc}
    } | sha256sum | cut -d' ' -f1
)
if cache_hit "$O/.stamp-kernel" "$kernel_stamp" \
        "$K/build/MAUXPLAY.SYSTEM" "$K/build/MAUXPLAY_KSEG" "$K/build/MAUXPLAY_LSEG" \
        "$K/build/MAUXPLAY_LSEG2" "$K/build/bye.bin" "$O/kbind.inc" "$O/kbind.h"; then
    echo "== kernel: stamp ${kernel_stamp:0:12} unchanged, reusing the build (A2-1191) =="
else
echo "== kernel: maux-patched + os/maux/direct/kernel =="
base=$(git -C "$MP" rev-parse HEAD)
[ -d "$K/.git" ] || git clone -q "$MP" "$K" 2>/dev/null
git -C "$K" am --abort >/dev/null 2>&1 || true
git -C "$K" fetch -q "$MP" HEAD
git -C "$K" checkout -qf "$base"
# A2-1547: a working tree that lost a tracked file makes `git am` die on
# the missing file; restore any deletion from the checked-out base first.
git -C "$K" ls-files --deleted -z | xargs -0 -r git -C "$K" checkout -q --
kernel_patches=("$ROOT"/os/maux/direct/kernel/0*.patch)
git -C "$K" -c user.name=apple2-lab -c user.email=apple2-lab@wozix.invalid \
    am -q "${kernel_patches[@]}"
# Use this checkout's dependency tree even when the patch stack records a
# symlink from a different worktree.
if [ -L "$K/.deps" ]; then
    rm "$K/.deps"
    ln -s "$(readlink -f "$MP/.deps")" "$K/.deps"
fi
make -C "$K" build/MAUXPLAY.SYSTEM build/bye.bin >"$O/kernel.log" 2>&1 || {
    tail -20 "$O/kernel.log"; exit 1; }
git -C "$K" checkout -q -- src/test/error_output.txt 2>/dev/null || true
for f in MAUXPLAY.SYSTEM MAUXPLAY_KSEG MAUXPLAY_LSEG MAUXPLAY_LSEG2 bye.bin; do
    [ -s "$K/build/$f" ] || { echo "no $f"; exit 1; }
done

# A2-1081: the KSEG window is a fixed 12 pages ($D400-$DFFF) and __init
# copies all of it; pad the segment image to the window so the fixed copy
# reads staged zeros past the real end (split_kseg.py pads to 256 only, and
# the A2-1081 dead-code pass left the segment shorter than the window).
python3 -I - "$K/build/MAUXPLAY_KSEG" <<'PY'
import sys
path = sys.argv[1]
data = open(path, 'rb').read()
assert 0 < len(data) <= 12 * 256, 'KSEG image is %d bytes' % len(data)
open(path, 'wb').write(data + b'\0' * (12 * 256 - len(data)))
PY

# A2-1495: the LSEG window is $1300-$1AFF (banked ABI) and the --tmpfs card
# merges LSEG+LSEG2 into one $1300 descriptor below, so the image must span
# the full 0x800 bytes for LSEG2 to land at $1B00.  A2-1490's reclaim left
# it at 0x700 (split_kseg.py pads to 256 only), which silently moved the
# merged LSEG2 to $1A00 on the card build.
python3 -I - "$K/build/MAUXPLAY_LSEG" <<'PY'
import sys
path = sys.argv[1]
data = open(path, 'rb').read()
assert 0 < len(data) <= 0x1b00 - 0x1300, 'LSEG image is %d bytes' % len(data)
open(path, 'wb').write(data + b'\0' * (0x1b00 - 0x1300 - len(data)))
PY

python3 -I scripts/direct-kbind.py "$K/build/MAUXPLAY.SYSTEM_Output.txt" "$O/kbind.inc" "$O/kbind.h"
printf '%s\n' "$kernel_stamp" >"$O/.stamp-kernel"
fi

vfs_stamp=$(
    {
        stamp_input "vfs-build" "$ROOT/scripts/build-direct-minix-image.sh" "$ROOT/scripts/direct-vfs-src.sh"
        printf 'tmpfs %s\n' "$TMPFS"
        for t in "$TC/ca65" "$TC/ld65" "$L/mos-common-clang"; do
            printf 'tool %s %s\n' "$t" "$(sha256sum "$t" | cut -d' ' -f1)"
        done
        printf 'kbind %s\n' "$(sha256sum "$O/kbind.inc" | cut -d' ' -f1)"
        stamp_input "direct-sources" "$ROOT/os/maux/direct" "$ROOT/os/maux/vfs"
    } | sha256sum | cut -d' ' -f1
)
vfs_outputs=("$O/copyin.lc" "$O/copyin.page" "$O/bulkio.lc" "$O/p1code.bin" \
    "$O/b59.bin" "$O/b59.bin.elf" "$O/direct.res" "$O/direct.init" "$O/bank1.bin" "$O/bank1.lst" \
    "$O/kext.bin" "$O/kext.lst" "$O/kext.lbl" "$O/kext.map")
[ -z "$TMPFS" ] || vfs_outputs+=("$O/b58.bin" "$O/b58.bin.elf")
if cache_hit "$O/.stamp-vfs" "$vfs_stamp" "${vfs_outputs[@]}"; then
    echo "== VFS and LC banks: stamp ${vfs_stamp:0:12} unchanged, reusing the build (A2-1191) =="
else

# A2-909: COPYIN_ENTRY lives in the Language Card ($E000). Its 192 bytes are
# staged at $0A00 by a segment of their own (A2-933; they were in the init segment's
# text buffer until the BSS moved): __init copies them to the card first thing.
echo "== COPYIN_LC =="
# A2-1068: emit the exact LC-page labels (-g/-Ln) for both residents so a2prof
# and a2trace-sym can attribute $E000-$E1FF to copyin.s/bulkio.s instead of the
# stale cutseg.s labels the Merlin32 listing carries for the same window. The
# flags are byte-neutral: copyin.lc/bulkio.lc/copyin.page/maux.a2k match the
# no-label build byte-for-byte, and test-copyin.py runs the linked bytes.
"$TC/ca65" -g --cpu 65C02 -I "$O" -o "$O/copyin.o" os/maux/direct/copyin.s
"$TC/ld65" -C os/maux/direct/copyin.cfg -Ln "$O/copyin.lbl" -o "$O/copyin.lc" "$O/copyin.o"
# __init copies the whole page to $E000, so what follows COPYIN_LC is staged as zeros
# (A2-982): $E0C0-$E0FF, the socket driver ABI's page, is clear at every boot.
cp "$O/copyin.lc" "$O/copyin.page"
truncate -s 256 "$O/copyin.page"
bulk_flags=()
if [ -n "$TMPFS" ]; then bulk_flags=(-D A2_TMPFS=1); fi
"$TC/ca65" -g --cpu 65C02 -I "$O" "${bulk_flags[@]}" -o "$O/bulkio.o" os/maux/direct/bulkio.s
"$TC/ld65" -C os/maux/direct/bulkio.cfg -Ln "$O/bulkio.lbl" --dbgfile "$O/bulkio.dbg" -o "$O/bulkio.lc" "$O/bulkio.o"
cat "$O/bulkio.lc" >>"$O/copyin.page"
truncate -s 512 "$O/copyin.page"

"$ROOT/scripts/direct-vfs-src.sh" "$D/vfs-src"
# A2-2134: the glue links before the VFS bank, which binds its up_bufhi
echo "== glue and __init =="
"$TC/ca65" -g --cpu 65C02 -I "$O" -I "$V" -o "$O/direct.o" os/maux/direct/direct.s
for m in spblk vfsp1_asm; do
    "$TC/ca65" --cpu 65SC02 -I "$V" -D SP_MASK_IRQ=1 -D 'SP_BOUNCE=$0800' \
        -o "$O/$m.o" "$V/$m.s"
done
"$TC/ld65" -C os/maux/direct/direct.cfg -m "$O/direct.map" -Ln "$O/direct.lbl" \
    -o "$O/direct" "$O/direct.o" "$O/spblk.o" "$O/vfsp1_asm.o"

# A2-2134: pd_sp_xfer (b59tb.s) points the upcall's buffer page (the
# operand of up_args' `lda #>SP_BOUNCE`) at the loader's XFER_BUF; both
# buffers must be page-aligned and the operand must still be that lda.
up_bufhi=$(awk '$3 == ".up_bufhi" {print "0x" substr($2, 3); exit}' "$O/direct.lbl")
kb_xfer=$(awk '$2 == "KB_XFER" {print $3}' "$O/kbind.h" | tr -d U)
test -n "$up_bufhi" -a -n "$kb_xfer"
python3 -I - "$O/direct.res" "$up_bufhi" "$kb_xfer" <<'PYCODE'
import sys
res = open(sys.argv[1], "rb").read()
o = int(sys.argv[2], 16) - 0x1000
assert res[o - 1:o + 1] == bytes([0xA9, 0x08]), "up_args buffer operand changed"
assert res[o - 6:o - 4] == bytes([0xA9, 0x00]), "up_args buffer low byte changed"
assert int(sys.argv[3], 16) & 0xFF == 0, "PMLI_XFER_BUF is not page-aligned"
PYCODE

echo "== VFS bank: pdos.c on the pinned Minix library =="
(
    cd "$O"
    "$TC/ca65" --cpu 65SC02 -I "$V" -I "$ROOT/os/maux/direct" -o p1code.o "$V/p1code.s"
    "$TC/ld65" -C "$V/p1code.cfg" -o p1code.bin p1code.o
    "$L/mos-common-clang" -mcpu=mos65c02 -c "$V/b59p1.s" -o b59p1.o
    "$L/mos-common-clang" -mcpu=mos65c02 -c "$V/b59stub.s" -o b59stub.o
    b59_asm_flags=()
    if [ -n "$TMPFS" ]; then
        b59_asm_flags=(-Wa,-defsym,A2_TMPFS=1)
    fi
    "$L/mos-common-clang" -mcpu=mos65c02 "${b59_asm_flags[@]}" \
        -c "$ROOT/os/maux/direct/b59asm.s" -o b59asm.o
    "$L/mos-common-clang" -mcpu=mos65c02 -c "$ROOT/os/maux/direct/b59tb.s" -o b59tb.o
    b59_flags=()
    if [ -n "$TMPFS" ]; then
        T="$ROOT/os/maux/direct/tmpfs"
        cpx_operand=$(awk '$3 == ".tmpfs_cpx_bank" {print "0x" $2; exit}' bulkio.lbl)
        bulk_operand=$(awk '$3 == ".tmpfs_bulk_bank" {print "0x" $2; exit}' bulkio.lbl)
        test -n "$cpx_operand" -a -n "$bulk_operand"
        python3 -I - "$cpx_operand" "$bulk_operand" <<'PYCODE'
from pathlib import Path
import sys

# A2-1108: the page-1 windows and the bulk copy read the banks from main
# zero page: $54 the VFS, $52 the live bulk bank.
p1 = Path("p1code.bin").read_bytes()
assert p1[9:11] == bytes.fromhex("a454"), "page-one entry bank instruction changed"
assert p1[17:19] == bytes.fromhex("a452"), "page-one restore bank instruction changed"
bulk = Path("bulkio.lc").read_bytes()
assert bulk[int(sys.argv[1], 0) - 0xe100] == 0x53, "bulk tmpfs-bank instruction changed"
assert bulk[int(sys.argv[2], 0) - 0xe100] == 0x52, "bulk live-bank instruction changed"
PYCODE
        "$L/mos-common-clang" -mcpu=mos65c02 -c "$T/upcall.s" -o tmpfs-upcall.o
        "$L/mos-common-clang" -mcpu=mos65c02 -c "$T/entry.S" -o tmpfs-entry.o
        "$L/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles -I "$O" -T "$T/bank58.ld" \
            -Wl,--gc-sections -Wl,-Map=b58.map -o b58.bin tmpfs-entry.o "$T/dispatch.c" b59stub.o \
            -Wl,--start-group -lc -Wl,--end-group -linit-stack
        # Initialize all static state, including NOLOAD sections, in the boot payload.
        b58_end=$(awk '$5 == "__file_pages" {print $1; exit}' b58.map)
        test "$(stat -c %s b58.bin)" -le "$((16#$b58_end - 0x200))"
        truncate -s "$((16#$b58_end - 0x200))" b58.bin
        b59_flags=(-DA2_TMPFS=1 tmpfs-upcall.o)
    fi
    # A2-1391: the mount table's attach/routing needs the room and the fixed
    # ABI page sits at $BCB0 (A2-3676: just below the gated $BCE0-$BFFF stack
    # window, its top $C000), so the direct bank's VFS zone cache drops 3 -> 2
    # slots (one 1 KiB slot).
    # The Minix core host tests and the shared VFS builds keep 3.
    "$L/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles -I "$V" "${b59_flags[@]}" \
        -DMX_CACHE_SLOTS=2 \
        -I "$ROOT/os/maux/direct" -I "$O" -T "$ROOT/os/maux/direct/b59.ld" -L "$V" \
        -Wl,--gc-sections -Wl,-Map=b59.map -o b59.bin \
        "$ROOT/os/maux/direct/b59_direct.c" "$ROOT/os/maux/direct/pdos.c" \
        "$V/minix_rw.c" "$V/minix_ro.c" b59stub.o b59p1.o b59asm.o b59tb.o \
        -Wl,--defsym=UP_BUFHI="$up_bufhi" -Wl,--defsym=KB_XFERHI=$((kb_xfer >> 8)) -Wl,--defsym=TB_SLOTS=2 \
        -Wl,--start-group -lc -Wl,--end-group -linit-stack
    # A2-3649/A2-3699: the patch-0022 extern aliases must land on pdos.c's
    # real resolved[]/scratch pools; b59.ld pins their pd-relative offsets and
    # this check catches a later pdos.c layout move behind the linker script.
    "$L/llvm-nm" -n b59.bin.elf | awk '
        $3 == "pd_resolved_ram" { alias_r = $1 }
        $3 == "resolved"        { real_r = $1 }
        $3 == "pd_scratch"      { alias_s = $1 }
        $3 == "scratch"         { real_s = $1 }
        END {
            if (alias_r == "" || alias_r != real_r ||
                alias_s == "" || alias_s != real_s) {
                print "Bank 59 alias symbols do not match pdos resolved[]/scratch" > "/dev/stderr"
                exit 1
            }
        }'
    if [ -n "$TMPFS" ]; then
        read -r noinit_addr noinit_size < <(awk '$5 == ".noinit" {print $1, $3}' b59.map)
        # A2-1391: the mount table spends most of the old 118 B margin; the
        # link keeps 16 B below the fixed page (A2-3676: the page is at
        # $BCB0 and the gated stack window starts at $BCE0).
        test "$((0xbcb0 - 16#$noinit_addr - 16#$noinit_size))" -ge 16 ||
            { echo "Bank 59 requires 16 bytes below the fixed page" >&2; exit 1; }
    fi
)

echo "== Apple LC bank 1 island (A2-1085) =="
# The island binds the flat kernel symbols kbind.inc just resolved; a2boot
# stages it with a version-2 lcb1: record and the kernel reaches it through
# B1_CALL / the kdisp table (fixed $D000/$D003/$D006 vectors).
"$TC/ca65" -g --cpu 65C02 -l "$O/bank1.lst" -I "$O" -I os/maux/direct \
    -o "$O/bank1.o" os/maux/direct/bank1.s
"$TC/ld65" -C os/maux/direct/bank1.cfg -m "$O/bank1.map" -Ln "$O/bank1.lbl" \
    -o "$O/bank1.bin" "$O/bank1.o"

echo "== dedicated KEXT bank (A2-4230) =="
# Option C PR1: an initially empty kernel extension bank with only the
# fixed $0200 IRQ-safe call gate.  a2boot stages it in banks-4 on 9+ bank
# machines and skips the optional kext: record below 9 banks.
"$TC/ca65" -g --cpu 65C02 -l "$O/kext.lst" -o "$O/kext.o" os/maux/direct/kext.s
"$TC/ld65" -C os/maux/direct/kext.cfg -m "$O/kext.map" -Ln "$O/kext.lbl" \
    -o "$O/kext.bin" "$O/kext.o"
test "$(stat -c %s "$O/kext.bin")" -le 32 || {
    echo "kext.bin exceeds the PR1 32-byte stub slot" >&2; exit 1; }

python3 -I - "$O/copyin.lc" "$O/kbind.inc" <<'PY'
import re, sys
lc, kbind = sys.argv[1:3]
at = int(re.search(r'K_COPYIN_LC\s*= \$([0-9A-Fa-f]+)', open(kbind).read())[1], 16)
cfg = open('os/maux/direct/copyin.cfg').read()
assert at == int(re.search(r'start = \$([0-9A-Fa-f]+)', cfg)[1], 16), 'copyin.cfg is not at COPYIN_LC'
src = open('os/maux/direct/direct.s').read()
n = int(re.search(r'^LC_LEN\s*= (\d+)', src, re.M)[1])
stage = int(re.search(r'^LC_STAGE\s*= \$([0-9A-Fa-f]+)', src, re.M)[1], 16)
body = open(lc, 'rb').read()
assert 0 < len(body) <= n <= 255, 'COPYIN_LC is %d bytes, LC_LEN %d' % (len(body), n)
build = open('scripts/build-direct-minix-image.sh').read()
assert 'main:0x%04X:$O/copyin.page' % stage in build, 'the image does not stage COPYIN_LC at LC_STAGE'
print('  copyin_lc: %d bytes for $%04X, staged at $%04X' % (len(body), at, stage))
PY
printf '%s\n' "$vfs_stamp" >"$O/.stamp-vfs"
fi

echo "== /boot/maux =="
lseg=("main:0x1300:$K/build/MAUXPLAY_LSEG" "main:0x1B00:$K/build/MAUXPLAY_LSEG2")
ramfs=()
if [ -n "$TMPFS" ]; then
    # Adjacent staging ranges share one descriptor, leaving one for the
    # tmpfs.  A2-1108: the tmpfs is the last segment -- a card below 8 banks
    # stops before it -- and the banks are top-relative, placed by a2boot
    # from the $C073 probe (the VFS below the parking bank, the tmpfs below
    # that).
    cat "$K/build/MAUXPLAY_LSEG" "$K/build/MAUXPLAY_LSEG2" >"$O/lseg-stage.bin"
    lseg=("main:0x1300:$O/lseg-stage.bin")
    ramfs=("top2:0x0200:$O/b58.bin")
fi
python3 -I scripts/a2boot_image.py kernel --out "$O/maux.a2k" --entry 0xA800 \
    "main:0x2000:$K/build/MAUXPLAY.SYSTEM" "${lseg[@]}" \
    "main:0x1000:$O/direct.res" "main:0xA800:$O/direct.init" \
    "main:0xB400:$K/build/MAUXPLAY_KSEG" "main:0x0A00:$O/copyin.page" \
    "top1:0x0200:$O/b59.bin" "lcb1:0xD000:$O/bank1.bin" "${ramfs[@]}" \
    "kext:0x0200:$O/kext.bin"
python3 -I -B scripts/check-lc-map.py --obj-dir "$O"

echo "== live memory ledger (A2-4230) =="
python3 -I - "$K" "$O" "$L" <<'PY'
import collections, os, re, subprocess, sys
root, obj = sys.argv[1], sys.argv[2]
llvm = sys.argv[3]
listing = open(os.path.join(root, 'build', 'MAUXPLAY.SYSTEM_Output.txt'), errors='replace').read()
sym = {n: int(v, 16) for n, v in re.findall(r'^ *(\w+) += +\$([0-9A-F]+) *$', listing, re.M)}
for need in ('PT_HOLD', 'KSEG_LOW', 'LSEG_END', 'LSEG2_END', 'KSEG_END'):
    if need not in sym:
        raise SystemExit('memory ledger: %s missing from the listing' % need)
flat_end = 0x2000 + os.path.getsize(os.path.join(root, 'build', 'MAUXPLAY.SYSTEM'))
assert flat_end == sym['KSEG_LOW'], 'flat binary/listing length disagrees'
print('  flat: $2000-$%04X, %d B free below PT_HOLD $%04X (floor 512)' %
      (flat_end - 1, sym['PT_HOLD'] - flat_end, sym['PT_HOLD']))
print('  LSEG: %d B free to $1B00; LSEG2: %d B free to $D400; KSEG: %d B free to $E000' %
      (0x1B00 - sym['LSEG_END'], 0xD400 - sym['LSEG2_END'], 0xE000 - sym['KSEG_END']))
bank1 = os.path.getsize(os.path.join(obj, 'bank1.bin'))
print('  bank-1 island: %d B used ($D000-$%04X), %d B free to $E000 (T2)' %
      (bank1, 0xD000 + bank1 - 1, 0x1000 - bank1))
nm = subprocess.check_output([os.path.join(llvm, 'llvm-nm'), '-n',
                              os.path.join(obj, 'b59.bin.elf')], text=True)
m = re.search(r'^([0-9a-fA-F]+)\s+\w\s+__bank59_end$', nm, re.M)
assert m, 'b59.bin.elf has no __bank59_end'
b59_end = int(m.group(1), 16)
print('  bank-59 VFS: ends $%04X, %d B below fixed page $BCB0' %
      (b59_end, 0xBCB0 - b59_end))
kext = os.path.getsize(os.path.join(obj, 'kext.bin'))
print('  KEXT bank (banks-4, N>=9): %d B used ($0200-$%04X), %d B free to $C000' %
      (kext, 0x0200 + kext - 1, 0xC000 - 0x0200 - kext))

# T3: sized Code/Data rows of the live flat kernel listing in $2000-$5FFF.
occ = collections.Counter()
for line in listing.splitlines():
    f = line.split('|', 7)
    if len(f) < 8 or f[2].strip() not in ('Code', 'Data') or ' : ' not in f[6]:
        continue
    left = f[6].split(' : ', 1)[0].strip()
    if '/' not in left:
        continue
    pc = int(left.split('/')[-1], 16)
    if not 0x2000 <= pc < 0x6000:
        continue
    length = int(f[5].strip() or 0)
    fields = f[1].split()
    path = fields[1] if len(fields) > 2 else '?'
    occ[path.rsplit('/', 1)[-1]] += length
print('  occupants $2000-$5FFF (sized rows): %d B across %d modules (T3)' %
      (sum(occ.values()), len(occ)))
for name, length in occ.most_common():
    print('    %-24s %5d B' % (name, length))
PY

echo "== root file system =="
rm -rf "$O/root"
mkdir -p "$O/root"
"$A2M" import-po --lowercase -i 512 -z 8192 "$MP/build/play.po" "$O/root/play.minix" >/dev/null
"$A2M" export "$O/root/play.minix" "$O/root/tree" --manifest "$O/root/play.manifest" >/dev/null
# the release /bin and /etc, without the ProDOS retirement tool; then, each
# replacing what has its path: the direct tree's bye, our /etc files, --tools
# and --etc
dirs='bin|etc'
[ -z "$USR" ] || dirs='bin|etc|usr'
# man(1) opens /usr/man/NAME in capitals, which ProDOS did not care about
grep -E " /($dirs)/" "$O/root/play.manifest" |
    grep -vE ' /bin/cutover ' |
    awk '$2 ~ /^\/usr\/man\// { n = split($2, p, "/"); $2 = "/usr/man/" toupper(p[n]) } 1' \
    >"$O/root/release"
mkdir -p "$O/root/etc"
printf 'echo "Wozix: /etc/rc done"\n' >"$O/root/etc/rc"
# A2-1385: no /etc/issue -- the kernel banner ("Wozix 1.0 (maux 65C02)")
# and /etc/motd already carry the identity; a login banner was redundant.
cp "$ROOT/etc/passwd" "$ROOT/etc/group" "$O/root/etc/"
# maux text for what the kernel and the release tools print: high bit, CR
python3 -I - "$O"/root/etc/* <<'PY'
import sys
for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    open(path, 'wb').write(bytes(0x8D if c == 10 else c | 0x80 for c in data))
PY
[ -z "$ETC_DIR" ] || cp "$ETC_DIR"/* "$O/root/etc/"
cp "$K/build/bye.bin" "$O/root/bye"
: >"$O/root/ours"
for f in "$O"/root/etc/*; do
    printf '%s /etc/%s 0644 $0000\n' "$f" "${f##*/}" >>"$O/root/ours"
done
printf '%s /bin/bye 0755 $0800\n' "$O/root/bye" >>"$O/root/ours"
# --tools is staged after the volume with `a2minix populate` (A2-1191): one
# deterministic tree walk replaces the per-file manifest lines, and the
# release files it overrides are replaced in place. It stays out of the
# manifest so the drivers keep their load-address creation order at the end.
if [ -n "$DRV_DIR" ]; then
    DIRS+=(--mkdir /lib --mkdir /lib/drv)
    for f in "$DRV_DIR"/*.drv; do
        printf '%s /lib/drv/%s 0644 $0000\n' "$f" "${f##*/}" >>"$O/root/ours"
    done
fi
# the last line naming a path wins
awk '{ line[$2] = $0 } END { for (p in line) print line[p] }' \
    "$O/root/release" "$O/root/ours" | LC_ALL=C sort -k2 >"$O/root/manifest"
# __init loads /lib/drv in directory (creation) order and refuses a driver below what is
# already resident, so create them by load address (header byte 8), the one that is not
# resident (flag bit 0 of byte 5) before the resident one at the same address.
if [ -n "$DRV_DIR" ]; then
    python3 -I - "$O/root/manifest" <<'PY'
import sys

manifest = sys.argv[1]
lines = open(manifest).read().splitlines()


def key(line):
    host, path = line.split()[:2]
    head = open(host, 'rb').read(24)
    return head[8] | head[9] << 8, head[5] & 1, path


drivers = [l for l in lines if l.split()[1].startswith('/lib/drv/')]
others = [l for l in lines if l not in drivers]
open(manifest, 'w').write(''.join(l + '\n' for l in others + sorted(drivers, key=key)))
PY
fi
find "$O/root" -type f -exec touch -d '2026-01-01T00:00:00Z' {} +

echo "== volume =="
args=(--a2minix "$A2M" --stage1 "$B/stage1.bin" --stage2 "$B/stage2.bin"
      --out "$OUT" --kernel "$O/maux.a2k" --old "$O/maux.a2k"
      --zones "$ZONES" --inodes "$INODES" --manifest "$O/root/manifest"
      --mkdir /bin --mkdir /dev --mkdir /mnt --mkdir /tmp --mkdir /usr
      --mkdir /var --mkdir /var/log --mkdir /var/run ${DIRS[@]+"${DIRS[@]}"})
[ -z "$CMDLINE" ] || args+=(--cmdline "$CMDLINE")
python3 -I scripts/a2boot_image.py build "${args[@]}"
if [ -n "$TOOLS_DIR" ]; then
    echo "== /bin tools: a2minix populate (A2-1191) =="
    "$A2M" populate "$OUT" "$TOOLS_DIR" --dest /bin --mode 0755 --exec-aux '$0800' --replace
fi
if command -v fsck.minix >/dev/null; then
    fsck.minix -f "$OUT" >/dev/null
fi
for f in "$K/build/MAUXPLAY.SYSTEM" "$K/build/MAUXPLAY_KSEG" "$K/build/MAUXPLAY_LSEG" "$K/build/MAUXPLAY_LSEG2" \
         "$O/copyin.lc" "$O/b59.bin" "$O/direct.res" "$O/direct.init" "$O/maux.a2k" "$OUT"; do
    printf '%10d B  %s  %s\n' "$(stat -c %s "$f")" \
        "$(sha256sum "$f" | cut -d' ' -f1)" "${f#"$ROOT"/}"
done
# CB-11 (A2-1582): the parseable final-card line, last so a tail cannot pick
# an intermediate hash.  Callers that post-process (the workstation image)
# print their own line for their final artifact.
card_summary_line "$OUT"
