#!/usr/bin/env python3
"""A2-1103: SYS_KSTAT op 2 (the batched annex state scan) in a2emu65.

usage: check-direct-kstat-mask.py KERNEL LISTING TOOLCHAIN_BIN

KERNEL is MAUXPLAY.SYSTEM; the _KSEG/_LSEG/_LSEG2 siblings, COPYIN_LC
(build/direct/obj/copyin.page) and the page-1 COPYIN trampoline are
loaded with it.  Fixture annex state bytes live in aux bank 0 at
PCB_ARRY_ADDR + 16*pid + PCB_STATE ($0800 + 16*pid + 1) and the caller
bank is 0, so the real flat handler (KSTAT_SYSCALL) can be called with
`jsr` and both paths write their records into aux0 buffers.

The gate proves, per fixture:
  * op 1 over all 48 slots and one op 2 call agree exactly: every mask
    bit equals (op-1 state != PCB_UNUSED) and count is the popcount;
  * op 3 (A2-1384, the hardware capability map) returns the 16-byte
    record: version 1, no drivers resident in this fixture, so the slot
    classes stay none and the kernel cells it reports are zero;
  * an unknown op (4) still reports ERR_INVAL through K_RESULT_ERR;
and measures with the emulator's own cycle count, on an otherwise
identical harness:
  * op 1 per call (from a 48-call run minus a 24-call run), and
  * op 2 per call (one call minus the no-call baseline),
so the 48-call scan saving is arithmetic on measured numbers, not a
model.  With --irq-at injected around an op-2 call, the IRQ handler
records whether it ever observed RAMRD aux: the php/sei window must
keep that at zero for every offset.
"""
import os
import re
import subprocess
import sys
import tempfile

KERNEL, LISTING, TC = sys.argv[1:4]
NAMES = ['KSTAT_SYSCALL', 'KST_MASK_K', 'KST_OPPROC', 'PRC_PARM',
         'KST_OUT', 'K_PARMLO', 'K_PARMHI', 'K_CURBANK', 'K_CURPID',
         'K_RESULT', 'K_RESULT_ERR', 'KST_DSTLO', 'KST_DSTHI',
         'CPILC_SRC', 'CPILC_SRC_END', 'P_TMP', 'P_TMP2', 'P_COUNT',
         'K_CPY_PROC', 'K_CPY_MAIN', 'K_CPY_LEN', 'K_CPY_ERR']

emu = '~/wozix/tools/a2emu65'
if not os.path.exists(emu):
    emu = 'a2emu65'
listing = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    # labels: "NAME =   $1234"; equates: "NAME = {$1234}"
    m = re.search(r'^\s*' + n + r'\s+=\s+\{?\$([0-9A-F]+)\}?\s*$', listing, re.M)
    if not m:
        sys.exit('check-direct-kstat-mask: %s not in the listing' % n)
    sym[n] = int(m[1], 16)
assert 0xD400 <= sym['KST_MASK_K'] < 0xE000, 'the scan must live in KSEG'
assert sym['KST_OPPROC'] < 0xD000, 'op 1 must stay flat'

PCB_COUNT = 48
PCB_ENT = 16
PCB_STATE = 1
ANNEX = 0x0800                   # aux bank 0
PARMS = 0x0400                   # aux bank 0: 48 x op-1 parms + op-2 + op-3
OP1_DEST = 0x1000                # aux bank 0: 48 x 12 bytes
OP2_DEST = 0x1300                # aux bank 0: 8 bytes
OP3_DEST = 0x1310                # aux bank 0: 16 B, op 3 capability map
RES = 0x0900                     # main: K_RESULT/ERR + IRQ counters

