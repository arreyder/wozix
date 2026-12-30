#!/usr/bin/env python3
"""A2-1181: real-binary a2emu65 gate for the SCH_WAKE1 blocked bitmap (0029).

Exercises the built MAUXPLAY.SYSTEM (sched2.s SCH_WAKEUP/SCH_SLEEP bitmap
walk) directly in a2emu65 -- not a transcription -- over fixtures loaded
into the real K_WAIT_SHD / K_BLK_BMAP / K_BLK_N / K_WALKING cells:

  * mixed miss-then-hit within one bitmap byte (the A2-1176 X-reload
    regression: pid5 hit, pid6 miss, pid7 hit on one wake),
  * threshold transition: 23 sleepers take the bitmap walk, 24 take the
    retained A2-1052 scan (a missing bitmap bit is still woken there),
  * stale-bit recount clearing (blk_n self-heals; bit stays until sleep),
  * guard-held negative control (K_WALKING=1 -> SCH_WAKEUP is a no-op),
  * bitmap-path negative control (bit cleared -> pid not woken <24),
  * IRQ sweep: a tick-context nested SCH_WAKEUP(same chan) injected at
    swept cycles during the outer walk must not corrupt it (K_WALKING
    guard defers the nested call); final RUNQ/cells are asserted for
    every offset, and at least one offset must land mid-walk.

usage: test-wakeup-bitmap.py [--sweep-step N]
Exits 0 on PASS (or SKIP when the direct kernel is not built yet).
"""
import argparse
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

RES = 0x0600
STRIDE = 36          # per-call snapshot: blk_n, wake_count, tail, head, runq[32]
NCALLS = 4

HARNESS = r"""
        .setcpu "65C02"
        .export halt
        .code
        .export _start
_start:
        stz SNAPOFF
        stz RUNQ_HEAD
        stz RUNQ_TAIL
        stz K_POLLWANT
.if WITH_IRQ
        cli
.endif
.if NCHAN1
        lda #CHAN1
        jsr SCH_WAKEUP
        jsr snap
.endif
.if NCHAN2
        lda #CHAN2
        jsr SCH_WAKEUP
        jsr snap
.endif
.if NCHAN3
        lda #CHAN3
        jsr SCH_WAKEUP
        jsr snap
.endif
.if NCHAN4
        lda #CHAN4
        jsr SCH_WAKEUP
        jsr snap
.endif
.if WITH_IRQ
        sei
.endif
halt:   jmp halt
snap:
        lda $C002
        ldx SNAPOFF
        lda K_BLK_N
        sta RES,x
        lda K_WAKE_COUNT
        sta RES+1,x
        lda RUNQ_TAIL
        sta RES+2,x
        lda RUNQ_HEAD
        sta RES+3,x
        ldy #0
@cp     lda RUNQ,y
        sta RES+4,x
        iny
        cpy #32
        bne @cp
        lda SNAPOFF
        clc
        adc #STRIDE
        sta SNAPOFF
        rts
@cp: = snap
"""
# fix label transform: ca65 scoped labels need @name:
HARNESS = HARNESS.replace("        ldy #0\n@cp     lda", "        ldy #0\n@cp:    lda")
HARNESS = HARNESS.replace("bne @cp", "bne @cp")
HARNESS = HARNESS.replace("@cp: = snap\n", "")

IRQ_HANDLER = r"""
        .setcpu "65C02"
        .export irq
        .code
irq:
        pha
        phx
        phy
        inc IRQCOUNT
        lda K_WALKING
        beq :go
        inc DEFERRED
:go     lda #NESTED_CHAN
        jsr SCH_WAKEUP
        ply
        plx
        pla
        rti
"""
IRQ_HANDLER = IRQ_HANDLER.replace(":go     lda", "@go:    lda").replace("beq :go", "beq @go")


