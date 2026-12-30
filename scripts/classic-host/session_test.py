#!/usr/bin/env python3
"""A2-876: getty and `msh -i` end to end on the host, over a pseudo-terminal
standing in for /dev/ttya0; then stty on the stand-in card.

usage: session_test.py ROOT WORKDIR
"""
import os
import pty
import select
import signal
import subprocess
import sys
import time
import tty

ROOT, WORK = sys.argv[1], sys.argv[2]
HERE = os.path.dirname(os.path.abspath(__file__))
UTMP = os.path.join(WORK, 'utmp')
REGS = os.path.join(WORK, 'regs')
fails = []


def check(ok, what):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)


def cc(out, source, *extra):
    subprocess.run(
        ['gcc', '-std=gnu99', '-O1', '-Wall', '-Wno-unused-function',
         '-I', os.path.join(ROOT, 'apps/maux'), '-I', HERE,
         # A2-1720: who/w are timezone-aware since A2-1637 (tz.h); the
         # fakes in HERE still win, the real SDK header comes after them
         '-idirafter', os.path.join(ROOT, 'sdk/maux/include'),
         '-include', os.path.join(HERE, 'fake_ssc.h'),
         '-DUTMP_PATH0="%s"' % UTMP, '-DUTMP_PATH1="%s.2"' % UTMP,
         *extra, '-o', out, os.path.join(ROOT, source)], check=True)


master, slave = pty.openpty()
tty.setraw(slave)
msh = os.path.join(WORK, 'msh_host')
getty = os.path.join(WORK, 'getty_host')
stty = os.path.join(WORK, 'stty_host')
subprocess.run(['gcc', '-std=gnu99', '-O1', '-DMSH_HOST', '-I',
                os.path.join(ROOT, 'apps/maux'), '-o', msh,
                os.path.join(ROOT, 'apps/maux/msh.c')], check=True,
               stderr=subprocess.DEVNULL)
cc(getty, 'apps/maux/getty.c', '-DTTY_PATH="%s"' % os.ttyname(slave),
   '-DSESS_HOST', '-DSESS_SPINE_EXTRA=1')
cc(stty, 'apps/maux/stty.c')
# A2-1720: the expected who/w times are UTC; a host TZ must not leak in
env = dict(os.environ, TZ='UTC0', A2_SHELL=os.path.join(HERE, 'maux_text.py'),
           A2_MSH_HOST=msh, A2_REGS=REGS, USER='owner')
env.pop('PS1', None)
wire = bytearray()          # everything the terminal has received
mark = 0


def expect(text, timeout=10):
    """Wait for `text` after what was already matched."""
    global mark
    end = time.time() + timeout
    while True:
        at = wire.find(text, mark)
        if at >= 0:
            mark = at + len(text)
            return True
        left = end - time.time()
        if left <= 0 or not select.select([master], [], [], left)[0]:
            print('      waiting for %r, got %r' % (text, bytes(wire[mark:])))
            return False
        wire.extend(os.read(master, 256))


def send(data):
    os.write(master, data)


def records():
    try:
        raw = open(UTMP, 'rb').read()
    except OSError:
        return []
    return [raw[i:i + 32] for i in range(0, len(raw) - 31, 32)
            if raw[i] == 0xA2 and raw[i + 1] == 1]

def pid_bytes_ok(rec, getty_pid, shell_pid):
    # utmp.h stores rec[2]=shell pid and rec[3]=getty pid, each (unsigned char)
    # truncated. Asserting rec[2] != 0 flakes 1-in-256 when pid % 256 == 0.
    if rec[3] != (getty_pid & 0xff):
        return False
    if shell_pid is None:
        return True
    return rec[2] == (shell_pid & 0xff)


def shell_child_pid(getty_pid):
    try:
        kids = open('/proc/%d/task/%d/children' % (getty_pid, getty_pid)).read().split()
    except OSError:
        return None
    return int(kids[0]) if kids else None


def start(*args, **more):
    for p in (UTMP, UTMP + '.2', REGS):
        if os.path.exists(p):
            os.remove(p)
    return subprocess.Popen([getty, *args], env=dict(env, **more),
                            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE)