HARNESS = r'''
.setcpu "65C02"
start:  sei
        cld
        stz $C008               ; ALTZP off (the boot does this)
        stz $C002               ; RAMRD main
        stz $C004               ; RAMWRT main
        stz $C000               ; 80STORE off
        ldx #$FF
        txs
        bit $C083               ; bank 2, write-enabled (the kernel's
        bit $C083               ; steady state; KSEG_CALL re-selects)
        ; a2emu65 plants sentinels at $0101/$0102 after --load, so install
        ; the page-1 COPYIN trampoline (staged at $0500) at run time.
        ldx #0
@cp1:   lda $0500,x
        sta $0100,x
        inx
        cpx #PAGE1_LEN
        bne @cp1
        stz RES+0
        stz RES+1
        stz RES+16
        stz RES+17
        stz K_CURBANK
        stz K_CURPID
        lda #<PARMS
        sta K_PARMLO
        lda #>PARMS
        sta K_PARMHI
        lda #N_OP1
        sta RES+2               ; loop counter: the handler's ABI
        beq @noop1              ; leaves A/X/Y to the callee
@op1:   jsr KSTAT_SYSCALL
        clc
        lda K_PARMLO
        adc #4
        sta K_PARMLO
        bcc :+
        inc K_PARMHI
:       dec RES+2
        bne @op1
@noop1:
        lda #<(PARMS+4*PARM_INDEX)
        sta K_PARMLO
        lda #>(PARMS+4*PARM_INDEX)
        sta K_PARMHI
        lda #N_OP2
        sta RES+3
        beq @noop2
        .if WITH_IRQ
        cli
        .endif
@op2:   jsr KSTAT_SYSCALL
        dec RES+3
        bne @op2
        .if WITH_IRQ
        sei
        .endif
@noop2:
        lda K_RESULT
        sta RES+0
        lda K_RESULT_ERR
        sta RES+1
        .export halt
halt:   jmp halt

        .segment "IRQ"
        .export irq
; The handler lives in the Language Card common ($E100): its fetch is
; not RAMRD-governed, so it can run whatever mapping the interrupted
; code had. It records the read mapping in bit 7 of $C013 and a count;
; RES+17 must stay 0 across every injection (the scan's RAMRD-aux
; window is SEI-masked).
irq:    pha
        phx
        phy
        lda #$00
        bit $C013               ; N: RAMRD was aux
        bpl :+
        inc RES+17              ; saw aux: a masking failure
:       inc RES+16
        ply
        plx
        pla
        rti
'''


