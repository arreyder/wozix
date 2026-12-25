#!/usr/bin/env python3
"""A2-3559 EVID-01/KERN-01 gate: execute the AS-BUILT CSEG_XU and RMDIRP bodies
(extracted verbatim from third_party/src/maux-patched at runtime) under a2emu65
with stubbed kernel/MLI collaborators. Proves: typed refusal ($ED/$EC), DESTROY
param_count reset to 1, GFI/DESTROY errno propagation ($46/$4E), bad-mode $E1,
and that post-cutover rmdir -p (RMDIRP) sets carry on $4E/$46 from SC_XUNLINK.
"""
import pathlib, shutil, subprocess, sys, tempfile
ROOT = pathlib.Path(__file__).resolve().parent.parent
PATCHED = ROOT/'third_party/src/maux-patched'
MERLIN = ROOT/'toolchains/.install/maux-tools/bin/merlin32'
def extract(path, start, end):
    lines = path.read_text().splitlines()
    i = next(i for i,l in enumerate(lines) if l.startswith(start))
    j = next(i for i,l in enumerate(lines[i:], i) if l.startswith(end))
    return '\n'.join(lines[i:j+1])
def main():
    cut = PATCHED/'src/kernel/cutseg.s'; rmd = PATCHED/'src/bin/rmdir.s'
    xu = extract(cut, 'CSEG_XU', ':xuret')
    rp = extract(rmd, 'RMDIRP', ':fail')
    # :fail block ends with rts on next line after ':fail sec'
    rp_lines = rp.splitlines()
    assert rp_lines[-1].strip().startswith(':fail')
    rp += '\n            rts\n'
    # A2-3678 USER-01: the legacy fallback is DIRCHK-gated; extract
    # the real body too (its :fail/:ok locals scope under DIRCHK).
    dc = extract(rmd, 'DIRCHK', ':ok')
    assert dc.splitlines()[-1].strip().startswith(':ok')
    dc += '\n            rts\n'
    hdr = """ org $2000
PRC_PARM equ $10
DPARM equ $20
RP_MIN equ $21
RESA equ $30
DSTFLAG equ $38
DSTPARM0 equ $39
SC_FTYPE equ $3A
SC_GFIERR equ $3B
SC_DSTERR equ $3C
SC_XUERR equ $3D
SC_XUERR2 equ $3E
SC_UNLERR equ $3F
XUCALLS equ $40
UNLCALLS equ $41
LASTDPARM equ $42
SC_GFIERRB equ $43
SC_STYP equ $44
GFIPARM equ $50
GFIPARM_STYP equ $57
STYP_DIR equ $0D
XUNLINK_FILE equ 1
XUNLINK_DIR equ 2
ERR_INVAL equ $E1
ERR_NOSYS equ $E2
ERR_NOTDIR equ $EC
ERR_ISDIR equ $ED
PCNT_DESTROY equ 1
MLI_PATHLO equ 1
MLI_PATHHI equ 2
MLI_GFI_FTYPE equ 4
PML_GFI_PARMS equ $0300
PRC_PATHBUF equ $0320
PATHBUF equ $0500
TPLBUF equ $0600
RESB equ $0400
START jsr RUNCASES
HALT bra HALT
* ---- stubs ----
PCPI_CALLPARM clc
 rts
PCPY_MLI_PATH clc
 rts
PRC_FILE_BUSY clc
 rts
PMLI_GFI_CALL lda SC_FTYPE
 sta PML_GFI_PARMS+MLI_GFI_FTYPE
 lda SC_GFIERR
 rts
LZ_INVAL_CN rts
PML_DSTRY_CLL inc DSTFLAG
 lda PRC_PARM
 sta DSTPARM0
 lda SC_DSTERR
 rts
PRC_RET_MLI_A sta RESA
 pha
 lda RESA
 beq :rok
 sec
 bra :rout
:rok clc
:rout pla
 rts
PRC_FAIL_A sta RESA
 sec
 rts
SC_XUNLINK inc XUCALLS
 lda DPARM
 sta LASTDPARM
 ldx XUCALLS
 cpx #1
 beq :sx1
 lda SC_XUERR2
 bra :sxg
:sx1 lda SC_XUERR
:sxg cmp #0
 beq :sxok
 sec
 rts
:sxok clc
 lda #0
 rts
SC_GFI lda SC_GFIERRB
 cmp #0
 beq :sgok
 sec
 rts
:sgok lda SC_STYP
 sta GFIPARM_STYP
 clc
 lda #0
 rts
SC_UNLINK inc UNLCALLS
 lda SC_UNLERR
 cmp #0
 beq :suok
 sec
 rts
:suok clc
 lda #0
 rts
"""
    def case_xu(idx, mode, ftype, gierr, dsterr):
        b = 0x400+idx*4
        return f""" lda #{mode}
 sta PRC_PARM
 lda #<PRC_PATHBUF
 sta PRC_PARM+1
 lda #>PRC_PATHBUF
 sta PRC_PARM+2
 lda #{ftype}
 sta SC_FTYPE
 lda #{gierr}
 sta SC_GFIERR
 lda #{dsterr}
 sta SC_DSTERR
 stz DSTFLAG
 stz DSTPARM0
 stz RESA
 jsr CSEG_XU
 php
 sta ${b:04X}
 lda DSTFLAG
 sta ${b+2:04X}
 lda DSTPARM0
 sta ${b+3:04X}
 pla
 and #1
 sta ${b+1:04X}
"""
    def case_rp(idx, xu1, xu2, unlerr, gfierr=0, styp=0x0D):
        b = 0x400+32+idx*4
        return f""" ldx #10
:cpy{idx} lda TPLBUF,x
 sta PATHBUF,x
 dex
 bpl :cpy{idx}
 lda #{xu1}
 sta SC_XUERR
 lda #{xu2}
 sta SC_XUERR2
 lda #{unlerr}
 sta SC_UNLERR
 lda #{gfierr}
 sta SC_GFIERRB
 lda #{styp}
 sta SC_STYP
 stz XUCALLS
 stz UNLCALLS
 stz LASTDPARM
 jsr RMDIRP
 php
 sta ${b:04X}
 lda UNLCALLS
 sta ${b+2:04X}
 lda LASTDPARM
 sta ${b+3:04X}
 pla
 and #1
 sta ${b+1:04X}
"""
    driver = "RUNCASES lda #0\n"
    # FILE on file -> destroy, parm0 reset to 1, ok
    driver += case_xu(0, 1, 0, 0, 0)
    # FILE on dir -> ERR_ISDIR $ED, no destroy
    driver += case_xu(1, 1, 15, 0, 0)
    # DIR on file -> ERR_NOTDIR $EC, no destroy
    driver += case_xu(2, 2, 0, 0, 0)
    # DIR on dir -> destroy, parm0==1
    driver += case_xu(3, 2, 15, 0, 0)
    # GFI missing $46 -> propagated, no destroy
    driver += case_xu(4, 1, 0, 0x46, 0)
    # bad mode 9 -> ERR_INVAL $E1
    driver += case_xu(5, 9, 0, 0, 0)
    # DIR on non-empty dir: DESTROY $4E propagated carry set
    driver += case_xu(6, 2, 15, 0, 0x4E)
    # RMDIRP: XUNLINK $4E -> carry SET A=$4E
    driver += case_rp(0, 0x4E, 0x4E, 0)
    # RMDIRP: XUNLINK $46 -> carry SET A=$46
    driver += case_rp(1, 0x46, 0x46, 0)
    # RMDIRP: NOSYS $E2 -> bare DESTROY fallback ok -> carry CLEAR
    driver += case_rp(2, 0xE2, 0, 0)
    # RMDIRP: leaf ok, parent $4E -> carry SET A=$4E
    driver += case_rp(3, 0, 0x4E, 0)
    # A2-3678 USER-01: NOSYS fallback, DIRCHK lookup FAILS ($46)
    # -> carry SET, bare DESTROY never called (UNLCALLS=0): a
    # regular file swapped in after a failed lookup survives.
    driver += case_rp(4, 0xE2, 0xE2, 0, gfierr=0x46)
    # A2-3678 USER-01: NOSYS fallback, DIRCHK sees a regular file
    # (storage $06) -> carry SET A=$EC, DESTROY never called.
    driver += case_rp(5, 0xE2, 0xE2, 0, gfierr=0, styp=0x06)
    driver += " rts\n"
    tpl = bytes([10])+b'/VOL/D1/D2'
    src = hdr + xu + '\n' + rp + '\n' + dc + '\n' + driver
    fails=[]
    with tempfile.TemporaryDirectory(prefix='a2-3559-') as td:
        td=pathlib.Path(td)
        (td/'h.s').write_text(src)
        tplp = td/'tpl.bin'; tplp.write_bytes(tpl)
        r = subprocess.run([str(MERLIN),'-v','h.s'], cwd=td, capture_output=True, text=True)
        if r.returncode!=0 or not (td/'h').exists():
            print(r.stdout[-3000:]); print(r.stderr[-1000:]); return 1
        a2 = shutil.which('a2emu65')
        assert a2, 'a2emu65 not on PATH'
        r = subprocess.run([a2,'--load',f'main:0x2000:{td}/h','--load',f'main:0x600:{tplp}','--pc','0x2000','--max-cycles','200000','--dump','main:0x400:0x40'], capture_output=True, text=True)
        out = r.stdout + r.stderr
        # a2emu65 prints dump as hex; parse hex bytes after dump marker if present
        res = parse_dump(out)
        if res is None:
            print('could not parse dump; raw head:'); print(out[:3000])
            lst=(td/'h_Output.txt')
            if lst.exists():
                for ln in lst.read_text(errors='replace').splitlines():
                    if 'RUNCASES' in ln or 'START' in ln: print('LST:',ln)
            return 1
    def slot(i): return tuple(res[i*4:i*4+4])
    expect_xu = [
        (0,0,1,1), (0xED,1,0,0), (0xEC,1,0,0), (0,0,1,1),
        (0x46,1,0,0), (0xE1,1,0,0), (0x4E,1,1,1),
    ]
    # A for success is RESA=0 via DESTROY rts A=0 preserved? PRC_RET stub pla restores A=0. ok.
    for i,e in enumerate(expect_xu):
        got = slot(i)
        ok = got==e
        print(f"CSEG_XU case{i}: {'ok' if ok else 'FAIL'} got={[hex(x) for x in got]} want={[hex(x) for x in e]}")
        if not ok: fails.append(f'xu{i}')
    def slotr(i): return tuple(res[32+i*4:32+i*4+4])
    # RMDIRP slots: [A, carry, unl_calls, last_dparm]; A after :fail sec preserves errno? :fail sec rts - A untouched by sec ✓. Success A=whatever last stub left (0).
    expect_rp = [
        (0x4E,1,0,2),   # XUNLINK $4E
        (0x46,1,0,2),   # XUNLINK $46
        (None,0,1,2),   # NOSYS -> bare DESTROY ok
        (0x4E,1,0,2),   # leaf ok, parent $4E
        (0x46,1,0,2),   # NOSYS + DIRCHK lookup fails: no DESTROY
        (0xEC,1,0,2),   # NOSYS + DIRCHK non-dir: no DESTROY
    ]
    # every generated case must have an expectation, and vice versa
    n_xu = driver.count(' jsr CSEG_XU\n'); n_rp = driver.count(' jsr RMDIRP\n')
    assert (len(expect_xu), len(expect_rp)) == (n_xu, n_rp), \
        f'cases xu={n_xu} rp={n_rp}, expectations xu={len(expect_xu)} rp={len(expect_rp)}'
    for i,e in enumerate(expect_rp):
        got = slotr(i)
        ok = (e[0] is None or got[0]==e[0]) and got[1:]==e[1:]
        print(f"RMDIRP case{i}: {'ok' if ok else 'FAIL'} got={[hex(x) for x in got]} want={e}")
        if not ok: fails.append(f'rp{i}')
    checked = len(expect_xu) + len(expect_rp)
    print('A2-3559 CSEG_XU/RMDIRP gate:', 'FAIL '+','.join(fails) if fails else f'PASS ({checked} cases)')
    return 1 if fails else 0
def parse_dump(out):
    # a2emu65 --dump prints lines like "0400: xx xx ..." or hex string; be liberal:
    import re
    m = re.search(r'main:\$0400:(.*)$', out, re.M)
    lines=[]
    if m:
        chunk = out[m.start():]
        toks = re.findall(r'\b([0-9a-fA-F]{2})\b', chunk)
        bs = bytes(int(t,16) for t in toks)
        if len(bs)>=64: return bs[:64]
    toks = re.findall(r'\b([0-9a-fA-F]{2})\b', out)
    return None
if __name__=='__main__':
    sys.exit(main())
