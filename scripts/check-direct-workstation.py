#!/usr/bin/env python3
"""A2-882: boot the workstation card to msh and use it, in the harness
os/maux/a2boot/test/sim.c with the card of os/maux/direct/test/sp.S.

usage: check-direct-workstation.py SIM CARDROM WORKDIR IMAGE ROOT
"""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
STACK_FLOOR = 0x80
PROMPT = 'msh$'
fails = []

# the shell features a code-generation change could break, in one script
SELFTEST = r'''x=5; echo "arith $((x * 7))"
s=; for i in a b c; do s="$s$i"; done; echo "for $s"
f() { echo "function $1"; }; f z
case hello in he*) echo "case ok" ;; *) echo "case no" ;; esac
v=$(echo sub-$((2 + 3))); echo "$v"
echo one two three >/tmp/w; read a b </tmp/w; echo "read [$a] [$b]"
test -f /etc/passwd && [ -d /root ] && echo "test ok"
echo MixedCase >/tmp/Mixed.File; cat /tmp/Mix*
echo needle | grep -c needle
cat <<END
here $x
END
g() { shift; echo "args $# $1"; }; g p q r
while [ $x -gt 3 ]; do x=$((x - 1)); done; echo "while $x"
printf '%s-%d\n' q 9
cd; pwd
true && false || echo "or ok"
'''
EXPECT = ['arith 35', 'for abc', 'function z', 'case ok', 'sub-5',
          'read [one] [two three]', 'test ok', 'MixedCase', '1', 'here 5',
          'args 2 q', 'while 3', 'q-9', '/root/', 'or ok']


def run(img, *args):
    boot = os.path.join(W, 'ws.boot')
    with open(img, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    r = subprocess.run([SIM, boot, ROM, img, '--mockingboard', '--settle',
                        '12000000', '--max', '1500000000', *args],
                       capture_output=True, timeout=1500)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    return st, re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)


def steps(*lines):
    """Type each line once the one before it has printed its marker."""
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


def sane(st, sc, what):
    check(int(st['minsp'], 16) >= STACK_FLOOR and st['rebooted'] == '0',
          '%s: kernel stack stayed above $0180 (lowest $01%s)'
          % (what, st['minsp']), sc)


print('boot')
st, sc = run(IMAGE, '--until', PROMPT)
check(all(l in sc for l in (
    '[ OK ] Mounted / (minix v2, read-write)', '[ OK ] Starting /bin/msh',
    '[ OK ] Cleared /tmp and /var/run', '[ OK ] Services (/etc/rc.conf)')),
    'status lines from the kernel and /etc/rc', sc)
check('maux on Minix v2, booted directly: no ProDOS.' in sc, '/etc/motd', sc)
check(PROMPT in [l.strip() for l in sc], 'the msh prompt', sc)
check(not any('[FAIL]' in l for l in sc), 'nothing failed', sc)
sane(st, sc, 'boot')

print('motherboard and SmartPort')
st, sc = run(IMAGE, *steps('lsblk', 'lsslot -v'))
units = [line.split() for line in sc if line.startswith('/dev/s')]
check(units == ['/dev/s7d1 Minix v2 (no label) 16 MiB 32768 blocks (512 B)'.split()],
      'only the populated drive, with the workstation volume size', sc)
check(any('IIe enhanced ($FBB3=06 $FBC0=E0)' in line for line in sc),
      'motherboard ROM identification under maux', sc)
sane(st, sc, 'lsblk and lsslot')
play = os.path.join(ROOT, 'third_party/src/maux-patched/build/play.po')
st, sc = run(IMAGE, '--unit2', play, *steps('lsblk', 'head -1 /etc/passwd'))
check([line.split() for line in sc if line.startswith('/dev/s')] ==
      units + ['/dev/s7d2 ProDOS MAUX 4 MiB 8192 blocks (512 B)'.split()],
      'unit 2 reads its own ProDOS header', sc)
check(any(line.startswith('# Sample /etc/passwd') for line in sc),
      'still reading files from the Minix root', sc)
sane(st, sc, 'two drives')
short = os.path.join(W, 'short.po')
with open(play, 'rb') as source, open(short, 'wb') as target:
    target.write(source.read(512))
st, sc = run(IMAGE, '--unit2', short, *steps('lsblk'))
check(any(line.startswith('/dev/s7d2') and 'Input/output error' in line for line in sc),
      'a failed block read survives the LC bank switch', sc)

print('TAB completion')
st, sc = run(IMAGE, *steps('head -1 /etc/pass\\t', 'ls /var/l\\t'))
check(any(l.startswith('# Sample /etc/passwd') for l in sc),
      'a path: /etc/pass<TAB>', sc)
