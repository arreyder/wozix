#!/usr/bin/env python3
"""test-direct-nice.py -- A2-1619: process priorities on the real kernel bytes.

Runs the assembled direct kernel's own code under a2emu65 (W65C02 + //e MMU),
not a re-implementation:

  1. SCH_QSET (sched.s) for every nice -20..+19 -> the timeslice it loads into
     K_QUANTUM; checked against QUANTUM_TICKS - (nice >> 2), floor 1, and the
     un-niced default (0 -> the old fixed QUANTUM_TICKS = 4).
  2. b1_nice (LC bank 1 island, $D02A) through SYS_CRED ops 7/8: clamping to
     -20..+19, root may set anything, a user only its own uid's pids and only
     up, pid 0 = the caller, a pid past the table and an unknown op refused.
  3. PRC_CRED_INH (procspawn2.s), the spawn and fork inheritance step: the
     child gets the parent's nice next to its uid/gid.
  4. A round-robin model fed with the measured slices: CPU shares of two
     CPU-bound pids at nice 0/+10 and -10/0, and a +19 pid's forward progress
     against eight nice -20 hogs (no starvation).
  5. A2-775: SCH_TICK (sched2.s) switches at most once per tick. SCH_SWITCH
     is stubbed to count and to load the incoming pid's quantum as the real
     one does; every boundary of the outgoing quantum x wake-pending x
     incoming slice is run.

usage: test-direct-nice.py [--root DIR]   (needs scripts/build-direct-minix-image.sh run)
exit 0 PASS, 1 FAIL, 77 SKIP (no build).
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

QUANTUM_TICKS = 4


def symbols(listing):
    """label -> address for every labelled line of a Merlin32 *_Output.txt."""
    syms = {}
    for line in listing.read_text(errors='replace').splitlines():
        cols = line.split('|')
        if len(cols) < 8:
            continue
        m = re.match(r' ?([A-Za-z_][A-Za-z0-9_]*)\b', cols[7])
        a = re.match(r'\s*00/([0-9A-F]{4})', cols[6])
        if not m or not a or m.group(1) in syms:
            continue
        src = cols[7]
        val = int(a.group(1), 16)
        e = re.match(r' ?\S+\s+equ\s+\$([0-9A-Fa-f]+)', src)
        if e:
            val = int(e.group(1), 16)
        syms[m.group(1)] = val
    return syms


class Run:
    def __init__(self, root):
        k = root / 'build/direct/maux/build'
        self.flat = (k / 'MAUXPLAY.SYSTEM').read_bytes()
        self.island = (root / 'build/direct/obj/bank1.bin').read_bytes()
        self.s = symbols(k / 'MAUXPLAY.SYSTEM_Output.txt')
        self.tmp = Path(tempfile.mkdtemp(prefix='a2-nice-'))

    def emu(self, code, pokes, dumps, lc=False):
        """Run `code` at $0300 (ends at its own `jmp *`) after poking
        {addr: bytes}; return {addr: bytes} for each (addr, len) in dumps."""
        loads = []
        f = self.tmp / 'flat.bin'
        f.write_bytes(self.flat)
        loads += ['--load', 'main:0x2000:%s' % f]
        if lc:
            i = self.tmp / 'island.bin'
            i.write_bytes(self.island)
            loads += ['--load', 'lcb1:0xD000:%s' % i,
                      '--load', 'lcb2:0xD000:%s' % i]
        for n, (addr, data) in enumerate(sorted(pokes.items())):
            p = self.tmp / ('poke%d.bin' % n)
            p.write_bytes(bytes(data))
            loads += ['--load', 'main:0x%04X:%s' % (addr, p)]
        c = self.tmp / 'code.bin'
        c.write_bytes(bytes(code))
        loads += ['--load', 'main:0x0300:%s' % c]
        halt = 0x0300 + len(code) - 3
        cmd = ['a2emu65'] + loads + ['--pc', '0x0300', '--halt-pc', '0x%04X' % halt,
                                     '--max-cycles', '2000000']
        if lc:
            cmd.append('--lc-ram')
        for addr, ln in dumps:
            cmd += ['--dump', 'main:0x%04X:%d' % (addr, ln)]
        out = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
        if out.returncode != 0:
            raise SystemExit('a2emu65 failed: %s\n%s' % (out.returncode, out.stderr[-2000:]))
        return parse_dumps(out.stdout + out.stderr, dumps)


def parse_dumps(text, dumps):
    """a2emu65 --dump prints hex rows; collect bytes by address."""
    mem = {}
    for line in text.splitlines():
        m = re.match(r'\s*(?:main:)?\$?([0-9A-Fa-f]{4})\s*:?\s+((?:[0-9A-Fa-f]{2}\s*)+)', line)
        if not m:
            continue
        base = int(m.group(1), 16)
        for k, b in enumerate(m.group(2).split()):
            mem.setdefault(base + k, int(b, 16))
    res = {}
    for addr, ln in dumps:
        if any(addr + k not in mem for k in range(ln)):
            raise SystemExit('no dump for $%04X+%d in:\n%s' % (addr, ln, text[-1500:]))
        res[addr] = bytes(mem[addr + k] for k in range(ln))
    return res


def lo(a):
    return a & 0xFF


def hi(a):
    return a >> 8


def model_quantum(nice):
    n = nice >> 2                      # Python >> is arithmetic
    return max(1, QUANTUM_TICKS - n)


def test_qset(r, fails):
    s = r.s
    nice1 = s['K_NICE'] + 1
    q = s['K_QUANTUM']
    # ldy #0 / loop: tya; clc; adc #$EC; sta K_NICE+1; phy; lda #1;
    # jsr SCH_QSET; ply; lda K_QUANTUM; sta $0400,y; iny; cpy #40; bne loop;
    # jmp *
    code = [0xA0, 0x00,
            0x98, 0x18, 0x69, 0xEC, 0x8D, lo(nice1), hi(nice1), 0x5A,
            0xA9, 0x01, 0x20, lo(s['SCH_QSET']), hi(s['SCH_QSET']), 0x7A,
            0xAD, lo(q), hi(q), 0x99, 0x00, 0x04, 0xC8, 0xC0, 40, 0xD0]
    code.append((0x0302 - (0x0300 + len(code) + 1)) & 0xFF)
    here = 0x0300 + len(code)
    code += [0x4C, lo(here), hi(here)]
    got = r.emu(code, {}, [(0x0400, 40)])[0x0400]
    table = {}
    for i in range(40):
        nice = i - 20
        table[nice] = got[i]
        if got[i] != model_quantum(nice):
            fails.append('SCH_QSET nice %d -> %d, want %d' % (nice, got[i], model_quantum(nice)))
    if table.get(0) != QUANTUM_TICKS:
        fails.append('nice 0 slice %s != QUANTUM_TICKS' % table.get(0))
    if min(table.values()) < 1:
        fails.append('a zero slice: SCH_TICK dec would wrap')
    print('  SCH_QSET: ' + ' '.join('%d:%d' % (n, table[n]) for n in (-20, -10, -1, 0, 3, 4, 10, 12, 19)))
    return table


def cred_call(r, op, a, b, curpid, uids, nices):
    """Run SYS_CRED op through PRC_CRED's island arm: K_PRC_PARM = {op,a,b},
    lda #op; jsr B1_NICE. Returns (err, result, nice table)."""
    s = r.s
    pokes = {s['PRC_PARM']: [op, a & 0xFF, b & 0xFF],
             s['K_CURPID']: [curpid],
             s['K_UID_LO']: [u & 0xFF for u in uids],
             s['K_UID_HI']: [u >> 8 for u in uids],
             s['K_NICE']: [n & 0xFF for n in nices],
             s['K_RESULT']: [0xAA, 0xAA]}
    # LC bank 1 read+write ($C08B twice; the island's bank), lda #op,
    # jsr B1_NICE, jmp *
    code = [0xAD, 0x8B, 0xC0, 0xAD, 0x8B, 0xC0,
            0xA9, op, 0x20, lo(s['B1_NICE']), hi(s['B1_NICE'])]
    here = 0x0300 + len(code)
    code += [0x4C, lo(here), hi(here)]
    d = r.emu(code, pokes, [(s['K_RESULT'], 2), (s['K_NICE'], 48)], lc=True)
    res = d[s['K_RESULT']]
    tbl = [v - 256 if v > 127 else v for v in d[s['K_NICE']]]
    return res[1], res[0], tbl


