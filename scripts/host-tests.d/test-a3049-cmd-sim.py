#!/usr/bin/env python3
"""A2-3049: shipped-65C02 /bin/{ls,stat,du,df} command-option HOST suite.

Runs the ACTUAL shipped 65C02 guest binaries extracted from
maux-direct-workstation.hdv /bin via a2minix (default; requires both the card
and a2minix) under a2emu65 with a $FF00 MAUX syscall stub.  The explicit
--targets-only opt-in runs the freshly built build/bin/maux-llvm targets and
marks its final summary TARGET-ONLY, never shipped-card evidence; host GNU
tools are never used.  The stub implements MLI
OPEN/READ/WRITE/CLOSE/GFI+EOF/mode extension/SET_MARK/GET_MARK/GETEOF/FDSTAT/
TICK/CLOCK plus SYS_VSTATFS/VROOT/DEVLIST/ONLINE/GETPFX over in-memory
flat-name slots; path matching uses the final component, so D1/FILE resolves
to the FILE slot.  Directories are slot-resident 512B ProDOS dir blocks.
Per-slot GFI/OPEN error injection ($BF78/$BF7C) models permission failures
without host mocks.  0 MAME boots.  Expected outputs are independent Python
models of the shipped C contracts (guest CR $8D shown as LF, hi-bit masked).
Missing binaries/emu/merlin = FAIL, never SKIP.  GETPFX supplies the root
prefix '/' so maux_mkpath dot paths are covered; VROOT/mount enumeration and
trees needing more than 3 slots stay out of scope.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EMU = Path(os.environ.get("A2EMU65", str(ROOT / "tools/a2emu65")))
MERLIN = ROOT / "toolchains/.install/maux-tools/bin/merlin32"
HDV = Path(os.environ.get("A2_3049_HDV", str(ROOT / "build/disks/maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get("A2_3049_A2MINIX", str(ROOT / "build/tools/a2minix")))
TOOLS = ("ls", "stat", "du", "df")
# In-memory FS layout shared with the stub (state page $BF00).
STDIN_ADDR, STDOUT_ADDR, STDERR_ADDR = 0xBE00, 0xC900, 0xCD00
SLOT_BASES = [0xBA00, 0xC100, 0xC500]
HALT_PC = 0xFFF0

STUB_SRC = "* stub.s -- $FF00 maux syscall gate for a2emu65 (A2-2996 probe)\n* ZP scratch $10-$17. State page $BF00 (see runner).\n            org   $F880\nZP_P        equ   $10\nZP_PHI      equ   $11\nZP_CALL     equ   $12\nZP_RES      equ   $13\nZP_CFLAG    equ   $14\nZP_B        equ   $15\nZP_BHI      equ   $16\nZP_TMP      equ   $17\nST          equ   $BF00\nST_EXIT     equ   $BF10\nST_BRKLO    equ   $BF11\nST_BRKHI    equ   $BF12\nFDTAB       equ   $BF18\nSLOTLEN     equ   $BF58\nSLOTFLG     equ   $BF60\nSLOTGERR    equ   $BF78\nSLOTOPERR   equ   $BF7C\nNAMES       equ   $BFB0\nHALT        equ   $FFF0\n\nENTRY       sta   $CF24\n            stx   $CF25\n            sty   $CF26\n            ldy   #0\n:svlp       lda   $00,y\n            sta   $CF00,y\n            iny\n            cpy   #$24\n            bcc   :svlp\n            ldy   $CF26\n            lda   $CF24\n            sta   ZP_P\n            ldx   $CF25\n            stx   ZP_PHI\n            sty   ZP_CALL\n            lda   ZP_CALL\n            cmp   #2\n            beq   T_EXIT\n            cmp   #5\n            beq   T_BRK\n            cmp   #11\n            beq   T_FDSTAT\n            cmp   #$C0\n            beq   T_CREATE\n            cmp   #$C1\n            beq   T_DESTROY\n            cmp   #$C8\n            beq   T_OPEN\n            cmp   #$CA\n            beq   T_READ\n            cmp   #$CB\n            beq   T_WRITE\n            cmp   #$CC\n            beq   T_CLOSE\n            cmp   #$CE\n            beq   T_SETMARK\n            cmp   #$CF\n            beq   T_GETMARK\n            cmp   #$D0\n            beq   T_SETEOF\n            cmp   #$D1\n            beq   T_GETEOF\n            cmp   #$C4\n            beq   T_GFI\n            cmp   #$C2\n            beq   T_RENAME\n            cmp   #$C3\n            beq   T_SFI\n            cmp   #10\n            beq   T_TICK\n            cmp   #7\n            beq   T_CLOCK\n            cmp   #35\n            beq   T_VLINK\n            cmp   #34\n            beq   T_VSTATFS\n            cmp   #25\n            beq   T_VROOT\n            cmp   #24\n            beq   T_DEVLIST\n            cmp   #$C5\n            beq   T_ONLINE\n            cmp   #$C7\n            beq   T_GETPFX\n            cmp   #32\n            beq   T_VSETATTR\n            cmp   #$DC\n            beq   T_GETDENTS\n            lda   #$01\n            jmp   FAIL\nT_EXIT      jmp   DOEXIT\nT_BRK       jmp   DOBRK\nT_FDSTAT    jmp   DOFDSTAT\nT_CREATE    jmp   DOCREATE\nT_DESTROY   jmp   DODESTROY\nT_OPEN      jmp   DOOPEN\nT_READ      jmp   DOREAD\nT_WRITE     jmp   DOWRITE\nT_CLOSE     jmp   DOCLOSE\nT_SETMARK   jmp   DOSETMARK\nT_GETMARK   jmp   DOGETMARK\nT_SETEOF    jmp   DOSETEOF\nT_GETEOF    jmp   DOGETEOF\nT_GFI       jmp   DOGFI\nT_RENAME    jmp   DORENAME\nT_SFI       jmp   DOSFI\nT_TICK      jmp   DOTICK\nT_CLOCK     jmp   DOCLOCK\nT_VLINK     jmp   DOVLINK\nT_VSETATTR  jmp   DOVSETATTR\nT_GETDENTS  jmp   DOGETDENTS\nT_VSTATFS   jmp   DOVSTATFS\nT_VROOT     jmp   DOVROOT\nT_DEVLIST   jmp   DOVDEVLIST\nT_ONLINE    jmp   DOVONLINE\nT_GETPFX    jmp   DOVGETPFX\n* -- VSTATFS 34: parm {2,path(2),out(2)}; mode state+$AD: 0=$45, 1=copy canned 28B at $B800 to out, 2=$E2, else $46\n* -- GETDENTS $DC (A2-3765): no native dirent model here; NOSYS\n* -- so the SDK dir reader falls back to legacy dir blocks\nDOGETDENTS  lda   #$E2\n            jmp   FAIL\nDOVSTATFS   lda   $BFAD\n            beq   :vs45\n            cmp   #1\n            beq   :vscopy\n            cmp   #2\n            beq   :vsE2\n            lda   #$46\n            jmp   FAIL\n:vs45       lda   #$45\n            jmp   FAIL\n:vsE2       lda   #$E2\n            jmp   FAIL\n:vscopy     ldy   #3\n            lda   (ZP_P),y\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            sta   ZP_BHI\n            ldx   #0\n:vslp       lda   $B800,x\n            ldy   #0\n            sta   (ZP_B),y\n            inc   ZP_B\n            bne   :vsn\n            inc   ZP_BHI\n:vsn        inx\n            cpx   #28\n            bcc   :vslp\n            jmp   OK0\nDOVROOT     lda   #$01\n            jmp   FAIL\nDOVDEVLIST  lda   #$01\n            jmp   FAIL\nDOVONLINE   lda   #$01\n            jmp   FAIL\nDOVGETPFX   ldy   #1\n            lda   (ZP_P),y\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            sta   ZP_BHI\n            lda   #1\n            ldy   #0\n            sta   (ZP_B),y\n            iny\n            lda   #$2F\n            sta   (ZP_B),y\n            jmp   OK0\nDOEXIT      ldy   #0\n            lda   (ZP_P),y\n                        sta   ST_EXIT\n            ldy   #0\n:rsvlp      lda   $CF00,y\n            sta   $00,y\n            iny\n            cpy   #$24\n            bcc   :rsvlp\n            ldx   $CF25\n            ldy   $CF26\n            jmp   HALT\n* -- BRK: parm +0/+1 addr-or-count, +2 mode. Out: parm = old break\nDOBRK       ldy   #2\n            lda   (ZP_P),y\n            beq   :mode0\n           * mode1 sbrk: new = old + count (parm lo/hi), page rounded\n            lda   ST_BRKLO\n            sta   ZP_B\n            lda   ST_BRKHI\n            sta   ZP_BHI\n            ldy   #0\n            lda   (ZP_P),y\n            clc\n            adc   ZP_B\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            adc   ZP_BHI\n            sta   ZP_BHI\n            jmp   :commit\n:mode0      ldy   #0\n            lda   (ZP_P),y\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            sta   ZP_BHI\n            ldy   #0\n            lda   ZP_B\n            beq   :aligned\n            inc   ZP_BHI\n            bne   :aligned\n            lda   #$01\n            jmp   FAIL\n:aligned    lda   #0\n            sta   ZP_B\n:commit     lda   ZP_BHI\n            cmp   #$C0\n            bcs   :toobig\n            lda   ST_BRKLO\n            ldy   #0\n            sta   (ZP_P),y\n            lda   ST_BRKHI\n            iny\n            sta   (ZP_P),y\n            lda   ZP_B\n            sta   ST_BRKLO\n            lda   ZP_BHI\n            sta   ST_BRKHI\n            jmp   OK0\n:toobig     lda   #$01\n            jmp   FAIL\n* -- FDSTAT: parm+0 = fd, A = tag\nDOFDSTAT    ldy   #0\n            lda   (ZP_P),y\n            cmp   #8\n            bcs   :bad\n            cmp   #3\n            bcc   :std\n            jsr   FDPTR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :bad\n            lda   #3\n            jmp   OKA\n:std        cmp   #0\n            beq   :r\n            cmp   #1\n            beq   :w\n            lda   #$80\n            jmp   OKA\n:r          lda   #1\n            jmp   OKA\n:w          lda   #2\n            jmp   OKA\n:bad        lda   #$01\n            jmp   FAIL\n* exist-check in DOOPEN via $BF70\n* -- OPEN parm: +0 pcount,+1 pathlo,+2 pathhi,+3 iobuflo,+4 hi,+5 ref(out)\nDOOPEN      jsr   MATCHSLOT\n            bcc  :exchk\n            jmp   :fail\n:exchk      ldx   ZP_SLOT\n            lda   $BF70,x\n            beq   :miss46\n            lda   SLOTOPERR,x\n            bne   :openerr\n            jmp   :ZZ101\n:miss46     lda   #$46\n:openerr    jmp   FAIL\n:ZZ101        \n           * find free fd >=3\n            lda   #3\n            sta   ZP_TMP\n:scanfd     jsr   FDADDR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :gotfd\n            inc   ZP_TMP\n            lda   ZP_TMP\n            cmp   #8\n            bcc   :scanfd\n            lda   #$01\n            jmp   FAIL\n:gotfd      ldy   #0\n            lda   #3\n            sta   (ZP_B),y\n            iny\n            ldx   ZP_SLOT\n            lda   SLOTBASE_LO,x\n            sta   (ZP_B),y\n            iny\n            lda   SLOTBASE_HI,x\n            sta   (ZP_B),y\n            iny\n* len from SLOTLEN+2*slot\n            lda   ZP_SLOT\n            asl   a\n            tax\n            lda   SLOTLEN,x\n            sta   (ZP_B),y\n            iny\n            lda   SLOTLEN+1,x\n            sta   (ZP_B),y\n            iny\n            lda   #0\n            sta   (ZP_B),y\n            iny\n            sta   (ZP_B),y\n            iny\n            lda   ZP_SLOT\n            sta   (ZP_B),y\n           * ref out at parm+5; also respect access: just RW mode 3\n            ldy   #5\n            lda   ZP_TMP\n            sta   (ZP_P),y\n            lda   ZP_TMP\n            jmp   OKA\n:fail       lda   #$46\n            jmp   FAIL\n* -- CREATE parm: +0 pcount,+1 pathlo,+2 pathhi,+3 acc,+4 ftyp,+5 auxlo,+6 auxhi,+7 styp\n* exist in $BF70, storage $BF80, ftype $BF88. Dup existing -> $47.\nDOCREATE      lda   #$01\n            jmp   FAIL\nDODESTROY     lda   #$01\n            jmp   FAIL\nDOREAD      jsr   GETFD\n            bcs   :rerr\n           * n = min(req, len-off)\n            ldy   #4\n            lda   (ZP_P),y\n            sta   ZP_CNT\n            iny\n            lda   (ZP_P),y\n            sta   ZP_CNTHI\n            jsr   REMAIN\n           * if req < remain keep req\n            lda   ZP_CNTHI\n            cmp   ZP_REMHI\n            bcc   :have\n            bne   :setrem\n            lda   ZP_CNT\n            cmp   ZP_REM\n            bcc   :have\n:setrem     lda   ZP_REM\n            sta   ZP_CNT\n            lda   ZP_REMHI\n            sta   ZP_CNTHI\n:have       lda   ZP_CNT\n            sta   ZP_SAV\n            lda   ZP_CNTHI\n            sta   ZP_SAVHI\n            jsr   DOCOPY\n            lda   ZP_SAV\n            ldy   #6\n            sta   (ZP_P),y\n            lda   ZP_SAVHI\n            iny\n            sta   (ZP_P),y\n            jmp   OK0\n:rerr       lda   #$01\n            jmp   FAIL\nDOWRITE     jsr   GETFD\n            bcs   :werr\n            ldy   #4\n            lda   (ZP_P),y\n            sta   ZP_CNT\n            iny\n            lda   (ZP_P),y\n            sta   ZP_CNTHI\n            lda   ZP_CNT\n            sta   ZP_SAV\n            lda   ZP_CNTHI\n            sta   ZP_SAVHI\n            jsr   DOCOPYW\n            lda   ZP_SAV\n            ldy   #6\n            sta   (ZP_P),y\n            lda   ZP_SAVHI\n            iny\n            sta   (ZP_P),y\n           * sync SLOTLEN for file-backed fds\n            ldy   #7\n            lda   (ZP_E),y\n            cmp   #$FF\n            beq   :wsdone\n            asl   a\n            tax\n            ldy   #3\n            lda   (ZP_E),y\n            sta   SLOTLEN,x\n            ldy   #4\n            lda   (ZP_E),y\n            sta   SLOTLEN+1,x\n:wsdone     jmp   OK0\n:werr       lda   #$01\n            jmp   FAIL\n* -- CLOSE parm +1 ref\nDOCLOSE     ldy   #1\n            lda   (ZP_P),y\n            cmp   #3\n            bcs  :ZZ1\n            jmp   OK0\n:ZZ1        \n            cmp   #8\n            bcc  :ZZ102\n            jmp   OK0\n:ZZ102        \n            sta   ZP_TMP\n            jsr   FDADDR\n            ldy   #0\n            lda   #0\n            sta   (ZP_B),y\n            jmp   OK0\n* -- SET_MARK parm {2,ref,poslo,mid,hi}; GET_MARK writes pos; SET_EOF trunc; GET_EOF writes len\nDOSETMARK   jsr   GETFD\n            bcs   :e1\n            ldy   #2\n            lda   (ZP_P),y\n            ldy   #5\n            sta   (ZP_B),y\n            ldy   #3\n            lda   (ZP_P),y\n            ldy   #6\n            sta   (ZP_B),y\n            jmp   OK0\n:e1         lda   #$01\n            jmp   FAIL\nDOGETMARK     lda   #$01\n            jmp   FAIL\nDOSETEOF      lda   #$01\n            jmp   FAIL\nDOGETEOF      lda   #$01\n            jmp   FAIL\nDOGFI       jsr   MATCHSLOT\n            bcc   :gmatch\n            jmp   :gfail\n:gmatch     ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :gexist\n            jmp   :gfail\n:gexist     lda   SLOTGERR,x\n            bne   :gerr\n            ldy   #3\n            lda   $BF84,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF88,x\n            sta   (ZP_P),y\n            iny\n            lda   #0\n            sta   (ZP_P),y\n            iny\n            sta   (ZP_P),y\n            iny\n            lda   $BF80,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF8C,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF90,x\n            sta   (ZP_P),y\n            iny\n            lda   #0\n:zloop      sta   (ZP_P),y\n            iny\n            cpy   #18\n            bcc   :zloop\n           * mod stamps from slot arrays at parm+10..13\n            lda   ZP_SLOT\n            asl   a\n            tax\n            ldy   #10\n            lda   MDATE,x\n            sta   (ZP_P),y\n            iny\n            lda   MDATE+1,x\n            sta   (ZP_P),y\n            iny\n            lda   MTIME,x\n            sta   (ZP_P),y\n            iny\n            lda   MTIME+1,x\n            sta   (ZP_P),y\n           * A2-2800 ext: +14..16 EOF(slot len), +17 $FF, +18..19 mode at $BFF0+2*slot\n            iny\n            lda   SLOTLEN,x\n            sta   (ZP_P),y\n            iny\n            lda   SLOTLEN+1,x\n            sta   (ZP_P),y\n            iny\n            lda   #0\n            sta   (ZP_P),y\n            iny\n            lda   #$FF\n            sta   (ZP_P),y\n            iny\n            lda   $BFF0,x\n            sta   (ZP_P),y\n            iny\n            lda   $BFF1,x\n            sta   (ZP_P),y\n            jmp   OK0\n:gerr       jmp   FAIL\n:gfail      lda   #$46\n            jmp   FAIL\n* -- SFI $C3: record acc/ftype + mod stamps (touch)\nDOSFI       jmp   DO_SFI\n* -- TICK 10: parm buffer = 5 bytes, mode 0 = no timer\nDOTICK      ldy   #0\n:tickz      lda   #0\n            sta   (ZP_P),y\n            iny\n            cpy   #5\n            bcc   :tickz\n            jmp   OK0\n* -- RENAME $C2: parm +0 pcount,+1 pathlo,+2 pathhi,+3 newlo,+4 hi.\n* src must exist ($46); dst slot pre-seeded exist=0 gets src data+meta,\n* src cleared; dst exists -> $47 (mv falls through to copy path).\nDORENAME      lda   #$01\n            jmp   FAIL\n* ---------- helpers ----------\nZP_CNT      equ   $18\nZP_CNTHI    equ   $19\nZP_REM      equ   $1A\nZP_REMHI    equ   $1B\nZP_SRC      equ   $1C\nZP_SRCHI    equ   $1D\nZP_SLOT     equ   $1E\nZP_E        equ   $1F\nZP_EHI      equ   $20\nZP_SAV      equ   $21\nZP_SAVHI    equ   $22\nZP_DIR      equ   $23\nSLOTBASE_LO equ   $BF64\nSLOTBASE_HI equ   $BF68\nMDATE       equ   $BF94\nMTIME       equ   $BF9C\n* GETFD: A=parm+1 fd -> FDTAB ptr in ZP_B, carry set if bad (A preserved-ish)\nGETFD       ldy   #1\n            lda   (ZP_P),y\nGETFD2      cmp   #8\n            bcs   :bad\n            sta   ZP_TMP\n            jsr   FDADDR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :bad\n            clc\n            rts\n:bad        sec\n            rts\n* FDPTR: A=fd -> ZP_B = &FDTAB[fd]\nFDPTR       sta   ZP_TMP\nFDADDR      lda   ZP_TMP\n            asl   a\n            asl   a\n            asl   a\n            clc\n            adc   #<FDTAB\n            sta   ZP_B\n            lda   #>FDTAB\n            adc   #0\n            sta   ZP_BHI\n            rts\nREMAIN      ldy   #3\n            lda   (ZP_B),y\n            sec\n            ldy   #5\n            sbc   (ZP_B),y\n            sta   ZP_REM\n            ldy   #4\n            lda   (ZP_B),y\n            ldy   #6\n            sbc   (ZP_B),y\n            sta   ZP_REMHI\n            bcc   :neg\n            rts\n:neg        lda   #0\n            sta   ZP_REM\n            sta   ZP_REMHI\n            rts\n* DOCOPY (read): ZP_B=fdentry; buf from parm+2; count ZP_CNT; advance off\nDOCOPY      stz   ZP_DIR\n            lda   ZP_B\n            sta   ZP_E\n            lda   ZP_BHI\n            sta   ZP_EHI\n            jsr   BUFPTR\n            jsr   LOADBASE\n            jmp   :copy\nDOCOPYW     lda   #1\n            sta   ZP_DIR\n            lda   ZP_B\n            sta   ZP_E\n            lda   ZP_BHI\n            sta   ZP_EHI\n            jsr   BUFPTR\n            jsr   LOADBASE\n            bra   :copy\nBUFPTR      ldy   #2\n            lda   (ZP_P),y\n            sta   ZP_SRC\n            iny\n            lda   (ZP_P),y\n            sta   ZP_SRCHI\n            rts\nLOADBASE    ldy   #5\n            lda   (ZP_E),y\n            sta   ZP_REM\n            iny\n            lda   (ZP_E),y\n            sta   ZP_REMHI\n            ldy   #1\n            lda   (ZP_E),y\n            clc\n            adc   ZP_REM\n            sta   ZP_B\n            iny\n            lda   (ZP_E),y\n            adc   ZP_REMHI\n            sta   ZP_BHI\n            rts\n:copy       ldy   #0\n:loop       lda   ZP_CNT\n            ora   ZP_CNTHI\n            beq   :done\n            lda   ZP_DIR\n            bne   :wr\n            lda   (ZP_B),y\n            sta   (ZP_SRC),y\n            bra   :adv\n:wr         lda   (ZP_SRC),y\n            sta   (ZP_B),y\n:adv        inc   ZP_B\n            bne   :s1\n            inc   ZP_BHI\n:s1         inc   ZP_SRC\n            bne   :s2\n            inc   ZP_SRCHI\n:s2         lda   ZP_CNT\n            bne   :s3\n            dec   ZP_CNTHI\n:s3         dec   ZP_CNT\n            bra   :loop\n:done       jsr   ADVANCE\n            rts\nADVANCE     ldy   #5\n            lda   (ZP_E),y\n            clc\n            adc   ZP_SAV\n            sta   (ZP_E),y\n            iny\n            lda   (ZP_E),y\n            adc   ZP_SAVHI\n            sta   (ZP_E),y\n            ldy   #6\n            lda   (ZP_E),y\n            ldy   #4\n            cmp   (ZP_E),y\n            bcc   :advrts\n            bne   :setlen\n            ldy   #5\n            lda   (ZP_E),y\n            ldy   #3\n            cmp   (ZP_E),y\n            bcc   :advrts\n:setlen     ldy   #5\n            lda   (ZP_E),y\n            ldy   #3\n            sta   (ZP_E),y\n            ldy   #6\n            lda   (ZP_E),y\n            ldy   #4\n            sta   (ZP_E),y\n:advrts     rts\n* MATCHSLOT: path ptr parm+1 -> ZP_SLOT, carry clear if match\nMATCHSLOT   ldy   #1\n            lda   (ZP_P),y\n            sta   ZP_SRC\n            iny\n            lda   (ZP_P),y\n            sta   ZP_SRCHI\n            ldy   #0\n            lda   (ZP_SRC),y\n            sta   ZP_CNT\n            lda   #0\n            sta   ZP_SLOT\n:nextslot   lda   ZP_SLOT\n            cmp   #3\n            bcs   :nomatch\n            jsr   ONESLOT\n            bcc   :matched\n            inc   ZP_SLOT\n            bra   :nextslot\n:nomatch    sec\n            rts\n:matched    clc\n            rts\n* ONESLOT: compare request (count-prefixed at ZP_SRC) vs NAMES+16*slot\nONESLOT     lda   ZP_SLOT\n            asl   a\n            asl   a\n            asl   a\n            asl   a\n            clc\n            adc   #<NAMES\n            sta   ZP_B\n            lda   #>NAMES\n            adc   #0\n            sta   ZP_BHI\n            ldy   #0\n            lda   (ZP_SRC),y\n            beq   :nomatch\n            sta   ZP_CNTHI\n           * effective name = final component (after last '/')\n            lda   #1\n            sta   ZP_REM\n            ldy   #1\n:scan       lda   (ZP_SRC),y\n            cmp   #$2F\n            bne   :nx\n            iny\n            sty   ZP_REM\n            bra   :cont\n:nx         iny\n:cont       cpy   ZP_CNTHI\n            bcc   :scan\n            bne   :scandone\n            bra   :scan\n:scandone   lda   ZP_CNTHI\n            sec\n            sbc   ZP_REM\n            clc\n            adc   #1\n            sta   ZP_CNTHI\n            bne   :havecomp\n            ldy   #0\n            lda   (ZP_B),y\n            cmp   #$2F\n            beq   :match\n            bra   :nomatch\n:havecomp   ldx   #0\n:cloop      cpx   ZP_CNTHI\n            beq   :matchlen\n            ldy   ZP_REM\n            lda   (ZP_SRC),y\n            and   #$7F\n            jsr   UPPER\n            sta   ZP_TMP\n            ldy   #0\n            lda   (ZP_B),y\n            cmp   ZP_TMP\n            bne   :nomatch\n            inc   ZP_B\n            bne   :s1\n            inc   ZP_BHI\n:s1         inc   ZP_REM\n            inx\n            bra   :cloop\n:matchlen   ldy   #0\n            lda   (ZP_B),y\n            cmp   #$20\n            beq   :match\n            cmp   #0\n            beq   :match\n:nomatch    sec\n            rts\n:match      clc\n            rts\nUPPER       cmp   #$61\n            bcc   :ret\n            cmp   #$7B\n            bcs   :ret\n            and   #$5F\n:ret        rts\n\n* -- CLOCK 7: copy 4 state bytes $BFA4..$BFA7 to (ZP_P); $BFA8 fail flag\nDOCLOCK     lda   #$01\n            jmp   FAIL\nDO_SFI      jsr   MATCHSLOT\n            bcs   :sfail\n            ldx   ZP_SLOT\n            lda   $BFA9,x\n            beq   :sfok\n            lda   #$01\n            jmp   FAIL\n:sfok       ldy   #3\n            lda   (ZP_P),y\n            sta   $BF84,x\n            iny\n            lda   (ZP_P),y\n            sta   $BF88,x\n            txa\n            asl   a\n            tax\n            ldy   #10\n            lda   (ZP_P),y\n            sta   MDATE,x\n            iny\n            lda   (ZP_P),y\n            sta   MDATE+1,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME+1,x\n            jmp   OK0\n:sfail      lda   #$46\n            jmp   FAIL\n* -- VLINK 35: parm +1 oldptr,+3 newptr (count-prefixed via MKPATH).\n* old must exist ($46), new slot pre-seeded exist=0 ($47 if exists/matchless);\n* dst gets copy of src bytes+meta+stamps, exist=1; src kept (hard link).\nDOVLINK       lda   #$01\n            jmp   FAIL\nDOVSETATTR    lda   #$01\n            jmp   FAIL\nOK0         lda   #0\nOKA         sta   ZP_RES\n            lda   #0\n            sta   ZP_CFLAG\n            jmp   RETN\nFAIL        sta   ZP_RES\n            lda   #1\n            sta   ZP_CFLAG\nRETN        lda   ZP_CFLAG\n            beq   :noc\n            sec\n            bcs   :svres\n:noc        clc\n:svres      lda   ZP_RES\n            sta   $CF27\n            php\n            pla\n            sta   $CF28\n            ldy   #0\n:rsvlp      lda   $CF00,y\n            sta   $00,y\n            iny\n            cpy   #$24\n            bcc   :rsvlp\n            ldx   $CF25\n            ldy   $CF26\n            lda   $CF28\n            pha\n            plp\n            lda   $CF27\n            rts\n"

def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def find_bins(work, targets_only=False):
    """Shipped-card binaries by default: extract HDV /bin via a2minix and
    assert provenance against freshly built targets when present.  Only the
    explicit --targets-only opt-in uses build/bin/maux-llvm targets, and its
    summary is marked TARGET-ONLY (not shipped-card evidence). Missing = FAIL."""
    bins = {}
    llvm = ROOT / "build/bin/maux-llvm"
    expected = {t: llvm / (t + ".bin") for t in TOOLS}
    if targets_only:
        for t in TOOLS:
            p = expected[t]
            if not p.is_file() or p.stat().st_size == 0:
                fail(f"--targets-only: missing built 65C02 target {p}")
            bins[t] = p
        src = f"TARGET-ONLY built targets under {llvm} (not shipped-card evidence)"
        print(f"binaries: {src}")
    else:
        if not HDV.is_file():
            fail(f"shipped workstation card not found: {HDV} "
                 f"(build scripts/build-direct-workstation-image.sh, or pass "
                 f"--targets-only for an explicit built-target run)")
        if not A2MINIX.is_file():
            fail(f"a2minix not found: {A2MINIX} (required to extract shipped "
                 f"/bin binaries from card {HDV}; build cmd/a2minix, or pass "
                 f"--targets-only for an explicit built-target run)")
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
        src = f"shipped-card HDV {HDV} (card-extracted /bin)"
        print(f"binaries: {src}")
    for t in TOOLS:
        d = bins[t].read_bytes()
        print(f"  /bin/{t}: {len(d)}B md5={hashlib.md5(d).hexdigest()}")
    return bins


def build_stub(work):
    """Assemble the two stub placements; returns {lc_linked: (stub, gate)}, halt.

    Flat guests keep the stub at $F880.  A2-4226: an LC-linked guest (link-lc.ld)
    owns $D000-$FEFF of LC bank 1, and its crt0 copy of .lc overwrote the $F880
    stub once ls grew past it, so that variant runs from LC bank 2 at $D000:
    $FF00 is BIT $C080 / JMP $D000 and $FF10 is PHP / BIT $C08B x2 / PLP / RTS.
    A guest that makes the stub touch $C08x would swap it out (df's 4 KiB image
    does), which is why flat guests do not use it."""
    if not MERLIN.exists():
        fail(f"merlin32 not found at {MERLIN}")
    if not EMU.exists():
        fail(f"a2emu65 not found at {EMU} (set A2EMU65 or build tools/a2emu65)")
    tail = b"\x08\x2c\x8b\xc0\x2c\x8b\xc0\x28\x60"
    lc_src = STUB_SRC.replace("org   $F880", "org   $D000").replace(
        "lda   $CF27\n            rts\n", "lda   $CF27\n            jmp   $FF10\n")
    variants = {
        False: ("stub", STUB_SRC, 0x680, b"\x4c\x80\xf8"),            # JMP $F880
        True: ("stublc", lc_src, 0x1000,
               b"\x2c\x80\xc0\x4c\x00\xd0".ljust(0x10, b"\x00") + tail),
    }
    assert lc_src.count("$D000") and "jmp   $FF10" in lc_src
    built = {}
    for lc, (name, text, window, gate_bytes) in variants.items():
        (work / f"{name}.s").write_text(text)
        r = subprocess.run([str(MERLIN), f"{name}.s"], cwd=work, capture_output=True, text=True)
        out = work / name
        if r.returncode != 0 or not out.exists():
            fail("merlin32 assemble of $FF00 stub failed: " + (r.stdout + r.stderr)[-2000:])
        if out.stat().st_size > window:
            fail(f"{name} exceeds its ${window:X}-byte LC window")
        gate = work / f"gate-{name}.bin"; gate.write_bytes(gate_bytes)
        built[lc] = (out, gate)
    halt = work / "halt.bin"; halt.write_bytes(b"\x4c\xf0\xff")   # JMP $FFF0
    return built, halt


class Guest:
    def __init__(self, work, bins, stubs, halt):
        self.work, self.bins = work, bins
        self.stubs, self.halt = stubs, halt

    def run(self, tool, args, stdin=b"", files=(), clock=b"\x00\x00\x00\x00", clock_fail=0, vstatfs_mode=0, vstatfs_blob=b""):
        """files: sequence of (name, bytes). Returns (exit, stdout, stderr, [filebytes])."""
        w = self.work
        argv = [tool] + list(args)
        strs, ptrs, off = b"", [], 0x300
        for a in argv:
            enc = bytes(c | 0x80 for c in a.encode()) + b"\x00"
            ptrs.append(off); strs += enc; off += len(enc)
        argvimg = bytearray(2 * len(argv) + 2)
        argvimg[0] = len(argv)
        for i, p in enumerate(ptrs):
            argvimg[1 + 2 * i] = p & 0xFF; argvimg[2 + 2 * i] = p >> 8
        (w / "argv.bin").write_bytes(bytes(argvimg))
        (w / "strs.bin").write_bytes(strs)
        (w / "stdin.bin").write_bytes(stdin)
        state = bytearray(256)
        state[0x10] = 0xFF  # exit status: none-yet sentinel

        def fd(i, mode, base, ln, slot=0xFF):
            o = 0x18 + i * 8
            state[o] = mode; state[o + 1] = base & 0xFF; state[o + 2] = base >> 8
            state[o + 3] = ln & 0xFF; state[o + 4] = ln >> 8; state[o + 7] = slot

        fd(0, 1, STDIN_ADDR, len(stdin)); fd(1, 2, STDOUT_ADDR, 0); fd(2, 2, STDERR_ADDR, 0)
        state[0xAD] = vstatfs_mode
        (w / "canned.bin").write_bytes(bytes(vstatfs_blob) + b"\x00" * (28 - len(vstatfs_blob)))
        state[0xA4:0xA8] = clock
        state[0xA8] = clock_fail
        for i, entry in enumerate(files):
            nm, data = entry[0], entry[1]
            meta = entry[2] if len(entry) > 2 else {}
            (w / f"file{i}.bin").write_bytes(data)
            state[0x58 + 2 * i] = len(data) & 0xFF; state[0x59 + 2 * i] = len(data) >> 8
            state[0x60 + i] = 1
            state[0x64 + i] = SLOT_BASES[i] & 0xFF; state[0x68 + i] = SLOT_BASES[i] >> 8
            no = 0xB0 + 16 * i
            state[no:no + len(nm)] = nm.encode()
            state[0x70 + i] = meta.get("exist", 1)        # $BF70 SLOTEXIST
            state[0x74 + i] = meta.get("nonempty", 0)     # $BF74 SLOTNONEMPTY
            state[0x80 + i] = meta.get("storage", 0x01)   # $BF80 SLOTSTOR
            state[0x84 + i] = meta.get("access", 0x03)    # $BF84 SLOTACC (R+W)
            state[0x88 + i] = meta.get("ftype", 0x04)     # $BF88 SLOTFTYP (TXT)
            blk = meta.get("blocks", 1 if data else 0)
            state[0x8C + i] = blk & 0xFF; state[0x90 + i] = (blk >> 8) & 0xFF
            state[0x94 + 2 * i] = meta.get("mdate", 0) & 0xFF; state[0x95 + 2 * i] = (meta.get("mdate", 0) >> 8) & 0xFF
            state[0x9C + 2 * i] = meta.get("mtime", 0) & 0xFF; state[0x9D + 2 * i] = (meta.get("mtime", 0) >> 8) & 0xFF
            state[0xA9 + i] = meta.get("utime_fail", meta.get("sfi_fail", 0))
            state[0x78 + i] = meta.get("gfi_err", 0)      # $BF78 SLOTGERR
            state[0x7C + i] = meta.get("open_err", 0)     # $BF7C SLOTOPERR
            _mode = meta.get("mode", 0o100644)
            state[0xF0 + 2 * i] = _mode & 0xFF; state[0xF1 + 2 * i] = (_mode >> 8) & 0xFF
            for j in range(len(nm), 16):
                state[no + j] = 0x20
        (w / "state.bin").write_bytes(bytes(state))
        # Files load FIRST: a 4 KiB df image at SLOT0 ($BA00) spans the state
        # page ($BF00) and stdout ($C900); state/canned/stdin loads after it
        # must win their own bytes (image sb bytes 256+ are never parsed).
        lc = tool == "ls"  # the only LC-linked tool in TOOLS
        stub, gate = self.stubs[lc]
        loads = [f"main:0x{SLOT_BASES[i]:04X}:{w/f'file{i}.bin'}" for i in range(len(files))]
        loads += [f"main:0x0800:{self.bins[tool]}", f"main:0x0200:{w/'argv.bin'}",
                 f"main:0x0300:{w/'strs.bin'}", f"main:0x{STDIN_ADDR:04X}:{w/'stdin.bin'}",
                 f"main:0xBF00:{w/'state.bin'}", f"main:0xB800:{w/'canned.bin'}",
                 f"rom:0xFF00:{gate}", f"lchi:0xFF00:{gate}",
                 f"rom:0xFFF0:{self.halt}", f"lchi:0xFFF0:{self.halt}"]
        loads += ([f"lcb2:0xD000:{stub}"] if lc
                  else [f"rom:0xF880:{stub}", f"lchi:0xF880:{stub}"])
        cmd = [str(EMU)] + sum([["--load", l] for l in loads], []) + [
            "--pc", "0x0800", "--halt-pc", f"0x{HALT_PC:04X}", "--lc-ram",
            "--max-cycles", "40000000",
            "--dump", "main:0xBF00:256",
            "--dump", f"main:0x{STDOUT_ADDR:04X}:1024",
            "--dump", f"main:0x{STDERR_ADDR:04X}:512"]
        for i in range(len(files)):
            cmd += ["--dump", f"main:0x{SLOT_BASES[i]:04X}:2048"]
        r = subprocess.run(cmd, capture_output=True, timeout=120)
        out = r.stdout.decode("latin-1")
        dumps = [(int(m.group(1), 16), bytes(int(x, 16) for x in m.group(2).split()))
                 for m in re.finditer(r"main:\$([0-9A-F]{4}):([0-9A-F ]+)", out)]
        halt = re.search(r"HALT=(\S+) cycles=(\d+)", out)
        if len(dumps) < 3 or not halt or halt.group(1) != "HALT_PC":
            fail(f"{tool} {args}: no HALT_PC (halt={halt.groups() if halt else None})")
        st = dumps[0][1]
        if st[0x10] == 0xFF:
            fail(f"{tool} {args}: SYS_EXIT never reached (exit sentinel intact)")

        def fdlen(i):
            o = 0x18 + i * 8
            return st[o + 3] | (st[o + 4] << 8)

        filebytes = []
        for i in range(len(files)):
            ln = st[0x58 + 2 * i] | (st[0x59 + 2 * i] << 8)
            filebytes.append(dumps[3 + i][1][:ln])
        return st[0x10], dumps[1][1][:fdlen(1)], dumps[2][1][:fdlen(2)], filebytes, st


def norm(b):
    """Guest bytes -> comparison form: $8D terminator shown as LF, hi bit masked."""
    return bytes(10 if c == 0x8D else c & 0x7F for c in b)


def lines_of(data):
    """Split on $8D or $0D (both terminate guest lines; a CRLF pair is
    therefore two terminators with an empty line between). Returns
    [(content, terminated)]; no phantom final line."""
    out, cur = [], bytearray()
    for c in data:
        if c in (0x8D, 0x0D):
            out.append((bytes(cur), True)); cur = bytearray()
        else:
            cur.append(c)
    if cur:
        out.append((bytes(cur), False))
    return out


def emit(lines):
    """Norm-form output for lines each terminated (guest CR shown as LF)."""
    return b"".join(norm(c) + b"\n" for c in lines)


def numkey(c):
    i = 0
    while i < len(c) and c[i:i + 1] == b" ":
        i += 1
    sign = -1 if c[i:i + 1] == b"-" else 1
    if c[i:i + 1] == b"-":
        i += 1
    j = i
    while j < len(c) and 48 <= c[j] <= 57:
        j += 1
    return sign * (int(c[i:j]) if j > i else 0)



# ---- A2-3049 independent models (from shipped C contracts) ----
import datetime

def prodos_time(date, time):
    mdays = [0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334]
    y = date >> 9; m = (date >> 5) & 0x0F; d = date & 0x1F
    if date == 0:
        return 0
    y += 2000 if y < 40 else 1900
    days = (y - 1970) * 365 + (y - 1969) // 4 + mdays[m - 1] + d - 1
    if m > 2 and (y & 3) == 0:
        days += 1
    return ((days * 24 + ((time >> 8) & 0x1F)) * 3600 + (time & 0x3F) * 60) & 0xFFFFFFFF

def fmt_date(mdate, mtime):
    """A2-4194 12-char date.  The stub fails SYS_CLOCK, so ls has no current
    time and always prints the "Mon DD  YYYY" form; 12 dashes when unset."""
    t = prodos_time(mdate, mtime)
    if t == 0:
        return "-" * 12
    dt = datetime.datetime(1970, 1, 1) + datetime.timedelta(seconds=t)
    mon = "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split()[dt.month - 1]
    return f"{mon} {dt.day:2d}  {dt.year:04d}"

def perm_str(mode):
    t = mode & 0o170000
    out = ['d' if t == 0o040000 else 'l' if t == 0o120000 else 'b' if t == 0o060000
           else 'c' if t == 0o020000 else 'p' if t == 0o010000 else '-']
    rwx = "rwxrwxrwx"
    for i in range(9):
        out.append(rwx[i] if mode & (0o400 >> i) else '-')
    if mode & 0o4000: out[3] = 's' if mode & 0o100 else 'S'
    if mode & 0o2000: out[6] = 's' if mode & 0o010 else 'S'
    if mode & 0o1000: out[9] = 't' if mode & 0o001 else 'T'
    return "".join(out)

def stat_size(meta, datalen):
    if meta.get("storage", 0x01) == 0x0F:
        return 0
    if meta.get("storage", 0x01) == 0x0D:
        return meta.get("blocks", 0) << 9
    return datalen

def type_name(mode):
    t = mode & 0o170000
    if t == 0o040000: return "directory"
    if t == 0o020000: return "character special file"
    if t == 0o010000: return "fifo"
    return "regular file"

def stat_default(name, meta, datalen):
    mode = meta.get("mode", 0o100644)
    size = stat_size(meta, datalen)
    blk = (size + 511) // 512
    m = mode & 0o777
    fc = 'd' if (mode & 0o170000) == 0o040000 else 'c' if (mode & 0o170000) == 0o020000 else '-'
    chain = "".join(c if (m & b) else '-' for c, b in
                    zip("rwxrwxrwx", [0o400,0o200,0o100,0o040,0o020,0o010,0o004,0o002,0o001]))
    return (f"  File: {name}\n  Size: {size:<10} Blocks: {blk:<6} {type_name(mode)}\n"
            f"Access: (0{m:03o}/{fc}{chain})  Uid: 0  Gid: 0\n").encode()

def stat_fmt(fmt, name, meta, datalen):
    mode = meta.get("mode", 0o100644)
    size = stat_size(meta, datalen)
    blk = (size + 511) // 512
    out = []
    i = 0
    while i < len(fmt):
        c = fmt[i]
        if c != '%' or i + 1 >= len(fmt):
            out.append(c); i += 1; continue
        i += 1; sp = fmt[i]; i += 1
        if sp == '%': out.append('%')
        elif sp == 'n': out.append(name)
        elif sp == 's': out.append(str(size))
        elif sp == 'b': out.append(str(blk))
        elif sp == 'F': out.append(type_name(mode))
        elif sp == 'a': out.append(format(mode & 0o777, 'o'))
        elif sp == 'f': out.append(format(mode, 'x'))
        elif sp == 'u': out.append('0')
        elif sp == 'g': out.append('0')
        else: out.append('%' + sp)
    return ("".join(out) + "\n").encode()

def dir_block(entries):
    """512B ProDOS dir block: 39B entries, slot0 header. entries: dicts
    name/storage/ptype/blocks/size/aux."""
    blk = bytearray(512)
    blk[4] = 0xF0
    blk[0x23] = 39
    blk[0x24] = 13
    blk[0x25] = len(entries) & 0xFF; blk[0x26] = (len(entries) >> 8) & 0xFF
    for idx, e in enumerate(entries):
        off = 4 + 39 * (idx + 1)
        nm = e["name"].encode()
        blk[off] = ((e.get("storage", 1) & 0xF) << 4) | (len(nm) & 0xF)
        blk[off+1:off+1+len(nm)] = nm
        blk[off+0x10] = e.get("ptype", 0x04)
        blk[off+0x13] = e.get("blocks", 0) & 0xFF; blk[off+0x14] = (e.get("blocks", 0) >> 8) & 0xFF
        sz = e.get("size", 0)
        blk[off+0x15] = sz & 0xFF; blk[off+0x16] = (sz >> 8) & 0xFF; blk[off+0x17] = (sz >> 16) & 0xFF
        blk[off+0x1F] = e.get("aux", 0) & 0xFF; blk[off+0x20] = (e.get("aux", 0) >> 8) & 0xFF
    return bytes(blk)

def lsx_cols(widths, width):
    n = len(widths)
    if n <= 0: return 1, []
    width = max(1, min(width, 255))
    cap = min(64, n)
    for cols in range(cap, 1, -1):
        rows = (n + cols - 1) // cols
        total = 0; colw = []; ok = True
        for c in range(cols):
            lo = c * rows; hi = min(lo + rows, n)
            w = max(widths[lo:hi]) if hi > lo else 0
            total += w
            if c + 1 < cols: total += 2
            if total > width: ok = False; break
            colw.append(w)
        if ok: return cols, colw
    return 1, [0]

def ls_multi(names, width=80, inode=False):
    widths = [len(nm) + (2 if inode else 0) for nm in names]
    cols, colw = lsx_cols(widths, width)
    rows = (len(names) + cols - 1) // cols
    out = []
    for r in range(rows):
        line = ""
        for c in range(cols):
            idx = c * rows + r
            if idx >= len(names): continue
            cell = ("? " if inode else "") + names[idx]
            line += cell
            if c + 1 < cols and idx + rows < len(names):
                line += " " * (colw[c] - widths[idx] + 2)
        out.append(line)
    return ("\n".join(out) + ("\n" if out else "")).encode()

def du_kb(b512):
    return (b512 + 1) // 2

def df_human(kib):
    unit = 1024; suf = 'K'
    if kib >= 1024 * 1024:
        unit = 1024 * 1024; suf = 'M'
        if kib >= 1024 * 1024 * 1024:
            unit *= 1024; suf = 'G'
    if kib < 1024:
        return str(kib)
    return f"{kib // unit}.{(kib % unit) * 10 // unit}{suf}"

def df_usage(total, free):
    free = min(free, total)
    used = total - free
    pct = (used * 100 + total - 1) // total if total else 0
    return total, used, free, pct

def df_rows(path, zones, inodes, human=False, inodes_only=False):
    out = ""
    if not inodes_only:
        t, u, f, p = zones
        if human:
            out += "Filesystem 1K-blocks Used Available Use% Mounted-on\n"
            out += f"{path} {df_human(t)} {df_human(u)} {df_human(f)} {p}% {path}\n"
        else:
            out += "Filesystem 1K-blocks Used Available Use% Mounted-on\n"
            out += f"{path} {t} {u} {f} {p}% {path}\n"
    if inodes_only or not human:
        t, u, f, p = inodes
        out += "MINIX2-inodes Inodes IUsed IFree IUse%\n"
        out += f"{path} {t} {u} {f} {p}%\n"
    return out.encode()

def canned_statfs(total_b, free_b, total_i, free_i, bs=1024):
    b = bytearray(28)
    def put32(off, v):
        b[off] = v & 0xFF; b[off+1] = (v >> 8) & 0xFF; b[off+2] = (v >> 16) & 0xFF; b[off+3] = (v >> 24) & 0xFF
    put32(0, total_b); put32(4, free_b); put32(8, total_i); put32(12, free_i)
    b[16] = bs & 0xFF; b[17] = (bs >> 8) & 0xFF
    return bytes(b)

def minix_image(ninodes=16, imap_b=1, zmap_b=1, firstdata=None, zones=8,
                imap=None, zmap=None, magic=0x2478, log_zone=0, state=0):
    if firstdata is None:
        itab = (ninodes * 64 + 1023) // 1024
        firstdata = 2 + imap_b + zmap_b + itab
    img = bytearray((2 + imap_b + zmap_b) * 1024)
    sb = 1024
    def w16(off, v): img[off] = v & 0xFF; img[off+1] = (v >> 8) & 0xFF
    def w32(off, v):
        for i in range(4): img[off+i] = (v >> (8*i)) & 0xFF
    w16(sb+0, ninodes); w16(sb+2, 0); w16(sb+4, imap_b); w16(sb+6, zmap_b)
    w16(sb+8, firstdata); w16(sb+10, log_zone); w32(sb+12, 0); w16(sb+16, magic); w16(sb+18, state); w32(sb+20, zones)
    if imap: img[2048:2048+len(imap)] = imap
    if zmap: img[(2+imap_b)*1024:(2+imap_b)*1024+len(zmap)] = zmap
    return bytes(img)

USAGE_LS = b"usage: ls [-lani-dR1C] [--color[=auto|always|never]] [path...]\n"
USAGE_STAT = b"usage: stat [-c format] file...\n"
USAGE_DU = b"usage: du [-a] [-s] [-k] [path...]\n"
USAGE_DF = b"usage: df [-h] [-i] [image]\n"
NOENT = "No such file or directory"
# ProDOS packed date 2024-03-15, time 12:30 (template CLOCK_DATE/TIME)
MD = (24 << 9) | (3 << 5) | 15
MT = (12 << 8) | 30

def build_cases():
    T = []
    def add(name, tool, args, files=(), out=b"", exit=0, err=b"", vfs_mode=0, vfs_blob=b""):
        T.append((name, tool, list(args), b"", list(files), out, exit, err, vfs_mode, vfs_blob))
    def F(nm, data, meta=None):
        m = dict(meta or {})
        return (nm, data, m)
    def DIR(nm, entries, meta=None):
        m = {"storage": 0x0D, "ftype": 0x0F, "mode": 0o040755, "blocks": 2, "mdate": MD, "mtime": MT}
        m.update(meta or {})
        return (nm, dir_block(entries), m)

    def ent(name, ptype=0x04, blocks=1, size=0, storage=1):
        return {"name": name, "ptype": ptype, "blocks": blocks, "size": size, "storage": storage}

    def lline(name, meta, datalen):
        return (f"{perm_str(meta.get('mode', 0o100644))}  1 {'0':<4} {'0':<4} {stat_size(meta, datalen):>6} "
                f"{fmt_date(meta.get('mdate', 0), meta.get('mtime', 0))} {name}\n").encode()

    # ================= STAT =================
    F1M = {"mode": 0o100644, "blocks": 3, "mdate": MD, "mtime": MT}
    F1 = F("F1", b"x" * 1000, F1M)
    D1M = {"storage": 0x0D, "ftype": 0x0F, "mode": 0o040755, "blocks": 4, "mdate": MD, "mtime": MT}
    add("stat-default-file", "stat", ["F1"], [F1], stat_default("F1", F1M, 1000))
    add("stat-default-dir", "stat", ["D1"], [F("D1", b"", D1M)], stat_default("D1", D1M, 0))
    VM = {"storage": 0x0F, "ftype": 0x0F, "mode": 0o040755, "blocks": 99}
    add("stat-default-volume", "stat", ["VOL1"], [F("VOL1", b"zz", VM)], stat_default("VOL1", VM, 2))
    CM = {"mode": 0o020666, "blocks": 0}
    add("stat-default-chardev", "stat", ["DEV1"], [F("DEV1", b"", CM)], stat_default("DEV1", CM, 0))
    PM = {"mode": 0o010644, "blocks": 0}
    add("stat-default-fifo", "stat", ["FIF1"], [F("FIF1", b"", PM)], stat_default("FIF1", PM, 0))
    EM = {"mode": 0o100755, "blocks": 1}
    add("stat-default-exec", "stat", ["EXE1"], [F("EXE1", b"abc", EM)], stat_default("EXE1", EM, 3))
    for nm, fmt in [("stat-fmt-ns", "%n %s"), ("stat-fmt-blocks", "%n %b"),
                    ("stat-fmt-type", "%F"), ("stat-fmt-access", "%a %f"),
                    ("stat-fmt-uidgid", "%u %g"), ("stat-fmt-percent", "%% %n%%"),
                    ("stat-fmt-unknown", "%x %q"), ("stat-fmt-trailing-pct", "abc%"),
                    ("stat-fmt-empty", ""), ("stat-fmt-literal", "plain text"),
                    ("stat-fmt-all", "%n|%s|%b|%F|%a|%f|%u|%g|%%")]:
        add(nm, "stat", ["-c", fmt, "F1"], [F1], stat_fmt(fmt, "F1", F1M, 1000))
    add("stat-fmt-attached", "stat", ["-c%n:%s", "F1"], [F1], stat_fmt("%n:%s", "F1", F1M, 1000))
    add("stat-fmt-two-files", "stat", ["-c", "%n %s", "F1", "EXE1"],
        [F1, F("EXE1", b"abc", EM)], stat_fmt("%n %s", "F1", F1M, 1000) + stat_fmt("%n %s", "EXE1", EM, 3))
    add("stat-missing-mixed", "stat", ["-c", "%n", "F1", "NOPE", "EXE1"],
        [F1, F("EXE1", b"abc", EM)],
        stat_fmt("%n", "F1", F1M, 1000) + stat_fmt("%n", "EXE1", EM, 3), exit=1,
        err=f"stat: cannot stat 'NOPE': {NOENT}\n".encode())
    add("stat-missing-only", "stat", ["NOPE"], [], b"", exit=1,
        err=f"stat: cannot stat 'NOPE': {NOENT}\n".encode())
    add("stat-repeat-c-last-wins", "stat", ["-c", "%n", "-c", "%s", "F1"], [F1],
        stat_fmt("%s", "F1", F1M, 1000))
    add("stat-dashdash", "stat", ["--", "F1"], [F1], stat_default("F1", F1M, 1000))
    add("stat-usage-noargs", "stat", [], [], b"", exit=1, err=USAGE_STAT)
    add("stat-usage-badopt", "stat", ["-x", "F1"], [F1], b"", exit=1, err=b"stat: illegal option -- x\n" + USAGE_STAT)
    add("stat-usage-c-nofiles", "stat", ["-c", "%n"], [], b"", exit=1, err=USAGE_STAT)
    add("stat-longopt-usage", "stat", ["--format=%n", "F1"], [F1], b"", exit=1, err=b"stat: illegal option -- -\n" + USAGE_STAT)
    add("stat-help-long", "stat", ["--help"], [], b"", exit=0, err=USAGE_STAT)
    add("stat-help-h", "stat", ["-h"], [], b"", exit=0, err=USAGE_STAT)
    add("stat-help-after-operand-not-help", "stat", ["F1", "--help"], [F1],
        stat_default("F1", F1M, 1000), exit=1,
        err=f"stat: cannot stat '--help': {NOENT}\n".encode())
    ZM = {"mode": 0o100000, "blocks": 0}
    add("stat-empty-file-fmt", "stat", ["-c", "%n %s %b %a %f", "Z1"], [F("Z1", b"", ZM)],
        stat_fmt("%n %s %b %a %f", "Z1", ZM, 0))

    # --- A2-3049 extended stat coverage ---
    SPM = {"mode": 0o104755, "mdate": MD, "mtime": MT}
    add("stat-setuid-perms-default", "stat", ["SUID"], [F("SUID", b"suid", SPM)],
        stat_default("SUID", SPM, 4))
    add("stat-setuid-perms-fmt", "stat", ["-c", "%n %a %f %F", "SUID"],
        [F("SUID", b"suid", SPM)], stat_fmt("%n %a %f %F", "SUID", SPM, 4))
    SGM = {"mode": 0o102744, "mdate": MD, "mtime": MT}
    add("stat-setgid-noexec-fmt", "stat", ["-c", "%a %f %F", "SGID"],
        [F("SGID", b"d", SGM)], stat_fmt("%a %f %F", "SGID", SGM, 1))
    ZPM = {"mode": 0o100000, "mdate": 0, "mtime": 0}
    add("stat-noperm-zero-mode-default", "stat", ["ZPERM"], [F("ZPERM", b"", ZPM)],
        stat_default("ZPERM", ZPM, 0))
    SYM = {"mode": 0o120777, "mdate": MD, "mtime": MT}
    add("stat-symlink-mode-default", "stat", ["SYM1"], [F("SYM1", b"tgt", SYM)],
        stat_default("SYM1", SYM, 3))
    add("stat-symlink-mode-fmt", "stat", ["-c", "%a %f %F", "SYM1"],
        [F("SYM1", b"tgt", SYM)], stat_fmt("%a %f %F", "SYM1", SYM, 3))
    add("stat-dir-format", "stat", ["-c", "%n %s %b %F %a %f", "D1"],
        [F("D1", b"", D1M)], stat_fmt("%n %s %b %F %a %f", "D1", D1M, 0))
    add("stat-two-default-files", "stat", ["F1", "EXE1"],
        [F1, F("EXE1", b"abc", EM)],
        stat_default("F1", F1M, 1000) + stat_default("EXE1", EM, 3))
    BM512 = {"mode": 0o100644}
    B1 = F("B512", b"x" * 512, BM512)
    B2 = F("B513", b"y" * 513, BM512)
    add("stat-block-rounding", "stat", ["-c", "%n %s %b", "B512", "B513"],
        [B1, B2], stat_fmt("%n %s %b", "B512", BM512, 512) +
        stat_fmt("%n %s %b", "B513", BM512, 513))
    DENY = {"mode": 0o100644, "gfi_err": 0x4E}
    add("stat-permission-denied", "stat", ["F1"], [F("F1", b"x", DENY)], b"", exit=1,
        err=b"stat: cannot stat 'F1': Permission denied\n")
    OKM = {"mode": 0o100644}
    add("stat-permission-denied-mixed", "stat", ["-c", "%n", "F1", "OK1"],
        [F("F1", b"x", DENY), F("OK1", b"y", OKM)],
        stat_fmt("%n", "OK1", OKM, 1), exit=1,
        err=b"stat: cannot stat 'F1': Permission denied\n")
    add("stat-c-missing-arg", "stat", ["-c"], [], b"", exit=1,
        err=b"stat: option requires an argument -- c\n" + USAGE_STAT)
    add("stat-dashdash-help-file", "stat", ["--", "--help"], [], b"", exit=1,
        err=f"stat: cannot stat '--help': {NOENT}\n".encode())
    add("stat-help-with-file-arg", "stat", ["--help", "F1"], [F1], b"", exit=0, err=USAGE_STAT)

    # ================= LS =================
    # D1 entries in block order: BETA(reg BIN), ALPHA(reg), .HIDDEN, SUB1(dir)
    D1E = [ent("BETA", 0x06, 2, 20), ent("ALPHA", 0x04, 1, 5),
           ent(".HIDDEN", 0x04, 1, 1), ent("SUB1", 0x0F, 2, 0, storage=0xD)]
    AM = {"mode": 0o100644, "blocks": 1, "mdate": MD, "mtime": MT}
    BM = {"mode": 0o100755, "blocks": 2, "mdate": MD, "mtime": MT}
    SM = {"storage": 0x0D, "ftype": 0x0F, "mode": 0o040755, "blocks": 2, "mdate": MD, "mtime": MT}
    def d1files():
        return [DIR("D1", D1E), F("ALPHA", b"12345", AM), F("BETA", b"x" * 20, BM)]
    add("ls-plain-dir", "ls", ["D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    add("ls-one-per-line", "ls", ["-1", "D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    add("ls-all", "ls", ["-a", "D1"], d1files(), b".\n..\n.HIDDEN\nALPHA\nBETA\nSUB1\n")
    def lfiles():
        return [DIR("D1", [ent("BETA", 0x06, 2, 20), ent("ALPHA", 0x04, 1, 5)]),
                F("ALPHA", b"12345", AM), F("BETA", b"x" * 20, BM)]
    add("ls-long", "ls", ["-l", "D1"], lfiles(),
        lline("ALPHA", AM, 5) + lline("BETA", BM, 20))
    add("ls-inode-plain", "ls", ["-1i", "D1"], d1files(), b"? ALPHA\n? BETA\n",
        exit=1, err=b"lsx: cannot stat 'D1/SUB1'\n")
    add("ls-inode-long", "ls", ["-li", "D1"], lfiles(),
        b"? " + lline("ALPHA", AM, 5) + b"? " + lline("BETA", BM, 20))
    add("ls-dir-only", "ls", ["-d", "D1"], d1files(), b"D1\n")
    add("ls-dir-only-long", "ls", ["-dl", "D1"], d1files(),
        lline("D1", {"mode": 0o040755, "storage": 0x0D, "blocks": 2, "mdate": MD, "mtime": MT}, 0))
    add("ls-file-operand", "ls", ["ALPHA"], d1files(), b"ALPHA\n")
    add("ls-file-long", "ls", ["-l", "ALPHA"], d1files(), lline("ALPHA", AM, 5))
    add("ls-file-numeric-implies-long", "ls", ["-n", "ALPHA"], d1files(), lline("ALPHA", AM, 5))
    add("ls-file-inode-plain", "ls", ["-i", "ALPHA"], d1files(), b"? ALPHA\n")
    add("ls-two-operands", "ls", ["ALPHA", "D1"], d1files(), b"ALPHA\n\nD1:\nALPHA\nBETA\nSUB1\n")
    add("ls-two-dirs", "ls", ["D1", "D1"], d1files(),
        b"\nD1:\nALPHA\nBETA\nSUB1\n\nD1:\nALPHA\nBETA\nSUB1\n")
    add("ls-missing-operand", "ls", ["NOPE", "ALPHA"], d1files(), b"ALPHA\n", exit=1,
        err=b"lsx: cannot access 'NOPE'\n")
    add("ls-missing-only", "ls", ["NOPE"], [], b"", exit=1, err=b"lsx: cannot access 'NOPE'\n")
    add("ls-empty-dir", "ls", ["D1"], [DIR("D1", [])], b"")
    add("ls-empty-dir-all", "ls", ["-a", "D1"], [DIR("D1", [])], b".\n..\n")
    add("ls-columns", "ls", ["-C", "D1"], d1files(), ls_multi(["ALPHA", "BETA", "SUB1"]))
    add("ls-color-always", "ls", ["--color=always", "-1", "D1"], d1files(),
        b"ALPHA\n\x1b[1;32mBETA\x1b[0m\n\x1b[1;34mSUB1\x1b[0m\n")
    add("ls-color-never", "ls", ["--color=never", "-1", "D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    add("ls-usage-badopt", "ls", ["-x", "D1"], d1files(), b"", exit=2, err=USAGE_LS)
    add("ls-usage-color-bogus", "ls", ["--color=bogus", "D1"], d1files(), b"", exit=2, err=USAGE_LS)
    add("ls-help-long", "ls", ["--help"], [], b"", exit=0, err=USAGE_LS)
    add("ls-h-is-badopt", "ls", ["-h", "D1"], d1files(), b"", exit=2, err=USAGE_LS)
    add("ls-dashdash", "ls", ["--", "D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    add("ls-trailing-slash", "ls", ["D1/"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    add("ls-long-operand-rejected", "ls", ["N" * 70], [], b"", exit=1,
        err=("lsx: cannot access '" + "N" * 70 + "'\n").encode())
    # -l entry with no slot: cannot-stat diag in sorted order, rc1
    add("ls-long-missing-entry", "ls", ["-l", "D1"],
        [DIR("D1", D1E), F("ALPHA", b"12345", AM)],
        lline("ALPHA", AM, 5), exit=1,
        err=b"lsx: cannot stat 'D1/BETA'\nlsx: cannot stat 'D1/SUB1'\n")
    # -R: SUB1 (kind dir from dirent) recursed; SUB1 slot holds its own block
    SUBE = [ent("INNER", 0x04, 1, 3)]
    def rfiles():
        return [DIR("D1", D1E), DIR("SUB1", SUBE, {"blocks": 2}), F("ALPHA", b"12345", AM)]
    add("ls-recursive", "ls", ["-R1", "D1"], rfiles(), b"ALPHA\nBETA\nSUB1\n\nD1/SUB1:\nINNER\n")
    ZDM = {"mode": 0o100644, "blocks": 0, "mdate": 0, "mtime": 0}
    add("ls-long-nodate", "ls", ["-l", "F1"], [F("F1", b"ab", ZDM)], lline("F1", ZDM, 2))

    # --- A2-3049 extended ls coverage ---
    SUIDM = {"mode": 0o104755, "mdate": MD, "mtime": MT}
    add("ls-long-setuid-file", "ls", ["-l", "F1"], [F("F1", b"abc", SUIDM)],
        lline("F1", SUIDM, 3))
    SGNM = {"mode": 0o102744, "mdate": MD, "mtime": MT}
    add("ls-long-setgid-noexec-file", "ls", ["-l", "F1"], [F("F1", b"d", SGNM)],
        lline("F1", SGNM, 1))
    STKM = {"mode": 0o041777, "storage": 0x0D, "ftype": 0x0F, "blocks": 2,
            "mdate": MD, "mtime": MT}
    add("ls-dir-only-sticky-long", "ls", ["-dl", "D1"], [F("D1", b"", STKM)],
        lline("D1", STKM, 0))
    STKN = {"mode": 0o101776, "mdate": MD, "mtime": MT}
    add("ls-long-sticky-noexec-file", "ls", ["-l", "F1"], [F("F1", b"e", STKN)],
        lline("F1", STKN, 1))
    NPM = {"mode": 0o100000, "mdate": 0, "mtime": 0}
    add("ls-long-noperms-nodate", "ls", ["-l", "F1"], [F("F1", b"", NPM)],
        lline("F1", NPM, 0))
    LNKM = {"mode": 0o120777, "mdate": MD, "mtime": MT}
    add("ls-long-symlink", "ls", ["-l", "S1"], [F("S1", b"target", LNKM)],
        lline("S1", LNKM, 6))
    add("ls-color-symlink-plain-synth", "ls", ["--color=always", "-1", "S1"],
        [F("S1", b"target", LNKM)], b"S1\n")
    _long_sym = lline("S1", LNKM, 6)
    assert _long_sym.endswith(b" S1\n")
    add("ls-long-color-symlink", "ls", ["--color=always", "-l", "S1"],
        [F("S1", b"target", LNKM)],
        _long_sym[:-3] + b"\x1b[36mS1\x1b[0m\n")
    D1A2 = [ent("BETA", 0x06, 2, 20), ent("ALPHA", 0x04, 1, 5)]
    def d1ab():
        return [DIR("D1", D1A2), F("ALPHA", b"12345", AM), F("BETA", b"x" * 20, BM)]
    add("ls-columns-inode", "ls", ["-Ci", "D1"], d1ab(),
        ls_multi(["ALPHA", "BETA"], inode=True))
    WIDE = [ent(f"ITEM{i:04d}", 0x04, 1, i) for i in range(10)]
    WNAMES = [f"ITEM{i:04d}" for i in range(10)]
    add("ls-columns-wrap", "ls", ["-C", "D1"], [DIR("D1", WIDE)], ls_multi(WNAMES))
    add("ls-1C-last-wins-columns", "ls", ["-1C", "D1"], d1files(),
        ls_multi(["ALPHA", "BETA", "SUB1"]))
    add("ls-C1-last-wins-single", "ls", ["-C1", "D1"], d1files(),
        b"ALPHA\nBETA\nSUB1\n")
    add("ls-bare-color-plain", "ls", ["--color", "D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    for nm, arg in [("ls-color-auto-bare", "--color"),
                    ("ls-color-empty", "--color="),
                    ("ls-color-auto-eq", "--color=auto"),
                    ("ls-color-never-no", "--color=no"),
                    ("ls-color-never-none", "--color=none")]:
        add(nm, "ls", [arg, "-1", "D1"], d1files(), b"ALPHA\nBETA\nSUB1\n")
    for nm, arg in [("ls-color-always-yes", "--color=yes"),
                    ("ls-color-always-force", "--color=force")]:
        add(nm, "ls", [arg, "-1", "D1"], d1files(),
            b"ALPHA\n\x1b[1;32mBETA\x1b[0m\n\x1b[1;34mSUB1\x1b[0m\n")
    add("ls-color-always-default-listing", "ls", ["--color=always", "D1"], d1files(),
        b"ALPHA\n\x1b[1;32mBETA\x1b[0m\n\x1b[1;34mSUB1\x1b[0m\n")
    add("ls-dir-only-two-operands", "ls", ["-d", "D1", "ALPHA"], d1files(), b"D1\nALPHA\n")
    add("ls-missing-with-dir", "ls", ["NOPE", "D1"], d1files(),
        b"\nD1:\nALPHA\nBETA\nSUB1\n", exit=1, err=b"lsx: cannot access 'NOPE'\n")
    add("ls-bad-long-option-operand", "ls", ["--colorx"], [], b"", exit=1,
        err=b"lsx: cannot access '--colorx'\n")
    DOTM = {"mode": 0o040755, "storage": 0x0D, "blocks": 2, "mdate": MD, "mtime": MT}
    ROOTM = {"mode": 0o040755, "storage": 0x0D, "blocks": 5, "mdate": MD, "mtime": MT}
    add("ls-long-empty-dir-all", "ls", ["-la", "D1"],
        [DIR("D1", []), F("/", b"", ROOTM)],
        lline(".", DOTM, 0) + lline("..", ROOTM, 0))
    D1RN = [ent("AAA", 0x04, 1, 1), ent("SUB1", 0x0F, 2, 0, storage=0xD),
            ent("ZZZ", 0x04, 1, 1)]
    SUB1RN = [ent("INNER", 0x04, 1, 3), ent("SUB2", 0x0F, 2, 0, storage=0xD)]
    SUB2RN = [ent("DEEP", 0x04, 1, 4)]
    add("ls-recursive-nested", "ls", ["-R1", "D1"],
        [DIR("D1", D1RN), DIR("SUB1", SUB1RN), DIR("SUB2", SUB2RN)],
        b"AAA\nSUB1\nZZZ\n\nD1/SUB1:\nINNER\nSUB2\n\nD1/SUB1/SUB2:\nDEEP\n")
    add("ls-recursive-empty-subdir", "ls", ["-R1", "D1"],
        [DIR("D1", [ent("SUB1", 0x0F, 2, 0, storage=0xD)]), DIR("SUB1", [])],
        b"SUB1\n\nD1/SUB1:\n")
    LEAPM = {"mode": 0o100644, "mdate": (24 << 9) | (2 << 5) | 29, "mtime": 0}
    add("ls-long-date-leap", "ls", ["-l", "F1"], [F("F1", b"x", LEAPM)],
        lline("F1", LEAPM, 1))
    Y2KM = {"mode": 0o100644, "mdate": (1 << 5) | 1, "mtime": 0}
    add("ls-long-date-y2k", "ls", ["-l", "F1"], [F("F1", b"x", Y2KM)],
        lline("F1", Y2KM, 1))
    PERMD = {"mode": 0o040755, "storage": 0x0D, "ftype": 0x0F, "blocks": 2,
             "mdate": MD, "mtime": MT, "open_err": 0x4E}
    add("ls-permission-denied-dir", "ls", ["D1"], [F("D1", dir_block(D1A2), PERMD)],
        b"", exit=1, err=b"lsx: cannot open 'D1'\n")
    add("ls-permission-denied-entry-inode", "ls", ["-i", "D1"],
        [DIR("D1", D1A2),
         F("ALPHA", b"12345", {"mode": 0o100644, "gfi_err": 0x4E}),
         F("BETA", b"x" * 20, BM)],
        b"? BETA\n", exit=1, err=b"lsx: cannot stat 'D1/ALPHA'\n")

    # ================= DU =================
    # dirent blocks fast path: ALPHA 1x512 -> kb1, BETA 3 -> kb2, dir own blocks2 -> kb1
    DUE = [ent("ALPHA", 0x04, 1, 5), ent("BETA", 0x04, 3, 20)]
    add("du-dir", "du", ["/D1"], [DIR("D1", DUE)], f"{1+1+2}\t/D1\n".encode())
    add("du-dir-summarize", "du", ["-s", "/D1"], [DIR("D1", DUE)], f"{4}\t/D1\n".encode())
    add("du-dir-all", "du", ["-a", "/D1"], [DIR("D1", DUE)],
        f"1\t/D1/ALPHA\n2\t/D1/BETA\n4\t/D1\n".encode())
    add("du-dir-all-summarize", "du", ["-as", "/D1"], [DIR("D1", DUE)], f"{4}\t/D1\n".encode())
    add("du-dir-k-compat", "du", ["-k", "/D1"], [DIR("D1", DUE)], f"{4}\t/D1\n".encode())
    add("du-file-arg", "du", ["F1"], [F("F1", b"x" * 10, {"blocks": 5, "mode": 0o100644})],
        f"{du_kb(5)}\t/F1\n".encode())
    add("du-file-arg-summarize", "du", ["-s", "F1"], [F("F1", b"x" * 10, {"blocks": 4})],
        f"{du_kb(4)}\tF1\n".encode())
    add("du-empty-dir", "du", ["/D1"], [DIR("D1", [], {"blocks": 0})], b"0\t/D1\n")
    add("du-zero-block-file-entry", "du", ["/D1"],
        [DIR("D1", [ent("ALPHA", 0x04, 0, 10)]),
         F("ALPHA", b"1234567890", {"blocks": 2, "mode": 0o100644})],
        f"{1+1}\t/D1\n".encode())
    # subdir via dirent blocks path: SUB1 dirent blocks2 -> kb1 own + INNER 1 -> kb1; printed first
    SUBE2 = [ent("INNER", 0x04, 1, 3)]
    add("du-subdir", "du", ["/D1"],
        [DIR("D1", [ent("SUB1", 0x0F, 2, 0, storage=0xD), ent("ALPHA", 0x04, 1, 5)]),
         DIR("SUB1", SUBE2)],
        f"{1+1}\t/D1/SUB1\n{1+2+1}\t/D1\n".encode())
    # subdir via lstat path: dirent blocks0 -> du_walk -> slot blocks4 -> kb2 own
    add("du-subdir-lstat-fallback", "du", ["/D1"],
        [DIR("D1", [ent("SUB1", 0x0F, 0, 0, storage=0xD)]),
         DIR("SUB1", SUBE2, {"blocks": 4})],
        f"{2+1}\t/D1/SUB1\n{1+3}\t/D1\n".encode())
    add("du-two-args", "du", ["F1", "/D1"],
        [F("F1", b"x", {"blocks": 2}), DIR("D1", DUE)],
        f"{du_kb(2)}\t/F1\n4\t/D1\n".encode())
    add("du-missing", "du", ["NOPE"], [], b"", exit=1, err=b"du: cannot stat '/NOPE'\n")
    add("du-missing-mixed", "du", ["F1", "NOPE"],
        [F("F1", b"x", {"blocks": 2})], f"{du_kb(2)}\t/F1\n".encode(), exit=1,
        err=b"du: cannot stat '/NOPE'\n")
    add("du-dashdash", "du", ["--", "F1"], [F("F1", b"x", {"blocks": 2})],
        f"{du_kb(2)}\t/F1\n".encode())
    add("du-usage-badopt", "du", ["-x", "F1"], [F("F1", b"x", {"blocks": 2})], b"", exit=2, err=USAGE_DU)
    add("du-usage-longopt", "du", ["--all", "F1"], [F("F1", b"x", {"blocks": 2})], b"", exit=2, err=USAGE_DU)
    add("du-help-long", "du", ["--help"], [], b"", exit=0, err=USAGE_DU)
    add("du-h-is-badopt", "du", ["-h", "F1"], [F("F1", b"x", {"blocks": 2})], b"", exit=2, err=USAGE_DU)
    # unreadable dir block (not a dir header): total still printed, rc1
    add("du-cannot-open-dir", "du", ["/D1"],
        [F("D1", bytes(512), {"storage": 0x0D, "ftype": 0x0F, "mode": 0o040755, "blocks": 2})],
        f"{du_kb(2)}\t/D1\n".encode(), exit=1, err=b"du: cannot open '/D1'\n")
    add("du-relative-dir", "du", ["D1"], [DIR("D1", DUE)], f"{4}\t/D1\n".encode())

    # --- A2-3049 extended du coverage ---
    add("du-file-all", "du", ["-a", "F1"],
        [F("F1", b"x" * 10, {"blocks": 5, "mode": 0o100644})],
        f"{du_kb(5)}\t/F1\n".encode())
    add("du-dir-all-summarize-split", "du", ["-a", "-s", "/D1"],
        [DIR("D1", DUE)], f"{4}\t/D1\n".encode())
    add("du-empty-dir-all", "du", ["-a", "/D1"], [DIR("D1", [], {"blocks": 0})], b"0\t/D1\n")
    add("du-missing-summarize", "du", ["-s", "NOPE"], [], b"0\tNOPE\n", exit=1,
        err=b"du: cannot stat '/NOPE'\n")
    add("du-missing-mixed-summarize", "du", ["-s", "F1", "NOPE"],
        [F("F1", b"x", {"blocks": 2})], b"1\tF1\n0\tNOPE\n", exit=1,
        err=b"du: cannot stat '/NOPE'\n")
    add("du-two-missing", "du", ["NOPE1", "NOPE2"], [], b"", exit=1,
        err=b"du: cannot stat '/NOPE1'\ndu: cannot stat '/NOPE2'\n")
    DENYD = {"storage": 0x0D, "ftype": 0x0F, "mode": 0o040755, "blocks": 2,
             "mdate": MD, "mtime": MT, "open_err": 0x4E}
    add("du-permission-denied-dir", "du", ["/D1"],
        [F("D1", dir_block(DUE), DENYD)], f"{du_kb(2)}\t/D1\n".encode(), exit=1,
        err=b"du: cannot open '/D1'\n")
    add("du-permission-denied-dir-summarize", "du", ["-s", "/D1"],
        [F("D1", dir_block(DUE), DENYD)], f"{du_kb(2)}\t/D1\n".encode(), exit=1,
        err=b"du: cannot open '/D1'\n")
    add("du-permission-denied-file", "du", ["F1"],
        [F("F1", b"x", {"mode": 0o100644, "gfi_err": 0x4E})], b"", exit=1,
        err=b"du: cannot stat '/F1'\n")

    # ================= DF =================
    CAN = canned_statfs(2048, 512, 64, 60)
    ZU = df_usage(2048, 512); IU = df_usage(64, 60)
    add("df-vfs-path", "df", ["/V1"], [], df_rows("/V1", ZU, IU), vfs_mode=1, vfs_blob=CAN)
    add("df-vfs-default", "df", [], [], df_rows("/mnt/MINIX", ZU, IU), vfs_mode=1, vfs_blob=CAN)
    add("df-vfs-inodes-only", "df", ["-i", "/V1"], [], df_rows("/V1", ZU, IU, inodes_only=True),
        vfs_mode=1, vfs_blob=CAN)
    add("df-vfs-human", "df", ["-h", "/V1"], [], df_rows("/V1", ZU, IU, human=True),
        vfs_mode=1, vfs_blob=CAN)
    add("df-vfs-human-inodes", "df", ["-hi", "/V1"], [], df_rows("/V1", ZU, IU, human=True, inodes_only=True),
        vfs_mode=1, vfs_blob=CAN)
    add("df-vfs-bad-blocksize", "df", ["/V1"], [], b"", exit=1,
        err=b"df: '/V1' has an unsupported block size\n",
        vfs_mode=1, vfs_blob=canned_statfs(2048, 512, 64, 60, bs=512))
    add("df-vfs-nosys-fallthrough-missing", "df", ["/V1"], [], b"", exit=1,
        err=b"df: cannot open '/V1'\n", vfs_mode=2)
    add("df-vfs-onmount-miss", "df", ["/V1"], [], b"", exit=1,
        err=b"df: cannot stat '/V1'\n", vfs_mode=3)
    add("df-default-novfs-missing", "df", [], [], b"", exit=1,
        err=b"df: cannot open '/mnt/MINIX'\n", vfs_mode=0)
    # image lane: zones total3 (8-5), zmap byte bits0110b? bit0=1,bit1=1,bit2=0,bit3=1 -> free1
    IMAP = bytes([0xFF, 0x01])   # inodes1-8 used, rest of 17 valid bits free -> free8
    ZMAP = bytes([0b1011])
    IMG = minix_image(imap=IMAP, zmap=ZMAP)
    IZU = df_usage(3, 1); IIU = df_usage(16, 8)
    add("df-image", "df", ["IMG"], [F("IMG", IMG, {"mode": 0o100644})], df_rows("IMG", IZU, IIU))
    add("df-image-inodes", "df", ["-i", "IMG"], [F("IMG", IMG, {"mode": 0o100644})],
        df_rows("IMG", IZU, IIU, inodes_only=True))
    add("df-image-human", "df", ["-h", "IMG"], [F("IMG", IMG, {"mode": 0o100644})],
        df_rows("IMG", IZU, IIU, human=True))
    BADM = minix_image(imap=IMAP, zmap=ZMAP, magic=0x1234)
    add("df-image-bad-magic", "df", ["IMG"], [F("IMG", BADM, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    add("df-image-truncated", "df", ["IMG"], [F("IMG", bytes(1024), {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    BIGM = minix_image(imap_b=5, zmap_b=1, zones=20)
    add("df-image-bitmaps-too-large", "df", ["IMG"], [F("IMG", BIGM, {"mode": 0o100644})], b"", exit=1,
        err=b"df: bitmaps too large for this build\n")
    INCM = minix_image(firstdata=99, imap=IMAP, zmap=ZMAP)
    add("df-image-inconsistent", "df", ["IMG"], [F("IMG", INCM, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    add("df-usage-badopt", "df", ["-x", "IMG"], [], b"", exit=2, err=USAGE_DF)
    add("df-usage-two-operands", "df", ["A1", "B1"], [], b"", exit=2, err=USAGE_DF)
    add("df-help-long", "df", ["--help"], [], b"", exit=0, err=USAGE_DF)
    add("df-dashdash-image", "df", ["--", "IMG"], [F("IMG", IMG, {"mode": 0o100644})],
        df_rows("IMG", IZU, IIU))
    # --- A2-3049 extended df coverage ---
    CAN_CLAMP = canned_statfs(2048, 4096, 64, 100)
    add("df-vfs-clamp-free", "df", ["/V1"], [],
        df_rows("/V1", df_usage(2048, 4096), df_usage(64, 100)),
        vfs_mode=1, vfs_blob=CAN_CLAMP)
    CAN_2048 = canned_statfs(2048, 256, 64, 16, bs=2048)
    add("df-vfs-blocksize-2048", "df", ["/V1"], [],
        df_rows("/V1", df_usage(4096, 512), df_usage(64, 16)),
        vfs_mode=1, vfs_blob=CAN_2048)
    add("df-vfs-bad-blocksize-zero", "df", ["/V1"], [], b"", exit=1,
        err=b"df: '/V1' has an unsupported block size\n",
        vfs_mode=1, vfs_blob=canned_statfs(2048, 512, 64, 60, bs=0))
    CAN_LARGE = canned_statfs(1048576, 524288, 64, 32, bs=1024)
    add("df-vfs-human-large", "df", ["-h", "/V1"], [],
        df_rows("/V1", df_usage(1048576, 524288), df_usage(64, 32), human=True),
        vfs_mode=1, vfs_blob=CAN_LARGE)
    add("df-missing-image-operand", "df", ["NOPE"], [], b"", exit=1,
        err=b"df: cannot open 'NOPE'\n")
    IMG_FREE = minix_image(imap=bytes(16), zmap=bytes(1))
    add("df-image-all-free-clamp", "df", ["IMG"],
        [F("IMG", IMG_FREE, {"mode": 0o100644})],
        df_rows("IMG", df_usage(3, 3), df_usage(16, 16)))
    IMG_USED = minix_image(imap=bytes([0xFF, 0xFF, 0x01]), zmap=bytes([0xFF]))
    add("df-image-all-used", "df", ["IMG"],
        [F("IMG", IMG_USED, {"mode": 0o100644})],
        df_rows("IMG", df_usage(3, 0), df_usage(16, 0)))
    add("df-image-human-inodes", "df", ["-hi", "IMG"],
        [F("IMG", IMG, {"mode": 0o100644})],
        df_rows("IMG", IZU, IIU, human=True, inodes_only=True))
    TRUNC_BM = IMG[:3584]
    add("df-image-missing-bitmaps", "df", ["IMG"],
        [F("IMG", TRUNC_BM, {"mode": 0o100644})], b"", exit=1,
        err=b"df: cannot read bitmaps of 'IMG'\n")
    BAD_FEWI = minix_image(ninodes=1, imap=IMAP, zmap=ZMAP)
    add("df-image-too-few-inodes", "df", ["IMG"],
        [F("IMG", BAD_FEWI, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    BAD_LOG = minix_image(imap=IMAP, zmap=ZMAP, log_zone=1)
    add("df-image-bad-logzone", "df", ["IMG"],
        [F("IMG", BAD_LOG, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    BAD_Z0 = minix_image(imap=IMAP, zmap=ZMAP, zones=0)
    add("df-image-zero-zones", "df", ["IMG"],
        [F("IMG", BAD_Z0, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    BAD_I0 = minix_image(imap_b=0, zmap_b=1, imap=IMAP, zmap=ZMAP)
    add("df-image-zero-imap-blocks", "df", ["IMG"],
        [F("IMG", BAD_I0, {"mode": 0o100644})], b"", exit=1,
        err=b"df: 'IMG' is not a readable Minix v2 image (mounted paths need a 0025 kernel)\n")
    BIG_ZM = minix_image(zmap_b=5, zones=20)
    add("df-image-zmap-too-large", "df", ["IMG"],
        [F("IMG", BIG_ZM, {"mode": 0o100644})], b"", exit=1,
        err=b"df: bitmaps too large for this build\n")
    add("df-vfs-e2-fallthrough-image", "df", ["V1"],
        [F("V1", IMG, {"mode": 0o100644})], df_rows("V1", IZU, IIU), vfs_mode=2)
    add("df-image-open-permission-denied", "df", ["IMG"],
        [F("IMG", IMG, {"mode": 0o100000, "open_err": 0x4E})], b"", exit=1,
        err=b"df: cannot open 'IMG'\n")
    add("df-usage-longopt-bad", "df", ["--bad"], [], b"", exit=2, err=USAGE_DF)
    add("df-option-after-operand", "df", ["IMG", "--help"],
        [F("IMG", IMG, {"mode": 0o100644})], b"", exit=2, err=USAGE_DF)

    return T


def main():
    ap = argparse.ArgumentParser(description="A2-3049 shipped 65C02 ls/stat/du/df HOST suite")
    ap.add_argument("--targets-only", action="store_true",
                    help="explicit opt-in: run built maux-llvm targets without "
                         "card/a2minix; summary is marked TARGET-ONLY, not shipped-card evidence")
    opts = ap.parse_args()
    work = Path(tempfile.mkdtemp(prefix="a3049-sim."))
    try:
        bins = find_bins(work, targets_only=opts.targets_only)
        stubs, halt = build_stub(work)
        g = Guest(work, bins, stubs, halt)
        cases = build_cases()
        npass = 0
        per_tool = {}
        for (name, tool, args, stdin, files, exp_out, exp_exit, exp_err, vfs_mode, vfs_blob) in cases:
            status, out, err, fb, st = g.run(tool, args, stdin, files,
                                             vstatfs_mode=vfs_mode, vstatfs_blob=vfs_blob)
            probs = []
            if status != exp_exit:
                probs.append(f"exit {status} != {exp_exit}")
            if norm(out) != exp_out:
                probs.append(f"stdout {norm(out)[:160]!r} != {exp_out[:160]!r}")
            if norm(err) != exp_err:
                probs.append(f"stderr {norm(err)[:160]!r} != {exp_err[:160]!r}")
            per_tool.setdefault(tool, [0, 0])
            per_tool[tool][1] += 1
            if probs:
                print(f"FAIL {name}: " + "; ".join(probs))
            else:
                npass += 1
                per_tool[tool][0] += 1
                print(f"pass {name} (exit={status}, {len(out)}B stdout)")
        mode = ("TARGET-ONLY built-targets (not shipped-card evidence)"
                if opts.targets_only else "shipped-card binaries")
        print(f"A2-3049: {npass}/{len(cases)} cases pass (" +
              ", ".join(f"{t} {per_tool[t][0]}/{per_tool[t][1]}" for t in sorted(per_tool)) +
              f") [{mode}]")
        return 0 if npass == len(cases) else 1
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