def build_harness(tmp, page1, n_op1, n_op2, with_irq, parm_index):
    def path(n):
        return os.path.join(tmp, n)
    open(path('page1'), 'wb').write(page1)
    src = ['%s = $%04X' % kv for kv in sym.items()]
    src += ['PAGE1_LEN = %d' % len(page1),
            'N_OP1 = %d' % n_op1,
            'N_OP2 = %d' % n_op2,
            'PARM_INDEX = %d' % parm_index,
            'RES = $%04X' % RES,
            'PARMS = $%04X' % PARMS,
            'WITH_IRQ = %d' % (1 if with_irq else 0)]
    open(path('h.s'), 'w').write('\n'.join(src) + '\n' + HARNESS)
    open(path('h.cfg'), 'w').write(
        'MEMORY { M: start=$0300, size=$400, file="%O.code";\n'
        '         IRQ: start=$E100, size=$100, file="%O.irq"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n')
    subprocess.run([os.path.join(TC, 'ca65'), '-o', path('h.o'), path('h.s')],
                   check=True, capture_output=True)
    subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o',
                    path('h.bin'), '-Ln', path('h.lbl'), path('h.o')],
                   check=True, capture_output=True)
    labels = dict((m[2], int(m[1], 16)) for m in
                  re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
    open(path('vec'), 'wb').write(labels['irq'].to_bytes(2, 'little'))
    return path, labels


def parm_file():
    """48 op-1 parms (slot i -> OP1_DEST + 12*i), one op-2 parm (index
    48), one op-3 parm (index 49, the capability map) and one op-4 parm
    (index 50, the unknown-op error tail)."""
    out = bytearray()
    for slot in range(PCB_COUNT):
        dest = OP1_DEST + 12 * slot
        out += bytes([1, slot, dest & 0xFF, dest >> 8])
    out += bytes([2, 0, OP2_DEST & 0xFF, OP2_DEST >> 8])
    out += bytes([3, 0, OP3_DEST & 0xFF, OP3_DEST >> 8])
    out += bytes([4, 0, OP2_DEST & 0xFF, OP2_DEST >> 8])
    return bytes(out)


def annex_file(states):
    """768 B: pid + state at the 16-byte annex stride."""
    out = bytearray(PCB_COUNT * PCB_ENT)
    for slot, state in enumerate(states):
        out[slot * PCB_ENT] = slot
        out[slot * PCB_ENT + PCB_STATE] = state
    return bytes(out)


def expected(states):
    mask = bytearray(6)
    count = 0
    for slot, state in enumerate(states):
        if state != 0:
            mask[slot >> 3] |= 1 << (slot & 7)
            count += 1
    return bytes(mask), count


def main():
    build = os.path.dirname(KERNEL)
    obj = os.path.join(os.path.dirname(os.path.dirname(build)), 'obj')
    kernel = open(KERNEL, 'rb').read()
    page1 = kernel[sym['CPILC_SRC'] - 0x2000:sym['CPILC_SRC_END'] - 0x2000]
    copyin = open(os.path.join(obj, 'copyin.page'), 'rb').read()

    fixtures = [
        ('empty', [0] * 48),
        ('idle-init', [2, 1] + [0] * 46),
        ('alternating', [1 if s % 2 == 0 else 0 for s in range(48)]),
        ('full', [1] * 48),
        ('sparse-zombie', [4 if s in (3, 17, 31, 47) else 0 for s in range(48)]),
        ('mix', [(s % 5) for s in range(48)]),
    ]

    checks = bad = 0

    def check(ok, what):
        nonlocal checks, bad
        checks += 1
        if not ok:
            bad += 1
            print('  BAD ' + what)

    class _KeepTmp:
        def __enter__(self):
            path = os.environ['KSTAT_TMP']
            os.makedirs(path, exist_ok=True)
            return path

        def __exit__(self, *a):
            return False

    tmpctx = _KeepTmp() if os.environ.get('KSTAT_TMP') else tempfile.TemporaryDirectory()
    with tmpctx as tmp:
        def path(n):
            return os.path.join(tmp, n)
        open(path('copyin'), 'wb').write(copyin)
        open(path('parms'), 'wb').write(parm_file())

        def run(n_op1, n_op2, states, with_irq=False, irq_at=None, parm_index=48):
            p, labels = build_harness(tmp, page1, n_op1, n_op2, with_irq, parm_index)
            open(path('annex'), 'wb').write(annex_file(states))
            args = [emu, '--lc-ram',
                    '--load', 'main:0x2000:' + KERNEL,
                    '--load', 'main:0x1300:' + os.path.join(build, 'MAUXPLAY_LSEG'),
                    '--load', 'lcb2:0xD000:' + os.path.join(build, 'MAUXPLAY_LSEG2'),
                    '--load', 'lcb2:0xD400:' + os.path.join(build, 'MAUXPLAY_KSEG'),
                    '--load', 'lchi:0xE000:' + path('copyin'),
                    '--load', 'main:0x0500:' + p('page1'),
                    '--load', 'main:0x0300:' + p('h.bin.code'),
                    '--load', 'lchi:0xE100:' + p('h.bin.irq'),
                    '--load', 'aux0:0x0400:' + p('parms'),
                    '--load', 'aux0:0x0800:' + p('annex'),
                    '--load', 'lchi:0xFFFE:' + p('vec'),
                    '--pc', '0x0300', '--halt-pc', '0x%04X' % labels['halt'],
                    '--max-cycles', '4000000',
                    '--dump', 'aux0:0x%04X:%d' % (OP1_DEST, 12 * PCB_COUNT),
                    '--dump', 'aux0:0x%04X:12' % OP2_DEST,
                    '--dump', 'aux0:0x%04X:16' % OP3_DEST,
                    '--dump', 'main:0x%04X:18' % RES]
            if irq_at is not None:
                args += ['--irq-at', str(irq_at)]
            r = subprocess.run(args, capture_output=True, text=True, timeout=120)
            m1 = re.search(r'(?m)^aux0:\$%04X:((?: [0-9A-F]{2})+)' % OP1_DEST, r.stdout)
            m2 = re.search(r'(?m)^aux0:\$%04X:((?: [0-9A-F]{2})+)' % OP2_DEST, r.stdout)
            m3 = re.search(r'(?m)^aux0:\$%04X:((?: [0-9A-F]{2})+)' % OP3_DEST, r.stdout)
            mr = re.search(r'(?m)^main:\$%04X:((?: [0-9A-F]{2})+)' % RES, r.stdout)
            mc = re.search(r'HALT=HALT_PC cycles=(\d+)', r.stdout)
            if not (m1 and m2 and m3 and mr and mc):
                sys.exit('check-direct-kstat-mask: a2emu65 did not halt:\n' +
                         r.stdout[-800:] + r.stderr[-300:])
            return (bytes.fromhex(m1[1]), bytes.fromhex(m2[1]),
                    bytes.fromhex(m3[1]), bytes.fromhex(mr[1]), int(mc[1]))

        # --- equivalence: op 1 over 48 slots vs one op 2 call, per fixture
        for name, states in fixtures:
            r1, r2, r3, res, _ = run(48, 1, states)
            want_mask, want_count = expected(states)
            got_mask, got_count = r2[:6], r2[6]
            check(got_mask == want_mask,
                  '%s: mask %s != %s' % (name, got_mask.hex(), want_mask.hex()))
            check(got_count == want_count,
                  '%s: count %d != %d' % (name, got_count, want_count))
            check(r2[7] == 0, '%s: reserved byte not zero' % name)
            agree = True
            detail = ''
            for slot in range(PCB_COUNT):
                state = r1[12 * slot + 1]
                bit = (got_mask[slot >> 3] >> (slot & 7)) & 1
                if bit != (1 if state != 0 else 0):
                    agree = False
                    if not detail:
                        detail = ' (slot %d op1-state %d mask-bit %d)' % (slot, state, bit)
            check(agree, '%s: op-1 states and mask disagree%s' % (name, detail))
            check(res[0] == 0 and res[1] == 0, '%s: K_RESULT/K_RESULT_ERR' % name)

        # --- op 3: the 16-byte hardware capability map (A2-1384).  The
        # fixture loads no micro-driver into the LC arena and zeroes the
        # kernel cells the record reports, so it must be version 1 and
        # all zero elsewhere; byte 8..15 is the per-slot class map.
        _, r2, r3, res, _ = run(0, 1, fixtures[2][1], parm_index=49)
        check(res[0] == 0 and res[1] == 0, 'op 3: K_RESULT/K_RESULT_ERR')
        check(r3 == bytes([1, 0, 0, 0, 0, 0, 0, 0]) + bytes(8),
              'op 3: capability map %s' % r3.hex())

        # --- op 4 (unknown) must report ERR_INVAL
        _, r2, r3, res, _ = run(0, 1, fixtures[2][1], parm_index=50)
        check(res[1] == 1, 'op 4: K_RESULT_ERR not set')

        # --- cycles: none / 24 / 48 op-1 calls / one op-2 call
        n0 = run(0, 0, fixtures[2][1])[4]
        c24 = run(24, 0, fixtures[2][1])[4]
        c48 = run(48, 0, fixtures[2][1])[4]
        c2 = run(0, 1, fixtures[2][1])[4]
        per1 = (c48 - c24) / 24.0
        per2 = c2 - n0
        total48 = per1 * 48
        saving = (total48 - per2) / total48 * 100.0
        check(c24 - n0 > 0 and c48 > c24, 'cycle runs ordered')
        check(per1 > 0 and per2 > 0, 'per-call cycles positive')
        check(total48 > per2 * 4,
              'op 2 (%d cyc) must undercut 48 op-1 calls (%.0f cyc)' % (per2, total48))
        print('  op 1 per call: %.1f cyc (48 calls: %.0f)  op 2: %d cyc  '
              'kernel-side scan saving: %.1f%%' % (per1, total48, per2, saving))

        # --- IRQ sweep: the handler must never see RAMRD aux
        saw = fired = 0
        for frac in (0.0, 0.25, 0.5, 0.75, 1.0):
            at = int(n0 + (c2 - n0) * frac)
            _, r2, r3, res, _ = run(0, 1, fixtures[2][1], with_irq=True, irq_at=at)
            want_mask, want_count = expected(fixtures[2][1])
            check(r2[:6] == want_mask and r2[6] == want_count,
                  'irq@%d: op-2 result changed (got %s/%d want %s/%d irq=%d aux=%d)' %
                  (at, r2[:6].hex(), r2[6], want_mask.hex(), want_count,
                   res[16], res[17]))
            saw += res[17]
            fired += res[16]
        check(saw == 0, 'IRQ handler observed RAMRD aux %d time(s)' % saw)
        check(fired >= 1, 'no IRQ fired across the sweep (%d)' % fired)

    print('check-direct-kstat-mask: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