def test_cred(r, fails):
    s = r.s
    perm, inval = s['ERR_PERM'], s['ERR_INVAL']
    uids = [0] * 48
    uids[5] = 1000      # apple's shell
    uids[6] = 1000      # apple's job
    uids[7] = 1001      # someone else's
    base = [0] * 48
    base[6] = 5
    cases = [
        # (name, op, a, b, curpid, want_err, want_result, {pid: want_nice})
        ('root sets -25 -> clamp -20', 8, 6, -25, 1, 0, 0, {6: -20}),
        ('root sets 30 -> clamp 19', 8, 6, 30, 1, 0, 0, {6: 19}),
        ('root sets -128 -> clamp -20', 8, 6, -128, 1, 0, 0, {6: -20}),
        ('root sets 127 -> clamp 19', 8, 6, 127, 1, 0, 0, {6: 19}),
        ('root lowers its own nice', 8, 0, -10, 1, 0, 0, {1: -10}),
        ('user raises own pid 6 5->10', 8, 6, 10, 5, 0, 0, {6: 10}),
        ('user keeps own pid 6 at 5', 8, 6, 5, 5, 0, 0, {6: 5}),
        ('user may not lower 5->4', 8, 6, 4, 5, perm, None, {6: 5}),
        ('user may not go negative', 8, 0, -1, 5, perm, None, {5: 0}),
        ('user self (pid 0) 0->19', 8, 0, 19, 5, 0, 0, {5: 19}),
        ('user self clamps 99 -> 19', 8, 0, 99, 5, 0, 0, {5: 19}),
        ('user may not touch uid 1001', 8, 7, 10, 5, perm, None, {7: 0}),
        ('user may not touch root pid 1', 8, 1, 10, 5, perm, None, {1: 0}),
        ('set pid 48 refused', 8, 48, 1, 1, inval, None, {}),
        ('get pid 48 refused', 7, 48, 0, 1, inval, None, {}),
        ('get pid 6 = 5', 7, 6, 0, 1, 0, 5, {}),
        ('get self (pid 0 -> 6) = 5', 7, 0, 0, 6, 0, 5, {}),
        ('op 9 refused', 9, 0, 0, 1, inval, None, {}),
    ]
    for name, op, a, b, cur, werr, wres, wnice in cases:
        err, res, tbl = cred_call(r, op, a, b, cur, uids, base)
        ok = True
        if werr == 0:
            if err != 0:
                ok = False
        elif not (err == 1 and res == werr):
            ok = False
        if wres is not None and res != (wres & 0xFF):
            ok = False
        for pid, want in wnice.items():
            if tbl[pid] != want:
                ok = False
        if werr and tbl != base:
            ok = False                  # a refusal writes nothing
        print('  %-4s %-32s err=%d res=$%02X' % ('ok' if ok else 'FAIL', name, err, res))
        if not ok:
            fails.append('SYS_CRED %s: err=%d res=$%02X nice=%s' % (name, err, res, tbl[:8]))