def load_symbols():
    listing = open(LISTING, errors="replace").read()
    names = ["SCH_WAKEUP", "K_WAIT_SHD", "K_BLK_BMAP", "K_BLK_N", "K_WALKING",
             "K_WAKE_COUNT", "K_POLLWANT", "RUNQ", "RUNQ_HEAD", "RUNQ_TAIL",
             "CPILC_SRC", "CPILC_SRC_END", "SLP_TICK", "K_SLP_ARM",
             "K_SLP_DL", "K_VBL_TICKS", "SLP_CHAN"]
    sym = {}
    for n in names:
        m = re.search(r"^\s*" + n + r"\s+=\s+\{?\$([0-9A-F]+)\}?$", listing, re.M)
        if m:
            sym[n] = int(m.group(1), 16)
            continue
        m = re.search(n + r"\s+equ\s+(.+?);", listing)
        if m:
            total = 0
            for tok in re.findall(r"\$([0-9A-Fa-f]+)|(?<![\w$])(\d+)", m.group(1)):
                total += int(tok[0], 16) if tok[0] else int(tok[1])
            sym[n] = total
            continue
        m = re.search(r"00/([0-9A-F]+)[^\n]*\n(?:.*\n){0,3}?[^\n]*" + n + r"\s+ds", listing)
        sys.exit(f"test-wakeup-bitmap: missing symbol {n}")
    return sym


