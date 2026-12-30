#!/usr/bin/env python3
"""A2-1176 matched before/after for the SCH_WAKE1 blocked-bitmap walk (P2.3).

The baseline is the current A2-1052 scan (K_BLK_N guard + 48-cell recount
scan); the candidate walks a 6-byte blocked bitmap (bit set by SCH_SLEEP,
cleared on hit, stale bits self-heal via the K_WAIT_SHD cell test) instead
of scanning every cell.  Both scan bodies are transcribed cell-for-cell
from sched2.s (hit bodies record the pid into a buffer and resume; the
candidate is charged for its bit-clear + resume, the baseline for its
inx resume).  Each variant is assembled with ca65 and run under a2emu65
over identical fixtures (template shadow (+bitmap) re-seeded before every
call, 200 calls per measurement).  Hit lists must match exactly.

usage: bench-wakeup-bitmap.py [--reps N] [--keep]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EMU = "~/wozix/tools/a2emu65"
CA65 = ROOT / "toolchains/.install/cc65/bin/ca65"
LD65 = ROOT / "toolchains/.install/cc65/bin/ld65"
WORK = ROOT / "build/wakeup-bitmap-bench"

HEADER = r"""
        .setcpu "65C02"
K_WAIT_SHD  = $2000
K_BLK_BMAP  = $2040
K_BLK_N     = $2046
K_WAKE_COUNT = $2047
REPCTR      = $2048
K_SW_CHAN   = $14
K_PCB_SCRATCH = $2050
HITBUF      = $2100
TPL_SHD     = $2200
TPL_BMAP    = $2240
        .export _start
        .code
_start:
        lda     #200
        sta     REPCTR
:rep    jsr     seed
        lda     CHAN
        jsr     scan
        dec     REPCTR
        bne     :rep
        jmp     halt
seed:   ldy     #0
:s1     lda     TPL_SHD,y
        sta     K_WAIT_SHD,y
        iny
        cpy     #48
        bne     :s1
        ldy     #0
:s2     lda     TPL_BMAP,y
        sta     K_BLK_BMAP,y
        iny
        cpy     #6
        bne     :s2
        lda     TPL_BLKN
        sta     K_BLK_N
        stz     K_WAKE_COUNT
        rts
halt:   jmp     halt
CHAN:   .byte   $A0
TPL_BLKN: .byte 0
        .export CHAN, TPL_BLKN, TPL_SHD, TPL_BMAP, halt
"""

# Baseline: A2-1052 SCH_WAKE1 scan, hit body = record pid (biased X -> pid).
BASE_SCAN = r"""
scan:
        stz     K_WAKE_COUNT
        cmp     #0
        beq     :nowk
        sta     K_SW_CHAN
        lda     K_BLK_N
        beq     :nowk
        ldx     #256-48
        stz     K_BLK_N
:scan   lda     K_WAIT_SHD-(256-48),x
        beq     :next
        inc     K_BLK_N
        cmp     K_SW_CHAN
        beq     :hit
:next   inx
        bne     :scan
:nowk   rts
:hit    txa
        clc
        adc     #48
        ldy     K_WAKE_COUNT
        sta     HITBUF,y
        inc     K_WAKE_COUNT
        lda     K_SW_CHAN
        bra     :next
"""

# Candidate: bitmap walk.  Hit body records pid, clears the bit and resumes
# the bit loop (byte idx / next bit recomputed from the pid in X).
CAND_SCAN = r"""
scan:
        stz     K_WAKE_COUNT
        cmp     #0
        beq     :nowk
        sta     K_SW_CHAN
        lda     K_BLK_N
        beq     :nowk
        cmp     #24
        bcs     :legacy
        bra     :bmap
:legacy ldx     #256-48
        stz     K_BLK_N
:lscan  lda     K_WAIT_SHD-(256-48),x
        beq     :lnext
        inc     K_BLK_N
        cmp     K_SW_CHAN
        beq     :lhit
:lnext  inx
        bne     :lscan
        rts
