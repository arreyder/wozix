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
mkdir -p "$B59"
SRCS="os/maux/vfs/bank59_entry.c os/maux/vfs/vfs_disp.c os/maux/vfs/minix_rw.c os/maux/vfs/minix_ro.c"
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles \
    -T os/maux/vfs/bank59.ld -Wl,--gc-sections -Wl,--icf=all -Wl,-Map="$B59/bank59_vfs.map" \
    -o "$B59/bank59_vfs.elf" $SRCS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack
# shellcheck disable=SC2086
"$LLVM/mos-common-clang" -mcpu=mos65c02 -Oz -flto -nostartfiles \
    -T os/maux/vfs/bank59_raw.ld -L os/maux/vfs -Wl,--gc-sections \
    -Wl,-Map="$B59/bank59_vfs_raw.map" -o "$B59/bank59_vfs.bin" $SRCS \
    -Wl,--start-group -lc -Wl,--end-group -linit-stack
python3 - "$LLVM" "$B59/bank59_vfs.elf" "$B59/bank59_vfs.bin" <<'PY'
import re, subprocess, sys
llvm, elf, binp = sys.argv[1], sys.argv[2], sys.argv[3]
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
import os
print("BANK59 __bank59_end=$%04X abi_page=$B7D0 headroom=%d B  bin=%d B" %
      (end, 0xB7D0 - end, os.path.getsize(binp)))
print("BANK59 retained dispatch+handlers: %d/15" % ret)
print("BANK59 ABI: entry=$%04X zp_save=$%04X mbox=$%04X" %
      (entry or 0, zps or 0, mbox or 0))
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

echo "test-minix-vfs-disp: PASS (0 MAME)"
