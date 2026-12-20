#!/usr/bin/env python3
"""A2-1184: real-binary a2emu65 gate for the PRC_WAIT_CORE child-count
fast path (kernel patch 0030).

Exercises the built MAUXPLAY.SYSTEM in a2emu65: harness patches the
PRC_FAIL_A / PRC_RET_OK0 exit jumps (and PRC_BLCK_RTRY entry) to RTS so
syscall tails return to the harness with K_RESULT/K_RESULT_ERR set.

Cases:
  * no-child fast path: K_PAR_NCHILD=0 -> ERR_CHILD without the 47-cell
    scan (cycles/call asserted well under the 591-cycle scan baseline),
  * stale-high recount: count=5 with no children -> scan runs once,
    recounts the cell to the exact 0,
  * with-child: a live child (shadow cell + annex parent recheck) still
    reaches the block path with P_COUNT=1 and recount=1 (the fast path
    must not skip a real child),
  * PPCB_WR_PAR writer: real call incs the parent's cell (and saturates
    at PCB_COUNT), pinning the inc-only writer the invariant rests on.

usage: test-waitcore-childcount.py
Exits 0 on PASS (or SKIP when the direct kernel is not built yet).
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KERNEL = os.path.join(ROOT, "build/direct/maux/build/MAUXPLAY.SYSTEM")
LISTING = os.path.join(ROOT, "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt")
BUILD = os.path.dirname(KERNEL)
OBJ = os.path.join(ROOT, "build/direct/obj")
TC = os.path.join(ROOT, "toolchains/.install/cc65/bin")
EMU = os.environ.get('A2EMU65', '~/wozix/tools/a2emu65')
if not os.path.exists(EMU):
    EMU = "a2emu65"

ERR_CHILD = 0xE3
HARNESS = r"""
        .setcpu "65C02"
        .export halt
        .code
        .export _start
_start:
        ldy #0
@cp1:   lda $0500,y
        sta $0100,y
        iny
        cpy #$60
        bne @cp1
        lda #$60
        sta PRC_FAIL_A+6
        sta PRC_RET_OK0+6
        sta PRC_BLCK_RTRY
BEGIN
halt:   jmp halt
"""

CALL_WAIT = r"""
        lda #CURPID
        sta K_CURPID
        lda #<RES
        sta PRC_PARM
        lda #>RES
        sta PRC_PARM+1
        stz PRC_WFLAGS
        lda #200
        sta REPCTR
@rep:   jsr PRC_WAIT_CORE
        dec REPCTR
        bne @rep
        lda K_RESULT
        sta RES
        lda K_RESULT_ERR
        sta RES+1
        lda P_COUNT
        sta RES+2
"""

CALL_WRPAR = r"""
        lda #CHILD
        sta P_PID
        lda #PARENT
        jsr PPCB_WR_PAR
