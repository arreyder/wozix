#!/usr/bin/env bash
# test-direct-minix.sh -- A2-879: the ProDOS-free maux kernel. HOST only.
#   1. the file layer (pdos.c) on the host against a real a2minix volume
#   2. the image: built twice the same, fsck'd
#   3. in a2emu65: bye/reboot teardown (the glue's dv_reboot), and SSC RTS/CTS
#      flow control (the kernel's routines)
#   4. boot, shell commands, boot options and bye in the typing harness
# SKIPs when the patched maux release volume has not been built
# (os/maux/build.sh patched).
set -euo pipefail
ulimit -c 0  # RLIMIT_CORE=0 (A2-2322): no core dumps from mandatory host gates
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
. "$ROOT/scripts/lib/skip-guard.sh"
if [ ! -f third_party/src/maux-patched/build/play.po ]; then
    skip_or_fail "test-direct-minix: run os/maux/build.sh patched first"
fi
. "$ROOT/scripts/lib/stage-preflight.sh"
stage_preflight_env "$ROOT" || exit 1
export PYTHONDONTWRITEBYTECODE=1
export GOFLAGS="${GOFLAGS:--buildvcs=false}"
W="$ROOT/build/direct-test"
L="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
TC="$ROOT/toolchains/.install/cc65/bin"
VR="${A2_VRCPU:-$ROOT/tools/vendor/vrEmu6502/src}"
rm -rf "$W"
mkdir -p "$W" build/tools

echo "== direct: the file layer on the host =="
go build -o build/tools/a2minix ./cmd/a2minix
A2M="$ROOT/build/tools/a2minix"
scripts/direct-vfs-src.sh "$W/vfs"
V="$W/vfs/os/maux/vfs"
gcc -std=gnu99 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
    -I "$V" -I os/maux/direct -I os/maux/direct/test -o "$W/pdos_test" os/maux/direct/pdos_test.c \
    os/maux/direct/pdos.c "$V/minix_rw.c" "$V/minix_ro.c"
"$A2M" mkfs -2 -n 30 -i 256 -z 4096 "$W/t.minix" >/dev/null
for d in bin etc tmp mnt home wide; do "$A2M" mkdir "$W/t.minix" /$d >/dev/null; done
# A2-1920: Minix v2 boundary-length names (1, 14, 15, 16, 17, 29, 30) for the
# synthesized wide-directory tests in pdos_test.
for n in a abcdefghijklmn abcdefghijklmno abcdefghijklmnop cogs-ab-bench.msh abcdefghijklmnopqrstuvwxyz123 abcdefghijklmnopqrstuvwxyz1234; do
    printf 'x' >"$W/wide-src"
    "$A2M" put "$W/t.minix" "$W/wide-src" "/wide/$n" --mode 0644 >/dev/null
done
printf 'hello world\n' >"$W/motd"
: >"$W/rc"
head -c 3000 /dev/zero >"$W/sh"
"$A2M" put "$W/t.minix" "$W/motd" /etc/motd --mode 0644 >/dev/null
"$A2M" put "$W/t.minix" "$W/rc" /etc/rc --mode 0644 >/dev/null
"$A2M" put "$W/t.minix" "$W/sh" /bin/sh --mode 0755 --gid 0x800 >/dev/null
# A2-1391: a second volume for the mount-table tests (unit 2 -> /mnt)
"$A2M" mkfs -2 -n 30 -i 256 -z 4096 "$W/t2.minix" >/dev/null
printf 'second volume\n' >"$W/b.txt"
"$A2M" put "$W/t2.minix" "$W/b.txt" /b.txt --mode 0644 >/dev/null
"$W/pdos_test" "$W/t.minix" mount "$W/t2.minix"
# A2-1920: the SDK reader against the same synthesized blocks (head green,
# base red, plain + ASan/UBSan)
bash scripts/test-a21920-dir.sh
# A2-3756: the tmpfs backend, incl. its PD_GETDENTS slot cursor.
bash scripts/test-tmpfs-flat.sh
# A2-1937: readdir() amplification instrument (ported from A2-1925). A
# packed 212-entry directory and a scattered-inode one are listed through
# the libc path with a cold zone cache; the VFS 512-byte block-read count
# is printed and bounded.  On this base (A2-1920) the synthesized entries
# are the wide 56-byte shape (9 per block) and make_dirblk resumes the
# walk per block (A2-1977); ceilings are the measured values, see the report.
"$A2M" mkfs -2 -n 30 -i 256 -z 4096 "$W/p.minix" >/dev/null
"$A2M" mkdir "$W/p.minix" /tmp >/dev/null
"$W/pdos_test" "$W/p.minix" dirperf
"$A2M" mkfs -2 -n 30 -i 2048 -z 8192 "$W/f.minix" >/dev/null
"$A2M" mkdir "$W/f.minix" /tmp >/dev/null
"$W/pdos_test" "$W/f.minix" dirfrag
for g in "-i 250 -z 20001" "-i 8190 -z 9000" "-i 100 -z 8193" "-i 33 -z 24577"; do
    # the free counts on bitmaps of other sizes (more map blocks, odd ends)
    "$A2M" mkfs -2 -n 30 $g "$W/g.minix" >/dev/null
    "$A2M" mkdir "$W/g.minix" /tmp >/dev/null
    "$W/pdos_test" "$W/g.minix" count
