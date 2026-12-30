#!/usr/bin/env python3
"""A2-879: boot the ProDOS-free kernel and type at it, in the harness
os/maux/a2boot/test/sim.c with the card of os/maux/direct/test/sp.S.

usage: check-direct-boot.py SIM CARDROM WORKDIR ROOT
WORKDIR holds direct.hdv, cols40.hdv, single.hdv, quiet.hdv and serial.hdv
(scripts/test-direct-minix.sh builds them).
"""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, ROOT = sys.argv[1:5]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
B59 = os.path.join(ROOT, 'build/direct/obj/b59.bin')
STACK_FLOOR = 0x80              # $0180: the page-1 copy windows are below
fails = []


def run(vol, *args, settle=6000000):
    boot = os.path.join(W, vol + '.boot')
    with open(os.path.join(W, vol), 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    card = [] if '--no-timer' in args else ['--mockingboard']
    args = [a for a in args if a != '--no-timer']
    r = subprocess.run([SIM, boot, ROM, os.path.join(W, vol), *card,
                        '--settle', str(settle), '--max', '700000000', *args],
                       capture_output=True, timeout=900)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)
    return st, screen


def steps(*commands):
    """--on/--until arguments: each line is typed when the one before it has
    printed its marker."""
    args, wait = [], '$'
    for i, c in enumerate(commands, 1):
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


def sane(st, sc, what):
    check(int(st['minsp'], 16) >= STACK_FLOOR and st['rebooted'] == '0',
          '%s: kernel stack stayed above $0180 (lowest $01%s)'
          % (what, st['minsp']), sc)


def has(sc, *lines):
    return all(l in sc for l in lines)


def fsck_ok(img):
    """a2minix fsck. A volume the guest mounted and never synced is dirty (A2-902)
    -- that one finding is the volume's honest state, anything else is not."""
    r = subprocess.run([A2M, 'fsck', img], capture_output=True, text=True)
    out = r.stdout + r.stderr
    return r.returncode == 0 or ('found 1 problem' in out and 's_state=0' in out)


def minix(img, *args):
    r = subprocess.run([A2M, args[0], img, *args[1:]], capture_output=True)
    return r.returncode, r.stdout


text = lambda s: bytes(0x8D if c == '\n' else ord(c) | 0x80 for c in s)

print('boot')
st, sc = run('direct.hdv', *steps('ls /'))
check(has(sc, 'Wozix 1.0 (maux 65C02)',
          '[ OK ] CPU 65C02', '[ OK ] Slots: 7:smartport',
          '[ OK ] Timer: Mockingboard',
          '[ OK ] Mounted / (minix v2, read-write)', '[ OK ] Console: 80 columns',
          '[ OK ] Starting /bin/sh') and
      any(re.match(r'^\[ OK \] SmartPort slot 7 unit 1, 8192 KiB, \d+ inodes, vfs \d+(, tmpfs \d+)?\s*$',
                   l) for l in sc),
      'boot messages from the boot-info block', sc)
check('Wozix: /etc/rc done' in sc, '/etc/rc', sc)
check('bin   boot  dev   etc   mnt   tmp   usr   var' in sc,
      'ls / lists the Minix root', sc)
sane(st, sc, 'boot')

print('files, with __init wiped once the shell is up')
saved = os.path.join(W, 'after.hdv')
bank = os.path.join(W, 'bank-top.bin')
st, sc = run('direct.hdv', '--poison', '0xA800', '0x0C00', '--save', saved,
             '--bank', '63', bank,  # A2-1108: the VFS is the top bank
             *steps('mkdir /tmp/d; cd /tmp/d; echo one > a; cp a b; mv b c',
                    'echo two >> c; cat c; ls; pwd',
                    'cd /; rm /tmp/d/a; chmod 600 /etc/rc'))
check(has(sc, 'one', 'two', 'a  c', '/tmp/d/'),
      'mkdir, redirect, cp, mv, append, ls, pwd', sc)
sane(st, sc, 'files')
img, mem = open(B59, 'rb').read(), open(bank, 'rb').read()
check(mem[0x200:0x200 + len(img)] == img, 'the VFS bank is unchanged')
check(subprocess.run(['fsck.minix', '-f', saved], capture_output=True)
      .returncode == 0 if __import__('shutil').which('fsck.minix') else True,
      'fsck.minix after the guest wrote')
