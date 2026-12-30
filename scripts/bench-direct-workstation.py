#!/usr/bin/env python3
"""A2-885: how long shell commands take on the direct-boot workstation card.

usage: bench-direct-workstation.py SIM CARDROM IMAGE [--profile DIR]

One fresh boot per command in os/maux/a2boot/test/sim.c, so each starts with
cold caches. "cycles" runs from the kernel reading the Return key to the
command's last output; at 1.0205 MHz. The card in the harness is instant, so
disk time is not in it: "blocks" says how many 512-byte blocks moved, and
"est. s" adds BLOCK_CYCLES for each (an assumption, not a measurement).
"""
import concurrent.futures as cf
import os
import re
import subprocess
import sys
import tempfile

HZ = 1020484.0
BLOCK_CYCLES = 12000            # assumed cost of one SmartPort block on a2sd
COMMANDS = [
    ('ls /bin', 'ls /bin'),
    ('df /', 'df /'),
    ('cat /etc/motd', 'cat /etc/motd'),
    ('subshell', 'echo $(echo sub)'),
    ('man ls', 'man ls | head -3'),
    ('msh -c true', 'msh -c true'),
    ('ls -l /etc', 'ls -l /etc'),
    ('again: ls /bin', 'ls /bin; ls /bin'),
]


def one(sim, rom, image, name, command, profile):
    with tempfile.TemporaryDirectory() as t:
        boot = os.path.join(t, 'boot')
        with open(image, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        args = [sim, boot, rom, image, '--mockingboard', '--max',
                '2000000000', '--on', 'a2e0$', command + '; echo E""ND1\\r',
                '--until', 'END1']
        if profile:
            args += ['--profile', os.path.join(
                profile, re.sub(r'\W+', '-', name) + '.prof')]
        out = subprocess.run(args, capture_output=True,
                             timeout=1800).stdout.decode('latin-1')
    st = dict(re.findall(r'(\w+)=(\S+)',
                         re.search(r'(?m)^STATE .*$', out)[0]))
    done = any('END1' in line and 'E""ND1' not in line
               for line in out.split('\n') if line.startswith('SCREEN'))
    return (name, int(st['cycles']) - int(st['consumed']), int(st['spr']),
            int(st['spw']), done)


def main():
    sim, rom, image = sys.argv[1:4]
    profile = sys.argv[5] if sys.argv[4:5] == ['--profile'] else None
    with cf.ThreadPoolExecutor(max(1, min(12, os.cpu_count() - 4))) as pool:
        rows = list(pool.map(
            lambda c: one(sim, rom, image, c[0], c[1], profile), COMMANDS))
    print('%-16s %12s %7s %7s %7s %8s' % ('command', 'cycles', 's', 'reads',
                                          'writes', 'est. s'))
    for name, cycles, reads, writes, done in rows:
        print('%-16s %12d %7.2f %7d %7d %8.2f%s' % (
            name, cycles, cycles / HZ, reads, writes,
            (cycles + (reads + writes) * BLOCK_CYCLES) / HZ,
            '' if done else '  (DID NOT FINISH)'))


if __name__ == '__main__':
    main()
