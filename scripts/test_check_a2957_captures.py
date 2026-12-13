#!/usr/bin/env python3
"""Host test for check-a2957-captures.py -- 0 MAME boots.

The A2-957 scorecard runs the A2-917 oracle as a subprocess, so the test
replaces it (A2957_STOCK) with a stub whose exit code and output are chosen,
and builds a synthetic run dir with the tap log and marker file the new
checks read.  Each case asserts the scorecard's exit code and the check
lines it printed.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
CHECK = HERE / 'check-a2957-captures.py'

STUB_PASS = 'print("  ok   stub: the A2-917 oracle")\nraise SystemExit(0)\n'
STUB_FAIL = 'print("  FAIL stub: the A2-917 oracle")\nraise SystemExit(1)\n'


def make_dir(tmp, *, ovrn=0, rds=150, halted=True, mame=True, pcap=True):
    d = Path(tmp) / 'run-a2957-ppp'
    (d / 'snaps').mkdir(parents=True)
    (d / 'snaps' / '00001.txt').write_text('boot\n')
    if mame:
        lines = [f'CMD 09 @{1000 + i} pc=9419' for i in range(3)]
        lines += [f'RD {0x20 + i % 0x40:02X} @{2000 + i} pc=9436' for i in range(rds)]
        lines += [f'OVRN stat=9C @{3000 + i} pc=9419' for i in range(ovrn)]
        (d / 'mame.log').write_text('\n'.join(lines) + '\n')
    if halted:
        (d / 'markers.log').write_text('halted frame=42\n')
    else:
        (d / 'markers.log').write_text('')
    w = Path(tmp)
    (w / 'slipd.log').write_text('connected\n')
    if pcap:
        (w / 'ppp.pcap').write_bytes(b'\0' * 64)
    return d, w


def run_case(name, expect_rc, expect_lines, **kw):
    with tempfile.TemporaryDirectory() as tmp:
        stub = Path(tmp) / 'stub.py'
        stub.write_text(kw.pop('stub', STUB_PASS))
        d, w = make_dir(tmp, **kw)
        env = dict(os.environ, A2957_STOCK=str(stub))
        p = subprocess.run([sys.executable, '-I', str(CHECK), str(d), str(w), 'ppp'],
                           capture_output=True, text=True, env=env)
        out = p.stdout
        bad = [ln for ln in expect_lines if ln not in out]
        if p.returncode != expect_rc or bad:
            print(f'FAIL {name}: rc={p.returncode} want {expect_rc}; missing {bad}')
            print(out)
            return 1
        print(f'ok   {name}: rc={p.returncode}')
        return 0


fails = 0
fails += run_case('clean run passes', 0, ['no 6551 overrun was ever latched', '150 RD taps'])
fails += run_case('one OVRN tap fails', 1, ['1 OVRN taps'], ovrn=1)
fails += run_case('many OVRN taps fail', 1, ['17 OVRN taps'], ovrn=17)
fails += run_case('no RD taps fails', 1, ['no RD taps at all'], rds=0)
fails += run_case('a thin RD count is a note, not a pass', 0, ['only 12 RD taps'], rds=12)
fails += run_case('a missing halt marker fails', 1, ['no "halted frame="'], halted=False)
fails += run_case('a missing tap log fails', 1, ['is missing'], mame=False)
fails += run_case('the oracle failing fails the scorecard', 1,
                  ['the A2-917 oracle'], stub=STUB_FAIL)
fails += run_case('the oracle failing is named even when taps are clean', 1,
                  ['A2-917 oracle rc 1'], stub=STUB_FAIL)

print(f'test_check_a2957_captures: {"PASS" if not fails else "FAIL"} '
      f'({9 - fails}/{9} cases)')
sys.exit(1 if fails else 0)
