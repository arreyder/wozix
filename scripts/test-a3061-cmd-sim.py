#!/usr/bin/env python3
"""A2-3061 HOST regression suite: shipped 65C02 /bin/{basename,dirname,pwd,id}.

Drives the actual shipped maux binaries under a2emu65 (65C02 Apple //e
simulator, 0 MAME) through a $FF00 MAUX syscall stub.  No host GNU command is
mocked or used as the executable: the card's /bin/<tool> is extracted with
a2minix and run from $0800; the stub provides only the small MLI subset these
four tools consume (OPEN/READ/CLOSE/WRITE/GETPFX/FDSTAT/SYS_CRED/SYS_EXIT)
over in-memory /etc/passwd, /etc/group, prefix and pipe buffers.

Checks:
  * exact guest bytes (high-bit ASCII, $8D line endings) on stdout/stderr
  * LF/CR/CRLF fixture behavior and no LF/CR output translation
  * fd1 pipe/file/tty (FDSTAT) buffering paths, including >255-byte output
  * exit codes (0 ok, 1 tool error, 2 usage) and fail-closed setup
  * WOZIX_NO_OFFLOAD=1 control cases (none of these tools has an offload path)

Missing binaries/emulator/Merlin are FAIL, never SKIP.  HDV /bin is preferred
and provenance-checked against the freshly built shipped targets when present;
if the card is absent, the same shipped targets under build/ are used.
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = Path(os.environ.get("A2EMU65", str(ROOT / "tools/a2emu65")))
if not EMU.exists():
    EMU = Path(os.environ.get("A2EMU65", "~/wozix/tools/a2emu65"))
MERLIN = ROOT / "toolchains/.install/maux-tools/bin/merlin32"
HDV = Path(os.environ.get("A2_3061_HDV", str(ROOT / "build/disks/maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get("A2_3061_A2MINIX", str(ROOT / "build/tools/a2minix")))
PATCHED = ROOT / "third_party/src/maux-patched/build"
LLVM = ROOT / "build/bin/maux-llvm"
TOOLS = ("basename", "dirname", "pwd", "id")

# In-memory guest layout (state page $BF00; stub at $F880; gate $FF00).
STDIN_ADDR = 0x8E00
PREFIX_ADDR = 0x8F00
PASSWD_BASE = 0xA000
GROUP_BASE = 0xA800
STDOUT_ADDR = 0xC100
STDERR_ADDR = 0xC900
HALT_PC = 0xFFF0

# State page offsets shared with the stub.
ST_EXIT = 0x00
ST_EXITF = 0x01
ST_UIDLO = 0x02
ST_UIDHI = 0x03
ST_GID = 0x04
ST_FD1TYP = 0x05
ST_FD0TYP = 0x06
ST_FD2TYP = 0x07
ST_PFXLEN = 0x08
ST_PFXFAIL = 0x09
ST_LASTCALL = 0x0A
ST_CREDFAIL0 = 0x0B
ST_CREDFAIL1 = 0x0C
ST_CREDFAIL2 = 0x0D
ST_FDTAB = 0x10          # 8 entries * 8 bytes: active,base(2),len(2),off(2),spare
ST_PWDLEN = 0x50
ST_PWDLENH = 0x51
ST_PWDEXIST = 0x52
ST_GRPLEN = 0x54
ST_GRPLENH = 0x55
ST_GRPEXIST = 0x56

STUB_SRC = r"""* stub.s -- $FF00 maux syscall gate for A2-3061 (a2emu65)
* ZP scratch $10-$1F is saved/restored around every call via $CF00.
* State page $BF00; 256-byte output buffers at $C100/$C900.
            org   $F880
ZP_P        equ   $10
ZP_PHI      equ   $11
ZP_B        equ   $12
ZP_BHI      equ   $13
ZP_D        equ   $14
ZP_DHI      equ   $15
ZP_CNT      equ   $16
ZP_CNTHI    equ   $17
ZP_TMP      equ   $18
ZP_FD       equ   $19
ZP_ENT      equ   $1A
ZP_ENTHI    equ   $1B
ZP_SAV      equ   $1C
ZP_SAVHI    equ   $1D
ZP_I        equ   $1E
ZP_J        equ   $1F
HALT        equ   $FFF0

ST_EXIT     equ   $BF00
ST_EXITF    equ   $BF01
ST_UIDLO    equ   $BF02
ST_UIDHI    equ   $BF03
ST_GID      equ   $BF04
ST_FD1TYP   equ   $BF05
ST_FD0TYP   equ   $BF06
ST_FD2TYP   equ   $BF07
ST_PFXLEN   equ   $BF08
ST_PFXFAIL  equ   $BF09
ST_LASTCALL equ   $BF0A
ST_CREDFAIL0 equ  $BF0B
ST_CREDFAIL1 equ  $BF0C
ST_CREDFAIL2 equ  $BF0D
FDTAB       equ   $BF10
ST_PWDLEN   equ   $BF50
ST_PWDLENH  equ   $BF51
ST_PWDEXIST equ   $BF52
ST_GRPLEN   equ   $BF54
ST_GRPLENH  equ   $BF55
ST_GRPEXIST equ   $BF56
PREFIX_ADDR equ   $8F00
PASSWD_BASE equ   $A000
GROUP_BASE  equ   $A800
READ_CAP    equ   255

SAVP        equ   $CF00
SAV_X       equ   $CF20
SAV_Y       equ   $CF21
SAV_CALL    equ   $CF22
SAV_PLO     equ   $CF23
SAV_PHI     equ   $CF24
RETRES      equ   $CF25
RETCF       equ   $CF26

ENTRY       sta   SAV_PLO
            stx   SAV_PHI
            sty   SAV_CALL
            sty   ST_LASTCALL
            stx   SAV_X
            sty   SAV_Y
            ldy   #0
:svlp       lda   $00,y
            sta   SAVP,y
            iny
            cpy   #$20
            bcc   :svlp
            lda   SAV_PLO
            sta   ZP_P
            lda   SAV_PHI
            sta   ZP_PHI
            lda   SAV_CALL
            cmp   #2
            beq   T_EXIT
            cmp   #11
            beq   T_FDSTAT
            cmp   #36
            beq   T_CRED
            cmp   #$C7
            beq   T_GETPFX
            cmp   #$C8
            beq   T_OPEN
            cmp   #$CA
            beq   T_READ
            cmp   #$CB
            beq   T_WRITE
            cmp   #$CC
            beq   T_CLOSE
            lda   #$01
            jmp   FAIL
T_EXIT      jmp   DOEXIT
T_FDSTAT    jmp   DOFDSTAT
T_CRED      jmp   DOCRED
T_GETPFX    jmp   DOGETPFX
T_OPEN      jmp   DOOPEN
T_READ      jmp   DOREAD
T_WRITE     jmp   DOWRITE
T_CLOSE     jmp   DOCLOSE

*-- GETFD: parm+1 fd -> ZP_ENT = FDTAB[fd]; carry set if invalid/inactive.
GETFD       ldy   #1
            lda   (ZP_P),y
            cmp   #8
            bcs   :bad
            jsr   FDPTR_A
            ldy   #0
            lda   (ZP_ENT),y
            beq   :bad
            clc
            rts
:bad        sec
            rts

*-- FDPTR_A: A=fd -> ZP_ENT = &FDTAB[fd].
FDPTR_A     asl   a
            asl   a
            asl   a
            clc
            adc   #<FDTAB
            sta   ZP_ENT
            lda   #>FDTAB
            adc   #0
            sta   ZP_ENTHI
            rts

*-- COPYB: copy ZP_CNT bytes (ZP_B) -> (ZP_D); Y must be 0.
COPYB       ldy   #0
:loop       lda   ZP_CNT
            ora   ZP_CNTHI
            beq   :done
            lda   (ZP_B),y
            sta   (ZP_D),y
            inc   ZP_B
            bne   :s1
            inc   ZP_BHI
:s1         inc   ZP_D
            bne   :s2
            inc   ZP_DHI
