#!/usr/bin/env python3
"""A2-1198: real-binary a2emu65 gate for the per-pid FD bitmap (patch 0032).

PRC_FND_FR_FD used to probe each candidate slot (fds 3..7) through
PRC_GET_FDOBJ (~92 cycles per probe). It now reads K_FD_BMAP[pid]
bits, maintained solely by PRC_SET_FDOBJ (zeroed by SCH_CREATE).
This gate drives the built MAUXPLAY.SYSTEM in a2emu65 over fixtures
loaded into the real FD_COLS (aux bank 0) and K_FD_BMAP cells:

  * lowest-free-fd cases free@3/5/7 and none-free: result fd (or the
    ERR_INVAL tail) plus cycles/call asserted well under the measured
    scan baselines (121.8 / 305.8 / 489.8 / 526.8),
  * PRC_SET_FDOBJ writer: setting fd5 sets its bitmap bit and the
    FDOBJ cell; clearing it (value 0) clears the bit; the returned
    A still holds the stored value,
  * authority negative control: an occupied FDOBJ cell whose bit was
    never set is reported free by PRC_FND_FR_FD (the bitmap is the
    authority; the writer case above pins the completeness side).

usage: test-fd-bitmap.py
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

FD_COLS = 0xB400
ERR_INVAL = 0xE1

HARNESS_HEAD = r"""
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
        lda #2
        sta K_CURPID
"""

CALL_FND = r"""
        lda #$5A
        sta P_TMP2
        lda #200
        sta REPCTR
@rep:   jsr PRC_FND_FR_FD
        dec REPCTR
        bne @rep
        lda P_FD
        sta RES+2
        lda P_TMP2
        sta RES+3
        lda K_RESULT
        sta RES
        lda K_RESULT_ERR
        sta RES+1
halt:   jmp halt
"""

CALL_SET = r"""
        lda #2
        sta P_PID
        lda #5
        sta P_FD
        lda #9
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        sta RES+3
        lda K_FD_BMAP+2
        sta RES+5
        lda #0
        sta P_TMP2
        jsr PRC_SET_FDOBJ
        sta RES+4
