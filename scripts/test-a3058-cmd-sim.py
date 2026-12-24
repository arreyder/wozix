#!/usr/bin/env python3
"""A2-3058: shipped-65C02 /bin/{chmod,chown,ln,touch} command-option HOST suite.

Runs the ACTUAL shipped 65C02 guest binaries (maux-direct-workstation.hdv
/bin via a2minix; only when the card or a2minix is absent does it loudly fall
back to the freshly built build/bin/maux-llvm targets, never host GNU tools)
under a2emu65 with a $FF00 MAUX syscall stub.  The stub implements MLI
CREATE/DESTROY/GETINFO/SETINFO/GETPFX/OPEN/READ/WRITE/CLOSE and SYS
CLOCK/VSETATTR/VLINK/EXIT over four in-memory slots.  A slot matches when
the final path component's first/last upper-case bytes equal the runner's
per-case-unique two-byte slot signature (validated at fixture build time);
DIR/../FILE resolves to the FILE slot.  Per-slot
GETINFO/OPEN/CREATE/DESTROY/SETATTR/VLINK error injection and global
clock/SETINFO error injection model permission, unsupported, full, and
missing-path failures without host mocks.  VSETATTR mode preserves the
S_IFMT nibble, tracks uid/gid, records 32-bit unix mtime separately from the
packed ProDOS GFI stamps, and counts calls; GETPFX supplies the root prefix
'/' so maux_mkpath dot paths and chmod_absolutize are exercised.  0 MAME
boots.  Expected stdout/stderr/exit codes and state mutations are independent
Python models of the shipped C and SDK contracts (guest CR $8D shown as LF,
hi-bit masked).  Missing binaries/emu/merlin = FAIL, never SKIP.
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = Path(os.environ.get("A2EMU65", str(ROOT / "tools/a2emu65")))
if not EMU.exists():
    EMU = Path(os.environ.get("A2EMU65", "~/wozix/tools/a2emu65"))
MERLIN = ROOT / "toolchains/.install/maux-tools/bin/merlin32"
HDV = Path(os.environ.get("A2_3058_HDV", str(ROOT / "build/disks/maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get("A2_3058_A2MINIX", str(ROOT / "build/tools/a2minix")))
TOOLS = ("chmod", "chown", "ln", "touch")
# In-memory FS layout shared with the stub (state page $BF00).
STDIN_ADDR, STDOUT_ADDR, STDERR_ADDR = 0xBE00, 0xC900, 0xCD00
SLOT_BASES = [0xC100, 0xC300, 0xC500, 0xC700]
HALT_PC = 0xFFF0

STUB_SRC = r"""* stub.s -- $FF00 maux syscall gate for a2emu65 (A2-3058)
* ZP scratch $10-$23. State page $BF00 (see runner).
            org   $F880
ZP_P        equ   $10
ZP_PHI      equ   $11
ZP_CALL     equ   $12
ZP_RES      equ   $13
ZP_CFLAG    equ   $14
ZP_B        equ   $15
ZP_BHI      equ   $16
ZP_TMP      equ   $17
ZP_CNT      equ   $18
ZP_CNTHI    equ   $19
ZP_REM      equ   $1A
ZP_REMHI    equ   $1B
ZP_SRC      equ   $1C
ZP_SRCHI    equ   $1D
ZP_SLOT     equ   $1E
ZP_E        equ   $1F
ZP_EHI      equ   $20
ZP_SAV      equ   $21
ZP_SAVHI    equ   $22
ZP_DIR      equ   $23

ST_EXIT     equ   $BF00
ST_CLOCK    equ   $BF01
ST_CLOCKERR equ   $BF05
ST_SFIERR   equ   $BF06
ST_GETPFXCNT equ  $BF08
ST_VSACNT   equ   $BF0A
ST_VLINKCNT equ   $BF0C
ST_DESTROYCNT equ $BF0E
FDTAB       equ   $BF10
SLOTLEN     equ   $BF50
SLOTEXIST   equ   $BF58
SLOTGERR    equ   $BF5C
SLOTOPERR   equ   $BF60
SLOTCERR    equ   $BF64
SLOTDERR    equ   $BF68
SLOTVERR    equ   $BF6C
SLOTLERR    equ   $BF70
SLOTSTOR    equ   $BF74
SLOTACC     equ   $BF78
SLOTFTYP    equ   $BF7C
SLOTBLK     equ   $BF80
SLOTMDATE   equ   $BF88
SLOTMTIME   equ   $BF90
SLOTMODE    equ   $BF98
SLOTUID     equ   $BFA0
SLOTGID     equ   $BFA8
SLOTMTIME32 equ   $BFB0
NAMES       equ   $BFC0
HALT        equ   $FFF0

ENTRY       sta   $CF24
            stx   $CF25
            sty   $CF26
            ldy   #0
:svlp       lda   $00,y
            sta   $CF00,y
            iny
            cpy   #$24
            bcc   :svlp
            ldy   $CF26
            lda   $CF24
            sta   ZP_P
            ldx   $CF25
            stx   ZP_PHI
            sty   ZP_CALL
            lda   ZP_CALL
            cmp   #$02
            beq   T_EXIT
            cmp   #$07
            beq   T_CLOCK
            cmp   #$20
            beq   T_VSETATTR
            cmp   #$23
            beq   T_VLINK
            cmp   #$C0
            beq   T_CREATE
            cmp   #$C1
            beq   T_DESTROY
            cmp   #$25
            beq   T_XUNLINK
            cmp   #$C3
            beq   T_SFI
            cmp   #$C4
            beq   T_GFI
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
T_CLOCK     jmp   DOCLOCK
T_VSETATTR  jmp   DOVSETATTR
T_VLINK     jmp   DOVLINK
T_CREATE    jmp   DOCREATE
T_DESTROY   jmp   DODESTROY
T_XUNLINK   jmp   DOXUNLINK
T_SFI       jmp   DOSFI
T_GFI       jmp   DOGFI
T_GETPFX    jmp   DOGETPFX
T_OPEN      jmp   DOOPEN
T_READ      jmp   DOREAD
T_WRITE     jmp   DOWRITE
T_CLOSE     jmp   DOCLOSE

DOEXIT      ldy   #0
            lda   (ZP_P),y
            sta   ST_EXIT
            ldy   #0
:exrsv      lda   $CF00,y
            sta   $00,y
            iny
            cpy   #$24
            bcc   :exrsv
            ldx   $CF25
            ldy   $CF26
            jmp   HALT

* CLOCK 7: copy state clock bytes $BF01..$BF04 to parm; $BF05 error flag
DOCLOCK     lda   ST_CLOCKERR
            beq   :clkok
            jmp   FAIL
:clkok      ldy   #0
            lda   (ZP_P),y
            sta   ZP_B
            iny
            lda   (ZP_P),y
            sta   ZP_BHI
            ldy   #0
:clkcp      lda   ST_CLOCK,y
            sta   (ZP_B),y
            iny
            cpy   #4
            bcc   :clkcp
            jmp   OK0

* GETPFX C7: write prefix "/" (length 1) to parm+1 pointer, count call
DOGETPFX    ldy   #1
            lda   (ZP_P),y
            sta   ZP_B
            iny
            lda   (ZP_P),y
            sta   ZP_BHI
            lda   #1
            ldy   #0
            sta   (ZP_B),y
            iny
            lda   #$2F
            sta   (ZP_B),y
            inc   ST_GETPFXCNT
            bne   :gpxok
            inc   ST_GETPFXCNT+1
:gpxok      jmp   OK0

* GETINFO C4: pcount 10 or 12; missing slot -> $46; per-slot GFI err; mode at
* +18/+19 and EOF at +14..16/$FF at +17 only for pcount >= 12.
DOGFI       jsr   MATCHSLOT
            bcc   :gfi_match
            jmp   :gfi_fail
:gfi_match  ldx   ZP_SLOT
            lda   SLOTEXIST,x
            bne   :gfi_exist
            jmp   :gfi_fail
:gfi_exist  lda   SLOTGERR,x
            bne   :gfi_err
            lda   ZP_SLOT
            asl   a
            sta   ZP_CNT
            ldy   #3
            ldx   ZP_SLOT
            lda   SLOTACC,x
            sta   (ZP_P),y
            iny
            lda   SLOTFTYP,x
            sta   (ZP_P),y
            iny
            lda   #0
            sta   (ZP_P),y
            iny
            sta   (ZP_P),y
            iny
            lda   SLOTSTOR,x
            sta   (ZP_P),y
            ldx   ZP_CNT
            iny
            lda   SLOTBLK,x
            sta   (ZP_P),y
            iny
            lda   SLOTBLK+1,x
            sta   (ZP_P),y
            iny
            lda   SLOTMDATE,x
            sta   (ZP_P),y
            iny
            lda   SLOTMDATE+1,x
            sta   (ZP_P),y
            iny
            lda   SLOTMTIME,x
            sta   (ZP_P),y
            iny
            lda   SLOTMTIME+1,x
            sta   (ZP_P),y
            ldy   #0
            lda   (ZP_P),y
            cmp   #12
            bcc   :gfi_ok
            ldy   #14
            lda   SLOTLEN,x
            sta   (ZP_P),y
            iny
            lda   SLOTLEN+1,x
            sta   (ZP_P),y
            iny
            lda   #0
            sta   (ZP_P),y
            iny
            lda   #$FF
            sta   (ZP_P),y
            iny
            lda   SLOTMODE,x
            sta   (ZP_P),y
            iny
            lda   SLOTMODE+1,x
            sta   (ZP_P),y
:gfi_ok     jmp   OK0
:gfi_fail   lda   #$46
:gfi_err    jmp   FAIL

* SETINFO C3: update access/type and packed stamps from parm; $BF06 error.
DOSFI       jsr   MATCHSLOT
            bcc   :sfi_match
            jmp   :sfi_fail
:sfi_match  ldx   ZP_SLOT
            lda   SLOTEXIST,x
            bne   :sfi_exist
            jmp   :sfi_fail
:sfi_exist  lda   ST_SFIERR
            bne   :sfi_err
            lda   ZP_SLOT
            asl   a
            sta   ZP_CNT
            ldx   ZP_SLOT
            ldy   #3
            lda   (ZP_P),y
            sta   SLOTACC,x
            iny
            lda   (ZP_P),y
            sta   SLOTFTYP,x
            ldx   ZP_CNT
            ldy   #10
            lda   (ZP_P),y
            sta   SLOTMDATE,x
            iny
            lda   (ZP_P),y
            sta   SLOTMDATE+1,x
            iny
            lda   (ZP_P),y
            sta   SLOTMTIME,x
            iny
            lda   (ZP_P),y
            sta   SLOTMTIME+1,x
            jmp   OK0
:sfi_fail   lda   #$46
:sfi_err    jmp   FAIL

* VSETATTR $20: parm {6,path(2),mask,mode(2),uid(2),gid(2),mtime(4)}
* Counts calls that reach an existing slot; per-slot VERR injection.
DOVSETATTR  jsr   MATCHSLOT
            bcc   :vsa_match
            jmp   :vsa_fail
:vsa_match  ldx   ZP_SLOT
            lda   SLOTEXIST,x
            bne   :vsa_exist
            jmp   :vsa_fail
:vsa_exist  lda   ZP_SLOT
            asl   a
            sta   ZP_CNT
            inc   ST_VSACNT
            bne   :vsa_cnt
            inc   ST_VSACNT+1
