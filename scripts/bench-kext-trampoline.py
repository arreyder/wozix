#!/usr/bin/env python3
"""A2-4230: a2emu65 microbench of the PR1 KEXT call gate at $0200.

Loads build/direct/obj/kext.bin into aux bank 60 (banks-4 of 64), runs a
small main-RAM caller that selects the bank, sets RAMRD aux, JSRs $0200 and
restores main mapping, and reads the exact JSR->return cycle count from the
emulator trace.  Asserts the returned A = $4B ('K'), the restored bank and the
mapping state; exits non-zero on any mismatch.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_KEXT = os.path.join(ROOT, 'build/direct/obj/kext.bin')

# Caller at main page 1 ($0180): $0000-$01FF stays main under RAMRDON,
# so the code keeps fetching while $0200+ reads aux.  RTS pushes at $01FC..
# (initial SP=$FD), clear of the caller.
#   lda #60; sta $C073; sta $C003 (RAMRDON); jsr $0200
#   sta $0820 (save A); sta $C002 (RAMRDOFF); stz $C073; jmp $0194
CALLER = bytes.fromhex(
    'a93c'          # lda #$3C (bank 60 = 64-4)
    '8d73c0'        # sta $C073
    '8d03c0'        # sta $C003 RAMRDON
    '200002'        # jsr $0200
    '8d2008'        # sta $0820
    '8d02c0'        # sta $C002 RAMRDOFF
    '9c73c0'        # stz $C073
    '4c9401')       # jmp $0194 (halt_pc)


def assemble_kext(out):
    tc = os.path.join(ROOT, 'toolchains/.install/cc65/bin')
    subprocess.run([os.path.join(tc, 'ca65'), '--cpu', '65C02', '-o',
                    out + '.o', os.path.join(ROOT, 'os/maux/direct/kext.s')],
                   check=True)
    subprocess.run([os.path.join(tc, 'ld65'), '-C',
                    os.path.join(ROOT, 'os/maux/direct/kext.cfg'), '-o', out,
                    out + '.o'], check=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--kext', default=DEFAULT_KEXT)
    ap.add_argument('--emu', default=None,
                    help='a2emu65 path (default: $A2EMU65, PATH, tools/a2emu65)')
    args = ap.parse_args()
    if args.emu:
        emu = args.emu
    elif os.environ.get('A2EMU65'):
        emu = os.environ['A2EMU65']
    else:
        emu = (shutil.which('a2emu65')
               or os.path.join(ROOT, 'tools', 'a2emu65'))
    if not os.path.isfile(emu):
        raise SystemExit('bench-kext-trampoline: a2emu65 not found at %s '
                         '(set A2EMU65, pass --emu, or add it to PATH)' % emu)

    with tempfile.TemporaryDirectory() as tmp:
        kext = args.kext
        if not os.path.isfile(kext):
            kext = os.path.join(tmp, 'kext.bin')
            assemble_kext(kext)
        image = open(kext, 'rb').read()
        if image != bytes.fromhex('4c0302 a94b 60'):
            raise SystemExit('bench-kext-trampoline: unexpected kext.bin bytes %s'
                             % image.hex())
        caller = os.path.join(tmp, 'caller.bin')
        open(caller, 'wb').write(CALLER)
        cmd = [emu,
               '--load', 'main:0x0180:' + caller,
               '--load', 'aux60:0x0200:' + kext,
               '--pc', '0x0180', '--halt-pc', '0x0194',
               '--max-cycles', '1000', '--trace',
               '--dump', 'main:0x0820:1']
        r = subprocess.run(cmd, capture_output=True, text=True, check=True)
        out = r.stdout

    halt = re.search(r'HALT=HALT_PC cycles=(\d+) PC=\$0194 A=\$([0-9A-F]{2}).*'
                     r'R=(\w) W=(\w) ZP=(\w).*B=\$([0-9A-F]{2})', out)
    if not halt:
        raise SystemExit('bench-kext-trampoline: no halt:\n' + out[-2000:])
    cycles, acc, rd, wr, zp, bank = halt.groups()
    dump = re.search(r'main:\$0820: ([0-9A-F]{2})', out)
    if not dump or dump.group(1) != '4B' or acc != '4B':
        raise SystemExit('bench-kext-trampoline: ping returned A=%s dump=%s, want 4B'
                         % (acc, dump.group(1) if dump else None))
    if (rd, wr, zp, bank) != ('M', 'M', 'M', '00'):
        raise SystemExit('bench-kext-trampoline: restore state R=%s W=%s ZP=%s B=%s'
                         % (rd, wr, zp, bank))
    trace = {}
    for m in re.finditer(r'(?m)^\s*(\d+)\s+\$([0-9A-F]{4})\s+(\S+)', out):
        trace.setdefault(int(m.group(2), 16), (int(m.group(1)), m.group(3)))
    for pc, op in ((0x0188, 'jsr'), (0x0200, 'jmp'), (0x0203, 'lda'),
                   (0x0205, 'rts'), (0x018B, 'sta')):
        if pc not in trace or not trace[pc][1].startswith(op):
            raise SystemExit('bench-kext-trampoline: trace missing %s at $%04X'
                             % (op, pc))
    round_trip = trace[0x018B][0] - trace[0x0188][0]
    gate = round_trip - 6       # exclude the caller's JSR; includes JMP+LDA+RTS
    if round_trip != 17:
        raise SystemExit('bench-kext-trampoline: round trip %d cycles, want 17'
                         % round_trip)
    print('bench-kext-trampoline: PASS  A=$4B bank=60->0 mapping=main')
    print('  KEXT $0200 gate: JSR 6 + JMP $0203 3 + LDA #$4B 2 + RTS 6 = %d cycles'
          % round_trip)
    print('  KEXT-resident portion (JMP+LDA+RTS): %d cycles; total halt %s cycles'
          % (gate, cycles))


if __name__ == '__main__':
    main()