:s2         lda   ZP_CNT
            bne   :s3
            dec   ZP_CNTHI
:s3         dec   ZP_CNT
            bra   :loop
:done       rts

*-- SYS_EXIT (2): parm+0 status; record and halt.
DOEXIT      ldy   #0
            lda   (ZP_P),y
            sta   ST_EXIT
            lda   #1
            sta   ST_EXITF
            ldy   #0
:rsvlp      lda   SAVP,y
            sta   $00,y
            iny
            cpy   #$20
            bcc   :rsvlp
            ldx   SAV_X
            ldy   SAV_Y
            jmp   HALT

*-- SYS_FDSTAT (11): parm+0 fd -> A = FDST_* tag.
DOFDSTAT    ldy   #0
            lda   (ZP_P),y
            cmp   #0
            beq   :f0
            cmp   #1
            beq   :f1
            cmp   #2
            beq   :f2
            cmp   #8
            bcs   :bad
            jsr   FDPTR_A
            ldy   #0
            lda   (ZP_ENT),y
            beq   :bad
            lda   #3
            jmp   OKA
:f0         lda   ST_FD0TYP
            bne   :ret
            lda   #1
            jmp   OKA
:f1         lda   ST_FD1TYP
            bne   :ret
            lda   #2
            jmp   OKA
:f2         lda   ST_FD2TYP
            bne   :ret
            lda   #$80
:ret        jmp   OKA
:bad        lda   #$01
            jmp   FAIL

*-- SYS_CRED (36): parm+0 op 0=uidlo 1=uidhi 2=gid -> A = value.
*-- Per-op failure injection (A2-3519): ST_CREDFAILn non-zero -> error.
DOCRED      ldy   #0
            lda   (ZP_P),y
            cmp   #0
            beq   :op0
            cmp   #1
            beq   :op1
            cmp   #2
            beq   :op2
            lda   #$01
            jmp   FAIL
:op0        lda   ST_CREDFAIL0
            bne   :fail
            lda   ST_UIDLO
            jmp   OKA
:op1        lda   ST_CREDFAIL1
            bne   :fail
            lda   ST_UIDHI
            jmp   OKA
:op2        lda   ST_CREDFAIL2
            bne   :fail
            lda   ST_GID
            jmp   OKA
:fail       lda   #$01
            jmp   FAIL

*-- GETPFX ($C7): parm {1, bufptr} -> write count + low-ASCII prefix.
DOGETPFX    lda   ST_PFXFAIL
            beq   :ok
            lda   #$01
            jmp   FAIL
:ok         ldy   #1
            lda   (ZP_P),y
            sta   ZP_B
            iny
            lda   (ZP_P),y
            sta   ZP_BHI
            ldy   #0
            lda   ST_PFXLEN
            sta   (ZP_B),y
            beq   :done
            ldy   #1
            ldx   #0
:lp         lda   PREFIX_ADDR,x
            sta   (ZP_B),y
            inx
            iny
            cpx   ST_PFXLEN
            bcc   :lp
:done       jmp   OK0

*-- OPEN ($C8): parm {3, pathptr(2), iobuf(2), refout}; match PASSWD/GROUP.
DOOPEN      ldy   #1
            lda   (ZP_P),y
            sta   ZP_B
            iny
            lda   (ZP_P),y
            sta   ZP_BHI
            ldy   #0
            lda   (ZP_B),y
            sta   ZP_CNT
            beq   :miss1
            cmp   #65
            bcc   :lenok
:miss1      jmp   :miss
:lenok
* find start index of final component (1..len+1)
            lda   #1
            sta   ZP_I
            ldy   #1
:scan       tya
            cmp   ZP_CNT
            beq   :dochar
            bcs   :scandone
:dochar     lda   (ZP_B),y
            cmp   #$2F
            bne   :nx
            iny
            sty   ZP_I
            bra   :next
:nx         iny
:next       bra   :scan
:scandone   lda   ZP_CNT
            sec
            sbc   ZP_I
            clc
            adc   #1
            sta   ZP_SAV
            bne   :havecomp
            jmp   :miss
:havecomp
* compare 6-char PASSWD
            cmp   #6
            bne   :chkgrp
            ldx   #0
:cmp6       txa
            clc
            adc   ZP_I
            tay
            lda   (ZP_B),y
            jsr   UPPER
            cmp   NAMEPASS,x
            bne   :chkgrp
            inx
            cpx   #6
            bcc   :cmp6
            jmp   :matchpwd
* compare 5-char GROUP
:chkgrp     lda   ZP_SAV
            cmp   #5
            beq   :havelen5
            jmp   :miss
:havelen5   ldx   #0
:cmp5       txa
            clc
            adc   ZP_I
            tay
            lda   (ZP_B),y
            jsr   UPPER
            cmp   NAMEGRP,x
            bne   :bad5
            inx
            cpx   #5
            bcc   :cmp5
            jmp   :matchgrp
:bad5       jmp   :miss
:matchpwd   lda   ST_PWDEXIST
            bne   :havepwd
            jmp   :miss
:havepwd    lda   #<PASSWD_BASE
            sta   ZP_D
            lda   #>PASSWD_BASE
            sta   ZP_DHI
            lda   ST_PWDLEN
            sta   ZP_I
            lda   ST_PWDLENH
            sta   ZP_J
            bra   :findfd
:matchgrp   lda   ST_GRPEXIST
            bne   :havegrp
            jmp   :miss
:havegrp    lda   #<GROUP_BASE
            sta   ZP_D
            lda   #>GROUP_BASE
            sta   ZP_DHI
            lda   ST_GRPLEN
            sta   ZP_I
            lda   ST_GRPLENH
            sta   ZP_J
            bra   :findfd
:miss       lda   #$46
            jmp   FAIL
:findfd     lda   #3
            sta   ZP_TMP
:scanfd     lda   ZP_TMP
            jsr   FDPTR_A
            ldy   #0
            lda   (ZP_ENT),y
            beq   :foundfd
            inc   ZP_TMP
            lda   ZP_TMP
            cmp   #8
            bcc   :scanfd
            lda   #$01
            jmp   FAIL
:foundfd    lda   ZP_TMP
            sta   ZP_FD
            ldy   #0
            lda   #1
            sta   (ZP_ENT),y
            iny
            lda   ZP_D
            sta   (ZP_ENT),y
            iny
            lda   ZP_DHI
            sta   (ZP_ENT),y
            iny
            lda   ZP_I
            sta   (ZP_ENT),y
            iny
            lda   ZP_J
            sta   (ZP_ENT),y
            iny
            lda   #0
            sta   (ZP_ENT),y
            iny
            sta   (ZP_ENT),y
            iny
            sta   (ZP_ENT),y
            ldy   #5
            lda   ZP_FD
            sta   (ZP_P),y
            lda   ZP_FD
            jmp   OKA

UPPER       cmp   #$61
            bcc   :ret
            cmp   #$7B
            bcs   :ret
            and   #$5F
:ret        rts

*-- CLOSE ($CC): parm {1, ref}; mark file fd free (std fds stay active).
DOCLOSE     ldy   #1
            lda   (ZP_P),y
            cmp   #8
            bcs   :ok
            cmp   #3
            bcc   :ok
            jsr   GETFD
            bcs   :ok
            ldy   #0
            lda   #0
            sta   (ZP_ENT),y
:ok         jmp   OK0

*-- WRITE ($CB): parm {4, ref, buf(2), req(2), trans(2)}.
DOWRITE     jsr   GETFD
            bcc   :wgotfd
            jmp   :werr
:wgotfd
* dest = base + off
            ldy   #1
            lda   (ZP_ENT),y
            sta   ZP_D
            iny
            lda   (ZP_ENT),y
            sta   ZP_DHI
            ldy   #5
            lda   (ZP_ENT),y
            clc
            adc   ZP_D
            sta   ZP_D
            iny
            lda   (ZP_ENT),y
            adc   ZP_DHI
            sta   ZP_DHI
* source = parm+2
            ldy   #2
            lda   (ZP_P),y
            sta   ZP_B
            iny
            lda   (ZP_P),y
            sta   ZP_BHI
