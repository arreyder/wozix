#!/usr/bin/env python3
"""A2-1294: `bye -u N` argument parsing, the real bye.bin in a2emu65.

usage: check-bye-args.py BYE_BIN

Loads the direct image's bye.bin at $0800 (LOAD_BASE), sets up the argv
block the kernel stages ($0200 argc, $0201 pointers, $0300 strings,
high-bit like the shell's own text), stubs the $FF00 syscall gate, and
runs to the gate's halt. SYS_BYE records the parms block's byte 0 (the
requested unit) and SYS_EXIT records the parms block's byte 0 (the exit
status), so every case is one number: the unit for a valid `-u`, 0 for a
bare `bye`, and exit 2 with no SYS_BYE for every other spelling.

The gate stub is the only environment: the calls bye makes before
SYS_BYE/SYS_EXIT are the farewell/usage writes and their flush, and it
answers them all with success."""
import re
import shutil
import subprocess
import sys
import tempfile

BIN = sys.argv[1]
emu = shutil.which('a2emu65')
if not emu:
    print('check-bye-args: SKIP (needs a2emu65)')
    sys.exit(0)

# $FF00: cpy #23 / beq bye; cpy #2 / beq exit; else clc, A=0, rts.
# bye  (FF0C): read (A/X) -> the unit, mark $0391, halt at $FF40.
# exit (FF30): read (A/X) -> the status, mark $0393, halt.
GATE = bytearray(0x44)
for at, data in (
        (0xFF00, bytes([0xC0, 0x17, 0xF0, 0x08, 0xC0, 0x02, 0xF0, 0x28,
                        0x18, 0xA9, 0x00, 0x60])),
        (0xFF0C, bytes([0x85, 0x40, 0x86, 0x41, 0xA0, 0x00, 0xB1, 0x40,
                        0x8D, 0x90, 0x03, 0xA9, 0xEE, 0x8D, 0x91, 0x03,
                        0x4C, 0x40, 0xFF])),
        (0xFF30, bytes([0x85, 0x40, 0x86, 0x41, 0xA0, 0x00, 0xB1, 0x40,
                        0x8D, 0x92, 0x03, 0xA9, 0xEE, 0x8D, 0x93, 0x03,
                        0x4C, 0x40, 0xFF])),
        (0xFF40, bytes([0x4C, 0x40, 0xFF]))):
    GATE[at - 0xFF00:at - 0xFF00 + len(data)] = data

fails = []


def run(argv):
    strings, ptrs = bytearray(), []
    for a in argv:
        ptrs.append(0x0300 + len(strings))
        strings += bytes(c | 0x80 for c in a.encode()) + b'\x00'
    block = bytearray([len(argv)])
    for p in ptrs:
        block += p.to_bytes(2, 'little')
    with tempfile.TemporaryDirectory() as t:
        def blob(name, data):
            path = t + '/' + name
            with open(path, 'wb') as f:
                f.write(bytes(data))
            return path
        args = [emu,
                '--load', 'main:0x0800:' + blob('bye', open(BIN, 'rb').read()),
                '--load', 'main:0x0200:' + blob('argv', block),
                '--load', 'main:0x0300:' + blob('str', strings),
                # liba's stdio buffer selects LC bank 2 RAM before its
                # first write, and the real gate lives in the LC common
                # $E000-$FFFF: load the stub into both, as the kernel's
                # $FF00 page is there and the ROM is what a reader sees
                # before the first LC switch.
                '--load', 'lchi:0xFF00:' + blob('gate', GATE),
                '--load', 'rom:0xFF00:' + blob('gate', GATE),
                '--dump', 'main:0x0390:4',
                '--pc', '0x0800', '--halt-pc', '0xFF40', '--max-cycles', '4000000']
        r = subprocess.run(args, capture_output=True, text=True, timeout=60)
    m = re.search(r'(?m)^main:\$0390:((?: [0-9A-F]{2})+)', r.stdout)
    if not m:
        raise SystemExit('check-bye-args: a2emu65 failed:\n' + r.stdout[-1500:] +
                         r.stderr[-500:])
    return bytes.fromhex(m.group(1))


def check(ok, what):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)


def sys_bye_unit(argv):
    rec = run(argv)
    assert rec[1] == 0xEE, 'not SYS_BYE for %r: %s' % (argv, rec.hex())
    return rec[0]


def sys_exit_status(argv):
    rec = run(argv)
    assert rec[3] == 0xEE, 'not SYS_EXIT for %r: %s' % (argv, rec.hex())
    return rec[2]


print('bye -u: valid units reach SYS_BYE with the unit')
for unit in (1, 8):
    check(sys_bye_unit(['bye', '-u', str(unit)]) == unit,
          'bye -u %d -> SYS_BYE unit %d' % (unit, unit))
check(sys_bye_unit(['bye']) == 0, 'bare bye -> SYS_BYE unit 0 (unchanged)')

print('bye -u: every other spelling is the usage error (exit 2, no SYS_BYE)')
for argv in (['bye', '-u', '9'], ['bye', '-u', '0'], ['bye', '-u', 'a'],
             ['bye', '-u', '12'], ['bye', '-u'], ['bye', '-u', '2', 'x'],
             ['bye', '-u', '2', ''], ['bye', '-U', '2'], ['bye', '-u', '-1']):
    check(sys_exit_status(argv) == 2,
          '%s -> exit 2' % ' '.join(argv[1:]))

print('check-bye-args: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
