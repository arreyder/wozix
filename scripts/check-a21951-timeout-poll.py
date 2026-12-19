#!/usr/bin/env python3
"""A2-1951 red-first HOST regression (a2emu65) for the `timeout` nap fix.

usage: check-a21951-timeout-poll.py [--emu PATH] [--merlin32 PATH] [--keep]
       check-a21951-timeout-poll.py --self-test

tests/a21951-poll-loop.s runs the real `timeout` poll/check sequences
against stub syscalls in a2emu65, selected by a byte at $07FF: 0 = the
pre-patch busy loop, 1 = the A2-1951 loop that blocks on SC_SLPUNTIL
between polls.  Every SAMPLE round advances the modeled clock by 1 unit
(the child's CPU during a poll round), every nap by TO_NAPSTEP ticks
(4*32 units).  The child needs 8 s = 480 ticks = 15360 units.

RED FIRST: the same bound -- polls <= TGT/(NAPSTEP*32) + 4 -- is applied
to both runs.  The pre-patch run must VIOLATE it (it issues one poll per
unit: ~15360) and the nap run must satisfy it (~120, i.e. one poll per
nap step); the checker exits 0 only when old-fails AND new-passes, so a
future edit that removes the nap re-fails it.

HOST only: a2emu65 + merlin32, no MAME, no Docker, no card.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ASM = ROOT / 'tests/a21951-poll-loop.s'
MERLIN_DEFAULT = ROOT / 'toolchains/.install/maux-tools/bin/merlin32'
EMU_DEFAULT = Path(os.environ.get(
    'A2EMU65', '~/wozix/tools/a2emu65'))
RESULTS = 0x0900
NAPSTEP = 4
TGT = 8 * 60 * 32            # CHILD_S * TICKS_HZ * 32, as in the .s
BOUND = TGT // (NAPSTEP * 32) + 4


def parse_dump(text):
    """Halt line + the $0900 dump -> (cycles, magic, sel, polls, naps, now)."""
    cyc = re.search(r'HALT=HALT_PC cycles=(\d+)', text)
    dump = re.search(r'main:\$0900:([0-9A-Fa-f ]+)', text)
    if not cyc or not dump:
        raise ValueError('a2emu65 output missing HALT or dump line')
    b = [int(x, 16) for x in dump.group(1).split()]
    if len(b) < 8:
        raise ValueError('dump shorter than 8 bytes')
    return (int(cyc.group(1)), b[0], b[1],
            b[2] | (b[3] << 8), b[4] | (b[5] << 8), b[6] | (b[7] << 8))


def verdict(sel, polls, naps):
    """(ok, why) for one run against the single shared bound."""
    if sel < 0:
        return False, 'selector not written'
    if polls <= BOUND:
        return True, 'polls<=%d' % BOUND
    return False, 'polls>%d (%d)' % (BOUND, polls)


def emu_run(emu, binfile, sel, work):
    selpath = work / ('sel%d.bin' % sel)
    selpath.write_bytes(bytes([sel]))
    out = subprocess.run(
        [str(emu), '--load', 'main:0x07ff:%s' % selpath,
         '--load', 'main:0x0800:%s' % binfile,
         '--pc', '0x0800', '--halt-pc', '0x08f0', '--max-cycles', '4000000',
         '--dump', 'main:0x0900:16'],
        capture_output=True, timeout=300).stdout.decode('latin-1')
    return parse_dump(out)


def self_test():
    # parser: the exact shape a2emu65 prints (little-endian counters)
    cyc, magic, sel, polls, naps, now = parse_dump(
        'HALT=HALT_PC cycles=23986 PC=$08F0 A=$6F\n'
        'main:$0900: A5 01 78 00 77 00 6F 3C 01 6F 3C 00 00 00 00 00\n')
    ok = (cyc == 23986 and magic == 0xA5 and sel == 1
          and polls == 120 and naps == 119 and now == 0x3C6F)
    # verdicts: the nap run passes, the busy run violates the same bound,
    # and a nap-less future edit re-fails
    v = [verdict(1, 120, 119), verdict(0, 15360, 0),
         verdict(1, BOUND + 1, 0), verdict(1, BOUND, 0)]
    ok = ok and v == [(True, 'polls<=124'), (False, 'polls>124 (15360)'),
                      (False, 'polls>124 (125)'), (True, 'polls<=124')]
    print('self-test:', 'PASS' if ok else 'FAIL', '(parse+verdict, bound %d)'
          % BOUND)
    return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--emu', default=str(EMU_DEFAULT))
    ap.add_argument('--merlin32', default=str(MERLIN_DEFAULT))
    ap.add_argument('--keep', action='store_true')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    work = Path(tempfile.mkdtemp(prefix='a21951-poll.'))
    try:
        shutil.copyfile(ASM, work / 'poll.s')
        subprocess.run([a.merlin32, 'poll.s'], cwd=work, check=True,
                       capture_output=True)
        binfile = work / 'a21951-poll-loop.bin'
        if not binfile.exists():
            print('merlin32 did not produce a21951-poll-loop.bin')
            return 2
        rows = []
        for sel, name in ((0, 'old busy poll'), (1, 'new napped poll')):
            cycles, magic, got_sel, polls, naps, now = emu_run(
                a.emu, binfile, sel, work)
            if magic != 0xA5:
                print('%s: BAD MAGIC $%02X' % (name, magic))
                return 2
            ok, why = verdict(got_sel, polls, naps)
            rows.append((name, sel, cycles, polls, naps, now, ok, why))
        print('bound: polls <= %d (TGT %d units; TO_NAPSTEP %d ticks)'
              % (BOUND, TGT, NAPSTEP))
        print('%-18s %3s %10s %7s %5s %8s  %s'
              % ('shape', 'sel', 'cycles', 'polls', 'naps', 'clock', 'verdict'))
        for name, sel, cycles, polls, naps, now, ok, why in rows:
            print('%-18s %3d %10d %7d %5d %8d  %s (%s)'
                  % (name, sel, cycles, polls, naps, now,
                     'PASS' if ok else 'FAIL', why))
        old_ok, new_ok = rows[0][6], rows[1][6]
        red_green = (not old_ok) and new_ok
        print('red-first: old violates=%s, new satisfies=%s -> %s'
              % (not old_ok, new_ok,
                 'PASS (red first, green after)' if red_green
                 else 'FAIL (the nap is gone or the bound moved)'))
        if a.keep:
            print('work kept at', work)
        return 0 if red_green else 1
    finally:
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