* req = parm+4
            ldy   #4
            lda   (ZP_P),y
            sta   ZP_CNT
            iny
            lda   (ZP_P),y
            sta   ZP_CNTHI
            lda   ZP_CNT
            sta   ZP_SAV
            lda   ZP_CNTHI
            sta   ZP_SAVHI
            jsr   COPYB
* off += SAV; len = max(len, off)
            lda   ZP_SAV
            ldy   #5
            clc
            adc   (ZP_ENT),y
            sta   (ZP_ENT),y
            lda   ZP_SAVHI
            iny
            adc   (ZP_ENT),y
            sta   (ZP_ENT),y
            ldy   #6
            lda   (ZP_ENT),y
            ldy   #4
            cmp   (ZP_ENT),y
            bcc   :lendone
            bne   :setlen
            ldy   #5
            lda   (ZP_ENT),y
            ldy   #3
            cmp   (ZP_ENT),y
            bcc   :lendone
:setlen     ldy   #5
            lda   (ZP_ENT),y
            ldy   #3
            sta   (ZP_ENT),y
            ldy   #6
            lda   (ZP_ENT),y
            ldy   #4
            sta   (ZP_ENT),y
:lendone    lda   ZP_SAV
            ldy   #6
            sta   (ZP_P),y
            lda   ZP_SAVHI
            iny
            sta   (ZP_P),y
            jmp   OK0
:werr       lda   #$01
            jmp   FAIL

*-- READ ($CA): parm {4, ref, buf(2), req(2), trans(2)}; short reads <=255.
DOREAD      jsr   GETFD
            bcc   :rgotfd
            jmp   :rerr
:rgotfd     ldy   #1
            lda   (ZP_ENT),y
            sta   ZP_B
            iny
            lda   (ZP_ENT),y
            sta   ZP_BHI
            ldy   #5
            lda   (ZP_ENT),y
            clc
            adc   ZP_B
            sta   ZP_B
            iny
            lda   (ZP_ENT),y
            adc   ZP_BHI
            sta   ZP_BHI
            ldy   #2
            lda   (ZP_P),y
            sta   ZP_D
            iny
            lda   (ZP_P),y
            sta   ZP_DHI
            ldy   #4
            lda   (ZP_P),y
            sta   ZP_CNT
            iny
            lda   (ZP_P),y
            sta   ZP_CNTHI
            lda   ZP_CNTHI
            bne   :cap
            lda   ZP_CNT
            cmp   #READ_CAP+1
            bcc   :reqlok
:cap        lda   #READ_CAP
            sta   ZP_CNT
            lda   #0
            sta   ZP_CNTHI
:reqlok
* remain = len - off
            ldy   #3
            lda   (ZP_ENT),y
            sec
            ldy   #5
            sbc   (ZP_ENT),y
            sta   ZP_I
            ldy   #4
            lda   (ZP_ENT),y
            ldy   #6
            sbc   (ZP_ENT),y
            sta   ZP_J
            bcc   :norem
* n = min(req, remain)
            lda   ZP_J
            cmp   ZP_CNTHI
            bcc   :use_rem
            bne   :have_n
            lda   ZP_I
            cmp   ZP_CNT
            bcc   :use_rem
            bra   :have_n
:use_rem    lda   ZP_I
            sta   ZP_CNT
            lda   ZP_J
            sta   ZP_CNTHI
            bra   :have_n
:norem      lda   #0
            sta   ZP_CNT
            sta   ZP_CNTHI
:have_n     lda   ZP_CNT
            sta   ZP_SAV
            lda   ZP_CNTHI
            sta   ZP_SAVHI
            jsr   COPYB
* off += SAV
            lda   ZP_SAV
            ldy   #5
            clc
            adc   (ZP_ENT),y
            sta   (ZP_ENT),y
            lda   ZP_SAVHI
            iny
            adc   (ZP_ENT),y
            sta   (ZP_ENT),y
* trans = SAV
            lda   ZP_SAV
            ldy   #6
            sta   (ZP_P),y
            lda   ZP_SAVHI
            iny
            sta   (ZP_P),y
            jmp   OK0
:rerr       lda   #$01
            jmp   FAIL

NAMEPASS    dfb   $50,$41,$53,$53,$57,$44
NAMEGRP     dfb   $47,$52,$4F,$55,$50

OK0         lda   #0
OKA         sta   RETRES
            lda   #0
            sta   RETCF
            jmp   RETN
FAIL        sta   RETRES
            lda   #1
            sta   RETCF
RETN        ldy   #0
:rsvlp      lda   SAVP,y
            sta   $00,y
            iny
            cpy   #$20
            bcc   :rsvlp
            lda   RETCF
            lsr   a
            ldx   SAV_X
            ldy   SAV_Y
            lda   RETRES
            rts
