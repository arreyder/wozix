#!/usr/bin/env python3
"""A2-1498: OFT_SOCK dispatch, close and dup in a2emu65 (the A2-1381 tag collision).

usage: check-direct-ksock-abi.py KERNEL LISTING TOOLCHAIN_BIN

A2-1381 gave OFT_PTYM the value 6, which is OFT_SOCK (A2-982): a chip
socket was dispatched as a PTY master on read, write, poll and close,
so its bytes never reached the driver, its close never freed the fd,
and a dup/spawn fd-action bumped PTY_MREF for the chip pair.  The bug
needs no chip at all: this loads the direct kernel + KSEG + LSEG/LSEG2
+ bank1 island + COPYIN_LC into a2emu65, points the driver hook
($E0FE, patched in the staged COPYIN page) at a main-RAM stub that
records A and X, and drives the real syscall bodies with a fabricated
caller (pid 2):

  * PRC_READ/PRC_WRITE of an OFT_SOCK fd reach the hook: SKOP_READ /
    SKOP_WRITE with the socket handle, never the PTY master arm;
  * PRC_CLOSE frees the OFT entry AND the fd bit (four closes then
    four opens -- the EMFILE leak the physical card hit);
  * PRC_INC_OBJ_A (dup / the spawn fd-action shape) on a socket
    leaves PTY_MREF/PTY_SREF alone, while a real PTY master still
    moves PTY_MREF.

The pre-fix kernel fails the hook, fd-bit and PTY-ref checks.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

USAGE = 'usage: check-direct-ksock-abi.py KERNEL LISTING TOOLCHAIN_BIN'
if len(sys.argv) == 2 and sys.argv[1] in ('-h', '--help'):
    print(__doc__.strip())
    raise SystemExit(0)
if len(sys.argv) != 4:
    print(USAGE, file=sys.stderr)
    raise SystemExit(2)
KERNEL, LISTING, TC = sys.argv[1:4]
NAMES = ['PRC_SET_FDOBJ', 'PRC_READ', 'PRC_WRITE', 'PRC_CLOSE', 'PRC_INC_OBJ_A',
         'PRC_PTY_OPEN', 'PRC_GET_FDOBJ',
         'OFT_TYPE', 'OFT_PIPE', 'OFT_REFCNT',
         'K_FD_BMAP', 'PTY_MREF', 'PTY_SREF',
         'K_RESULT', 'K_RESULT_ERR', 'K_CURPID', 'K_CURBANK',
         'K_PARMLO', 'K_PARMHI', 'P_FD', 'P_PID', 'P_TMP2', 'P_OBJ',
         'FD_PTYM0', 'FD_PTYS0', 'ERR_INVAL', 'ERR_AGAIN',
         'CPILC_SRC', 'CPILC_SRC_END']

emu = shutil.which('a2emu65')
if not emu:
    sys.exit('check-direct-ksock-abi: a2emu65 required')
text = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    m = re.search(r'^\s*' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-ksock-abi: %s not in the listing' % n)
    sym[n] = int(m[1], 16)

build = os.path.dirname(KERNEL)
OBJ = os.path.join(os.path.dirname(os.path.dirname(build)), 'obj')

# aux0 image at $0400..$06FF: parm blocks at $0400..$041F, buffers at $0500+
AUX = bytearray(0x300)
def put(addr, data):
    AUX[addr - 0x400:addr - 0x400 + len(data)] = data
def rwblk(ref, bufaddr, req):
    # nonblock (bit 15 of the request): a PTY-master detour must not sleep
    return bytes([8, ref, bufaddr & 0xFF, bufaddr >> 8, req & 0xFF, 0x80 | (req >> 8), 0, 0])
put(0x400, rwblk(3, 0x500, 4))            # READ fd3
put(0x408, rwblk(3, 0x510, 4))            # WRITE fd3
put(0x410, bytes([0, 3]))                 # CLOSE fd3
put(0x500, b'read')                       # read destination
put(0x510, b'send')                       # write source

HARNESS = r'''
.setcpu "65C02"
RES    = $0800
LOGN   = $0820
LOGO   = $0821
LOGH   = $0829
PARMS  = $0400
start:  sei
        cld
        stz $C008
        stz $C002
        stz $C004
        stz $C000
        stz $C073
        ldx #$FF
        txs
        ldx #0
@cp1:   lda $0600,x
        sta $0100,x
        inx
        cpx #PAGE1_LEN
        bne @cp1
        stz K_CURBANK
        lda #2
        sta K_CURPID
        stz LOGN                    ; the stub call count
        ; -- an OFT_SOCK entry: slot 3, chip socket handle 2
        lda #6                      ; OFT_SOCK (A2-982)
        sta OFT_TYPE+3
        lda #2
        sta OFT_PIPE+3
        lda #1
        sta OFT_REFCNT+3
        ; -- fd 3 -> that entry
        lda #2
        sta P_PID
        lda #3
        sta P_FD
        lda #3
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        ; -- READ fd3: the hook, not the PTY master arm
        lda #$00
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        lda K_RESULT_ERR
        sta RES+0
        lda LOGN
        sta RES+1
        lda LOGO
        sta RES+2
        lda LOGH
        sta RES+3
        ; -- WRITE fd3
        lda #$08
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_WRITE
        lda K_RESULT_ERR
        sta RES+4
        lda LOGN
        sta RES+5
        lda LOGO+1
        sta RES+6
        lda LOGH+1
        sta RES+7
        ; -- close the socket: the OFT slot and the fd bit must go
        lda #$10
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_CLOSE
        lda K_RESULT_ERR
        sta RES+8
        lda OFT_TYPE+3
        sta RES+9
        lda K_FD_BMAP+2
        sta RES+10
        lda LOGN
        sta RES+11
        lda LOGO+2
        sta RES+12
        ; -- a real PTY pair; INC_OBJ_A on a SOCKET must not touch it
        lda #FD_PTYM0
        jsr PRC_PTY_OPEN
        sta RES+16                  ; the master entry
        lda #FD_PTYS0
        jsr PRC_PTY_OPEN
        sta RES+17
        ldx #0
        lda PTY_MREF,x
        sta RES+18
        lda PTY_SREF,x
        sta RES+19
        ; -- recreate the socket entry (the close above freed it)
        lda #6
        sta OFT_TYPE+3
        lda #2
        sta OFT_PIPE+3
        lda #1
        sta OFT_REFCNT+3
        lda #3
        jsr PRC_INC_OBJ_A           ; the socket, not a PTY end
        lda OFT_REFCNT+3
        sta RES+20
        ldx #0
        lda PTY_MREF,x
        sta RES+21
        lda PTY_SREF,x
        sta RES+22
        ; -- and the real master end still moves PTY_MREF
        lda RES+16
        jsr PRC_INC_OBJ_A
        ldx #0
        lda PTY_MREF,x
        sta RES+23
        lda PTY_SREF,x
        sta RES+24
        .export halt
halt:   jmp halt

; The staged driver hook ($E0FE) points here. A = operation, X = handle.
        .export stub
stub:   pha
        txa
        ldy LOGN
        cpy #8
        bcs @full
        sta LOGH,y
        pla
        sta LOGO,y
        inc LOGN
        clc
        rts
@full:  pla
        clc
        rts
'''


def main():
    kernel = open(KERNEL, 'rb').read()
    page1 = kernel[sym['CPILC_SRC'] - 0x2000:sym['CPILC_SRC_END'] - 0x2000]
    with tempfile.TemporaryDirectory() as tmp:
        def path(n):
            return os.path.join(tmp, n)
        src = ['.setcpu "65C02"']
        for n in NAMES:
            src.append('%s = $%04X' % (n, sym[n]))
        src.append('PAGE1_LEN = %d' % len(page1))
        open(path('h.s'), 'w').write('\n'.join(src) + '\n' + HARNESS)
        open(path('h.cfg'), 'w').write(
            'MEMORY { M: start=$0300, size=$300, file="%O.code"; }\n'
            'SEGMENTS { CODE: load=M, type=rw; }\n')
        r = subprocess.run([os.path.join(TC, 'ca65'), '-o', path('h.o'), path('h.s')],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit('check-direct-ksock-abi: fixture did not assemble:\n' + r.stderr[-1500:])
        r = subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o',
                            path('h.bin'), '-Ln', path('h.lbl'), path('h.o')],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit('check-direct-ksock-abi: fixture did not link:\n' + r.stderr[-1000:])
        labels = dict((m[2], int(m[1], 16)) for m in
                      re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
        copyin = bytearray(open(os.path.join(OBJ, 'copyin.page'), 'rb').read())
        copyin[0xFE] = labels['stub'] & 0xFF    # $E0FE, the socket hook
        copyin[0xFF] = labels['stub'] >> 8
        open(path('copyin'), 'wb').write(copyin)
        open(path('bank1'), 'wb').write(open(os.path.join(OBJ, 'bank1.bin'), 'rb').read())
        open(path('page1'), 'wb').write(page1)
        open(path('aux'), 'wb').write(AUX)
        open(path('pcb'), 'wb').write(bytes(49 * 16))
        open(path('annex'), 'wb').write(bytes(96))
        args = [emu, '--lc-ram',
                '--load', 'main:0x2000:' + KERNEL,
                '--load', 'main:0x1300:' + os.path.join(build, 'MAUXPLAY_LSEG'),
                '--load', 'lcb2:0xD000:' + os.path.join(build, 'MAUXPLAY_LSEG2'),
                '--load', 'lcb2:0xD400:' + os.path.join(build, 'MAUXPLAY_KSEG'),
                '--load', 'lcb1:0xD000:' + path('bank1'),
                '--load', 'lchi:0xE000:' + path('copyin'),
                '--load', 'main:0x0600:' + path('page1'),
                '--load', 'main:0x0300:' + path('h.bin.code'),
                '--load', 'aux0:0x0400:' + path('aux'),
                '--load', 'aux0:0x0800:' + path('pcb'),
                '--load', 'aux0:0x7500:' + path('annex'),
                '--pc', '0x0300', '--halt-pc', '0x%04X' % labels['halt'],
                '--max-cycles', '4000000',
                '--dump', 'main:0x0800:64', '--dump', 'aux0:0x0400:768']
        r = subprocess.run(args, capture_output=True, text=True, timeout=120)
        m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
        a = re.search(r'(?m)^aux0:\$0400:((?: [0-9A-F]{2})+)', r.stdout)
        if not m or not a:
            sys.exit('check-direct-ksock-abi: a2emu65 did not halt:\n' +
                     r.stdout[-1000:] + r.stderr[-400:])
        res = bytes.fromhex(m[1])
        aux = bytes.fromhex(a[1])
        def blk(addr):
            o = addr - 0x400
            return aux[o:o + 8]
        checks = bad = 0
        def check(ok, what):
            nonlocal checks, bad
            checks += 1
            if not ok:
                bad += 1
                print('  BAD ' + what)
        check(res[1] == 1 and res[2] == 2 and res[3] == 2 and res[0] == 0,
              'socket READ reaches the hook (calls %d op %d handle %d err %02X)' %
              (res[1], res[2], res[3], res[0]))
        check(res[5] == 2 and res[6] == 3 and res[7] == 2 and res[4] == 0,
              'socket WRITE reaches the hook (calls %d op %d handle %d err %02X)' %
              (res[5], res[6], res[7], res[4]))
        check(blk(0x400)[6] == 4 and blk(0x408)[6] == 4,
              'trans counts are the moved bytes (R %d W %d)' % (blk(0x400)[6], blk(0x408)[6]))
        check(res[8] == 0 and res[9] == 0, 'close frees the OFT entry (err %02X type %02X)' % (res[8], res[9]))
        check(res[10] == 0, 'close frees the fd bit (bmap %02X, want 0)' % res[10])
        check(res[11] == 3 and res[12] == 4, 'close reaches the hook (calls %d op %d)' % (res[11], res[12]))
        check(res[18] == 1 and res[19] == 1, 'pty pair opens with 1/1 refs (M %d S %d)' % (res[18], res[19]))
        check(res[20] == 2, 'socket INC_OBJ_A takes only its OFT ref (refcnt %d)' % res[20])
        check(res[21] == res[18] and res[22] == res[19],
              'socket INC_OBJ_A leaves PTY refs alone (M %d S %d)' % (res[21], res[22]))
        check(res[23] == res[18] + 1 and res[24] == res[19],
              'the master end still moves PTY_MREF (M %d S %d)' % (res[23], res[24]))
    print('check-direct-ksock-abi: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
