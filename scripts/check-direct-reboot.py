#!/usr/bin/env python3
"""A2-883: dv_reboot (bye, QUIT, Ctrl-Reset) leaves a machine the card can boot.

usage: check-direct-reboot.py OBJDIR KERNEL LISTING

OBJDIR holds direct.res and direct.lbl. The resident glue and the kernel image
run in a2emu65, which keeps what is written to I/O and returns it on reads, so
registers can be preloaded "armed" and inspected afterwards. The call into the
VFS bank is a stub that records what the machine looked like when the files
were being closed. a2emu65 sets the reset vector to the start address, so the
run starts in a ROM stub: the first time it enters dv_reboot, and arriving
there again, by way of ($FFFC), halts.

It fails the A2-881 way: a timer left armed fires when the card ROM does CLI.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

OBJ, KERNEL, LISTING = sys.argv[1:4]
emu = shutil.which('a2emu65')
if not emu:
    print('check-direct-reboot: SKIP (needs a2emu65)')
    sys.exit(0)

text = open(LISTING, errors='replace').read()
labels = dict((n, int(v, 16)) for v, n in re.findall(
    r'al ([0-9A-F]+) \.(\w+)', open(os.path.join(OBJ, 'direct.lbl')).read()))


def sym(name):
    m = re.search(r'^\s+' + name + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-reboot: %s not in the listing' % name)
    return int(m[1], 16)


def lda_sta(src, dst):
    return bytes([0xAD, src & 255, src >> 8, 0x8D, dst & 255, dst >> 8])


# the stub behind P1_AUXCALL ($0168): record, then "the call succeeded"
RECORD = (lda_sta(0xBF10, 0x0390) + lda_sta(0xC40E, 0x0394) +
          lda_sta(0xC0A9, 0x0395) + lda_sta(0x03FE, 0x0396) +
          bytes([0xA9, 0x00, 0x60]))
# $FF00: lda $03FD / bne halt / inc $03FD / jmp $101C / halt: jmp halt
START = bytes([0xAD, 0xFD, 0x03, 0xD0, 0x06, 0xEE, 0xFD, 0x03, 0x4C, 0x1C,
               0x10, 0x4C, 0x0B, 0xFF])
HALT = 0xFF0B
fails = []


def run(mode):
    dumps = [('main', 0xC40E, 1), ('main', 0xC48E, 1), ('main', 0xC0A9, 1),
             ('main', 0x0390, 16), ('main', 0x03F4, 1), ('main', 0x03FE, 2),
             ('lchi', 0xFFFE, 2), ('main', sym('K_IRQ_HOOK'), 2),
             ('main', sym('K_NOSWITCH'), 1)]
    loads = [
        ('main', 0x1000, open(os.path.join(OBJ, 'direct.res'), 'rb').read()),
        ('main', 0x2000, open(KERNEL, 'rb').read()),
        # A2-3037: byeunit.s and procfile4.s live in LSEG ($1300)
        ('main', 0x1300, open(os.path.join(os.path.dirname(KERNEL),
                                           'MAUXPLAY_LSEG'), 'rb').read()),
        ('main', 0x0168, bytes([0x4C, 0x00, 0x03])),
        ('main', 0x0300, RECORD),
        # the live kernel's state: timer armed, SSC receiving, its vectors
        ('main', 0xC40E, b'\xC0'),
        ('main', 0xC48E, b'\xC0'),
        ('main', 0xC0A9, b'\x55'),
        ('main', 0x03F4, b'\xA5'),
        ('main', 0x03FE, b'\x34\x12'),
        ('lchi', 0xFFFE, b'\xAD\xDE'),
        # what __init saved at boot
        ('main', 0xBFE6, b'\x78\x56\xBC\x9A'),      # dv_vec, in the global page (A2-906)
        ('main', 0xBFEA, b'\x01\x00'),                # dv_all: CLOSE, ref 0
        ('main', sym('K_TIMER_MODE'), bytes([mode])),
        ('main', sym('SER_PRESENT'), b'\x01'),
        ('main', sym('SER_BASELO'), b'\xA8'),
        ('main', sym('K_NOSWITCH'), b'\x00'),
        ('main', sym('K_IRQ_HOOK'), b'\xEE\xEE'),
        ('main', 0x03FD, b'\x00'),
        ('rom', 0xFF00, START),
    ]
    if mode == 1:       # the mouse card's handshake: record what it is told
        loads += [('main', sym('MOUSE_SND_CMD'),
                   bytes([0x8D, 0x98, 0x03, 0xEE, 0x99, 0x03, 0x60])),
                  ('main', sym('MOUSE_RD_BYTE'), b'\x60')]
    with tempfile.TemporaryDirectory() as t:
        args = [emu]
        for i, (region, addr, data) in enumerate(loads):
            path = os.path.join(t, 'l%02d' % i)
            open(path, 'wb').write(data)
            args += ['--load', '%s:0x%04X:%s' % (region, addr, path)]
        for region, addr, n in dumps:
            args += ['--dump', '%s:0x%04X:%d' % (region, addr, n)]
        args += ['--pc', '0xFF00', '--halt-pc', '0x%04X' % HALT,
                 '--max-cycles', '200000']
        out = subprocess.run(args, capture_output=True, text=True,
                             timeout=60).stdout
    mem = {(m[1], int(m[2], 16)): bytes.fromhex(m[3]) for m in re.finditer(
        r'(?m)^(\w+):\$([0-9A-F]{4}):((?: [0-9A-F]{2})+)', out)}
    end = re.search(r'(?m)^HALT=(\S+) .*P=\$([0-9A-F]{2}) .*LC=(\S+)', out)
    return end, mem, out


def check(ok, what):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)


for mode, name in ((2, 'Mockingboard tick'), (1, 'mouse tick')):
    print(name)
    end, mem, out = run(mode)
    if not end or len(mem) < 9:
        sys.exit('check-direct-reboot: a2emu65 failed:\n' + out[-1500:])
    rec = mem['main', 0x0390]
    check(end[1] == 'HALT_PC', 'reaches the reset vector in ROM')
    check(int(end[2], 16) & 4 and end[3].startswith('RO'),
          'IRQ masked, ROM mapped (P=$%s LC=%s)' % (end[2], end[3]))
    check(mem['main', 0xC40E] == b'\x7F' and mem['main', 0xC48E] == b'\x7F',
          'both VIAs of the Mockingboard slot disabled')
    check(mem['main', sym('K_IRQ_HOOK')] ==
          sym('TIMER_ISR_NOP').to_bytes(2, 'little'),
          "the kernel's tick shutdown ran (TMR_QUIESCE)")
    check(mem['main', 0xC0A9] == b'\x00', 'SSC programmed reset')
    check(rec[0] == 0xCC and rec[4] == 0x7F and rec[5] == 0x00,
          'files closed, with the sources already off')
    check(mem['main', sym('K_NOSWITCH')] != b'\x00', 'no process switch')
    check(mem['main', 0x03FE] == b'\x78\x56' and
          mem['lchi', 0xFFFE] == b'\xBC\x9A',
          '$03FE and the card $FFFE are as the boot found them')
    check(mem['main', 0x03F4] == b'\x00', 'the next reset is a cold start')
    if mode == 1:
        check(rec[8] == 0x20 and rec[9] == 2,
              'mouse set to mode 0 and served')

print('check-direct-reboot: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
