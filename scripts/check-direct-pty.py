#!/usr/bin/env python3
"""A2-1381: kernel PTYs (/dev/pty0..3 + /dev/ptym0..3) in a2emu65.

usage: check-direct-pty.py KERNEL LISTING TOOLCHAIN_BIN

Loads the direct kernel + KSEG + LSEG/LSEG2 + bank1 island +
COPYIN_LC into a2emu65 and drives the real syscall bodies with a
fabricated caller (pid 2, caller bank = aux 0; parm blocks and
buffers in aux0 $0400-$06FF):

  * PRC_PTY_OPEN (island) allocates the pair; a bad handle refuses; a
    second open of the SAME direction refuses ERR_AGAIN (A2-1533: the
    one-end-per-direction rule pty_open_any's busy walk rests on);
  * fd 0 = slave, fd 1 = master (PRC_SET_FDOBJ);
  * FDSTAT (island B1_FDSTAT) answers FD_PTYS0/FD_PTYM0 (isatty);
  * TTYGEO on the slave reports 80x24;
  * master writes run the canonical discipline: plain line +
    echo, erase editing, ^D EOF at an empty line, ^D commit
    mid-line, raw mode (-ICANON) passes bytes, -echo stays silent;
  * TCSETFG on fd 0 (the slave) names pid 5 (fabricated PCB,
    parent 2, DFL disposition); ^C from the master kills it with
    wait status $82;
  * close(master) makes the slave read EOF; close(slave) frees
    the pair (PTY_S2M[0] back to 0);
  * A2-3525 (a second run): master writes that fill M2S. With bit 15
    of the count set (O_NONBLOCK) a write takes what fits (short
    count) and a full ring answers EAGAIN, consuming nothing; without
    it a full ring still sleeps on the pipe's write channel. The
    island's jmp into NB_BLCK (LSEG, main RAM) is executed for real.

Plus a host C test of the SDK pty_open_pair() argument and error
paths (mock open/close). No MAME.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

USAGE = 'usage: check-direct-pty.py KERNEL LISTING TOOLCHAIN_BIN'
if len(sys.argv) == 2 and sys.argv[1] in ('-h', '--help'):
    print(__doc__.strip())
    raise SystemExit(0)
if len(sys.argv) != 4:
    print(USAGE, file=sys.stderr)
    raise SystemExit(2)
KERNEL, LISTING, TC = sys.argv[1:4]
NAMES = ['PRC_PTY_OPEN', 'PRC_SET_FDOBJ', 'B1_CALL', 'PRC_TTYGEO',
         'PRC_TTYMODE', 'PRC_TCSETFG', 'PRC_READ', 'PRC_WRITE',
         'PRC_CLOSE', 'PCB_PTR_FOR', 'PCB_RD_FIELDS', 'K_PCB_SCRATCH',
         'K_RESULT', 'K_RESULT_ERR', 'K_CURPID', 'K_CURBANK',
         'K_PARMLO', 'K_PARMHI', 'P_FD', 'P_PID', 'P_TMP2',
         'CPILC_SRC', 'CPILC_SRC_END', 'PTY_S2M', 'ERR_INVAL', 'ERR_AGAIN',
         'FD_PTYM0', 'FD_PTYS0', 'FD_PTYS1', 'B1_DUP2', 'OFT_REFCNT', 'PTY_MREF', 'PTY_SREF',
         'PRC_POLL', 'POLL_INIT', 'OFT_TYPE', 'OFT_PIPE', 'PRC_INC_OBJ_A',
         'NB_BLCK', 'PRC_BLCK_RTRY', 'PTY_M2S', 'PIPE_BYTES', 'PIPE_WR_CHAN']

emu = shutil.which('a2emu65')
if not emu:
    sys.exit('check-direct-pty: a2emu65 required')
text = open(LISTING, errors='replace').read()
sym = {}
for n in NAMES:
    m = re.search(r'^\s*' + n + r'\s+=\s+\$([0-9A-F]+)\s*$', text, re.M)
    if not m:
        sys.exit('check-direct-pty: %s not in the listing' % n)
    sym[n] = int(m[1], 16)

build = os.path.dirname(KERNEL)
OBJ = os.path.join(os.path.dirname(os.path.dirname(build)), 'obj')

# aux0 image at $0400..$06FF: parm blocks, then buffers
AUX = bytearray(0x300)
def put(addr, data):
    AUX[addr - 0x400:addr - 0x400 + len(data)] = data
def rdblk(ref, bufaddr, req):
    return bytes([8, ref, bufaddr & 0xFF, bufaddr >> 8, req, 0, 0, 0])
put(0x400, bytes([1]))                    # FDSTAT parm (fd patched live)
put(0x408, bytes([0xF0, 0x05, 1]))        # TTYGEO buf=$05F0 fd=1
put(0x410, bytes([1, 4]))                 # TTYMODE fd1 OPOST (raw)
put(0x418, bytes([1, 5]))                 # TTYMODE fd1 ICANON|OPOST
put(0x420, bytes([1, 7]))                 # TTYMODE fd1 cooked
put(0x428, bytes([1, 5, 0, 0]))           # TCSETFG count1 pid5
put(0x430, rdblk(0, 0x530, 16))           # R_S1 slave read
put(0x438, rdblk(1, 0x540, 16))           # R_M1 master read (echo)
put(0x440, rdblk(0, 0x550, 16))           # R_S2 slave read
put(0x448, rdblk(1, 0x560, 16))           # R_M2 master read (echo)
put(0x450, rdblk(0, 0x570, 16))           # R_S3 slave read (^D commit)
put(0x458, rdblk(0, 0x580, 16))           # R_S4 slave read (^D EOF)
put(0x460, rdblk(0, 0x590, 16))           # R_S5 slave read (post-close EOF)
put(0x468, bytes([0, 1]))                 # CLOSE fd1 (master): fd=parm[MLI_REF=1]
put(0x470, bytes([0, 0]))                 # CLOSE fd0 (slave)
put(0x480, bytes([0, 7]))                 # A2-1395: TTYMODE fd0 (slave) cooked
put(0x478, bytes([0]))                    # FDSTAT2 parm fd=0
put(0x500, b'hi\x8d')                       # W1 data
put(0x510, b'ab\x7fc\x8d')                  # W2 data (erase)
put(0x520, b'\x04')                       # W3 ^D
put(0x521, b'xy')                         # W4 data
put(0x523, b'\x04')                       # W5 ^D
put(0x524, b'zz')                         # W6 data (raw)
put(0x526, b'q\x8d')                        # W7 data (-echo)
put(0x528, b'out!')                       # SW slave output
put(0x52C, b'\x03')                       # W8 ^C
put(0x600, rdblk(1, 0x500, 3))            # W1
put(0x608, rdblk(1, 0x510, 5))            # W2
put(0x610, rdblk(1, 0x520, 1))            # W3
put(0x618, rdblk(1, 0x521, 2))            # W4
put(0x620, rdblk(1, 0x523, 1))            # W5
put(0x628, rdblk(1, 0x524, 2))            # W6
put(0x630, rdblk(1, 0x526, 2))            # W7
put(0x638, rdblk(0, 0x528, 4))            # SW
put(0x640, rdblk(1, 0x52C, 1))            # W8
put(0x6F0, rdblk(0, 0x5A0, 16))           # R_RAW slave read (raw test)
put(0x490, bytes([2, 7]))                 # A2-1395: TTYMODE fd2 (slave-first pair) cooked
put(0x4A0, bytes([0, 2]))                 # A2-1395: CLOSE fd2 (the only end)
put(0x4A8, bytes([2, 3]))                 # A2-1410: DUP2 fd2 -> fd3 (the spawn fd-action shape)
put(0x4B8, bytes([2, 0, 0, 0, 0]))        # A2-1399: POLL mask=fd1(master), no deadline
put(0x6F8, rdblk(1, 0x5B0, 16))           # R_M3 master read (-echo test)
put(0x6E8, rdblk(1, 0x5C0, 16))           # R_MD drain read (W4 echo)

HARNESS = r'''
.setcpu "65C02"
RES    = $0800
BANK1S = $C08B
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
        jsr POLL_INIT                  ;A2-1399: PRC_POLL jmps (K_POLL_SYS)
        lda #2
        sta K_CURPID
        ; -- open master, then slave (pair 0)
        lda #FD_PTYM0
        jsr PRC_PTY_OPEN
        sta RES+0
        lda K_RESULT_ERR
        sta RES+1
        lda #FD_PTYS0
        jsr PRC_PTY_OPEN
        sta RES+2
        lda K_RESULT_ERR
        sta RES+3
        ; -- bad handle $8E refuses ERR_INVAL
        ; -- A2-1533: a second master, then a second slave, is busy
        ; -- (K_RESULT carries the error code on the failure path)
        lda #FD_PTYM0
        jsr PRC_PTY_OPEN
        lda K_RESULT
        sta RES+44
        lda #FD_PTYS0
        jsr PRC_PTY_OPEN
        lda K_RESULT
        sta RES+45
        ; -- bad handle $8E refuses ERR_INVAL
        lda #$8E
        jsr PRC_PTY_OPEN
        lda K_RESULT
        sta RES+4
        lda K_RESULT_ERR
        sta RES+5
        ; -- fd0 = slave oft (RES+2), fd1 = master oft (RES+0)
        lda #2
        sta P_PID
        stz P_FD
        lda RES+2
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        lda #1
        sta P_FD
        lda RES+0
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        ; -- FDSTAT fd1 (master) then fd0 (slave) via the island
        lda #<PARMS
        sta K_PARMLO
        lda #>PARMS
        sta K_PARMHI
        jsr B1_CALL
        .word $D006
        lda K_RESULT
        sta RES+6
        lda K_RESULT_ERR
        sta RES+7
        lda #$78
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr B1_CALL
        .word $D006
        lda K_RESULT
        sta RES+8
        lda K_RESULT_ERR
        sta RES+9
        ; -- TTYGEO slave -> buf $05F0
        lda #$08
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TTYGEO
        lda K_RESULT_ERR
        sta RES+10
        ; -- W1 "hi\r" from master; slave reads it; master reads echo
        lda #$00
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$30
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        lda #$38
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        ; -- W2 erase line; slave + echo reads
        lda #$08
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$40
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        lda #$48
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        ; -- W3 ^D at empty line; slave read is the one-shot EOF
        lda #$10
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$58
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        ; -- W4 "xy" + W5 ^D commits mid-line; slave reads "xy"
        lda #$18
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$20
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$50
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        ; -- drain the W4 echo from the master side
        lda #$E8
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_READ
        ; -- raw mode: MODE @410, W6 "zz" readable with no newline
        lda #$10
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TTYMODE
        lda K_RESULT
        sta RES+14
        lda #$28
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$F0
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_READ
        ; -- -echo canonical: MODE @418, W7 "q\r"; slave writes
        ; -- "out!"; master reads exactly "out!"
        lda #$18
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TTYMODE
        lda K_RESULT
        sta RES+15
        lda #$30
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #$38
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        ; -- A2-1399: the slave just wrote "out!"; POLLIN on the MASTER
        ; -- (fd1) must be true before any read -- the readiness an
        ; -- a2xterm-style poll/read loop depends on
        lda #$B8
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_POLL
        lda K_RESULT
        sta RES+42
        lda K_RESULT_ERR
        sta RES+43
        lda #$F8
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_READ
        ; -- A2-1395: the SLAVE fd path msh's tty_raw() uses (it sets
        ; -- fd 0). Set cooked through fd0; the next MASTER call must
        ; -- see the slave's mode (the pair owns one discipline).
        lda #$80
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TTYMODE
        lda K_RESULT
        sta RES+25
        lda K_RESULT_ERR
        sta RES+26
        lda #$28
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TCSETFG
        lda K_RESULT_ERR
        sta RES+16
        ; -- W8 ^C from the master: pid 5 dies, status $82
        lda #$40
        sta K_PARMLO
        lda #$06
        sta K_PARMHI
        jsr PRC_WRITE
        lda #5
        jsr PCB_PTR_FOR
        lda #1
        ldx #1
        jsr PCB_RD_FIELDS
        lda K_PCB_SCRATCH
        sta RES+17
        lda #5
        jsr PCB_PTR_FOR
        lda #6
        ldx #1
        jsr PCB_RD_FIELDS
        lda K_PCB_SCRATCH
        sta RES+18
        ; -- close master; slave reads EOF; close slave frees pair
        lda #$68
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_CLOSE
        lda K_RESULT_ERR
        sta RES+19
        lda #$60
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_READ
        lda K_RESULT_ERR
        sta RES+20
        lda #$70
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_CLOSE
        lda K_RESULT_ERR
        sta RES+21
        ldx #0
        lda PTY_S2M,x
        sta RES+22
        lda PTY_S2M+1,x
        sta RES+23
        ; -- A2-1410: the SPAWN fd-action shape -- open a slave end, dup it
        ; -- (the child's copy), close the parent's own copy: the pair's
        ; -- PTY_SREF must still count the dup, or the kernel treats the
        ; -- slave as gone and the master poll/read answers EOF.
        lda #FD_PTYS1
        jsr PRC_PTY_OPEN
        sta RES+29
        lda #2
        sta P_FD
        lda RES+29
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        ldx #1
        lda PTY_SREF,x
        sta RES+31
        lda #$A8
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr B1_CALL
        .word B1_DUP2
        ldx RES+29
        lda OFT_REFCNT,x
        sta RES+37
        ldx RES+29
        lda OFT_TYPE,x
        sta RES+40
        lda PTY_MREF+1
        sta RES+39
        ldx #1
        lda PTY_SREF,x
        sta RES+33
        lda RES+29
        jsr PRC_INC_OBJ_A
        ldx #1
        lda PTY_SREF,x
        sta RES+42
        lda PTY_MREF,x
        sta RES+43
        lda #$A0
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_CLOSE
        ldx #1
        lda PTY_SREF,x
        sta RES+35
        lda PTY_MREF,x
        sta RES+36
        .export halt
halt:   jmp halt
'''

# A2-3525: the M2S backpressure run. PRC_BLCK_RTRY is patched to a
# recorder that returns, so "would sleep" is observable without a
# scheduler. FILL/MORE avoid ^C and ^D; the pair is in raw mode.
FILL = bytes(0x20 + i % 95 for i in range(300))
MORE = bytes(0x20 + (i * 7 + 3) % 95 for i in range(200))
NB = 0x8000
# (name, fd (0 slave, 1 master), buffer, request)
CALLS = [
    ('nb_fill', 1, 0x1000, NB | 300),     # empty ring: short at 255
    ('nb_full', 1, 0x1200, NB | 16),      # full: EAGAIN
    ('rd_100', 0, 0x1400, 100),
    ('nb_part', 1, 0x1200, NB | 200),     # 100 free: short
    ('rd_all', 0, 0x1500, 255),
    ('bl_fill', 1, 0x1000, 200),          # blocking, room
    ('bl_part', 1, 0x1200, 100),          # blocking, 55 free: short
    ('bl_full', 1, 0x1200, 16),           # blocking, full: sleeps
    ('rd_end', 0, 0x1600, 255),
]

def backpressure_harness():
    body = []
    for i, (_, fd, _, _) in enumerate(CALLS):
        body.append('        lda #$%02X\n        ldx #%d\n        jsr %s\n'
                    % (i * 8, i * 4, 'wr' if fd else 'rd'))
    return r'''
.setcpu "65C02"
RES    = $0800
TRAPS  = $0880                         ; count, then the last channel
SLOT   = $0882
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
        sta P_PID
        stz TRAPS
        stz TRAPS+1
        lda #$4C                       ; jmp trap over PRC_BLCK_RTRY
        sta PRC_BLCK_RTRY
        lda #<trap
        sta PRC_BLCK_RTRY+1
        lda #>trap
        sta PRC_BLCK_RTRY+2
        lda #FD_PTYM0
        jsr PRC_PTY_OPEN
        sta RES+$70
        lda #FD_PTYS0
        jsr PRC_PTY_OPEN
        sta RES+$71
        stz P_FD
        lda RES+$71
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        lda #1
        sta P_FD
        lda RES+$70
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        lda #$80                       ; TTYMODE fd1 raw, no echo
        sta K_PARMLO
        lda #$04
        sta K_PARMHI
        jsr PRC_TTYMODE
        ldx PTY_M2S
        stx RES+$72
''' + ''.join(body) + r'''        .export halt
halt:   jmp halt
wr:     jsr setup
        jsr PRC_WRITE
        jmp record
rd:     jsr setup
        jsr PRC_READ
        jmp record
setup:  sta K_PARMLO                   ; A = block, X = result slot
        lda #$04
        sta K_PARMHI
        stx SLOT
        stz K_RESULT
        stz K_RESULT_ERR
        rts
record: ldx SLOT
        lda K_RESULT
        sta RES+0,x
        lda K_RESULT_ERR
        sta RES+1,x
        ldy PTY_M2S
        lda PIPE_BYTES,y
        sta RES+2,x
        lda TRAPS
        sta RES+3,x
        rts
trap:   sta TRAPS+1
        inc TRAPS
        rts
'''

def backpressure(sym, check, assemble, emulate):
    aux = bytearray(0x100)
    for i, (_, fd, buf, req) in enumerate(CALLS):
        aux[i * 8:i * 8 + 8] = bytes([8, fd, buf & 0xFF, buf >> 8,
                                      req & 0xFF, req >> 8, 0, 0])
    aux[0x80:0x82] = bytes([1, 4])
    data = bytearray(0x700)
    data[0:len(FILL)] = FILL
    data[0x200:0x200 + len(MORE)] = MORE
    harness, halt = assemble('bp', backpressure_harness())
    mem = emulate(harness, halt, [('aux0:0x0400', 'bp.aux', aux),
                                  ('aux0:0x1000', 'bp.data', data)],
                  [('main:0x0800', 136), ('aux0:0x0400', 128),
                   ('aux0:0x1400', 0x300)])
    res, parm, got = mem
    r = {}
    for i, (name, _, _, _) in enumerate(CALLS):
        code, err, queued, traps = res[i * 4:i * 4 + 4]
        trans = parm[i * 8 + 6] | parm[i * 8 + 7] << 8
        r[name] = (code, err, queued, traps, trans)
    def state(name):
        return '(result %02X err %d queued %d sleeps %d trans %d)' % r[name]
    def ok(name, queued, trans, traps=0):
        return r[name][1:] == (0, queued, traps, trans)
    check(sym['NB_BLCK'] < 0xC000, 'NB_BLCK in main RAM, reachable from LC bank 1 ($%04X)' % sym['NB_BLCK'])
    check(ok('nb_fill', 255, 255), 'nonblocking write to an empty ring is short at 255 ' + state('nb_fill'))
    check(r['nb_full'] == (sym['ERR_AGAIN'], 1, 255, 0, 0), 'nonblocking write to a full ring: EAGAIN, nothing consumed ' + state('nb_full'))
    check(ok('rd_100', 155, 100) and got[0:100] == FILL[0:100], 'slave reads the first 100 ' + state('rd_100'))
    check(ok('nb_part', 255, 100), 'nonblocking write with 100 free takes 100 ' + state('nb_part'))
    check(ok('rd_all', 0, 255) and got[0x100:0x1FF] == FILL[100:255] + MORE[0:100], 'ring holds old 155 + new 100, none of the refused bytes ' + state('rd_all'))
    check(ok('bl_fill', 200, 200), 'blocking write with room is complete ' + state('bl_fill'))
    check(ok('bl_part', 255, 55), 'blocking write with 55 free is short ' + state('bl_part'))
    check(r['bl_full'] == (0, 0, 255, 1, 0), 'blocking write to a full ring sleeps ' + state('bl_full'))
    chan = sym['PIPE_WR_CHAN'] + res[0x72]
    check(res[0x81] == chan, 'it sleeps on the M2S write channel ($%02X, want $%02X)' % (res[0x81], chan))
    check(ok('rd_end', 0, 255, 1) and got[0x200:0x2FF] == FILL[0:200] + MORE[0:55], 'the sleeping write added nothing ' + state('rd_end'))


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
            sys.exit('check-direct-pty: fixture did not assemble:\n' + r.stderr[-1500:])
        r = subprocess.run([os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o',
                            path('h.bin'), '-Ln', path('h.lbl'), path('h.o')],
                           capture_output=True, text=True)
        if r.returncode:
            sys.exit('check-direct-pty: fixture did not link:\n' + r.stderr[-1000:])
        labels = dict((m[2], int(m[1], 16)) for m in
                      re.finditer(r'al ([0-9A-F]+) \.(\w+)', open(path('h.lbl')).read()))
        open(path('bank1'), 'wb').write(path('bank1') and open(os.path.join(OBJ, 'bank1.bin'), 'rb').read())
        open(path('copyin'), 'wb').write(open(os.path.join(OBJ, 'copyin.page'), 'rb').read())
        open(path('page1'), 'wb').write(page1)
        open(path('aux'), 'wb').write(AUX)
        pcb = bytearray(49 * 16)
        pcb[5 * 16 + 1] = 1     # pid5 RUNNABLE
        pcb[5 * 16 + 4] = 2     # pid5 parent = caller
        open(path('pcb'), 'wb').write(pcb)
        open(path('annex'), 'wb').write(bytes(96))   # SIG_TBL zeros (DFL)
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
                '--dump', 'main:0x0800:48', '--dump', 'aux0:0x0400:768']
        r = subprocess.run(args, capture_output=True, text=True, timeout=120)
        m = re.search(r'(?m)^main:\$0800:((?: [0-9A-F]{2})+)', r.stdout)
        a = re.search(r'(?m)^aux0:\$0400:((?: [0-9A-F]{2})+)', r.stdout)
        if not m or not a:
            sys.exit('check-direct-pty: a2emu65 did not halt:\n' +
                     r.stdout[-1000:] + r.stderr[-400:])
        res = bytes.fromhex(m[1])
        aux = bytes.fromhex(a[1])
        def blk(addr):
            o = addr - 0x400
            return aux[o:o + 8]
        def buf(addr, n):
            o = addr - 0x400
            return aux[o:o + n]
        checks = bad = 0
        def check(ok, what):
            nonlocal checks, bad
            checks += 1
            if not ok:
                bad += 1
                print('  BAD ' + what)
        check(res[1] == 0 and res[3] == 0 and res[0] != res[2], 'pair opens (%s)' % res[0:4].hex())
        check(res[44] == sym['ERR_AGAIN'], 'second master open busy ERR_AGAIN (%02X)' % res[44])
        check(res[45] == sym['ERR_AGAIN'], 'second slave open busy ERR_AGAIN (%02X)' % res[45])
        check(res[4] == sym['ERR_INVAL'] and res[5] == 1, 'bad handle ERR_INVAL (%02X/%02X)' % (res[4], res[5]))
        check(res[6] == sym['FD_PTYM0'] and res[7] == 0, 'fdstat master = FD_PTYM0 (%02X/%02X)' % (res[6], res[7]))
        check(res[8] == sym['FD_PTYS0'] and res[9] == 0, 'fdstat slave = FD_PTYS0 isatty (%02X/%02X)' % (res[8], res[9]))
        check(res[10] == 0 and buf(0x5F0, 2) == bytes([80, 24]), 'ttygeo 80x24 (%s)' % buf(0x5F0, 4).hex())
        check(blk(0x600)[6] == 3 and buf(0x530, 3) == b'hi\x8d', 'canonical line to slave (trans %d buf %r)' % (blk(0x600)[6], buf(0x530, 3)))
        check(blk(0x438)[6] == 3 and buf(0x540, 3) == b'hi\x8d', 'echo to master (trans %d buf %r)' % (blk(0x438)[6], buf(0x540, 3)))
        check(blk(0x608)[6] == 5 and buf(0x550, 3) == b'ac\x8d', 'erase edits line (trans %d buf %r)' % (blk(0x608)[6], buf(0x550, 3)))
        check(blk(0x448)[6] == 7 and buf(0x560, 7) == b'ab\x08 \x08c\x8d', 'erase echo (trans %d buf %r)' % (blk(0x448)[6], buf(0x560, 7)))
        check(blk(0x458)[6] == 0, '^D at empty line = EOF (trans %d)' % blk(0x458)[6])
        check(blk(0x618)[6] == 2 and blk(0x620)[6] == 1 and buf(0x570, 2) == b'xy', '^D commits mid-line (trans %d buf %r)' % (blk(0x450)[6], buf(0x570, 2)))
        check(blk(0x6E8)[6] == 2 and buf(0x5C0, 2) == b'xy', 'W4 echo drained (trans %d buf %r)' % (blk(0x6E8)[6], buf(0x5C0, 2)))
        check(res[14] == 7 and blk(0x628)[6] == 2 and blk(0x6F0)[6] == 2 and buf(0x5A0, 2) == b'zz', 'raw mode passes bytes, old mode 7 (old %d Wtrans %d Rtrans %d buf %r)' % (res[14], blk(0x628)[6], blk(0x6F0)[6], buf(0x5A0, 2)))
        check(res[15] == 4 and blk(0x638)[6] == 4 and blk(0x6F8)[6] == 4 and buf(0x5B0, 4) == b'out!', '-echo silent, slave output clean (old %d Wtrans %d Rtrans %d buf %r)' % (res[15], blk(0x638)[6], blk(0x6F8)[6], buf(0x5B0, 4)))
        check((res[42] & 2) == 2 and res[43] == 0, 'master POLLIN ready after slave write (K_RESULT %02X err %02X; bit1 set)' % (res[42], res[43]))
        check(res[25] == 5 and res[26] == 0, 'slave-fd TTYMODE ok, old mode 5 (old %d err %02X)' % (res[25], res[26]))
        check(res[16] == 0, 'tcsetfg on slave ok (err %02X)' % res[16])
        check(res[17] == 4 and res[18] == 0x82, '^C SIGINT kills fg pid5 $82 (state %d status %02X)' % (res[17], res[18]))
        check(res[19] == 0 and blk(0x460)[6] == 2 and buf(0x590, 2) == b'q\x8d' and res[20] == 0, 'close master: committed line still readable (errs %02X/%02X trans %d buf %r)' % (res[19], res[20], blk(0x460)[6], buf(0x590, 2)))
        check(res[21] == 0 and res[22] == 0 and res[23] == 0, 'close slave frees pair (err %02X S2M %d/%d)' % (res[21], res[22], res[23]))
        check(res[29] < 0x80, 'spawn-shape open ok (obj %02X)' % res[29])
        check(res[31] == 1, 'open leaves SREF 1 (SREF %d)' % res[31])
        check(res[33] == 2, 'dup KEEPS a slave ref: SREF 2 (got %d; refcnt %d oftype %d MREF1 %d)' % (res[33], res[37], res[40], res[39]))
        check(res[35] == 2, 'close of the original leaves SREF 2 (SREF %d)' % res[35])
        check(res[42] == 3 and res[43] == 0, 'direct INC_OBJ_A on the slave: SREF 3 MREF 0 (got SREF %d MREF %d)' % (res[42], res[43]))

        def assemble(stem, source):
            head = ['.setcpu "65C02"']
            head += ['%s = $%04X' % (n, sym[n]) for n in NAMES]
            head.append('PAGE1_LEN = %d' % len(page1))
            open(path(stem + '.s'), 'w').write('\n'.join(head) + '\n' + source)
            for cmd in ([os.path.join(TC, 'ca65'), '-o', path(stem + '.o'), path(stem + '.s')],
                        [os.path.join(TC, 'ld65'), '-C', path('h.cfg'), '-o', path(stem + '.bin'),
                         '-Ln', path(stem + '.lbl'), path(stem + '.o')]):
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode:
                    sys.exit('check-direct-pty: %s did not build:\n%s' % (stem, r.stderr[-1500:]))
            halt = re.search(r'al ([0-9A-F]+) \.halt', open(path(stem + '.lbl')).read())
            return path(stem + '.bin.code'), int(halt[1], 16)

        def emulate(code, halt, loads, dumps):
            # the kernel images of the first run, a new harness and data
            cmd = [emu, '--lc-ram']
            for i in range(0, args.index('--pc'), 1):
                if args[i] == '--load' and not args[i + 1].startswith(('aux0:0x0400:', 'main:0x0300:')):
                    cmd += args[i:i + 2]
            cmd += ['--load', 'main:0x0300:' + code]
            for where, name, blob in loads:
                open(path(name), 'wb').write(blob)
                cmd += ['--load', where + ':' + path(name)]
            cmd += ['--pc', '0x0300', '--halt-pc', '0x%04X' % halt, '--max-cycles', '4000000']
            for where, n in dumps:
                cmd += ['--dump', '%s:%d' % (where, n)]
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            out = []
            for where, _ in dumps:
                region, addr = where.split(':0x')
                m = re.search(r'(?m)^%s:\$%s:((?: [0-9A-F]{2})+)' % (region, addr), r.stdout)
                if not m:
                    sys.exit('check-direct-pty: a2emu65 did not halt:\n' +
                             r.stdout[-1000:] + r.stderr[-400:])
                out.append(bytes.fromhex(m[1]))
            return out

        backpressure(sym, check, assemble, emulate)

    # host C test of the SDK helper (mock open/close)
    host_src = r'''
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
static char seen[2][32]; static int calls;
int pty_open_mock(const char *p, int flags, ...) { (void)flags; strcpy(seen[calls++], p); return calls; }
int pty_close_mock(int fd) { (void)fd; return 0; }
#define _PTY_H 1
#define PTY_PAIRS 4
#define open pty_open_mock
#define close pty_close_mock
#include "PTYC_PATH"
#undef open
#undef close
int main(void) {
    int m = -1, s = -1, bad = 0;
    if (pty_open_pair(4, &m, &s) == 0 || errno != EINVAL) bad++;
    if (pty_open_pair(2, &m, &s) != 0) bad++;
    if (strcmp(seen[0], "/dev/ptym2") || strcmp(seen[1], "/dev/pty2")) bad++;
    if (m != 1 || s != 2) bad++;
    printf("pty sdk host: %s\n", bad ? "FAIL" : "PASS");
    return bad;
}
'''
    with tempfile.TemporaryDirectory() as tmp:
        srcp = os.path.join(tmp, 't.c')
        open(srcp, 'w').write(host_src.replace('PTYC_PATH', os.path.abspath('sdk/maux/common/pty.c')))
        exe = os.path.join(tmp, 't')
        r = subprocess.run(['cc', '-Wall', '-Wextra', '-idirafter', 'sdk/maux/include',
                            '-o', exe, srcp], capture_output=True, text=True)
        if r.returncode:
            print('check-direct-pty: SDK host test did not compile:\n' + r.stderr[-800:])
            bad += 1
        else:
            r = subprocess.run([exe], capture_output=True, text=True)
            print('  ' + r.stdout.strip())
            if r.returncode:
                bad += 1
    checks += 1
    print('check-direct-pty: %s (%d checks)' % ('FAIL' if bad else 'PASS', checks))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