print('getty: one session')
g = start('-1')
try:
    check(expect(b'Wozix ttya0 -- press Return\r\n'), 'banner')
    check(not records(), 'no utmp record before anyone is there')
    send(b'\r\n')
    check(expect(b'msh$ '), 'a prompt after Return')
    r = records()
    shell_pid = shell_child_pid(g.pid) if len(r) == 1 else None
    recorded = (len(r) == 1 and r[0][4:10] == b'ttya0\0' and
                r[0][14:20] == b'owner\0' and
                pid_bytes_ok(r[0], g.pid, shell_pid))
    if not recorded and r:
        print('      record bytes: %s getty_pid=%s shell_pid=%s' %
              (r[0].hex(), g.pid, shell_pid))
    check(recorded, 'the session is recorded')
    send(b'echo hi\r')
    check(expect(b'echo hi\r\nhi\r\nmsh$ '), 'typed text echoed, output CR LF')
    send(b'x=42\r\n')
    check(expect(b'x=42\r\nmsh$ '), 'CR LF from the terminal is one Enter')
    send(b'echo $x\r')
    check(expect(b'42\r\nmsh$ '), 'shell state lasts between lines')
    send(b'echo abx\x7fc\r')
    check(expect(b'\r\nabc\r\nmsh$ '), 'DEL erases')
    send(b'nosuchcommand\r')
    check(expect(b'not found'), 'errors reach the terminal')
    check(expect(b'msh$ '), 'and the shell carries on')
    send(b'exit\r')
    check(g.wait(10) == 0, 'getty -1 exits with the shell')
finally:
    if g.poll() is None:
        g.kill()
check(not records(), 'the record is removed')
check(max(wire) < 0x80, 'only 7-bit bytes on the line')
check(all(wire[i - 1] == 13 for i in range(1, len(wire)) if wire[i] == 10),
      'no bare LF on the line')
check(open(REGS).read().split() == ['AA', '55', '09', '1E'],
      '9600 8n1, RX IRQ on (kernel mode); data and status untouched')

print('getty: respawn, then a signal during a session')
wire.clear()
mark = 0
g = start('19200', '7e1')
try:
    check(expect(b'press Return\r\n'), 'banner')
    send(b'\r')
    check(expect(b'msh$ '), 'prompt')
    send(b'exit\r')
    check(expect(b'press Return\r\n'), 'banner again after exit')
    check(not records(), 'no record between sessions')
    send(b'\r')
    check(expect(b'msh$ '), 'a second session')
    check(len(records()) == 1, 'recorded again')
    g.send_signal(signal.SIGTERM)
    check(g.wait(10) == 0, 'SIGTERM ends getty')
finally:
    if g.poll() is None:
        g.kill()
check(not records(), 'SIGTERM removes the record')
check(open(REGS).read().split() == ['AA', '55', '69', '3F'], '19200 7e1, RX IRQ on')

print('getty: ^C from the line, and hanging up a session with a job in it')


def session_members(sid):
    """Command lines of the live processes in session sid (getty's pid)."""
    out = subprocess.run(['ps', '-eo', 'pid=,sid=,stat=,args='],
                         capture_output=True, text=True).stdout
    found = []
    for line in out.splitlines():
        f = line.split(None, 3)
        if len(f) == 4 and f[1] == str(sid) and 'Z' not in f[2]:
            found.append(f[3])
    return found


wire.clear()
mark = 0
g = start('9600')
try:
    check(expect(b'press Return\r\n'), 'banner')
    send(b'\r')
    check(expect(b'msh$ '), 'prompt')
    send(b'sleep 31\r')
    time.sleep(0.5)
    check(any(m == 'sleep 31' for m in session_members(g.pid)), 'the job is in getty\'s session')
    send(b'\x03')
    check(expect(b'msh$ ', 10), '^C stops the job and the shell prompts again')
    check(g.poll() is None, 'and getty is still there')
    check(not any(m == 'sleep 31' for m in session_members(g.pid)), 'the job is gone')
    send(b'echo alive\r')
    check(expect(b'alive\r\nmsh$ '), 'the session goes on')
    send(b'sleep 41 &\r')
    check(expect(b'msh$ '), 'a background job')
    time.sleep(0.3)
    check(any(m == 'sleep 41' for m in session_members(g.pid)), 'it is running, in the session')
    g.send_signal(signal.SIGTERM)
    check(g.wait(15) == 0, 'SIGTERM ends getty')
    time.sleep(0.5)
    left = [m for m in session_members(g.pid) if m.startswith('sleep')]
    check(not left, 'the session was hung up: the background job is gone (%s)' % left)
finally:
    if g.poll() is None:
        g.kill()
    try:
        os.killpg(g.pid, signal.SIGKILL)       # what is left of the session, if anything
    except OSError:
        pass

print('getty: a line the network holds')
g = start('-1', A2_HOLDER='42', A2_CTL='1E')
out, err = g.communicate(timeout=10)
check(g.returncode == 1 and b'holds the line' in err, 'refused')
check(open(REGS).read().split() == ['AA', '55', '02', '1E'], 'left alone')