:vsa_cnt    lda   SLOTVERR,x
            bne   :vsa_err
            ldy   #3
            lda   (ZP_P),y
            sta   ZP_TMP
            and   #1
            beq   :vsa_nomode
            ldx   ZP_CNT
            ldy   #4
            lda   (ZP_P),y
            sta   SLOTMODE,x
            iny
            lda   (ZP_P),y
            and   #$0F
            sta   ZP_B
            lda   SLOTMODE+1,x
            and   #$F0
            ora   ZP_B
            sta   SLOTMODE+1,x
:vsa_nomode lda   ZP_TMP
            and   #2
            beq   :vsa_nouid
            ldx   ZP_CNT
            ldy   #6
            lda   (ZP_P),y
            sta   SLOTUID,x
            iny
            lda   (ZP_P),y
            sta   SLOTUID+1,x
:vsa_nouid  lda   ZP_TMP
            and   #4
            beq   :vsa_nogid
            ldx   ZP_CNT
            ldy   #8
            lda   (ZP_P),y
            sta   SLOTGID,x
            iny
            lda   (ZP_P),y
            sta   SLOTGID+1,x
:vsa_nogid  lda   ZP_TMP
            and   #8
            beq   :vsa_nomt
            lda   ZP_SLOT
            asl   a
            asl   a
            tax
            ldy   #10
            lda   (ZP_P),y
            sta   SLOTMTIME32,x
            iny
            lda   (ZP_P),y
            sta   SLOTMTIME32+1,x
            iny
            lda   (ZP_P),y
            sta   SLOTMTIME32+2,x
            iny
            lda   (ZP_P),y
            sta   SLOTMTIME32+3,x
:vsa_nomt   jmp   OK0
:vsa_fail   lda   #$46
:vsa_err    jmp   FAIL

* CREATE C0: existing slot -> $47; free slot created with access/ftype/storage,
* length/blocks cleared, mode 0100666, stamps from ST_CLOCK, uid/gid 0.
DOCREATE    jsr   MATCHSLOT
            bcc   :cr_match
            jmp   :cr_fail
:cr_match   ldx   ZP_SLOT
            lda   SLOTEXIST,x
            beq   :cr_free
            lda   #$47
            jmp   FAIL
:cr_free    lda   SLOTCERR,x
            bne   :cr_err
            lda   #1
            sta   SLOTEXIST,x
            lda   ZP_SLOT
            asl   a
            sta   ZP_CNT
            ldx   ZP_SLOT
            ldy   #3
            lda   (ZP_P),y
            sta   SLOTACC,x
            iny
            lda   (ZP_P),y
            sta   SLOTFTYP,x
            iny
            iny
            iny
            lda   (ZP_P),y
            sta   SLOTSTOR,x
            ldx   ZP_CNT
            lda   #0
            sta   SLOTLEN,x
            sta   SLOTLEN+1,x
            lda   #$B6
            sta   SLOTMODE,x
            lda   #$81
            sta   SLOTMODE+1,x
            lda   ST_CLOCK
            sta   SLOTMDATE,x
            lda   ST_CLOCK+1
            sta   SLOTMDATE+1,x
            lda   ST_CLOCK+2
            sta   SLOTMTIME,x
            lda   ST_CLOCK+3
            sta   SLOTMTIME+1,x
            lda   #0
            sta   SLOTUID,x
            sta   SLOTUID+1,x
            sta   SLOTGID,x
            sta   SLOTGID+1,x
            jmp   OK0
:cr_fail    lda   #$46
:cr_err     jmp   FAIL

* DESTROY C1: missing -> $46; per-slot DERR; success clears exists/length.
* -- XUNLINK 37: sim kernel has no typed destroy; post
* -- ERR_NOSYS ($E2) so SDK unlink/rmdir degrade to bare
* -- DESTROY ($C1) exactly like stock/direct kernels.
DOXUNLINK   lda   #$E2
            jmp   FAIL
DODESTROY  jsr   MATCHSLOT
            bcc   :ds_match
            jmp   :ds_fail
:ds_match   ldx   ZP_SLOT
            lda   SLOTEXIST,x
            bne   :ds_exist
            jmp   :ds_fail
:ds_exist   lda   SLOTDERR,x
            bne   :ds_err
            lda   #0
            sta   SLOTEXIST,x
            lda   ZP_SLOT
            asl   a
            tax
            lda   #0
            sta   SLOTLEN,x
            sta   SLOTLEN+1,x
            inc   ST_DESTROYCNT
            bne   :ds_ok
            inc   ST_DESTROYCNT+1
:ds_ok      jmp   OK0
:ds_fail    lda   #$46
:ds_err     jmp   FAIL

* VLINK $23: parm {2, old(2), new(2), pad}; old must exist, new must be
* free; per-slot LERR on destination; copies length/mode/uid/gid and type
* bytes (exist/storage/access/ftype); data bytes are not copied by this stub.
DOVLINK     jsr   MATCHSLOT
            bcc   :vl_oldmatch
            jmp   :vl_fail
:vl_oldmatch ldx  ZP_SLOT
            lda   SLOTEXIST,x
            bne   :vl_oldexist
            jmp   :vl_fail
:vl_oldexist lda  ZP_SLOT
            sta   ZP_DIR
            ldy   #3
            lda   (ZP_P),y
            sta   ZP_SRC
            iny
            lda   (ZP_P),y
            sta   ZP_SRCHI
            jsr   MATCHPTR
            bcc   :vl_newmatch
            jmp   :vl_fail
:vl_newmatch ldx  ZP_SLOT
            lda   SLOTEXIST,x
            beq   :vl_free
            lda   #$47
            jmp   FAIL
:vl_free    lda   SLOTLERR,x
            bne   :vl_err
            lda   ZP_DIR
            asl   a
            sta   ZP_CNT
            lda   ZP_SLOT
            asl   a
            sta   ZP_CNTHI
            ldx   ZP_DIR
            ldy   ZP_SLOT
            lda   #1
            sta   SLOTEXIST,y
            lda   SLOTSTOR,x
            sta   SLOTSTOR,y
            lda   SLOTACC,x
            sta   SLOTACC,y
            lda   SLOTFTYP,x
            sta   SLOTFTYP,y
            ldx   ZP_CNT
            ldy   ZP_CNTHI
            lda   SLOTLEN,x
            sta   SLOTLEN,y
            lda   SLOTLEN+1,x
            sta   SLOTLEN+1,y
            lda   SLOTMODE,x
            sta   SLOTMODE,y
            lda   SLOTMODE+1,x
            sta   SLOTMODE+1,y
            lda   SLOTUID,x
            sta   SLOTUID,y
            lda   SLOTUID+1,x
            sta   SLOTUID+1,y
            lda   SLOTGID,x
            sta   SLOTGID,y
            lda   SLOTGID+1,x
            sta   SLOTGID+1,y
            inc   ST_VLINKCNT
            bne   :vl_ok
            inc   ST_VLINKCNT+1
:vl_ok      jmp   OK0
:vl_fail    lda   #$46
:vl_err     jmp   FAIL

* OPEN C8: parm +5 ref out; missing -> $46; per-slot OPERR; fd 3..7.
DOOPEN      jsr   MATCHSLOT
            bcc   :op_match
            jmp   :op_fail
:op_match   ldx   ZP_SLOT
            lda   SLOTEXIST,x
            bne   :op_exist
            jmp   :op_fail
:op_exist   lda   SLOTOPERR,x
            bne   :op_err
            lda   #3
            sta   ZP_TMP
:op_scan    jsr   FDADDR
            ldy   #0
            lda   (ZP_B),y
            beq   :op_got
            inc   ZP_TMP
            lda   ZP_TMP
            cmp   #8
            bcc   :op_scan
            lda   #$42
            jmp   FAIL
:op_got     ldy   #0
            lda   #3
            sta   (ZP_B),y
            iny
            lda   #0
            sta   (ZP_B),y
            iny
            ldx   ZP_SLOT
            txa
            asl   a
            clc
            adc   #$C1
            sta   (ZP_B),y
            iny
            txa
            asl   a
            tax
            lda   SLOTLEN,x
            sta   (ZP_B),y
            iny
            lda   SLOTLEN+1,x
            sta   (ZP_B),y
            iny
            lda   #0
            sta   (ZP_B),y
            iny
            sta   (ZP_B),y
            ldy   #5
            lda   ZP_TMP
            sta   (ZP_P),y
            jmp   OKA
:op_fail    lda   #$46
:op_err     jmp   FAIL

* READ CA / WRITE CB share the rw req/trans layout at +4..+7.
LOADREQ     ldy   #4
            lda   (ZP_P),y
            sta   ZP_CNT
            sta   ZP_SAV
            iny
            lda   (ZP_P),y
            sta   ZP_CNTHI
            sta   ZP_SAVHI
            rts
STORETR     lda   ZP_SAV
            ldy   #6
            sta   (ZP_P),y
            lda   ZP_SAVHI
            iny
            sta   (ZP_P),y
            rts
DOREAD      jsr   GETFD
            bcs   :rd_err
            jsr   LOADREQ
            jsr   REMAIN
            lda   ZP_CNTHI
            cmp   ZP_REMHI
            bcc   :rd_have
            bne   :rd_set
            lda   ZP_CNT
            cmp   ZP_REM
            bcc   :rd_have
:rd_set     lda   ZP_REM
            sta   ZP_CNT
            lda   ZP_REMHI
            sta   ZP_CNTHI
:rd_have    lda   ZP_CNT
            sta   ZP_SAV
            lda   ZP_CNTHI
            sta   ZP_SAVHI
            jsr   DOCOPY
            jsr   STORETR
            jmp   OK0
:rd_err     lda   #$01
            jmp   FAIL
DOWRITE     jsr   GETFD
            bcs   :wr_err
            jsr   LOADREQ
            jsr   DOCOPYW
            jsr   STORETR
            jmp   OK0
:wr_err     lda   #$01
            jmp   FAIL

* CLOSE CC: parm +1 fd; clear fd 3..7 active byte.
DOCLOSE     ldy   #1
            lda   (ZP_P),y
            cmp   #3
            bcs   :cl_ge3
            jmp   OK0
:cl_ge3     cmp   #8
            bcc   :cl_ok
            jmp   OK0
:cl_ok      sta   ZP_TMP
            jsr   FDADDR
            ldy   #0
            lda   #0
            sta   (ZP_B),y
            jmp   OK0

* ---------- helpers ----------
GETFD       ldy   #1
            lda   (ZP_P),y
GETFD2      cmp   #8
            bcs   :gf_bad
            sta   ZP_TMP
            jsr   FDADDR
            ldy   #0
            lda   (ZP_B),y
            beq   :gf_bad
            clc
            rts
:gf_bad     sec
            rts

FDADDR      lda   ZP_TMP
            asl   a
            asl   a
            asl   a
            clc
            adc   #<FDTAB
            sta   ZP_B
            lda   #>FDTAB
            adc   #0
            sta   ZP_BHI
            rts

REMAIN      ldy   #3
            lda   (ZP_B),y
            sec
            ldy   #5
            sbc   (ZP_B),y
            sta   ZP_REM
            ldy   #4
            lda   (ZP_B),y
            ldy   #6
            sbc   (ZP_B),y
            sta   ZP_REMHI
            bcc   :rm_neg
            rts
:rm_neg     lda   #0
            sta   ZP_REM
            sta   ZP_REMHI
            rts

DOCOPY      stz   ZP_DIR
            lda   ZP_B
            sta   ZP_E
            lda   ZP_BHI
            sta   ZP_EHI
            jsr   BUFPTR
            jsr   LOADBASE
            bra   DOCOPY_GO
