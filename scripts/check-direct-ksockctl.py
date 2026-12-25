#!/usr/bin/env python3
"""A2-3525: HOST gate for the quota-aware direct socket syscalls (ksockctl.s).

Runs the real kernel KSEG/LSEG2/LSEG/bank1/copyin images in a2emu65 with a
stubbed driver hook and a scripted SYS_NET op sequence.  Checks:

  * NETOP_LISTEN_Q validates reserve (0..3) before creating a descriptor;
  * NETOP_QUOTA claims once (duplicate claim is ERR_INVAL);
  * NETOP_ARM counts every OFT_SOCK entry plus the listener reserve
    (allows count+reserve <= 4, refuses ERR_NFILE with no driver call);
  * NETOP_DISARM / NETOP_ACCEPT_NOARM reach the driver with SK_MODE 3/4
    and accept clears the new descriptor's claim;
  * legacy ACCEPT/OPEN fail closed when the OFT/descriptor table is full;
  * every driver call sees the exact SK_MODE (0, 1, 2, 3, 4).

Usage: python3 -I -B scripts/check-direct-ksockctl.py [KERNEL [LISTING [TC [OBJ]]]]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
KERNEL = 'build/direct/maux/build/MAUXPLAY.SYSTEM'
LISTING = 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt'
TC = 'toolchains/.install/cc65/bin'
OBJ = 'build/direct/obj'
NAMES = ['NET_SYSCALL', 'K_PARMLO', 'K_PARMHI', 'K_CURPID', 'K_CURBANK',
         'K_RESULT', 'K_RESULT_ERR', 'K_FD_BMAP', 'OFT_TYPE', 'OFT_PIPE',
         'OFT_REFCNT', 'OFT_REFNUM', 'ERR_INVAL', 'ERR_NFILE',
         'CPILC_SRC', 'CPILC_SRC_END', 'P_FD', 'P_PID', 'P_TMP2',
         'PRC_GET_FDOBJ', 'PRC_CLOSE', 'SK_SYS']
# name, failure flag (K_RESULT_ERR), K_RESULT (fd or ERR_*), driver calls
EXPECT = [
    ('valid LISTEN_Q', 0, 0x03, 1),
    ('bad low reserve', 1, 0xE1, 1),
    ('bad high reserve', 1, 0xE1, 1),
    ('arm1', 0, 0x00, 2),
    ('sock1', 0, 0x04, 3),
    ('sock2', 0, 0x05, 4),
    ('arm2 allow', 0, 0x00, 5),
    ('sock3', 0, 0x06, 6),
    ('arm full', 1, 0xE9, 6),
    ('disarm', 0, 0x00, 7),
    ('accept noarm', 0, 0x07, 8),
    ('quota2', 1, 0xE1, 8),
    ('arm all', 1, 0xE9, 8),
    ('disarm2', 0, 0x00, 9),
    ('quota1', 1, 0xE1, 9),
    ('legacy accept', 1, 0xE9, 9),
    ('sock4', 1, 0xE9, 9),
    ('arm full2', 1, 0xE9, 9),
    # A2-3525: with sockets spare, legacy ACCEPT must not re-arm a claimed
    # listener (SK_MODE 4) and must still re-arm an unclaimed one (0).
    ('legacy accept claimed, reserve 3', 0, 0x04, 10),
    ('legacy accept unclaimed', 0, 0x05, 11),
    # A2-3749 KERN-01: LISTEN_Q a second listener, clear its claim to model
    # a legacy listener (e.g. left at ls_sock=$FF by exhaustion), then
    # NETOP_QUOTA must disarm it via the driver (mode 3) before the claim
    # lands (driver \$FE deaf: STAT stays deaf); a quota-checked
    # ARM (mode 2) re-arms it and STAT reaches the driver again (mode 0).
    ('kern01 listenq2', 0, 0x06, 12),
    ('kern01 quota disarms', 0, 0x00, 13),
    ('kern01 stat after claim', 0, 0x00, 14),
    ('kern01 arm claimed', 0, 0x00, 15),
    ('kern01 stat armed', 0, 0x00, 16),
]
OPLOG = '05000101000100060006060500000000'
ARGLOG = '01040203040404040404040404040404'
MODELOG = '01020000020003040304000103000200'


def main():
    global KERNEL, LISTING, TC, OBJ
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument('kernel', nargs='?', default=KERNEL)
    ap.add_argument('listing', nargs='?', default=LISTING)
    ap.add_argument('tc', nargs='?', default=TC)
    ap.add_argument('obj', nargs='?', default=OBJ)
    a = ap.parse_args()
    KERNEL, LISTING, TC, OBJ = a.kernel, a.listing, a.tc, a.obj
    text = open(LISTING, errors='replace').read()
    sym = {}
    for n in NAMES:
        m = re.search(r'^\s*' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
        if not m:
            print('check-direct-ksockctl: FAIL missing symbol ' + n)
            return 1
        sym[n] = int(m[1], 16)
    aux = bytearray(0x300)

    def put(addr, data):
        aux[addr - 0x400:addr - 0x400 + len(data)] = data

    def putp(i, op, arg, buf=0):
        put(0x400 + i * 8, bytes([op, arg, buf & 0xFF, buf >> 8, 0, 0, 0, 0]))

    put(0x500, bytes([0, 23, 1, 0, 0, 0, 0, 0]))   # valid look; reserve 1
    put(0x508, bytes([0, 23, 4, 0, 0, 0, 0, 0]))   # reserve 4
    put(0x510, bytes([0, 23, 1, 1, 0, 0, 0, 0]))   # reserve high byte set
    put(0x518, bytes([0, 0, 0, 0, 0, 0, 0, 0]))
    put(0x520, bytes([0, 0, 0, 0, 0, 0, 0, 0]))
    putp(0, 11, 1, 0x500)       # LISTEN_Q reserve 1
    putp(1, 11, 1, 0x508)       # bad reserve
    putp(2, 11, 1, 0x510)       # bad reserve high byte
    putp(3, 13, 3)              # ARM listener fd3
    putp(4, 7, 1, 0x518)        # SOCK (TCP) fd4
    putp(5, 7, 1, 0x520)        # SOCK fd5
    putp(6, 14, 3)              # DISARM listener fd3
    putp(7, 12, 3)              # ACCEPT_NOARM fd3
    putp(8, 15, 3, 2)           # QUOTA set reserve 2
    putp(9, 13, 3)              # ARM
    putp(10, 14, 3)             # DISARM
    putp(11, 15, 3, 1)          # QUOTA 1
    putp(12, 10, 3)             # legacy ACCEPT
    putp(13, 7, 1, 0x518)       # SOCK
    putp(14, 13, 3)             # ARM
    putp(15, 14, 3)             # DISARM
    put(0x600, bytes([0, 24, 0, 0, 0, 0, 0, 0]))  # A2-3749: port 24 reserve 0
    putp(20, 11, 1, 0x600)       # LISTEN_Q second listener
    putp(21, 15, 6, 1)           # NETOP_QUOTA fd4 reserve 1
    putp(22, 8, 6, 0)            # NETOP_SSTAT fd4
    putp(23, 13, 6)              # NETOP_ARM fd4
    putp(24, 8, 6, 0)            # NETOP_SSTAT fd4
    steps = [(0, 0), (1, 1), (2, 2), (3, 3), (4, 4), (5, 5), (3, 6),
             (4, 7), (3, 8), (6, 9), (7, 10), (8, 11), (9, 12), (10, 13),
             (11, 14), (12, 15), (13, 16), (3, 17)]

    kdata = open(KERNEL, 'rb').read()
    page1 = kdata[sym['CPILC_SRC'] - 0x2000:sym['CPILC_SRC_END'] - 0x2000]
    asm = ['.setcpu "65C02"',
           'RES=$0800\nLOGN=$0900\nLOGO=$0901\nLOGA=$0921\nLOGM=$0941\nTMP=$0961\nTMP2=$0962',
           'PAGE1_LEN = %d' % len(page1)]
    for n in NAMES:
        asm.append('%s = $%04X' % (n, sym[n]))
    asm.append('''
start: sei
 cld
 stz $C008
 stz $C002
 stz $C004
 stz $C000
 stz $C073
 ldx #$FF
 txs
 ldx #0
@cp1: lda $0600,x
 sta $0100,x
 inx
 cpx #PAGE1_LEN
 bne @cp1
 stz K_CURBANK
 lda #2
 sta K_CURPID
 stz LOGN
 lda #7
 sta K_FD_BMAP+2
''')
    for idx, (bi, slot) in enumerate(steps):
        base = 0x400 + bi * 8
        off = slot * 4
        asm.append('''
 lda #$%02X
 sta K_PARMLO
 lda #$%02X
 sta K_PARMHI
 jsr NET_SYSCALL
 sta RES+%d
 lda K_RESULT_ERR
 sta RES+%d
 lda K_RESULT
 sta RES+%d
 lda LOGN
 sta RES+%d
''' % (base & 0xFF, base >> 8, off, off + 1, off + 2, off + 3))
    asm.append('''
 ; listener OFT_REFNUM after all claims
 lda #3
 sta P_FD
 lda #2
 sta P_PID
 jsr PRC_GET_FDOBJ
 sta TMP
 tax
 lda OFT_REFNUM,x
 sta RES+100
 lda TMP
 sta RES+101
 ; free fds 4-7 and their OFT entries, then two legacy ACCEPTs on fd 3
 ldy #4
@free: sty P_FD
 jsr PRC_GET_FDOBJ
 beq @nobj
 tax
 stz OFT_TYPE,x
 stz OFT_REFCNT,x
@nobj: ldy P_FD
 iny
 cpy #8
 bcc @free
 lda #$0F
 sta K_FD_BMAP+2
''')
    for slot, claim in ((18, 0x83), (19, 0x00)):
        asm.append('''
 lda #3
 sta P_FD
 lda #2
 sta P_PID
 jsr PRC_GET_FDOBJ
 tax
 lda #$%02X
 sta OFT_REFNUM,x
 lda #$%02X
 sta K_PARMLO
 lda #$%02X
 sta K_PARMHI
 jsr NET_SYSCALL
 sta RES+%d
 lda K_RESULT_ERR
 sta RES+%d
 lda K_RESULT
 sta RES+%d
 lda LOGN
 sta RES+%d
''' % (claim, (0x400 + 12 * 8) & 0xFF, (0x400 + 12 * 8) >> 8,
       slot * 4, slot * 4 + 1, slot * 4 + 2, slot * 4 + 3))
    # A2-3749 KERN-01 segment: fd4 listener created claimed-deaf by
    # LISTEN_Q, claim cleared to model a legacy listener, then
    # QUOTA -> STAT -> ARM -> STAT (slots 20-24).
    asm.append('''
 lda #$%02X
 sta K_PARMLO
 lda #$%02X
 sta K_PARMHI
 jsr NET_SYSCALL
 sta RES+80
 lda K_RESULT_ERR
 sta RES+81
 lda K_RESULT
 sta RES+82
 lda LOGN
 sta RES+83
 lda #6
 sta P_FD
 lda #2
 sta P_PID
 jsr PRC_GET_FDOBJ
 tax
 stz OFT_REFNUM,x
''' % ((0x400 + 20 * 8) & 0xFF, (0x400 + 20 * 8) >> 8))
    for slot, bi in ((21, 21), (22, 22), (23, 23), (24, 24)):
        if slot == 23:
            # release the two accepted sockets from the legacy-accept
            # steps so the quota scan sees only the two listeners
            asm.append('''
 lda #4
@kfree: sta P_FD
 lda #2
 sta P_PID
 jsr PRC_GET_FDOBJ
 beq @knext
 tax
 stz OFT_TYPE,x
 stz OFT_REFCNT,x
@knext: lda P_FD
 clc
 adc #1
 cmp #6
 bcc @kfree
''')
        off = (slot - 20) * 4 + 80 + 4
        # slots 20..24 map to RES offsets 80,84,88,92,96 via EXPECT order;
        # slot20 was stored at RES+96 above, so shift: use 80/84/88/92 for
        # slots 21-24 by storing slot20 at 96 and adjusting EXPECT reads
        # is fragile -- instead store sequentially from RES+80.
        off = 80 + (slot - 20) * 4
        asm.append('''
 lda #$%02X
 sta K_PARMLO
 lda #$%02X
 sta K_PARMHI
 jsr NET_SYSCALL
 sta RES+%d
 lda K_RESULT_ERR
 sta RES+%d
 lda K_RESULT
 sta RES+%d
 lda LOGN
 sta RES+%d
''' % ((0x400 + bi * 8) & 0xFF, (0x400 + bi * 8) >> 8, off, off + 1, off + 2, off + 3))
    asm.append('''
.export halt
halt: jmp halt

.export stub
stub:
    sta TMP
    stx TMP2
    ldx LOGN
    cpx #16
    bcs @full
    lda TMP
    sta LOGO,x
    lda TMP2
    sta LOGA,x
    lda $E0FA
    sta LOGM,x
    inc LOGN
    lda TMP
    cmp #5
    beq @listen
    cmp #1
    beq @open
    cmp #6
    beq @accept
    lda #0
    clc
    rts
@listen: lda #4
    clc
    rts
@open: lda #0
    clc
    rts
@accept: lda #0
    clc
    rts
@full: lda #0
    clc
    rts
''')
    with tempfile.TemporaryDirectory() as tmp:
        def path(n):
            return os.path.join(tmp, n)
        open(path('h.s'), 'w').write('\n'.join(asm) + '\n')
        open(path('h.cfg'), 'w').write(
            'MEMORY { M: start=$0A00, size=$600, file="%O.code"; }\n'
            'SEGMENTS { CODE: load=M, type=rw; }\n')
        for tool, args in (('ca65', ['-o', path('h.o'), path('h.s')]),
                           ('ld65', ['-C', path('h.cfg'), '-o', path('h.bin'),
                                     '-Ln', path('h.lbl'), path('h.o')])):
            r = subprocess.run([os.path.join(TC, tool)] + args,
                               capture_output=True, text=True)
            if r.returncode:
                print(r.stderr[-2000:])
                return 1
        labels = dict((m[2], int(m[1], 16)) for m in
                      re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
        copyin = bytearray(open(os.path.join(OBJ, 'copyin.page'), 'rb').read())
        copyin[0xFE] = labels['stub'] & 0xFF
        copyin[0xFF] = labels['stub'] >> 8
        open(path('copyin'), 'wb').write(copyin)
        open(path('bank1'), 'wb').write(open(os.path.join(OBJ, 'bank1.bin'), 'rb').read())
        open(path('page1'), 'wb').write(page1)
        open(path('aux'), 'wb').write(aux)
        open(path('pcb'), 'wb').write(bytes(49 * 16))
        open(path('annex'), 'wb').write(bytes(96))
        kdir = os.path.dirname(KERNEL)
        args = [shutil.which('a2emu65'), '--lc-ram',
                '--load', 'main:0x2000:' + KERNEL,
                '--load', 'main:0x1300:' + os.path.join(kdir, 'MAUXPLAY_LSEG'),
                '--load', 'lcb2:0xD000:' + os.path.join(kdir, 'MAUXPLAY_LSEG2'),
                '--load', 'lcb2:0xD400:' + os.path.join(kdir, 'MAUXPLAY_KSEG'),
                '--load', 'lcb1:0xD000:' + path('bank1'),
                '--load', 'lchi:0xE000:' + path('copyin'),
                '--load', 'main:0x0600:' + path('page1'),
                '--load', 'main:0x0A00:' + path('h.bin.code'),
                '--load', 'aux0:0x0400:' + path('aux'),
                '--load', 'aux0:0x0800:' + path('pcb'),
                '--load', 'aux0:0x7500:' + path('annex'),
                '--pc', '0x0A00', '--halt-pc', '0x%04X' % labels['halt'],
                '--max-cycles', '8000000',
                '--dump', 'main:0x0800:128', '--dump', 'main:0x0900:128']
        r = subprocess.run(args, capture_output=True, text=True, timeout=120)
        if 'main:$0800' not in r.stdout:
            print(r.stdout[-2000:], r.stderr[-1000:])
            return 1
        m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
        res = bytes.fromhex(m[1]) if m else b''
        m = re.search(r'(?m)^main:\$0900:((?: [0-9A-F]{2})+)', r.stdout)
        lg = bytes.fromhex(m[1]) if m else b''
        fails = 0
        for i, (name, fail, val, calls) in enumerate(EXPECT):
            o = i * 4
            ok = res[o + 1] == fail and res[o + 2] == val and res[o + 3] == calls
            if not ok:
                print('FAIL %s: fail=%02x val=%02x calls=%d (want fail=%02x val=%02x calls=%d)' %
                      (name, res[o + 1], res[o + 2], res[o + 3], fail, val, calls))
                fails += 1
        if res[100:102] != b'\x81\x01':
            print('FAIL listener OFT_REFNUM/slot: %s' % res[100:102].hex())
            fails += 1
        if lg[0] != 16 or lg[1:17].hex() != OPLOG or lg[33:49].hex() != ARGLOG or lg[65:81].hex() != MODELOG:
            print('FAIL driver log: n=%d ops=%s args=%s modes=%s' %
                  (lg[0], lg[1:17].hex(), lg[33:49].hex(), lg[65:81].hex()))
            fails += 1
        if fails:
            print('check-direct-ksockctl: FAIL (%d checks failed)' % fails)
            return 1
    print('check-direct-ksockctl: PASS (%d scripted steps, SK_MODE/claim/quota)' % len(EXPECT))
    return 0


if __name__ == '__main__':
    sys.exit(main())