check(fsck_ok(saved), 'a2minix fsck after the guest wrote')
check(open(saved, 'rb').read(1024) == open(os.path.join(W, 'direct.hdv'),
                                          'rb').read(1024),
      'the boot block is untouched')
check(minix(saved, 'cat', '/tmp/d/c')[1] == text('one\ntwo\n'),
      '/tmp/d/c on disk: %r' % minix(saved, 'cat', '/tmp/d/c')[1])
check(minix(saved, 'cat', '/tmp/d/a')[0] != 0, '/tmp/d/a was removed')
check(b'0600' in minix(saved, 'stat', '/etc/rc')[1],
      'chmod 600 reached the inode')

print('A2-3660: resolved[] cache failed-mutation smoke (max-length failed ln red-controlled)')

# Only the max-length failed ln case below is a red negative control on the
# pre-fix base (its 30-char basename overwrites resolved[1].ino before ENOENT);
# the other cache_survives cases are smoke coverage on the fixed build.
def after_marker(sc, marker, want):
    seen = False
    for l in sc:
        s = l.strip()
        if s == marker:
            seen = True
        elif seen and s == want:
            return True
    return False


def cache_survives(what, prep, failure, prep2=None):
    cmds = ([prep] + ([prep2] if prep2 else [])
            + ['cat /tmp/neg/keep', failure, 'cat /tmp/neg/keep'])
    st, sc = run('direct.hdv', *steps(*cmds))
    fail_marker = 'END%d' % (len(cmds) - 1)
    check(after_marker(sc, fail_marker, 'cached-ok'),
          'smoke coverage: %s: previously cached path still resolves' % what, sc)
    sane(st, sc, what)


PREP = 'mkdir /tmp/neg; echo cached-ok > /tmp/neg/keep'
cache_survives('rm nonexistent', PREP, 'rm /tmp/neg/missing')
cache_survives('mkdir existing', PREP, 'mkdir /tmp/neg/keep')
cache_survives('rmdir non-empty', PREP, 'rmdir /tmp/neg/full',
               'mkdir /tmp/neg/full; echo inner > /tmp/neg/full/f')
cache_survives('ln nonexistent', PREP, 'ln /tmp/neg/ghost /tmp/neg/short')
cache_survives('mv nonexistent', PREP, 'mv /tmp/neg/ghost /tmp/neg/short2')
A30 = 'a' * 30
A29, B28, E30, N30 = 'a' * 29, 'b' * 28, 'e' * 30, 'n' * 30
M30 = 'm' * 30
# The 30-char new basename fills rw_pname[0..30] and overwrites resolved[1].ino
# while leaving resolved[1].path intact; without drop_paths() the next cat
# reads the corrupted inode (A2-3660 negative control).
cache_survives('max-length failed ln', PREP,
               'ln /tmp/neg/ghost /tmp/neg/' + A30)
# Max-length successful create and failed link: 128-char full path from the
# 64-char cwd prefix, 30-char component names, exercising both alias buffers.
max_cmds = [
    'mkdir /tmp/' + A29,
    'mkdir /tmp/' + A29 + '/' + B28,
    'cd /tmp/' + A29 + '/' + B28,
    'mkdir dd',
    'mkdir dd/' + E30,
    'echo long-ok > dd/' + E30 + '/' + N30,
    'ln /tmp/neg/ghost dd/' + E30 + '/' + M30,
    'cat dd/' + E30 + '/' + N30,
]
assert all(len(c) <= 110 for c in max_cmds), [len(c) for c in max_cmds]
st, sc = run('direct.hdv', *steps(*max_cmds))
check(after_marker(sc, 'END7', 'long-ok'),
      'max-length 128-char path / 30-char name mutation survives failed ln', sc)
sane(st, sc, 'max-length path/name')

print('A2-3680: shared node/ref_ino cache under interleaved reads')
sdk_lib = os.path.join(ROOT, 'build/sdk/maux/libmaux.a')
if not os.path.exists(sdk_lib):
    subprocess.run(['make', '-s', '-j4', 'maux-sdk'], cwd=ROOT, check=True)
helper = os.path.join(W, 'read_interleave')
subprocess.run([os.path.join(ROOT, 'sdk/maux/bin/mos-maux-clang'), '-Os',
                '-o', helper,
                os.path.join(ROOT, 'os/maux/direct/test/read_interleave.c')],
               check=True)
inter = os.path.join(W, 'interleave.hdv')
shutil.copyfile(os.path.join(W, 'direct.hdv'), inter)
subprocess.run([A2M, 'put', inter, helper, '/bin/read_interleave',
                '--mode', '755', '--gid', '0x0800'], check=True)
