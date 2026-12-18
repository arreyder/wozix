#!/usr/bin/env python3
"""A2-1141: the kernel's transmit path must not stop its own 6551.

The A2-973 `--slip` failure: the first `write()` to /dev/ttya0 after `netd`
set idle mode deadlocked in `SER_TXWAIT` (the run's captured `pc` was $8CD1,
the TDRE loop), a2slipd saw `frames=0`, and the guest never moved again. The
cause was patch 0026 (A2-1123): `SER_TXBYTE` asserted COMMAND $01 (RTS high =
transmitter disabled) before every byte, so TDRE never returned. The old
gates missed it because their SSC model ignores the transmitter control bits.

This gate runs the card's own kernel in that state with `--ssc-txc`, which
models the MAME card: a COMMAND write with the enable bit clear stops the
transmitter and DATA written while stopped never reaches the wire. A boot
probe before any daemon runs, and the idle-mode probe after `netd -t -n 1`,
must both reach the wire and return (FINISH on the screen).
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

PROBE = 'A21141-TXPROBE'
# `--ssc-noirq` is the posture the A2-973 runner boots; the jumper-on run
# proves the fix does not depend on it.
POSTURES = {'jumper-off': ['--ssc-noirq'], 'jumper-on': []}
CASES = {
    'boot': f'echo {PROBE} > /dev/ttya0; echo A21141-TX""DONE',
    'idle': (f'netd -t -n 1 >/dev/null 2>&1; sleep 2; '
             f'echo {PROBE} > /dev/ttya0; echo A21141-TX""DONE'),
}


def run(work, card, tmp, posture, case, steps):
    (tmp / 'rx').write_bytes(b'')                 # a silent peer
    (tmp / 'tx').write_bytes(b'')
    (tmp / 'tap').write_text('')
    cmd = 'service getty stop; ' + steps + r'; echo FI""NISH' + '\r'  # A2-1247: AUTO getty must not hold the SSC
    result = subprocess.run(
        [work / 'sim', tmp / 'boot', work / 'sp.bin', card,
         # A2-1720: 90M + the timezone fold's +8.885M boot (prompt at 78.3M).
         # A2-1848: the prompt now lands at 80.68M and the idle case's FINISH
         # at ~100.135M (TXDONE was on screen, FINISH 135k cycles past the
         # cap), so 100M timed out; 120M leaves ~20M of margin.
         '--mockingboard', '--max', '120000000', '--on', 'a2e0$', cmd,
         '--until', 'FINISH', '--dump', tmp / 'mem',
         '--ssc', tmp / 'tx', '--ssc-wire', tmp / 'rx', '0', '--ssc-txc',
         '--ssc-tap', tmp / 'tap', *POSTURES[posture]],
        capture_output=True, check=True, timeout=600)
    out = result.stdout.decode('latin1')
    wire = (tmp / 'tx').read_bytes()
    taps = [f'CMD {v}' for v in re.findall(r'^CMD ([0-9A-F]{2})', (tmp / 'tap').read_text(), re.M)]
    done = bool(re.search(r'^SCREEN.*FINISH', out, re.M))
    printed = bool(re.search(r'^SCREEN.*A21141-TXDONE', out, re.M))
    # the terminal encodes text in Apple II style: high bit set, CR ends the line
    sent = (PROBE.encode() in wire
            or bytes(b | 0x80 for b in PROBE.encode()) in wire)
    print(f'{case:5s} {posture:10s} probe_on_wire={sent} done={printed} finish={done} '
          f'wire={len(wire)}B cmd01={taps.count("CMD 01")} cmd09={taps.count("CMD 09")}',
          flush=True)
    return sent and done


if __name__ == '__main__':
    work, card, listing = map(Path, sys.argv[1:4])
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        with card.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))
        results = [run(work, card, tmp, posture, case, steps)
                   for case, steps in CASES.items() for posture in POSTURES]
    if not all(results):
        sys.exit('check-direct-ssc-tx-enable: FAIL')
    print('check-direct-ssc-tx-enable: PASS')