:lhit   txa
        clc
        adc     #48
        ldy     K_WAKE_COUNT
        sta     HITBUF,y
        inc     K_WAKE_COUNT
        lda     K_SW_CHAN
        bra     :lnext
:bmap   stz     K_BLK_N
        ldx     #0
:byte   cpx     #6
        bcs     :done
        lda     K_BLK_BMAP,x
        beq     :nbyte
        sta     K_PCB_SCRATCH+5
        ldy     #0
:bit    lda     K_PCB_SCRATCH+5
        beq     :nbyte
        lsr     a
        sta     K_PCB_SCRATCH+5
        sty     K_PCB_SCRATCH+6
        bcs     :test
        iny
        bra     :bit
:test   stx     K_PCB_SCRATCH+3
        txa
        asl     a
        asl     a
        asl     a
        clc
        adc     K_PCB_SCRATCH+6
        tax
        lda     K_WAIT_SHD,x
        beq     :resume
        inc     K_BLK_N
        cmp     K_SW_CHAN
        beq     :hit
:resume
        ldx     K_PCB_SCRATCH+3
        ldy     K_PCB_SCRATCH+6
        iny
        bra     :bit
:nowk   rts
:hit    ldy     K_WAKE_COUNT
        txa
        sta     HITBUF,y
        inc     K_WAKE_COUNT
        ldx     K_PCB_SCRATCH+3
        lda     #1
:mloop  cpy     #0
        beq     :mdone
        asl     a
        dey
        bra     :mloop
:mdone  eor     #$FF
        and     K_BLK_BMAP,x
        sta     K_BLK_BMAP,x
        ldx     K_PCB_SCRATCH+3
        ldy     K_PCB_SCRATCH+6
        iny
        bra     :bit
:nbyte  inx
        bra     :byte
