#!/usr/bin/env python3
"""A2-1807: a2emu65 IRQ-injection regression for the BankCopy re-entrancy fix.

Runs the REAL built tick hook (tty.s TTY_TICK, from the built MAUXPLAY.SYSTEM
flat image at $2000) in a2emu65 with TTY_POLL replaced by an injected stub
that behaves like a tick-context BankCopy: it scribbles $EE over the whole
BankCopy parameter block (K_BC_SRCKIND..K_BC_ZPAGE, which holds the saved
80STORE K_BC_SAVE80 and DSTBANK/DSTADDR) and the K_CPY_* window cells
($F7-$FC), writes $EE into aux bank 0 $0400 (the 80-column aux text page the
A2-1794 card clobbered), and counts its own entries.  SER_TICK/SLP_TICK are
stubbed to rts.  The block and K_CPY_* start as sentinels.

Scenarios (fixed kernel = has K_BC_BUSY):
  A  K_BC_BUSY=1 (a process-context BankCopy in flight): the poll must NOT
     run -- stub count 0, block + K_CPY_* + aux0 $0400 unchanged.
  B  K_BC_BUSY=0 (caller between its K_BC_* setup and jsr BankCopy): the poll
     runs (count 1) and TTY_TICK restores the block and K_CPY_* to the
     sentinels.
On an UNPATCHED kernel (no K_BC_BUSY) the test runs B only and reports the
clobber it finds (expected: block left $EE) -- --expect-hazard makes that
the passing outcome.

usage: test-irq-bankcopy-emu.py [--root DIR] [--expect-hazard]
Exit 0 when the expectations hold, 1 otherwise, 2 missing build / a2emu65.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ZP_CPY = 0xF7          # K_CPY_PROC..K_CPY_ERR = $F7..$FC (inc/entry.frame.equ)
DRIVER = 0x0300
MARK = 0x03F0          # stub entry counter


def symbols(listing):
    sym = {}
    for line in open(listing, errors='replace'):
        m = re.match(r'^\s+([A-Za-z_][A-Za-z0-9_]*)\s+=\s+\$([0-9A-Fa-f]{4})\s*$', line)
        if m:
            sym.setdefault(m.group(1), int(m.group(2), 16))
    return sym


def run(emu, image, sym, busy, tmp, tag):
    bc0, bcn = sym['K_BC_SRCKIND'], sym['K_BC_ZPAGE'] - sym['K_BC_SRCKIND'] + 1
    # stub at TTY_POLL: inc MARK; lda #$EE; ldx #bcn-1; sta bc0,x; dex; bpl;
    #                   ldx #5; sta $F7,x; dex; bpl; then aux bank0 $0400:
    #                   sta $C005 (RAMWRT aux) ; lda #0 ; sta $C073 (bank 0);
    #                   lda #$EE ; sta $0400 ; sta $C004 (RAMWRT main) ; rts
    st = [0xEE, MARK & 255, MARK >> 8,
          0xA9, 0xEE, 0xA2, bcn - 1,
          0x9D, bc0 & 255, bc0 >> 8, 0xCA, 0x10, 0xFA,
          0xA2, 0x05, 0x95, ZP_CPY, 0xCA, 0x10, 0xFB,
          0x8D, 0x05, 0xC0, 0xA9, 0x00, 0x8D, 0x73, 0xC0,
          0xA9, 0xEE, 0x8D, 0x00, 0x04, 0x8D, 0x04, 0xC0, 0x60]
    drv = []
    # sentinels: block = $11+i, K_CPY = $21+i, busy flag, MARK=0
    for i in range(bcn):
        drv += [0xA9, (0x11 + i) & 255, 0x8D, (bc0 + i) & 255, (bc0 + i) >> 8]
    for i in range(6):
        drv += [0xA9, 0x21 + i, 0x85, ZP_CPY + i]
    if 'K_BC_BUSY' in sym:
        drv += [0xA9, busy, 0x8D, sym['K_BC_BUSY'] & 255, sym['K_BC_BUSY'] >> 8]
    drv += [0x9C, MARK & 255, MARK >> 8]                       # stz MARK
    drv += [0x78]                                              # sei (ISR context)
    drv += [0x20, sym['TTY_TICK'] & 255, sym['TTY_TICK'] >> 8]
    halt = DRIVER + len(drv)
    drv += [0x4C, halt & 255, halt >> 8]

    def blob(name, data):
        p = os.path.join(tmp, '%s-%s' % (tag, name))
        open(p, 'wb').write(bytes(data))
        return p
    args = [emu, '--load', 'main:0x2000:%s' % image,
            '--load', 'main:0x%04X:%s' % (DRIVER, blob('drv', drv)),
            '--load', 'main:0x%04X:%s' % (sym['TTY_POLL'], blob('stub', st)),
            '--load', 'aux0:0x0400:%s' % blob('aux', [0xA0] * 16)]
    for n in ('SER_TICK', 'SLP_TICK'):
        args += ['--load', 'main:0x%04X:%s' % (sym[n], blob(n, [0x60]))]
    args += ['--dump', 'main:0x%04X:%d' % (bc0, bcn), '--dump', 'main:0x%04X:6' % ZP_CPY,
             '--dump', 'main:0x%04X:1' % MARK, '--dump', 'aux0:0x0400:1',
             '--pc', '0x%04X' % DRIVER, '--halt-pc', '0x%04X' % halt, '--max-cycles', '400000']
    out = subprocess.run(args, capture_output=True, text=True).stdout
    mh = re.search(r'(?m)^HALT=HALT_PC\b', out)
    if not mh:
        raise SystemExit('a2emu65 did not reach the halt (%s):\n%s' % (tag, out[-800:]))
    tail = out[mh.start():]
    rows = []
    for line in tail.split('\n'):
        m = re.match(r'(?:[a-z0-9]+:)?\$?([0-9A-Fa-f]{4}):((?: +[0-9A-Fa-f]{2})+)', line.strip())
        if m:
            rows.append(bytes.fromhex(m.group(2)))
    blk, cpy, mark, aux = rows[0][:bcn], rows[1][:6], rows[2][0], rows[3][0]
    return {'block_ok': list(blk) == [(0x11 + i) & 255 for i in range(bcn)],
            'cpy_ok': list(cpy) == [0x21 + i for i in range(6)],
            'calls': mark, 'aux0400': aux, 'bcn': bcn}


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    ap.add_argument('--expect-hazard', action='store_true')
    a = ap.parse_args(argv)
    b = os.path.join(a.root, 'build', 'direct', 'maux', 'build')
    image, listing = os.path.join(b, 'MAUXPLAY.SYSTEM'), os.path.join(b, 'MAUXPLAY.SYSTEM_Output.txt')
    emu = shutil.which('a2emu65')
    if not (emu and os.path.isfile(image) and os.path.isfile(listing)):
        print('test-irq-bankcopy-emu: SKIP-FAIL (needs a2emu65 and a built direct image)')
        return 2
    sym = symbols(listing)
    fails = []
    with tempfile.TemporaryDirectory(prefix='a2-irqbc-emu-', dir=os.environ.get('TMPDIR')) as tmp:
        if 'K_BC_BUSY' in sym:
            A = run(emu, image, sym, 1, tmp, 'A')
            print('  A busy=1: poll calls %d, block %s, K_CPY %s, aux0 $0400=$%02X'
                  % (A['calls'], 'intact' if A['block_ok'] else 'CLOBBERED',
                     'intact' if A['cpy_ok'] else 'CLOBBERED', A['aux0400']))
            if A['calls'] != 0 or not A['block_ok'] or not A['cpy_ok'] or A['aux0400'] != 0xA0:
                fails.append('A: the tick polled (or clobbered state) during an in-flight BankCopy')
        B = run(emu, image, sym, 0, tmp, 'B')
        print('  B busy=0: poll calls %d, block %s, K_CPY %s (%d-byte block)'
              % (B['calls'], 'restored' if B['block_ok'] else 'CLOBBERED',
                 'restored' if B['cpy_ok'] else 'CLOBBERED', B['bcn']))
        hazard = B['calls'] == 1 and not (B['block_ok'] and B['cpy_ok'])
        if a.expect_hazard:
            if not hazard:
                fails.append('expected the unpatched kernel to leave the BankCopy block clobbered')
        else:
            if 'K_BC_BUSY' not in sym:
                fails.append('kernel has no K_BC_BUSY (unpatched?)')
            if B['calls'] != 1 or hazard:
                fails.append('B: the poll did not run, or TTY_TICK did not restore K_BC_*/K_CPY_*')
    for f in fails:
        print('  FAIL ' + f)
    print('test-irq-bankcopy-emu: %s%s' % ('PASS' if not fails else 'FAIL',
                                          ' (hazard demonstrated on the unpatched kernel)'
                                          if a.expect_hazard and not fails else ''))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