"""


def load_symbols():
    listing = open(LISTING, errors="replace").read()
    names = ["PRC_WAIT_CORE", "PRC_FAIL_A", "PRC_RET_OK0", "PRC_BLCK_RTRY",
             "PPCB_WR_PAR", "K_CURPID", "PRC_PARM", "PRC_WFLAGS", "K_PAR_SHD",
             "K_PAR_NCHILD", "K_RESULT", "K_RESULT_ERR", "P_COUNT", "P_PID",
             "CPILC_SRC", "CPILC_SRC_END"]
    sym = {}
    for n in names:
        m = re.search(r"^\s*" + n + r"\s+=\s+\{?\$([0-9A-F]+)\}?$", listing, re.M)
        if m:
            sym[n] = int(m.group(1), 16)
            continue
        m = re.search(r"00/([0-9A-F]+)[^\n]*\n(?:.*\n){0,3}?[^\n]*" + n + r"\s+ds", listing)
        if m:
            sym[n] = int(m.group(1), 16)
            continue
        sys.exit(f"test-waitcore-childcount: missing symbol {n}")
    return sym


def run_case(tmp, sym, body, extra_src, par_cells=None, nchild=None,
             annex=None, reps_marker=True):
    src = [f"{k} = ${v:04X}" for k, v in sym.items()
           if k not in ("CPILC_SRC", "CPILC_SRC_END")]
    src += ["RES = $0600", "REPCTR = $0604"] + extra_src
    open(f"{tmp}/h.s", "w").write("\n".join(src) + "\n" +
                                  HARNESS.replace("BEGIN", body))
    open(f"{tmp}/h.cfg", "w").write(
        'MEMORY { M: start=$0300, size=$400, file="%O.code"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; }\n')
    r = subprocess.run([os.path.join(TC, "ca65"), "-o", f"{tmp}/h.o", f"{tmp}/h.s"],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-waitcore-childcount: ca65 failed:\n{r.stderr}")
    r = subprocess.run([os.path.join(TC, "ld65"), "-C", f"{tmp}/h.cfg", "-o", f"{tmp}/h.bin",
                        "-Ln", f"{tmp}/h.lbl", f"{tmp}/h.o"], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-waitcore-childcount: ld65 failed:\n{r.stderr}")
    labels = dict((m[2], int(m[1], 16)) for m in
                  re.finditer(r"al ([0-9A-F]+) \.(\w+)", open(f"{tmp}/h.lbl").read()))
    kernel = open(KERNEL, "rb").read()
    page1 = kernel[sym["CPILC_SRC"] - 0x2000:sym["CPILC_SRC_END"] - 0x2000]
    open(f"{tmp}/page1", "wb").write(page1)
    par = bytearray(49)
    for cell, val in (par_cells or {}).items():
        par[cell] = val
    open(f"{tmp}/par", "wb").write(bytes(par))
    nch = bytearray(49)
    for pid, val in (nchild or {}).items():
        nch[pid] = val
    open(f"{tmp}/nchild", "wb").write(bytes(nch))
    aux0 = bytearray(768)
    for off, val in (annex or {}).items():
        aux0[off] = val
    open(f"{tmp}/aux0", "wb").write(bytes(aux0))
    args = [EMU, "--lc-ram",
            "--load", f"main:0x2000:{KERNEL}",
            "--load", f"main:0x1300:{BUILD}/MAUXPLAY_LSEG",
            "--load", f"lcb2:0xD000:{BUILD}/MAUXPLAY_LSEG2",
            "--load", f"lcb2:0xD400:{BUILD}/MAUXPLAY_KSEG",
            "--load", f"lchi:0xE000:{OBJ}/copyin.page",
            "--load", f"main:0x0500:{tmp}/page1",
            "--load", f"main:0x0300:{tmp}/h.bin.code",
            "--load", f"main:0x{sym['K_PAR_SHD']:04X}:{tmp}/par",
            "--load", f"main:0x{sym['K_PAR_NCHILD']:04X}:{tmp}/nchild",
            "--load", f"aux0:0x0800:{tmp}/aux0",
            "--pc", "0x0300", "--halt-pc", f"0x{labels['halt']:04X}",
            "--max-cycles", "4000000",
            "--dump", "main:0x0600:4",
            "--dump", f"main:0x{sym['K_PAR_NCHILD']:04X}:49",
            "--dump", f"main:0x{sym['K_PAR_SHD']:04X}:49",
            "--dump", "aux0:0x0800:768"]
    r = subprocess.run(args, capture_output=True, text=True, timeout=60)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", r.stdout)
    if not m:
        return None, r.stdout[-500:] + r.stderr[-300:]
    dumps = {}
    for tag, pat in (("res", r"main:\$0600:((?: [0-9A-F]{2})+)"),
                     ("nchild", r"main:\$%04X:((?: [0-9A-F]{2})+)" % sym["K_PAR_NCHILD"]),
                     ("par", r"main:\$%04X:((?: [0-9A-F]{2})+)" % sym["K_PAR_SHD"]),
                     ("aux0", r"aux0:\$0800:((?: [0-9A-F]{2})+)")):
        mm = re.search(r"(?m)^" + pat, r.stdout)
        dumps[tag] = bytes.fromhex(mm.group(1)) if mm else b""
    return (dumps, int(m.group(1))), None


def main():
    if not (os.path.exists(KERNEL) and os.path.exists(LISTING)):
        print("test-waitcore-childcount: SKIP (direct kernel not built)")
        return 0
    sym = load_symbols()
    checks = bad = 0

    def check(ok, what):
        nonlocal checks, bad
        checks += 1
        if not ok:
            bad += 1
            print("  BAD " + what)

    with tempfile.TemporaryDirectory() as tmp:
        # 1. no-child fast path: ERR_CHILD, far under the 591-cycle scan
        got, err = run_case(tmp, sym, CALL_WAIT, ["CURPID = 2"])
        check(got is not None, f"nochild: did not halt: {err}")
        if got:
            d, cyc = got
            per = cyc / 200
            check(d["res"][0] == ERR_CHILD and d["res"][1] == 1,
                  f"nochild: result {d['res'][0]:02X}/{d['res'][1]} != ERR_CHILD/1")
            check(per < 200, f"nochild: {per:.1f} cyc/call not < 200 (scan baseline 591)")
            check(d["nchild"][2] == 0, "nochild: recount cell[2] != 0")
            print(f"  nochild fast path: {per:.1f} cyc/call (scan baseline 591.3)")

        # 2. stale-high recount: count=5, no children -> scan once, recount 0
        got, err = run_case(tmp, sym, CALL_WAIT, ["CURPID = 2"],
                            nchild={2: 5})
        # single call via reps=200 would recount on rep 1 then fast-path;
        # assert final cell exact and result still ERR_CHILD
        check(got is not None, f"stalehigh: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["res"][0] == ERR_CHILD and d["nchild"][2] == 0,
                  f"stalehigh: result {d['res'][0]:02X} cell[2]={d['nchild'][2]} != ERR_CHILD/0")

        # 3. with-child: live child still blocks (no fast-path skip);
        #    P_COUNT=1, recount=1, result untouched (block patch RTS)
        #    annex pid3: state+1=1 (RUNNABLE), parent+4=2 ; shadow cell 48-3=45 -> 2
        got, err = run_case(tmp, sym, CALL_WAIT, ["CURPID = 2"],
                            par_cells={45: 2}, nchild={2: 1},
                            annex={16 * 3 + 1: 1, 16 * 3 + 4: 2})
        check(got is not None, f"withchild: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["res"][2] == 1, f"withchild: P_COUNT {d['res'][2]} != 1")
            check(d["nchild"][2] == 1, f"withchild: recount cell[2]={d['nchild'][2]} != 1")
            check(d["res"][1] == 0 and d["res"][0] != ERR_CHILD,
                  f"withchild: must reach block path, not ERR_CHILD (got {d['res'][0]:02X}/{d['res'][1]})")

        # 4. PPCB_WR_PAR writer: incs parent cell, saturates at 48
        got, err = run_case(tmp, sym, CALL_WRPAR, ["CHILD = 3", "PARENT = 2"])
        check(got is not None, f"wrpar: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["aux0"][16 * 3 + 4] == 2, "wrpar: annex PCB_PARENT != 2")
            check(d["nchild"][2] == 1, f"wrpar: cell[2]={d['nchild'][2]} != 1 after inc")
        got, err = run_case(tmp, sym, CALL_WRPAR, ["CHILD = 3", "PARENT = 2"],
                            nchild={2: 48})
        check(got is not None, f"wrpar-sat: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["nchild"][2] == 48, f"wrpar-sat: cell[2]={d['nchild'][2]} != 48 (saturate)")

    print(f"test-waitcore-childcount: {checks - bad}/{checks} checks passed"
          + (" (BAD %d)" % bad if bad else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