:done   rts
"""

CASES = [
    ("empty",      {}, 0, 0xA0),
    ("sparse-hit", {5: 0xA0}, 1, 0xA0),
    ("sparse-miss", {5: 0xA0}, 1, 0xB0),
    ("sparse3-hit", {40: 0x80, 41: 0x80, 42: 0x80}, 3, 0x80),
    ("sparse3-miss", {40: 0x80, 41: 0x80, 42: 0x80}, 3, 0x90),
    ("dense48-hit", {i: 0x80 for i in range(48)}, 48, 0x80),
    ("mixed-hit-miss", {5: 0xA0, 6: 0xB0, 40: 0xA0}, 3, 0xA0),
    ("stale-bit",  {}, 1, 0xA0),   # bitmap bit for pid5 set below, cell 0
]


def build(name, scan_asm, work):
    src = work / f"{name}.s"
    text = HEADER + scan_asm
    # this ca65 uses @name scoped labels, not Merlin-style :name
    text = re.sub(r"(?<![\w$]):([A-Za-z_]\w*)", r"@\1", text)
    text = re.sub(r"(?m)^(@[A-Za-z_]\w*)(?=[ \t]|$)", r"\1:", text)
    src.write_text(text)
    obj = work / f"{name}.o"
    binf = work / f"{name}.bin"
    subprocess.run([str(CA65), "-o", str(obj), str(src)], check=True)
    cfg = work / f"{name}.cfg"
    cfg.write_text(
        'MEMORY { RAM: start = $1000, size = $2000, fill = yes; }\n'
        'SEGMENTS { CODE: load = RAM, type = ro; }\n')
    subprocess.run([str(LD65), "-C", str(cfg), "-o", str(binf), str(obj)],
                   check=True)
    lbl = work / f"{name}.lbl"
    subprocess.run([str(LD65), "-C", str(cfg), "-Ln", str(lbl),
                    "-o", str(binf), str(obj)], check=True)
    syms = {}
    for line in lbl.read_text().splitlines():
        m = re.match(r"al\s+([0-9A-Fa-f]+)\s+\.?(\w+)", line)
        if m:
            syms[m.group(2)] = int(m.group(1), 16)
    return binf, syms


def fixture_bytes(case, cells, blk_n):
    tpl = bytearray(48)
    for pid, chan in cells.items():
        tpl[pid] = chan
    bmap = bytearray(6)
    for pid in cells:
        bmap[pid >> 3] |= 1 << (pid & 7)
    if case == "stale-bit":
        bmap[0] |= 1 << 5
    return bytes(tpl), bytes(bmap)


def run_variant(name, scan_asm, work, reps):
    binf, syms = build(name, scan_asm, work)
    results = {}
    for case, cells, blk_n, chan in CASES:
        tpl, bmap = fixture_bytes(case, cells, blk_n)
        with tempfile.NamedTemporaryFile(delete=False) as f:
            f.write(tpl)
            tplf = f.name
        with tempfile.NamedTemporaryFile(delete=False) as f:
            f.write(bmap)
            bmapf = f.name
        chanf = work / "chan.bin"
        chanf.write_bytes(bytes([chan]))
        blknf = work / "blkn.bin"
        blknf.write_bytes(bytes([blk_n]))
        cmd = [EMU,
               "--load", f"main:0x1000:{binf}",
               "--load", f"main:0x2200:{tplf}",
               "--load", f"main:0x2240:{bmapf}",
               "--load", f"main:0x{syms['CHAN']:04X}:{chanf}",
               "--load", f"main:0x{syms['TPL_BLKN']:04X}:{blknf}",
               "--pc", f"0x{syms['_start']:04X}",
               "--halt-pc", f"0x{syms['halt']:04X}",
               "--max-cycles", "40000000",
               "--dump", "main:2100:48",
               "--dump", "main:2046:2"]
        r = subprocess.run(cmd, capture_output=True, text=True)
        out = r.stdout + r.stderr
        m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
        if not m:
            sys.exit(f"{name}/{case}: a2emu65 did not halt:\n{out}")
        cyc = int(m.group(1))
        dumps = re.findall(r"(?m)^.*\$2100.*$", out)
        # a2emu65 dump format: capture hex after the address marker
        hexbytes = []
        for line in out.splitlines():
            if "2100" in line or "$2046" in line:
                hexbytes.append(line)
        results[case] = (cyc, out)
        Path(tplf).unlink(missing_ok=True)
        Path(bmapf).unlink(missing_ok=True)
    return results


def parse_hits(out):
    # dump lines look like:  $2100: XX XX ...  (best effort; fall back raw)
    hits = []
    for line in out.splitlines():
        m = re.search(r"\$2100[: ]\s*([0-9A-Fa-f ]+)", line)
        if m:
            toks = m.group(1).split()
            hits = [int(t, 16) for t in toks if len(t) == 2]
            break
    return hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--reps", type=int, default=200)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    WORK.mkdir(parents=True, exist_ok=True)
    base = run_variant("base", BASE_SCAN, WORK, args.reps)
    cand = run_variant("cand", CAND_SCAN, WORK, args.reps)
    print(f"## SCH_WAKE1 scan: baseline (A2-1052) vs blocked-bitmap walk")
    print(f"   a2emu65, {args.reps} seeded calls per measurement, cycles/call")
    print(f"{'case':<16} {'base':>10} {'cand':>10} {'delta':>16}")
    ok = True
    for case, cells, blk_n, chan in CASES:
        b = base[case][0] / args.reps
        c = cand[case][0] / args.reps
        bh, ch = parse_hits(base[case][1]), parse_hits(cand[case][1])
        match = "hits-ok" if bh == ch else f"HITS DIFFER base={bh} cand={ch}"
        if bh != ch:
            ok = False
        print(f"{case:<16} {b:>10.1f} {c:>10.1f} "
              f"{(c-b)/b*100:>+14.1f}%  {match}")
    if not ok:
        sys.exit("BENCH FAIL: hit lists differ")
    print("BENCH PASS: hit lists identical on all cases")


if __name__ == "__main__":
    main()
