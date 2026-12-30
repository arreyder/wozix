#!/usr/bin/env bash
# A2-577 (carried from A2-568): HOST-only link check for the bound Bank-59
# VFS image. Links the resident C sources (bank59_entry.c + vfs_disp.c +
# minix_rw.c + minix_ro.c) with the A2-568 no-LC stubs (b59stub.s) and the
# page-1 code template section (b59p1.s, which .incbins p1code.bin built by
# ca65/ld65 from p1code.s) through bank59.ld. Reports the section layout,
# verifies .bank59_p1tpl is exactly $0208/48 B and byte-equal p1code.bin, and
# that __bank59_end stays below the fixed ABI page at $B7D0. Zero MAME.
#
#   scripts/test-m7-bank59-link.sh
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
LLVM="${LLVM_MOS:-$ROOT/toolchains/.install/llvm-mos-repaired/bin}"
[ -x "$LLVM/mos-common-clang" ] || LLVM=~/wozix/toolchains/.install/llvm-mos-repaired/bin
TC="$ROOT/toolchains/.install/cc65/bin"
V="$ROOT/os/maux/vfs"
O="$ROOT/build/b59link"
mkdir -p "$O"

# 1. page-1 code template: raw 48 B, run address $0148.
"$TC/ca65" --cpu 65SC02 -I "$V" -o "$O/p1code.o" "$V/p1code.s"
"$TC/ld65" -C "$V/p1code.cfg" -o "$O/p1code.bin" "$O/p1code.o"

# 2. Bank-59 side: template section (.incbin p1code.bin) + no-LC stubs.
( cd "$O" && "$LLVM/mos-common-clang" -mcpu=mos65c02 -c "$V/b59p1.s" -o "$O/b59p1.o" )
"$LLVM/mos-common-clang" -mcpu=mos65c02 -c "$V/b59stub.s" -o "$O/b59stub.o"

# 3. LTO-linked resident image.
SRCS="$V/bank59_entry.c $V/vfs_disp.c $V/minix_rw.c $V/minix_ro.c"
OBJS="$O/b59stub.o $O/b59p1.o"
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles -I "$V" \
    -T "$V/bank59.ld" -Wl,--gc-sections -Wl,--icf=all -Wl,-Map="$O/bank59_nolc.map" \
    -o "$O/bank59_nolc.elf" $SRCS $OBJS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles -I "$V" \
    -T "$V/bank59_raw.ld" -L "$V" -Wl,--gc-sections -Wl,-Map="$O/bank59_nolc_raw.map" \
    -o "$O/bank59_nolc.bin" $SRCS $OBJS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack

python3 -B - "$LLVM" "$O/bank59_nolc.elf" "$O/bank59_nolc.bin" "$O/p1code.bin" <<'PY'
import os, re, subprocess, sys
llvm, elf, binp, p1bin = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
out = subprocess.check_output([llvm + "/llvm-objdump", "-h", elf], text=True)
secs = {}
for line in out.splitlines():
    f = line.split()
    if len(f) >= 4 and f[1].startswith('.'):
        try:
            secs[f[1]] = (int(f[3], 16), int(f[2], 16))
        except ValueError:
            pass
end = 0
for n in ('.bank59_entry', '.text', '.rodata', '.data', '.bss', '.noinit'):
    if n in secs:
        v, s = secs[n]
        end = max(end, v + s)
        print("BANK59 %-16s vma=$%04X size=%5d end=$%04X" % (n, v, s, v + s))
nm = subprocess.check_output([llvm + "/llvm-nm", elf], text=True)
def symaddr(name):
    for l in nm.splitlines():
        if re.search(r' [a-zA-Z] ' + re.escape(name) + r'$', l):
            return int(l.split()[0], 16)
    return None
ret = sum(1 for l in nm.splitlines() if re.search(r' [tT] (op_[a-z]+|mx_vfs_dispatch)$', l))
stubs = [s for s in ("b59_copy_in", "b59_copy_out", "b59_read_blk512", "b59_write_blk512")
         if symaddr(s) is not None]
p1 = secs.get('.bank59_p1tpl')
assert p1 is not None, ".bank59_p1tpl missing"
p1v, p1s = p1
want = open(p1bin, 'rb').read()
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
print("BANK59 __bank59_end=$%04X abi_page=$B7D0 headroom=%d B  bin=%d B" %
      (end, 0xB7D0 - end, os.path.getsize(binp)))
print("BANK59 p1tpl vma=$%04X size=%d bytes_match_p1code.bin=%s" % (p1v, p1s, got == want))
print("BANK59 stubs present: %s" % " ".join(stubs))
print("BANK59 retained dispatch+handlers: %d/15" % ret)
for n in ("bank59_entry", "bank59_p1tpl", "bank59_zp_save", "bank59_mbox"):
    print("BANK59 sym %-14s $%04X" % (n, symaddr(n) or 0))
assert p1v == 0x0208, "page-1 template not at $0208"
assert p1s == 48, "page-1 template not 48 bytes"
assert got == want, "page-1 template bytes != p1code.bin"
assert len(stubs) == 4, "no-LC stubs not all retained"
assert end <= 0xB7D0, "Bank-59 image overruns the fixed ABI page at $B7D0"
assert ret == 15, "dispatcher/opcode handlers not fully retained"
assert symaddr("bank59_entry") == 0x0200
assert symaddr("bank59_p1tpl") == 0x0208
assert symaddr("bank59_zp_save") == 0xB7D0
assert symaddr("bank59_mbox") == 0xB7F0
print("test-m7-bank59-link: PASS (end $%04X <= $B7D0, %d B free, 0 MAME)" %
      (end, 0xB7D0 - end))
PY
