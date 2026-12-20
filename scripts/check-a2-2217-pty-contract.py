#!/usr/bin/env python3
"""A2-2217: deterministic PTY / SYS_POLL / poll() contract matrix (HOST/sim).

usage: check-a2-2217-pty-contract.py SIM SPROM WORKDIR CARD ROOT

Builds apps/maux/ptycontract.c, injects /bin/ptycontract into a copy of CARD,
boots the direct workstation card in the vrEmu6502 full-system sim (no chip
needed), and fails unless the guest self-check prints PTYCONTRACT N/N PASS
with N>0 and no FAIL line.  SKIP is not PASS: a missing toolchain, sim,
card or marker is a failure.
"""
import os
import re
import shutil
import subprocess
import sys

if len(sys.argv) != 6:
    sys.exit('usage: check-a2-2217-pty-contract.py SIM SPROM WORKDIR CARD ROOT')
SIM, SPROM, W, CARD, ROOT = sys.argv[1:6]
PROG = os.path.join(ROOT, 'build/bin/maux-llvm/ptycontract.bin')
A2M = os.path.join(ROOT, 'build/tools/a2minix')


def fail(msg):
    print('check-a2-2217-pty-contract: FAIL: ' + msg)
    return 1


def screen(out):
    return [m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out)]


def main():
    for name, path in (('sim', SIM), ('sp', SPROM), ('card', CARD),
                       ('a2minix', A2M)):
        if not os.path.exists(path):
            return fail('missing %s: %s' % (name, path))

    os.makedirs(W, exist_ok=True)
    try:
        subprocess.run(['make', '-s', PROG], cwd=ROOT, check=True,
                       timeout=900, stdout=subprocess.DEVNULL)
    except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
        return fail('build ptycontract: %s' % e)
    if not os.path.exists(PROG) or os.path.getsize(PROG) == 0:
        return fail('ptycontract binary not built: ' + PROG)

    card = os.path.join(W, 'ptycontract.hdv')
    boot = os.path.join(W, 'ptycontract.boot')
    shutil.copyfile(CARD, card)
    subprocess.run([A2M, 'put', card, PROG, '/bin/ptycontract',
                    '--mode', '755', '--gid', '2048'], check=True,
                   timeout=120)
    with open(card, 'rb') as f:
        block = f.read(512)
    with open(boot, 'wb') as f:
        f.write(block)

    cmd = [SIM, boot, SPROM, card, '--mockingboard', '--max', '300000000',
           '--on', 'a2e0$', r'service getty stop; ptycontract\r',
           '--on', 'TYPE>', r'abc\r', '--until', 'PTYCONTRACT']
    try:
        r = subprocess.run(cmd, capture_output=True, timeout=300)
    except subprocess.TimeoutExpired:
        return fail('sim timed out before PTYCONTRACT marker')
    out = r.stdout.decode('latin-1')
    lines = screen(out)
    fails = [l for l in lines if l.startswith('FAIL ')]
    done = None
    for l in lines:
        m = re.match(r'^PTYCONTRACT (\d+)/(\d+) (PASS|FAIL) END$', l)
        if m:
            done = m
    for l in fails:
        print('  ' + l)
    if not done:
        tail = '\n'.join('  | ' + l for l in lines[-40:])
        print(tail)
        return fail('no PTYCONTRACT passed/total END marker (sim rc=%d)' % r.returncode)
    passed, total, status = int(done.group(1)), int(done.group(2)), done.group(3)
    print('check-a2-2217-pty-contract: %d/%d %s' % (passed, total, status))
    if total <= 0 or passed != total or status != 'PASS' or fails:
        return fail('contract matrix failed (%d/%d %s, %d FAIL lines)' %
                    (passed, total, status, len(fails)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