DOCOPYW     lda   #1
            sta   ZP_DIR
            lda   ZP_B
            sta   ZP_E
            lda   ZP_BHI
            sta   ZP_EHI
            jsr   BUFPTR
            jsr   LOADBASE
DOCOPY_GO   ldy   #0
:cp_loop    lda   ZP_CNT
            ora   ZP_CNTHI
            beq   :cp_done
            lda   ZP_DIR
            bne   :cp_wr
            lda   (ZP_B),y
            sta   (ZP_SRC),y
            bra   :cp_adv
:cp_wr      lda   (ZP_SRC),y
            sta   (ZP_B),y
:cp_adv    inc   ZP_B
            bne   :cp_s1
            inc   ZP_BHI
:cp_s1      inc   ZP_SRC
            bne   :cp_s2
            inc   ZP_SRCHI
:cp_s2      lda   ZP_CNT
            bne   :cp_s3
            dec   ZP_CNTHI
:cp_s3      dec   ZP_CNT
            bra   :cp_loop
:cp_done    jsr   ADVANCE
            rts

BUFPTR      ldy   #2
            lda   (ZP_P),y
            sta   ZP_SRC
            iny
            lda   (ZP_P),y
            sta   ZP_SRCHI
            rts

LOADBASE    ldy   #5
            lda   (ZP_E),y
            sta   ZP_REM
            iny
            lda   (ZP_E),y
            sta   ZP_REMHI
            ldy   #1
            lda   (ZP_E),y
            clc
            adc   ZP_REM
            sta   ZP_B
            iny
            lda   (ZP_E),y
            adc   ZP_REMHI
            sta   ZP_BHI
            rts

ADVANCE     ldy   #5
            lda   (ZP_E),y
            clc
            adc   ZP_SAV
            sta   (ZP_E),y
            iny
            lda   (ZP_E),y
            adc   ZP_SAVHI
            sta   (ZP_E),y
            ldy   #6
            lda   (ZP_E),y
            ldy   #4
            cmp   (ZP_E),y
            bcc   :adv_rts
            bne   :adv_setlen
            ldy   #5
            lda   (ZP_E),y
            ldy   #3
            cmp   (ZP_E),y
            bcc   :adv_rts
:adv_setlen ldy #5
            lda   (ZP_E),y
            ldy   #3
            sta   (ZP_E),y
            ldy   #6
            lda   (ZP_E),y
            ldy   #4
            sta   (ZP_E),y
:adv_rts    rts

* MATCHSLOT: path ptr parm+1 -> ZP_SLOT, carry clear if a slot matches
MATCHSLOT   ldy   #1
            lda   (ZP_P),y
            sta   ZP_SRC
            iny
            lda   (ZP_P),y
            sta   ZP_SRCHI
MATCHPTR    lda   #0
            sta   ZP_SLOT
:ms_loop    lda   ZP_SLOT
            cmp   #4
            bcs   :ms_nomatch
            jsr   ONESLOT
            bcc   :ms_match
            inc   ZP_SLOT
            bra   :ms_loop
:ms_nomatch sec
            rts
:ms_match   clc
            rts

* ONESLOT: match final component first/last upper bytes vs signature at
* NAMES+2*slot (runner asserts signatures are unique within each case).
ONESLOT     lda   ZP_SLOT
            asl   a
            clc
            adc   #<NAMES
            sta   ZP_B
            lda   #>NAMES
            adc   #0
            sta   ZP_BHI
            ldy   #0
            lda   (ZP_SRC),y
            beq   :os_nomatch
            sta   ZP_CNTHI
            lda   #1
            sta   ZP_REM
            ldy   ZP_CNTHI
:os_back    lda   (ZP_SRC),y
            cmp   #$2F
            beq   :os_slash
            dey
            bne   :os_back
            bra   :os_first
:os_slash   iny
            sty   ZP_REM
:os_first   lda   ZP_REM
            cmp   ZP_CNTHI
            bcc   :os_have
            bne   :os_nomatch
:os_have    ldy   ZP_REM
            lda   (ZP_SRC),y
            and   #$7F
            jsr   UPPER
            ldy   #0
            cmp   (ZP_B),y
            bne   :os_nomatch
            ldy   ZP_CNTHI
            lda   (ZP_SRC),y
            and   #$7F
            jsr   UPPER
            ldy   #1
            cmp   (ZP_B),y
            bne   :os_nomatch
            clc
            rts
:os_nomatch sec
            rts

UPPER       cmp   #$61
            bcc   :up_ret
            cmp   #$7B
            bcs   :up_ret
            and   #$5F
:up_ret     rts

OK0         lda   #0
OKA         sta   ZP_RES
            stz   ZP_CFLAG
            jmp   RETN
FAIL        sta   ZP_RES
            lda   #1
            sta   ZP_CFLAG
RETN        lda   ZP_CFLAG
            beq   :rt_noc
            sec
            bcs   :rt_sv
:rt_noc     clc
:rt_sv      lda   ZP_RES
            sta   $CF27
            php
            pla
            sta   $CF28
            ldy   #0
:rt_rsv     lda   $CF00,y
            sta   $00,y
            iny
            cpy   #$24
            bcc   :rt_rsv
            ldx   $CF25
            ldy   $CF26
            lda   $CF28
            pha
            plp
            lda   $CF27
            rts