def build_harness(tmp, sym, chans, with_irq, nested_chan=0):
    src = [f"{k} = ${v:04X}" for k, v in sym.items()
           if k not in ("CPILC_SRC", "CPILC_SRC_END")]
    src += [f"RES = ${RES:04X}", "STRIDE = %d" % STRIDE,
            "IRQCOUNT = $0680", "DEFERRED = $0681", "SNAPOFF = $0682",
            f"WITH_IRQ = {1 if with_irq else 0}",
            f"NESTED_CHAN = ${nested_chan:02X}"]
    for i in range(NCALLS):
        if i < len(chans):
            src.append(f"NCHAN{i+1} = 1")
            src.append(f"CHAN{i+1} = ${chans[i]:02X}")
        else:
            src.append(f"NCHAN{i+1} = 0")
    body = (HARNESS + "\n" + IRQ_HANDLER) if with_irq else HARNESS
    open(f"{tmp}/h.s", "w").write("\n".join(src) + "\n" + body)
    open(f"{tmp}/h.cfg", "w").write(
        'MEMORY { M: start=$0300, size=$400, file="%O.code";\n'
        '         IRQ: start=$E100, size=$100, file="%O.irq"; }\n'
        'SEGMENTS { CODE: load=M, type=rw; IRQ: load=IRQ, type=rw; }\n')
    r = subprocess.run([os.path.join(TC, "ca65"), "-o", f"{tmp}/h.o", f"{tmp}/h.s"],
                       capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-wakeup-bitmap: ca65 failed:\n{r.stderr}")
    r = subprocess.run([os.path.join(TC, "ld65"), "-C", f"{tmp}/h.cfg", "-o", f"{tmp}/h.bin",
                        "-Ln", f"{tmp}/h.lbl", f"{tmp}/h.o"], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"test-wakeup-bitmap: ld65 failed:\n{r.stderr}")
    labels = dict((m[2], int(m[1], 16)) for m in
                  re.finditer(r"al ([0-9A-F]+) \.(\w+)", open(f"{tmp}/h.lbl").read()))
    if with_irq:
        open(f"{tmp}/vec", "wb").write(labels["irq"].to_bytes(2, "little"))
    return labels


class Runner:
    def __init__(self, tmp, sym):
        self.tmp = tmp
        self.sym = sym
        kernel = open(KERNEL, "rb").read()
        page1 = kernel[sym["CPILC_SRC"] - 0x2000:sym["CPILC_SRC_END"] - 0x2000]
        open(f"{tmp}/page1", "wb").write(page1)
        self.base = [EMU, "--lc-ram",
                     "--load", f"main:0x2000:{KERNEL}",
                     "--load", f"main:0x1300:{BUILD}/MAUXPLAY_LSEG",
                     "--load", f"lcb2:0xD000:{BUILD}/MAUXPLAY_LSEG2",
                     "--load", f"lcb2:0xD400:{BUILD}/MAUXPLAY_KSEG",
                     "--load", f"lchi:0xE000:{OBJ}/copyin.page",
                     "--load", f"main:0x0500:{tmp}/page1"]

    def run(self, cells, bits, blk_n, walking, chans, with_irq=False,
            nested_chan=0, irq_at=None):
        tmp, sym = self.tmp, self.sym
        labels = build_harness(tmp, sym, chans, with_irq, nested_chan)
        shd = bytearray(48)
        for pid, c in cells.items():
            shd[pid] = c
        bmap = bytearray(6)
        for pid in bits:
            bmap[pid >> 3] |= 1 << (pid & 7)
        for name, data in (("shd", bytes(shd)), ("bmap", bytes(bmap)),
                           ("blkn", bytes([blk_n])), ("walking", bytes([walking]))):
            open(f"{tmp}/{name}", "wb").write(data)
        args = self.base + [
            "--load", f"main:0x0300:{tmp}/h.bin.code",
            "--load", f"main:0x{sym['K_WAIT_SHD']:04X}:{tmp}/shd",
            "--load", f"main:0x{sym['K_BLK_BMAP']:04X}:{tmp}/bmap",
            "--load", f"main:0x{sym['K_BLK_N']:04X}:{tmp}/blkn",
            "--load", f"main:0x{sym['K_WALKING']:04X}:{tmp}/walking",
            "--pc", "0x0300", "--halt-pc", f"0x{labels['halt']:04X}",
            "--max-cycles", "4000000",
            "--dump", f"main:0x{RES:04X}:{STRIDE*NCALLS}",
            "--dump", f"main:0x0680:2",
            "--dump", f"main:0x{sym['K_WAIT_SHD']:04X}:48",
            "--dump", f"main:0x{sym['K_BLK_BMAP']:04X}:6",
            "--dump", f"main:0x{sym['K_BLK_N']:04X}:1",
            "--dump", f"main:0x{sym['K_WALKING']:04X}:1",
            "--dump", f"main:0x{sym['RUNQ']:04X}:49",
            "--dump", f"aux0:0x{sym['RUNQ']:04X}:49"]
        if with_irq:
            args += ["--load", f"lchi:0xE100:{tmp}/h.bin.irq",
                     "--load", f"lchi:0xFFFE:{tmp}/vec"]
        if irq_at is not None:
            args += ["--irq-at", str(irq_at)]
        r = subprocess.run(args, capture_output=True, text=True, timeout=60)
        m = re.search(r"HALT=HALT_PC cycles=(\d+)", r.stdout)
        if not m:
            return None, r.stdout[-600:] + r.stderr[-300:]
        dumps = {}
        for tag, addr, ln in (("res", RES, STRIDE * NCALLS), ("irq", 0x680, 2)):
            mm = re.search(r"(?m)^main:\$%04X:((?: [0-9A-F]{2})+)" % addr, r.stdout)
            dumps[tag] = bytes.fromhex(mm.group(1)) if mm else b""
        for tag, addr, ln in (("shd", sym["K_WAIT_SHD"], 48), ("bmap", sym["K_BLK_BMAP"], 6),
                              ("blk_n", sym["K_BLK_N"], 1), ("walking", sym["K_WALKING"], 1),
                              ("runq_main", sym["RUNQ"], 49)):
            mm = re.search(r"(?m)^main:\$%04X:((?: [0-9A-F]{2})+)" % addr, r.stdout)
            dumps[tag] = bytes.fromhex(mm.group(1)) if mm else b""
        mm = re.search(r"(?m)^aux0:\$%04X:((?: [0-9A-F]{2})+)" % sym["RUNQ"], r.stdout)
        dumps["runq_aux"] = bytes.fromhex(mm.group(1)) if mm else b""
        return dumps, int(m.group(1))


def snaps(dumps, nchans):
    out = []
    res = dumps["res"]
    for i in range(nchans):
        s = res[i * STRIDE:(i + 1) * STRIDE]
        out.append({"blk_n": s[0], "wake_count": s[1], "tail": s[2], "head": s[3]})
    return out


def check_sleep_deadline(runner, sym, check):
    # Load two sleepers and invoke the actual SLP_TICK twice. The first
    # invocation models the timer interrupt inside the guarded walk;
    # the second models the following tick after that walk completes.
    tmp = runner.tmp
    code = bytearray()
    def store(addr, value):
        code.extend((0xA9, value, 0x8D, addr & 255, addr >> 8))
    def call(addr):
        code.extend((0x20, addr & 255, addr >> 8))
    for name, value in (("K_WALKING", 1), ("K_SLP_ARM", 1),
                        ("K_BLK_N", 2), ("K_POLLWANT", 1)):
        store(sym[name], value)
    for pid in (5, 7):
        store(sym["K_WAIT_SHD"] + pid, sym["SLP_CHAN"])
    store(sym["K_BLK_BMAP"], 0xA0)
    for i in range(4):
        store(sym["K_VBL_TICKS"] + i, 60 if i == 0 else 0)
        store(sym["K_SLP_DL"] + i, 60 if i == 0 else 0)
    call(sym["SLP_TICK"])
    arm = sym["K_SLP_ARM"]
    code.extend((0xAD, arm & 255, arm >> 8, 0x8D, 0, 6))
    tail = sym["RUNQ_TAIL"]
    code.extend((0xAD, tail & 255, tail >> 8, 0x8D, 1, 6))
    store(sym["K_WALKING"], 0)
    store(sym["K_VBL_TICKS"], 61)
    # TTY_TICK only calls SLP_TICK if the armed flag remains set.
    code.extend((0xAD, arm & 255, arm >> 8, 0xF0, 3))
    call(sym["SLP_TICK"])
    halt = 0x0300 + len(code)
    code.extend((0x4C, halt & 255, halt >> 8))
    path = f"{tmp}/sleep.bin"
    with open(path, "wb") as f:
        f.write(code)
    args = runner.base + [
        "--load", f"main:0x0300:{path}", "--pc", "0x0300",
        "--halt-pc", hex(halt), "--max-cycles", "100000",
        "--dump", "main:0x0600:2",
        "--dump", f"main:0x{arm:04X}:1",
        "--dump", f"main:0x{sym['K_WAIT_SHD']:04X}:48",
        "--dump", f"main:0x{sym['RUNQ_TAIL']:04X}:1",
    ]
    result = subprocess.run(args, capture_output=True, text=True, timeout=10)
    def dump(addr):
        match = re.search(r"(?m)^main:\$%04X:((?: [0-9A-F]{2})+)" % addr,
                          result.stdout)
        return bytes.fromhex(match.group(1)) if match else b""
    check("HALT=HALT_PC" in result.stdout, "sleep deadline harness halted")
    check(dump(0x600) == b"\x01\x00",
          "deferred deadline remains armed and no process wakes early")
    check(dump(arm) == b"\x00", "next tick disarms the deadline")
    shadow = dump(sym["K_WAIT_SHD"])
    check(len(shadow) == 48 and shadow[5] == shadow[7] == 0,
          "next tick wakes both timed pollers")
    check(dump(sym["RUNQ_TAIL"]) == b"\x02", "both pollers queued")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sweep-step", type=int, default=29)
    args = ap.parse_args()
    if not (os.path.exists(KERNEL) and os.path.exists(LISTING)):
        print("test-wakeup-bitmap: SKIP (direct kernel not built)")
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
        R = Runner(tmp, sym)

        def run_or_none(label, **kw):
            dumps, extra = R.run(**kw)
            if dumps is None:
                check(False, f"{label}: a2emu65 did not halt: {extra}")
                return None, None
            return dumps, snaps(dumps, len(kw["chans"]))

        # 1. mixed miss-then-hit in one byte (A2-1176 resume regression)
        d, s = run_or_none("mixed", cells={5: 0x40, 6: 0x50, 7: 0x40},
                           bits={5, 6, 7}, blk_n=3, walking=0, chans=[0x40, 0x50])
        if d:
            check(s[0]["tail"] == 2 and list(d["runq_main"][:3]) == [5, 7, 6],
                  f"mixed: tail after wake40 {s[0]['tail']}, final runq {list(d['runq_main'][:3])}")
            check(s[0]["wake_count"] == 2, "mixed: wake_count != 2")
            check(s[0]["blk_n"] == 3, f"mixed: blk_n recount {s[0]['blk_n']} != 3 (stale-high invariant)")
            check(d["shd"][5] == 0 and d["shd"][7] == 0,
                  "mixed: cells 5/7 cleared by wake40 (6 cleared later by wake50)")
            check(s[1]["tail"] == 3, f"mixed: tail after wake50 {s[1]['tail']} != 3")

        # 2. bitmap-path negative control: bit7 cleared -> pid7 not woken (<24)
        d, s = run_or_none("neg-bit", cells={5: 0x40, 7: 0x40}, bits={5},
                           blk_n=2, walking=0, chans=[0x40])
        if d:
            check(s[0]["tail"] == 1 and d["runq_main"][0] == 5 and d["shd"][7] == 0x40,
                  f"neg-bit: tail {s[0]['tail']} runq0 {d['runq_main'][0]}, cell7 must remain (bitmap path proof)")

        # 3. guard-held negative control: K_WALKING=1 -> wakeup is a no-op
        d, s = run_or_none("guard-held", cells={5: 0x40}, bits={5}, blk_n=1,
                           walking=1, chans=[0x40])
        if d:
            check(s[0]["tail"] == 0 and s[0]["wake_count"] == 0 and d["shd"][5] == 0x40,
                  "guard-held: SCH_WAKEUP must defer entirely while K_WALKING=1")

        # A2-3225: a timer IRQ arriving during a scheduler bitmap walk
        # must leave the deadline armed, so the next tick wakes all pollers.
        # Both crtblank's frame wait and inetd's socket retry use SLP_CHAN.
        check_sleep_deadline(R, sym, check)

        # 4. threshold 23: bitmap walk wakes all 23 on-chan sleepers
        cells23 = {p: 0x40 for p in range(1, 24)}
        d, s = run_or_none("dense23", cells=cells23, bits=set(cells23), blk_n=23,
                           walking=0, chans=[0x40])
        if d:
            check(s[0]["tail"] == 23 and list(d["runq_main"][:23]) == list(range(1, 24)),
                  f"dense23: tail {s[0]['tail']} runq {list(d['runq_main'][:23])} != 1..23")

        # 5. threshold 24: legacy scan wakes pid24 even with its bit cleared
        cells24 = {p: 0x40 for p in range(1, 25)}
        d, s = run_or_none("dense24", cells=cells24, bits=set(range(1, 24)), blk_n=24,
                           walking=0, chans=[0x40])
        if d:
            check(s[0]["tail"] == 24 and list(d["runq_main"][:24]) == list(range(1, 25)),
                  f"dense24: tail {s[0]['tail']} runq {list(d['runq_main'][:24])} != 1..24 (legacy fallback proof)")

        # 6. stale-bit recount: bit without cell drops out of blk_n
        d, s = run_or_none("stale", cells={9: 0x50}, bits={5, 9}, blk_n=2,
                           walking=0, chans=[0x40, 0x50])
        if d:
            check(s[0]["tail"] == 0 and s[0]["blk_n"] == 1,
                  f"stale: after wake40 tail {s[0]['tail']} blk_n {s[0]['blk_n']} != 0/1")
            check(s[1]["tail"] == 1 and d["runq_main"][0] == 9,
                  f"stale: wake50 tail {s[1]['tail']} runq0 {d['runq_main'][0]} != 1/[9]")
        d, s = run_or_none("stale-only", cells={}, bits={5}, blk_n=1,
                           walking=0, chans=[0x40])
        if d:
            check(s[0]["blk_n"] == 0 and d["blk_n"] == b"\x00",
                  f"stale-only: blk_n {s[0]['blk_n']} != 0 after recount")

        # 7. IRQ sweep: nested tick-context SCH_WAKEUP(same chan) mid-walk
        deferred_total = 0
        injected = 0
        offsets = list(range(120, 1700, args.sweep_step))
        for off in offsets:
            d, s = run_or_none(f"irq@{off}", cells={5: 0x40, 7: 0x40, 9: 0x50},
                               bits={5, 7, 9}, blk_n=3, walking=0,
                               chans=[0x40, 0x50], with_irq=True,
                               nested_chan=0x40, irq_at=off)
            if not d:
                continue
            irqcount, deferred = d["irq"][0], d["irq"][1]
            injected += irqcount > 0
            deferred_total += deferred
            ok = (s[0]["tail"] == 2 and s[1]["tail"] == 3
                  and list(d["runq_main"][:3]) == [5, 7, 9]
                  and d["shd"][5] == 0 and d["shd"][7] == 0 and d["shd"][9] == 0
                  and d["walking"] == b"\x00")
            check(ok, f"irq@{off}: tails={s[0]['tail']},{s[1]['tail']} "
                      f"runq={list(d['runq_main'][:3])} "
                      f"cells={d['shd'][5]},{d['shd'][7]},{d['shd'][9]} walking={d['walking'].hex()}")
        check(deferred_total >= 1,
              f"irq sweep: no offset landed mid-walk (deferred={deferred_total})")
        print(f"  irq sweep: {len(offsets)} offsets, injected in {injected}, "
              f"deferred-nested in {deferred_total}")

    print(f"test-wakeup-bitmap: {checks - bad}/{checks} checks passed"
          + (" (BAD %d)" % bad if bad else ""))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
