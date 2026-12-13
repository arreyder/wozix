#!/usr/bin/env python3
"""A2-964: LSEG2, $D000 in KSEG's Language Card bank, on the built images in a2emu65.

usage: check-direct-lseg2.py KERNEL LISTING TOOLCHAIN_BIN

KERNEL is MAUXPLAY.SYSTEM; its _KSEG, _LSEG and _LSEG2 siblings are loaded with it. The routines
under test are the kernel's own, entered through its own KSEG_CALL:
  * from the other $D000 bank (where flat code usually runs) and from KSEG's: the routine runs,
    the bank and the stack come back;
  * an interrupt at every point of a long LSEG2 routine (the serial window). The handler does
    what the tick does: saves P_TMP, calls into LSEG2 again through KSEG_CALL, also from the
    other bank, and goes back to the bank it found. The interrupted call ends as if alone.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

KERNEL, LISTING, TC = sys.argv[1:4]
NAMES = ['KSEG_CALL', 'PIPE_POLL', 'SERI_POLL', 'SER_WINDOW', 'SER_FREEAT', 'SER_WAIT', 'SER_BYTES',
         'SER_BASELO', 'SER_CTL', 'SER_HELD', 'SER_PRESENT', 'NET_ON', 'SER_WRP', 'SER_RDP', 'SER_NEW',
         'PL_FD', 'PL_HUP', 'OFT_TYPE', 'OFT_PIPE', 'PIPE_WREFS', 'PIPE_RREFS', 'PIPE_BYTES',
         'P_TMP', 'P_TMP2', 'SER_RING']

emu = shutil.which('a2emu65')
if not emu:
    sys.exit('check-direct-lseg2: a2emu65 required for the banked ABI gate')
text = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    # "NAME = $1234", or for an equate on another, "NAME = {{$0A00}}+256"
    m = re.search(r'^\s*' + n + r'\s+=\s+(?:\$([0-9A-F]+)|\{+\$([0-9A-F]+)\}+\+(\d+))\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-lseg2: %s not in the listing' % n)
    sym[n] = int(m[1], 16) if m[1] else int(m[2], 16) + int(m[3])
assert 0xD000 <= sym['PIPE_POLL'] < 0xD400 and 0xD000 <= sym['SERI_POLL'] < 0xD400, 'not in LSEG2'

build = os.path.dirname(KERNEL)
BANK2, BANK1 = 0xC083, 0xC08B           # hardware bank 2 holds LSEG2 and KSEG; read RAM twice
HARNESS = r'''
.setcpu "65C02"
RES   = $0800
IRQS  = $0840                   ; interrupts taken
INSIDE= $0841                   ; ... of them in LSEG2
BAD   = $0842                   ; a nested call that came back wrong
BANKAT= $0843
start:  sei
        ldx #$FF
        txs
        stz IRQS
        stz INSIDE
        stz BAD

; 1: from the other bank, a read end with no writer: ready, hung up
        bit BANK1
        bit BANK1
        lda #1                  ; OFT_PIPE_R
        sta OFT_TYPE+3
        lda #2
        sta OFT_PIPE+3
        stz PIPE_WREFS+2
        lda #1
        sta PL_FD
        stz PL_HUP
        ldx #3
        clc
        jsr KSEG_CALL
        .word PIPE_POLL
        php
        pla
        and #1
        sta RES+0               ; carry: ready
        lda PL_HUP
        sta RES+1               ; bit 1: descriptor 1
        lda $C011
        and #$80
        sta RES+2               ; 0: bank 1 again
        tsx
        stx RES+3

; 2: from KSEG's bank, a write end with 200 bytes queued: not ready, the bank stays
        bit BANK2
        bit BANK2
        lda #2                  ; OFT_PIPE_W
        sta OFT_TYPE+4
        lda #3
        sta OFT_PIPE+4
        lda #1
        sta PIPE_RREFS+3
        lda #200
        sta PIPE_BYTES+3
        stz PL_HUP
        ldx #4
        sec
        jsr KSEG_CALL
        .word PIPE_POLL
        php
        pla
        and #1
        sta RES+4
        lda $C011
        and #$80
        sta RES+5

; 3: an idle-mode poll with nothing on the line: a window, RTS high again
        bit BANK1
        bit BANK1
        jsr serial
        lda #$10                ; TDRE, nothing received
        sta $C0A9
        jsr KSEG_CALL
        .word SERI_POLL
        sta RES+6               ; 0 bytes
        lda SER_WAIT
        sta RES+7               ; a reader has waited
        lda $C0AA
        sta RES+8               ; command: RTS high
        lda $C011
        and #$80
        sta RES+9

; 4: the same with a byte always there: the window stops at its cap and keeps the bytes
        jsr serial
        lda #$18
        sta $C0A9
        jsr KSEG_CALL
        .word SERI_POLL
        sta RES+10
        lda SER_RING
        sta RES+11
        lda $C0AA
        sta RES+12

; 5: a window again, with interrupts on. The interrupt comes from the command line.
        jsr serial
        lda #$10
        sta $C0A9
        stz P_TMP
        stz P_TMP2
        ; Diagnostic only: IRQ nesting is allowed inside the target, never
        ; reenter the self-modifying trampoline while it patches its JSR.
        cli
        jsr KSEG_CALL
        .word SERI_POLL
        sei
        sta RES+13              ; 0 bytes, as alone
        lda $C0AA
        sta RES+14
        lda $C011
        and #$80
        sta RES+15              ; bank 1, as before
        tsx
        stx RES+16
        lda IRQS
        sta RES+17
        lda INSIDE
        sta RES+18
        lda BAD
        sta RES+19
        .export halt
halt:   jmp halt

serial: lda #1
        sta NET_ON
        sta SER_PRESENT
        sta SER_HELD
        lda #$A8
        sta SER_BASELO
        lda #$1E                ; 9600
        sta SER_CTL
        stz SER_FREEAT          ; idle mode
        stz SER_WAIT
        stz SER_BYTES
        stz SER_WRP
        stz SER_RDP
        rts

        .export irq
irq:    pha
        phx
        phy
        inc IRQS
        lda P_TMP               ; as TTY_TICK does
        pha
        lda P_TMP2
        pha
        tsx                     ; the stack is near its top here: no wrap
        lda $0108,x             ; the interrupted address, high byte
        cmp #$D0
        bcc @out
        cmp #$D4
        bcs @out
        lda $C011
        sta BANKAT
        bpl @out                ; bank 1 at $D0xx would not be LSEG2
        inc INSIDE
        jsr KSEG_CALL           ; the tick's own window, nested
        .word SER_WINDOW
        lda $C011
        bmi :+
        inc BAD                 ; came from bank 2, must stay
:       bit BANK1               ; and from the other bank
        bit BANK1
        lda #1
        sta OFT_TYPE+3
        lda #2
        sta OFT_PIPE+3
        stz PIPE_WREFS+2
        lda #1
        sta PL_FD
        ldx #3
        clc
        jsr KSEG_CALL
        .word PIPE_POLL
        bcs :+
        inc BAD
:       lda $C011
        bpl :+
        inc BAD                 ; came from bank 1, must go back to it
:       bit BANK2               ; what the kernel's exit does: the bank it found
        bit BANK2
@out:   pla
        sta P_TMP2
        pla
        sta P_TMP
        ply
        plx
        pla
        rti
'''

with tempfile.TemporaryDirectory() as t:
    def path(n):
        return os.path.join(t, n)
    src = ['%s = $%04X' % kv for kv in sym.items()] + ['BANK1 = $%04X' % BANK1, 'BANK2 = $%04X' % BANK2]
    open(path('h.s'), 'w').write('\n'.join(src) + '\n' + HARNESS)
    open(path('h.cfg'), 'w').write('MEMORY { M: start=$0300, size=$400, file=%O; }\n'
                                   'SEGMENTS { CODE: load=M, type=rw; }\n')
    subprocess.run([os.path.join(TC, 'ca65'), '-o', path('h.o'), path('h.s')], check=True)
    subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o', path('h.bin'), '-Ln', path('h.lbl'),
                    path('h.o')], check=True)
    labels = dict((m[2], int(m[1], 16)) for m in re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
    open(path('vec'), 'wb').write(labels['irq'].to_bytes(2, 'little'))
    open(path('acia'), 'wb').write(bytes([ord('x'), 0x10]))

    # Distinct values expose scribbles outside the trampoline scratch.
    zp = bytes(range(0xd0, 0x100))
    open(path('zp'), 'wb').write(zp)

    def run(irq_at=None, trace=False):
        args = [emu, '--lc-ram', '--load', 'main:0x2000:' + KERNEL,
                '--load', 'main:0x1300:' + os.path.join(build, 'MAUXPLAY_LSEG'),
                '--load', 'lcb2:0xD000:' + os.path.join(build, 'MAUXPLAY_LSEG2'),
                '--load', 'lcb2:0xD400:' + os.path.join(build, 'MAUXPLAY_KSEG'),
                '--load', 'main:0xd0:' + path('zp'), '--dump', 'main:0xd0:48',
                '--load', 'main:0x0300:' + path('h.bin'), '--load', 'main:0xC0A8:' + path('acia'),
                '--load', 'lchi:0xFFFE:' + path('vec'), '--pc', '0x0300',
                '--halt-pc', '0x%04X' % labels['halt'], '--max-cycles', '4000000', '--dump', 'main:0x0800:20']
        if irq_at is not None:
            args += ['--irq-at', str(irq_at)]
        if trace:
            args.append('--trace')
        r = subprocess.run(args, capture_output=True, text=True, timeout=60)
        m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
        cycles = re.search(r'HALT=HALT_PC cycles=(\d+)', r.stdout)
        if not m or not cycles:
            sys.exit('check-direct-lseg2: a2emu65 did not halt:\n' + r.stdout[-600:] + r.stderr[-300:])
        dumped = re.search(r'(?m)^main:\$00D0:((?: [0-9A-F]{2})+)', r.stdout)
        if not dumped:
            sys.exit('missing kernel ZP dump')
        actual = bytes.fromhex(dumped[1])
        if actual[:6] + actual[8:] != zp[:6] + zp[8:]:
            sys.exit('kernel ZP changed outside P_TMP/P_TMP2: ' + actual.hex())
        if trace:
            # From the first TXS (SP=$FF), excluding the emulator's start state.
            body = r.stdout.split('txs ', 1)[1].split('\n', 1)[1]
            low = min(int(x, 16) for x in re.findall(r'SP=([0-9A-F]{2})', body))
            print('  nested IRQ sample: lowest S=$%02X (%d bytes used)' % (low, 255-low))
            if low < 0x80:
                sys.exit('kernel hardware stack crossed $0180')
        return bytes.fromhex(m[1]) + actual[6:8], int(cycles[1])

    alone, total = run()
    checks = bad = 0

    def check(ok, what):
        global checks, bad
        checks += 1
        if not ok:
            bad += 1
            print('  BAD ' + what)

    check(alone[0:4] == bytes([1, 0x02, 0x00, 0xFF]), 'from bank 1: ready and hung up, bank and stack back (%s)' % alone[0:4].hex())
    check(alone[4:6] == bytes([0, 0x80]), 'from bank 2: not writable, bank 2 kept (%s)' % alone[4:6].hex())
    check(alone[6] == 0 and alone[7] & 0x80 and alone[8] == 0x01 and alone[9] == 0,
          'an empty window: no bytes, waiter noted, RTS high, bank 1 (%s)' % alone[6:10].hex())
    check(alone[10] >= 48 and alone[11] == ord('x') and alone[12] == 0x01,
          'a window with data: capped, kept, RTS high (%s)' % alone[10:13].hex())
    good = bytes([0, 0x01, 0x00, 0xFF])
    check(alone[13:17] == good and alone[17] == 0, 'the window for the interrupt test, alone (%s)' % alone[13:18].hex())

    # the last window is the end of the run: sweep the interrupt over its whole length
    taken = inside = 0
    step = 37
    for at in range(total - 7400, total - 40, step):
        got, _ = run(at)
        taken += got[17] > 0
        inside += got[18] > 0
        if got[18] and inside == 1:
            run(at, trace=True)
        if got[13:17] != good or got[19] or got[20:] != alone[20:]:
            check(False, 'interrupt at cycle %d (in LSEG2 %d): %s, nested bad %d' % (at, got[18], got[13:17].hex(), got[19]))
    check(inside >= 100, 'interrupts delivered inside LSEG2: %d of %d' % (inside, taken))
    print('  %d interrupts taken, %d of them in LSEG2 with a nested KSEG_CALL from both banks' % (taken, inside))

print('check-direct-lseg2: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
sys.exit(1 if bad else 0)