def test_inherit(r, fails):
    s = r.s
    nices = [0] * 48
    nices[4] = 7 & 0xFF
    nices[9] = -3 & 0xFF            # the reused slot's last occupant
    # lda #4 (parent); ldx #9 (child); jsr PRC_CRED_INH; jmp *
    code = [0xA9, 4, 0xA2, 9, 0x20, lo(s['PRC_CRED_INH']), hi(s['PRC_CRED_INH'])]
    here = 0x0300 + len(code)
    code += [0x4C, lo(here), hi(here)]
    d = r.emu(code, {s['K_NICE']: nices}, [(s['K_NICE'], 48)])[s['K_NICE']]
    print('  PRC_CRED_INH: parent 4 nice %d -> child 9 nice %d (slot held -3)' % (d[4], d[9]))
    if d[9] != 7 or d[4] != 7:
        fails.append('PRC_CRED_INH: child nice %d, want 7' % d[9])


def rr_shares(nices, table, ticks=6000):
    """Round-robin of always-runnable pids, each running its slice."""
    run = [0] * len(nices)
    t = i = 0
    while t < ticks:
        q = table[nices[i]]
        run[i] += q
        t += q
        i = (i + 1) % len(nices)
    return run


def test_model(table, fails):
    a, b = rr_shares([0, 10], table)
    ratio = a / b
    print('  RR nice 0 vs +10: %d/%d ticks, ratio %.2f' % (a, b, ratio))
    if not 1.9 <= ratio <= 2.1:
        fails.append('nice 0/+10 ratio %.2f, want ~2' % ratio)
    a, b = rr_shares([-10, 0], table)
    print('  RR nice -10 vs 0: %d/%d ticks, ratio %.2f' % (a, b, a / b))
    if not a / b >= 1.7:
        fails.append('nice -10/0 ratio %.2f, want >= 1.7' % (a / b))
    run = rr_shares([-20] * 8 + [19], table, ticks=73 * 10)
    # one full pass is 8*9 + 1 = 73 ticks: +19 gets exactly one tick a pass
    print('  RR +19 vs 8x -20: +19 ran %d of %d ticks (one per %d-tick pass)'
          % (run[-1], sum(run), 8 * table[-20] + table[19]))
    if run[-1] < 10:
        fails.append('+19 starved: %d ticks in 10 passes' % run[-1])


