#!/usr/bin/env python3
"""A2-957: read the A2_DEBUG_SSC taps out of one retained MAME log (0 boots).

The taps are the emulator's own witness of the 6551's receive path:

  CMD   every COMMAND-register write.  $09 = DTR + RX IRQ on + RTS low (the
        kernel's SER_CMD_ON: the peer may send), $01 = the same with RTS high
        (SER_CMD_OFF: stop).  SER_HOLD/SER_FREE write exactly those two.
  OVRN  a STATUS read with the overrun bit latched -- a character was lost
        since the last STATUS read.
  RD    a DATA-register read -- one received byte consumed.

What it derives, all from the tap timeline:

  * counts per kind;
  * RD gaps: the guest's receive cadence.  One character time is
    clock/baud*10 = 1.0218e6/9600*10 = 1064 cycles, so a gap above that
    means the register sat unattended while the peer was still sending;
  * for every OVRN, the cycles since the last RD -- how long the register
    was left alone when the loss was noticed;
  * hold pairing: $01 ... $09 windows and their durations;
  * the decisive one: bytes read *inside* a hold that lasted at least four
    character times.  A hold means the kernel asked the peer to stop; if the
    peer honours RTS (MAME's null modem stops at a character boundary), the
    only byte inside the window is the one already in the register when the
    gate went up -- caught by the `jmp SER_SAMPLE` at the end of SER_CMD.
    Bytes arriving later in a long hold would mean RTS is ignored.

usage: a2957-taps.py <run-dir> [--json out.json]
       a2957-taps.py --selftest
"""
import json
import re
import statistics
import sys
from pathlib import Path

TAP = re.compile(r'^(CMD|OVRN|RD) (?:stat=)?([0-9A-F]{2}) @(\d+) pc=([0-9A-F]{4})$')
CHAR_CYCLES = 1064  # 1.0218 MHz / 9600 baud * 10 bits


def taps(run_dir):
    out = []
    for ln in (Path(run_dir) / 'mame.log').read_text(errors='replace').splitlines():
        m = TAP.match(ln)
        if m:
            out.append((int(m.group(3)), m.group(1), m.group(2), m.group(4)))
    out.sort()
    return out


def pct(xs, p):
    return sorted(xs)[min(len(xs) - 1, int(len(xs) * p))] if xs else None


def analyse(run_dir):
    T = taps(run_dir)
    cmds = [t for t in T if t[1] == 'CMD']
    rd = [t for t in T if t[1] == 'RD']
    ov = [t for t in T if t[1] == 'OVRN']
    rt = [t[0] for t in rd]

    gaps = [rt[i + 1] - rt[i] for i in range(len(rt) - 1)]
    # OVRN age: cycles since the last DATA read when the overrun was seen
    import bisect
    ages = []
    for t in ov:
        i = bisect.bisect_left(rt, t[0]) - 1
        if i >= 0:
            ages.append(t[0] - rt[i])

    # Pair $01 ... $09 into holds.  RTS is one line and the last COMMAND
    # write wins, so a hold window starts at the FIRST $01 after a $09 and
    # ends at the next $09 -- a repeated $01 (the gate re-asserting, a TX
    # bracket inside a gate hold) does not move the start.
    holds = []
    start = None
    for t in cmds:
        if t[2] == '01':
            if start is None:
                start = t[0]
        elif t[2] == '09' and start is not None:
            holds.append((start, t[0], t[0] - start))
            start = None
    long_holds = [h for h in holds if h[2] >= 4 * CHAR_CYCLES]
    inside = []
    for (s, e, h) in long_holds:
        for t in rd:
            if s < t[0] < e:
                inside.append((t[0] - s, h))

    d = {
        'run_dir': str(run_dir),
        'taps': {'CMD': len(cmds), 'OVRN': len(ov), 'RD': len(rd)},
        'cmd_writes': {'01_hold': sum(1 for t in cmds if t[2] == '01'),
                       '09_free': sum(1 for t in cmds if t[2] == '09')},
        'rd_gaps': {'n': len(gaps), 'min': min(gaps) if gaps else None,
                    'p10': pct(gaps, .1), 'p50': int(statistics.median(gaps)) if gaps else None,
                    'p90': pct(gaps, .9), 'max': max(gaps) if gaps else None,
                    'within_one_char': sum(1 for g in gaps if g <= CHAR_CYCLES)},
        'ovrn_age_since_last_rd': {'n': len(ages), 'min': min(ages) if ages else None,
                                   'p50': int(statistics.median(ages)) if ages else None,
                                   'p90': pct(ages, .9), 'max': max(ages) if ages else None,
                                   'within_one_char': sum(1 for a in ages if a <= CHAR_CYCLES)},
        'holds': {'n': len(holds), 'p50': int(statistics.median([h[2] for h in holds])) if holds else None,
                  'p90': pct([h[2] for h in holds], .9), 'max': max([h[2] for h in holds]) if holds else None,
                  'shorter_than_one_char': sum(1 for h in holds if h[2] < CHAR_CYCLES)},
        'long_holds': {'n': len(long_holds), 'rd_inside': len(inside),
                       'rd_age_min': min([i[0] for i in inside]) if inside else None,
                       'rd_age_max': max([i[0] for i in inside]) if inside else None,
                       'rd_after_one_char': sum(1 for i in inside if i[0] > CHAR_CYCLES)},
        'rd_pcs': sorted({t[3] for t in rd}), 'ovrn_pcs': sorted({t[3] for t in ov}),
    }
    return d


