#!/usr/bin/env bash
# A2-554: HOST-only runner for the Bank-59 mailbox VFS dispatcher.
#
#   scripts/test-minix-vfs-disp.sh
#
# Builds cmd/a2minix, runs the gcc mailbox end-to-end test (full lifecycle via
# the 16-byte wire mailbox, then a2minix fsck + /sbin/fsck.minix -f + a2minix
# cat), re-runs the RO/RW/ProDOS regressions, builds the maux SDK, and records
# the LTO-linked Bank-59 image (mos-common-clang -Oz -flto) and asserts its
# end address stays below the 2 KiB C stack at $B800. Zero MAME/Docker.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

export GOFLAGS="${GOFLAGS:--buildvcs=false}"
LLVM="$ROOT/toolchains/.install/llvm-mos-repaired/bin"
[ -x "$LLVM/mos-common-clang" ] || { echo "test-minix-vfs-disp: llvm-mos missing at $LLVM" >&2; exit 1; }
[ -x /sbin/fsck.minix ] || { echo "test-minix-vfs-disp: /sbin/fsck.minix missing" >&2; exit 1; }

WORK=$(mktemp -d /tmp/wozix-554.XXXXXX)
trap 'rm -rf "$WORK"' EXIT

echo "== build cmd/a2minix =="
mkdir -p "$ROOT/build"
go build -o "$WORK/a2minix" ./cmd/a2minix
echo "a2minix: $("$WORK/a2minix" 2>&1 | head -1)"

echo "== gcc mailbox end-to-end test =="
gcc -std=c99 -Wall -Wextra -Werror -O2 -I "$ROOT/os/maux/vfs" \
    -o "$WORK/vfs_disp_host_test" \
    "$ROOT/os/maux/vfs/vfs_disp_host_test.c" \
    "$ROOT/os/maux/vfs/vfs_disp.c" \
    "$ROOT/os/maux/vfs/minix_rw.c" "$ROOT/os/maux/vfs/minix_ro.c"
"$WORK/vfs_disp_host_test" "$WORK" "$WORK/a2minix"

echo "== RO regression =="
bash scripts/test-minix-ro-vfs.sh
echo "== RW regression =="
bash scripts/test-minix-rw-vfs.sh
echo "== ProDOS regression =="
bash scripts/test-prodos-ro-pdcp.sh

echo "== make maux-sdk (0 warnings expected) =="
make maux-sdk >"$WORK/maux-sdk.log" 2>&1
echo "maux-sdk warnings=$(grep -icE ': warning:' "$WORK/maux-sdk.log") errors=$(grep -icE ': error:' "$WORK/maux-sdk.log")"
grep -iE ': (warning|error):' "$WORK/maux-sdk.log" | head || true

echo "== Bank-59 LTO-linked image (mos-common-clang -mcpu=mos65c02 -Oz -flto) =="
B59="$ROOT/build/vfs"
TC="$ROOT/toolchains/.install/cc65/bin"
mkdir -p "$B59"
# A2-577: page-1 code template (ca65/ld65, raw 48 B at run address $0148) and
# the A2-568 no-LC stubs linked INTO the Bank-59 image.
"$TC/ca65" --cpu 65SC02 -I os/maux/vfs -o "$B59/p1code.o" os/maux/vfs/p1code.s
"$TC/ld65" -C os/maux/vfs/p1code.cfg -o "$B59/p1code.bin" "$B59/p1code.o"
( cd "$B59" && "$LLVM/mos-common-clang" -mcpu=mos65c02 -c "$ROOT/os/maux/vfs/b59p1.s" -o "$B59/b59p1.o" )
"$LLVM/mos-common-clang" -mcpu=mos65c02 -c os/maux/vfs/b59stub.s -o "$B59/b59stub.o"
SRCS="os/maux/vfs/bank59_entry.c os/maux/vfs/vfs_disp.c os/maux/vfs/minix_rw.c os/maux/vfs/minix_ro.c"
OBJS="$B59/b59stub.o $B59/b59p1.o"
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles \
    -T os/maux/vfs/bank59.ld -Wl,--gc-sections -Wl,--icf=all -Wl,-Map="$B59/bank59_vfs.map" \
    -o "$B59/bank59_vfs.elf" $SRCS $OBJS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles \
    -T os/maux/vfs/bank59_raw.ld -L os/maux/vfs -Wl,--gc-sections \
    -Wl,-Map="$B59/bank59_vfs_raw.map" -o "$B59/bank59_vfs.bin" $SRCS $OBJS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack
python3 - "$LLVM" "$B59/bank59_vfs.elf" "$B59/bank59_vfs.bin" "$B59/p1code.bin" <<'PY'
import re, subprocess, sys
llvm, elf, binp, p1bin = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
out = subprocess.check_output([llvm + "/llvm-objdump", "-h", elf], text=True)
secs = {}
for line in out.splitlines():
    f = line.split()
    if len(f) >= 4 and f[1].startswith('.'):
        try:
            secs[f[1]] = (int(f[3], 16), int(f[2], 16))  # vma, size
        except ValueError:
            pass