def test_tick(r, fails):
    s = r.s
    q, wake = s['K_QUANTUM'], s['K_WAKE_PEND']
    count, incoming = 0x0400, 0x0401
    # SCH_SWITCH: inc count / lda incoming / sta K_QUANTUM / rts
    switch = [0xEE, lo(count), hi(count), 0xAD, lo(incoming), hi(incoming),
              0x8D, lo(q), hi(q), 0x60]
    rts = 0x0402
    code = [0x20, lo(s['SCH_TICK']), hi(s['SCH_TICK'])]
    code += [0x4C, 0x03, 0x03]
    bad = 0
    # 0 = the hosted shim already spent the slice.
    for quantum in (0, 1, 2, 3, 4, 9):
        for pend in (0, 1):
            for slice_in in (1, 2, 4, 9):
                pokes = {q: [quantum], wake: [pend],
                         count: [0, slice_in, 0x60],
                         s['K_NOSWITCH']: [0], s['K_INTR_PEND']: [0],
                         s['K_STOP_PEND']: [0],
                         s['K_TICK_HOOK']: [lo(rts), hi(rts)],
                         s['KSTAT_TCKT']: [0x60],
                         s['SCH_SWITCH']: switch}
                d = r.emu(code, pokes, [(count, 1), (q, 1)])
                got = (d[count][0], d[q][0])
                if pend or quantum <= 1:
                    want = (1, slice_in)     # the incoming pid keeps it all
                else:
                    want = (0, quantum - 1)
                if got != want:
                    bad += 1
                    fails.append('SCH_TICK q=%d wake=%d incoming=%d: (switches, quantum) '
                                 '= %s, want %s' % (quantum, pend, slice_in, got, want))
    print('  SCH_TICK: 48 boundary cases, %d wrong' % bad)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=str(Path(__file__).resolve().parent.parent))
    args = ap.parse_args()
    root = Path(args.root)
    need = [root / 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt',
            root / 'build/direct/obj/bank1.bin']
    if not all(p.exists() for p in need):
        print('test-direct-nice: SKIP (run scripts/build-direct-minix-image.sh)')
        return 77
    r = Run(root)
    for k in ('SCH_QSET', 'K_NICE', 'K_QUANTUM', 'PRC_CRED_INH', 'PRC_PARM',
              'K_CURPID', 'K_UID_LO', 'K_UID_HI', 'K_RESULT', 'B1_NICE',
              'ERR_PERM', 'ERR_INVAL', 'SCH_TICK', 'SCH_SWITCH', 'K_WAKE_PEND',
              'K_NOSWITCH', 'K_INTR_PEND', 'K_STOP_PEND', 'K_TICK_HOOK',
              'KSTAT_TCKT'):
        if k not in r.s:
            print('test-direct-nice: FAIL (no %s in the kernel listing)' % k)
            return 1
    fails = []
    table = test_qset(r, fails)
    test_cred(r, fails)
    test_inherit(r, fails)
    test_model(table, fails)
    test_tick(r, fails)
    for f in fails:
        print('FAIL: ' + f)
    print('test-direct-nice: %s' % ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
