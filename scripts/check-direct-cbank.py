#!/usr/bin/env python3
"""The data pool on a booted HOST card, `cbank` in both configurations.

usage: check-direct-cbank.py SIM SPROM WORKDIR CARD ROOT

Three boots of a copy of CARD with /bin/cbank and /bin/lcbank (its
llvm-mos build spawns the latter for the child check) staged:
  * --banks 8 (no pool): bare `cbank` adapts, prints `pool: 0 banks`, and
    keeps the alloc -> ENOMEM check;
  * the card's default RamWorks (4 MiB): the bare run adapts to the live
    pool (14 banks, 665 KiB on this model) and passes, and so does
    `cbank N` with the N the bare run just reported.

A pre-fix cbank assumed 0 pool banks unless given one: on the live pool it
printed `FAIL stat values` and `FAIL alloc with no pool -> ENOMEM`
(`CBANK FAILED 3 checks`), the real-silicon A2-1254 finding -- and `cbank N`
with the wrong N failed half its exercise. This check fails on that build.
"""
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIM, SPROM, W, CARD, ROOT = sys.argv[1:6]
W = Path(W)
A2M = ROOT + '/build/tools/a2minix'
PROG = ROOT + '/build/bin/maux-llvm/cbank.bin'
fails = []


def check(ok, what, screen=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in screen:
            if line:
                print('      | ' + line)


def screen(out):
    return [m.group(1).rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out)]


W.mkdir(parents=True, exist_ok=True)
subprocess.run(['make', '-s', PROG], cwd=ROOT, check=True, timeout=900, stdout=subprocess.DEVNULL)
card = W / 'cbank.hdv'
shutil.copyfile(CARD, card)
for name in ('cbank', 'lcbank'):
    subprocess.run([A2M, 'rm', card, '/bin/' + name], capture_output=True)   # the card ships cbank
    subprocess.run([A2M, 'put', card, PROG, '/bin/' + name, '--mode', '755', '--gid', '2048'],
                   check=True, capture_output=True)


def boot(name, card_opts, commands):
    """Boot a copy of the staged card; run COMMANDS at the msh prompt."""
    disk = W / (name + '.hdv')
    bootfile = W / (name + '.boot')
    shutil.copyfile(card, disk)
    bootfile.write_bytes(disk.read_bytes()[:512])
    args = [SIM, str(bootfile), SPROM, str(disk), '--mockingboard', *card_opts,
            '--settle', '12000000', '--max', '1500000000']
    wait = 'a2e0$'  # A2-1814: /etc/profile PS1
    for i, command in enumerate(commands, 1):
        args += ['--on', wait, command + '; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    args += ['--until', wait]
    p = subprocess.run(args, capture_output=True, text=True, timeout=1500, check=True)
    return screen(p.stdout)


# ---- no pool: under 49 banks the kernel lends none; cbank adapts down ------
sc = boot('cbank-none', ['--banks', '8'], ('cbank; echo rc=$?',))
check(any(l == 'pool: 0 banks (0 KiB), 0 free' for l in sc),
      'no pool: the geometry line reports 0 banks', sc)
check(any(re.match(r'CBANK OK \d+ checks$', l) for l in sc),
      'no pool: cbank ran to its verdict', sc)
check(not any(l.startswith('FAIL ') for l in sc), 'no pool: no failure line', sc)
check(any('rc=0' in l for l in sc), 'no pool: exit status 0', sc)

# ---- the live pool: the bare run is the authority, and an explicit N agrees
sc = boot('cbank-live', [], ('cbank; echo rc=$?',))
m = next((re.match(r'pool: (\d+) banks \((\d+) KiB\), (\d+) free$', l)
          for l in sc if l.startswith('pool: ')), None)
n = kib = None
check(m is not None, 'live pool: the geometry line', sc)
if m:
    n, kib = int(m.group(1)), int(m.group(2))
    check(n > 0 and m.group(3) == m.group(1),
          'live pool: %d banks, all free before the run' % n, sc)
    check(kib == n * 48640 // 1024,
          'live pool: %d banks is %d KiB (a 48640-byte bank, not 64 KiB)' % (n, n * 48640 // 1024), sc)
check(any(re.match(r'CBANK OK \d+ checks$', l) for l in sc),
      'live pool: bare cbank adapts to it and passes', sc)
check(not any(l.startswith('FAIL ') for l in sc), 'live pool: no failure line', sc)
check(any('rc=0' in l for l in sc), 'live pool: exit status 0', sc)
check(any(re.match(r'32 KiB write \d+ ticks, read \d+ ticks, \d+ syscalls$', l) for l in sc),
      'live pool: it exercised the pool (the throughput line)', sc)

if m:
    sc = boot('cbank-live-arg', [], ('cbank %d; echo rc=$?' % n,))
    check(any(l.startswith('pool: %d banks (%d KiB), ' % (n, kib)) for l in sc),
          'live pool: cbank %d reports the same pool' % n, sc)
    check(any(re.match(r'CBANK OK \d+ checks$', l) for l in sc),
          'live pool: cbank %d passes' % n, sc)
    check(not any(l.startswith('FAIL ') for l in sc),
          'live pool: cbank %d has no failure line' % n, sc)
    check(any('rc=0' in l for l in sc), 'live pool: cbank %d exit status 0' % n, sc)

if fails:
    print('check-direct-cbank: FAIL (%d)' % len(fails))
    sys.exit(1)
print('check-direct-cbank: PASS (no pool; %d-bank live pool, bare and explicit)' % n)