"""


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def find_bins(work):
    """Shipped binaries only: HDV /bin preferred (provenance-checked vs the
    freshly built shipped targets when present); fallback uses the same shipped
    targets under build/. Missing = FAIL, never SKIP."""
    bins = {}
    expected = {
        "basename": PATCHED / "basename.bin",
        "dirname": PATCHED / "dirname.bin",
        "pwd": PATCHED / "pwd.bin",
        "id": LLVM / "id.bin",
    }
    if HDV.is_file() and A2MINIX.is_file():
        lr = subprocess.run([str(A2MINIX), "ls", str(HDV), "/bin"], capture_output=True)
        listing = lr.stdout.decode("latin-1").split()
        for t in TOOLS:
            if t not in listing:
                fail(f"/bin/{t} missing from HDV /bin listing ({HDV})")
        for t in TOOLS:
            r = subprocess.run([str(A2MINIX), "cat", str(HDV), "/bin/" + t],
                               capture_output=True)
            if r.returncode != 0 or not r.stdout:
                fail(f"a2minix cat /bin/{t} from {HDV} failed rc={r.returncode}")
            exp = expected[t]
            if exp.is_file() and exp.read_bytes() != r.stdout:
                fail(f"card /bin/{t} differs from shipped target {exp} (provenance drift)")
            p = work / (t + ".bin")
            p.write_bytes(r.stdout)
            bins[t] = p
        src = f"HDV {HDV} sha256={sha256_bytes(HDV.read_bytes())}"
    else:
        for t in TOOLS:
            p = expected[t]
            if not p.is_file() or p.stat().st_size == 0:
                fail(f"no shipped {t} target: HDV/a2minix unavailable and {p} missing "
                     f"(build the workstation card or the shipped targets first)")
            bins[t] = p
        src = f"shipped-targets (HDV absent; build targets under {ROOT}/build)"
    print(f"binaries: {src}")
    for t in TOOLS:
        d = bins[t].read_bytes()
        print(f"  /bin/{t}: {len(d)}B md5={hashlib.md5(d).hexdigest()} "
              f"sha256={sha256_bytes(d)}")
    return bins


def build_stub(work):
    if not MERLIN.is_file():
        fail(f"merlin32 not found at {MERLIN}")
    if not EMU.is_file():
        fail(f"a2emu65 not found at {EMU} (set A2EMU65)")
    src = work / "stub.s"
    src.write_text(STUB_SRC)
    r = subprocess.run([str(MERLIN), "stub.s"], cwd=work, capture_output=True, text=True)
    if r.returncode != 0 or not (work / "stub").exists():
        fail("merlin32 assemble of $FF00 stub failed: " + (r.stdout + r.stderr)[-2000:])
    if (work / "stub").stat().st_size > 0x680:
        fail("stub exceeds $F880-$FF00 window (LC collision guard)")
    gate = work / "gate.bin"
    gate.write_bytes(b"\x4c\x80\xf8")   # JMP $F880
    halt = work / "halt.bin"
    halt.write_bytes(b"\x4c\xf0\xff")   # JMP $FFF0
    return work / "stub", gate, halt


class Guest:
    def __init__(self, work, bins, stub, gate, halt):
        self.work, self.bins = work, bins
        self.stub, self.gate, self.halt = stub, gate, halt

    def run(self, tool, args, *, passwd=None, group=None, prefix=b"/",
            prefix_fail=False, uid=0, gid=0, cred_fail_ops=(), fd1_type=0,
            fd0_type=0, fd2_type=0, env=(), max_cycles=40000000):
        """Run one shipped binary. Returns (exit, stdout, stderr, state)."""
        w = self.work
        if not (0 <= uid <= 0xFFFF):
            fail(f"{tool} {args}: uid out of 16-bit range ({uid})")
        if not (0 <= gid <= 0xFF):
            fail(f"{tool} {args}: gid out of SYS_CRED byte range ({gid})")
        argv = [tool] + list(args)
        strs = bytearray()
        off = 0x300
        ptrs, envptrs = [], []
        for a in argv:
            raw = a.encode("latin-1") if isinstance(a, str) else bytes(a)
            if b"\x00" in raw:
                fail(f"{tool} {args}: NUL in argv operand")
            enc = bytes(c | 0x80 for c in raw) + b"\x00"
            ptrs.append(off)
            strs.extend(enc)
            off += len(enc)
        for e in env:
            raw = e.encode("latin-1") if isinstance(e, str) else bytes(e)
            enc = bytes(c | 0x80 for c in raw) + b"\x00"
            envptrs.append(off)
            strs.extend(enc)
            off += len(enc)
        if off > 0x800:
            fail(f"{tool} {args}: argv/env strings exceed $0300-$0800 ({off - 0x300} B)")
        block = 1 + 2 * len(argv)
        hdr = bytearray(block + 1 + 2 * len(env))
        hdr[0] = len(argv)
        for i, p in enumerate(ptrs):
            hdr[1 + 2 * i] = p & 0xFF
            hdr[2 + 2 * i] = p >> 8
        hdr[block] = len(env)
        for j, p in enumerate(envptrs):
            o = block + 1 + 2 * j
            hdr[o] = p & 0xFF
            hdr[o + 1] = p >> 8
        (w / "argv.bin").write_bytes(bytes(hdr))
        (w / "strs.bin").write_bytes(bytes(strs))
        if len(prefix) > 64:
            fail(f"{tool} {args}: prefix > 64 bytes ({len(prefix)})")

        state = bytearray(256)
        state[ST_EXIT] = 0
        state[ST_EXITF] = 0
        state[ST_UIDLO] = uid & 0xFF
        state[ST_UIDHI] = (uid >> 8) & 0xFF
        state[ST_GID] = gid & 0xFF
        state[ST_FD1TYP] = fd1_type
        state[ST_FD0TYP] = fd0_type
        state[ST_FD2TYP] = fd2_type
        state[ST_PFXLEN] = len(prefix) if prefix_fail else len(prefix)
        state[ST_PFXFAIL] = 1 if prefix_fail else 0
        for op in cred_fail_ops:
            if op == 0:
                state[ST_CREDFAIL0] = 1
            elif op == 1:
                state[ST_CREDFAIL1] = 1
            elif op == 2:
                state[ST_CREDFAIL2] = 1
            else:
                fail(f"{tool} {args}: bad cred_fail_ops op {op}")

        def fd(i, base, ln=0):
            o = ST_FDTAB + i * 8
            state[o] = 1
            state[o + 1] = base & 0xFF
            state[o + 2] = base >> 8
            state[o + 3] = ln & 0xFF
            state[o + 4] = ln >> 8
            state[o + 5] = 0
            state[o + 6] = 0
            state[o + 7] = 0
        fd(0, STDIN_ADDR, 0)
        fd(1, STDOUT_ADDR, 0)
        fd(2, STDERR_ADDR, 0)

        loads = []
        if passwd is not None:
            if len(passwd) > 2048:
                fail(f"{tool} {args}: passwd fixture > 2048 B")
            (w / "passwd.bin").write_bytes(passwd)
            state[ST_PWDLEN] = len(passwd) & 0xFF
            state[ST_PWDLENH] = len(passwd) >> 8
            state[ST_PWDEXIST] = 1
            loads.append(f"main:0x{PASSWD_BASE:04X}:{w/'passwd.bin'}")
        if group is not None:
            if len(group) > 1024:
                fail(f"{tool} {args}: group fixture > 1024 B")
            (w / "group.bin").write_bytes(group)
            state[ST_GRPLEN] = len(group) & 0xFF
            state[ST_GRPLENH] = len(group) >> 8
            state[ST_GRPEXIST] = 1
            loads.append(f"main:0x{GROUP_BASE:04X}:{w/'group.bin'}")
        if prefix:
            (w / "prefix.bin").write_bytes(prefix)
            loads.append(f"main:0x{PREFIX_ADDR:04X}:{w/'prefix.bin'}")
        (w / "state.bin").write_bytes(bytes(state))
        loads += [
            f"main:0x0800:{self.bins[tool]}",
            f"main:0x0200:{w/'argv.bin'}",
            f"main:0x0300:{w/'strs.bin'}",
            f"main:0xBF00:{w/'state.bin'}",
            f"rom:0xF880:{self.stub}", f"lchi:0xF880:{self.stub}",
            f"rom:0xFF00:{self.gate}", f"lchi:0xFF00:{self.gate}",
            f"rom:0xFFF0:{self.halt}", f"lchi:0xFFF0:{self.halt}",
        ]
        cmd = [str(EMU)]
        for l in loads:
            cmd += ["--load", l]
        cmd += [
            "--pc", "0x0800", "--halt-pc", f"0x{HALT_PC:04X}", "--lc-ram",
            "--max-cycles", str(max_cycles),
            "--dump", "main:0xBF00:256",
            "--dump", f"main:0x{STDOUT_ADDR:04X}:2048",
            "--dump", f"main:0x{STDERR_ADDR:04X}:512",
        ]
        r = subprocess.run(cmd, capture_output=True, timeout=120)
        out = r.stdout.decode("latin-1")
        dumps = [(int(m.group(1), 16),
                  bytes(int(x, 16) for x in m.group(2).split()))
                 for m in re.finditer(r"main:\$([0-9A-F]{4}):([0-9A-F ]+)", out)]
        halt = re.search(r"HALT=(\S+) cycles=(\d+)", out)
        if len(dumps) < 3 or not halt or halt.group(1) != "HALT_PC":
            last = dumps[0][1][ST_LASTCALL] if dumps else -1
            fail(f"{tool} {args}: no HALT_PC (halt={halt.groups() if halt else None}, "
                 f"dumps={len(dumps)}, lastcall={last:#x}, rc={r.returncode}; "
                 f"{out[-300:]!r})")
        st = dumps[0][1]
        if st[ST_EXITF] != 1:
            fail(f"{tool} {args}: SYS_EXIT never reached "
                 f"(flag={st[ST_EXITF]}, lastcall={st[ST_LASTCALL]:#x})")

        def fdlen(i):
            o = ST_FDTAB + i * 8
            return st[o + 3] | (st[o + 4] << 8)
        l1, l2 = fdlen(1), fdlen(2)
        if l1 > len(dumps[1][1]) or l2 > len(dumps[2][1]):
            fail(f"{tool} {args}: output exceeds dump buffer (stdout={l1}, stderr={l2})")
        return st[ST_EXIT], dumps[1][1][:l1], dumps[2][1][:l2], st


def hi(b):
    raw = b.encode("latin-1") if isinstance(b, str) else bytes(b)
    return bytes(c | 0x80 for c in raw)


def crline(s):
    """liba output: reported text high-bit + $8D terminator."""
    return hi(s) + b"\x8d"


def idtext(s):
    """LLVM-MOS text fd output: LF -> $8D, every byte high-bit set."""
    raw = s.encode("latin-1") if isinstance(s, str) else bytes(s)
    out = bytearray()
    for c in raw:
        out.append(0x8D if c == 0x0A else (c | 0x80))
    return bytes(out)


def idline(s):
    return idtext(s + "\n")


ID_USAGE = idtext("usage: id [-u] [-g] [-G] [-n] [user]\n")


def iderr(user):
    return idtext(f"id: {user}: no such user\n")


def id_cred_err():
    return idtext("id: cannot read credentials\n")


CASES = []


def add(name, tool, args=(), *, passwd=None, group=None, prefix=b"/",
        prefix_fail=False, uid=0, gid=0, cred_fail_ops=(), fd1_type=0,
        fd0_type=0, fd2_type=0, env=(), out=b"", err=b"", exit=0):
    CASES.append(dict(name=name, tool=tool, args=list(args), passwd=passwd,
                      group=group, prefix=prefix, prefix_fail=prefix_fail,
                      uid=uid, gid=gid, cred_fail_ops=tuple(cred_fail_ops),
                      fd1_type=fd1_type, fd0_type=fd0_type,
                      fd2_type=fd2_type, env=tuple(env), out=out, err=err,
                      exit=exit))


# ---------------- fixtures ----------------
PASSWD_STD = (
    b"# fixture /etc/passwd\n"
    b"\n"
    b"root:x:0:0:root:/root:/bin/msh\n"
    b"alice:x:1000:100:Alice A:/home/alice:/bin/msh\n"
    b"bob:x:1001:100:Bobby:/home/bob:/bin/msh\n"
    b"carol:x:1002:101:Carol:/home/carol:/bin/msh\n"
    b"dave:x:1003:102:Dave:/home/dave:/bin/msh\n"
    b"eve:x:1004:103:Eve:/home/eve:/bin/msh\n"
    b"frank:x:1005:104:Frank:/home/frank:/bin/msh\n"
    b"grace:x:1006:105:Grace:/home/grace:/bin/msh\n"
    b"heidi:x:1007:106:Heidi:/home/heidi:/bin/msh\n"
    b"ivan:x:1008:107:Ivan:/home/ivan:/bin/msh\n"
    b"judy:x:1009:108:Judy:/home/judy:/bin/msh\n"
    b"karl:x:1010:109:Karl:/home/karl:/bin/msh\n"
)
GROUP_STD = (
    b"root:x:0:\n"
    b"wheel:x:10:alice,bob\n"
    b"staff:x:20:alice,carol\n"
    b"alicegrp:x:100:alice\n"
    b"games:x:30:bob\n"
    b"dup100:x:100:alice\n"
    b"odd:x:40:alice2,malice\n"
    b"empty:x:50:\n"
)
ALICE_DEF = ("uid=1000(alice) gid=100(alicegrp) "
             "groups=100(alicegrp),10(wheel),20(staff)")
BOB_DEF = ("uid=1001(bob) gid=100(alicegrp) "
           "groups=100(alicegrp),10(wheel),30(games)")

# CR/CRLF/mixed fixtures
PASSWD_CRLF = PASSWD_STD.replace(b"\n", b"\r\n")
PASSWD_CRONLY = (
    b"root:x:0:0:root:/root:/bin/msh\r"
    b"alice:x:1000:100:Alice A:/home/alice:/bin/msh\r"
    b"bob:x:1001:100:Bobby:/home/bob:/bin/msh"
)
PASSWD_MIXED = (
    b"root:x:0:0:root:/root:/bin/msh\n"
    b"bob:x:1001:100:Bobby:/home/bob:/bin/msh\r\n"
    b"\r\n"
    b"carol:x:1002:101:Carol:/home/carol:/bin/msh"
)
PASSWD_NONL = (
    b"root:x:0:0:root:/root:/bin/msh\n"
    b"last:x:1234:234:No NL:/home/last:/bin/msh"
)
GROUP_CRLF = GROUP_STD.replace(b"\n", b"\r\n")
GROUP_TWS = (
    b"root:x:0: \t\r\n"
    b"wheel:x:10:alice,bob \t\r\n"
    b"staff:x:20:alice,carol  \n"
    b"alicegrp:x:100:alice\t\n"
    b"games:x:30:bob \n"
)
PASSWD_TWS = (
    b"# fixture /etc/passwd\n"
    b"root:x:0:0:root:/root:/bin/msh \t\r\n"
    b"alice:x:1000:100:Alice A:/home/alice:/bin/msh  \r\n"
    b"bob:x:1001:100:Bobby:/home/bob:/bin/msh\t\n"
)
GROUP_CRONLY = (
    b"root:x:0:\r"
    b"wheel:x:10:alice,bob\r"
    b"staff:x:20:alice,carol"
)

# malformed-record fixture (all names sort before the valid records)
PASSWD_BAD = (
    b"# comments and malformed records are skipped\n"
    b"\n"
    b"baduid1:x:65536:0:too big:/x:/bin/msh\n"
    b"baduid2:x:abc:0:nonnum:/x:/bin/msh\n"
    b"baduid3:x:0:65536:big gid:/x:/bin/msh\n"
    b"badgid:x:5:xyz:nonnum gid:/x:/bin/msh\n"
    b"short:x:7\n"
    b"empty:x::0:empty uid:/x:/bin/msh\n"
    b"neg:x:-1:0:neg:/x:/bin/msh\n"
    b"space:x: 1:0:space:/x:/bin/msh\n"
    b"ok:x:65535:65535:max:/x:/bin/msh\n"
    b"zero:x:0000:0000:zeros:/x:/bin/msh\n"
)
PASSWD_DUP = (
    b"root:x:0:0:root:/root:/bin/msh\n"
    b"alice:x:1000:100:Alice:/home/alice:/bin/msh\n"
    b"alias:x:1000:100:Alias:/home/alias:/bin/msh\n"
)

# multi-chunk (>255 B reads) and long-record fixtures
PASSWD_LONG = (
    b"# pad\n" * 30 +
    b"longuser:x:1234:234:" + b"G" * 600 + b":/home/longuser:" + b"S" * 600 + b"\n"
    b"afterlong:x:1235:235:After:/home/after:/bin/msh\n"
)
GROUP_LONG = b"# " + b"P" * 520 + b"\n" + b"tailgrp:x:44:alice\n"

# max-group / max-member fixtures
LONG_NAMES = [(f"g{i:02d}_" + "z" * 19)[:23] for i in range(16)]
PASSWD_MANY = b"lg:x:500:500:Long Groups:/home/lg:/bin/msh\n"
GROUP_MANY = b"primarygrp:x:500:lg\n" + b"".join(
    f"{LONG_NAMES[i]}:x:{600 + i}:lg\n".encode() for i in range(16))
PASSWD_MEM = b"mem:x:700:700:Mem:/home/mem:/bin/msh\n"
GROUP_MEM = (
    b"nine:x:701:a,b,c,d,e,f,g,h,mem\n"
    b"ten:x:702:a,b,c,d,e,f,g,mem\n"
)


def build_cases():
    # ---------------- basename ----------------
    add("basename-no-args", "basename", out=b"",
        err=crline("usage: basename string [suffix]"), exit=2)
    add("basename-three-args", "basename", ("a", "b", "c"), out=b"",
        err=crline("usage: basename string [suffix]"), exit=2)
    add("basename-simple", "basename", ("sort",), out=crline("sort"))
    add("basename-trailing-slash", "basename", ("/usr/bin/sort/",), out=crline("sort"))
    add("basename-empty", "basename", ("",), out=b"\x8d")
    add("basename-root", "basename", ("/",), out=crline("/"))
    add("basename-double-slash", "basename", ("//",), out=crline("/"))
    add("basename-triple-slash", "basename", ("///",), out=crline("/"))
    add("basename-dots", "basename", ("a/..",), out=crline(".."))
    add("basename-dot", "basename", ("a/.",), out=crline("."))
    add("basename-inner-multi-slash", "basename", ("//a///b//",), out=crline("b"))
    add("basename-suffix", "basename", ("foo.txt", ".txt"), out=crline("foo"))
    add("basename-suffix-empty", "basename", ("foo.txt", ""), out=crline("foo.txt"))
    add("basename-suffix-identical", "basename", ("foo.txt", "foo.txt"),
        out=crline("foo.txt"))
    add("basename-suffix-longer", "basename", ("foo", ".txtlong"), out=crline("foo"))
    add("basename-suffix-mismatch", "basename", ("foo.txt", ".tx"),
        out=crline("foo.txt"))
    add("basename-suffix-no-dot", "basename", ("foo.txt", "txt"), out=crline("foo."))
    add("basename-suffix-slash", "basename", ("/a/b.c", ".c"), out=crline("b"))
    add("basename-suffix-near-identical", "basename", ("foo.txt", ".foo.txt"),
        out=crline("foo.txt"))
    add("basename-dash-h-operand", "basename", ("-h",), out=crline("-h"))
    add("basename-dashdash-operand", "basename", ("--",), out=crline("--"))
    add("basename-help-operand", "basename", ("--help",), out=crline("--help"))
    add("basename-dashdash-suffix", "basename", ("--", "."), out=crline("--"))
    add("basename-lf-operand", "basename", (b"dir/a\nb",), out=hi(b"a\nb") + b"\x8d")
    add("basename-cr-operand", "basename", (b"dir/a\rb",), out=hi(b"a\rb") + b"\x8d")
    add("basename-crlf-operand", "basename", (b"dir/a\r\nb",),
        out=hi(b"a\r\nb") + b"\x8d")
    add("basename-len95-ok", "basename", ("x" * 95,), out=crline("x" * 95))
    add("basename-len96-too-long", "basename", ("x" * 96,), out=b"",
        err=crline("basename: string too long"), exit=1)
    add("basename-long-input-suffix-trims", "basename", ("x" * 105, "x" * 15),
        out=crline("x" * 90))
    add("basename-fd1-device", "basename", ("/usr/bin/sort/",), fd1_type=0x80,
        out=crline("sort"))
    add("basename-fd1-file", "basename", ("/usr/bin/sort/",), fd1_type=3,
        out=crline("sort"))
    add("basename-env-no-offload", "basename", ("/a/b",),
        env=("WOZIX_NO_OFFLOAD=1",), out=crline("b"))

    # ---------------- dirname ----------------
    add("dirname-no-args", "dirname", out=b"",
        err=crline("usage: dirname string"), exit=2)
    add("dirname-two-args", "dirname", ("a", "b"), out=b"",
        err=crline("usage: dirname string"), exit=2)
    add("dirname-relative", "dirname", ("a/b/c",), out=crline("a/b"))
    add("dirname-file-only", "dirname", ("sort",), out=crline("."))
    add("dirname-empty", "dirname", ("",), out=crline("."))
    add("dirname-root", "dirname", ("/",), out=crline("/"))
    add("dirname-double-slash", "dirname", ("//",), out=crline("/"))
    add("dirname-triple-slash", "dirname", ("///",), out=crline("/"))
    add("dirname-trailing-slash", "dirname", ("/usr/bin/",), out=crline("/usr"))
    add("dirname-abs-file", "dirname", ("/usr/bin/sort",), out=crline("/usr/bin"))
    add("dirname-rel-trailing", "dirname", ("a/b/",), out=crline("a"))
    add("dirname-a-slash", "dirname", ("a/",), out=crline("."))
    add("dirname-single-a", "dirname", ("a",), out=crline("."))
    add("dirname-abs-a", "dirname", ("/a",), out=crline("/"))
    add("dirname-double-leading", "dirname", ("//a",), out=crline("/"))
    add("dirname-inner-double", "dirname", ("a//b",), out=crline("a"))
    add("dirname-dot-prefix", "dirname", ("./a",), out=crline("."))
    add("dirname-dot-abs", "dirname", ("/.",), out=crline("/"))
    add("dirname-trailing-dot", "dirname", ("a/.",), out=crline("a"))
    add("dirname-dotslash", "dirname", ("./",), out=crline("."))
    add("dirname-dash-h-operand", "dirname", ("-h",), out=crline("."))
    add("dirname-dashdash-operand", "dirname", ("--",), out=crline("."))
    add("dirname-help-operand", "dirname", ("--help",), out=crline("."))
    add("dirname-lf-operand", "dirname", (b"a\nb/c",), out=hi(b"a\nb") + b"\x8d")
    add("dirname-cr-operand", "dirname", (b"a\rb/c",), out=hi(b"a\rb") + b"\x8d")
    add("dirname-crlf-operand", "dirname", (b"a\r\nb/c",), out=hi(b"a\r\nb") + b"\x8d")
    add("dirname-len95-ok", "dirname", ("/" + "d" * 94 + "/x",),
        out=crline("/" + "d" * 94))
    add("dirname-len96-too-long", "dirname", ("/" + "d" * 95 + "/x",), out=b"",
        err=crline("dirname: string too long"), exit=1)
    add("dirname-fd1-device", "dirname", ("/a/b",), fd1_type=0x80, out=crline("/a"))
    add("dirname-fd1-file", "dirname", ("/a/b",), fd1_type=3, out=crline("/a"))
    add("dirname-env-no-offload", "dirname", ("/a/b",),
        env=("WOZIX_NO_OFFLOAD=1",), out=crline("/a"))

    # ---------------- pwd ----------------
    add("pwd-root", "pwd", prefix=b"/", out=crline("/"))
    add("pwd-empty-prefix", "pwd", prefix=b"", out=b"\x8d")
    add("pwd-workstation-prefix", "pwd", prefix=b"/MAUX/WS",
        out=crline("/MAUX/WS"))
    add("pwd-trailing-slash", "pwd", prefix=b"/etc/", out=crline("/etc/"))
    add("pwd-64-char-prefix", "pwd", prefix=b"/" + b"a" * 63,
        out=crline(b"/" + b"a" * 63))
    add("pwd-space-prefix", "pwd", prefix=b"/a b/c", out=crline("/a b/c"))
    add("pwd-control-prefix", "pwd", prefix=b"/a\r\nb", out=hi(b"/a\r\nb") + b"\x8d")
    add("pwd-getpfx-fail", "pwd", prefix_fail=True, out=b"",
        err=crline("pwd: cannot read prefix"), exit=1)
    add("pwd-extra-args-ignored", "pwd", ("--help",), prefix=b"/tmp",
        out=crline("/tmp"))
    add("pwd-two-args-ignored", "pwd", ("a", "b"), prefix=b"/tmp",
        out=crline("/tmp"))
    add("pwd-fd1-device", "pwd", prefix=b"/tty/path", fd1_type=0x80,
        out=crline("/tty/path"))
    add("pwd-fd1-file", "pwd", prefix=b"/file/path", fd1_type=3,
        out=crline("/file/path"))
    add("pwd-env-no-offload", "pwd", prefix=b"/a/b",
        env=("WOZIX_NO_OFFLOAD=1",), out=crline("/a/b"))

    # ---------------- id: standard fixtures / options ----------------
    add("id-self-root", "id", passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("uid=0(root) gid=0(root) groups=0(root)"))
    add("id-root-named", "id", ("root",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("uid=0(root) gid=0(root) groups=0(root)"))
    add("id-self-alice-creds", "id", passwd=PASSWD_STD, group=GROUP_STD,
        uid=1000, gid=100, out=idline(ALICE_DEF))
    add("id-alice-named", "id", ("alice",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline(ALICE_DEF))
    add("id-bob-named", "id", ("bob",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline(BOB_DEF))
    add("id-carol-named", "id", ("carol",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("uid=1002(carol) gid=101(101) groups=101(101),20(staff)"))
    add("id-dave-named", "id", ("dave",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("uid=1003(dave) gid=102(102) groups=102(102)"))
    add("id-u-self", "id", ("-u",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("0"))
    add("id-g-self", "id", ("-g",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("0"))
    add("id-G-self", "id", ("-G",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("0"))
    add("id-un-self", "id", ("-un",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("root"))
    add("id-gn-self", "id", ("-gn",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("root"))
    add("id-Gn-self", "id", ("-Gn",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("root"))
    add("id-u-alice", "id", ("-u", "alice"), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("1000"))
    add("id-g-alice", "id", ("-g", "alice"), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("100"))
    add("id-G-alice", "id", ("-G", "alice"), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("100 10 20"))
    add("id-un-alice", "id", ("-un", "alice"), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("alice"))
    add("id-u-n-separate-alice", "id", ("-u", "-n", "alice"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("alice"))
    add("id-gn-alice", "id", ("-gn", "alice"), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("alicegrp"))
    add("id-g-n-separate-alice", "id", ("-g", "-n", "alice"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("alicegrp"))
    add("id-Gn-alice", "id", ("-Gn", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("alicegrp wheel staff"))
    add("id-G-n-separate-alice", "id", ("-G", "-n", "alice"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("alicegrp wheel staff"))
    add("id-u-g-alice", "id", ("-u", "-g", "alice"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("1000 100"))
    add("id-ug-alice", "id", ("-ug", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("1000 100"))
    add("id-u-G-alice", "id", ("-u", "-G", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("1000 100 10 20"))
    add("id-g-G-alice", "id", ("-g", "-G", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("100 100 10 20"))
    add("id-u-g-G-alice", "id", ("-u", "-g", "-G", "alice"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("1000 100 100 10 20"))
    add("id-uGn-alice", "id", ("-uGn", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("alice alicegrp wheel staff"))
    add("id-ugGn-alice", "id", ("-ugGn", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD,
        out=idline("alice alicegrp alicegrp wheel staff"))
    add("id-n-self", "id", ("-n",), passwd=PASSWD_STD, group=GROUP_STD,
        out=idline("root"))
    add("id-n-alice", "id", ("-n", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("alice"))
    add("id-n-bob", "id", ("-n", "bob"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("bob"))
    add("id-un-carol", "id", ("-un", "carol"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("carol"))
    add("id-gn-carol-numeric-fallback", "id", ("-gn", "carol"),
        passwd=PASSWD_STD, group=GROUP_STD, out=idline("101"))
    add("id-Gn-carol-mixed", "id", ("-Gn", "carol"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("101 staff"))
    add("id-Gn-bob", "id", ("-Gn", "bob"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("alicegrp wheel games"))
    add("id-double-dash-user", "id", ("--", "alice"), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline(ALICE_DEF))
    add("id-double-dash-self", "id", ("--",), passwd=PASSWD_STD,
        group=GROUP_STD, out=idline("uid=0(root) gid=0(root) groups=0(root)"))
    add("id-double-dash-dash-u-user", "id", ("--", "-u"),
        passwd=PASSWD_STD, group=GROUP_STD, out=b"", err=iderr("-u"), exit=1)
    add("id-double-dash-help-user", "id", ("--", "--help"),
        passwd=PASSWD_STD, group=GROUP_STD, out=b"", err=iderr("--help"), exit=1)
    add("id-unknown-user", "id", ("nosuch",), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=iderr("nosuch"), exit=1)
    add("id-unknown-user-query", "id", ("-u", "nosuch"),
        passwd=PASSWD_STD, group=GROUP_STD, out=b"", err=iderr("nosuch"), exit=1)
    add("id-case-sensitive", "id", ("ROOT",), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=iderr("ROOT"), exit=1)
    add("id-empty-user", "id", ("",), passwd=PASSWD_STD, group=GROUP_STD,
        out=b"", err=iderr(""), exit=1)
    add("id-dash-user", "id", ("-",), passwd=PASSWD_STD, group=GROUP_STD,
        out=b"", err=iderr("-"), exit=1)

    # help / usage / option errors
    add("id-help-h", "id", ("-h",), passwd=PASSWD_STD, group=GROUP_STD,
        out=b"", err=ID_USAGE, exit=0)
    add("id-help-long", "id", ("--help",), passwd=PASSWD_STD, group=GROUP_STD,
        out=b"", err=ID_USAGE, exit=0)
    add("id-help-after-option", "id", ("-u", "--help"), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=0)
    add("id-help-cluster-not-help", "id", ("-uh",), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)
    add("id-help-after-user-is-usage", "id", ("alice", "--help"),
        passwd=PASSWD_STD, group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)
    add("id-invalid-option", "id", ("-x",), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)
    add("id-invalid-cluster", "id", ("-ux",), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)
    add("id-option-after-user", "id", ("alice", "-u"), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)
    add("id-two-users", "id", ("alice", "bob"), passwd=PASSWD_STD,
        group=GROUP_STD, out=b"", err=ID_USAGE, exit=2)

    # credentials / missing files / fallback names
    add("id-self-uid-high-byte", "id", passwd=PASSWD_STD, group=GROUP_STD,
        uid=4660, gid=200, out=idline("uid=4660(4660) gid=200(200) groups=200(200)"))
    add("id-self-no-name-fallback", "id", ("-n",), passwd=PASSWD_STD,
        group=GROUP_STD, uid=4660, gid=200, out=idline("4660"))
    add("id-self-no-passwd-group-present", "id", passwd=None, group=GROUP_STD,
        out=idline("uid=0(0) gid=0(root) groups=0(root)"))
    add("id-self-missing-both", "id", passwd=None, group=None,
        out=idline("uid=0(0) gid=0(0) groups=0(0)"))
    add("id-self-passwd-only", "id", passwd=PASSWD_STD, group=None,
        out=idline("uid=0(root) gid=0(0) groups=0(0)"))
    add("id-named-group-missing", "id", ("alice",), passwd=PASSWD_STD,
        group=None, out=idline("uid=1000(alice) gid=100(100) groups=100(100)"))
    add("id-named-unknown-no-files", "id", ("alice",), passwd=None, group=None,
        out=b"", err=iderr("alice"), exit=1)
    add("id-empty-passwd-file", "id", passwd=b"", group=b"",
        out=idline("uid=0(0) gid=0(0) groups=0(0)"))
    add("id-empty-group-file", "id", ("alice",), passwd=PASSWD_STD, group=b"",
        out=idline("uid=1000(alice) gid=100(100) groups=100(100)"))

    # parsing edges: malformed lines, duplicates, no trailing newline
    add("id-malformed-skip-to-max", "id", ("ok",), passwd=PASSWD_BAD,
        group=None, out=idline("uid=65535(ok) gid=65535(65535) groups=65535(65535)"))
    add("id-zero-padded-ids", "id", ("zero",), passwd=PASSWD_BAD,
        group=None, out=idline("uid=0(zero) gid=0(0) groups=0(0)"))
    add("id-self-skips-malformed", "id", passwd=PASSWD_BAD, group=None,
        uid=65535, gid=42,
        out=idline("uid=65535(ok) gid=42(42) groups=42(42)"))
    add("id-bad-uid-overflow", "id", ("baduid1",), passwd=PASSWD_BAD,
        group=None, out=b"", err=iderr("baduid1"), exit=1)
    add("id-bad-uid-nonnum", "id", ("baduid2",), passwd=PASSWD_BAD,
        group=None, out=b"", err=iderr("baduid2"), exit=1)
    add("id-bad-gid-overflow", "id", ("baduid3",), passwd=PASSWD_BAD,
        group=None, out=b"", err=iderr("baduid3"), exit=1)
    add("id-bad-short-line", "id", ("short",), passwd=PASSWD_BAD,
        group=None, out=b"", err=iderr("short"), exit=1)
    add("id-bad-negative-id", "id", ("neg",), passwd=PASSWD_BAD,
        group=None, out=b"", err=iderr("neg"), exit=1)
    add("id-final-line-no-newline", "id", ("last",), passwd=PASSWD_NONL,
        group=None, out=idline("uid=1234(last) gid=234(234) groups=234(234)"))
    add("id-dup-uid-default", "id", ("alias",), passwd=PASSWD_DUP,
        group=None, out=idline("uid=1000(alice) gid=100(100) groups=100(100)"))
    add("id-dup-uid-named-query", "id", ("-un", "alias"), passwd=PASSWD_DUP,
        group=None, out=idline("alias"))

    # LF/CR/CRLF fixtures
    add("id-passwd-crlf-alice", "id", ("alice",), passwd=PASSWD_CRLF,
        group=GROUP_STD, out=idline(ALICE_DEF))
    add("id-passwd-mixed-bob", "id", ("bob",), passwd=PASSWD_MIXED,
        group=None, out=idline("uid=1001(bob) gid=100(100) groups=100(100)"))
    add("id-passwd-mixed-carol-no-final-nl", "id", ("carol",),
        passwd=PASSWD_MIXED, group=None,
        out=idline("uid=1002(carol) gid=101(101) groups=101(101)"))
    add("id-passwd-cr-only-root", "id", ("root",), passwd=PASSWD_CRONLY,
        group=GROUP_STD, out=idline("uid=0(root) gid=0(root) groups=0(root)"))
    add("id-passwd-cr-only-second-missed", "id", ("alice",),
        passwd=PASSWD_CRONLY, group=GROUP_STD, out=b"", err=iderr("alice"), exit=1)
    add("id-group-crlf-alice", "id", ("alice",), passwd=PASSWD_STD,
        group=GROUP_CRLF, out=idline(ALICE_DEF))
    add("id-group-crlf-bob", "id", ("bob",),
        passwd=PASSWD_STD, group=GROUP_CRLF, out=idline(BOB_DEF))
    add("id-group-crlf-final-unterminated", "id", ("alice",),
        passwd=PASSWD_STD, group=b"wheel:x:10:alice \t",
        out=idline("uid=1000(alice) gid=100(100) groups=100(100),10(wheel)"))
    add("id-group-crlf-trailing-ws-alice", "id", ("alice",),
        passwd=PASSWD_STD, group=GROUP_TWS, out=idline(ALICE_DEF))
    add("id-group-crlf-trailing-ws-bob", "id", ("-Gn", "bob"),
        passwd=PASSWD_STD, group=GROUP_TWS,
        out=idline("alicegrp wheel games"))
    add("id-passwd-crlf-trailing-ws-bob", "id", ("bob",),
        passwd=PASSWD_TWS, group=GROUP_STD, out=idline(BOB_DEF))
    add("id-passwd-crlf-unknown-exit1", "id", ("nosuch",),
        passwd=PASSWD_CRLF, group=GROUP_CRLF, out=b"",
        err=iderr("nosuch"), exit=1)
    add("id-group-crlf-usage-exit2", "id", ("-x",),
        passwd=PASSWD_CRLF, group=GROUP_CRLF, out=b"", err=ID_USAGE, exit=2)
    add("id-group-cr-only-root", "id", ("root",), passwd=PASSWD_STD,
        group=GROUP_CRONLY, out=idline("uid=0(root) gid=0(root) groups=0(root)"))
    add("id-group-cr-only-bob", "id", ("-Gn", "bob"), passwd=PASSWD_STD,
        group=GROUP_CRONLY, out=idline("100"))

    # multi-chunk reads / >255 and >512 byte records / long output
    add("id-group-entry-after-512", "id", ("-Gn", "alice"),
        passwd=PASSWD_STD, group=GROUP_LONG, out=idline("100 tailgrp"))
    add("id-passwd-long-record", "id", ("longuser",), passwd=PASSWD_LONG,
        group=None, out=idline("uid=1234(longuser) gid=234(234) groups=234(234)"))
    add("id-passwd-entry-after-long-record", "id", ("afterlong",),
        passwd=PASSWD_LONG, group=None,
        out=idline("uid=1235(afterlong) gid=235(235) groups=235(235)"))
    many_groups = [500] + list(range(600, 615))
    many_names = ["primarygrp"] + LONG_NAMES[:15]
    many_default = ("uid=500(lg) gid=500(primarygrp) groups=" +
                    ",".join(f"{g}({nm})" for g, nm in zip(many_groups, many_names)))
    assert len(idline(many_default)) > 255
    add("id-many-groups-default-long", "id", ("lg",), passwd=PASSWD_MANY,
        group=GROUP_MANY, out=idline(many_default))
    add("id-many-groups-named", "id", ("-Gn", "lg"), passwd=PASSWD_MANY,
        group=GROUP_MANY, out=idline(" ".join(many_names)))
    add("id-many-groups-numeric", "id", ("-G", "lg"), passwd=PASSWD_MANY,
        group=GROUP_MANY, out=idline(" ".join(str(g) for g in many_groups)))
    add("id-many-groups-tty-fd1", "id", ("lg",), passwd=PASSWD_MANY,
        group=GROUP_MANY, fd1_type=0x80, out=idline(many_default))
    add("id-member-cap-8", "id", ("mem",), passwd=PASSWD_MEM,
        group=GROUP_MEM, out=idline("uid=700(mem) gid=700(700) groups=700(700),702(ten)"))
    add("id-env-no-offload", "id", ("alice",), passwd=PASSWD_STD,
        group=GROUP_STD, env=("WOZIX_NO_OFFLOAD=1",), out=idline(ALICE_DEF))

    # A2-3519: a failed SYS_CRED read fails closed (stderr, exit 1, no root)
    add("id-self-cred-op0-fail", "id", passwd=PASSWD_STD, group=GROUP_STD,
        uid=1000, gid=100, cred_fail_ops=(0,), out=b"", err=id_cred_err(),
        exit=1)
    add("id-self-cred-op1-fail", "id", passwd=PASSWD_STD, group=GROUP_STD,
        uid=1000, gid=100, cred_fail_ops=(1,), out=b"", err=id_cred_err(),
        exit=1)
    add("id-self-cred-op2-fail", "id", passwd=PASSWD_STD, group=GROUP_STD,
        uid=1000, gid=100, cred_fail_ops=(2,), out=b"", err=id_cred_err(),
        exit=1)
    add("id-self-cred-all-fail-u-query", "id", ("-u",), passwd=PASSWD_STD,
        group=GROUP_STD, uid=0, gid=0, cred_fail_ops=(0, 1, 2), out=b"",
        err=id_cred_err(), exit=1)
    add("id-self-cred-fail-no-passwd", "id", passwd=None, group=None,
        uid=1000, gid=100, cred_fail_ops=(2,), out=b"", err=id_cred_err(),
        exit=1)
    add("id-named-user-ignores-cred-fail", "id", ("alice",),
        passwd=PASSWD_STD, group=GROUP_STD, cred_fail_ops=(0, 1, 2),
        out=idline(ALICE_DEF), exit=0)


def main():
    build_cases()
    names = [c["name"] for c in CASES]
    if len(names) != len(set(names)):
        fail("duplicate case names")
    work = Path(tempfile.mkdtemp(prefix="a3061-sim."))
    try:
        bins = find_bins(work)
        stub, gate, halt = build_stub(work)
        g = Guest(work, bins, stub, gate, halt)
        npass = 0
        per_tool = {}
        for c in CASES:
            status, out, err, st = g.run(
                c["tool"], c["args"], passwd=c["passwd"], group=c["group"],
                prefix=c["prefix"], prefix_fail=c["prefix_fail"],
                uid=c["uid"], gid=c["gid"],
                cred_fail_ops=c["cred_fail_ops"], fd1_type=c["fd1_type"],
                fd0_type=c["fd0_type"], fd2_type=c["fd2_type"], env=c["env"])
            probs = []
            if status != c["exit"]:
                probs.append(f"exit {status} != {c['exit']}")
            if out != c["out"]:
                probs.append(f"stdout {out[:200]!r} != {c['out'][:200]!r}")
            if err != c["err"]:
                probs.append(f"stderr {err[:200]!r} != {c['err'][:200]!r}")
            per_tool.setdefault(c["tool"], [0, 0])
            per_tool[c["tool"]][1] += 1
            if probs:
                print(f"FAIL {c['name']}: " + "; ".join(probs))
                # keep going to report every mismatch in one run
            else:
                npass += 1
                per_tool[c["tool"]][0] += 1
                print(f"pass {c['name']} (exit={status}, {len(out)}B stdout)")
        print(f"A2-3061: {npass}/{len(CASES)} cases pass (" +
              ", ".join(f"{t} {per_tool[t][0]}/{per_tool[t][1]}"
                        for t in sorted(per_tool)) + ")")
        return 0 if npass == len(CASES) else 1
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
