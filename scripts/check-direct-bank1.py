#!/usr/bin/env python3
"""A2-1085: the Apple LC bank 1 island in a2emu65, with injected interrupts.

usage: check-direct-bank1.py KERNEL LISTING TOOLCHAIN_BIN

KERNEL is MAUXPLAY.SYSTEM; the _KSEG, _LSEG, _LSEG2 siblings, the bank 1
island (build/direct/obj/bank1.bin) and COPYIN_LC (build/direct/obj/
copyin.page, which holds FD_COL_READ) are loaded with it. The fixture:
  * calls b1_fdstat through B1_CALL from bank 1 and from bank 2: the result,
    the bank restore and the stack all come back;
  * calls b1_dup2 with newfd=8: the island's ERR_INVAL path;
  * calls b1_dup2_set with a device object: the fd column write;
  * then a last b1_fdstat with interrupts on. The interrupt comes from the
    command line; the handler does what the tick does -- saves P_TMP/P_TMP2,
    calls the island again (and once from bank 2, restoring bank 1 after) --
    and the interrupted call ends as if alone.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

KERNEL, LISTING, TC = sys.argv[1:4]
NAMES = ['B1_CALL', 'B1_FDSTAT', 'B1_DUP2', 'B1_DUP2_SET',
         'K_CURBANK', 'K_CURPID', 'K_PARMLO', 'K_PARMHI', 'K_RESULT',
         'K_RESULT_ERR', 'P_TMP', 'P_TMP2', 'P_FD', 'P_OBJ', 'K_CLSERR',
         'OFT_TYPE', 'CPILC_SRC', 'CPILC_SRC_END', 'P_COUNT', 'P_PID',
         'K_CPY_PROC', 'K_CPY_MAIN', 'K_CPY_LEN', 'K_CPY_ERR']

emu = shutil.which('a2emu65')
if not emu:
    sys.exit('check-direct-bank1: a2emu65 required for the bank 1 gate')
text = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    m = re.search(r'^\s*' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-bank1: %s not in the listing' % n)
    sym[n] = int(m[1], 16)
assert 0xD000 <= sym['B1_DUP2_SET'] < sym['B1_DUP2'] < sym['B1_FDSTAT'] < 0xD100

build = os.path.dirname(KERNEL)
OBJ = os.path.join(os.path.dirname(os.path.dirname(build)), 'obj')
BANK2, BANK1 = 0xC083, 0xC08B           # hardware bank 2 / bank 1 (reads)
HARNESS = r'''
.setcpu "65C02"
RES    = $0800
IRQS   = $0840
PAGE1_STAGE = $0500
INSIDE = $0841
BAD    = $0842
BANKAT = $0843
PARMS  = $0400                  ; aux bank 0: fd, newfd = 1, 8
start:  sei
        cld
        stz $C008               ; ALTZP off (the boot does this)
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        ldx #$FF
        txs
        ; a2emu65 plants sentinels at $0101/$0102 after --load, so install
        ; the page-1 COPYIN trampoline (staged at $0500) at run time.
        ldx #0
@cp1:   lda PAGE1_STAGE,x
        sta $0100,x
        inx
        cpx #PAGE1_LEN
        bne @cp1
        stz IRQS
        stz INSIDE
        stz BAD
        stz K_CURBANK
        stz K_CURPID
        lda #<PARMS
        sta K_PARMLO
        lda #>PARMS
        sta K_PARMHI
        lda #3
        sta OFT_TYPE+2          ; fd 1 -> OFT 2, type 3

; 1: fdstat from bank 1
        bit BANK1
        bit BANK1
        jsr B1_CALL
        .word B1_FDSTAT
        lda K_RESULT
        sta RES+0
        lda K_RESULT_ERR
        sta RES+1
        lda $C011
        and #$80
        sta RES+2               ; 0: bank 1 back

; 2: fdstat from bank 2
        bit BANK2
        bit BANK2
        jsr B1_CALL
        .word B1_FDSTAT
        lda K_RESULT
        sta RES+3
        lda $C011
        and #$80
        sta RES+4               ; $80: bank 2 restored

; 3: dup2 with newfd=8 -> the island's ERR_INVAL path
        bit BANK1
        bit BANK1
        jsr B1_CALL
        .word B1_DUP2
        lda K_RESULT
        sta RES+5
        lda K_RESULT_ERR
        sta RES+6
        lda $C011
        and #$80
        sta RES+7

; 4: dup2_set a device object into fd 0 (the column write)
        stz P_FD
        lda #$80
        sta P_OBJ
        jsr B1_CALL
        .word B1_DUP2_SET

; 5: the interrupt window: fdstat with interrupts on
        bit BANK1
        bit BANK1
        stz P_TMP
        stz P_TMP2
        cli
        jsr B1_CALL
        .word B1_FDSTAT
        sei
        lda K_RESULT
        sta RES+8
        lda $C011
        and #$80
        sta RES+9
        tsx
        stx RES+10
        lda IRQS
        sta RES+11
        lda INSIDE
        sta RES+12
        lda BAD
        sta RES+13
        .export halt
halt:   jmp halt

        .segment "IRQ"
        .export irq
; The handler lives in the Language Card common ($E100): RAMRD/RAMWRT/ALTZP
; do not govern instruction fetches there, so it can run whatever mapping the
; interrupted code had. It saves that mapping, sets main/main, works, and
; restores it -- what the direct IRQ path's K_MAIN_IRQ_SHIM does.
irq:    pha
        phx
        phy
        lda #$00
        bit $C013               ; N: RAMRD was aux
        bpl :+
        lda #$80
:       pha
        lda #$00
        bit $C015               ; N: RAMWRT was aux
        bpl :+
        lda #$80
:       pha
        sta $C002               ; RAMRD main
        sta $C004               ; RAMWRT main
        inc IRQS
        lda $C011
        sta BANKAT
        ; The nested call shares the kernel's copy scratch with the
        ; interrupted call (the K_CPY_* cells are non-reentrant), so the
        ; handler saves them the way a real ISR would have to.
        lda P_TMP
        pha
        lda P_TMP2
        pha
        lda P_COUNT
        pha
        lda P_PID
        pha
        lda P_FD
        pha
        lda P_OBJ
        pha
        lda K_CPY_PROC
        pha
        lda K_CPY_MAIN
        pha
        lda K_CPY_LEN
        pha
        lda K_CPY_ERR
        pha
        tsx
        lda $0112,x             ; the interrupted address, high byte
        cmp #$D0
        bcc @restore
        cmp #$D1
        bcs @restore
        inc INSIDE
        lda BANKAT
        bpl :+
        inc BAD                 ; interrupted in the island from bank 2
        bra @restore
:       jsr B1_CALL             ; nested, from bank 1
        .word B1_FDSTAT
        lda $C011
        bmi @bad
        bit BANK2
        bit BANK2
        jsr B1_CALL             ; nested, from bank 2
        .word B1_FDSTAT
        lda $C011
        bpl @bad
        bit BANK1               ; the island resumes in bank 1
        bit BANK1
        bra @restore
@bad:   inc BAD
        bit BANK1
        bit BANK1
@restore:
        pla
        sta K_CPY_ERR
        pla
        sta K_CPY_LEN
        pla
        sta K_CPY_MAIN
        pla
        sta K_CPY_PROC
        pla
        sta P_OBJ
        pla
        sta P_FD
        pla
        sta P_PID
        pla
        sta P_COUNT
        pla
        sta P_TMP2
        pla
        sta P_TMP
        pla                     ; the saved RAMWRT flag
        bpl :+
        sta $C005               ; RAMWRT aux again
:       pla                     ; the saved RAMRD flag
        bpl :+
        sta $C003               ; RAMRD aux again
:       ply
        plx
        pla
        rti

'''


def build_harness(tmp, bank1, copyin, page1):
    def path(n):
        return os.path.join(tmp, n)
    open(path('bank1'), 'wb').write(bank1)
    open(path('copyin'), 'wb').write(copyin)
    open(path('page1'), 'wb').write(page1)
    src = ['%s = $%04X' % kv for kv in sym.items()] + \
        ['BANK1 = $%04X' % BANK1, 'BANK2 = $%04X' % BANK2,
         'PAGE1_LEN = %d' % len(page1)]
    open(path('h.s'), 'w').write('\n'.join(src) + '\n' + HARNESS)
    open(path('h.cfg'), 'w').write(
        'MEMORY { M: start=$0300, size=$400, file="%O.code";\n'
        '         IRQ: start=$E100, size=$100, file="%O.irq"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n')
    subprocess.run([os.path.join(TC, 'ca65'), '-o', path('h.o'), path('h.s')], check=True)
    subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o', path('h.bin'),
                    '-Ln', path('h.lbl'), path('h.o')], check=True)
    labels = dict((m[2], int(m[1], 16)) for m in
                  re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
    open(path('vec'), 'wb').write(labels['irq'].to_bytes(2, 'little'))
    open(path('parms'), 'wb').write(bytes([1, 8]))          # aux bank 0
    open(path('fdcols'), 'wb').write(bytes([0] * 0x40 + [2]))  # fd 1 -> OFT 2
    open(path('zp'), 'wb').write(bytes(range(0xd0, 0x100)))
    return path, labels


def main():
    bank1 = open(os.path.join(OBJ, 'bank1.bin'), 'rb').read()
    copyin = open(os.path.join(OBJ, 'copyin.page'), 'rb').read()
    kernel = open(KERNEL, 'rb').read()
    # The kernel's page-1 COPYIN trampoline (entry2.s CPILC_SRC), which a
    # real boot installs at $0100: the fixture has no boot, so copy it in.
    page1 = kernel[sym['CPILC_SRC'] - 0x2000:sym['CPILC_SRC_END'] - 0x2000]
    with tempfile.TemporaryDirectory() as tmp:
        path, labels = build_harness(tmp, bank1, copyin, page1)

        def run(irq_at=None, trace=False):
            args = [emu, '--lc-ram',
                    '--load', 'main:0x2000:' + KERNEL,
                    '--load', 'main:0x1300:' + os.path.join(build, 'MAUXPLAY_LSEG'),
                    '--load', 'lcb2:0xD000:' + os.path.join(build, 'MAUXPLAY_LSEG2'),
                    '--load', 'lcb2:0xD400:' + os.path.join(build, 'MAUXPLAY_KSEG'),
                    '--load', 'lcb1:0xD000:' + path('bank1'),
                    '--load', 'lchi:0xE000:' + path('copyin'),
                    '--load', 'main:0x0500:' + path('page1'),
                    '--load', 'main:0x0300:' + path('h.bin.code'),
                    '--load', 'lchi:0xE100:' + path('h.bin.irq'),
                    '--load', 'main:0xd0:' + path('zp'), '--dump', 'main:0xd0:48',
                    '--load', 'aux0:0x0400:' + path('parms'),
                    '--load', 'aux0:0xB400:' + path('fdcols'),
                    '--load', 'lchi:0xFFFE:' + path('vec'),
                    '--pc', '0x0300', '--halt-pc', '0x%04X' % labels['halt'],
                    '--max-cycles', '2000000',
                    '--dump', 'main:0x0800:20', '--dump', 'aux0:0xB400:8']
            if irq_at is not None:
                args += ['--irq-at', str(irq_at)]
            if trace:
                args.append('--trace')
            r = subprocess.run(args, capture_output=True, text=True, timeout=120)
            m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
            a = re.search(r'(?m)^aux0:\$B400:((?: [0-9A-F]{2})+)', r.stdout)
            cycles = re.search(r'HALT=HALT_PC cycles=(\d+)', r.stdout)
            if not m or not a or not cycles:
                sys.exit('check-direct-bank1: a2emu65 did not halt:\n' +
                         r.stdout[-800:] + r.stderr[-300:])
            dumped = re.search(r'(?m)^main:\$00D0:((?: [0-9A-F]{2})+)', r.stdout)
            zp = bytes.fromhex(dumped[1]) if dumped else b''
            return (bytes.fromhex(m[1]), bytes.fromhex(a[1]), zp,
                    int(cycles[1]))

        res, col, zp, total = run()
        checks = bad = 0

        def check(ok, what):
            nonlocal checks, bad
            checks += 1
            if not ok:
                bad += 1
                print('  BAD ' + what)

        check(res[0] == 3 and res[1] == 0, 'fdstat from bank 1: OFT type 3 (%s)' % res[0:2].hex())
        check(res[2] == 0, 'fdstat from bank 1 restores bank 1 (%02X)' % res[2])
        check(res[3] == 3, 'fdstat from bank 2: OFT type 3 (%s)' % res[3:4].hex())
        check(res[4] == 0x80, 'fdstat from bank 2 restores bank 2 (%02X)' % res[4])
        check(res[5] == 0xE1 and res[6] == 1, 'dup2 newfd=8: ERR_INVAL (%s)' % res[5:7].hex())
        check(res[7] == 0, 'dup2 restores bank 1 (%02X)' % res[7])
        check(col[0] == 0x80, 'dup2_set wrote the device byte into fd 0 (%02X)' % col[0])
        check(res[8] == 3 and res[9] == 0 and res[10] == 0xFF,
              'the interrupt window, alone: type, bank, stack (%s)' % res[8:11].hex())
        check(res[11] == 0, 'no interrupts without --irq-at (%d)' % res[11])

        good = res[8:11]
        taken = inside = 0
        step = 3
        for at in range(total - 900, total - 10, step):
            got, _, got_zp, _ = run(at)
            taken += got[11] > 0
            inside += got[12] > 0
            if got[12] and inside == 1:
                run(at, trace=True)
            if got[12] and (got[8:11] != good or got[13] or got[11] != 1
                            or got_zp != zp):
                check(False, 'interrupt at cycle %d (in island %d): %s bad %d zp %s' %
                      (at, got[12], got[8:11].hex(), got[13],
                       'differs' if got_zp != zp else 'ok'))
        check(inside >= 10, 'interrupts delivered inside the island: %d of %d' %
              (inside, taken))
        print('  %d interrupts taken, %d of them in the bank 1 island with a '
              'nested B1_CALL from both banks' % (taken, inside))

    print('check-direct-bank1: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
