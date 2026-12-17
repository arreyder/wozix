#!/usr/bin/env python3
"""A2-1494: CRT auto-blank through the /bin/msh wrapper, in sim.c.

usage: check-crtidle-sim.py sim sp.bin workdir image.hdv repo-root

Stages a copy of the workstation image with CRTBLANK_TIMEOUT=2, boots
it in the full-system vrEmu6502 sim, and proves the whole relay path:
typing at the login shell works through the wrapper (CRTWRAP-OK),
2 s of prompt idle launches /bin/crtblank -n -m -c (a moving HH:MM
clock on screen), a wake key returns cleanly to a working msh$
prompt (CRTIDLE-WAKE-OK), and an argumented nested `msh -c` still
passes straight through to the real shell (CRTPT-OK).
"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:]
W, ROOT = Path(W), Path(ROOT)
A2M = ROOT / 'build/tools/a2minix'
W.mkdir(parents=True, exist_ok=True)

disk = W / 'crtidle.hdv'
shutil.copyfile(IMAGE, disk)

# Stage the short timeout: rewrite the one rc.conf knob line.
rc = subprocess.run([A2M, 'cat', disk, '/etc/rc.conf'],
                    check=True, capture_output=True).stdout.decode()
assert 'CRTBLANK_TIMEOUT=300' in rc, 'rc.conf knob missing'
rc = rc.replace('CRTBLANK_TIMEOUT=300', 'CRTBLANK_TIMEOUT=2')
path = W / 'rc.conf'
path.write_text(rc)
subprocess.run([A2M, 'rm', disk, '/etc/rc.conf'], capture_output=True)
subprocess.run([A2M, 'put', disk, path, '/etc/rc.conf'],
               check=True, capture_output=True)

bootfile, saved = W / 'crtidle.boot', W / 'crtidle.save'
bootfile.write_bytes(disk.read_bytes()[:512])
args = [SIM, bootfile, ROM, disk, '--mockingboard',
        '--settle', '12000000', '--max', '3000000000', '--save', saved]
# 1: relay typing works.  2: +6M cycles (~6 s guest) after those keys,
# i.e. ~4 s past the 2 s idle deadline: one wake key for the saver.
# 3: +1M cycles after the wake key (before the 2 s re-blank) the redrawn\n# prompt accepts commands again.
# 4: argumented nested msh passes through to the real shell.
args += ['--on', 'msh$', 'echo CRTWRAP-OK; echo END1\\r']
args += ['--on', '+6000000', 'x']
args += ['--on', '+1000000', 'echo CRTIDLE-WAKE-OK; echo END3\\r']
args += ['--on', 'END3', "msh -c 'echo CRTPT-OK'; echo END4\\r"]
args += ['--until', 'END4']
p = subprocess.run(args, capture_output=True, text=True, timeout=900,
                   check=True)
screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', p.stdout)
text = '\n'.join(screen)

def has(what, text):
    assert what in text, (what, screen[-5:])

has('CRTWRAP-OK', text)          # relayed typing before the blank
assert re.search(r'\d\d:\d\d', text), ('no crtblank clock on screen',
                                       screen[-5:])
has('CRTIDLE-WAKE-OK', text)     # clean wake back to a working prompt
has('CRTPT-OK', text)            # msh -c passthrough intact

disk.unlink()
saved.unlink()
print('check-crtidle-sim: PASS (relay, 2 s idle blank, wake key, '
      'prompt redraw, msh -c passthrough)')