"""


def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def find_bins(work):
    """Shipped binaries only: HDV /bin preferred (with provenance assert
    against freshly built targets when present); fallback loads the same
    shipped build/bin/maux-llvm targets.  Missing = FAIL.  No host GNU."""
    bins = {}
    llvm = ROOT / "build/bin/maux-llvm"
    expected = {t: llvm / (t + ".bin") for t in TOOLS}
    if HDV.exists() and A2MINIX.exists():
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
            if exp.exists() and exp.read_bytes() != r.stdout:
                fail(f"card /bin/{t} differs from shipped target {exp} (provenance drift)")
            p = work / (t + ".bin")
            p.write_bytes(r.stdout)
            bins[t] = p
        src = f"HDV {HDV}"
    else:
        for t in TOOLS:
            p = expected[t]
            if not p.exists() or p.stat().st_size == 0:
                fail(f"no shipped {t} target: HDV/a2minix unavailable and {p} missing "
                     f"(build the workstation card or the maux-llvm target first)")
            bins[t] = p
        src = f"shipped-targets (HDV/a2minix absent; maux-llvm targets under {ROOT}/build)"
    print(f"binaries: {src}")
    for t in TOOLS:
        d = bins[t].read_bytes()
        print(f"  /bin/{t}: {len(d)}B md5={hashlib.md5(d).hexdigest()}")
    return bins


def build_stub(work):
    if not MERLIN.exists():
        fail(f"merlin32 not found at {MERLIN}")
    if not EMU.exists():
        fail(f"a2emu65 not found at {EMU} (set A2EMU65)")
    src = work / "stub.s"
    src.write_text(STUB_SRC)
    r = subprocess.run([str(MERLIN), "stub.s"], cwd=work, capture_output=True, text=True)
    if r.returncode != 0 or not (work / "stub").exists():
        fail("merlin32 assemble of $FF00 stub failed: " + (r.stdout + r.stderr)[-3000:])
    if (work / "stub").stat().st_size > 0x680:
        fail("stub exceeds $F880-$FF00 window (LC collision guard): "
             f"{(work / 'stub').stat().st_size} > {0x680}")
    gate = work / "gate.bin"
    gate.write_bytes(b"\x4c\x80\xf8")   # JMP $F880
    halt = work / "halt.bin"
    halt.write_bytes(b"\x4c\xf0\xff")   # JMP $FFF0
    return work / "stub", gate, halt


def u16(b, off):
    return b[off] | (b[off + 1] << 8)


def u32(b, off):
    return b[off] | (b[off + 1] << 8) | (b[off + 2] << 16) | (b[off + 3] << 24)


def slot_state(st, i):
    return {
        "exist": st[0x58 + i],
        "len": u16(st, 0x50 + 2 * i),
        "gfi_err": st[0x5C + i],
        "open_err": st[0x60 + i],
        "create_err": st[0x64 + i],
        "destroy_err": st[0x68 + i],
        "vsa_err": st[0x6C + i],
        "vlink_err": st[0x70 + i],
        "storage": st[0x74 + i],
        "access": st[0x78 + i],
        "ftype": st[0x7C + i],
        "blocks": u16(st, 0x80 + 2 * i),
        "mdate": u16(st, 0x88 + 2 * i),
        "mtime": u16(st, 0x90 + 2 * i),
        "mode": u16(st, 0x98 + 2 * i),
        "uid": u16(st, 0xA0 + 2 * i),
        "gid": u16(st, 0xA8 + 2 * i),
        "mtime32": u32(st, 0xB0 + 4 * i),
    }


def state_counters(st):
    return {
        "getpfx": u16(st, 0x08),
        "vsa": u16(st, 0x0A),
        "vlink": u16(st, 0x0C),
        "destroy": u16(st, 0x0E),
    }


class Guest:
    def __init__(self, work, bins, stub, gate, halt):
        self.work, self.bins = work, bins
        self.stub, self.gate, self.halt = stub, gate, halt

    def run(self, tool, args, files=(), clock=b"\x00\x00\x00\x00",
            clock_err=0, sfi_err=0):
        """files: (name, data, meta) slots. Returns
        (exit, stdout, stderr, [slot bytes], state bytes)."""
        w = self.work
        argv = [tool] + list(args)
        strs, ptrs, off = b"", [], 0x300
        for a in argv:
            enc = bytes(c | 0x80 for c in a.encode("ascii")) + b"\x00"
            ptrs.append(off)
            strs += enc
            off += len(enc)
        argvimg = bytearray(2 * len(argv) + 2)
        argvimg[0] = len(argv)
        for i, p in enumerate(ptrs):
            argvimg[1 + 2 * i] = p & 0xFF
            argvimg[2 + 2 * i] = p >> 8
        (w / "argv.bin").write_bytes(bytes(argvimg))
        (w / "strs.bin").write_bytes(strs)
        state = bytearray(256)
        state[0x00] = 0xFF                   # exit status sentinel

        def fd(i, mode, base, ln, slot=0xFF):
            o = 0x10 + i * 8
            state[o] = mode
            state[o + 1] = base & 0xFF
            state[o + 2] = base >> 8
            state[o + 3] = ln & 0xFF
            state[o + 4] = ln >> 8
            state[o + 5] = 0
            state[o + 6] = 0
            state[o + 7] = slot

        fd(0, 1, STDIN_ADDR, 0)
        fd(1, 2, STDOUT_ADDR, 0)
        fd(2, 2, STDERR_ADDR, 0)
        state[0x01:0x05] = clock
        state[0x05] = clock_err
        state[0x06] = sfi_err
        loads = []
        slotdata = [b"", b"", b"", b""]
        seen_sigs = {}
        for i, entry in enumerate(files):
            if i >= 4:
                fail("too many slots (>4)")
            nm, data = entry[0], entry[1]
            meta = entry[2] if len(entry) > 2 else {}
            if len(data) > 512:
                fail(f"slot {nm} data {len(data)} > 512")
            nbytes = nm.encode("ascii")
            if not nbytes or len(nbytes) > 16:
                fail(f"slot name {nm!r} must be 1..16 bytes")
            sig = (ord(nm[0].upper()), ord(nm[-1].upper()))
            if sig in seen_sigs:
                fail(f"ambiguous slot signatures {nm!r} and {seen_sigs[sig]!r}")
            seen_sigs[sig] = nm
            slotdata[i] = data
            if data:
                p = w / f"slot{i}.bin"
                p.write_bytes(data)
                loads.append(f"main:0x{SLOT_BASES[i]:04X}:{p}")
            state[0x50 + 2 * i] = len(data) & 0xFF
            state[0x51 + 2 * i] = len(data) >> 8
            state[0x58 + i] = meta.get("exist", 1)
            state[0x5C + i] = meta.get("gfi_err", 0)
            state[0x60 + i] = meta.get("open_err", 0)
            state[0x64 + i] = meta.get("create_err", 0)
            state[0x68 + i] = meta.get("destroy_err", 0)
            state[0x6C + i] = meta.get("vsa_err", 0)
            state[0x70 + i] = meta.get("vlink_err", 0)
            state[0x74 + i] = meta.get("storage", 0x01)
            state[0x78 + i] = meta.get("access", 0x03)
            state[0x7C + i] = meta.get("ftype", 0x04)
            blk = meta.get("blocks", 1 if data else 0)
            state[0x80 + 2 * i] = blk & 0xFF
            state[0x81 + 2 * i] = (blk >> 8) & 0xFF
            md = meta.get("mdate", 0)
            mt = meta.get("mtime", 0)
            state[0x88 + 2 * i] = md & 0xFF
            state[0x89 + 2 * i] = (md >> 8) & 0xFF
            state[0x90 + 2 * i] = mt & 0xFF
            state[0x91 + 2 * i] = (mt >> 8) & 0xFF
            mode = meta.get("mode", 0o100644)
            state[0x98 + 2 * i] = mode & 0xFF
            state[0x99 + 2 * i] = (mode >> 8) & 0xFF
            uid = meta.get("uid", 0)
            gid = meta.get("gid", 0)
            state[0xA0 + 2 * i] = uid & 0xFF
            state[0xA1 + 2 * i] = (uid >> 8) & 0xFF
            state[0xA8 + 2 * i] = gid & 0xFF
            state[0xA9 + 2 * i] = (gid >> 8) & 0xFF
            m32 = meta.get("mtime32", 0)
            state[0xB0 + 4 * i] = m32 & 0xFF
            state[0xB1 + 4 * i] = (m32 >> 8) & 0xFF
            state[0xB2 + 4 * i] = (m32 >> 16) & 0xFF
            state[0xB3 + 4 * i] = (m32 >> 24) & 0xFF
            state[0xC0 + 2 * i] = sig[0]
            state[0xC1 + 2 * i] = sig[1]
        state[0x00] = 0xFF
        (w / "state.bin").write_bytes(bytes(state))
        loads += [f"main:0x0800:{self.bins[tool]}",
                  f"main:0x0200:{w/'argv.bin'}",
                  f"main:0x0300:{w/'strs.bin'}",
                  f"main:0xBF00:{w/'state.bin'}",
                  f"rom:0xF880:{self.stub}", f"lchi:0xF880:{self.stub}",
                  f"rom:0xFF00:{self.gate}", f"lchi:0xFF00:{self.gate}",
                  f"rom:0xFFF0:{self.halt}", f"lchi:0xFFF0:{self.halt}"]
        cmd = [str(EMU)] + sum([["--load", l] for l in loads], []) + [
            "--pc", "0x0800", "--halt-pc", f"0x{HALT_PC:04X}", "--lc-ram",
            "--max-cycles", "40000000",
            "--dump", "main:0xBF00:256",
            "--dump", f"main:0x{STDOUT_ADDR:04X}:1024",
            "--dump", f"main:0x{STDERR_ADDR:04X}:512"]
        for i in range(4):
            cmd += ["--dump", f"main:0x{SLOT_BASES[i]:04X}:512"]
        r = subprocess.run(cmd, capture_output=True, timeout=120)
        out = r.stdout.decode("latin-1")
        dumps = {}
        for m in re.finditer(r"main:\$([0-9A-F]{4}):([0-9A-F ]+)", out):
            dumps[int(m.group(1), 16)] = bytes(int(x, 16) for x in m.group(2).split())
        halt = re.search(r"HALT=(\S+) cycles=(\d+)", out)
        if 0xBF00 not in dumps or STDOUT_ADDR not in dumps or STDERR_ADDR not in dumps:
            fail(f"{tool} {args}: missing memory dumps (halt={halt.groups() if halt else None})")
        if not halt or halt.group(1) != "HALT_PC":
            fail(f"{tool} {args}: no HALT_PC (halt={halt.groups() if halt else None})")
        st = dumps[0xBF00]
        if st[0x00] == 0xFF:
            fail(f"{tool} {args}: SYS_EXIT never reached (exit sentinel intact)")

        def fdlen(i):
            o = 0x10 + i * 8
            return st[o + 3] | (st[o + 4] << 8)

        outb = dumps[STDOUT_ADDR][:fdlen(1)]
        errb = dumps[STDERR_ADDR][:fdlen(2)]
        slotbytes = [dumps[b] for b in SLOT_BASES]
        return st[0x00], outb, errb, slotbytes, st


def norm(b):
    """Guest bytes -> comparison form: $8D terminator shown as LF, hi bit masked."""
    return bytes(10 if c == 0x8D else c & 0x7F for c in b)


def emit(lines):
    return b"".join(norm(c) + b"\n" for c in lines)


# ---- A2-3058 independent models (from shipped C/SDK contracts) ----
USAGE_CHMOD = b"usage: chmod mode file...\n"
USAGE_CHOWN = b"usage: chown owner[:group] file...\n"
USAGE_LN = b"usage: ln [-s] [-f] target link_name\n"
USAGE_TOUCH = b"usage: touch [-c] path...\n"
NOTE_TOUCH = (b"touch: note: no utime in this SDK; existing files are "
              b"left unchanged (create-only)\n")

ERRNO_BY_CODE = {
    0x27: 5, 0x2B: 13, 0x4E: 13, 0x40: 2, 0x44: 2, 0x45: 2, 0x46: 2,
    0x47: 17, 0x48: 28, 0x49: 28, 0x4D: 22, 0x42: 24, 0x50: 16,
    0x43: 9, 0x4A: 22, 0x4B: 22, 0x52: 22, 0x2F: 19, 0x51: 5, 0x5A: 5,
    0x53: 22, 0xE0: 12, 0xE1: 22, 0xE2: 38, 0xE3: 10, 0xE4: 11,
    0xE5: 32, 0xE7: 7, 0xE8: 4, 0xE9: 24, 0xEB: 8, 0xF1: 1,
    0xEC: 20, 0xED: 21, 0xEE: 39, 0xEF: 30,
}


def errno_of(code):
    return ERRNO_BY_CODE.get(code, 0)


def unsupported(e):
    return e in (1, 38, 114)   # EPERM, ENOSYS, ENOTSUP


def fmt_err(prog, verb, path, e):
    if unsupported(e):
        return f"{prog}: {verb} '{path}': operation not supported on this filesystem\n".encode()
    return f"{prog}: {verb} '{path}': {e}\n".encode()


def code_err(prog, verb, path, code):
    return fmt_err(prog, verb, path, errno_of(code))


def chm_is_octal(s):
    return bool(s) and len(s) <= 4 and all("0" <= c <= "7" for c in s)


def chmod_apply(cur, is_dir, spec):
    """Python model of apps/maux/chmod_core.h."""
    if not spec:
        return None
    if chm_is_octal(spec):
        v = int(spec, 8)
        return v if v <= 0o7777 else None
    mode = cur & 0o7777
    orig = mode
    p = 0
    while p < len(spec):
        who = 0
        seen = False
        while p < len(spec) and spec[p] in "ugoa":
            seen = True
            if spec[p] == "u":
                who |= 1
            elif spec[p] == "g":
                who |= 2
            elif spec[p] == "o":
                who |= 4
            else:
                who |= 7
            p += 1
        if not seen:
            who = 7
        if p >= len(spec) or spec[p] not in "+-=":
            return None
        while p < len(spec) and spec[p] in "+-=":
            op = spec[p]
            p += 1
            perm3 = 0
            special = 0
            any_perm = False
            while p < len(spec) and spec[p] not in "+-=,":
                c = spec[p]
                p += 1
                any_perm = True
                if c == "r":
                    perm3 |= 4
                elif c == "w":
                    perm3 |= 2
                elif c == "x":
                    perm3 |= 1
                elif c == "X":
                    if is_dir or (orig & 0o111):
                        perm3 |= 1
                elif c == "s":
                    if who & 1:
                        special |= 0o4000
                    if who & 2:
                        special |= 0o2000
                elif c == "t":
                    if (who & 4) or not seen:
                        special |= 0o1000
                else:
                    return None
            if op == "=" and not any_perm:
                perm3 = 0
                special = 0

            def class_bits(w, p3):
                b = 0
                if w & 1:
                    b |= p3 << 6
                if w & 2:
                    b |= p3 << 3
                if w & 4:
                    b |= p3
                return b

            bits = class_bits(who, perm3) | special
            clear = class_bits(who, 7)
            if who & 1:
                clear |= 0o4000
            if who & 2:
                clear |= 0o2000
            if who & 4:
                clear |= 0o1000
            if op == "+":
                mode |= bits
            elif op == "-":
                mode &= ~bits
            else:
                mode = (mode & ~clear) | bits
        if p < len(spec) and spec[p] == ",":
            p += 1
            if p >= len(spec):
                return None
            continue
        if p < len(spec):
            return None
    return mode & 0o7777


def prodos_clock(y, mo, d, hh, mm):
    yy = y % 100
    date = (yy << 9) | (mo << 5) | d
    time = (hh << 8) | mm
    return bytes([date & 0xFF, (date >> 8) & 0xFF, time & 0xFF, (time >> 8) & 0xFF])


def prodos_time(date, time):
    mdays = [0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334]
    if date == 0:
        return 0
    y = date >> 9
    m = (date >> 5) & 0x0F
    d = date & 0x1F
    y += 2000 if y < 40 else 1900
    if m < 1 or m > 12 or d < 1:
        return 0
    days = (y - 1970) * 365 + (y - 1969) // 4 + mdays[m - 1] + d - 1
    if m > 2 and (y & 3) == 0:
        days += 1
    return ((days * 24 + ((time >> 8) & 0x1F)) * 3600 + (time & 0x3F) * 60) & 0xFFFFFFFF


def clock_bits(clk):
    date = clk[0] | (clk[1] << 8)
    time = clk[2] | (clk[3] << 8)
    return date, time


def clock_time(clk):
    date, time = clock_bits(clk)
    return prodos_time(date, time)


# /etc/passwd and /etc/group fixture text used by chown name lookups.
PASSWD_DATA = (
    b"# /etc/passwd test\n"
    b"root:$rT.0mroE/iSFyX3:0:0:Super User:/root:/bin/msh\n"
    b"bin:*:1:1:System Binaries:/bin:/bin/false\n"
    b"apple:$aP.1L9Z9gfmH7k7:1000:100:Apple User:/home/apple:/bin/msh\n"
    b"dup:*:7:8:First:/:/bin/false\n"
    b"dup:*:9:10:Second:/:/bin/false\n"
    b"nobody:*:65535:65535:Nobody:/:/bin/false\n"
)
GROUP_DATA = (
    b"# /etc/group test\n"
    b"root:x:0:\n"
    b"bin:x:1:\n"
    b"wheel:x:10:apple\n"
    b"users:x:100:apple\n"
    b"grpdup:x:20:\n"
    b"grpdup:x:21:\n"
)


def F(name, data=b"", **meta):
    return (name, data, meta)


def expect_slot(meta):
    """Expected post-create slot values for touch on a missing slot."""
    return {
        "exist": 1, "len": 0, "access": 0xC3, "ftype": 0x04, "storage": 1,
        "blocks": 0, "mode": 0x81B6, "uid": 0, "gid": 0,
        "mdate": meta["mdate"], "mtime": meta["mtime"],
    }


def build_cases():
    C = []
    CLK_2024 = prodos_clock(2024, 3, 15, 12, 30)
    CLK_Y2K = prodos_clock(2000, 1, 1, 0, 0)
    CLK_LEAP = prodos_clock(2024, 2, 29, 23, 59)
    CLK_1999 = prodos_clock(1999, 12, 31, 23, 59)
    CLK_2039 = prodos_clock(2039, 12, 31, 23, 59)
    CLK_BAD = prodos_clock(2024, 0, 0, 12, 0)
    T_2024, T_Y2K, T_LEAP = clock_time(CLK_2024), clock_time(CLK_Y2K), clock_time(CLK_LEAP)
    T_1999, T_2039 = clock_time(CLK_1999), clock_time(CLK_2039)
    D_2024, TM_2024 = clock_bits(CLK_2024)

    def add(name, tool, args, files=(), out=b"", err=b"", exit=0,
            clock=CLK_2024, clock_err=0, sfi_err=0, expect=None,
            counters=None):
        C.append({
            "name": name, "tool": tool, "args": list(args), "files": list(files),
            "out": out, "err": err, "exit": exit, "clock": clock,
            "clock_err": clock_err, "sfi_err": sfi_err,
            "expect": expect or {}, "counters": counters or {},
        })

    # ======================= chmod =======================
    add("help-long", "chmod", ["--help"], err=USAGE_CHMOD, exit=0)
    add("help-short", "chmod", ["-h"], err=USAGE_CHMOD, exit=0)
    add("help-after-dashdash", "chmod", ["--", "-h", "F1"],
        err=b"chmod: invalid mode '-h'\n", exit=2)
    add("no-args", "chmod", [], err=USAGE_CHMOD, exit=2)
    add("no-files", "chmod", ["644"], err=USAGE_CHMOD, exit=2)
    add("only-dashdash", "chmod", ["--"], err=USAGE_CHMOD, exit=2)
    add("option-before-mode", "chmod", ["-R", "644", "F1"], err=USAGE_CHMOD, exit=2)
    add("invalid-octal-8", "chmod", ["8", "F1"], err=b"chmod: invalid mode '8'\n", exit=2)
    add("invalid-5digit", "chmod", ["07777", "F1"],
        err=b"chmod: invalid mode '07777'\n", exit=2)
    add("invalid-empty-mode", "chmod", ["", "F1"],
        err=b"chmod: invalid mode ''\n", exit=2)
    add("invalid-trailing-comma", "chmod", ["u+x,", "F1"],
        err=b"chmod: invalid mode 'u+x,'\n", exit=2)
    add("invalid-symbol", "chmod", ["u+q", "F1"],
        err=b"chmod: invalid mode 'u+q'\n", exit=2)
    add("invalid-starts-digit", "chmod", ["9u", "F1"],
        err=b"chmod: invalid mode '9u'\n", exit=2)
    add("invalid-dash-mode", "chmod", ["-x", "F1"], err=USAGE_CHMOD, exit=2)
    add("dashdash-valid", "chmod", ["--", "644", "F1"],
        [F("F1", mode=0o100600)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("dashdash-missing-file", "chmod", ["644", "--"],
        err=b"chmod: cannot stat '--': 2\n", exit=1, counters={"getpfx": 0})
    add("no-mode-double-dash", "chmod", ["--", "--"], err=USAGE_CHMOD, exit=2)
    add("octal-0644", "chmod", ["0644", "F1"],
        [F("F1", b"abc", mode=0o100600)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("octal-644", "chmod", ["644", "F1"],
        [F("F1", mode=0o100755)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("octal-4755", "chmod", ["4755", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o104755}},
        counters={"getpfx": 1, "vsa": 1})
    add("octal-7777", "chmod", ["7777", "F1"],
        [F("F1", mode=0o100000)], expect={0: {"mode": 0o107777}},
        counters={"getpfx": 1, "vsa": 1})
    add("octal-0", "chmod", ["0", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100000}},
        counters={"getpfx": 1, "vsa": 1})
    add("absolute-path", "chmod", ["600", "/F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100600}},
        counters={"getpfx": 0, "vsa": 1})
    add("relative-dotslash", "chmod", ["640", "./F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100640}},
        counters={"getpfx": 2, "vsa": 1})
    add("dotdot-path", "chmod", ["604", "DIR/../F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100604}},
        counters={"getpfx": 2, "vsa": 1})
    add("double-slash", "chmod", ["600", "//F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100600}},
        counters={"getpfx": 0, "vsa": 1})
    add("sym-u+x", "chmod", ["u+x", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100744}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-go-w", "chmod", ["go-w", "F1"],
        [F("F1", mode=0o100666)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-a=r", "chmod", ["a=r", "F1"],
        [F("F1", mode=0o100777)], expect={0: {"mode": 0o100444}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-chain", "chmod", ["u+r-x", "F1"],
        [F("F1", mode=0o100744)],
        expect={0: {"mode": 0o100000 | chmod_apply(0o100744, 0, "u+r-x")}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-comma", "chmod", ["u+x,g-w,o-r", "F1"],
        [F("F1", mode=0o100666)],
        expect={0: {"mode": 0o100000 | chmod_apply(0o100666, 0, "u+x,g-w,o-r")}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-X-file-noexec", "chmod", ["u+X", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-X-file-exec", "chmod", ["go+X", "F1"],
        [F("F1", mode=0o100740)],
        expect={0: {"mode": 0o100000 | chmod_apply(0o100740, 0, "go+X")}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-X-dir", "chmod", ["go+X", "F1"],
        [F("F1", mode=0o040700, storage=0x0D, ftype=0x0F)],
        expect={0: {"mode": 0o040711, "storage": 0x0D}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-special-su", "chmod", ["u+s", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o104644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-special-sg", "chmod", ["g+s", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o102644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-special-st", "chmod", ["o+t", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o101644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-special-a+s", "chmod", ["a+s", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o106644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-clear-all", "chmod", ["a=", "F1"],
        [F("F1", mode=0o104755)], expect={0: {"mode": 0o100000}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-omitted-who", "chmod", ["+x", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100755}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-equals-no-perm-u", "chmod", ["u=", "F1"],
        [F("F1", mode=0o100777)], expect={0: {"mode": 0o100077}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-plus-noop", "chmod", ["u+", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-t-without-o", "chmod", ["u+t", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("sym-multiple-clauses", "chmod", ["u+x,u-x", "F1"],
        [F("F1", mode=0o100644)], expect={0: {"mode": 0o100644}},
        counters={"getpfx": 1, "vsa": 1})
    add("multi-success", "chmod", ["644", "F1", "F2"],
        [F("F1", mode=0o100600), F("F2", mode=0o100600)],
        expect={0: {"mode": 0o100644}, 1: {"mode": 0o100644}},
        counters={"getpfx": 2, "vsa": 2})
    add("mixed-missing-and-deny", "chmod", ["644", "F1", "MISS", "F2"],
        [F("F1", mode=0o100600), F("F2", mode=0o100600, vsa_err=0x4E)],
        err=b"chmod: cannot stat 'MISS': 2\nchmod: cannot change mode of 'F2': 13\n",
        exit=1, expect={0: {"mode": 0o100644}, 1: {"mode": 0o100600}},
        counters={"getpfx": 2, "vsa": 2})
    add("stat-gfi-deny", "chmod", ["644", "F1"],
        [F("F1", mode=0o100600, gfi_err=0x4E)],
        err=b"chmod: cannot stat 'F1': 13\n", exit=1,
        expect={0: {"mode": 0o100600}}, counters={"getpfx": 0, "vsa": 0})
    add("stat-gfi-novol", "chmod", ["644", "F1"],
        [F("F1", mode=0o100600, gfi_err=0x45)],
        err=b"chmod: cannot stat 'F1': 2\n", exit=1,
        expect={0: {"mode": 0o100600}}, counters={"getpfx": 0, "vsa": 0})
    add("stat-gfi-enosys", "chmod", ["644", "F1"],
        [F("F1", mode=0o100600, gfi_err=0xE2)],
        err=b"chmod: cannot stat 'F1': 38\n", exit=1,
        expect={0: {"mode": 0o100600}}, counters={"getpfx": 0, "vsa": 0})
    add("vsa-deny", "chmod", ["600", "F1"],
        [F("F1", mode=0o100644, vsa_err=0x4E)],
        err=b"chmod: cannot change mode of 'F1': 13\n", exit=1,
        expect={0: {"mode": 0o100644}}, counters={"getpfx": 1, "vsa": 1})
    add("vsa-nospace", "chmod", ["600", "F1"],
        [F("F1", mode=0o100644, vsa_err=0x48)],
        err=b"chmod: cannot change mode of 'F1': 28\n", exit=1,
        expect={0: {"mode": 0o100644}}, counters={"getpfx": 1, "vsa": 1})
    add("vsa-eperm", "chmod", ["600", "F1"],
        [F("F1", mode=0o100644, vsa_err=0xF1)],
        err=b"chmod: cannot change mode of 'F1': operation not supported on this filesystem\n",
        exit=1, expect={0: {"mode": 0o100644}}, counters={"getpfx": 1, "vsa": 1})
    add("vsa-enosys-unrepresentable", "chmod", ["755", "F1"],
        [F("F1", mode=0o100644, vsa_err=0xE2)],
        err=b"chmod: cannot change mode of 'F1': operation not supported on this filesystem\n",
        exit=1, expect={0: {"mode": 0o100644, "access": 0x03}},
        counters={"getpfx": 1, "vsa": 1})
    add("vsa-enosys-fallback-0777", "chmod", ["777", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0xE2)],
        expect={0: {"mode": 0o100600, "access": 0xC3}},
        counters={"getpfx": 1, "vsa": 1})
    add("vsa-enosys-fallback-0444", "chmod", ["444", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0xE2)],
        expect={0: {"mode": 0o100600, "access": 0x01}},
        counters={"getpfx": 1, "vsa": 1})
    add("vsa-novol-fallback-0666", "chmod", ["666", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0x45)],
        expect={0: {"mode": 0o100600, "access": 0xC3}},
        counters={"getpfx": 1, "vsa": 1})
    add("vsa-enosys-fallback-sfi-deny", "chmod", ["777", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0xE2)],
        err=b"chmod: cannot change mode of 'F1': 13\n", exit=1, sfi_err=0x4E,
        expect={0: {"mode": 0o100600, "access": 0x03}},
        counters={"getpfx": 1, "vsa": 1})
    add("vsa-enosys-fallback-sfi-enosys", "chmod", ["777", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0xE2)],
        err=b"chmod: cannot change mode of 'F1': operation not supported on this filesystem\n",
        exit=1, sfi_err=0xE2, expect={0: {"mode": 0o100600, "access": 0x03}},
        counters={"getpfx": 1, "vsa": 1})
    add("symbolic-fallback-unrepresentable", "chmod", ["u+x", "F1"],
        [F("F1", mode=0o100600, access=0x03, vsa_err=0xE2)],
        err=b"chmod: cannot change mode of 'F1': operation not supported on this filesystem\n",
        exit=1, expect={0: {"mode": 0o100600, "access": 0x03}},
        counters={"getpfx": 1, "vsa": 1})
    add("option-after-operand", "chmod", ["644", "F1", "-x"],
        [F("F1", mode=0o100600)],
        err=b"chmod: cannot stat '-x': 2\n", exit=1,
        expect={0: {"mode": 0o100644}}, counters={"getpfx": 1, "vsa": 1})
    add("help-after-mode", "chmod", ["644", "--help"],
        err=b"chmod: cannot stat '--help': 2\n", exit=1,
        counters={"getpfx": 0, "vsa": 0})
    add("long-path-65", "chmod", ["644", "A" * 65],
        err=("chmod: cannot stat '" + "A" * 65 + "': 2\n").encode(), exit=1,
        counters={"getpfx": 0, "vsa": 0})

    # ======================= chown =======================
    add("help-long", "chown", ["--help"], err=USAGE_CHOWN, exit=0)
    add("help-short-reserved", "chown", ["-h"], err=USAGE_CHOWN, exit=2)
    add("no-args", "chown", [], err=USAGE_CHOWN, exit=2)
    add("one-arg", "chown", ["root"], err=USAGE_CHOWN, exit=2)
    add("option-spec", "chown", ["-0", "F1"], err=USAGE_CHOWN, exit=2)
    add("dashdash-spec", "chown", ["--", "0", "F1"], err=USAGE_CHOWN, exit=2)
    add("help-after-dashdash", "chown", ["--", "root", "F1"],
        err=USAGE_CHOWN, exit=2)
    add("empty-spec", "chown", ["", "F1"],
        err=b"chown: unknown user or group ''\n", exit=2)
    add("colon-only", "chown", [":", "F1"],
        err=b"chown: unknown user or group ':'\n", exit=2)
    add("two-colons", "chown", ["root::0", "F1"],
        err=b"chown: unknown user or group 'root::0'\n", exit=2)
    add("three-parts", "chown", ["root:0:1", "F1"],
        err=b"chown: unknown user or group 'root:0:1'\n", exit=2)
    add("bad-grammar-letter", "chown", ["@", "F1"],
        err=b"chown: unknown user or group '@'\n", exit=2)
    add("numeric-too-large", "chown", ["65536", "F1"],
        err=b"chown: unknown user or group '65536'\n", exit=2)
    add("numeric-overflow", "chown", ["99999999", "F1"],
        err=b"chown: unknown user or group '99999999'\n", exit=2)
    add("numeric-32chars", "chown", ["0" * 32, "F1"],
        err=("chown: unknown user or group '" + "0" * 32 + "'\n").encode(), exit=2)
    add("spec-leading-space", "chown", [" 1", "F1"],
        err=b"chown: unknown user or group ' 1'\n", exit=2)
    add("spec-leading-plus", "chown", ["+1", "F1"],
        err=b"chown: unknown user or group '+1'\n", exit=2)
    add("spec-leading-minus", "chown", ["-1", "F1"], err=USAGE_CHOWN, exit=2)
    add("uppercase-name", "chown", ["ROOT", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1")],
        err=b"chown: unknown user or group 'ROOT'\n", exit=2,
        counters={"vsa": 0})
    add("unknown-user", "chown", ["nobody2", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1")],
        err=b"chown: unknown user or group 'nobody2'\n", exit=2,
        counters={"vsa": 0})
    add("missing-passwd-slot", "chown", ["apple", "F1"], [F("F1")],
        err=b"chown: unknown user or group 'apple'\n", exit=2,
        counters={"vsa": 0})
    add("passwd-open-deny", "chown", ["apple", "F1"],
        [F("PASSWD", PASSWD_DATA, open_err=0x4E), F("F1")],
        err=b"chown: unknown user or group 'apple'\n", exit=2,
        counters={"vsa": 0})
    add("missing-group-slot", "chown", [":users", "F1"], [F("F1")],
        err=b"chown: unknown user or group ':users'\n", exit=2,
        counters={"vsa": 0})
    add("group-open-deny", "chown", [":users", "F1"],
        [F("GROUP", GROUP_DATA, open_err=0x4E), F("F1")],
        err=b"chown: unknown user or group ':users'\n", exit=2,
        counters={"vsa": 0})
    add("uid-only", "chown", ["123", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 123, "gid": 43}}, counters={"vsa": 1})
    add("uid-gid", "chown", ["1000:100", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 1000, "gid": 100}}, counters={"vsa": 1})
    add("uid-zero", "chown", ["0", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 0, "gid": 43}}, counters={"vsa": 1})
    add("gid-only", "chown", [":100", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 42, "gid": 100}}, counters={"vsa": 1})
    add("zero-colon-zero", "chown", ["0:0", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 0, "gid": 0}}, counters={"vsa": 1})
    add("leading-zeros-uid", "chown", ["007", "F1"], [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 7, "gid": 43}}, counters={"vsa": 1})
    add("max-sentinel-uid", "chown", ["65535", "F1"],
        [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("max-sentinel-uid-gid0", "chown", ["65535:0", "F1"],
        [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 42, "gid": 0}}, counters={"vsa": 1})
    add("max-sentinel-gid", "chown", ["0:65535", "F1"],
        [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 0, "gid": 43}}, counters={"vsa": 1})
    add("leading-zero-max-sentinel", "chown", ["00065535", "F1"],
        [F("F1", uid=42, gid=43)],
        expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("passwd-root-name", "chown", ["root", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 0, "gid": 43}}, counters={"vsa": 1})
    add("passwd-apple-login", "chown", ["apple:", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=0, gid=0)],
        expect={1: {"uid": 1000, "gid": 100}}, counters={"vsa": 1})
    add("passwd-root-login", "chown", ["root:", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 0, "gid": 0}}, counters={"vsa": 1})
    add("user-group-names", "chown", ["apple:users", "F1"],
        [F("PASSWD", PASSWD_DATA), F("GROUP", GROUP_DATA), F("F1")],
        expect={2: {"uid": 1000, "gid": 100}}, counters={"vsa": 1})
    add("group-name-only-no-passwd", "chown", [":wheel", "F1"],
        [F("GROUP", GROUP_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 42, "gid": 10}}, counters={"vsa": 1})
    add("user-name-no-group-slot", "chown", ["root", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 0, "gid": 43}}, counters={"vsa": 1})
    add("root-wheel", "chown", ["root:wheel", "F1"],
        [F("PASSWD", PASSWD_DATA), F("GROUP", GROUP_DATA), F("F1")],
        expect={2: {"uid": 0, "gid": 10}}, counters={"vsa": 1})
    add("dup-user-first", "chown", ["dup", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 7, "gid": 43}}, counters={"vsa": 1})
    add("dup-group-first", "chown", [":grpdup", "F1"],
        [F("GROUP", GROUP_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 42, "gid": 20}}, counters={"vsa": 1})
    add("nobody-sentinel-user", "chown", ["nobody", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("nobody-root-group", "chown", ["nobody:root", "F1"],
        [F("PASSWD", PASSWD_DATA), F("GROUP", GROUP_DATA), F("F1", uid=42, gid=43)],
        expect={2: {"uid": 42, "gid": 0}}, counters={"vsa": 1})
    add("nobody-login-gid", "chown", ["nobody:", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1", uid=42, gid=43)],
        expect={1: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("numeric-colon-empty", "chown", ["0:", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1")],
        err=b"chown: unknown user or group '0:'\n", exit=2,
        counters={"vsa": 0})
    add("numeric-user-name-group", "chown", ["1000:users", "F1"],
        [F("PASSWD", PASSWD_DATA), F("GROUP", GROUP_DATA), F("F1")],
        expect={2: {"uid": 1000, "gid": 100}}, counters={"vsa": 1})
    add("name-user-numeric-group", "chown", ["apple:100", "F1"],
        [F("PASSWD", PASSWD_DATA), F("F1")],
        expect={1: {"uid": 1000, "gid": 100}}, counters={"vsa": 1})
    add("numeric-no-passwd-lookup", "chown", ["42", "F1"],
        [F("F1", uid=0, gid=0)],
        expect={0: {"uid": 42, "gid": 0}}, counters={"vsa": 1})
    add("numeric-group-no-lookup", "chown", [":42", "F1"],
        [F("F1", uid=0, gid=0)],
        expect={0: {"uid": 0, "gid": 42}}, counters={"vsa": 1})
    add("dot-path", "chown", ["7:8", "./F1"],
        [F("F1", uid=0, gid=0)], expect={0: {"uid": 7, "gid": 8}},
        counters={"getpfx": 1, "vsa": 1})
    add("absolute-path", "chown", ["7:8", "/F1"],
        [F("F1", uid=0, gid=0)], expect={0: {"uid": 7, "gid": 8}},
        counters={"getpfx": 0, "vsa": 1})
    add("dotdot-path", "chown", ["7:8", "DIR/../F1"],
        [F("F1", uid=0, gid=0)], expect={0: {"uid": 7, "gid": 8}},
        counters={"getpfx": 1, "vsa": 1})
    add("double-slash-path", "chown", ["7:8", "//F1"],
        [F("F1", uid=0, gid=0)], expect={0: {"uid": 7, "gid": 8}},
        counters={"getpfx": 0, "vsa": 1})
    add("multi-success", "chown", ["123:456", "F1", "F2"],
        [F("F1", uid=1), F("F2", uid=2)],
        expect={0: {"uid": 123, "gid": 456}, 1: {"uid": 123, "gid": 456}},
        counters={"vsa": 2})
    add("multi-name-success", "chown", ["apple:users", "F1", "F2"],
        [F("PASSWD", PASSWD_DATA), F("GROUP", GROUP_DATA), F("F1"), F("F2")],
        expect={2: {"uid": 1000, "gid": 100}, 3: {"uid": 1000, "gid": 100}},
        counters={"vsa": 2})
    add("missing-file", "chown", ["7", "F1", "NOPE"],
        [F("F1", uid=42, gid=43)],
        err=b"chown: changing owner of 'NOPE': 2\n", exit=1,
        expect={0: {"uid": 7, "gid": 43}}, counters={"vsa": 1})
    add("slot-exist-zero", "chown", ["7", "F1"],
        [F("F1", exist=0, uid=42, gid=43)],
        err=b"chown: changing owner of 'F1': 2\n", exit=1,
        expect={0: {"uid": 42, "gid": 43, "exist": 0}}, counters={"vsa": 0})
    add("vsa-deny", "chown", ["7", "F1"],
        [F("F1", uid=42, gid=43, vsa_err=0x4E)],
        err=b"chown: changing owner of 'F1': 13\n", exit=1,
        expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("vsa-eperm", "chown", ["7", "F1"],
        [F("F1", uid=42, gid=43, vsa_err=0xF1)],
        err=b"chown: changing owner of 'F1': operation not supported on this filesystem\n",
        exit=1, expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("vsa-enosys", "chown", ["7", "F1"],
        [F("F1", uid=42, gid=43, vsa_err=0xE2)],
        err=b"chown: changing owner of 'F1': operation not supported on this filesystem\n",
        exit=1, expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("vsa-novol", "chown", ["7", "F1"],
        [F("F1", uid=42, gid=43, vsa_err=0x45)],
        err=b"chown: changing owner of 'F1': 2\n", exit=1,
        expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("vsa-nospace", "chown", ["7", "F1"],
        [F("F1", uid=42, gid=43, vsa_err=0x48)],
        err=b"chown: changing owner of 'F1': 28\n", exit=1,
        expect={0: {"uid": 42, "gid": 43}}, counters={"vsa": 1})
    add("mixed-errors", "chown", ["5:6", "F1", "F2", "NOPE"],
        [F("F1", uid=0), F("F2", uid=0, vsa_err=0x4E)],
        err=(b"chown: changing owner of 'F2': 13\n"
             b"chown: changing owner of 'NOPE': 2\n"), exit=1,
        expect={0: {"uid": 5, "gid": 6}, 1: {"uid": 0, "gid": 0}},
        counters={"vsa": 2})
    add("option-after-operand", "chown", ["7", "F1", "-x"],
        [F("F1", uid=0)],
        err=b"chown: changing owner of '-x': 2\n", exit=1,
        expect={0: {"uid": 7}}, counters={"vsa": 1})
    add("help-after-first", "chown", ["7", "F1", "--help"],
        [F("F1", uid=0)],
        err=b"chown: changing owner of '--help': 2\n", exit=1,
        expect={0: {"uid": 7}}, counters={"vsa": 1})
    add("empty-path", "chown", ["7", ""],
        err=b"chown: changing owner of '': 2\n", exit=1, counters={"vsa": 0})
    add("long-path-65", "chown", ["7", "A" * 65],
        err=("chown: changing owner of '" + "A" * 65 + "': 2\n").encode(),
        exit=1, counters={"vsa": 0})
    add("colon-empty-missing-passwd", "chown", ["apple:", "F1"], [F("F1")],
        err=b"chown: unknown user or group 'apple:'\n", exit=2,
        counters={"vsa": 0})

    # ======================= ln =======================
    OLD_META = dict(mode=0o100751, uid=42, gid=43, access=0xC3, ftype=0x04,
                    storage=1, blocks=5, mdate=0x1234, mtime=0x5678,
                    mtime32=0x11223344, exist=1)
    OLD_DATA = b"hardlink-data"
    NEW_EXIST_META = dict(mode=0o100600, uid=1, gid=2, access=0x03, ftype=0x04,
                          storage=1, blocks=2, mdate=0x2222, mtime=0x3333,
                          mtime32=0x55667788, exist=1)
    NEW_FREE_META = dict(mode=0o100600, uid=1, gid=2, access=0x03, ftype=0x04,
                         storage=1, blocks=2, mdate=0x2222, mtime=0x3333,
                         mtime32=0x55667788, exist=0)
    OLD_EXPECT = {"exist": 1, "len": len(OLD_DATA), "mode": 0o100751,
                  "uid": 42, "gid": 43, "access": 0xC3, "ftype": 0x04,
                  "storage": 1}
    OLD_FULL = dict(OLD_EXPECT, blocks=5, mdate=0x1234, mtime=0x5678,
                    mtime32=0x11223344)
    add("help-long", "ln", ["--help"], err=USAGE_LN, exit=0)
    add("help-short", "ln", ["-h"], err=USAGE_LN, exit=0)
    add("no-args", "ln", [], err=USAGE_LN, exit=2)
    add("one-operand", "ln", ["OLD"], err=USAGE_LN, exit=2)
    add("three-operands", "ln", ["OLD", "NEW", "EXTRA"], err=USAGE_LN, exit=2)
    add("unknown-option", "ln", ["-x", "OLD", "NEW"], err=USAGE_LN, exit=2)
    add("long-unknown", "ln", ["--bad", "OLD", "NEW"], err=USAGE_LN, exit=2)
    add("dash-only", "ln", ["-"], err=USAGE_LN, exit=2)
    add("dashdash-only", "ln", ["--"], err=USAGE_LN, exit=2)
    add("s-only", "ln", ["-s"], err=USAGE_LN, exit=2)
    add("f-only", "ln", ["-f"], err=USAGE_LN, exit=2)
    add("hardlink-basic", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={0: OLD_FULL, 1: OLD_EXPECT},
        counters={"vlink": 1, "destroy": 0})
    add("hardlink-absolute", "ln", ["/OLD", "/NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT, 0: OLD_FULL},
        counters={"getpfx": 0, "vlink": 1})
    add("hardlink-dot-paths", "ln", ["./OLD", "./NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"getpfx": 2, "vlink": 1})
    add("hardlink-dotdot-path", "ln", ["DIR/../OLD", "./NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"getpfx": 2, "vlink": 1})
    add("hardlink-double-slash", "ln", ["//OLD", "//NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"getpfx": 0, "vlink": 1})
    add("hardlink-dashdash", "ln", ["--", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1})
    add("hardlink-dashdash-mid", "ln", ["OLD", "--", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1})
    add("hardlink-dashdash-trailing", "ln", ["OLD", "NEW", "--"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1})
    add("hardlink-dash-target", "ln", ["-", "NEW"],
        [F("-", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1})
    add("hardlink-optionlike-target", "ln", ["--", "-S", "NEW"],
        [F("-S", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1})
    add("force-existing", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1, "destroy": 1})
    add("force-option-after-operands", "ln", ["OLD", "NEW", "-f"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1, "destroy": 1})
    add("force-combined-fs-symlink", "ln", ["-fs", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 1, "len": len(b"old-new"),
                            "mode": 0o100600, "mtime32": 0x55667788}},
        counters={"vlink": 0, "destroy": 0})
    add("force-combined-sf-symlink", "ln", ["-sf", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 1, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("force-missing-dest", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        expect={1: OLD_EXPECT},
        counters={"vlink": 1, "destroy": 0})
    add("force-destroy-fails", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_EXIST_META, destroy_err=0x4E))],
        err=b"ln: cannot create link 'NEW': 17\n", exit=1,
        expect={1: {"exist": 1, "len": len(b"old-new"), "mode": 0o100600}},
        counters={"vlink": 0, "destroy": 0})
    add("force-retry-fails-nospace", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_EXIST_META, vlink_err=0x48))],
        err=b"ln: cannot create link 'NEW': 28\n", exit=1,
        expect={1: {"exist": 0, "len": 0}}, counters={"vlink": 0, "destroy": 1})
    add("force-retry-fails-enosys", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_EXIST_META, vlink_err=0xE2))],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 0, "len": 0}},
        counters={"vlink": 0, "destroy": 1})
    add("force-no-unlink-on-enosys", "ln", ["-f", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_FREE_META, vlink_err=0xE2))],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("symlink-enosys", "ln", ["-s", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_FREE_META)],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("symlink-force-existing", "ln", ["-f", "-s", "OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 1, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("missing-source-no-slot", "ln", ["NOPE", "NEW"],
        [F("NEW", b"old-new", **NEW_FREE_META)],
        err=b"ln: cannot create link 'NEW': 2\n", exit=1,
        expect={0: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("missing-source-slot-exist0", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **dict(OLD_META, exist=0)),
         F("NEW", b"old-new", **NEW_FREE_META)],
        err=b"ln: cannot create link 'NEW': 2\n", exit=1,
        expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0, "destroy": 0})
    add("dest-exists", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META), F("NEW", b"old-new", **NEW_EXIST_META)],
        err=b"ln: cannot create link 'NEW': 17\n", exit=1,
        expect={1: {"exist": 1, "len": len(b"old-new"), "mode": 0o100600}},
        counters={"vlink": 0, "destroy": 0})
    add("vlink-eperm", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_FREE_META, vlink_err=0xF1))],
        err=b"ln: cannot create link 'NEW': operation not supported on this filesystem\n",
        exit=1, expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0})
    add("vlink-novol", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_FREE_META, vlink_err=0x45))],
        err=b"ln: cannot create link 'NEW': 2\n", exit=1,
        expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0})
    add("vlink-deny", "ln", ["OLD", "NEW"],
        [F("OLD", OLD_DATA, **OLD_META),
         F("NEW", b"old-new", **dict(NEW_FREE_META, vlink_err=0x4E))],
        err=b"ln: cannot create link 'NEW': 13\n", exit=1,
        expect={1: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0})
    add("empty-source", "ln", ["", "NEW"],
        [F("NEW", b"old-new", **NEW_FREE_META)],
        err=b"ln: cannot create link 'NEW': 2\n", exit=1,
        expect={0: {"exist": 0, "len": len(b"old-new")}},
        counters={"vlink": 0})
    add("empty-dest", "ln", ["OLD", ""],
        [F("OLD", OLD_DATA, **OLD_META)],
        err=b"ln: cannot create link '': 2\n", exit=1,
        expect={0: OLD_EXPECT}, counters={"vlink": 0})
    add("long-source-65", "ln", ["A" * 65, "NEW"],
        [F("NEW", b"old-new", **NEW_FREE_META)],
        err=b"ln: cannot create link 'NEW': 2\n", exit=1,
        expect={0: {"exist": 0}}, counters={"vlink": 0})
    add("long-dest-65", "ln", ["OLD", "A" * 65],
        [F("OLD", OLD_DATA, **OLD_META)],
        err=("ln: cannot create link '" + "A" * 65 + "': 2\n").encode(),
        exit=1, expect={0: OLD_EXPECT}, counters={"vlink": 0})
    add("overwrite-same-name", "ln", ["OLD", "OLD"],
        [F("OLD", OLD_DATA, **OLD_META)],
        err=b"ln: cannot create link 'OLD': 17\n", exit=1,
        expect={0: {"exist": 1, "len": len(OLD_DATA), "mode": 0o100751}},
        counters={"vlink": 0, "destroy": 0})
    add("force-same-name", "ln", ["-f", "OLD", "OLD"],
        [F("OLD", OLD_DATA, **OLD_META)],
        err=b"ln: cannot create link 'OLD': 2\n", exit=1,
        expect={0: {"exist": 0, "len": 0}}, counters={"vlink": 0, "destroy": 1})

    # ======================= touch =======================
    add("help-long", "touch", ["--help"], err=USAGE_TOUCH, exit=0)
    add("help-short", "touch", ["-h"], err=USAGE_TOUCH, exit=0)
    add("no-args", "touch", [], err=USAGE_TOUCH, exit=2)
    add("c-only", "touch", ["-c"], err=USAGE_TOUCH, exit=2)
    add("cc-combined-no-path", "touch", ["-cc"], err=USAGE_TOUCH, exit=2)
    add("unknown-option", "touch", ["-x", "F1"], err=USAGE_TOUCH, exit=2)
    add("unknown-cluster", "touch", ["-cx", "F1"], err=USAGE_TOUCH, exit=2)
    add("long-unknown", "touch", ["--bad", "F1"], err=USAGE_TOUCH, exit=2)
    add("dashdash-only", "touch", ["--"], err=USAGE_TOUCH, exit=2)
    add("option-after-operand-help", "touch", ["F1", "--help"],
        [F("F1", uid=0, gid=0, mtime32=1),
         F("--HELP", exist=0, uid=0, gid=0)],
        expect={0: {"exist": 1, "mtime32": T_2024},
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 0, "vsa": 1})
    add("option-after-operand-c", "touch", ["F1", "-c"],
        [F("F1", uid=0, gid=0, mtime32=1), F("-C", exist=0)],
        expect={0: {"exist": 1, "mtime32": T_2024},
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 0, "vsa": 1})
    add("dashdash-c-operand", "touch", ["--", "-c"],
        [F("-C", exist=0)], expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 0})
    add("c-dashdash-c-operand", "touch", ["-c", "--", "-c"],
        [F("-C", exist=0)], expect={0: {"exist": 0}}, counters={"vsa": 0})
    add("c-dashdash-existing", "touch", ["-c", "--", "F1"],
        [F("F1", mtime32=1)], expect={0: {"exist": 1, "mtime32": T_2024}},
        counters={"vsa": 1})
    add("update-2024", "touch", ["F1"],
        [F("F1", mode=0o100755, uid=7, gid=8, mtime32=1)],
        expect={0: {"exist": 1, "mtime32": T_2024, "mode": 0o100755,
                    "uid": 7, "gid": 8}}, counters={"getpfx": 0, "vsa": 1})
    add("update-y2k", "touch", ["F1"], [F("F1", mtime32=1)], clock=CLK_Y2K,
        expect={0: {"exist": 1, "mtime32": T_Y2K}}, counters={"vsa": 1})
    add("update-leap-day", "touch", ["F1"], [F("F1", mtime32=1)], clock=CLK_LEAP,
        expect={0: {"exist": 1, "mtime32": T_LEAP}}, counters={"vsa": 1})
    add("update-1999", "touch", ["F1"], [F("F1", mtime32=1)], clock=CLK_1999,
        expect={0: {"exist": 1, "mtime32": T_1999}}, counters={"vsa": 1})
    add("update-2039", "touch", ["F1"], [F("F1", mtime32=1)], clock=CLK_2039,
        expect={0: {"exist": 1, "mtime32": T_2039}}, counters={"vsa": 1})
    add("update-dot-path", "touch", ["./F1"],
        [F("F1", mtime32=1)], expect={0: {"exist": 1, "mtime32": T_2024}},
        counters={"getpfx": 2, "vsa": 1})
    add("update-dotdot-path", "touch", ["DIR/../F1"],
        [F("F1", mtime32=1)], expect={0: {"exist": 1, "mtime32": T_2024}},
        counters={"getpfx": 2, "vsa": 1})
    add("update-absolute", "touch", ["/F1"],
        [F("F1", mtime32=1)], expect={0: {"exist": 1, "mtime32": T_2024}},
        counters={"getpfx": 0, "vsa": 1})
    add("update-double-slash", "touch", ["//F1"],
        [F("F1", mtime32=1)], expect={0: {"exist": 1, "mtime32": T_2024}},
        counters={"getpfx": 0, "vsa": 1})
    add("update-multiple", "touch", ["F1", "F2"],
        [F("F1", mtime32=1), F("F2", mtime32=2)],
        expect={0: {"mtime32": T_2024}, 1: {"mtime32": T_2024}},
        counters={"getpfx": 0, "vsa": 2})
    add("update-multi-one-fails", "touch", ["F1", "F2"],
        [F("F1", mtime32=1, vsa_err=0x4E), F("F2", mtime32=2)],
        err=b"touch: cannot update times of 'F1'\n", exit=1,
        expect={0: {"mtime32": 1}, 1: {"mtime32": T_2024}},
        counters={"vsa": 2})
    add("update-note-once", "touch", ["F1", "F2"],
        [F("F1", mtime32=1, vsa_err=0xE2), F("F2", mtime32=2, vsa_err=0xE2)],
        err=NOTE_TOUCH, exit=0,
        expect={0: {"mtime32": 1}, 1: {"mtime32": 2}}, counters={"vsa": 2})
    add("update-note-then-create", "touch", ["F1", "NEW"],
        [F("F1", mtime32=1, vsa_err=0xE2), F("NEW", exist=0)],
        err=NOTE_TOUCH, exit=0,
        expect={0: {"mtime32": 1},
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 1})
    add("update-note-then-other-fail", "touch", ["F1", "F2"],
        [F("F1", mtime32=1, vsa_err=0xE2),
         F("F2", mtime32=2, vsa_err=0x4E)],
        err=NOTE_TOUCH + b"touch: cannot update times of 'F2'\n", exit=1,
        expect={0: {"mtime32": 1}, 1: {"mtime32": 2}}, counters={"vsa": 2})
    add("update-novol", "touch", ["F1"],
        [F("F1", mtime32=1, vsa_err=0x45)],
        err=b"touch: cannot update times of 'F1'\n", exit=1,
        expect={0: {"mtime32": 1}}, counters={"vsa": 1})
    add("update-eperm", "touch", ["F1"],
        [F("F1", mtime32=1, vsa_err=0xF1)],
        err=b"touch: cannot update times of 'F1'\n", exit=1,
        expect={0: {"mtime32": 1}}, counters={"vsa": 1})
    add("update-clock-error", "touch", ["F1"],
        [F("F1", mtime32=1)], clock_err=0xE2,
        expect={0: {"mtime32": 0xFFFFFFFF}}, counters={"vsa": 1})
    add("update-clock-zero", "touch", ["F1"],
        [F("F1", mtime32=1)], clock=b"\x00\x00\x00\x00",
        expect={0: {"mtime32": 0xFFFFFFFF}}, counters={"vsa": 1})
    add("update-clock-invalid-date", "touch", ["F1"],
        [F("F1", mtime32=1)], clock=CLK_BAD,
        expect={0: {"mtime32": 0xFFFFFFFF}}, counters={"vsa": 1})
    add("update-directory", "touch", ["F1"],
        [F("F1", mode=0o040755, storage=0x0D, ftype=0x0F, mtime32=1)],
        expect={0: {"mode": 0o040755, "storage": 0x0D, "mtime32": T_2024}},
        counters={"vsa": 1})
    add("update-gfi-fail-race", "touch", ["F1"],
        [F("F1", mtime32=1, gfi_err=0x4E)],
        expect={0: {"exist": 1, "mtime32": 1}}, counters={"vsa": 0})
    add("update-c-gfi-fail", "touch", ["-c", "F1"],
        [F("F1", mtime32=1, gfi_err=0x4E)],
        expect={0: {"exist": 1, "mtime32": 1}}, counters={"vsa": 0})
    add("missing-c-no-slot", "touch", ["-c", "NOPE"], exit=0,
        counters={"vsa": 0})
    add("missing-c-empty", "touch", ["-c", ""], exit=0,
        counters={"vsa": 0})
    add("create-basic", "touch", ["NEW"],
        [F("NEW", exist=0, uid=9, gid=9, mode=0o100777)],
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 0, "vsa": 0})
    add("create-dot-path", "touch", ["./NEW"],
        [F("NEW", exist=0)],
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 2, "vsa": 0})
    add("create-absolute", "touch", ["/NEW"],
        [F("NEW", exist=0)],
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 0, "vsa": 0})
    add("create-double-slash", "touch", ["//NEW"],
        [F("NEW", exist=0)],
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"getpfx": 0, "vsa": 0})
    add("create-multiple", "touch", ["NEW1", "NEW2"],
        [F("NEW1", exist=0), F("NEW2", exist=0)],
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024}),
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 0})
    add("create-duplicate-race", "touch", ["F1"],
        [F("F1", mtime32=1, gfi_err=0x46)],
        expect={0: {"exist": 1, "mtime32": 1}}, counters={"vsa": 0})
    add("create-cerr-deny", "touch", ["NEW"],
        [F("NEW", exist=0, create_err=0x4E)],
        err=b"touch: cannot create 'NEW'\n", exit=1,
        expect={0: {"exist": 0}}, counters={"vsa": 0})
    add("create-cerr-enosys", "touch", ["NEW"],
        [F("NEW", exist=0, create_err=0xE2)],
        err=b"touch: cannot create 'NEW'\n", exit=1,
        expect={0: {"exist": 0}}, counters={"vsa": 0})
    add("create-cerr-nospace", "touch", ["NEW"],
        [F("NEW", exist=0, create_err=0x48)],
        err=b"touch: cannot create 'NEW'\n", exit=1,
        expect={0: {"exist": 0}}, counters={"vsa": 0})
    add("create-open-fail", "touch", ["NEW"],
        [F("NEW", exist=0, open_err=0x4E)],
        err=b"touch: cannot create 'NEW'\n", exit=1,
        expect={0: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 0})
    add("create-slot-missing", "touch", ["NOPE"],
        err=b"touch: cannot create 'NOPE'\n", exit=1, counters={"vsa": 0})
    add("create-empty-path", "touch", [""],
        err=b"touch: cannot create ''\n", exit=1, counters={"vsa": 0})
    add("create-long-path-65", "touch", ["A" * 65],
        err=("touch: cannot create '" + "A" * 65 + "'\n").encode(), exit=1,
        counters={"vsa": 0})
    add("create-long-path-c", "touch", ["-c", "A" * 65], exit=0,
        counters={"vsa": 0})
    add("multi-mixed", "touch", ["F1", "NEW", "NOPE"],
        [F("F1", mtime32=1, vsa_err=0x4E), F("NEW", exist=0)],
        err=(b"touch: cannot update times of 'F1'\n"
             b"touch: cannot create 'NOPE'\n"), exit=1,
        expect={0: {"mtime32": 1},
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 1})
    add("multi-create-fail-order", "touch", ["NEW1", "NEW2"],
        [F("NEW1", exist=0, create_err=0x4E), F("NEW2", exist=0)],
        err=b"touch: cannot create 'NEW1'\n", exit=1,
        expect={0: {"exist": 0},
                1: expect_slot({"mdate": D_2024, "mtime": TM_2024})},
        counters={"vsa": 0})
    add("c-mixed", "touch", ["-c", "F1", "NOPE", "F2"],
        [F("F1", mtime32=1), F("F2", mtime32=2)],
        expect={0: {"mtime32": T_2024}, 1: {"mtime32": T_2024}},
        counters={"getpfx": 0, "vsa": 2})
    add("note-plus-create-fail", "touch", ["F1", "NEW"],
        [F("F1", mtime32=1, vsa_err=0xE2),
         F("NEW", exist=0, create_err=0x4E)],
        err=NOTE_TOUCH + b"touch: cannot create 'NEW'\n", exit=1,
        expect={0: {"mtime32": 1}, 1: {"exist": 0}},
        counters={"vsa": 1})

    return C


def main():
    work = Path(tempfile.mkdtemp(prefix="a3058-sim."))
    try:
        bins = find_bins(work)
        stub, gate, halt = build_stub(work)
        g = Guest(work, bins, stub, gate, halt)
        cases = build_cases()
        npass = 0
        per_tool = {}
        for c in cases:
            status, out, err, slotbytes, st = g.run(
                c["tool"], c["args"], c["files"], c["clock"],
                c["clock_err"], c["sfi_err"])
            probs = []
            if status != c["exit"]:
                probs.append(f"exit {status} != {c['exit']}")
            if norm(out) != c["out"]:
                probs.append(f"stdout {norm(out)[:200]!r} != {c['out'][:200]!r}")
            if norm(err) != c["err"]:
                probs.append(f"stderr {norm(err)[:240]!r} != {c['err'][:240]!r}")
            for i, want in c["expect"].items():
                got = slot_state(st, i)
                for k, v in want.items():
                    if got[k] != v:
                        probs.append(f"slot{i}.{k}={got[k]:#x} != {v:#x}")
            if c["counters"]:
                gotc = state_counters(st)
                for k, v in c["counters"].items():
                    if gotc[k] != v:
                        probs.append(f"counter {k}={gotc[k]} != {v}")
            per_tool.setdefault(c["tool"], [0, 0])
            per_tool[c["tool"]][1] += 1
            if probs:
                print(f"FAIL {c['tool']}/{c['name']}: " + "; ".join(probs))
            else:
                npass += 1
                per_tool[c["tool"]][0] += 1
                print(f"pass {c['tool']}/{c['name']} (exit={status}, {len(out)}B stdout)")
        print(f"A2-3058: {npass}/{len(cases)} cases pass (" +
              ", ".join(f"{t} {per_tool[t][0]}/{per_tool[t][1]}"
                        for t in sorted(per_tool)) + ")")
        return 0 if npass == len(cases) else 1
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
