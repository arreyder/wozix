#!/usr/bin/env python3
"""A2-1494/A2-1521: CRT auto-blank through the /bin/msh wrapper, in sim.c.

usage: check-crtidle-sim.py sim sp.bin workdir image.hdv repo-root

Boots of the workstation image in the full-system vrEmu6502 sim (the
sim prints one final screen, and the blanker clears it, so each phase
needs its own boot):

  A1 relay external output (stock 300 s timeout): `ls /etc` typed at
    the login shell must print the real listing -- assert the MOTD and
    DOAS.CONF entries, never just the typed-input echo.  This is the
    A2-1516 regression: the wrapper relayed the shell but every external
    child's writes were dropped (kernel PTY slave-inherit refcounts), so
    the typed text echoed and nothing ran.
  A2 relay external redirect: `cat /etc/crt.src > /etc/crt.out` then
    `cat /etc/crt.out` must print CRTSRC-1414 (staged into the card), and
    the SAVED image's /etc/crt.out must contain it -- an external command
    plus a shell redirect, checked on the card, not on the echo.
  A3 passthrough: `msh -c 'ls /etc'` runs the real shell directly and
    must print the listing too.
  B blank: with CRTBLANK_TIMEOUT=10 staged, idle at the prompt runs
    /bin/crtblank -n -m -c -- its MouseText glyph (@A = $40 $41)
    and HH:MM clock are on the final screen.
  C wake: same staging; a wake key is consumed by the saver (it does
    NOT appear in the next command line), the prompt redraws, and
    typing works again.

--max is 500M cycles: enough for the 40M-cycle blank trigger and the
10 s staged timeout, small enough that a broken relay (the A2-1516
symptom: no output, so --until never fires) fails the gate in about a
minute per phase instead of running the 3G default for five.  --settle
is kept at 1M cycles so the +2M wake trigger is not held past the 10 s
re-blank.  Relay latency is ~0.3 s per key, so timed (+N cycles after
the previous keys) are sized well past the typing span.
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

SRC_MARK = 'CRTSRC-1414'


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
    src = W / (name + '.crt.src')
    src.write_text(SRC_MARK + '\n')
    subprocess.run([A2M, 'put', disk, src, '/etc/crt.src'],
                   check=True, capture_output=True)
    boot = W / (name + '.boot')
    boot.write_bytes(disk.read_bytes()[:512])
    return disk, boot


def boot(name, timeout, triggers, until):
    disk, bootfile = stage(name, timeout)
    saved = W / (name + '.save')
    args = [SIM, bootfile, ROM, disk, '--mockingboard',
            '--settle', '1000000', '--max', '500000000',
            '--save', saved]
    for text, keys in triggers:
        args += ['--on', text, keys]
    args += ['--until', until]
    p = subprocess.run(args, capture_output=True, text=True, timeout=300,
                       check=True)
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', p.stdout)
    assert saved.exists(), ('no saved image', name)
    return '\n'.join(screen), screen, saved


def has(text, what, screen):
    assert what in text, (what, screen[-6:])


# A1: the relayed shell's external command output (not the echo).
text, screen, saved = boot('crtidle-a1', None,
                           [('a2e0$', 'ls /etc\\r')],
                           'wozix-release')
has(text, 'motd', screen)
has(text, 'doas.conf', screen)
saved.unlink()

# A2: an external command plus a shell redirect, checked on the card.
text, screen, saved = boot('crtidle-a2', None,
                           [('a2e0$', 'cat /etc/crt.src > /etc/crt.out; '
                                     'cat /etc/crt.out\\r')],
                           SRC_MARK)
has(text, SRC_MARK, screen)
out = subprocess.run([A2M, 'cat', saved, '/etc/crt.out'],
                     check=True, capture_output=True).stdout.decode()
assert SRC_MARK in out, ('/etc/crt.out on the card', out, screen[-6:])
saved.unlink()

# A3: passthrough -- the wrapper execs the real shell with an argument.
text, screen, saved = boot('crtidle-a3', None,
                           [('a2e0$', "msh -c 'ls /etc'\\r")],
                           'wozix-release')
has(text, 'motd', screen)
has(text, 'doas.conf', screen)
saved.unlink()

# B: idle blank draws the saver (glyph + clock on the final screen).
text, screen, saved = boot('crtidle-b', 10,
                           [('a2e0$', 'echo RELAYOK; echo END1\\r'),
                            ('+40000000', '')],
                           '@A')
has(text, '@A', screen)
assert re.search(r'\d\d:\d\d', text), ('no crtblank clock', screen[-5:])
saved.unlink()

# C: wake key consumed by the saver; prompt redraws; typing resumes.
text, screen, saved = boot('crtidle-c', 10,
                           [('a2e0$', 'echo RELAYOK; echo END1\\r'),
                            ('+40000000', 'x'),
                            ('+2000000', 'echo CRTIDLE-WAKE-OK; echo END3\\r')],
                           'END3')
has(text, 'CRTIDLE-WAKE-OK', screen)
assert 'xecho' not in text, ('wake key leaked into the line', screen[-5:])
saved.unlink()

print('check-crtidle-sim: PASS (relay external output, relay redirect '
      'on the card, passthrough, blank frame, wake redraw, clean line)')