st, sc = run('interleave.hdv', *steps('read_interleave'))
check(any(l.strip().startswith('INTERLEAVE_OK') for l in sc) and
      not any('INTERLEAVE_FAIL' in l for l in sc),
      'open-descriptor read across block boundaries with interleaved stat/open/statfs/rename/dir reads', sc)
sane(st, sc, 'interleaved read')

print('calls the ProDOS build had to refuse')
st, sc = run('direct.hdv', *steps('echo $HOME:$PATH; df /',
                                  'ln /etc/passwd /tmp/p; ls /tmp'))
check('/root:/bin' in sc, 'HOME and PATH for the login shell', sc)
check(any(re.match(r'/ +16384 +\d+ +\d+ +\d+% +/$', l) for l in sc),
      'df / (statfs)', sc)
check('p' in [l.strip() for l in sc] and
      not any('cannot link' in l for l in sc), 'ln (hard link)', sc)

print('second boot from that disk')
st, sc = run('after.hdv', *steps('cat /tmp/d/c; ps'))
# A2-1619: ps has an NI column (the shell's nice, 0 by default)
check(has(sc, 'one', 'two', ' PID S BANK PPID  NI COMMAND')
      and any(re.match(r' +3 \S +03 +1 +0 sh', l) for l in sc),
      'the files are still there; ps', sc)
st, sc = run('after.hdv', *steps('head -2 /var/log/dmesg'))
check(sc.count('[ OK ] CPU 65C02') == 2,
      'dmesg: the boot log is in /var/log/dmesg', sc)

print('typing ahead of disk I/O')
st, sc = run('direct.hdv', '--on', '$',
             'cp /etc/passwd /tmp/p\\rcmp /etc/passwd /tmp/p; echo E""Q$?\\r',
             '--until', 'EQ0')
check('EQ0' in sc, 'a line typed during a copy runs intact', sc)
sane(st, sc, 'type-ahead')

print('boot options')
st, sc = run('cols40.hdv', *steps('echo ok'))
check(st['cols'] == '40' and '[ OK ] Console: 40 columns' in sc and 'ok' in sc,
      'cols=40', sc)
st, sc = run('single.hdv', *steps('echo ok'))
check('[ OK ] Starting /bin/sh (single user)' in sc and
      'maux: /etc/rc done' not in sc and
      any(l.startswith('map: kernel $2000') for l in sc) and 'ok' in sc,
      'single verbose: no /etc/rc, the memory map', sc)
st, sc = run('quiet.hdv', *steps('head -1 /var/log/dmesg'))
check(sc.count('Wozix 1.0 (maux 65C02)') == 1 and
      not any(l.startswith('[ OK ] CPU') for l in sc),
      'quiet: no messages, still logged', sc)
out = os.path.join(W, 'serial.out')
st, sc = run('serial.hdv', '--ssc', out, *steps('echo ok'))
sent = open(out, 'rb').read().split(b'\r\n')
check(st['ssc'] == '0B/1E' and
      sent[0] == b'Wozix 1.0 (maux 65C02)' and
      b'[ OK ] Boot log also on serial at 9600 baud' in sent and
      b'[ OK ] Slots: 2:serial 7:smartport' in sent,
      'console=serial baud=9600: boot log on the SSC (%s)' % st['ssc'], sc)

print('no timer')
st, sc = run('timeroff.hdv', '--until', 'keyboard will not be read', '--max', '120000000')
check('[FAIL] Timer: NONE, the keyboard will not be read' in sc,
      'timer=off suppresses a present Mockingboard timer', sc)
st, sc = run('direct.hdv', '--no-timer', '--on', '$', 'echo x\\r',
             '--until', 'NEVER', '--max', '60000000')
check('[FAIL] Timer: NONE, the keyboard will not be read' in sc,
      'without a timer card the boot says so', sc)

print('bye')
# the card ROM runs with interrupts on after a reset: a timer left armed would
# fire into the dead kernel (A2-881), so the second boot has to get all the way
st, sc = run('direct.hdv', '--reboot', '--settle', '150000000', '--on', '$',
             'echo kept >/tmp/k; bye\\r', '--on', '$', 'cat /tmp/k; echo E""ND1\\r',
             '--until', 'END1', '--max', '1200000000')
check(st['rebooted'] == '1' and 'kept' in sc,
      'bye boots the card again, and the file written before is there', sc)

print('check-direct-boot: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