halt:   jmp halt
"""


def fd_index(fd, pid):
    a1 = fd >> 1; c0 = fd & 1
    a2 = ((c0 << 7) | (a1 >> 1)) & 0xFF; c1 = a1 & 1
    a3 = ((c1 << 7) | (a2 >> 1)) & 0xFF; c2 = a2 & 1
    return a3 | pid, c2


def load_symbols():
    listing = open(LISTING, errors="replace").read()
    names = ["PRC_FND_FR_FD", "PRC_SET_FDOBJ", "PRC_FAIL_A", "K_CURPID",
             "K_FD_BMAP", "P_FD", "P_PID", "P_TMP2", "K_RESULT",
             "K_RESULT_ERR", "CPILC_SRC", "CPILC_SRC_END"]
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
        sys.exit(f"test-fd-bitmap: missing symbol {n}")
    return sym


def run_case(tmp, sym, body, occupied=(), bmap_bits=()):
    src = [f"{k} = ${v:04X}" for k, v in sym.items()
           if k not in ("CPILC_SRC", "CPILC_SRC_END")]
    src += ["RES = $0600", "REPCTR = $0604"]
    open(f"{tmp}/h.s", "w").write("\n".join(src) + "\n" + HARNESS_HEAD + body)
    open(f"{tmp}/h.cfg", "w").write(
        'MEMORY { M: start=$0300, size=$400, file="%O.code"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; }\n')
    r = subprocess.run([os.path.join(TC, "ca65"), "-o", f"{tmp}/h.o", f"{tmp}/h.s"],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-fd-bitmap: ca65 failed:\n{r.stderr}")
    r = subprocess.run([os.path.join(TC, "ld65"), "-C", f"{tmp}/h.cfg", "-o", f"{tmp}/h.bin",
                        "-Ln", f"{tmp}/h.lbl", f"{tmp}/h.o"], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-fd-bitmap: ld65 failed:\n{r.stderr}")
    labels = dict((m[2], int(m[1], 16)) for m in
                  re.finditer(r"al ([0-9A-F]+) \.(\w+)", open(f"{tmp}/h.lbl").read()))
    kernel = open(KERNEL, "rb").read()
    page1 = kernel[sym["CPILC_SRC"] - 0x2000:sym["CPILC_SRC_END"] - 0x2000]
    open(f"{tmp}/page1", "wb").write(page1)
    aux0 = bytearray(0x10200 - 0x800)
    for fd in occupied:
        idx, carry = fd_index(fd, 2)
        aux0[FD_COLS - 0x800 + idx + (0x100 if carry else 0)] = 9
    open(f"{tmp}/aux0", "wb").write(bytes(aux0))
    bmap = bytearray(49)
    for fd in bmap_bits:
        bmap[2] |= 1 << fd
    open(f"{tmp}/bmap", "wb").write(bytes(bmap))
    args = [EMU, "--lc-ram",
            "--load", f"main:0x2000:{KERNEL}",
            "--load", f"main:0x1300:{BUILD}/MAUXPLAY_LSEG",
            "--load", f"lcb2:0xD000:{BUILD}/MAUXPLAY_LSEG2",
            "--load", f"lcb2:0xD400:{BUILD}/MAUXPLAY_KSEG",
            "--load", f"lchi:0xE000:{OBJ}/copyin.page",
            "--load", f"main:0x0500:{tmp}/page1",
            "--load", f"main:0x0300:{tmp}/h.bin.code",
            "--load", f"aux0:0x0800:{tmp}/aux0",
            "--load", f"main:0x{sym['K_FD_BMAP']:04X}:{tmp}/bmap",
            "--pc", "0x0300", "--halt-pc", f"0x{labels['halt']:04X}",
            "--max-cycles", "4000000",
            "--dump", "main:0x0600:6",
            "--dump", f"main:0x{sym['K_FD_BMAP']:04X}:49",
            "--dump", "aux0:0x0800:66560"]
    r = subprocess.run(args, capture_output=True, text=True, timeout=60)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", r.stdout)
    if not m:
        return None, r.stdout[-400:] + r.stderr[-300:]
    dumps = {}
    for tag, pat in (("res", r"main:\$0600:((?: [0-9A-F]{2})+)"),
                     ("bmap", r"main:\$%04X:((?: [0-9A-F]{2})+)" % sym["K_FD_BMAP"]),
                     ("aux0", r"aux0:\$0800:((?: [0-9A-F]{2})+)")):
        mm = re.search(r"(?m)^" + pat, r.stdout)
        dumps[tag] = bytes.fromhex(mm.group(1)) if mm else b""
    return (dumps, int(m.group(1))), None


def main():
    if not (os.path.exists(KERNEL) and os.path.exists(LISTING)):
        print("test-fd-bitmap: SKIP (direct kernel not built)")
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
        # lowest-free-fd + cycles vs measured scan baselines
        cases = [
            ("free@3", {4, 5, 6, 7}, 3, 121.8),
            ("free@5", {3, 4, 6, 7}, 5, 305.8),
            ("free@7", {3, 4, 5, 6}, 7, 489.8),
        ]
        for label, occ, want_fd, baseline in cases:
            got, err = run_case(tmp, sym, CALL_FND, occupied=occ, bmap_bits=occ)
            check(got is not None, f"{label}: did not halt: {err}")
            if got:
                d, cyc = got
                per = cyc / 200
                check(d["res"][2] == want_fd and d["res"][1] == 0,
                      f"{label}: P_FD {d['res'][2]} != {want_fd} (err {d['res'][1]})")
                check(d["res"][3] == 0x5A,
                      f"{label}: P_TMP2 clobbered across FND ({d['res'][3]:02X} != 5A; dev-open holds its handle there)")
                check(per < baseline * 0.85,
                      f"{label}: {per:.1f} cyc/call not 15% under scan baseline {baseline}")
                print(f"  {label}: {per:.1f} cyc/call (scan baseline {baseline})")

        # none free: ERR_INVAL tail preserved
        got, err = run_case(tmp, sym, CALL_FND, occupied={3, 4, 5, 6, 7},
                            bmap_bits={3, 4, 5, 6, 7})
        check(got is not None, f"none: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["res"][0] == ERR_INVAL and d["res"][1] == 1 and cyc / 200 < 526.8 * 0.85,
                  f"none: result {d['res'][0]:02X}/{d['res'][1]} cyc {cyc/200:.1f}")

        # authority negative control: occupied cell, bit never set -> free
        got, err = run_case(tmp, sym, CALL_FND, occupied={3, 4, 5, 6, 7},
                            bmap_bits={4, 5, 6, 7})
        check(got is not None, f"neg-auth: did not halt: {err}")
        if got:
            d, cyc = got
            check(d["res"][2] == 3 and d["res"][1] == 0,
                  f"neg-auth: P_FD {d['res'][2]} != 3 (bitmap is the authority)")

        # writer: PRC_SET_FDOBJ maintains bit + cell, A preserved
        got, err = run_case(tmp, sym, CALL_SET, occupied=(), bmap_bits=())
        check(got is not None, f"writer: did not halt: {err}")
        if got:
            d, cyc = got
            idx, carry = fd_index(5, 2)
            cell = FD_COLS - 0x800 + idx + (0x100 if carry else 0)
            check(d["res"][3] == 9 and d["res"][4] == 0,
                  f"writer: A after set/clear {d['res'][3]}/{d['res'][4]} != 9/0")
            check(d["res"][5] == (1 << 5),
                  f"writer: bit5 must set after nonzero set (byte {d['res'][5]:08b})")
            check(d["bmap"][2] == 0,
                  f"writer: bit5 must clear after value-0 set (byte {d['bmap'][2]:08b})")
            check(d["aux0"][cell] == 0, "writer: FDOBJ cell must be 0 after clear")

    print(f"test-fd-bitmap: {checks - bad}/{checks} checks passed"
          + (" (BAD %d)" % bad if bad else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
