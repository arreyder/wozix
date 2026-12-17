#!/usr/bin/env python3
"""A2-1494: CRT auto-blank through the /bin/msh wrapper, in sim.c.

usage: check-crtidle-sim.py sim sp.bin workdir image.hdv repo-root

Three boots of the workstation image in the full-system vrEmu6502
sim (the sim prints one final screen, and the blanker clears it, so
each phase needs its own boot):

  A relay + passthrough (stock 300 s timeout): typing at the login
    shell works through the wrapper and a nested `msh -c` passes
    straight through to the real shell.
  B blank: with CRTBLANK_TIMEOUT=10 staged, idle at the prompt runs
    /bin/crtblank -n -m -c -- its MouseText glyph (@A = $40 $41)
    and HH:MM clock are on the final screen.
  C wake: same staging; a wake key is consumed by the saver (it does
    NOT appear in the next command line), the prompt redraws, and
    typing works again.

--settle is kept at 1M cycles so the +2M wake trigger is not\nheld past the 10 s re-blank (the harness otherwise waits its full\nsettle between triggers).  Relay latency is ~0.3 s per key, so timed
(+N cycles after the previous keys) are sized well past the typing
span plus the staged timeout.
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


def stage(name, timeout):
    disk = W / (name + '.hdv')
    shutil.copyfile(IMAGE, disk)
    if timeout is not None:
        rc = subprocess.run([A2M, 'cat', disk, '/etc/rc.conf'],
                            check=True, capture_output=True).stdout.decode()
        assert 'CRTBLANK_TIMEOUT=300' in rc, 'rc.conf knob missing'
        rc = rc.replace('CRTBLANK_TIMEOUT=300',
                        'CRTBLANK_TIMEOUT=%d' % timeout)
        path = W / (name + '.rc.conf')
        path.write_text(rc)
        subprocess.run([A2M, 'rm', disk, '/etc/rc.conf'], capture_output=True)
        subprocess.run([A2M, 'put', disk, path, '/etc/rc.conf'],
                       check=True, capture_output=True)
    boot = W / (name + '.boot')
    boot.write_bytes(disk.read_bytes()[:512])
    return disk, boot


def boot(name, timeout, triggers, until):
    disk, bootfile = stage(name, timeout)
    saved = W / (name + '.save')
    args = [SIM, bootfile, ROM, disk, '--mockingboard',
            '--settle', '1000000', '--max', '3000000000',
            '--save', saved]
    for text, keys in triggers:
        args += ['--on', text, keys]
    args += ['--until', until]
    p = subprocess.run(args, capture_output=True, text=True, timeout=900,
                       check=True)
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', p.stdout)
    disk.unlink()
    saved.unlink()
    return '\n'.join(screen), screen


def has(text, what, screen):
    assert what in text, (what, screen[-5:])


# A: relay + passthrough, no blanking (300 s default).
text, screen = boot('crtidle-a', None,
                    [('msh$', "echo CRTWRAP-OK; msh -c 'echo CRTPT-OK'; "
                              "echo ENDA\\r")],
                    'ENDA')
has(text, 'CRTWRAP-OK', screen)
has(text, 'CRTPT-OK', screen)

# B: idle blank draws the saver (glyph + clock on the final screen).
text, screen = boot('crtidle-b', 10,
                    [('msh$', 'echo RELAYOK; echo END1\\r'),
                     ('+40000000', '')],
                    '@A')
has(text, '@A', screen)
assert re.search(r'\d\d:\d\d', text), ('no crtblank clock', screen[-5:])

# C: wake key consumed by the saver; prompt redraws; typing resumes.
text, screen = boot('crtidle-c', 10,
                    [('msh$', 'echo RELAYOK; echo END1\\r'),
                     ('+40000000', 'x'),
                     ('+2000000', 'echo CRTIDLE-WAKE-OK; echo END3\\r')],
                    'END3')
has(text, 'CRTIDLE-WAKE-OK', screen)
assert 'xecho' not in text, ('wake key leaked into the line', screen[-5:])

print('check-crtidle-sim: PASS (relay, passthrough, blank frame, '
      'wake redraw, clean line)')
