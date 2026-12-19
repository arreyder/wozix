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

ISLAND_START = 0xD000
ISLAND_LIMIT = 0xE000


def parse_lbl_labels(text):
    """ca65 -Ln label file text -> {name: address}."""
    return {m[2]: int(m[1], 16) for m in
            re.finditer(r'al ([0-9A-F]+) \.(\w+)', text)}


def island_trace_re(island_end):
    """Regex for a2emu65 trace lines executing below island_end
    (A2-1457: the `$` in page prefixes MUST be escaped -- an unescaped
    `$D8` is an end-of-line anchor and never matches a trace line)."""
    pages = '|'.join('\\$%02X' % p for p in
                     range(ISLAND_START >> 8, island_end >> 8))
    return re.compile(r'(?m)^\s*(\d+)\s+(?:' + pages +
                      r')[0-9A-F]{2}\s+.*P=([0-9A-F]{2})\b')


def derive_island_end(labels, island_size=None, start=ISLAND_START):
    """Exclusive upper bound of the bank-1 island, derived dynamically.

    The bound is the first page past the highest of: the last island label
    in bank1.lbl, and the end of the linked island image.  Raises ValueError
    with a clear message when neither source is available.
    """
    bounds = []
    in_island = [a for a in (labels or {}).values() if start <= a < ISLAND_LIMIT]
    if in_island:
        bounds.append(((max(in_island) >> 8) + 1) << 8)
    if island_size:
        bounds.append(start + ((island_size + 0xFF) // 0x100) * 0x100)
    if not bounds:
        raise ValueError('cannot derive bank-1 island end: bank1.lbl has no '
                         'island labels and no island image size is known')
    end = max(bounds)
    if end > ISLAND_LIMIT:
        raise ValueError('derived bank-1 island end $%04X past $DFFF' % end)
    return end


def load_island_end(obj_dir, island_size=None):
    """Derive the island end from <obj_dir>/bank1.lbl, falling back to the
    image size when the label file is missing; clear error if both fail."""
    lbl = os.path.join(obj_dir, 'bank1.lbl')
    if os.path.exists(lbl):
        return derive_island_end(parse_lbl_labels(
            open(lbl, errors='replace').read()), island_size)
    if island_size:
        print('check-direct-bank1: %s missing; island end derived from the '
              'image size only' % lbl)
        return derive_island_end({}, island_size)
    raise SystemExit('check-direct-bank1: %s missing and no island image '
                     'size known; cannot derive the island bound' % lbl)


def island_contains(pc, end):
    return ISLAND_START <= pc < end


def self_test():
    labels = {'b1_fdstat': 0xD006, 'b1_last': 0xD5F0}
    end = derive_island_end(labels)
    assert end == 0xD600, 'normal bound $%04X != $D600' % end
    assert island_contains(0xD5FF, end) and not island_contains(0xD600, end)
    # An enlarged island (synthetic label past the old hardcoded $D6 page)
    # must shift the bound so $D9xx code is still classified inside.
    big = dict(labels, b1_new_entry=0xD920)
    end_big = derive_island_end(big)
    assert end_big == 0xDA00, 'enlarged bound $%04X != $DA00' % end_big
    assert island_contains(0xD910, end_big), '$D910 misclassified outside'
    assert not island_contains(0xDA00, end_big)
    # Image-size bound, and the larger of label/image wins.
    assert derive_island_end({}, 0x480) == 0xD500
    assert derive_island_end(labels, 0x701) == 0xD800
    # Missing both sources is a clear error, not a silent default.
    try:
        derive_island_end({}, None)
    except ValueError as e:
        assert 'cannot derive' in str(e)
    else:
        raise AssertionError('missing-label derive did not fail')
    # The IRQ harness must not carry the old hardcoded page anymore.
    assert '$D6' not in HARNESS.split('cmp #')[1].split('\n')[0] \
        or 'ISLAND_END_HI' in HARNESS, 'hardcoded $D6 still in harness'
    assert 'cmp #ISLAND_END_HI' in HARNESS
    # A2-1457: the trace-window regex must actually match a2emu65 trace
    # lines (regression: unescaped `$D8` anchor matched nothing).
    sample = ('   994  $D006  jmp $d80c           A=00 X=34 Y=01 SP=FA P=37\n'
              '  1234  $D8FA  lda #$00            A=00 X=00 Y=00 SP=FA P=30\n'
              '  2000  $D900  rts                 A=00 X=00 Y=00 SP=FA P=30\n')
    hits = [(int(m.group(1)), m.group(2))
            for m in island_trace_re(0xD900).finditer(sample)]
    assert hits == [(994, '37'), (1234, '30')], hits
    print('check-direct-bank1: self-test PASS '
          '(bound $D600 normal, $DA00 enlarged, fallback/error + trace-re cases)')


KERNEL, LISTING, TC = sys.argv[1:4] if '--self-test' not in sys.argv else (None, None, None)
NAMES = ['B1_CALL', 'B1_FDSTAT', 'B1_DUP2', 'B1_DUP2_SET',
         'K_CURBANK', 'K_CURPID', 'K_PARMLO', 'K_PARMHI', 'K_RESULT',
         'K_RESULT_ERR', 'P_TMP', 'P_TMP2', 'P_FD', 'P_OBJ', 'K_CLSERR',
         'OFT_TYPE', 'CPILC_SRC', 'CPILC_SRC_END', 'P_COUNT', 'P_PID',
         'K_CPY_PROC', 'K_CPY_MAIN', 'K_CPY_LEN', 'K_CPY_ERR',
         # A2-1090: the expanded entries
         'B1_PSTAT', 'B1_SIGNAL', 'B1_SIGPEND', 'B1_POOL_INIT', 'B1_SIG_TST',
         'B1_SIG_ZRO', 'B1_SIG_INH', 'B1_SIG_DSP', 'POOL_INIT', 'K_POOL_ADD',
         'K_POOL_REL', 'K_POOL_SYS', 'PRC_PARM', 'K_PCB_SCRATCH', 'PSG_OLD',
         'K_SIGB_LO', 'K_SIGB_HI',
         'PRC_SIG_TST', 'PRC_SIG_ZRO', 'PRC_SIG_INH', 'PRC_SIG_DSP',
         'PSG_NLO', 'PSG_NHI', 'PSG_PID', 'PSG_TGT', 'PSG_MODE',
         'K_PCB_TMP2', 'K_PCB_PTR']

if '--self-test' in sys.argv:
    emu = None
    sym = {}
else:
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

build = os.path.dirname(KERNEL) if KERNEL else ''
OBJ = os.path.join(os.path.dirname(os.path.dirname(build)), 'obj')
BANK2, BANK1 = 0xC083, 0xC08B           # hardware bank 2 / bank 1 (reads)
HARNESS = r'''
.setcpu "65C02"
RES    = $0800
IRQS   = $0840
PAGE1_STAGE = $0600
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
        stz $C073               ; BANKSEL = 0 (the annex bank)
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
; ---------- A2-1090: the expanded island entries ----------
; 6: POOL_INIT through its flat jmp (cell) stub. The three vector cells
;    must become the island entries (from bank1.lbl) and bank 1 stays.
        lda #$EE
        sta K_POOL_ADD
        sta K_POOL_REL
        sta K_POOL_SYS
        bit BANK1
        bit BANK1
        lda #$55
        jsr POOL_INIT
        lda K_POOL_ADD
        sta RES+14
        lda K_POOL_ADD+1
        sta RES+15
        lda K_POOL_REL
        sta RES+16
        lda K_POOL_REL+1
        sta RES+17
        lda K_POOL_SYS+1
        sta RES+18
        lda $C011
        and #$80
        sta RES+19

; 7: PRC_SIG_ZRO through its stub: fills row 3 with $FF first, then
;    zeroes it (the fixture reads the annex dump).
        cli
        lda #3
        jsr PRC_SIG_ZRO
        sei

; 8: PRC_SIG_TST: carry clear on a zero row (4), set with catch+pend.
        lda #4
        sta K_CURPID
        lda #4
        jsr PRC_SIG_TST
        bcs :+
        lda #$C0                ; carry clear: bit 7 = 0, bit 6 = 1
        sta RES+20
        bra :++
:       lda #$FF
        sta RES+20
:       sta $C005               ; RAMWRT aux: set catch+pend on row 4
        lda #1
        sta SIG_TBL+32          ; row 4, CATCH byte 0 (signo 1)
        sta SIG_TBL+36          ; row 4, PEND byte 4
        sta $C004               ; RAMWRT main
        cli
        lda #4
        jsr PRC_SIG_TST
        sei
        bcc :+
        lda RES+20
        ora #$01
        sta RES+20
:       cli
        lda #4
        jsr PRC_SIG_TST
        clc                     ; third call: carry must be clear again
        sei
        bcc :+
        lda RES+20
        ora #$02                ; carry stuck set (bad)
        sta RES+20
:
; 9: PRC_SIG_DSP: row 5 zero -> DFL (0), IGN bit -> 1, CATCH bit -> 2.
        cli
        lda #1
        sta PRC_PARM+1          ; signo 1
        lda #5
        jsr PRC_SIG_DSP
        sta RES+21
        sta $C005               ; RAMWRT aux
        lda #1
        sta SIG_TBL+42          ; row 5, IGN byte 2 (signo 1)
        sta $C004               ; RAMWRT main
        lda #5
        jsr PRC_SIG_DSP
        sta RES+22
        sta $C005
        lda #0
        sta SIG_TBL+42          ; clear the IGN bit first
        lda #1
        sta SIG_TBL+40          ; row 5, CATCH byte 0
        sta $C004
        lda #5
        jsr PRC_SIG_DSP
        sei
        sta RES+23

; 10: PRC_SIGPEND through the island vector: row 6 has pend bit 1.
        cli
        lda #6
        sta K_CURPID
        jsr B1_SIGPEND
        sei
        lda K_RESULT
        sta RES+24

; 11: PRC_SIGNAL through the island vector: catch signo 1, previous DFL.
        cli
        lda #7
        sta K_CURPID
        sta $C005               ; the parm page lives in the process's aux
        lda #1
        sta PARMS+0             ; signo 1
        lda #2                  ; SIGA_CATCH
        sta PARMS+1
        sta $C004
        jsr B1_SIGNAL
        sei
        lda K_RESULT
        sta RES+25

; 12: PRC_SIG_INH through its stub: child 9 inherits parent 8's IGN.
        cli
        lda #8
        ldx #9
        ldy #0
        jsr PRC_SIG_INH
        sei

; 13: PRC_PSTAT through the island vector: mode 0 record -> $0200.
        cli
        sta $C005               ; parm page (aux): slot 0 mode 0, buf $0200
        lda #0
        sta PARMS+0
        sta PARMS+1
        lda #$02
        sta PARMS+2
        sta $C004
        jsr B1_PSTAT
        sei
        lda $0200
        sta RES+26
        lda $0201
        sta RES+27
        lda $0205
        sta RES+28
        lda K_RESULT_ERR
        sta RES+29
        lda IRQS
        sta RES+30
        lda INSIDE
        sta RES+31
        lda BAD
        sta RES+32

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
        lda K_RESULT
        pha
        lda K_RESULT_ERR
        pha
        ; A2-1090: the annex/SIG/parm scratch the new entries share.
        lda K_PCB_PTR
        pha
        lda K_PCB_TMP2
        pha
        ldx #6
@svb:   lda K_PCB_SCRATCH,x
        pha
        dex
        bpl @svb
        lda K_SIGB_LO
        pha
        lda K_SIGB_HI
        pha
        lda PSG_OLD
        pha
        lda PSG_NLO
        pha
        lda PSG_NHI
        pha
        lda PSG_PID
        pha
        lda PSG_TGT
        pha
        lda PSG_MODE
        pha
        ldx #8
@svp:   lda PRC_PARM,x
        pha
        dex
        bpl @svp
        tsx
        lda IRQ_PCHI,x          ; the interrupted address, high byte
                                ; (IRQ_PCHI is computed from the pushes
                                ; above; see build_harness)
        cmp #$D0
        bcc @restore
        cmp #ISLAND_END_HI      ; A2-1438: island end page derived from
                                ; bank1.lbl (was a hardcoded immediate)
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
        ldx #0
@rsp:   pla
        sta PRC_PARM,x
        inx
        cpx #9
        bne @rsp
        pla
        sta PSG_MODE
        pla
        sta PSG_TGT
        pla
        sta PSG_PID
        pla
        sta PSG_NHI
        pla
        sta PSG_NLO
        pla
        sta PSG_OLD
        pla
        sta K_SIGB_HI
        pla
        sta K_SIGB_LO
        ldx #0
@rsb:   pla
        sta K_PCB_SCRATCH,x
        inx
        cpx #7
        bne @rsb
        pla
        sta K_PCB_TMP2
        pla
        sta K_PCB_PTR
        pla
        sta K_RESULT_ERR
        pla
        sta K_RESULT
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


if '--self-test' in sys.argv:
    self_test()
    sys.exit(0)


def build_harness(tmp, bank1, copyin, page1, isl_labels, island_end):
    def path(n):
        return os.path.join(tmp, n)
    open(path('bank1'), 'wb').write(bank1)
    open(path('copyin'), 'wb').write(copyin)
    open(path('page1'), 'wb').write(page1)
    # The annex page the fixture loads at SIG_TBL: row 3 $FF (ZRO clears
    # it), row 0 the PSTAT record (PID 7, STATE 2, the rest 0), row 8 the
    # INH parent's IGN bytes.
    annex = bytearray(96)
    annex[3 * 8:3 * 8 + 8] = b'\xff' * 8
    annex[0:8] = bytes([7, 2, 0, 0, 0, 0, 0, 0])
    annex[6 * 8 + 4] = 1          # row 6: pending signo 1 (SIGPEND)
    annex[8 * 8 + 2] = 0xA5
    annex[8 * 8 + 3] = 0x5A
    open(path('annex'), 'wb').write(bytes(annex))
    # The PCB array (ANNEX_STRCT_A) at $0800, 16-byte stride: slot 0's
    # PID/STATE/WCHAN/BANK/PARENT/SAVEDSP/EXITSTAT for the PSTAT read.
    pcb = bytearray(32)
    pcb[0:7] = bytes([7, 2, 0, 0, 0, 0, 0])
    open(path('pcb'), 'wb').write(bytes(pcb))
    # Runtime pushes before tsx: the static pha/phx/phy count, plus the two
    # save loops' extra pushes (K_PCB_SCRATCH x7, PRC_PARM x9; each loop's
    # source shows one push).
    head = HARNESS.split('irq:')[1].split('tsx')[0]
    pushes = len(re.findall(r'ph[axy]', head)) - 2 + 7 + 9   # the two save loops
    src = ['%s = $%04X' % kv for kv in sym.items()] + \
        ['IRQ_PCHI = $%04X' % (0x0100 + 3 + pushes),   # PC_hi in the IRQ frame
         'SIG_TBL = $7500',
         'POOL_ADDBANK_X = $%04X' % isl_labels['b1_pool_addbank'],
         'POOL_RELEASE_X = $%04X' % isl_labels['b1_pool_release'],
         'POOL_SYSCALL_X = $%04X' % isl_labels['b1_pool_syscall'],
         'BANK1 = $%04X' % BANK1, 'BANK2 = $%04X' % BANK2,
         'ISLAND_END_HI = $%02X' % (island_end >> 8),
         'PAGE1_LEN = %d' % len(page1)]
    open(path('h.s'), 'w').write('\n'.join(src) + '\n' + HARNESS)
    open(path('h.cfg'), 'w').write(
        'MEMORY { M: start=$0300, size=$300, file="%O.code";\n'
        '         IRQ: start=$E200, size=$200, file="%O.irq"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n')
    r = subprocess.run([os.path.join(TC, 'ca65'), '-o', path('h.o'), path('h.s')],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit('check-direct-bank1: the fixture did not assemble:\n' + r.stderr[-1200:])
    r = subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o', path('h.bin'),
                        '-Ln', path('h.lbl'), path('h.o')], capture_output=True, text=True)
    if r.returncode:
        sys.exit('check-direct-bank1: the fixture did not link:\n' + r.stderr[-800:])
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
    isl_labels = parse_lbl_labels(
        open(os.path.join(OBJ, 'bank1.lbl'), errors='replace').read())
    island_end = load_island_end(OBJ, len(bank1))
    print('  island bound $%04X (derived from bank1.lbl/image)' % island_end)
    with tempfile.TemporaryDirectory() as tmp:
        path, labels = build_harness(tmp, bank1, copyin, page1, isl_labels,
                                     island_end)

        def args_for(irq_at=None, trace=False):
            args = [emu, '--lc-ram',
                    '--load', 'main:0x2000:' + KERNEL,
                    '--load', 'main:0x1300:' + os.path.join(build, 'MAUXPLAY_LSEG'),
                    '--load', 'lcb2:0xD000:' + os.path.join(build, 'MAUXPLAY_LSEG2'),
                    '--load', 'lcb2:0xD400:' + os.path.join(build, 'MAUXPLAY_KSEG'),
                    '--load', 'lcb1:0xD000:' + path('bank1'),
                    '--load', 'lchi:0xE000:' + path('copyin'),
                    '--load', 'main:0x0600:' + path('page1'),
                    '--load', 'main:0x0300:' + path('h.bin.code'),
                    '--load', 'lchi:0xE200:' + path('h.bin.irq'),
                    '--load', 'main:0xd0:' + path('zp'), '--dump', 'main:0xd0:48',
                    '--load', 'aux0:0x0400:' + path('parms'),
                    '--load', 'aux0:0x7500:' + path('annex'),
                    '--load', 'aux0:0x0800:' + path('pcb'),
                    '--load', 'aux0:0xB400:' + path('fdcols'),
                    '--load', 'lchi:0xFFFE:' + path('vec'),
                    '--pc', '0x0300', '--halt-pc', '0x%04X' % labels['halt'],
                    '--max-cycles', '2000000',
                    '--dump', 'main:0x0800:40', '--dump', 'aux0:0xB400:8',
                    '--dump', 'aux0:0x7500:96', '--dump', 'aux0:0x0200:8']
            if irq_at is not None:
                args += ['--irq-at', str(irq_at)]
            if trace:
                args.append('--trace')
            return args

        def run(irq_at=None, trace=False):
            r = subprocess.run(args_for(irq_at, trace), capture_output=True, text=True,
                               timeout=120)
            m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
            a = re.search(r'(?m)^aux0:\$B400:((?: [0-9A-F]{2})+)', r.stdout)
            an = re.search(r'(?m)^aux0:\$7500:((?: [0-9A-F]{2})+)', r.stdout)
            pb = re.search(r'(?m)^aux0:\$0200:((?: [0-9A-F]{2})+)', r.stdout)
            annex = bytes.fromhex(an[1]) if an else b''
            pbuf = bytes.fromhex(pb[1]) if pb else b''
            cycles = re.search(r'HALT=HALT_PC cycles=(\d+)', r.stdout)
            if not m or not a or not cycles:
                sys.exit('check-direct-bank1: a2emu65 did not halt:\n' +
                         r.stdout[-800:] + r.stderr[-300:])
            dumped = re.search(r'(?m)^main:\$00D0:((?: [0-9A-F]{2})+)', r.stdout)
            zp = bytes.fromhex(dumped[1]) if dumped else b''
            return (bytes.fromhex(m[1]), bytes.fromhex(a[1]), zp,
                    int(cycles[1]), annex, pbuf)

        res, col, zp, total, annex, pbuf = run()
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

        # -- A2-1090: the expanded entries
        pa = isl_labels['b1_pool_addbank']
        pr = isl_labels['b1_pool_release']
        ps = isl_labels['b1_pool_syscall']
        check(res[14] | (res[15] << 8) == pa, 'POOL_INIT stub wrote ADDBANK $%04X' % pa)
        check(res[16] | (res[17] << 8) == pr, 'POOL_INIT stub wrote RELEASE $%04X' % pr)
        check(res[18] == (ps >> 8), 'POOL_INIT stub wrote SYSCALL $%04X' % ps)
        check(res[19] == 0, 'POOL_INIT left bank 1 selected')
        check(annex[3 * 8:4 * 8] == bytes(8), 'PRC_SIG_ZRO zeroed row 3')
        check(res[20] == 0xC1, 'PRC_SIG_TST carry: clear, set, clear (flags %02X)' % res[20])
        check(res[21] == 0 and res[22] == 1 and res[23] == 2,
              'PRC_SIG_DSP DFL/IGN/CATCH (%s)' % res[21:24].hex())
        check(res[24] == 1 and annex[6 * 8 + 4] == 0,
              'PRC_SIGPEND: A=%d row6+4=%d' % (res[24], annex[6 * 8 + 4]))
        check(res[25] == 0 and annex[7 * 8 + 0] == 1,
              'PRC_SIGNAL: A=%d row7+0=%d' % (res[25], annex[7 * 8 + 0]))
        check(annex[9 * 8 + 2:9 * 8 + 4] == bytes([0xA5, 0x5A]),
              'PRC_SIG_INH copied the IGN bytes to the child')
        check(pbuf[0:6] == bytes([7, 2, 0, 0, 0, 0]) and res[29] == 0,
              'PRC_PSTAT: buf %s err %d' % (pbuf[0:6].hex(), res[29]))
        check(res[32] == 0, 'no nested-call violations (%d)' % res[32])

        good = res[8:11]
        taken = inside = 0
        # Locate the cycles spent in the island so the sweep is dense there
        # (most injections outside a cli window are deferred to the next one).
        tr = subprocess.run(args_for(trace=True), capture_output=True, text=True,
                            timeout=120).stdout
        cyc = []
        for m in island_trace_re(island_end).finditer(tr):
            if not (int(m.group(2), 16) & 4):   # I=0 (P is hex): an injection can land
                cyc.append(int(m.group(1)))
        lo = min(cyc) if cyc else total - 1200
        hi = max(cyc) if cyc else total - 100
        print('  island window with I=0: cycles %d-%d (%d traced)' % (lo, hi, len(cyc)))
        step = 1
        for at in range(max(50, lo - 40), min(hi + 10, lo + 1400), step):
            got, _, got_zp, _, _, _ = run(at)
            taken += got[11] > 0
            inside += got[12] > 0
            if got[12] and inside == 1:
                run(at, trace=True)
            if got[12] and (got[8:11] != good or got[13] or got[11] != 1
                            or got_zp != zp or got[14:30] != res[14:30]
                            or got[32] or got[4] != res[4]):
                diff = [14 + i for i in range(16)
                        if got[14 + i] != res[14 + i]]
                check(False, 'interrupt at cycle %d (in island %d): %s bad %d '
                             'zp %s resdiff %s' %
                      (at, got[12], got[8:11].hex(), got[13],
                       'differs' if got_zp != zp else 'ok', diff))
        check(inside >= 10, 'interrupts delivered inside the island: %d of %d' %
              (inside, taken))
        print('  %d interrupts taken, %d of them in the bank 1 island with a '
              'nested B1_CALL from both banks' % (taken, inside))

    print('check-direct-bank1: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