print('getty: RX IRQ on but no holder -- the kernel-mode free line (A2-1252)')
wire.clear()
mark = 0
g = start('-1', A2_CMD='09', A2_CTL='1E')
try:
    check(expect(b'Wozix ttya0 -- press Return\r\n'), 'banner despite $09 command')
    send(b'\r')
    check(expect(b'msh$ '), 'a prompt after Return')
    os.kill(g.pid, signal.SIGTERM)
    check(g.wait(10) == 0, 'SIGTERM ends getty')
finally:
    if g.poll() is None:
        g.kill()
check(open(REGS).read().split() == ['AA', '55', '09', '1E'],
      'command written back with RX IRQ still on, never polled')


def run_stty(*args, **more):
    if os.path.exists(REGS):
        os.remove(REGS)
    p = subprocess.run([stty, *args], env=dict(env, **more),
                       capture_output=True, stdin=subprocess.DEVNULL,
                       timeout=10)
    regs = open(REGS).read().split() if os.path.exists(REGS) else None
    return p.returncode, p.stdout, p.stderr, regs


print('stty')
rc, out, err, regs = run_stty('19200', '7e1')
check(rc == 0 and regs == ['AA', '55', '69', '3F'], 'sets 19200 7e1, RX IRQ on')
rc, out, err, regs = run_stty('-f', '/dev/ttya0', A2_CMD='0B', A2_CTL='1E')
check(rc == 0 and b'slot 2, 9600 baud, 8n1, DTR on\n' in out, 'reports')
rc, out, err, regs = run_stty('300', A2_CMD='09', A2_CTL='1E')
check(rc == 0 and regs == ['AA', '55', '09', '16'],
      'RX IRQ on, no holder: changes the rate (A2-1252)')
rc, out, err, regs = run_stty('300', A2_HOLDER='42', A2_CMD='09', A2_CTL='1E')
check(rc == 1 and regs == ['AA', '55', '09', '1E'], 'refuses a held line')
rc, out, err, regs = run_stty('-F', '300', A2_HOLDER='42', A2_CMD='09', A2_CTL='1E')
check(rc == 0 and regs == ['AA', '55', '09', '16'], '-F changes the rate')
rc, out, err, regs = run_stty('-s', '5', '300')
check(rc == 1 and b'no Super Serial Card' in err and regs is None,
      'will not program a slot without the card')
rc, out, err, regs = run_stty('12345')
check(rc == 2 and regs is None, 'a bad rate touches nothing')

print('who and w')
who = os.path.join(WORK, 'who_host')
w = os.path.join(WORK, 'w_host')
cc(who, 'apps/maux/who.c', os.path.join(ROOT, 'sdk/maux/common/tz.c'))
cc(w, 'apps/maux/w.c', os.path.join(ROOT, 'sdk/maux/common/tz.c'))
ps = os.path.join(WORK, 'ps')
with open(ps, 'w') as f:
    f.write('1 1 0 2 5 init\n2 4 1 3 60 getty 9600\n3 7 4 3 600 msh -i\n'
            '4 8 7 2 1200 make all\n5 9 1 4 0 gone\n')


def record(line, user, pid, login):
    return (bytes([0xA2, 1, pid, 4]) + line.encode().ljust(10, b'\0') +
            user.encode().ljust(12, b'\0') + login.to_bytes(4, 'little') +
            bytes(2))


def run(prog):
    p = subprocess.run([prog], env=dict(env, A2_PS=ps), capture_output=True,
                       timeout=10)
    return p.returncode, p.stdout.decode()


for p in (UTMP, UTMP + '.2'):
    if os.path.exists(p):
        os.remove(p)
rc, out = run(who)
check(rc == 0 and out == '', 'who with no utmp prints nothing')
rc, out = run(w)
check(rc == 0 and out.endswith(' up 2:03, 0 users, idle 93%\n') and
      out.count('\n') == 1, 'w with no utmp: the header alone')
open(UTMP, 'wb').close()
check(run(who) == (0, ''), 'who with an empty utmp')
with open(UTMP, 'wb') as f:
    f.write(record('ttya0', 'owner', 7, 86400 * 20000 + 14 * 3600 + 5 * 60))
    f.write(record('ttyb0', 'ghost', 9, 0))        # pid 9 is a zombie
rc, out = run(who)
check(out == 'USER     TTY    PID LOGIN\nowner    ttya0  7   14:05\n',
      'who: the live session only: %r' % out)
rc, out = run(w)
lines = out.split('\n')
check(lines[0].endswith(' up 2:03, 1 user, idle 93%'), 'w header: %r' % lines[0])
check(lines[1:3] == ['USER     TTY    LOGIN CPU    WHAT',
                     'owner    ttya0  14:05 30     make all'],
      'w: deepest command, CPU of the whole session: %r' % lines[1:3])

print('session_test: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
