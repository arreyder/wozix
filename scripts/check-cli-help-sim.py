#!/usr/bin/env python3
"""A2-1546: boot every help-covered /bin tool in the full-system sim (HOST).

One fresh boot per tool at the msh prompt (short typed lines are reliable;
long ones get garbled by the sim's key injection):

    TOOL FLAG >/tmp/h 2>&1; echo E $?; rgrep -q . /tmp/h; echo G $?

E = the tool's exit code, G = 0 when the help text is non-empty. Reserved
tools are exercised with --help. netstat also gets one boot whose command
asks `netstat -s` for the W5100 section on a machine with no chip: it must
degrade to the "absent" line, not an error.

usage: scripts/check-cli-help-sim.py SIM ROM IMAGE [--jobs N] [--only NAME]

The tool/flag list comes from scripts/check-cli-help.py --names, so adding a
shipped option tool to that gate adds it here.
"""
import argparse
import concurrent.futures as cf
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def screen_text(out):
    lines = []
    for line in out.split('\n'):
        if line.startswith('SCREEN'):
            text = line.split(' ', 1)[1] if ' ' in line else ''
            lines.append(text.split('|', 1)[1] if '|' in text else text)
    return '\n'.join(lines)


def tool_list():
    out = subprocess.run([sys.executable, '-I', '-B',
                          str(ROOT / 'scripts/check-cli-help.py'), '--names'],
                         capture_output=True, text=True, check=True)
    return [line.split() for line in out.stdout.splitlines() if line.strip()]


def run_boot(sim, rom, image, command, work):
    with tempfile.TemporaryDirectory(dir=work) as t:
        boot = os.path.join(t, 'boot')
        with open(image, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        disk = os.path.join(t, 'card.hdv')
        shutil.copyfile(image, disk)
        args = [sim, boot, rom, disk, '--mockingboard', '--max', '4000000000',
                '--on', 'a2e0$', command + '; echo D""ONE\\r',
                '--until', 'DONE']
        out = subprocess.run(args, capture_output=True,
                             timeout=3600).stdout.decode('latin-1')
    return screen_text(out)


def run_tool(sim, rom, image, name, flag, work):
    """Returns [] on pass, else a list of failures."""
    cmd = '%s %s >/tmp/h 2>&1; echo E $?; rgrep -q . /tmp/h; echo G $?' % (
        name, flag)
    screen = run_boot(sim, rom, image, cmd, work)
    e = re.search(r'(?m)^E (\d+)\s*$', screen)
    g = re.search(r'(?m)^G (\d+)\s*$', screen)
    fails = []
    if not e:
        fails.append('%s %s: no exit verdict' % (name, flag))
    elif e.group(1) != '0':
        fails.append('%s %s: exit %s' % (name, flag, e.group(1)))
    if not g:
        fails.append('%s %s: no output verdict' % (name, flag))
    elif g.group(1) != '0':
        fails.append('%s %s: empty help output' % (name, flag))
    return fails


def run_chip(sim, rom, image, work):
    cmd = ('netstat -s >/tmp/n 2>&1; '
           'rgrep -q "no chip found" /tmp/n; echo C $?')
    screen = run_boot(sim, rom, image, cmd, work)
    c = re.search(r'(?m)^C (\d+)\s*$', screen)
    if not c:
        return ['netstat -s: no chip verdict']
    if c.group(1) != '0':
        return ['netstat -s: the no-chip W5100 line is missing']
    return []


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('sim')
    parser.add_argument('rom')
    parser.add_argument('image')
    parser.add_argument('--jobs', type=int, default=6)
    parser.add_argument('--only', action='append', default=[])
    args = parser.parse_args()

    tools = tool_list()
    if args.only:
        tools = [t for t in tools if t[0] in args.only]
        if not tools:
            raise SystemExit('no tools selected')

    work = Path(tempfile.mkdtemp(prefix='a2-1546-sim-'))
    failures = 0
    done = 0
    with cf.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futures = {}
        for name, flag in tools:
            futures[pool.submit(run_tool, args.sim, args.rom, args.image,
                                name, flag, work)] = '%s %s' % (name, flag)
        futures[pool.submit(run_chip, args.sim, args.rom, args.image, work)] = \
            'netstat -s (chip fallback)'
        for future in cf.as_completed(futures):
            label = futures[future]
            fails = future.result()
            done += 1
            if fails:
                failures += len(fails)
                for f in fails:
                    print('FAIL: %s' % f)
            print('[%3d/%3d] %-24s %s' % (done, len(futures), label,
                                           'PASS' if not fails else 'FAIL'))
    shutil.rmtree(work, ignore_errors=True)
    print('check-cli-help-sim: %d boots, %d failures' % (len(futures),
                                                         failures))
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