end = 0
for n in ('.bank59_entry', '.text', '.rodata', '.data', '.bss', '.noinit'):
    if n in secs:
        v, s = secs[n]
        end = max(end, v + s)
        print("BANK59 %-16s vma=$%04X size=%5d end=$%04X" % (n, v, s, v + s))
nm = subprocess.check_output([llvm + "/llvm-nm", elf], text=True)
ret = sum(1 for l in nm.splitlines() if re.search(r' [tT] (op_[a-z]+|mx_vfs_dispatch)$', l))
def symaddr(name):
    for l in nm.splitlines():
        if re.search(r' [a-zA-Z] ' + name + r'$', l):
            return int(l.split()[0], 16)
    return None
mbox = symaddr("bank59_mbox")
zps = symaddr("bank59_zp_save")
entry = symaddr("bank59_entry")
p1tpl = symaddr("bank59_p1tpl")
stubs = [s for s in ("b59_copy_in", "b59_copy_out", "b59_read_blk512", "b59_write_blk512")
         if symaddr(s) is not None]
import os
print("BANK59 __bank59_end=$%04X abi_page=$B7D0 headroom=%d B  bin=%d B" %
      (end, 0xB7D0 - end, os.path.getsize(binp)))
print("BANK59 retained dispatch+handlers: %d/15" % ret)
print("BANK59 ABI: entry=$%04X zp_save=$%04X mbox=$%04X p1tpl=$%04X" %
      (entry or 0, zps or 0, mbox or 0, p1tpl or 0))
# A2-577: .bank59_p1tpl must be exactly $0208, 48 B, and byte-equal p1code.bin.
p1sec = secs.get('.bank59_p1tpl')
assert p1sec is not None, ".bank59_p1tpl missing from the Bank-59 image"
p1v, p1s = p1sec
want = open(p1bin, 'rb').read()
# llvm-mos-repaired ships no llvm-objcopy; parse `llvm-objdump -s` hex.
dump = subprocess.check_output([llvm + "/llvm-objdump", "-s", "-j", ".bank59_p1tpl", elf], text=True)
got = bytearray()
for line in dump.splitlines():
    f = line.split()
    if len(f) >= 2 and re.fullmatch(r'[0-9a-fA-F]{4}', f[0]):
        for g in f[1:]:
            if re.fullmatch(r'[0-9a-fA-F]{8}', g):
                got += bytes.fromhex(g)
            else:
                break
got = bytes(got)
print("BANK59 p1tpl vma=$%04X size=%d (want $0208/48) bytes_match_p1code.bin=%s" %
      (p1v, p1s, got == want))
assert p1v == 0x0208, "page-1 template not at $0208 (got $%04X)" % p1v
assert p1s == 48, "page-1 template not 48 bytes (got %d)" % p1s
assert got == want, "page-1 template bytes != p1code.bin"
print("BANK59 stubs present: %s" % (" ".join(stubs) if stubs else "(none)"))
assert len(stubs) == 4, "no-LC stubs not all retained: %r" % stubs
assert end <= 0xB7D0, "Bank-59 image overruns the fixed ABI page at $B7D0"
assert ret == 15, "dispatcher/opcode handlers not fully retained"
assert entry == 0x0200, "bank59_entry not at $0200"
assert zps == 0xB7D0, "bank59_zp_save not at $B7D0"
assert mbox == 0xB7F0, "bank59_mbox not at $B7F0"
print("BANK59 budget: OK (end $%04X <= $B7D0, %d B free)" % (end, 0xB7D0 - end))
PY

# Unlinked -fno-lto per-object sizes (context only; not the budget check).
echo "== Bank-59 unlinked object sizes (context, -fno-lto) =="
for OPT in -Oz; do
    for SRC in minix_ro minix_rw vfs_disp; do
        "$LLVM/mos-common-clang" -mcpu=mos65c02 "$OPT" -fno-lto -Wall -Wextra -Werror \
            -ffunction-sections -fdata-sections -c \
            -o "$WORK/$SRC${OPT}.o" "$ROOT/os/maux/vfs/$SRC.c"
    done
    "$LLVM/llvm-size" -A "$WORK/minix_ro${OPT}.o" "$WORK/minix_rw${OPT}.o" "$WORK/vfs_disp${OPT}.o" | awk -v O="$OPT" '
        /\.text/ { t += $2 } /\.rodata/ { r += $2 } /\.data/ { d += $2 } /\.bss/ { b += $2 }
        END { printf "UNLINKED(%s): .text=%d .rodata=%d .data=%d .bss=%d\n", O, t, r, d, b }'
done

echo "== Bank-59 stub mos-sim unit harness (A2-579) =="
bash scripts/test-m7-b59stub-sim.sh | tail -4

echo "test-minix-vfs-disp: PASS (0 MAME)"