check('dmesg' in [l.strip() for l in sc], 'a directory: /var/l<TAB>', sc)
st, sc = run(IMAGE, *steps('echo x >/tmp/Case.Name', 'cat /tmp/Ca\\t',
                           'basen\\t /usr/log'))
check('x' in sc and any('cat /tmp/Case.Name' in l for l in sc),
      'case is kept: /tmp/Ca<TAB>', sc)
check('log' in sc, 'a command name: basen<TAB>', sc)

print('shell features')
disk = os.path.join(W, 'self.hdv')
shutil.copyfile(IMAGE, disk)
script = os.path.join(W, 'selftest.msh')
open(script, 'w').write(SELFTEST)
subprocess.run([A2M, 'put', disk, script, '/root/selftest.msh', '--mode',
                '0644'], check=True, capture_output=True)
saved = os.path.join(W, 'after.hdv')
st, sc = run(disk, '--save', saved, *steps('msh /root/selftest.msh'))
missing = [e for e in EXPECT if e not in sc]
check(not missing, 'variables, loops, functions, substitution, redirects, '
      'here-doc, glob (missing: %s)' % missing, sc)
sane(st, sc, 'shell features')
check(subprocess.run([A2M, 'fsck', saved], capture_output=True).returncode == 0,
      'a2minix fsck after the guest wrote')
if shutil.which('fsck.minix'):
    check(subprocess.run(['fsck.minix', '-f', saved],
                         capture_output=True).returncode == 0,
          'fsck.minix after the guest wrote')

print('classic //e tools')
st, sc = run(IMAGE, *steps('mem 0x300 4; stty', 'who; w'))
check(any(l.startswith('0300: 41 32 42 49') for l in sc),
      'mem reads the boot-info block', sc)
check('ICANON ECHO OPOST' in sc and any('Super Serial Card' in l for l in sc),
      'stty', sc)
check(any('0 users' in l for l in sc), 'who and w', sc)

def free_counts(path):
    """Zero bits 1..max of the inode and zone bitmaps of a Minix v2 volume, as
    fsck counts them: (free inodes, free zones). Superblock at 1024."""
    with open(path, 'rb') as f:
        d = f.read(2048)
        ninodes, imap, zmap, first = (int.from_bytes(d[1024 + o:1024 + o + 2], 'little')
                                      for o in (0, 4, 6, 8))
        zones = int.from_bytes(d[1024 + 20:1024 + 24], 'little')
        f.seek(1024 * 2)
        maps = f.read(1024 * (imap + zmap))
    im, zm = maps[:1024 * imap], maps[1024 * imap:]
    free = lambda m, top: sum(1 for k in range(1, top + 1) if not m[k >> 3] >> (k & 7) & 1)
    return free(im, ninodes), free(zm, zones - first)


print('lab tools on this root')
dfsaved = os.path.join(W, 'df.hdv')
st, sc = run(IMAGE, '--save', dfsaved, *steps('df; ls /bin | wc -w', 'id; dmesg | head -1'))
check(any(re.match(r'/ 16384 \d+ \d+ \d+% /$', l) for l in sc), 'df', sc)
# df counts the bitmaps in assembly (A2-890): the numbers must be the volume's own
ifree, zfree = free_counts(dfsaved)
m = next((re.match(r'/ (\d+) (\d+) (\d+) (\d+)% /$', l) for l in sc
          if re.match(r'/ \d+ \d+ \d+ \d+% /$', l)), None)
check(m and int(m[1]) - int(m[2]) == int(m[3]) == zfree,
      'df: %s used, %s free; the volume has %d free zones and %d free inodes'
      % (m and m[2], m and m[3], zfree, ifree), sc)
# A2-894: 168 lab tools plus halt and reboot, which the image builder adds as
# hard links to shutdown and bye (one inode, two names each), so /bin has 170.
check('170' in [l.strip() for l in sc], '170 programs in /bin (168 tools + halt/reboot links)', sc)
# A2-894: halt and reboot are hard links to shutdown and bye (one inode, two
# names each), which is what makes /bin 170 rather than 168.
rows = {}
for line in subprocess.run([A2M, 'ls', '-l', IMAGE, '/bin'],
                           capture_output=True).stdout.decode('latin-1').splitlines():
    f = line.split()
    if len(f) == 4 and f[3] in ('halt', 'shutdown', 'reboot', 'bye'):
        rows[f[3]] = (f[0], f[1])              # mode, nlink
ino = {}
for name in ('halt', 'shutdown', 'reboot', 'bye'):
    r = subprocess.run([A2M, 'stat', IMAGE, '/bin/' + name], capture_output=True)
    m = re.search(r'inode: (\d+)', r.stdout.decode('latin-1'))
    ino[name] = m.group(1) if m else '?'