done
"$A2M" fsck "$W/t.minix" >/dev/null
if command -v fsck.minix >/dev/null; then fsck.minix -f "$W/t.minix" >/dev/null; fi

echo "== direct: image =="
scripts/build-direct-minix-image.sh --out "$W/direct.hdv" >"$W/build.log" 2>&1 ||
    { tail -30 "$W/build.log"; exit 1; }
scripts/build-direct-minix-image.sh --out "$W/again.hdv" >>"$W/build.log" 2>&1
cmp "$W/direct.hdv" "$W/again.hdv" ||
    { echo "test-direct-minix: volume not reproducible"; exit 1; }
echo "  built twice, same bytes"

echo "== direct: the VFS bank's soft stack (A2-906) =="
python3 -I -B scripts/check-b59-stack.py build/direct/obj/b59.bin.elf \
    toolchains/.install/llvm-mos-repaired/bin/llvm-objdump 800

echo "== direct: the mount table's Main anchor (A2-1391) =="
python3 -I -B scripts/check-direct-mount.py

echo "== direct: the VFS bank's assembly helpers =="
scripts/test-b59-asm.sh

echo "== direct: COPYIN_ENTRY, in the Language Card (a2emu65, A2-909) =="
python3 -I -B scripts/test-copyin.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt build/direct/obj/copyin.lc

echo "== direct: COPYOUT_ENTRY (a2emu65) =="
python3 -I -B scripts/test-copyout.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/obj/kbind.inc

echo "== direct: the password hash and /etc/passwd updates (A2-893) =="
scripts/test-multiuser-host.sh

echo "== direct: bye / reboot teardown =="
python3 -I -B scripts/check-direct-reboot.py build/direct/obj \
    build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt

echo "== direct: SSC RTS/CTS =="
python3 -I -B scripts/check-direct-serial.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

echo "== direct: LSEG2, \$D000 below KSEG (a2emu65, A2-964) =="
python3 -I -B scripts/check-banked-kernel-abi.py
python3 -I -B scripts/check-direct-lseg2.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

echo "== direct: Apple LC bank 1 island (A2-1085) =="
python3 -I -B scripts/check-bank1-map.py
python3 -I -B scripts/check-banked-kernel-abi.py --self-test
# A2-1619: SCH_QSET, the island's SYS_CRED ops 7/8 and PRC_CRED_INH on the
# real kernel bytes (a2emu65); SKIP without it
if command -v a2emu65 >/dev/null; then
    python3 -I -B scripts/test-direct-nice.py
else
    note_skip "test-direct-nice: a2emu65 absent"
fi
python3 -I -B scripts/check-direct-bank1.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

echo "== direct: kernel PTYs (A2-1381) =="
python3 -I -B scripts/check-direct-pty.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

# A2-2006/A2-2025: the native-80 console's aux half ($0400-$07FF) must
# be cleared with $C073 forced and restored, both halves ending $A0, and
# the read windows (N8_LOAD, VCS_N8GATH, TT9_RRN8) must keep their
# main-RAM saves out of aux bank 0 (a2emu65).
echo "== direct: native-80 aux window read/write split (A2-2006/A2-2025) =="
if command -v a2emu65 >/dev/null && [ -f build/direct/maux/build/MAUXPLAY.SYSTEM ]; then
    python3 -I -B scripts/check-n8-aux-init.py \
        --kernel build/direct/maux/build/MAUXPLAY.SYSTEM \
        --listing build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
else
    note_skip "check-n8-aux-init: a2emu65 or the built kernel is absent"
fi
# A2-2025: every N8_AUX_ON write window may store only the (P_PTR2),y
# glass cells -- a main-RAM store inside it lands in aux bank 0 (A2-2024).
echo "== direct: N8 aux write windows store only the glass (A2-2025) =="
if [ -d third_party/src/maux-patched/src/kernel ] && \
   [ -f build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt ]; then
    python3 -I -B scripts/check-n8-window-stores.py --self-test
    python3 -I -B scripts/check-n8-window-stores.py
else
    note_skip "check-n8-window-stores: patched kernel tree or listing absent"
fi

echo "== direct: chip-socket OFT dispatch, close and dup (A2-1498) =="
python3 -I -B scripts/check-direct-ksock-abi.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

