#!/usr/bin/env python3
"""A2-879: the direct kernel's RTS/CTS flow control, run in a2emu65.

usage: check-direct-serial.py KERNEL LISTING TOOLCHAIN_BIN

a2emu65 returns RAM for registers it does not model, so a preloaded status
byte stands in for a 6551 with a character always waiting, and the COMMAND
register keeps what the driver writes. The routines under test are the ones in
the kernel image: NET_ISR, SER_POLL, SER_GATE, SER_UNGATE, SER_TXBYTE (and
what they call in LSEG and, through KSEG_CALL, in LSEG2 (A2-964), which are loaded beside the flat image).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

KERNEL, LISTING, TC = sys.argv[1:4]
CMD, DATA = 0xC0AA, 0xC0A8
ON, OFF = 0x09, 0x01            # DTR + RX IRQ, RTS low / high
NAMES = ['NET_ISR', 'SER_POLL', 'SER_GATE', 'SER_UNGATE', 'SER_TXBYTE',
         'SER_BASELO', 'NET_ON', 'SER_PRESENT', 'SER_HELD', 'SER_BYTES',
         'SER_SAMPLE', 'SER_WRP', 'SER_RDP', 'SER_NEW', 'SER_CTL', 'K_TIMER_MODE',
         'SER_FREEAT', 'SER_WAIT']

emu = shutil.which('a2emu65')
if not emu:
    print('check-direct-serial: SKIP (needs a2emu65)')
    sys.exit(0)
text = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    m = re.search(r'^\s+' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-serial: %s not in the listing' % n)
    sym[n] = int(m[1], 16)

# (assembly, what the COMMAND register must hold afterwards, or None)
steps = [
    ('ldx #15\n:  phx\n   jsr NET_ISR\n   plx\n   dex\n   bne :-', ON,
     'RTS stays low up to 15 bytes in the ring'),
    ('jsr NET_ISR', OFF, 'the 16th byte raises RTS from the interrupt'),
    ('jsr SER_UNGATE', OFF, 'a full ring is not released after disk I/O'),
    ('lda #$10\n   sta $C0A9\n   lda #15\n   sta SER_BYTES\n   jsr SER_UNGATE', ON,
     'a drained ring is'),
    ('jsr SER_GATE', OFF, 'a masked kernel call raises RTS'),
    ('jsr SER_UNGATE', ON, 'and lowers it again'),
    ('jsr SER_GATE\n   stz SER_FREEAT\n   stz SER_BYTES\n   jsr SER_UNGATE', OFF,
     'idle mode (A2-960): a drained ring is not released'),
    ('lda #16\n   sta SER_FREEAT\n   jsr SER_UNGATE', ON, 'and is again without it'),
    ('stz NET_ON\n   jsr SER_GATE\n   lda #1\n   sta NET_ON', ON,
     'a polled port is left alone'),
    ('lda #200\n   sta SER_BYTES\n   stz SER_NEW\n   jsr SER_POLL', OFF,
     'the tick raises RTS (not XOFF) on a full ring'),
    ("lda #'Z'\n   jsr SER_TXBYTE", OFF,
     'a byte sent while held leaves RTS high again'),
]
src = ['.setcpu "65C02"'] + ['%s = $%04X' % kv for kv in sym.items()]
src += ['RES = $0600', 'start:', '   lda #$A8', '   sta SER_BASELO',
        '   lda #1', '   sta NET_ON', '   sta SER_PRESENT']
src += ['   stz %s' % n for n in ('SER_HELD', 'SER_BYTES', 'SER_WRP',
                                  'SER_RDP', 'SER_NEW', 'K_TIMER_MODE', 'SER_WAIT')]
src += ['   lda #$1F', '   sta SER_CTL', '   lda #%d' % ON,
        '   sta $%04X' % CMD]
for i, (asm, _, _) in enumerate(steps):
    src += ['   ' + asm, '   lda $%04X' % CMD, '   sta RES+%d' % i,
            '   lda SER_HELD', '   sta RES+16+%d' % i]
    if i == len(steps) - 1:
        src += ['   lda $%04X' % DATA, '   sta RES+32']
# TX polling may have cleared IRQ before the receiver was drained.
# Supply RDRF without bit 7 and verify enqueue across an 8-bit wrap:
# the sampler takes the byte RDRF holds and the one in flight (A2-1141),
# and a later sample with RDRF clear must not queue again.
src += ['   stz SER_BYTES', '   lda #$FF', '   sta SER_WRP',
        '   lda #$18', '   sta $C0A9', '   jsr SER_SAMPLE',
        '   sta RES+33', '   lda SER_BYTES', '   sta RES+34',
        '   lda SER_WRP', '   sta RES+35',
        '   lda #$10', '   sta $C0A9', '   jsr SER_SAMPLE',
        '   lda SER_BYTES', '   sta RES+36',
        '.export halt', 'halt: jmp halt']

with tempfile.TemporaryDirectory() as t:
    def path(n):
        return os.path.join(t, n)
    open(path('d.s'), 'w').write('\n'.join(src) + '\n')
    open(path('d.cfg'), 'w').write(
        'MEMORY { M: start=$0300, size=$200, file=%O; }\n'
        'SEGMENTS { CODE: load=M, type=ro; }\n')
    # a2emu65 serves $C0A8 'x' and $C0A9 = IRQ | TDRE | RDRF
    open(path('acia'), 'wb').write(bytes([ord('x'), 0x98]))
    subprocess.run([os.path.join(TC, 'ca65'), '-o', path('d.o'), path('d.s')],
                   check=True)
    subprocess.run([os.path.join(TC, 'ld65'), '-C', path('d.cfg'), '-o',
                    path('d.bin'), '-Ln', path('d.lbl'), path('d.o')],
                   check=True)
    halt = int(re.search(r'al ([0-9A-F]+) \.halt', open(path('d.lbl')).read())[1],
               16)
    r = subprocess.run(
        [emu, '--load', 'main:0x2000:' + KERNEL,
         '--load', 'main:0x1300:' + os.path.join(os.path.dirname(KERNEL), 'MAUXPLAY_LSEG'),
         '--load', 'lcb2:0xD000:' + os.path.join(os.path.dirname(KERNEL), 'MAUXPLAY_LSEG2'),
         '--load', 'main:0x0300:' + path('d.bin'),
         '--load', 'main:0xC0A8:' + path('acia'), '--pc', '0x0300',
         '--halt-pc', '0x%04X' % halt, '--max-cycles', '2000000',
         '--dump', 'main:0x0600:48'], capture_output=True, text=True,
        timeout=120)
m = re.search(r'(?m)^main:\$0600:((?: [0-9A-F]{2})+)', r.stdout)
res = bytes.fromhex(m[1]) if m else b''
if len(res) < 33 or 'HALT=' not in r.stdout:
    sys.exit('check-direct-serial: a2emu65 failed:\n' + r.stdout[-1500:] +
             r.stderr[-500:])
bad = 0
for i, (_, want, what) in enumerate(steps):
    ok = res[i] == want and res[16 + i] == (want == OFF)
    bad += not ok
    print('  %s %s (command $%02X)' % ('ok ' if ok else 'BAD', what, res[i]))
ok = res[32] == ord('Z')
bad += not ok
print('  %s the held byte was still transmitted' % ('ok ' if ok else 'BAD'))
ok = res[33:37] == bytes([0x18, 2, 1, 2])
bad += not ok
print('  %s TX poll preserves TDRE and queues the byte and the one in flight across ring wrap'
      % ('ok ' if ok else 'BAD'))
print('check-direct-serial: ' + ('FAIL' if bad else 'PASS'))
sys.exit(1 if bad else 0)