def selftest():
    """Synthetic tap logs with known answers: the arithmetic must match."""
    import tempfile
    cases = [
        # a clean run: reads one per character time, no overrun
        ('clean', [f'RD {i:02X} @{i * CHAR_CYCLES} pc=9467' for i in range(20)], 0, 20, 19, 0),
        # a stalled run: one read, then a long silence, then an OVRN
        ('stalled', ['RD 00 @1000 pc=9467', 'OVRN stat=9C @50000 pc=942B', 'RD 01 @60000 pc=9467'],
         1, 2, 1, 1),

    ]
    bad = 0
    for name, lines, n_ovrn, n_rd, n_gaps, n_ovrn_far in cases:
        with tempfile.TemporaryDirectory() as tmp:
            Path(tmp, 'mame.log').write_text('\n'.join(lines) + '\n')
            d = analyse(tmp)
            got = (d['taps']['OVRN'], d['taps']['RD'], d['rd_gaps']['n'],
                   sum(1 for a in [d['ovrn_age_since_last_rd']['min']] if a and a > CHAR_CYCLES))
            want = (n_ovrn, n_rd, n_gaps, n_ovrn_far)
            ok = got == want
            print(f'  {"ok  " if ok else "FAIL"} {name}: {got} want {want}')
            bad += 0 if ok else 1
    # holds: $01 at 0, $09 at 10*CHAR -> one hold, no reads inside
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, 'mame.log').write_text(
            f'CMD 01 @0 pc=9400\nRD 40 @34 pc=9467\nCMD 09 @{10 * CHAR_CYCLES} pc=9400\n'
            f'CMD 01 @{20 * CHAR_CYCLES} pc=9400\nRD 41 @{20 * CHAR_CYCLES + 9000} pc=9467\n'
            f'CMD 09 @{30 * CHAR_CYCLES} pc=9400\n')
        d = analyse(tmp)
        got = (d['holds']['n'], d['long_holds']['n'], d['long_holds']['rd_inside'],
               d['long_holds']['rd_after_one_char'])
        want = (2, 2, 2, 1)
        ok = got == want
        print(f'  {"ok  " if ok else "FAIL"} holds: {got} want {want}')
        bad += 0 if ok else 1
    # a repeated $01 does not restart a hold: RTS is high the whole 30 chars
    with tempfile.TemporaryDirectory() as tmp:
        Path(tmp, 'mame.log').write_text(
            f'CMD 01 @0 pc=9400\nCMD 01 @{CHAR_CYCLES} pc=9400\n'
            f'CMD 01 @{2 * CHAR_CYCLES} pc=9400\nCMD 09 @{30 * CHAR_CYCLES} pc=9400\n')
        d = analyse(tmp)
        got = (d['holds']['n'], d['holds']['max'])
        want = (1, 30 * CHAR_CYCLES)
        ok = got == want
        print(f'  {"ok  " if ok else "FAIL"} repeat01: {got} want {want}')
        bad += 0 if ok else 1
    print(f'a2957-taps: {"PASS" if not bad else "FAIL"}')
    return bad


if __name__ == '__main__':
    if '--selftest' in sys.argv:
        sys.exit(1 if selftest() else 0)
    run = sys.argv[1]
    d = analyse(run)
    print(json.dumps(d, indent=2))
    if '--json' in sys.argv:
        Path(sys.argv[sys.argv.index('--json') + 1]).write_text(json.dumps(d, indent=2) + '\n')