echo "== direct: quota-aware socket syscalls (A2-3525) =="
python3 -I -B scripts/check-direct-ksockctl.py \
    build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC" build/direct/obj

echo "== direct: OFT_* tag uniqueness (A2-1509) =="
python3 -I -B scripts/check-oft-tags.py
# A2-1807: no unguarded IRQ-reachable path to BankCopy (static), and the
# tick hook keeps an in-flight BankCopy's state intact (a2emu65 injection).
python3 -I -B scripts/check-irq-bankcopy.py --self-test
python3 -I -B scripts/check-irq-bankcopy.py
if command -v a2emu65 >/dev/null; then
    python3 -I -B scripts/test-irq-bankcopy-emu.py
else
    note_skip "test-irq-bankcopy-emu: a2emu65 absent"
fi

echo "== direct: SYS_KSTAT op 2 batched scan + op 3 capability map (A2-1103/A2-1384) =="
python3 -I -B scripts/check-direct-kstat-mask.py build/direct/maux/build/MAUXPLAY.SYSTEM \
    build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt "$TC"

echo "== direct: boot and shell =="
if [ ! -f "$VR/vrEmu6502.c" ]; then
    note_skip "direct boot: no vrEmu6502 at $VR"
else
    gcc -std=gnu99 -O2 -Wall -DVR_EMU_6502_STATIC -I "$VR" -o "$W/sim" \
        os/maux/a2boot/test/sim.c "$VR/vrEmu6502.c" 2>"$W/sim.log" ||
        { cat "$W/sim.log"; exit 1; }
    "$L/mos-common-clang" -mcpu=mos65c02 -nostdlib -T os/maux/direct/test/sp.ld \
        -o "$W/sp.bin" os/maux/direct/test/sp.S
    for v in "cols40|cols=40" "single|single verbose" "quiet|quiet" \
             "serial|console=serial baud=9600" "timeroff|timer=off nodrv=mouse,ssc"; do
        scripts/build-direct-minix-image.sh --out "$W/${v%%|*}.hdv" \
            --cmdline "${v#*|}" >>"$W/build.log" 2>&1
    done
    timeout 1800 python3 -I -B scripts/check-direct-boot.py "$W/sim" \
        "$W/sp.bin" "$W" "$ROOT"
    # A2-2218: CPU accounting closure vs K_VBL_TICKS and bank-qualified
    # cycle occupancy (k/v/u profile), red on the pre-fix kernel.
    timeout 900 python3 -I -B scripts/test-a2218-cpu-accounting.py \
        "$W/sim" "$W/sp.bin" "$W/direct.hdv" "$ROOT" --prompt '$'
    # A2-1294: `bye -u N` -- the real bye.bin's argument parsing in
    # a2emu65, then the chain boot end to end in the typing harness
    timeout 600 python3 -I -B scripts/check-bye-args.py \
        build/direct/maux/build/bye.bin
    timeout 2400 python3 -I -B scripts/check-bye-unit.py "$W/sim" \
        "$W/sp.bin" "$W" "$W/direct.hdv" "$ROOT" \
        build/direct/maux/build/MAUXPLAY.SYSTEM \
        build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt
    # A2-3756: PD_GETDENTS ($DC) executed by the real Bank-59 and Bank-58
    # binaries. The tmpfs variant first, so build/direct ends on the plain one.
    for t in --tmpfs ""; do
        scripts/build-direct-minix-image.sh --out "$W/getdents.hdv" $t \
            >>"$W/build.log" 2>&1
        timeout 1800 python3 -I -B scripts/check-direct-getdents.py "$W/sim" \
            "$W/sp.bin" "$W" "$W/getdents.hdv" "$ROOT" $t
    done
    # A2-3860: PD_STAT ($DE) executed by the real bank-1 broker + Bank-59/
    # Bank-58 backends: stat/fstat/access, open/unlinked and 3 credential
    # children. Tmpfs first so build/direct ends on the plain variant.
    for t in --tmpfs ""; do
        scripts/build-direct-minix-image.sh --out "$W/stat.hdv" $t \
            >>"$W/build.log" 2>&1
        timeout 1800 python3 -I -B scripts/check-direct-stat.py "$W/sim" \
            "$W/sp.bin" "$W" "$W/stat.hdv" "$ROOT" $t
    done
    # A2-3837 ABI-02: the native classic READDIR door latches legacy on the
    # first call and preserves nonzero RD_MDATE/RD_MTIME (not the $DC path).
    timeout 600 python3 -I -B scripts/check-direct-classic-readdir.py \
        "$W/sim" "$W/sp.bin" "$W" "$W/getdents.hdv" "$ROOT"
fi
fail_if_skipped "test-direct-minix"
echo "test-direct-minix: PASS"
