#!/usr/bin/env python3
"""A2-1619: process priorities on the booted workstation card, in the
os/maux/a2boot/test/sim.c harness (vrEmu6502 + the sp.S card; no MAME).

Boots the card to msh and checks, on the guest kernel and the shipped tools:
  * /bin/nice prints the caller's nice, adds to it (default +10), runs the
    command, and the command inherits the value (`nice -n 4 ps` shows NI 4);
  * root may lower a nice (`nice -n -5 nice` = -5);
  * /bin/renice sets (BSD) and adds (-n, clamped to +19) another pid's nice,
    `ps` shows it in the NI column, and an absent pid fails with exit 1;
  * -h/--help exit 0 for both; `top -b -n 1` has the NI column.

usage: check-direct-nice-sim.py SIM CARDROM WORKDIR IMAGE
(scripts/test-direct-workstation.sh shows how SIM and CARDROM are built)
"""
import concurrent.futures
import os
import re
import subprocess
import sys

SIM, ROM, W, IMAGE = sys.argv[1:5]
PROMPT = 'a2e0$'  # A2-1814: /etc/profile PS1
fails = []


def run(tag, *args):
    boot = os.path.join(W, 'nice-%s.boot' % tag)
    img = os.path.join(W, 'nice-%s.hdv' % tag)
    with open(IMAGE, 'rb') as f:
        data = f.read()
    with open(img, 'wb') as g:
        g.write(data)
    with open(boot, 'wb') as g:
        g.write(data[:512])
    r = subprocess.run([SIM, boot, ROM, img, '--mockingboard', '--settle',
                        '12000000', '--max', '1500000000', *args],
                       capture_output=True, timeout=1500)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    return st, [l.rstrip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]


def steps(*lines):
    args, wait = [], PROMPT
    for i, c in enumerate(lines, 1):
        args += ['--on', wait, c + '; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    return args + ['--until', wait]


def check(ok, what, screen=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in screen:
            if line:
                print('      | ' + line)


def after(sc, cmd):
    """the screen lines after the echo of the line that started with cmd"""
    for i, l in enumerate(sc):
        if l.startswith(PROMPT) and cmd in l:
            return sc[i + 1:]
    return []


def first_out(sc, cmd):
    rest = after(sc, cmd)
    return rest[0].strip() if rest else None


RUNS = {
    'nice': ['nice', 'nice -n 10 nice', 'nice -n 10 echo NICEOK', 'nice -n -5 nice',
             'nice -5 nice'],
    'inherit': ['nice -n 4 ps'],
    'renice': ['renice 3 -p 1', 'ps', 'renice -n 30 1', 'renice 0 1'],
    'errors': ['renice 5 47; echo RC$?', 'nice -h; echo H$?', 'renice --help; echo H$?',
               'nice -q x; echo Q$?'],
    'top': ['top -b -n 1'],
}

with concurrent.futures.ThreadPoolExecutor(len(RUNS)) as ex:
    res = {k: ex.submit(run, k, *steps(*v)) for k, v in RUNS.items()}
    res = {k: f.result() for k, f in res.items()}

print('nice')
st, sc = res['nice']
check(first_out(sc, '$nice; echo') == '0' or first_out(sc, 'nice; echo') == '0',
      'nice prints the shell\'s nice: 0', sc)
check(first_out(sc, 'nice -n 10 nice') == '10', 'nice -n 10 nice: 10 (the child inherits)', sc)
check(first_out(sc, 'nice -n 10 echo NICEOK') == 'NICEOK', 'nice -n 10 echo NICEOK runs it', sc)
check(first_out(sc, 'nice -n -5 nice') == '-5', 'root may lower: nice -n -5 nice = -5', sc)
check(first_out(sc, 'nice -5 nice') == '5', 'historical -5 = +5', sc)
check(st.get('rebooted') == '0', 'no reboot', sc)

print('inheritance into ps')
st, sc = res['inherit']
check(' PID S BANK PPID  NI COMMAND' in sc, 'ps header has NI', sc)
check(any(re.match(r' +\d+ R +[0-9A-F]{2} +\d+ +4 ps$', l) for l in sc),
      'nice -n 4 ps: ps\'s own row shows NI 4', sc)
check(any(re.match(r' +1 S +01 +0 +0 \[init\]$', l) for l in sc), 'init NI 0', sc)

print('renice')
st, sc = res['renice']
check('1: old priority 0, new priority 3' in sc, 'renice 3 -p 1', sc)
check(any(re.match(r' +1 S +01 +0 +3 \[init\]$', l) for l in sc), 'ps shows init at NI 3', sc)
check('1: old priority 3, new priority 19' in sc, 'renice -n 30 1 clamps to 19', sc)
check('1: old priority 19, new priority 0' in sc, 'renice 0 1 (root lowers)', sc)

print('errors and help')
st, sc = res['errors']
check(any(l.startswith('renice: 47: ') for l in sc) and 'RC1' in sc,
      'renice of an absent pid: message, exit 1', sc)
check('usage: nice [-n N] [--] command [args...]' in sc and 'H0' in sc,
      'nice -h: usage, exit 0', sc)
check('usage: renice [-n] N [-p] pid...' in sc and sc.count('H0') >= 2,
      'renice --help: usage, exit 0', sc)
check('Q125' in sc, 'nice -q: usage error, exit 125', sc)

print('top')
st, sc = res['top']
hdr = [l for l in sc if l.startswith('PID PPID ST BNK')]
check(bool(hdr) and ' NI ' in hdr[0], 'top -b: header has NI', sc)
check(any(re.match(r' +1 +0 +S +1 +0 ', l) for l in sc), 'top -b: init row NI 0', sc)

for k in RUNS:
    for p in ('nice-%s.boot' % k, 'nice-%s.hdv' % k):
        try:
            os.remove(os.path.join(W, p))
        except OSError:
            pass
print('check-direct-nice-sim: %s' % ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