check(ino['halt'] == ino['shutdown'] and ino['reboot'] == ino['bye'] and
      ino['halt'] != ino['reboot'] and
      rows.get('halt', ('', ''))[1] == '2' and rows.get('reboot', ('', ''))[1] == '2',
      'halt/reboot are hard links (inode %s = %s, %s = %s; nlinks %s/%s)'
      % (ino['halt'], ino['shutdown'], ino['reboot'], ino['bye'],
         rows.get('halt', ('', '?'))[1], rows.get('reboot', ('', '?'))[1]))
check('uid=0(root) gid=0(root) groups=0(root)' in sc, 'id', sc)
check('maux direct boot: kernel from a2boot, no ProDOS' in sc, 'dmesg', sc)
st, sc = run(IMAGE, *steps('man ls | head -4'))
check(any(l.startswith('LS(1)') for l in sc), 'man', sc)

print('top: keys')
CTRL_C = '\x03'


def lines_of(sc):
    return [l.strip() for l in sc]


def top_keys(keys, what, lead=''):
    """Type keys into top, then a marker command. top must have quit (or
    carried on) for the marker to show, and no key may have leaked to msh.
    (lead: the console takes ESC and the key after it for a Meta pair, so the
    first key after an Esc is dropped, here as at any prompt.)"""
    st, sc = run(IMAGE, '--on', PROMPT, 'top -d 20\\r', '--on', 'COMMAND',
                 keys, '--on', '+12000000', lead + 'echo E""ND1\\r',
                 '--until', 'END1')
    ls = lines_of(sc)
    check('END1' in ls and not any('not found' in l for l in ls),
          'top: ' + what, sc)
    sane(st, sc, 'top: ' + what)


top_keys('q', 'q quits at once (the marker follows 12 s on, top sleeps 20)')
top_keys('Q', 'Q quits')
top_keys('\\e', 'Esc quits', lead='  ')
top_keys(CTRL_C, '^C quits')
top_keys(' p m c q', 'space, p, m, c are read by top, not by msh')
top_keys('\\e[A\\e[Bq', 'arrow keys are ignored, not taken for Esc')

print('^C stops the foreground job and not the shell')


def interrupt(cmd, what, delay=30000000):
    st, sc = run(IMAGE, '--on', PROMPT, cmd + '\\r', '--on', '+%d' % delay,
                 CTRL_C, '--on', '+12000000', 'echo E""ND1\\r',
                 '--until', 'END1')
    ls = lines_of(sc)
    check('END1' in ls and '^C' in ls and 'NOPE' not in ls and
          not any('not found' in l or 'spawn:' in l for l in ls), what, sc)
    sane(st, sc, what)


interrupt('sleep 3000', 'a command')
interrupt('cat', 'a command reading the console')
interrupt('sleep 3000 | cat', 'a pipeline')
interrupt('(sleep 3000; echo NO""PE)', 'a subshell, and what it started')
interrupt('x=$(sleep 3000); echo NO""PE', 'a $( ) it is reading from')
interrupt('while true; do sleep 3000; done; echo NO""PE',
          'a loop (the line is dropped)')
interrupt('msh -c "sleep 3000; echo NO""PE"', 'a script, and what it started')

# A2-888: a ^C typed while the program is still being loaded used to be lost
# (the shell declares its job when the spawn returns; loading from a real card
# takes seconds -- the MAME run of A2-887 typed its ^C 5 s after Return).
# 4,000,000 cycles after Return is inside the load of sleep and top.
interrupt('sleep 3000', 'a ^C while sleep loads', delay=4000000)
interrupt('top -d 20', 'a ^C while top loads', delay=5000000)
interrupt('while true; do sleep 3000; done; echo NO""PE',
          'a ^C while the loop starts sleep', delay=4000000)

print('fork reloads the language card with a seek')
st, sc = run(IMAGE, *steps('echo $(echo sub)'))
# the reload used to read the whole binary up to the card payload as well
check('sub' in sc and int(st['spr']) < 100,
      'echo $(echo sub): %s blocks read (it was 200 before the seek and the '
      'path cache)' % st['spr'], sc)

print('options and shutdown')
st, sc = run(os.path.join(W, 'cols40.hdv'), '--until', PROMPT)
check(st['cols'] == '40', 'cols=40 survives /etc/rc', sc)
st, sc = run(IMAGE, '--reboot', '--settle', '150000000', '--on', PROMPT,
             'echo kept >/root/k; bye\\r', '--on', PROMPT,
             'cat /root/k; echo E""ND1\\r', '--until', 'END1')
check(st['rebooted'] == '1' and 'kept' in sc and
      '[ OK ] Starting /bin/msh' in sc and
      not any('for ProDOS' in l for l in sc),
      'bye boots the card again into msh; the file is still there', sc)

print('check-direct-workstation: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
