#!/usr/bin/env python3
"""A2-3018 (rework of A2-3003): shipped-65C02 /bin/{basename,dirname,touch,ln} HOST suite (sim/a2emu65).

Runs ACTUAL shipped guest binaries (HDV /bin via a2minix; fallback builds the same shipped targets: patched-tree basename/dirname + build/bin/maux-llvm touch/ln, never the stale patched touch/ln)
under a2emu65 with $FF00 stub (OPEN/READ/WRITE/CLOSE/CREATE/DESTROY/RENAME/GFI/SFI/
SET_EOF/SET_MARK/GET_MARK/GET_EOF/BRK/FDSTAT/TICK/EXIT over in-memory FS;
SLOTEXIST $BF70, SLOTNONEMPTY $BF74). 0 MAME boots. Expected outputs from independent
Python models of basename.s/dirname.s and of the shipped LLVM-MOS C touch.c/ln.c contracts (guest CR $8D
shown as LF, hi-bit masked). Missing binaries/emu/merlin = FAIL, never SKIP.
Recursive directory trees (cptree/readdir block reads) are out of scope; cp -r/-R
and mv on plain files, and head/tail option edges, are covered. Flat namespace,
max 4 slots, 15-char names in stub-supplied state.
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
HDV = Path(os.environ.get("A2_3003_HDV", str(ROOT / "build/disks/maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get("A2_3003_A2MINIX", str(ROOT / "build/tools/a2minix")))
PATCHED = ROOT / "third_party/src/maux-patched/build"
TOOLS = ("basename", "dirname", "touch", "ln")
# In-memory FS layout shared with the stub (state page $BF00).
STDIN_ADDR, STDOUT_ADDR, STDERR_ADDR = 0x8400, 0x6000, 0x8000
SLOT_BASES = [0x9800, 0xA000, 0xA800, 0xB000]
HALT_PC = 0xFFF0

STUB_SRC = '* stub.s -- $FF00 maux syscall gate for a2emu65 (A2-2996 probe)\n* ZP scratch $10-$17. State page $BF00 (see runner).\n            org   $E000\nZP_P        equ   $10\nZP_PHI      equ   $11\nZP_CALL     equ   $12\nZP_RES      equ   $13\nZP_CFLAG    equ   $14\nZP_B        equ   $15\nZP_BHI      equ   $16\nZP_TMP      equ   $17\nST          equ   $BF00\nST_EXIT     equ   $BF10\nST_BRKLO    equ   $BF11\nST_BRKHI    equ   $BF12\nFDTAB       equ   $BF18\nSLOTLEN     equ   $BF58\nSLOTFLG     equ   $BF60\nNAMES       equ   $BFB0\nHALT        equ   $FFF0\n\nENTRY       sta   $EA24\n            stx   $EA25\n            sty   $EA26\n            ldy   #0\n:svlp       lda   $00,y\n            sta   $EA00,y\n            iny\n            cpy   #$24\n            bcc   :svlp\n            ldy   $EA26\n            lda   $EA24\n            sta   ZP_P\n            ldx   $EA25\n            stx   ZP_PHI\n            sty   ZP_CALL\n            lda   ZP_CALL\n            cmp   #2\n            beq   T_EXIT\n            cmp   #5\n            beq   T_BRK\n            cmp   #11\n            beq   T_FDSTAT\n            cmp   #$C0\n            beq   T_CREATE\n            cmp   #$C1\n            beq   T_DESTROY\n            cmp   #$C8\n            beq   T_OPEN\n            cmp   #$CA\n            beq   T_READ\n            cmp   #$CB\n            beq   T_WRITE\n            cmp   #$CC\n            beq   T_CLOSE\n            cmp   #$CE\n            beq   T_SETMARK\n            cmp   #$CF\n            beq   T_GETMARK\n            cmp   #$D0\n            beq   T_SETEOF\n            cmp   #$D1\n            beq   T_GETEOF\n            cmp   #$C4\n            beq   T_GFI\n            cmp   #$C2\n            beq   T_RENAME\n            cmp   #$C3\n            beq   T_SFI\n            cmp   #10\n            beq   T_TICK\n            cmp   #7\n            beq   T_CLOCK\n            cmp   #35\n            beq   T_VLINK\n            cmp   #32\n            beq   T_VSETATTR\n            cmp   #37\n            beq   T_XUNLINK\n            lda   #$01\n            jmp   FAIL\nT_EXIT      jmp   DOEXIT\nT_BRK       jmp   DOBRK\nT_FDSTAT    jmp   DOFDSTAT\nT_CREATE    jmp   DOCREATE\nT_DESTROY   jmp   DODESTROY\nT_OPEN      jmp   DOOPEN\nT_READ      jmp   DOREAD\nT_WRITE     jmp   DOWRITE\nT_CLOSE     jmp   DOCLOSE\nT_SETMARK   jmp   DOSETMARK\nT_GETMARK   jmp   DOGETMARK\nT_SETEOF    jmp   DOSETEOF\nT_GETEOF    jmp   DOGETEOF\nT_GFI       jmp   DOGFI\nT_RENAME    jmp   DORENAME\nT_SFI       jmp   DOSFI\nT_TICK      jmp   DOTICK\nT_CLOCK     jmp   DOCLOCK\nT_VLINK     jmp   DOVLINK\nT_VSETATTR  jmp   DOVSETATTR\nT_XUNLINK   jmp   DOXUNLINK\nDOEXIT      ldy   #0\n            lda   (ZP_P),y\n                        sta   ST_EXIT\n            ldy   #0\n:rsvlp      lda   $EA00,y\n            sta   $00,y\n            iny\n            cpy   #$24\n            bcc   :rsvlp\n            ldx   $EA25\n            ldy   $EA26\n            jmp   HALT\n* -- BRK: parm +0/+1 addr-or-count, +2 mode. Out: parm = old break\nDOBRK       ldy   #2\n            lda   (ZP_P),y\n            beq   :mode0\n           * mode1 sbrk: new = old + count (parm lo/hi), page rounded\n            lda   ST_BRKLO\n            sta   ZP_B\n            lda   ST_BRKHI\n            sta   ZP_BHI\n            ldy   #0\n            lda   (ZP_P),y\n            clc\n            adc   ZP_B\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            adc   ZP_BHI\n            sta   ZP_BHI\n            jmp   :commit\n:mode0      ldy   #0\n            lda   (ZP_P),y\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            sta   ZP_BHI\n            ldy   #0\n            lda   ZP_B\n            beq   :aligned\n            inc   ZP_BHI\n            bne   :aligned\n            lda   #$01\n            jmp   FAIL\n:aligned    lda   #0\n            sta   ZP_B\n:commit     lda   ZP_BHI\n            cmp   #$C0\n            bcs   :toobig\n            lda   ST_BRKLO\n            ldy   #0\n            sta   (ZP_P),y\n            lda   ST_BRKHI\n            iny\n            sta   (ZP_P),y\n            lda   ZP_B\n            sta   ST_BRKLO\n            lda   ZP_BHI\n            sta   ST_BRKHI\n            jmp   OK0\n:toobig     lda   #$01\n            jmp   FAIL\n* -- FDSTAT: parm+0 = fd, A = tag\nDOFDSTAT    ldy   #0\n            lda   (ZP_P),y\n            cmp   #8\n            bcs   :bad\n            cmp   #3\n            bcc   :std\n            jsr   FDPTR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :bad\n            lda   #3\n            jmp   OKA\n:std        cmp   #0\n            beq   :r\n            cmp   #1\n            beq   :w\n            lda   #$80\n            jmp   OKA\n:r          lda   #1\n            jmp   OKA\n:w          lda   #2\n            jmp   OKA\n:bad        lda   #$01\n            jmp   FAIL\n* exist-check in DOOPEN via $BF70\n* -- OPEN parm: +0 pcount,+1 pathlo,+2 pathhi,+3 iobuflo,+4 hi,+5 ref(out)\nDOOPEN      jsr   MATCHSLOT\n            bcc  :exchk\n            jmp   :fail\n:exchk      ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :ZZ101\n            jmp   :fail\n:ZZ101        \n           * find free fd >=3\n            lda   #3\n            sta   ZP_TMP\n:scanfd     jsr   FDADDR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :gotfd\n            inc   ZP_TMP\n            lda   ZP_TMP\n            cmp   #8\n            bcc   :scanfd\n            lda   #$01\n            jmp   FAIL\n:gotfd      ldy   #0\n            lda   #3\n            sta   (ZP_B),y\n            iny\n            ldx   ZP_SLOT\n            lda   SLOTBASE_LO,x\n            sta   (ZP_B),y\n            iny\n            lda   SLOTBASE_HI,x\n            sta   (ZP_B),y\n            iny\n* len from SLOTLEN+2*slot\n            lda   ZP_SLOT\n            asl   a\n            tax\n            lda   SLOTLEN,x\n            sta   (ZP_B),y\n            iny\n            lda   SLOTLEN+1,x\n            sta   (ZP_B),y\n            iny\n            lda   #0\n            sta   (ZP_B),y\n            iny\n            sta   (ZP_B),y\n            iny\n            lda   ZP_SLOT\n            sta   (ZP_B),y\n           * ref out at parm+5; also respect access: just RW mode 3\n            ldy   #5\n            lda   ZP_TMP\n            sta   (ZP_P),y\n            lda   ZP_TMP\n            jmp   OKA\n:fail       lda   #$46\n            jmp   FAIL\n* -- CREATE parm: +0 pcount,+1 pathlo,+2 pathhi,+3 acc,+4 ftyp,+5 auxlo,+6 auxhi,+7 styp\n* exist in $BF70, storage $BF80, ftype $BF88. Dup existing -> $47.\nDOCREATE    jsr   MATCHSLOT\n            bcs   :crnew\n            ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :dup\n            lda   #1\n            sta   $BF70,x\n            ldy   #7\n            lda   (ZP_P),y\n            sta   $BF80,x\n            ldy   #4\n            lda   (ZP_P),y\n            sta   $BF88,x\n            txa\n            asl   a\n            tax\n            lda   #0\n            sta   SLOTLEN,x\n            sta   SLOTLEN+1,x\n            ldx   ZP_SLOT\n            lda   #1\n            sta   SLOTFLG,x\n            jsr   RECDATES\n            jmp   OK0\n:dup        lda   #$47\n            jmp   FAIL\n* allocate first non-existing slot, copy path name (strip leading /)\n:crnew      lda   #0\n            sta   ZP_SLOT\n:crscan     lda   ZP_SLOT\n            cmp   #4\n            bcc   :crchk\n            jmp   :crfail\n:crchk      ldx   ZP_SLOT\n            lda   $BF70,x\n            beq   :crgot\n            inc   ZP_SLOT\n            bra   :crscan\n:crgot      ldy   #1\n            lda   (ZP_P),y\n            sta   ZP_CNT\n            iny\n            lda   (ZP_P),y\n            cmp   #$2F\n            bne   :crstart\n            iny\n            dec   ZP_CNT\n:crstart    sty   ZP_REM\n            ldx   #0\n:copy1      lda   ZP_SLOT\n            asl   a\n            asl   a\n            asl   a\n            asl   a\n            clc\n            adc   #<NAMES\n            sta   ZP_B\n            lda   #>NAMES\n            adc   #0\n            sta   ZP_BHI\n            ldy   #0\n:copy2      cpx   ZP_CNT\n            bcs   :copydone\n            lda   ZP_CNT\n            cmp   #15\n            bcc   :copy3\n            cpx   #15\n            bcs   :copydone\n:copy3      ldy   ZP_REM\n            lda   (ZP_P),y\n            and   #$7F\n            jsr   UPPER\n            ldy   #0\n            sta   (ZP_B),y\n            inc   ZP_B\n            bne   :s1c\n            inc   ZP_BHI\n:s1c        inc   ZP_REM\n            inx\n            bra   :copy2\n:copydone   ldy   #0\n            lda   #$20\n            sta   (ZP_B),y\n            ldx   ZP_SLOT\n            lda   #1\n            sta   $BF70,x\n            ldy   #7\n            lda   (ZP_P),y\n            sta   $BF80,x\n            ldy   #4\n            lda   (ZP_P),y\n            sta   $BF88,x\n            txa\n            asl   a\n            tax\n            lda   #0\n            sta   SLOTLEN,x\n            sta   SLOTLEN+1,x\n            ldx   ZP_SLOT\n            lda   #1\n            sta   SLOTFLG,x\n            jsr   RECDATES\n            jmp   OK0\n:crfail     lda   #$47\n            jmp   FAIL\n* -- DESTROY parm: +0 pcount,+1 pathlo,+2 pathhi. Missing $46; nonempty dir $4E.\nDODESTROY   jsr   MATCHSLOT\n            bcs   :dnfail\n            ldx   ZP_SLOT\n            lda   $BF70,x\n            beq   :dnfail\n            lda   $BF80,x\n            cmp   #$0D\n            beq   :ddir\n            cmp   #$0F\n            beq   :ddir\n            bra   :ddo\n:ddir       lda   $BF74,x\n            beq   :ddo\n            lda   #$4E\n            jmp   FAIL\n:ddo        lda   #0\n            sta   $BF70,x\n            txa\n            asl   a\n            tax\n            lda   #0\n            sta   SLOTLEN,x\n            sta   SLOTLEN+1,x\n            jmp   OK0\n:dnfail     lda   #$46\n            jmp   FAIL\n* -- READ/WRITE parm: +1 ref,+2 buflo,+3 bufhi,+4 reqlo,+5 hi,+6 translo,+7 hi\nDOREAD      jsr   GETFD\n            bcs   :rerr\n           * n = min(req, len-off)\n            ldy   #4\n            lda   (ZP_P),y\n            sta   ZP_CNT\n            iny\n            lda   (ZP_P),y\n            sta   ZP_CNTHI\n            jsr   REMAIN\n           * if req < remain keep req\n            lda   ZP_CNTHI\n            cmp   ZP_REMHI\n            bcc   :have\n            bne   :setrem\n            lda   ZP_CNT\n            cmp   ZP_REM\n            bcc   :have\n:setrem     lda   ZP_REM\n            sta   ZP_CNT\n            lda   ZP_REMHI\n            sta   ZP_CNTHI\n:have       lda   ZP_CNT\n            sta   ZP_SAV\n            lda   ZP_CNTHI\n            sta   ZP_SAVHI\n            jsr   DOCOPY\n            lda   ZP_SAV\n            ldy   #6\n            sta   (ZP_P),y\n            lda   ZP_SAVHI\n            iny\n            sta   (ZP_P),y\n            jmp   OK0\n:rerr       lda   #$01\n            jmp   FAIL\nDOWRITE     jsr   GETFD\n            bcs   :werr\n            ldy   #4\n            lda   (ZP_P),y\n            sta   ZP_CNT\n            iny\n            lda   (ZP_P),y\n            sta   ZP_CNTHI\n            lda   ZP_CNT\n            sta   ZP_SAV\n            lda   ZP_CNTHI\n            sta   ZP_SAVHI\n            jsr   DOCOPYW\n            lda   ZP_SAV\n            ldy   #6\n            sta   (ZP_P),y\n            lda   ZP_SAVHI\n            iny\n            sta   (ZP_P),y\n           * sync SLOTLEN for file-backed fds\n            ldy   #7\n            lda   (ZP_E),y\n            cmp   #$FF\n            beq   :wsdone\n            asl   a\n            tax\n            ldy   #3\n            lda   (ZP_E),y\n            sta   SLOTLEN,x\n            ldy   #4\n            lda   (ZP_E),y\n            sta   SLOTLEN+1,x\n:wsdone     jmp   OK0\n:werr       lda   #$01\n            jmp   FAIL\n* -- CLOSE parm +1 ref\nDOCLOSE     ldy   #1\n            lda   (ZP_P),y\n            cmp   #3\n            bcs  :ZZ1\n            jmp   OK0\n:ZZ1        \n            cmp   #8\n            bcc  :ZZ102\n            jmp   OK0\n:ZZ102        \n            sta   ZP_TMP\n            jsr   FDADDR\n            ldy   #0\n            lda   #0\n            sta   (ZP_B),y\n            jmp   OK0\n* -- SET_MARK parm {2,ref,poslo,mid,hi}; GET_MARK writes pos; SET_EOF trunc; GET_EOF writes len\nDOSETMARK   jsr   GETFD2\n            bcs   :e1\n            ldy   #2\n            lda   (ZP_P),y\n            ldy   #5\n            sta   (ZP_B),y\n            ldy   #3\n            lda   (ZP_P),y\n            ldy   #6\n            sta   (ZP_B),y\n            jmp   OK0\n:e1         lda   #$01\n            jmp   FAIL\nDOGETMARK   jsr   GETFD2\n            bcs   :e1\n            ldy   #5\n            lda   (ZP_B),y\n            ldy   #2\n            sta   (ZP_P),y\n            ldy   #6\n            lda   (ZP_B),y\n            ldy   #3\n            sta   (ZP_P),y\n            ldy   #4\n            lda   #0\n            sta   (ZP_P),y\n            jmp   OK0\n:e1         lda   #$01\n            jmp   FAIL\nDOSETEOF    jsr   GETFD2\n            bcs   :e1\n            ldy   #2\n            lda   (ZP_P),y\n            ldy   #3\n            sta   (ZP_B),y\n            ldy   #3\n            lda   (ZP_P),y\n            ldy   #4\n            sta   (ZP_B),y\n           * sync slot len if file slot\n            ldy   #7\n            lda   (ZP_B),y\n            cmp   #$FF\n            bne  :ZZ103\n            jmp   OK0\n:ZZ103        \n            asl   a\n            tax\n            ldy   #3\n            lda   (ZP_B),y\n            sta   SLOTLEN,x\n            ldy   #4\n            lda   (ZP_B),y\n            sta   SLOTLEN+1,x\n            jmp   OK0\n:e1         lda   #$01\n            jmp   FAIL\nDOGETEOF    jsr   GETFD2\n            bcs   :e1\n            ldy   #3\n            lda   (ZP_B),y\n            ldy   #2\n            sta   (ZP_P),y\n            ldy   #4\n            lda   (ZP_B),y\n            ldy   #3\n            sta   (ZP_P),y\n            ldy   #4\n            lda   #0\n            sta   (ZP_P),y\n            jmp   OK0\n:e1         lda   #$01\n            jmp   FAIL\n* -- GFI parm: +0 pcount,+1 pathlo,+2 pathhi,+3 access,+4 ftype,+5 auxlo,+6 auxhi,+7 storage,+8 blklo,+9 blkhi,+10.. dates\nDOGFI       jsr   MATCHSLOT\n            bcs   :gfail\n            ldx   ZP_SLOT\n            lda   $BF70,x\n            beq   :gfail\n            ldy   #3\n            lda   $BF84,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF88,x\n            sta   (ZP_P),y\n            iny\n            lda   #0\n            sta   (ZP_P),y\n            iny\n            sta   (ZP_P),y\n            iny\n            lda   $BF80,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF8C,x\n            sta   (ZP_P),y\n            iny\n            lda   $BF90,x\n            sta   (ZP_P),y\n            iny\n            lda   #0\n:zloop      sta   (ZP_P),y\n            iny\n            cpy   #18\n            bcc   :zloop\n           * mod stamps from slot arrays at parm+10..13\n            lda   ZP_SLOT\n            asl   a\n            tax\n            ldy   #10\n            lda   MDATE,x\n            sta   (ZP_P),y\n            iny\n            lda   MDATE+1,x\n            sta   (ZP_P),y\n            iny\n            lda   MTIME,x\n            sta   (ZP_P),y\n            iny\n            lda   MTIME+1,x\n            sta   (ZP_P),y\n            jmp   OK0\n:gfail      lda   #$46\n            jmp   FAIL\n* -- SFI $C3: record acc/ftype + mod stamps (touch)\nDOSFI       jmp   DO_SFI\n* -- TICK 10: parm buffer = 5 bytes, mode 0 = no timer\nDOTICK      ldy   #0\n:tickz      lda   #0\n            sta   (ZP_P),y\n            iny\n            cpy   #5\n            bcc   :tickz\n            jmp   OK0\n* -- RENAME $C2: parm +0 pcount,+1 pathlo,+2 pathhi,+3 newlo,+4 hi.\n* src must exist ($46); dst slot pre-seeded exist=0 gets src data+meta,\n* src cleared; dst exists -> $47 (mv falls through to copy path).\nDORENAME    jsr   MATCHSLOT\n            bcc   :rnok1\n            jmp   :rnfail\n:rnok1                  ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :rnok2\n            jmp   :rnfail\n:rnok2      lda   ZP_SLOT\n            sta   $24\n            ldy   #3\n            lda   (ZP_P),y\n            sta   ZP_SRC\n            iny\n            lda   (ZP_P),y\n            sta   ZP_SRCHI\n            lda   #0\n            sta   ZP_SLOT\n:rnscan     lda   ZP_SLOT\n            cmp   #4\n            bcs   :rnnew\n            jsr   ONESLOT\n            bcc   :rnfound\n            inc   ZP_SLOT\n            bra   :rnscan\n:rnnew      lda   #$01\n            jmp   FAIL\n:rnfound    lda   ZP_SLOT\n            sta   $25\n            ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :rndup\n           * copy src bytes to dst base\n            ldx   $24\n            lda   SLOTBASE_LO,x\n            sta   ZP_B\n            lda   SLOTBASE_HI,x\n            sta   ZP_BHI\n            ldx   $25\n            lda   SLOTBASE_LO,x\n            sta   ZP_SRC\n            lda   SLOTBASE_HI,x\n            sta   ZP_SRCHI\n            lda   $24\n            asl   a\n            tax\n            lda   SLOTLEN,x\n            sta   ZP_CNT\n            lda   SLOTLEN+1,x\n            sta   ZP_CNTHI\n            ldy   #0\n:rncopy     lda   ZP_CNT\n            ora   ZP_CNTHI\n            beq   :rncopied\n            lda   (ZP_B),y\n            sta   (ZP_SRC),y\n            inc   ZP_B\n            bne   :rns1\n            inc   ZP_BHI\n:rns1       inc   ZP_SRC\n            bne   :rns2\n            inc   ZP_SRCHI\n:rns2       lda   ZP_CNT\n            bne   :rns3\n            dec   ZP_CNTHI\n:rns3       dec   ZP_CNT\n            bra   :rncopy\n:rncopied   ldx   $25\n            lda   #1\n            sta   $BF70,x\n            lda   $24\n            asl   a\n            tay\n            lda   $25\n            asl   a\n            tax\n            lda   SLOTLEN,y\n            sta   SLOTLEN,x\n            lda   SLOTLEN+1,y\n            sta   SLOTLEN+1,x\n            lda   $BF80,y\n            sta   $BF80,x\n            lda   $BF88,y\n            sta   $BF88,x\n            ldx   $24\n            lda   #0\n            sta   $BF70,x\n            jmp   OK0\n:rndup      lda   #$47\n            jmp   FAIL\n:rnfail     lda   #$46\n            jmp   FAIL\n* ---------- helpers ----------\n* ZP scratch beyond $17: use $18-$1F (also free low ZP)\nZP_CNT      equ   $18\nZP_CNTHI    equ   $19\nZP_REM      equ   $1A\nZP_REMHI    equ   $1B\nZP_SRC      equ   $1C\nZP_SRCHI    equ   $1D\nZP_SLOT     equ   $1E\nZP_E        equ   $1F\nZP_EHI      equ   $20\nZP_SAV      equ   $21\nZP_SAVHI    equ   $22\nZP_DIR      equ   $23\nSLOTBASE_LO equ   $BF64\nSLOTBASE_HI equ   $BF68\nMDATE       equ   $BF94\nMTIME       equ   $BF9C\n* GETFD: A=parm+1 fd -> FDTAB ptr in ZP_B, carry set if bad (A preserved-ish)\nGETFD       ldy   #1\n            lda   (ZP_P),y\nGETFD2      cmp   #8\n            bcs   :bad\n            sta   ZP_TMP\n            jsr   FDADDR\n            ldy   #0\n            lda   (ZP_B),y\n            beq   :bad\n            clc\n            rts\n:bad        sec\n            rts\n* FDPTR: A=fd -> ZP_B = &FDTAB[fd]\nFDPTR       sta   ZP_TMP\nFDADDR      lda   ZP_TMP\n            asl   a\n            asl   a\n            asl   a\n            clc\n            adc   #<FDTAB\n            sta   ZP_B\n            lda   #>FDTAB\n            adc   #0\n            sta   ZP_BHI\n            rts\nREMAIN      ldy   #3\n            lda   (ZP_B),y\n            sec\n            ldy   #5\n            sbc   (ZP_B),y\n            sta   ZP_REM\n            ldy   #4\n            lda   (ZP_B),y\n            ldy   #6\n            sbc   (ZP_B),y\n            sta   ZP_REMHI\n            bcc   :neg\n            rts\n:neg        lda   #0\n            sta   ZP_REM\n            sta   ZP_REMHI\n            rts\n* DOCOPY (read): ZP_B=fdentry; buf from parm+2; count ZP_CNT; advance off\nDOCOPY      stz   ZP_DIR\n            lda   ZP_B\n            sta   ZP_E\n            lda   ZP_BHI\n            sta   ZP_EHI\n            jsr   BUFPTR\n            jsr   LOADBASE\n            jmp   :copy\nDOCOPYW     lda   #1\n            sta   ZP_DIR\n            lda   ZP_B\n            sta   ZP_E\n            lda   ZP_BHI\n            sta   ZP_EHI\n            jsr   BUFPTR\n            jsr   LOADBASE\n            bra   :copy\nBUFPTR      ldy   #2\n            lda   (ZP_P),y\n            sta   ZP_SRC\n            iny\n            lda   (ZP_P),y\n            sta   ZP_SRCHI\n            rts\nLOADBASE    ldy   #5\n            lda   (ZP_E),y\n            sta   ZP_REM\n            iny\n            lda   (ZP_E),y\n            sta   ZP_REMHI\n            ldy   #1\n            lda   (ZP_E),y\n            clc\n            adc   ZP_REM\n            sta   ZP_B\n            iny\n            lda   (ZP_E),y\n            adc   ZP_REMHI\n            sta   ZP_BHI\n            rts\n:copy       ldy   #0\n:loop       lda   ZP_CNT\n            ora   ZP_CNTHI\n            beq   :done\n            lda   ZP_DIR\n            bne   :wr\n            lda   (ZP_B),y\n            sta   (ZP_SRC),y\n            bra   :adv\n:wr         lda   (ZP_SRC),y\n            sta   (ZP_B),y\n:adv        inc   ZP_B\n            bne   :s1\n            inc   ZP_BHI\n:s1         inc   ZP_SRC\n            bne   :s2\n            inc   ZP_SRCHI\n:s2         lda   ZP_CNT\n            bne   :s3\n            dec   ZP_CNTHI\n:s3         dec   ZP_CNT\n            bra   :loop\n:done       jsr   ADVANCE\n            rts\nADVANCE     ldy   #5\n            lda   (ZP_E),y\n            clc\n            adc   ZP_SAV\n            sta   (ZP_E),y\n            iny\n            lda   (ZP_E),y\n            adc   ZP_SAVHI\n            sta   (ZP_E),y\n            ldy   #6\n            lda   (ZP_E),y\n            ldy   #4\n            cmp   (ZP_E),y\n            bcc   :advrts\n            bne   :setlen\n            ldy   #5\n            lda   (ZP_E),y\n            ldy   #3\n            cmp   (ZP_E),y\n            bcc   :advrts\n:setlen     ldy   #5\n            lda   (ZP_E),y\n            ldy   #3\n            sta   (ZP_E),y\n            ldy   #6\n            lda   (ZP_E),y\n            ldy   #4\n            sta   (ZP_E),y\n:advrts     rts\n* MATCHSLOT: path ptr parm+1 -> ZP_SLOT, carry clear if match\nMATCHSLOT   ldy   #1\n            lda   (ZP_P),y\n            sta   ZP_SRC\n            iny\n            lda   (ZP_P),y\n            sta   ZP_SRCHI\n            ldy   #0\n            lda   (ZP_SRC),y\n            sta   ZP_CNT\n            lda   #0\n            sta   ZP_SLOT\n:nextslot   lda   ZP_SLOT\n            cmp   #4\n            bcs   :nomatch\n            jsr   ONESLOT\n            bcc   :matched\n            inc   ZP_SLOT\n            bra   :nextslot\n:nomatch    sec\n            rts\n:matched    clc\n            rts\n* ONESLOT: compare request (count-prefixed at ZP_SRC) vs NAMES+16*slot\nONESLOT     lda   ZP_SLOT\n            asl   a\n            asl   a\n            asl   a\n            asl   a\n            clc\n            adc   #<NAMES\n            sta   ZP_B\n            lda   #>NAMES\n            adc   #0\n            sta   ZP_BHI\n            ldy   #0\n            lda   (ZP_SRC),y\n            beq   :nomatch\n            sta   ZP_CNTHI\n            ldy   #1\n            lda   (ZP_SRC),y\n            cmp   #$2F\n            bne   :start\n            iny\n            dec   ZP_CNTHI\n            beq   :nomatch\n:start      sty   ZP_REM\n            ldx   #0\n:cloop      cpx   ZP_CNTHI\n            beq   :matchlen\n            ldy   ZP_REM\n            lda   (ZP_SRC),y\n            and   #$7F\n            jsr   UPPER\n            sta   ZP_TMP\n            ldy   #0\n            lda   (ZP_B),y\n            cmp   ZP_TMP\n            bne   :nomatch\n            inc   ZP_B\n            bne   :s1\n            inc   ZP_BHI\n:s1         inc   ZP_REM\n            inx\n            bra   :cloop\n:matchlen   ldy   #0\n            lda   (ZP_B),y\n            cmp   #$20\n            beq   :match\n            cmp   #0\n            beq   :match\n:nomatch    sec\n            rts\n:match      clc\n            rts\nUPPER       cmp   #$61\n            bcc   :ret\n            cmp   #$7B\n            bcs   :ret\n            and   #$5F\n:ret        rts\n\n* -- CLOCK 7: copy 4 state bytes $BFA4..$BFA7 to (ZP_P); $BFA8 fail flag\nDOCLOCK     lda   $BFA8\n            beq   :ckok\n            lda   #$01\n            jmp   FAIL\n:ckok       ldy   #0\n            lda   (ZP_P),y\n            sta   ZP_B\n            iny\n            lda   (ZP_P),y\n            sta   ZP_BHI\n            ldy   #0\n:cklp       lda   $BFA4,y\n            sta   (ZP_B),y\n            iny\n            cpy   #4\n            bcc   :cklp\n            jmp   OK0\n* -- SFI $C3 (touch existing): record acc/ftype + mod stamps parm+10..13.\n* $BFA9+slot fail flag -> $01. Missing -> $46.\nDO_SFI      jsr   MATCHSLOT\n            bcs   :sfail\n            ldx   ZP_SLOT\n            lda   $BFA9,x\n            beq   :sfok\n            lda   #$01\n            jmp   FAIL\n:sfok       ldy   #3\n            lda   (ZP_P),y\n            sta   $BF84,x\n            iny\n            lda   (ZP_P),y\n            sta   $BF88,x\n            txa\n            asl   a\n            tax\n            ldy   #10\n            lda   (ZP_P),y\n            sta   MDATE,x\n            iny\n            lda   (ZP_P),y\n            sta   MDATE+1,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME+1,x\n            jmp   OK0\n:sfail      lda   #$46\n            jmp   FAIL\n* -- RECDATES: CREATE parm+8..11 (cdate/ctime) -> MDATE/MTIME arrays (ZP_SLOT).\nRECDATES    ldx   ZP_SLOT\n            txa\n            asl   a\n            tax\n            ldy   #8\n            lda   (ZP_P),y\n            sta   MDATE,x\n            iny\n            lda   (ZP_P),y\n            sta   MDATE+1,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME+1,x\n            rts\n* -- XUNLINK 37: no typed destroy in the sim kernel; post\n* -- ERR_NOSYS ($E2) so the SDK degrades to bare DESTROY\n* -- ($C1, T_DESTROY above), exactly like the direct kernel\n* -- (0021 stub) and stock kernels.\nDOXUNLINK   lda   #$E2\n            jmp   FAIL\n* -- VLINK 35: parm +1 oldptr,+3 newptr (count-prefixed via MKPATH).\n* old must exist ($46), new slot pre-seeded exist=0 ($47 if exists/matchless);\n* dst gets copy of src bytes+meta+stamps, exist=1; src kept (hard link).\nDOVLINK     jsr   MATCHSLOT\n            bcc   :vm1\n            jmp   :vfail46\n:vm1        ldx   ZP_SLOT\n            lda   $BF70,x\n            bne   :voldok\n            jmp   :vfail46\n:voldok     lda   ZP_SLOT\n            sta   $24\n            ldy   #3\n            lda   (ZP_P),y\n            ldy   #1\n            sta   (ZP_P),y\n            ldy   #4\n            lda   (ZP_P),y\n            ldy   #2\n            sta   (ZP_P),y\n            jsr   MATCHSLOT\n            bcc   :vm2\n            jmp   :vfail47\n:vm2        lda   ZP_SLOT\n            sta   $25\n            ldx   ZP_SLOT\n            lda   $BF70,x\n            beq   :vnewok\n            jmp   :vfail47\n:vnewok     ldx   $24\n            lda   SLOTBASE_LO,x\n            sta   ZP_B\n            lda   SLOTBASE_HI,x\n            sta   ZP_BHI\n            ldx   $25\n            lda   SLOTBASE_LO,x\n            sta   ZP_SRC\n            lda   SLOTBASE_HI,x\n            sta   ZP_SRCHI\n            lda   $24\n            asl   a\n            tax\n            lda   SLOTLEN,x\n            sta   ZP_CNT\n            lda   SLOTLEN+1,x\n            sta   ZP_CNTHI\n            ldy   #0\n:vcopy      lda   ZP_CNT\n            ora   ZP_CNTHI\n            beq   :vcopied\n            lda   (ZP_B),y\n            sta   (ZP_SRC),y\n            inc   ZP_B\n            bne   :vs1\n            inc   ZP_BHI\n:vs1        inc   ZP_SRC\n            bne   :vs2\n            inc   ZP_SRCHI\n:vs2        lda   ZP_CNT\n            bne   :vs3\n            dec   ZP_CNTHI\n:vs3        dec   ZP_CNT\n            bra   :vcopy\n:vcopied    ldx   $25\n            lda   #1\n            sta   $BF70,x\n            lda   $24\n            asl   a\n            tay\n            lda   $25\n            asl   a\n            tax\n            lda   SLOTLEN,y\n            sta   SLOTLEN,x\n            lda   SLOTLEN+1,y\n            sta   SLOTLEN+1,x\n            lda   $BF80,y\n            sta   $BF80,x\n            lda   $BF88,y\n            sta   $BF88,x\n            lda   MDATE,y\n            sta   MDATE,x\n            lda   MDATE+1,y\n            sta   MDATE+1,x\n            lda   MTIME,y\n            sta   MTIME,x\n            lda   MTIME+1,y\n            sta   MTIME+1,x\n            jmp   OK0\n:vfail46    lda   #$46\n            jmp   FAIL\n:vfail47    lda   #$47\n            jmp   FAIL\n* -- VSETATTR 32 (utime): parm +1 pathptr(count-prefixed), +3 mask, +10..13 mtime LE secs.\n* mask&8 (VSA_M_MTIME): record mtime LE into slot MDATE/MTIME words.\n* device storage ($0A/$0B) -> $E2 (ENOSYS: touch note-once path);\n* utime_fail flag $BFA9+slot -> $01 (EUNKNOWN: cannot-update path); missing $46.\nDOVSETATTR  jsr   MATCHSLOT\n            bcs   :vsfail\n            ldx   ZP_SLOT\n            lda   $BF80,x\n            cmp   #$0A\n            beq   :vsnosys\n            cmp   #$0B\n            beq   :vsnosys\n            lda   $BFA9,x\n            beq   :vsok\n            lda   #$01\n            jmp   FAIL\n:vsok       ldy   #3\n            lda   (ZP_P),y\n            and   #$08\n            beq   OK0\n            txa\n            asl   a\n            tax\n            ldy   #10\n            lda   (ZP_P),y\n            sta   MDATE,x\n            iny\n            lda   (ZP_P),y\n            sta   MDATE+1,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME,x\n            iny\n            lda   (ZP_P),y\n            sta   MTIME+1,x\n            jmp   OK0\n:vsnosys    lda   #$E2\n            jmp   FAIL\n:vsfail     lda   #$46\n            jmp   FAIL\nOK0         lda   #0\nOKA         sta   ZP_RES\n            lda   #0\n            sta   ZP_CFLAG\n            jmp   RETN\nFAIL        sta   ZP_RES\n            lda   #1\n            sta   ZP_CFLAG\nRETN        lda   ZP_CFLAG\n            beq   :noc\n            sec\n            bcs   :svres\n:noc        clc\n:svres      lda   ZP_RES\n            sta   $EA27\n            php\n            pla\n            sta   $EA28\n            ldy   #0\n:rsvlp      lda   $EA00,y\n            sta   $00,y\n            iny\n            cpy   #$24\n            bcc   :rsvlp\n            ldx   $EA25\n            ldy   $EA26\n            lda   $EA28\n            pha\n            plp\n            lda   $EA27\n            rts\n'

def fail(msg):
    print("FAIL:", msg)
    sys.exit(1)


def find_bins(work):
    """Shipped binaries only: HDV /bin preferred (with provenance assert
    against freshly built targets when present); fallback builds/loads the
    same shipped targets (patched basename/dirname, maux-llvm touch/ln).
    The stale patched-tree touch/ln are NEVER used. Missing = FAIL."""
    bins = {}
    llvm = ROOT / "build/bin/maux-llvm"
    expected = {"touch": llvm / "touch.bin", "ln": llvm / "ln.bin",
                "basename": PATCHED / "basename.bin", "dirname": PATCHED / "dirname.bin"}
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
                     f"(build the workstation card or the maux-llvm/patched target first)")
            bins[t] = p
        src = f"shipped-targets (HDV absent; patched basename/dirname + maux-llvm touch/ln under {ROOT}/build)"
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
        fail("merlin32 assemble of $FF00 stub failed: " + (r.stdout + r.stderr)[-2000:])
    gate = work / "gate.bin"; gate.write_bytes(b"\x4c\x00\xe0")   # JMP $E000
    halt = work / "halt.bin"; halt.write_bytes(b"\x4c\xf0\xff")   # JMP $FFF0
    return work / "stub", gate, halt


class Guest:
    def __init__(self, work, bins, stub, gate, halt):
        self.work, self.bins = work, bins
        self.stub, self.gate, self.halt = stub, gate, halt

    def run(self, tool, args, stdin=b"", files=(), clock=b"\x00\x00\x00\x00", clock_fail=0):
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
            for j in range(len(nm), 16):
                state[no + j] = 0x20
        (w / "state.bin").write_bytes(bytes(state))
        loads = [f"main:0x0800:{self.bins[tool]}", f"main:0x0200:{w/'argv.bin'}",
                 f"main:0x0300:{w/'strs.bin'}", f"main:0x8400:{w/'stdin.bin'}",
                 f"main:0xBF00:{w/'state.bin'}",
                 f"rom:0xE000:{self.stub}", f"lchi:0xE000:{self.stub}",
                 f"rom:0xFF00:{self.gate}", f"lchi:0xFF00:{self.gate}",
                 f"rom:0xFFF0:{self.halt}", f"lchi:0xFFF0:{self.halt}"]
        for i in range(len(files)):
            loads.append(f"main:0x{SLOT_BASES[i]:04X}:{w/f'file{i}.bin'}")
        cmd = [str(EMU)] + sum([["--load", l] for l in loads], []) + [
            "--pc", "0x0800", "--halt-pc", f"0x{HALT_PC:04X}", "--lc-ram",
            "--max-cycles", "40000000",
            "--dump", "main:0xBF00:256",
            "--dump", f"main:0x{STDOUT_ADDR:04X}:12288",
            "--dump", f"main:0x{STDERR_ADDR:04X}:1024"]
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



# ---- independent per-tool models (documented guest contracts) ----
USAGE_BASENAME = b"usage: basename string [suffix]\n"
USAGE_DIRNAME = b"usage: dirname string\n"
USAGE_TOUCH = b"usage: touch [-c] path...\n"
USAGE_LN = b"usage: ln [-s] [-f] target link_name\n"
TOOLONG_BASENAME = b"basename: string too long\n"
TOOLONG_DIRNAME = b"dirname: string too long\n"
WBUFSZ = 96


def _guest(seg):
    """Host arg bytes as the guest sees them (runner sets hi-bit):
    a host CR ($0D) becomes guest $8D, which norm() shows as LF."""
    return bytes(0x8D if c == 0x0D else c for c in seg)


def _len8(s):
    """Guest length scan: 8-bit Y wraps at 256 -> BN_LEN/DN_LEN = 0 for
    strings of 256+ bytes (falls out of the iny/bne loop)."""
    n = len(s)
    return 0 if n >= 256 else n


def m_basename(s, suffix=None):
    """basename.s XCU: returns (exit, stdout_norm, stderr_norm)."""
    if suffix is not None and False:
        pass
    ln = _len8(s)
    if ln == 0:
        # empty string OR 256+ wrap: printnl -> empty line
        return 0, b"\n", b""
    b = s[:ln] if len(s) >= 256 else s
    # note: len>=256 already returned via ln==0 above
    if all(c == 0x2F for c in b):
        return 0, b"/\n", b""
    end = len(b)
    while end > 0 and b[end - 1] == 0x2F:
        end -= 1
    start = 0
    for i in range(end):
        if b[i] == 0x2F:
            start = i + 1
    if suffix:
        suf = suffix.encode("latin-1") if isinstance(suffix, str) else suffix
        baseln = end - start
        if len(suf) < baseln and b[end - len(suf):end] == suf:
            end -= len(suf)
    seg = b[start:end]
    if len(seg) >= WBUFSZ:
        return 1, b"", TOOLONG_BASENAME
    return 0, norm(_guest(seg)) + b"\n", b""


def m_dirname(s):
    """dirname.s XCU: returns (exit, stdout_norm, stderr_norm)."""
    ln = _len8(s)
    if ln == 0:
        return 0, b".\n", b""  # empty or 256+ wrap -> dotcase
    b = s
    if all(c == 0x2F for c in b):
        return 0, b"/\n", b""
    end = len(b)
    while end > 0 and b[end - 1] == 0x2F:
        end -= 1
    if 0x2F not in b[:end]:
        return 0, b".\n", b""
    last = max(i for i in range(end) if b[i] == 0x2F)
    end2 = last + 1
    while end2 > 0 and b[end2 - 1] == 0x2F:
        end2 -= 1
    if end2 == 0:
        return 0, b"/\n", b""
    seg = b[:end2]
    if len(seg) >= WBUFSZ:
        return 1, b"", TOOLONG_DIRNAME
    return 0, norm(_guest(seg)) + b"\n", b""


def pack_stamp(yy, mon, day, hour, minute):
    """touch.s PARSESTAMP packing -> (mdate_word, mtime_word)."""
    date_lo = ((mon & 0x07) << 5) | (day & 0x1F)
    date_hi = ((yy & 0x7F) << 1) | ((mon >> 3) & 0x01)
    return (date_hi << 8) | date_lo, (hour << 8) | minute


def parse_stamp_ok(st):
    """touch.s PARSESTAMP validity + packed words, or None if usage error."""
    head = st.split(".", 1)[0]
    if len(head) not in (10, 12) or not head.isdigit():
        return None
    if len(head) == 12:
        yy = int(head[2:4]); rest = head[4:]
    else:
        yy = int(head[0:2]); rest = head[2:]
    mon, day, hour, minute = (int(rest[i:i + 2]) for i in (0, 2, 4, 6))
    if "." in st:
        sec = st.split(".", 1)[1]
        if len(sec) != 2 or not sec.isdigit():
            return None
    if not (1 <= mon <= 12 and 1 <= day <= 31 and hour < 24 and minute < 60):
        return None
    return pack_stamp(yy, mon, day, hour, minute)


CLOCK_DATE = (24 << 9) | (3 << 5) | 15   # ProDOS date 2024-03-15
CLOCK_TIME = (12 << 8) | 30          # 12:30
CLOCK_BYTES = bytes([CLOCK_DATE & 0xFF, CLOCK_DATE >> 8, CLOCK_TIME & 0xFF, CLOCK_TIME >> 8])


def build_cases():
    T = []

    def add(name, tool, args, stdin=b"", files=(), out=None, exit=0, err=b"", exist=None, content=None, stamps=None, clock=CLOCK_BYTES, clock_fail=0):
        T.append((name, tool, args, stdin, list(files), out, exit, err, exist, content, stamps, clock, clock_fail))

    def F(nm, data, meta=None, **kw):
        m = dict(meta or {}); m.update(kw)
        return (nm, data, m)

    def E(nm):  # placeholder slot: named, not existing (CREATE/VLINK target)
        return F(nm, b"", {"exist": 0, "storage": 0, "ftype": 0})

    def lnerr(old, new):
        return ("ln: %s -> %s: cannot link\n" % (old, new)).encode()

    # ---------- basename ----------
    def bn(name, args, s, suffix=None, out=None, exit=None, err=None):
        e, o, r = m_basename(s.encode("latin-1") if isinstance(s, str) else s, suffix)
        add(name, "basename", args,
            out=(o if out is None else out), exit=(e if exit is None else exit), err=(r if err is None else err))

    bn("basename-simple", ["foo"], "foo")
    bn("basename-path", ["/usr/bin/foo"], "/usr/bin/foo")
    bn("basename-trailing-slash", ["a/b/"], "a/b/")
    bn("basename-many-trailing", ["a/b///"], "a/b///")
    bn("basename-root", ["/"], "/")
    bn("basename-double-slash", ["//"], "//")
    bn("basename-triple-slash", ["///"], "///")
    bn("basename-empty", [""], "")
    bn("basename-rel-dotfile", [".hidden"], ".hidden")
    bn("basename-dot-comp", ["a/."], "a/.")
    bn("basename-dotdot", ["a/.."], "a/..")
    bn("basename-dot-slash-file", ["./a"], "./a")
    bn("basename-suffix-strip", ["foo.txt", ".txt"], "foo.txt", ".txt")
    bn("basename-suffix-fullpath", ["/a/foo.txt", ".txt"], "/a/foo.txt", ".txt")
    bn("basename-suffix-eq-base-nos", ["foo.txt", "foo.txt"], "foo.txt", "foo.txt")
    bn("basename-suffix-longer-nos", ["foo", ".txtlong"], "foo", ".txtlong")
    bn("basename-suffix-empty-nos", ["foo.txt", ""], "foo.txt", "")
    bn("basename-suffix-mismatch", ["foo.txt", ".md"], "foo.txt", ".md")
    bn("basename-suffix-bc", ["abc", "bc"], "abc", "bc")
    bn("basename-suffix-one-char-short", ["ab", "b"], "ab", "b")
    bn("basename-suffix-eq-baseln-nos", ["ab", "ab"], "ab", "ab")
    bn("basename-94-fit", ["a" * 94], "a" * 94)
    bn("basename-95-fit", ["a" * 95], "a" * 95)
    bn("basename-96-toolong", ["a" * 96], "a" * 96)
    bn("basename-100-toolong", ["/" + "a" * 100], "/" + "a" * 100)
    bn("basename-longdir-shortbase", ["/" + "d" * 200 + "/f"], "/" + "d" * 200 + "/f")
    bn("basename-255-toolong", ["a" * 255], "a" * 255)
    # 8-bit wrap quirk: 256+ byte string scans to LEN=0 -> empty line, exit 0
    bn("basename-256-wrap-empty", ["a" * 256], "a" * 256)
    bn("basename-300-wrap-empty", ["a" * 300], "a" * 300)
    bn("basename-embedded-lf", ["a\nb"], "a\nb")
    bn("basename-embedded-cr", ["a\rb"], "a\rb")
    bn("basename-hibit", ["caf\u00e9"], "caf\u00e9".encode("utf-8"))
    add("basename-usage-noargs", "basename", [], out=b"", exit=2, err=USAGE_BASENAME)
    add("basename-usage-three", "basename", ["a", "b", "c"], out=b"", exit=2, err=USAGE_BASENAME)
    add("basename-stdin-ignored", "basename", ["x/y"], stdin=b"ignored\n", out=b"y\n", exit=0, err=b"")

    # ---------- dirname ----------
    def dn(name, args, s):
        e, o, r = m_dirname(s.encode("latin-1") if isinstance(s, str) else s)
        add(name, "dirname", args, out=o, exit=e, err=r)

    dn("dirname-file", ["foo"], "foo")
    dn("dirname-path", ["a/b"], "a/b")
    dn("dirname-deep", ["a/b/c"], "a/b/c")
    dn("dirname-abs", ["/a/b"], "/a/b")
    dn("dirname-rootfile", ["/a"], "/a")
    dn("dirname-root", ["/"], "/")
    dn("dirname-double-slash", ["//"], "//")
    dn("dirname-empty", [""], "")
    dn("dirname-trailing-slash", ["a/b/"], "a/b/")
    dn("dirname-many-trailing", ["a/b///"], "a/b///")
    dn("dirname-double-slash-mid", ["a//b"], "a//b")
    dn("dirname-dot-slash-file", ["./a"], "./a")
    dn("dirname-dot-comp", ["a/./b"], "a/./b")
    dn("dirname-dotdot-comp", ["a/../b"], "a/../b")
    dn("dirname-94-fit", ["d" * 94 + "/f"], "d" * 94 + "/f")
    dn("dirname-95-fit", ["d" * 95 + "/f"], "d" * 95 + "/f")
    dn("dirname-96-toolong", ["d" * 96 + "/f"], "d" * 96 + "/f")
    dn("dirname-longbase-shortdir", ["ab/" + "f" * 200], "ab/" + "f" * 200)
    dn("dirname-255-toolong", ["d" * 150 + "/" + "f" * 104], "d" * 150 + "/" + "f" * 104)
    dn("dirname-256-wrap-dot", ["a" * 256], "a" * 256)
    dn("dirname-300-wrap-dot", ["a/" + "b" * 298], "a/" + "b" * 298)
    dn("dirname-embedded-lf", ["a\nb/c"], "a\nb/c")
    dn("dirname-hibit", ["caf\u00e9/x"], "caf\u00e9/x".encode("utf-8"))
    add("dirname-usage-noargs", "dirname", [], out=b"", exit=2, err=USAGE_DIRNAME)
    add("dirname-usage-two", "dirname", ["a", "b"], out=b"", exit=2, err=USAGE_DIRNAME)

    # ---------- touch (shipped LLVM-MOS C: apps/maux/touch.c) ----------
    # Contract: stat(path)==0 -> utime(path,NULL) [VSETATTR mtime=time(NULL)
    # from SYS_CLOCK ProDOS date]; ENOSYS/ENOTSUP -> one-time note, rc stays;
    # other utime error -> "cannot update times of '<p>'" rc1. stat!=0 ->
    # open(O_CREAT) unless -c; create failure -> "cannot create '<p>'" rc1.
    # No -t/-r in shipped touch: any other option char is usage exit2.
    OLD_DATE, OLD_TIME = 0x1111, 0x2222
    DATA = b"hello cr\x8dworld\x8d"

    def prodos_time(date, time):
        mdays = [0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334]
        y = date >> 9; m = (date >> 5) & 0x0F; d = date & 0x1F
        y += 2000 if y < 40 else 1900
        days = (y - 1970) * 365 + (y - 1969) // 4 + mdays[m - 1] + d - 1
        if m > 2 and (y & 3) == 0:
            days += 1
        return ((days * 24 + ((time >> 8) & 0x1F)) * 3600 + (time & 0x3F) * 60) & 0xFFFFFFFF

    CLOCK_SECS = prodos_time(CLOCK_DATE, CLOCK_TIME)
    SEC_LO, SEC_HI = CLOCK_SECS & 0xFFFF, (CLOCK_SECS >> 16) & 0xFFFF
    NOTE = b"touch: note: no utime in this SDK; existing files are left unchanged (create-only)\n"

    def T1(name, args, files, exit=0, err=b"", stamps=None, exist=None, content=None, clock=CLOCK_BYTES, clock_fail=0):
        add(name, "touch", args, files=files, out=b"", exit=exit, err=err,
            stamps=stamps, exist=exist, content=content, clock=clock, clock_fail=clock_fail)

    # existing file: utime(NULL) records time(NULL) (stub CLOCK) into MDATE/MTIME
    T1("touch-existing-clock", ["F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", SEC_LO, SEC_HI)], content=[("F1", DATA)])
    # clock copy fails -> time()=-1 -> utime mtime 0xFFFFFFFF, still exit 0
    T1("touch-existing-clockfail", ["F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", 0xFFFF, 0xFFFF)], clock_fail=1)
    # missing file -> created empty; no utime call (stamps are CREATE zeros, not asserted)
    T1("touch-missing-create", ["F1"], [E("F1")],
       exist=[("F1", 1, None)], content=[("F1", b"")])
    # -c: missing not created (exit 0, silent); existing still utime'd
    T1("touch-c-missing-skip", ["-c", "F1"], [E("F1")], exist=[("F1", 0, None)])
    T1("touch-c-existing-utime", ["-c", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", SEC_LO, SEC_HI)])
    # combined/attached option forms
    T1("touch-cc-attached", ["-cc", "F1"], [E("F1")], exist=[("F1", 0, None)])
    # "--" terminates options; dash-named operand after it
    T1("touch-dashdash", ["--", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", SEC_LO, SEC_HI)])
    T1("touch-dashdash-dashname", ["--", "-X"], [F("-X", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("-X", SEC_LO, SEC_HI)])
    T1("touch-dashdash-only-usage", ["--"], [], exit=2, err=USAGE_TOUCH)
    # usage exit2: no operands, unknown options (incl. legacy -t/-r), -c alone
    T1("touch-usage-noargs", [], [], exit=2, err=USAGE_TOUCH)
    T1("touch-usage-c-only", ["-c"], [], exit=2, err=USAGE_TOUCH)
    T1("touch-badopt-x", ["-x", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       exit=2, err=USAGE_TOUCH, stamps=[("F1", OLD_DATE, OLD_TIME)])
    T1("touch-t-is-badopt", ["-t", "2401010000", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       exit=2, err=USAGE_TOUCH, stamps=[("F1", OLD_DATE, OLD_TIME)])
    T1("touch-r-is-badopt", ["-r", "REF1", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       exit=2, err=USAGE_TOUCH, stamps=[("F1", OLD_DATE, OLD_TIME)])
    T1("touch-longopt-is-badopt", ["--no-create", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       exit=2, err=USAGE_TOUCH, stamps=[("F1", OLD_DATE, OLD_TIME)])
    # device operands: stat ok, utime ENOSYS -> one-time note, exit 0, stamps unchanged
    T1("touch-device-note", ["DEV1"], [F("DEV1", b"", {"storage": 0x0A, "mdate": OLD_DATE, "mtime": OLD_TIME})],
       exit=0, err=NOTE, stamps=[("DEV1", OLD_DATE, OLD_TIME)])
    T1("touch-blkdevice-note", ["DEV1"], [F("DEV1", b"", {"storage": 0x0B, "mdate": OLD_DATE, "mtime": OLD_TIME})],
       exit=0, err=NOTE, stamps=[("DEV1", OLD_DATE, OLD_TIME)])
    T1("touch-two-devices-note-once", ["DEV1", "DEV2"],
       [F("DEV1", b"", {"storage": 0x0A, "mdate": OLD_DATE, "mtime": OLD_TIME}),
        F("DEV2", b"", {"storage": 0x0A, "mdate": OLD_DATE, "mtime": OLD_TIME})],
       exit=0, err=NOTE, stamps=[("DEV1", OLD_DATE, OLD_TIME), ("DEV2", OLD_DATE, OLD_TIME)])
    # multiple operands: existing stamped, missing created
    T1("touch-multi-all", ["F1", "F2"], [F("F1", DATA), E("F2")],
       stamps=[("F1", SEC_LO, SEC_HI)], exist=[("F2", 1, None)], content=[("F2", b"")])
    # utime failure on first operand: reported, loop continues, exit 1
    T1("touch-utime-fail-continues", ["F1", "F2"],
       [F("F1", DATA, {"utime_fail": 1, "mdate": OLD_DATE, "mtime": OLD_TIME}), F("F2", DATA)],
       exit=1, err=b"touch: cannot update times of 'F1'\n",
       stamps=[("F1", OLD_DATE, OLD_TIME), ("F2", SEC_LO, SEC_HI)])
    # CREATE failure (all 4 slots exist, new name): cannot-create, full name, exit 1
    T1("touch-create-noslot", ["NEW1"],
       [F("A1", b"1"), F("A2", b"2"), F("A3", b"3"), F("A4", b"4")],
       exit=1, err=b"touch: cannot create 'NEW1'\n")
    LONG = "N" * 100
    T1("touch-create-noslot-longname", [LONG],
       [F("A1", b"1"), F("A2", b"2"), F("A3", b"3"), F("A4", b"4")],
       exit=1, err=("touch: cannot create '%s'\n" % LONG).encode())
    # empty operand: mkpath invalid -> cannot create '' exit 1
    T1("touch-empty-operand", [""], [F("F1", DATA)],
       exit=1, err=b"touch: cannot create ''\n", content=[("F1", DATA)])
    # 15-char max name and repeated operand
    T1("touch-15char-name", ["F" * 15], [F("F" * 15, DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F" * 15, SEC_LO, SEC_HI)])
    T1("touch-repeated-operand", ["F1", "F1"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", SEC_LO, SEC_HI)], content=[("F1", DATA)])
    # trailing slash on existing file: mkpath strips it -> utime on F1
    T1("touch-trailing-slash", ["F1/"], [F("F1", DATA, mdate=OLD_DATE, mtime=OLD_TIME)],
       stamps=[("F1", SEC_LO, SEC_HI)])

    # ---------- ln (shipped LLVM-MOS C: apps/maux/ln.c) ----------
    # Contract: usage exit2 unless exactly 2 operands (flags -s/-f, -- ok).
    # link() via SYS_VLINK: $46->ENOENT(2) msg "<link>': 2", $47->EEXIST(17).
    # -f retries once after unlink on EEXIST. -s: symlink() SDK stub ENOSYS
    # -> "operation not supported on this filesystem". tf_i32 prints errno.
    def LN(name, args, files, exit=0, err=b"", exist=None, content=None, stamps=None):
        add(name, "ln", args, files=files, out=b"", exit=exit, err=err, exist=exist, content=content, stamps=stamps)

    def lnerr(link, e):
        return ("ln: cannot create link '%s': %s\n" % (link, e)).encode()

    def lnunsupported(link):
        return ("ln: cannot create link '%s': operation not supported on this filesystem\n" % link).encode()

    LN("ln-new-link", ["F1", "F2"], [F("F1", DATA), E("F2")],
       exist=[("F1", 1, None), ("F2", 1, None)], content=[("F2", DATA), ("F1", DATA)])
    LN("ln-link-stamps-copied", ["F1", "F2"],
       [F("F1", DATA, mdate=0x3344, mtime=0x5566), E("F2")], stamps=[("F2", 0x3344, 0x5566)])
    LN("ln-empty-src", ["F1", "F2"], [F("F1", b""), E("F2")],
       exist=[("F2", 1, None)], content=[("F2", b"")])
    LN("ln-binary-src", ["F1", "F2"], [F("F1", bytes(range(256)) * 3), E("F2")],
       content=[("F2", bytes(range(256)) * 3)])
    LN("ln-missing-src", ["NOPE", "F2"], [E("F2")],
       exit=1, err=lnerr("F2", 2), exist=[("F2", 0, None)])
    LN("ln-dst-exists", ["F1", "F2"], [F("F1", DATA), F("F2", b"old")],
       exit=1, err=lnerr("F2", 17), content=[("F2", b"old"), ("F1", DATA)])
    LN("ln-same-file", ["F1", "F1"], [F("F1", DATA)],
       exit=1, err=lnerr("F1", 17), content=[("F1", DATA)])
    LN("ln-usage-noargs", [], [], exit=2, err=USAGE_LN)
    LN("ln-usage-onearg", ["F1"], [F("F1", DATA)], exit=2, err=USAGE_LN)
    LN("ln-usage-threeargs", ["F1", "F2", "F3"], [F("F1", DATA), E("F2")], exit=2, err=USAGE_LN,
       exist=[("F2", 0, None)])
    LN("ln-usage-badopt", ["-x", "F1", "F2"], [F("F1", DATA), E("F2")], exit=2, err=USAGE_LN,
       exist=[("F2", 0, None)])
    # -s is a flag: with one operand -> usage; with two -> symlink ENOSYS
    LN("ln-dash-s-one-operand-usage", ["-s", "F2"], [E("F2")], exit=2, err=USAGE_LN,
       exist=[("F2", 0, None)])
    LN("ln-dash-s-unsupported", ["-s", "F1", "F2"], [F("F1", DATA), E("F2")],
       exit=1, err=lnunsupported("F2"), exist=[("F2", 0, None), ("F1", 1, None)])
    LN("ln-dash-sf-unsupported", ["-sf", "F1", "F2"], [F("F1", DATA), F("F2", b"old")],
       exit=1, err=lnunsupported("F2"), content=[("F2", b"old")])
    # -f replaces existing dst (unlink + link); -f on new dst plain success
    LN("ln-force-replaces", ["-f", "F1", "F2"], [F("F1", DATA), F("F2", b"old")],
       exit=0, exist=[("F2", 1, None)], content=[("F2", DATA), ("F1", DATA)])
    LN("ln-force-new", ["-f", "F1", "F2"], [F("F1", DATA), E("F2")],
       exit=0, content=[("F2", DATA)])
    # "--" terminator; dash-named target after it is an operand
    LN("ln-dashdash", ["--", "F1", "F2"], [F("F1", DATA), E("F2")],
       exit=0, content=[("F2", DATA)])
    LN("ln-dashdash-dash-target-missing", ["--", "-s", "F2"], [E("F2")],
       exit=1, err=lnerr("F2", 2), exist=[("F2", 0, None)])
    # long names: mkpath rejects >64 ($40 -> ENOENT 2); full link name in msg
    LN("ln-longpath-missing-fullmsg", ["N" * 100, "M" * 100], [E("F2")],
       exit=1, err=lnerr("M" * 100, 2), exist=[("F2", 0, None)])
    LN("ln-src-is-dir-slot", ["D1", "F2"], [F("D1", b"", {"storage": 0x0D, "ftype": 0x0F}), E("F2")],
       exist=[("F2", 1, None)])
    # mkpath strips trailing slash / collapses //: src resolves to F1
    LN("ln-trailing-slash-src-exists", ["F1/", "F2"], [F("F1", DATA), E("F2")],
       exit=0, content=[("F2", DATA)])
    LN("ln-trailing-slash-src-missing", ["NOPE/", "F2"], [E("F2")],
       exit=1, err=lnerr("F2", 2), exist=[("F2", 0, None)])
    LN("ln-double-slash-src", ["//F1", "F2"], [F("F1", DATA), E("F2")],
       exit=0, content=[("F2", DATA)])
    return T


def main():
    work = Path(tempfile.mkdtemp(prefix="a3003-sim."))
    try:
        bins = find_bins(work)
        stub, gate, halt = build_stub(work)
        g = Guest(work, bins, stub, gate, halt)
        cases = build_cases()
        npass = 0
        per_tool = {}
        for (name, tool, args, stdin, files, exp_out, exp_exit, exp_err,
             exp_exist, exp_content, exp_stamps, clock, clock_fail) in cases:
            status, out, err, fb, st = g.run(tool, args, stdin, files, clock=clock, clock_fail=clock_fail)
            probs = []
            if status != exp_exit:
                probs.append(f"exit {status} != {exp_exit}")
            if exp_out is not None and norm(out) != exp_out:
                probs.append(f"stdout {norm(out)[:120]!r} != {exp_out[:120]!r} (len {len(norm(out))} vs {len(exp_out)})")
            if exp_err is not None and norm(err) != exp_err:
                probs.append(f"stderr {norm(err)[:120]!r} != {exp_err[:120]!r} (len {len(norm(err))} vs {len(exp_err)})")
            names = [f[0] for f in files]
            if exp_content:
                for nm, data in exp_content:
                    i = names.index(nm)
                    if fb[i] != data:
                        probs.append(f"{nm}: content {fb[i][:60]!r} len={len(fb[i])} != exp len={len(data)} {data[:60]!r}")
            if exp_exist:
                for nm, ex, stor in exp_exist:
                    i = names.index(nm)
                    got_ex, got_stor = st[0x70 + i], st[0x80 + i]
                    if got_ex != ex or (stor and got_stor != stor):
                        probs.append(f"{nm}: exist={got_ex} stor=${got_stor:02X} != exist={ex} stor=${stor:02X}")
            if exp_stamps:
                for nm, md, mt in exp_stamps:
                    i = names.index(nm)
                    got_md = st[0x94 + 2 * i] | (st[0x95 + 2 * i] << 8)
                    got_mt = st[0x9C + 2 * i] | (st[0x9D + 2 * i] << 8)
                    if (got_md, got_mt) != (md, mt):
                        probs.append(f"{nm}: stamps mdate=${got_md:04X} mtime=${got_mt:04X} != mdate=${md:04X} mtime=${mt:04X}")
            per_tool.setdefault(tool, [0, 0])
            per_tool[tool][1] += 1
            if probs:
                print(f"FAIL {name}: " + "; ".join(probs))
            else:
                npass += 1
                per_tool[tool][0] += 1
                print(f"pass {name} (exit={status}, {len(out)}B stdout)")
        print(f"A2-3018: {npass}/{len(cases)} cases pass (" +
              ", ".join(f"{t} {per_tool[t][0]}/{per_tool[t][1]}" for t in sorted(per_tool)) + ")")
        return 0 if npass == len(cases) else 1
    finally:
        import shutil
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
