#!/usr/bin/env python3
"""A2-882: boot the workstation card to msh and use it, in the harness
os/maux/a2boot/test/sim.c with the card of os/maux/direct/test/sp.S.

usage: check-direct-workstation.py SIM CARDROM WORKDIR IMAGE ROOT [--tmpfs]
"""
import os
import re
import shutil
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
TMPFS = sys.argv[6:] == ["--tmpfs"]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
STACK_FLOOR = 0x80
# A2-1814: /etc/profile sets PS1="a2e0$ " on the console, serial and
# telnet sessions; cards built before it still print msh$.  Either is
# the live prompt.
PROMPT = 'a2e0$'                    # the literal the sim waits for
PROMPTS = ('a2e0$', 'msh$')         # either is the live prompt on glass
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
awk 'BEGIN { p = "cat; exit 7"; print "awk pipe" | p; print "awk close", close(p); print "awk system", system("exit 9") }'
'''
EXPECT = ['arith 35', 'for abc', 'function z', 'case ok', 'sub-5',
          'read [one] [two three]', 'test ok', 'MixedCase', '1', 'here 5',
          'args 2 q', 'while 3', 'q-9', '/root/', 'or ok']


def fsck_ok(img):
    """a2minix fsck. A volume the guest mounted and never synced is dirty (A2-902)
    -- that one finding is the volume's honest state, anything else is not."""
    r = subprocess.run([A2M, 'fsck', img], capture_output=True, text=True)
    out = r.stdout + r.stderr
    return r.returncode == 0 or ('found 1 problem' in out and 's_state=0' in out)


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
check('Wozix on Minix v2, booted directly: no ProDOS.' in sc, '/etc/motd', sc)
check(any(p in [l.strip() for l in sc] for p in PROMPTS),
      'the msh prompt', sc)
check(not any('[FAIL]' in l for l in sc), 'nothing failed', sc)
sane(st, sc, 'boot')

print('mount table (A2-1492)')
st, sc = run(IMAGE, *steps('mount'))
check(any(l.startswith('/dev/s7d1 on / type minix2 (rw)') for l in sc),
      'mount lists the root row without EINVAL', sc)
sane(st, sc, 'mount')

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
check(any(line.startswith('# /etc/passwd -- name:hash') for line in sc),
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
check(any(l.startswith('# /etc/passwd -- name:hash') for l in sc),
      'a path: /etc/pass<TAB>', sc)
check('dmesg' in [l.strip() for l in sc], 'a directory: /var/l<TAB>', sc)
st, sc = run(IMAGE, *steps('echo x >/tmp/Case.Name', 'cat /tmp/Ca\\t',
                           'basen\\t /usr/log'))
check('x' in sc and any('cat /tmp/Case.Name' in l for l in sc),
      'case is kept: /tmp/Ca<TAB>', sc)
check('log' in sc, 'a command name: basen<TAB>', sc)

def capture_cmd(path, destination):
    """Copy an ephemeral artifact from the guest before taking its disk snapshot."""
    return f'cp {path} {destination}'


def captured_path(image, path, destination):
    if TMPFS:
        missing = subprocess.run([A2M, 'stat', image, path], capture_output=True, text=True)
        check(missing.returncode != 0 and 'not found' in missing.stderr.lower(),
              f'{path} is absent from the saved Minix image', missing.stderr.splitlines())
    return destination


print('shell features')
print('DOS 3.3 image reader')
dosdisk = os.path.join(W, 'dos-test.hdv')
shutil.copyfile(IMAGE, dosdisk)
dosimage = os.path.join(W, 'fixture.do')
raw = bytearray(35 * 16 * 256)
v = 17 * 16 * 256
raw[v+1:v+3] = bytes([17, 15])
raw[v+0x34:v+0x38] = bytes([35, 16, 0, 1])
c = v + 15 * 256
e = c + 11
raw[e:e+3] = bytes([18, 0, 4])
raw[e+3:e+33] = b'HELLO'.ljust(30, b' ')
raw[e+33] = 2
t = 18 * 16 * 256
raw[t+12:t+14] = bytes([18, 1])
raw[t+256:t+263] = b'\x00\x20\x03\x00ABC'
with open(dosimage, 'wb') as f:
    f.write(raw)
subprocess.run([A2M, 'put', dosdisk, dosimage, '/root/fixture.do', '--mode',
                '0644'], check=True, capture_output=True)
dossaved = os.path.join(W, 'dos-saved.hdv')
st, sc = run(dosdisk, '--save', dossaved, *steps(
    'dos33cp -l /root/fixture.do',
    'dos33cp -x /root/fixture.do HELLO /tmp/dosfile',
    capture_cmd('/tmp/dosfile', '/root/dos-capture')))
check(any('HELLO' in line for line in sc), 'DOS catalog listing', sc)
out = subprocess.run([A2M, 'cat', dossaved,
                      captured_path(dossaved, '/tmp/dosfile', '/root/dos-capture')],
                     capture_output=True)
check(out.returncode == 0 and out.stdout == b'ABC', 'DOS binary payload extraction', sc)
sane(st, sc, 'DOS image reader')
rawsaved = os.path.join(W, 'dos-raw-saved.hdv')
st, sc = run(dosdisk, '--unit2', dosimage, '--save', rawsaved, *steps(
    'dos33cp -l /dev/s7d2',
    'dos33cp -x /dev/s7d2 HELLO /tmp/rawfile',
    capture_cmd('/tmp/rawfile', '/root/raw-capture')))
check(any('HELLO' in line for line in sc), 'DOS raw block catalog listing', sc)
out = subprocess.run([A2M, 'cat', rawsaved,
                      captured_path(rawsaved, '/tmp/rawfile', '/root/raw-capture')],
                     capture_output=True)
check(out.returncode == 0 and out.stdout == b'ABC', 'DOS raw block extraction', sc)
sane(st, sc, 'DOS raw block reader')

disk = os.path.join(W, 'self.hdv')
shutil.copyfile(IMAGE, disk)
script = os.path.join(W, 'selftest.msh')
open(script, 'w').write(SELFTEST)
subprocess.run([A2M, 'put', disk, script, '/root/selftest.msh', '--mode',
                '0644'], check=True, capture_output=True)
saved = os.path.join(W, 'after.hdv')
st, sc = run(disk, '--save', saved, *steps('msh /root/selftest.msh'))
missing = [e for e in EXPECT if e not in sc]
if TMPFS:
    for scratch in ('/tmp/w', '/tmp/Mixed.File'):
        captured_path(saved, scratch, '')
check(not missing, 'variables, loops, functions, substitution, redirects, '
      'here-doc, glob (missing: %s)' % missing, sc)
check({'awk pipe', 'awk close 1792', 'awk system 9'}.issubset(line.strip() for line in sc),
      'awk passes data through the child pipe and reports close/system status', sc)
sane(st, sc, 'shell features')
check(fsck_ok(saved), 'a2minix fsck after the guest wrote')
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
# A2-1616: the local-console wrapper records its session, so who lists the
# console (root on tty1) and w counts it before anyone logs in.
check(any(l.startswith('root') and 'tty1' in l for l in sc) and
      any('1 user' in l for l in sc), 'who and w', sc)

print('ed: guest line editor')
eddisk = os.path.join(W, 'ed.hdv')
shutil.copyfile(IMAGE, eddisk)
edsaved = os.path.join(W, 'ed-after.hdv')
edscript = os.path.join(W, 'edtest.msh')
open(edscript, 'w').write(
    "printf 'alpha\\nbeta\\n' > /tmp/ed.txt\n"
    "printf '2s/beta/BETA/\\nw\\nq\\n' | ed /tmp/ed.txt\n"
    "cat /tmp/ed.txt\n"
    "cp /tmp/ed.txt /root/ed-capture\n")
subprocess.run([A2M, 'put', eddisk, edscript, '/root/edtest.msh', '--mode',
                '0644'], check=True, capture_output=True)
st, sc = run(eddisk, '--save', edsaved,
             *steps('msh /root/edtest.msh'))
check(any('BETA' in l for l in sc), 'guest ed substitutes and writes', sc)
ed_out = subprocess.run([A2M, 'cat', edsaved,
                         captured_path(edsaved, '/tmp/ed.txt', '/root/ed-capture')],
                        capture_output=True)
check(ed_out.returncode == 0 and ed_out.stdout == b'alpha\nBETA\n',
      'guest ed captured file content', sc)
sane(st, sc, 'guest ed')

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
# A2-894: the lab tools plus halt and reboot, which the image builder adds as
# hard links to shutdown and bye (one inode, two names each); A2-902 added
# settime, resvtest and lattest; A2-1070 added the 9-tool QoL pack;
# A2-1074 added the boot chime; A2-1153 added prodoscp and fatcp;
# A2-1156 added nfscp; A2-1210 folds all three onto RC1 (196 + 3 = 199);
# A2-1328 stages spflash onto the shared TOOLS list (199 + 1 = 200);
# A2-1366 folds A2-1362's cogsbench into CLASSIC (200 + 1 = 201);
# A2-1390 folds cogsfetch into CLASSIC (201 + 1 = 202, this line was not
# updated then); A2-1413 adds /bin/rand (202 + 1 = 203); A2-1429 adds sha256sum (203 + 1 = 204);
# A2-1468 adds crtblank (204 + 1 = 205).
# A2-1601: derive the count from the card instead of the tally above (207 at
# 8a579a39, 208 at 2ee2ca16); the guest's own `ls /bin | wc -w` stays the
# assertion.
bin_names = subprocess.run([A2M, 'ls', IMAGE, '/bin'],
                           capture_output=True).stdout.decode('latin-1').split()
check(str(len(bin_names)) in [l.strip() for l in sc],
      '%d programs in /bin (lab tools incl. nfscp, spflash, cogsbench, cogsfetch and rand, '
      'ed replacing the release ed, plus release tools, the QoL pack, the boot chime, '
      'A2-1153 prodoscp/fatcp, A2-1156 nfscp, A2-1468 crtblank and halt/reboot links)'
      % len(bin_names), sc)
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
check('Wozix 1.0 (maux 65C02)' in sc, 'dmesg', sc)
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


print('users: login, su, passwd, chpasswd, permissions (A2-893)')
A2PW = os.path.join(ROOT, 'scripts/a2pw.py')


def passwd_of(image, user):
    """The second field of user's /etc/passwd line on a (saved) volume."""
    r = subprocess.run([A2M, 'cat', image, '/etc/passwd'], capture_output=True,
                       text=True, check=True)
    for line in r.stdout.splitlines():
        f = line.split(':')
        if len(f) >= 7 and f[0] == user:
            return f[1]
    return None


def pw_ok(field, pw):
    return subprocess.run(['python3', '-I', A2PW, 'check', field, pw]).returncode == 0


def typed(*lines):
    """Type each line a settle (12 s) after the one before; the first at the prompt."""
    args = []
    for i, c in enumerate(lines):
        args += ['--on', PROMPT if not i else '+0', c + '\\r']
    return args


# the card's own hashes are the Python function's
check(pw_ok(passwd_of(IMAGE, 'root'), 'root') and
      pw_ok(passwd_of(IMAGE, 'apple'), 'apple') and
      not pw_ok(passwd_of(IMAGE, 'apple'), 'Apple'),
      'the seeded passwords: root/root and apple/apple, by a2pw.py')

# a session as apple, su to root, apple changes the password; what the session
# prints goes to /tmp/log, read back from the volume the guest wrote
def guest_text(image, path):
    # A2-1402: a missing path is a check failure, not a checker crash.
    r = subprocess.run([A2M, 'cat', image, path], capture_output=True)
    if r.returncode:
        return []
    return ''.join('\n' if c in (0x0D, 0x8D) else chr(c & 0x7F)
                   for c in r.stdout if c != 0x0A).split('\n')


disk = os.path.join(W, 'users.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'users-after.hdv')
st, sc = run(disk, '--save', saved, *typed(
    'login apple', 'apple',
    '(id; whoami; who; touch /root/x; echo st=$?) >>/tmp/log 2>&1',
    'su', 'root',
    '(id; touch /root/y; echo st=$?) >>/tmp/log 2>&1; exit',
    '(id; echo back) >>/tmp/log 2>&1',
    '(login; echo lg=$?; chpasswd apple x; echo cp=$?; bye; echo bye=$?) >>/tmp/log 2>&1',
    'passwd', 'apple', 'n3wpass', 'n3wpass',
    'exit',
    'cp /tmp/log /root/login-capture; echo E""ND3'), '--until', 'END3')
log = guest_text(saved, captured_path(saved, '/tmp/log', '/root/login-capture'))
who = 'uid=1000(apple) gid=100(users) groups=100(users),10(wheel)'
check(log[:2] == [who, 'apple'], 'login apple: uid 1000, gid 100, whoami', log)
check(any(l.startswith('apple') and 'tty1' in l for l in log),
      'who: login noted the session in /var/run/utmp', log)
check('st=1' in log, 'apple cannot create a file in /root (0700)', log)
# A2-1569: report the su check as a failure instead of crashing the whole
# suite when a prior check (st=1) did not appear.
st_i = log.index('st=1') if 'st=1' in log else -1
check(st_i >= 0 and log[st_i + 1:][:3] ==
      ['uid=0(root) gid=0(root) groups=0(root)', 'st=0', who],
      "su, with root's password: a root shell that can; exit: apple again", log)
check('lg=126' in log and 'cp=126' in log and 'bye=126' in log,
      "apple cannot run login, chpasswd or bye (0700, root's)", log)
check(any('password updated' in l for l in sc), 'passwd: updated', sc)
new_apple = passwd_of(saved, 'apple')
check(new_apple and pw_ok(new_apple, 'n3wpass') and not pw_ok(new_apple, 'apple')
      and new_apple != passwd_of(IMAGE, 'apple'),
      'passwd wrote the hash of the new password (checked by a2pw.py)')
check(passwd_of(saved, 'root') == passwd_of(IMAGE, 'root'),
      'and left the other lines alone')
r = subprocess.run([A2M, 'ls', saved, '/etc'], capture_output=True, text=True)
check('passwd.lock' not in r.stdout and 'passwd.new' not in r.stdout and
      fsck_ok(saved),
      'no lock or temporary file left; fsck clean')
sane(st, sc, 'users')

if TMPFS:
    st, sc = run(IMAGE, *typed(
        'echo root >/tmp/root-owned; chmod 666 /tmp/root-owned',
        'login -f apple',
        'rm /tmp/root-owned; echo sticky=$?',
        'echo apple >/tmp/apple-owned; cat /tmp/root-owned /tmp/apple-owned',
        'rm /tmp/apple-owned; echo own=$?',
        'echo forbidden >/var/run/apple-owned; echo run=$?',
        'exit',
        'echo E""NDRAM'), '--until', 'ENDRAM')
    check('sticky=1' in sc and 'own=0' in sc and 'root' in sc and 'apple' in sc
          and any(line.startswith('run=') and line != 'run=0' for line in sc),
          'tmpfs: sticky unlink, concurrent owners, and root-only /var/run creation', sc)
    sane(st, sc, 'tmpfs permissions')

# a warm respawn (a freed bank still holding the program, reused with no OPEN)
# must still ask for x and still honour set-user-ID
disk3 = os.path.join(W, 'warm.hdv')
shutil.copyfile(IMAGE, disk3)
saved3 = os.path.join(W, 'warm-after.hdv')
st, sc = run(disk3, '--save', saved3, *typed(
    ': >/tmp/ww; chmod 666 /tmp/ww; (chpasswd; echo c0=$?; su </dev/null; echo s0=$?) >>/tmp/ww 2>&1',
    'login -f apple',
    '(chpasswd apple warm; echo c1=$?) >>/tmp/ww 2>&1',
    'su', 'root',
    'id >>/tmp/ww; exit',
    'exit',
    'cp /tmp/ww /root/warm-capture; echo E""ND7'), '--until', 'END7')
ww = guest_text(saved3, captured_path(saved3, '/tmp/ww', '/root/warm-capture'))
check('c0=2' in ww, 'root runs chpasswd once (a usage error): its bank is kept', ww)
check('c1=126' in ww, 'apple runs it again, warm: still refused (0700)', ww)
check(any(l.startswith('uid=0(root)') for l in ww),
      'su, run once by root and again by apple, warm: still root (set-user-ID)', ww)
check(passwd_of(saved3, 'apple') == passwd_of(IMAGE, 'apple'),
      'and the password apple tried to set was not set')
sane(st, sc, 'warm respawn')

# wrong passwords; the new one works; the old does not; chpasswd; the lock
disk = saved
saved = os.path.join(W, 'users-after2.hdv')
st, sc = run(disk, '--save', saved, *typed(
    'login apple', 'apple', '\x04',
    'echo rc=$?',
    'login apple', 'n3wpass', 'id; echo E""ND4', 'exit',
    'chpasswd apple fresh1; echo chp=$?',
    ': >/etc/passwd.lock; chpasswd apple blocked; echo locked=$?; rm /etc/passwd.lock',
    'chpasswd nobody x; echo nobody=$?',
    'echo E""ND5'), '--until', 'END5')
ls = lines_of(sc)
check('Login incorrect' in ls, 'login: the old password is refused', sc)
check('uid=1000(apple) gid=100(users) groups=100(users),10(wheel)' in ls,
      'login: the new password is taken', sc)
check('chp=0' in ls and 'locked=1' in ls and 'nobody=1' in ls,
      'chpasswd: sets, waits for a held lock, and refuses an unknown user', sc)
fresh = passwd_of(saved, 'apple')
check(fresh and pw_ok(fresh, 'fresh1'), 'chpasswd wrote fresh1 (blocked was refused)')
sane(st, sc, 'users, again')

# A2-1070: the default /etc/doas.conf permits :wheel (apple) with her
# password; doas authenticates against the same /etc/passwd hash and runs as
# root. A bad password must fail, and -n must refuse instead of prompting.
st, sc = run(IMAGE, *typed(
    'login -f apple',
    'doas id',
    'wrongpass',
    'echo bad=$?',
    'doas id',
    'apple',
    'echo doas=$?',
    'doas -n id; echo n=$?',
    'exit',
    'echo E""NDDOAS'), '--until', 'ENDDOAS')
ls = lines_of(sc)
check('bad=1' in ls and any(l.startswith('uid=0(root)') for l in ls) and
      'doas=0' in ls,
      'doas: a bad password fails, then apple authenticates and runs as root', sc)
check('n=1' in ls, 'doas -n refuses to prompt for a password', sc)
sane(st, sc, 'doas')

# the permission and credential checks, run on the card as three users
st, sc = run(IMAGE, *steps('credtest | grep -e FAIL -e checks'))
ls = lines_of(sc)
check('credtest: 8 checks, 0 failed' in ls and
      sum('checks, 0 failed' in l for l in ls) == 4 and
      not any(l.startswith('FAIL') for l in ls),
      'credtest: setuid/setgid, rwx for owner/group/other, search, sticky, chmod, chown',
      sc)
sane(st, sc, 'credtest')

# the console is still root's msh, and nobody who is not root can run login
st, sc = run(IMAGE, *steps('id'))
check('uid=0(root) gid=0(root) groups=0(root)' in sc, 'boot: still root at msh', sc)


print('sessions: per-terminal ^C, hangup, write and wall (A2-896)')


def on_items(items):
    """--on pairs: (trigger, keys) typed in order; '+0' is a settle after the last."""
    args = []
    for t, k in items:
        args += ['--on', t, k if k == CTRL_C else k + '\\r']
    return args


def ps_rows(image, path):
    """The process rows saved by `ps >PATH` in the guest: (pid, state, ppid, command)."""
    rows = []
    ni = 0                      # A2-1619/A2-1643: ` PID S BANK PPID  NI COMMAND`
    for l in guest_text(image, path):
        if l.split()[:1] == ['PID']:
            ni = 1 if 'NI' in l.split() else 0
            continue
        f = l.split(None, 4 + ni)
        if len(f) >= 5 + ni and f[0].isdigit():
            rows.append((int(f[0]), f[1], int(f[3]), f[4 + ni]))
    return rows


def has_cmd(rows, cmd):
    return any(r[3] == cmd or r[3].endswith('/' + cmd) for r in rows)


def show(rows):
    return ['%3d %s %3d %s' % r for r in rows]


# the kernel's session ids: fork and spawn hand them on, an orphan keeps its own,
# and a hangup takes every member and leaves the table as it was
st, sc = run(IMAGE, *steps('sesstest | grep -e FAIL -e checks'))
check('sesstest: 11 checks, 0 failed' in lines_of(sc) and
      not any(l.startswith('FAIL') for l in lines_of(sc)),
      'sesstest: session ids through fork, spawn, orphaning, hangup', sc)
sane(st, sc, 'sesstest')

# ^C on one console stops that console's job and no other: a shell on tty2, a
# sleep running on tty1 and another on tty2, a ^C typed on each in turn
disk = os.path.join(W, 'vc.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'vc-after.hdv')
st, sc = run(disk, '--save', saved, *on_items([
    (PROMPT, '(echo TTY2-RE""ADY; msh -i) </dev/tty2 >/dev/tty2 2>&1 &'),
    ('+0', '(sleep 8; chvt 2) & sleep 3000'),                  # tty1's job; the glass moves
    ('TTY2-READY', 'ps >/var/log/q0'),                              # tty2's shell is at its prompt
    ('+0', 'sleep 3001'),
    ('+0', CTRL_C),                                             # on tty2
    ('+0', 'echo st=$? >/var/log/s1; ps >/var/log/q1; chvt 1'),
    ('+0', CTRL_C),                                             # on tty1
    ('+0', 'echo st=$? >/var/log/s2; ps >/var/log/q2; echo ZZ""DONE')]), '--until', 'ZZDONE')
q0, q1, q2 = (ps_rows(saved, '/var/log/q%d' % i) for i in range(3))
check(has_cmd(q0, 'sleep 3000') and not has_cmd(q0, 'sleep 3001'),
      'tty2 shell is up; tty1 has its job', show(q0))
# A2-1569: an empty /var/log/s1 is a check failure, not an IndexError.
s1 = guest_text(saved, '/var/log/s1')
st1 = s1[0] if s1 else ''
check(has_cmd(q1, 'sleep 3000') and not has_cmd(q1, 'sleep 3001') and
      st1 not in ('st=0', ''),
      '^C on tty2 stopped its sleep (status %s) and left the one on tty1' %
      st1, show(q1))
check(not has_cmd(q2, 'sleep 3000') and has_cmd(q2, 'msh -i'),
      '^C on tty1 stopped its sleep; the tty2 shell is still there', show(q2))
sane(st, sc, 'two consoles')

# a getty session on the serial line: ^C from the line stops its job only; a ^C
# on the console stops nothing of it; then the line drops carrier
disk = os.path.join(W, 'getty.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'getty-after.hdv')
ssc = os.path.join(W, 'ssc.out')
st, sc = run(disk, '--save', saved, '--ssc', ssc, *(on_items([
    (PROMPT, 'service getty stop; ps >/var/log/p0'),  # A2-1247: AUTO getty owns the line at boot; this section drives its own getty
    ('+0', 'getty -1 -h &'),
    ('+70000000', 'ps >/var/log/p1'),
    ('+12000000', CTRL_C),
    ('+0', 'ps >/var/log/p2'),
    ('+90000000', 'ps >/var/log/p3'),
    ('+50000000', 'ps >/var/log/p4'),
    ('+12000000', 'ps >/var/log/p5; echo ZZ""DONE')]) + [
    # A2-1361: enabling CoGS time sync in /etc/rc runs one more boot step,
    # moving the prompt ~3.2M cycles later than the +83M this was calibrated
    # to. The first serial byte is anchored to the shifted prompt; the later
    # serial events are relative to it.
    # A2-1385 + A2-1402 (fold A2-1457): verbose-boot (+2.36M) and the mount
    # table/mount -a (+2.81M over the base card) stack on the 86.2M anchor
    # -> +91.36M; retune with a2-boot-cycle-delta.py if the serial check drifts.
    # A2-1720: the A2-1637 timezone fold moves the prompt +8,885,000 cycles
    # (a2-boot-cycle-delta.py: 69,385,000 -> 78,270,000 on the --ssc boot).
    # A2-1860: the RC4 fold (A2-1814 /etc/profile pass, userland line) moves
    # it +1,535,000 more (a2-boot-cycle-delta.py: 74,935,000 -> 76,470,000).
    '--ssc-in', '+110420000', '\\r',
    '--ssc-in', '+30000000', 'sleep 3000\\r',
    '--ssc-in', '+70000000', '\\x03',
    '--ssc-in', '+15000000', 'echo SER""OK; sleep 3002 &\\r',
    '--ssc-in', '+15000000', 'echo BG""OK\\r',
    '--ssc-in', '+40000000', '\\h',
    '--until', 'ZZDONE']))
wire = open(ssc, 'rb').read().decode('latin-1')
p0, p1, p2, p3, p4, p5 = (ps_rows(saved, '/var/log/p%d' % i) for i in range(6))
check('press Return' in wire and sum(wire.count(p + ' ') for p in PROMPTS) >= 3 and 'SEROK' in wire and 'BGOK' in wire,
      'the serial session: banner, prompt, ^C leaves the shell, it goes on', wire)
check(has_cmd(p1, 'sleep 3000') and has_cmd(p1, 'msh -i') and
      any(r[3].startswith('getty') for r in p1),
      'the session\'s shell and job are there', show(p1))
check(has_cmd(p2, 'sleep 3000'), 'a ^C on the console does not stop the serial job', show(p2))
check(not has_cmd(p3, 'sleep 3000') and has_cmd(p3, 'msh -i') and has_cmd(p3, 'sleep 3002'),
      'a ^C from the line stops the serial job; the shell stays; a background job runs', show(p3))
check(len(p4) <= len(p0) + 1 and not has_cmd(p4, 'sleep 3002') and
      not has_cmd(p4, 'msh -i') and not any(r[3].startswith('getty') for r in p4),
      'carrier lost (-h): the session is hung up: shell, job and getty are gone', show(p4))
check(len(p5) == len(p0) and all(r[1] != 'Z' for r in p5),
      'and the process table is as it was before getty (%d rows, then %d)' % (len(p0), len(p5)), show(p5))
sane(st, sc, 'getty session')

# login on a console: what it leaves running when the shell exits is hung up
disk = os.path.join(W, 'lg.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'lg-after.hdv')
st, sc = run(disk, '--save', saved, *on_items([
    (PROMPT, 'ps >/var/log/r0'),
    ('+0', 'login -f apple'),
    ('+0', 'sleep 3003 &'),
    ('+0', 'sleep 1'),
    ('+0', 'exit'),
    ('+0', 'sleep 2; ps >/var/log/r1; echo ZZ""DONE')]), '--until', 'ZZDONE')
r0, r1 = ps_rows(saved, '/var/log/r0'), ps_rows(saved, '/var/log/r1')
check(not has_cmd(r1, 'sleep 3003') and len(r1) <= len(r0) + 1,
      'logout hangs up the background job login\'s session left (%d rows, was %d)' % (len(r1), len(r0)), show(r1))
sane(st, sc, 'login logout')

# write and wall between two consoles: apple logs in on tty2, root writes from tty1
# Wait for each command to finish before typing the next on the shared keyboard.
disk = os.path.join(W, 'wr.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'wr-after.hdv')
st, sc = run(disk, '--save', saved, *on_items([
    (PROMPT, '(echo TTY2-RE""ADY; login -f apple) </dev/tty2 >/dev/tty2 2>&1 &'),
    # A2-1544: wait for login's utmp record; +0 typed `who` before the session
    # existed once the console relay got faster.  The record is the readiness
    # signal, not a sleep.  A2-1616: the console wrapper's own record makes the
    # file non-empty from boot, so wait for apple's row instead.
    ('+0', 'while [ -z "$(who | grep apple)" ]; do sleep 1; done; who >/var/log/w1; echo "ping from root" | write apple; echo wr=$? >/var/log/w2; echo MSG""WR'),
    ('MSGWR', 'wall everybody listen; echo wl=$? >>/var/log/w2; echo MSG""WL'),
    ('MSGWL', 'echo hi | write nobody 2>/dev/null; echo wn=$? >>/var/log/w2; echo MSG""WN'),
    ('MSGWN', 'chvt 2'),
    ('TTY2-READY', 'echo ZZ""DONE')]), '--until', 'ZZDONE')
w1, w2 = (guest_text(saved, '/var/log/w%d' % i) for i in (1, 2))
check(any(l.startswith('apple') and 'tty2' in l for l in w1), 'who: apple on tty2', w1)
check('wr=0' in w2 and 'wl=0' in w2 and 'wn=1' in w2,
      'write and wall deliver; write to nobody is refused', w2)
check(any('Message from root@tty1' in l for l in sc) and any('ping from root' in l for l in sc) and
      any('everybody listen' in l for l in sc),
      'what write and wall sent is on the tty2 screen', sc)
sane(st, sc, 'write and wall')

# mesg: apple's own session turns messages off (only root may write then), and on
disk = os.path.join(W, 'mesg.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'mesg-after.hdv')
st, sc = run(disk, '--save', saved, *on_items([
    (PROMPT, '(echo TTY2-RE""ADY; login -f apple) </dev/tty2 >/dev/tty2 2>&1 &'),
    ('+0', 'while [ -z "$(who | grep apple)" ]; do sleep 1; done; chvt 2'),
    # A2-1606/A2-1643: short staged lines -- the long form dropped a typed
    # byte through the console relay (`msg=1`).
    ('TTY2-READY', 'true'),     # A2-1643: absorb the new shell's line-editor start
    ('+0', 'mesg n; echo mesg=$? >/home/apple/mesg-status; echo hi | write apple 2>/home/apple/mesg-error'),
    ('+0', 'echo wd=$? >>/home/apple/mesg-status'),
    ('+0', 'mesg y; echo mesg=$? >>/home/apple/mesg-status; echo self | write apple'),
    ('+0', 'echo wy=$? >>/home/apple/mesg-status'),
    ('+0', 'cp /var/run/utmp /home/apple/utmp-capture; echo ZZ""DONE')]), '--until', 'ZZDONE')
w3, w4 = (guest_text(saved, '/home/apple/' + name) for name in ('mesg-status', 'mesg-error'))
check('mesg=1' in w3 and 'wd=1' in w3 and 'mesg=0' in w3 and 'wy=0' in w3,
      'mesg n: apple\'s own write is refused; mesg y: it goes', w3)
check(any('turned off' in l for l in w4), 'and says why', w4)
rec = subprocess.run([A2M, 'cat', saved, captured_path(saved, '/var/run/utmp', '/home/apple/utmp-capture')], capture_output=True).stdout
check(len(rec) >= 32 and rec[0] == 0xA2 and rec[30] == 0,
      'the utmp flag is back to "messages allowed"')
sane(st, sc, 'mesg')

print('root keeps a way in, the keyboard is not stuck behind a hog, the clock, the volume (A2-902)')

# the kernel keeps three banks and three file slots for uid 0: a user takes all
# it can get (it is refused before the last), and root still spawns, opens, pipes
st, sc = run(IMAGE, *steps('resvtest'))
ls = lines_of(sc)
check('resvtest: 8 checks, 0 failed' in ls and not any(l.startswith('FAIL') for l in ls),
      'resvtest: root spawns three, opens three and makes a pipe with the user holding the rest', sc)
hog = next((l for l in ls if l.startswith('hog: ')), '')
m = re.match(r'hog: (\d+) processes \(errno 12\), (\d+) files \(errno (\d+)\)', hog)
check(m and int(m[1]) > 8 and m[3] in ('23', '24'),
      'the user was refused: %s' % hog, sc)
sane(st, sc, 'resvtest')


def latency(n):
    """Cycles from the key consumed to GOT, with n processes that never block."""
    st, sc = run(IMAGE, '--settle', '2000', '--on', PROMPT, 'lattest %d\\r' % n,
                 '--on', 'READY', 'x\\r', '--until', 'GOT')
    return int(st['cycles']) - int(st['consumed']), sc


lat0, sc0 = latency(0)
lat6, sc6 = latency(6)
# A2-1544: since the console wrapper (A2-1494) a key crosses console -> wrapper
# -> PTY slave before lattest reads it, so the pre-wrapper 60,000-cycle
# ceilings no longer hold (measured ~146k alone, ~225k over the hogs).  Keep
# the no-starvation intent with wrapper-inclusive bounds.
check(0 < lat0 < 400000 and 0 < lat6 < 400000 and lat6 < lat0 + 200000,
      'a console wake runs first: a line typed over 6 CPU hogs answers in %d cycles '
      '(alone: %d; behind the hogs it was 348,465)' % (lat6, lat0), sc6)

# the clock: a file made before it is set has no time, then every change has
disk = os.path.join(W, 'clock.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'clock-after.hdv')
T = 1797017455                                       # 2026-12-11 19:30:55 UTC
# A2-1606: stage apple's command file (typing it exceeded msh's line cap).
cmds = os.path.join(W, 'apple-cmds')
with open(cmds, 'w') as f:
    f.write("settime 2030-01-01 2>/home/apple/e2; echo st=$? >/home/apple/s2\n")
subprocess.run([A2M, 'put', disk, cmds, '/var/log/cmds', '--mode', '0644'], check=True)
st, sc = run(disk, '--save', saved, *steps(
    'echo a >/var/log/before',
    'settime 2026-12-11 19:30:55; echo st=$? >/var/log/s1',
    'echo b >/var/log/after; mkdir /var/log/dir',
    'sleep 10; echo c >>/var/log/after; date >/var/log/d1',
    'ls -l /var/log >/var/log/l1; touch /var/log/t1',
    'settime junk 2>/dev/null; echo st=$? >>/var/log/s1',
    'login -f apple </var/log/cmds',
    'sync'))
sane(st, sc, 'clock')


def times_on(img, path):
    r = subprocess.run([A2M, 'stat', img, path], capture_output=True, text=True)
    m = re.search(r'atime: (\d+)\s+mtime: (\d+)\s+ctime: (\d+)', r.stdout)
    return tuple(int(x) for x in m.groups()) if m else None


tb, ta, td = (times_on(saved, '/var/log/' + n) for n in ('before', 'after', 'dir'))
check(tb == (0, 0, 0), 'a file made before the clock is set has no time: %s' % (tb,))
check(ta and T <= ta[0] <= T + 120 and ta[1] - ta[0] >= 9 and ta[2] == ta[1],
      'a file made after has the time; the write ten seconds later moved mtime and '
      'ctime, not atime: %s (set at %d)' % (ta, T))
check(td and T <= td[0] == td[1] == td[2] <= T + 120, 'a directory the same: %s' % (td,))
d1, l1 = guest_text(saved, '/var/log/d1'), guest_text(saved, '/var/log/l1')
check(any(l.startswith('2026-12-11 19:3') or l.startswith('2026-12-11 19:4') for l in d1),
      'date shows the clock', d1)
check(any(('2026-12-11 19:3' in l or 'Dec 11 19:3' in l) and
          l.endswith('after') for l in l1),
      'ls -l shows the file times', l1)
s1, s2, e2 = (guest_text(saved, name) for name in
              ('/var/log/s1', '/home/apple/s2', '/home/apple/e2'))
check(s1[:2] == ['st=0', 'st=2'], 'settime: root sets it; junk is a usage error', s1)
check(s2[:1] == ['st=1'] and any('only root' in l for l in e2),
      'settime as apple is refused', s2 + e2)
check(fsck_ok(saved), 'the volume is consistent with the times in it')

# the volume's state: dirty from the mount, clean at sync, shutdown and bye
disk = os.path.join(W, 'state.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'state-after.hdv')
st, sc = run(disk, '--save', saved, *steps('echo x >/root/y'))
r = subprocess.run([A2M, 'fsck', saved], capture_output=True, text=True)
check(r.returncode != 0 and 's_state=0' in r.stdout + r.stderr,
      'never synced: the volume is dirty (the guest holds it mounted)')
check(not any('WARNING' in l for l in sc), 'a clean volume mounts without a word', sc)
st, sc = run(saved, *steps('ls /tmp'))
check('WARNING: / was not unmounted cleanly' in sc,
      'booting that dirty volume says so', sc)
sane(st, sc, 'dirty mount')
st, sc = run(disk, '--save', saved, *steps('echo x >/root/y; sync'))
r = subprocess.run([A2M, 'fsck', saved], capture_output=True, text=True)
check(r.returncode == 0, 'after sync: clean (%s)' % (r.stdout + r.stderr).strip()[-60:])
# A2-1860: -1, one name per line (ls is multi-column on a tty since A2-1841).
st, sc = run(saved, *steps('ls -1 /root'))
check(not any('WARNING' in l for l in sc) and 'y' in sc, 'and it mounts without a word', sc)
st, sc = run(disk, '--save', saved, '--on', PROMPT, 'echo x >/root/y; shutdown\\r',
             '--until', 'safe to reset')
r = subprocess.run([A2M, 'fsck', saved], capture_output=True, text=True)
check(r.returncode == 0 and not any('WARNING' in l for l in sc),
      'shutdown: halted with the volume clean', sc)
st, sc = run(disk, '--reboot', '--settle', '150000000', '--on', PROMPT,
             'echo x >/root/y; bye\\r', '--on', PROMPT, 'ls -1 /root; echo E""ND1\\r',
             '--until', 'END1')
check(st['rebooted'] == '1' and 'y' in sc and not any('WARNING' in l for l in sc),
      'bye: the card boots again and finds the volume clean', sc)

print("the VFS bank's soft stack under a heavy workload (A2-906)")
# A2-3676: the register save/mailbox occupy $BCB0-$BCDF, below the 800 B gated
# stack window $BCE0-$BFFF; $BC00-$BCAF is unused zero and the stack is zero
# until used. A2-902's card touched 1,009 of 1,024 bytes in rm -r; the five
# path-splitting calls now share their buffers. A2-3693: the bottom 32 B of
# the gated window ($BCE0-$BCFF) must stay zero, so used <= 768 and the gate
# is falsifiable below the 800 B floor (a spill into $BCDF fills the window).
def b59_stack_used(raw):
    if len(raw) != 0x400:
        return False, 0
    stk = raw[0xE0:]
    low = next((i for i, b in enumerate(stk) if b), len(stk))
    used = len(stk) - low
    return not any(stk[:32]) and used < 800, used
bank = os.path.join(W, 'stack-banktop.bin')
# A2-1606: the workload lines exceed msh's 127-character editor cap, so it is
# a staged script (one typed step); the check still reads the console line.
stack = os.path.join(W, 'stack.msh')
with open(stack, 'w') as f:
    f.write('mkdir /root/a2-stack\n')
    f.write('mkdir -p /root/a2-stack/a/b/c/d/e/f/g/h/i/j; echo x >/root/a2-stack/a/b/c/d/e/f/g/h/i/j/file_with_a_long_name_0123456789\n')
    f.write('cd /root/a2-stack; mkdir d1 d9; i=0; while [ $i -lt 12 ]; do mkdir d1/s$i; echo data$i >d1/s$i/f; i=$((i+1)); done\n')
    f.write('cat /bin/[a-m]* >/root/a2-stack/huge; cat /root/a2-stack/huge /root/a2-stack/huge >/root/a2-stack/huge2; ln /root/a2-stack/huge /root/a2-stack/hl\n')
    f.write('mv /root/a2-stack/d1 /root/a2-stack/d9x; mkdir /root/a2-stack/e1; mv /root/a2-stack/d9x /root/a2-stack/e1/d9y; mv /root/a2-stack/d9 /root/a2-stack/e1/d9z; mkdir /root/a2-stack/r1 /root/a2-stack/r2; echo q >/root/a2-stack/r1/f; mv /root/a2-stack/r1 /root/a2-stack/r2\n')
    f.write('rm /root/a2-stack/huge2 /root/a2-stack/huge /root/a2-stack/hl; rm -rf /root/a2-stack/e1 /root/a2-stack/r2; echo gone\n')
stackdisk = os.path.join(W, 'stack.hdv')
shutil.copyfile(IMAGE, stackdisk)
subprocess.run([A2M, 'put', stackdisk, stack, '/root/stack.msh', '--mode', '0755'], check=True)
st, sc = run(stackdisk, '--bank', '63', bank, *steps('msh /root/stack.msh'))
check('gone' in sc, 'the workload ran: deep tree, 600 KB file, mv of directories and files, rm -rf', sc)
raw = open(bank, 'rb').read()[0xBC00:0xC000]
check(len(raw) == 0x400, 'bank snapshot covers $BC00-$BFFF (1,024 B)')
check(not any(raw[:0xB0]), 'bank bytes below the ABI page $BC00-$BCAF stayed zero', raw[:0xB0].hex())
stack_ok, used = b59_stack_used(raw)
check(stack_ok, "the bank's soft stack touched %d of 800 gated bytes $BCE0-$BFFF "
      "(limit 800, 32 B guard band $BCE0-$BCFF kept zero => used <= 768; A2-902: 1,009)" % used)
# A2-3693 negative control: dirty the top guard-band byte $BCFF (used=769) and
# assert the gate fails; this would pass a bare used <= 800 or used < 800 check.
_dirty = bytearray(raw)
_dirty[0xE0 + 31] = 0xA5
dirty_ok, dirty_used = b59_stack_used(bytes(_dirty))
check(not dirty_ok and dirty_used == 769,
      'negative control: dirty guard band $BCE0-$BCFF fails the stack gate (used %d > 768)' % dirty_used)
sane(st, sc, 'stack workload')

print('COPYIN_ENTRY in the Language Card (A2-909)')
# page 1 holds the entry (CPILC_SRC, installed at $0100); __init put the rest at
# $E000 and the card reads RAM, so every copy of 32 bytes or more, which is most of
# the bytes the kernel moves, goes through it
lcdump, maindump = os.path.join(W, 'lc.bin'), os.path.join(W, 'main.bin')
st, sc = run(IMAGE, '--dumplc', lcdump, '--dump', maindump, *steps('cat /etc/passwd | wc -c'))
check('367' in [l.strip() for l in sc], 'a command runs on it (cat /etc/passwd | wc -c)', sc)
sane(st, sc, 'copyin')
want = open(os.path.join(ROOT, 'build/direct/obj/copyin.lc'), 'rb').read()
got = open(lcdump, 'rb').read()
# the routine patches the 16 operand bytes of its four lda/sta pairs (zero in the
# file) on every long call, so those may differ; nothing else may
diff = [i for i in range(len(want)) if got[i] != want[i]]
check(len(want) > 100 and len(diff) <= 16 and all(want[i] == 0 for i in diff),
      '__init copied copyin.s to $E000 (%d bytes; %d operands patched since)' % (len(want), len(diff)))
listing = open(os.path.join(ROOT, 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt'),
               errors='replace').read()
lo, hi = (int(re.search(r'^\s+%s\s+=\s+\$([0-9A-Fa-f]+)' % n, listing, re.M)[1], 16)
          for n in ('CPILC_SRC', 'CPILC_SRC_END'))
tmpl = open(os.path.join(ROOT, 'build/direct/maux/build/MAUXPLAY.SYSTEM'), 'rb').read()[lo - 0x2000:hi - 0x2000]
mem = open(maindump, 'rb').read()
check(mem[0x100:0x100 + len(tmpl)] == tmpl and len(tmpl) <= 64,
      'and the entry is in page 1 (%d of 64 bytes)' % len(tmpl))
print('msh line editing on the real kernel (A2-915, A2-919)')
# The //e's four arrows are ^H ^U ^J ^K, which the kernel's TTY_KEYIN turns into
# ESC [ D C B A before msh reads (tty3.s), so Left/Right/Up/Down reach the editor as
# ANSI; the Delete key is $7F. The sim types $08 as the left arrow, $15 as the right
# arrow, $0B as the up arrow (\b, \x15, \x0b); the single bytes themselves (and ^U,
# which needs Option) are the host test's. Two runs: the screen holds 24 lines.
st, sc = run(IMAGE, *on_items([
    (PROMPT, 'echo ac\\e[Db'),
    ('+0', 'echo ac\\bb'),
    ('+0', 'echo abxc\\b\\x7f'),
    ('+0', 'echo ab\\b\\b\\x15X'),
    ('+0', 'ho hi\\x01ec'),
    ('+0', 'echo abc\\x01\\x05d'),
    ('+0', 'echo up1'),
    ('+0', 'echo up2'),
    ('+0', '\\e[A'),
    ('+0', '\\x0b'),
    ('+0', 'echo E""NDED')]), '--until', 'ENDED')
out = lines_of(sc)
check(out.count('abc') >= 3, 'insert and delete in the middle: ESC [ D, the left arrow, Delete', sc)
check('aXb' in out, 'the right arrow and a character in the middle', sc)
check('hi' in out and 'abcd' in out, '^A and ^E', sc)
check(out.count('up2') >= 3, 'ESC [ A and the up arrow run the line before', sc)
sane(st, sc, 'line editing')
# Home, End and Delete as a VT100 or xterm sends them (A2-919)
st, sc = run(IMAGE, *on_items([
    (PROMPT, 'ho hi\\e[Hec'),
    ('+0', 'cho ab\\eOHe\\e[F!'),
    ('+0', 'echo axbc\\b\\b\\b\\e[3~'),
    ('+0', 'cho up\\e[1~e\\e[4~!'),
    ('+0', 'echo ok\\e[2~\\e[5~\\e[15~\\e[Z'),
    ('+0', 'echo E""NDED')]), '--until', 'ENDED')
out = lines_of(sc)
check('hi' in out and 'ab!' in out, 'Home (ESC [ H, ESC O H) and End (ESC [ F)', sc)
check('abc' in out, 'Delete (ESC [ 3 ~) in the middle', sc)
check('up!' in out, 'Home and End as ESC [ 1 ~ and ESC [ 4 ~', sc)
check('ok' in out, 'Insert, Page Up, F5 and Shift-Tab are swallowed whole', sc)
sane(st, sc, 'home and end')

# $(( )) and decimal output on the 16-bit target: msh divides by its own routine
# (A2-915; the five libgcc ones were 802 bytes), so check it as compiled, against C's
# / and % (toward zero), read back from the volume the guest wrote
def c_div(a, b):
    q = abs(a) // abs(b)
    return q if (a < 0) == (b < 0) else -q


disk = os.path.join(W, 'arith.hdv')
shutil.copyfile(IMAGE, disk)
saved = os.path.join(W, 'arith-after.hdv')
avals = [0, 1, 7, -7, 12345, -12345, 32767, -32768]
bvals = [1, 3, 10, 100, -3, 32767]
cases = [(a, b) for a in avals for b in bvals]
# A2-1606: a typed line is capped at msh's 127-character editor line, so the
# case list goes in a staged script (one typed step) instead of 5-per-line
# typed commands whose tails were silently truncated.
arith = os.path.join(W, 'arith.msh')
with open(arith, 'w') as f:
    for i in range(0, len(cases), 5):       # sim.c takes 16 typed steps at most
        f.write('(' + '; '.join('echo $((%d / %d)) $((%d %% %d))' % (a, b, a, b)
                                for a, b in cases[i:i + 5]) + ') >>/tmp/arith\n')
    f.write('echo $((0)) $((9)) $((10)) $((99)) $((100)) $((9999)) $((10000)) $((32767)) $((-32768)) >>/tmp/arith\n')
subprocess.run([A2M, 'put', disk, arith, '/root/arith.msh', '--mode', '0755'], check=True)
st, sc = run(disk, '--save', saved, *steps('msh /root/arith.msh',
                                           capture_cmd('/tmp/arith', '/root/arith-capture')))
got = guest_text(saved, captured_path(saved, '/tmp/arith', '/root/arith-capture'))
want = ['%d %d' % (c_div(a, b), a - b * c_div(a, b)) for a, b in cases]
want.append('0 9 10 99 100 9999 10000 32767 -32768')
check(got[:len(want)] == want,
      '$(( )): %d divisions and remainders and the decimal output, as C does them' % len(cases),
      ['first difference: %r vs %r' % (g, w) for g, w in zip(got, want) if g != w][:3])
print('network daemons (A2-922)')


def ppp_frame(proto, payload):
    """One PPP frame as a peer sends it: 7E, FF 03, protocol, payload, FCS-16, 7E,
    with the default ACCM (every byte under $20, $7D and $7E escaped)."""
    body = bytes([0xFF, 0x03, proto >> 8, proto & 255]) + payload
    fcs = 0xFFFF
    for b in body:
        fcs ^= b
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    fcs ^= 0xFFFF
    body += bytes([fcs & 255, fcs >> 8])
    out = bytearray([0x7E])
    for b in body:
        out += bytes([0x7D, b ^ 0x20]) if b < 0x20 or b in (0x7D, 0x7E) else bytes([b])
    return bytes(out + b'\x7e')


# A program the kernel restarts in its old bank (lazyfree) restores .data from a
# save area that sits just past .bss. netd's soft stack (a 1,415-byte main()
# frame, 636 bytes of room) ran over that area, so a warm start came back with
# ASCII in netd_state_dir()'s cached index and the tap fd: every state file open
# failed, with no message. The A2-917 run was `netd -t -n 1` and then
# `service netd start`: a daemon that polled and wrote nothing.
disk = os.path.join(W, 'netd.hdv')
shutil.copyfile(IMAGE, disk)
ssc = os.path.join(W, 'ssc.out')
netd_saved = os.path.join(W, 'netd-after.hdv')
st, sc = run(disk, '--save', netd_saved, '--ssc', ssc, *steps(
    'netd -t -n 1 >/dev/null 2>&1; cat /var/run/netd.dbg',
    'netd -t -n 3 >/dev/null 2>&1; cat /var/run/netd.dbg',
    'service netd start; sleep 3; cat /var/run/netd.dbg',
    'ping -c 1 10.77.0.1 >/dev/null 2>&1 &',
    # A2-1606: never print netd.req (a cat races the daemon's truncate); copy
    # it and read it back from the volume instead.
    'sleep 4; echo [req]; ls -l /var/run | grep netd.dbg; cp /var/run/netd.req /var/log/req-capture'))
dbgs = [l for l in sc if re.match(r'l\d+ p\d+ ', l)]
loops = [int(re.match(r'l(\d+)', l)[1]) for l in dbgs]
check(len(loops) >= 1 and loops[0] == 1, 'netd -t -n 1: a cold start writes netd.dbg', sc)
check(len(loops) >= 2 and loops[1] == 3,
      'netd -t -n 3 again (a warm respawn): its own state files are written (l3, not the first run\'s l1)', sc)
wire = open(ssc, 'rb').read()
sent = (bytes.fromhex('450000') in wire and bytes.fromhex('0a4d00020a4d0001') in wire
        and bytes.fromhex('0800') in wire)
# The live daemon truncates and rewrites netd.dbg, so a concurrent cat can
# legitimately observe an empty file. The started service processing ping and
# producing the correct frame is a deterministic proof that it is running.
check(any('netd: started' in line for line in sc) and sent,
      'service netd start after the probes: the daemon handles a request', sc)
check(sent,
      'and it serves ping\'s request: the echo request 10.77.0.2 -> 10.77.0.1 goes out as a SLIP frame', sc)
_req_lines = guest_text(netd_saved, captured_path(netd_saved, '/var/run/netd.req', '/var/log/req-capture'))
check('[req]' in sc and not any(re.match(r'ping \\d+\\.\\d+\\.\\d+\\.\\d+ \\d+ \\d+', l.strip())
                                for l in list(sc) + list(_req_lines)),
      'netd.req was consumed (the request line is not left in the file)', _req_lines or sc)
sane(st, sc, 'netd')

# pppnetd's target xport_poll refused every fd open() hands out (`dev_fd < 8`), so it
# never read /dev/ttya0: the peer's LCP Configure-Request got no answer. The peer
# here sends one (id $37) once the daemon is up and the Ack is on the wire.
disk = os.path.join(W, 'ppp.hdv')
shutil.copyfile(IMAGE, disk)
ssc = os.path.join(W, 'ppp-ssc.out')
conf_req = ppp_frame(0xC021, bytes([1, 0x37, 0, 4]))
ppp_saved = os.path.join(W, 'ppp-after.hdv')
st, sc = run(disk, '--ssc', ssc, '--save', ppp_saved, *(on_items([
    (PROMPT, 'service getty stop; pppnetd -t -n 2 >/dev/null 2>&1; service pppnetd start >/root/ppp-svc 2>&1'),  # A2-1247: free the SSC from AUTO getty first
    ('+0', 'pppnetd -t -n 150 >/dev/null 2>&1; echo PP""DONE')]) + [
    '--ssc-in', 'n 150 >/dev', '',
    '--ssc-in', '+6000000', ''.join('\\x%02x' % b for b in conf_req),
    '--until', 'PPDONE']))
wire = open(ssc, 'rb').read()
check(bytes([0xC0, 0x21, 0x01]) in wire, 'pppnetd opens LCP: its own Configure-Request is on the wire', sc)
# A2-1606: the service message scrolls off the 24-row screen once pppnetd
# floods; it is captured on the volume and read back (screen kept as a fallback).
_ppp_svc = guest_text(ppp_saved, '/root/ppp-svc')  # A2-1643: /var/run is tmpfs
check("service: unknown service 'pppnetd'" in sc or
      any("service: unknown service 'pppnetd'" in l for l in _ppp_svc),
      'pppnetd is not a service (it is started by hand): service has no pppnetd to start',
      _ppp_svc or sc)
check(bytes([0xC0, 0x21, 0x02, 0x37]) in wire,
      'pppnetd reads the line: the peer\'s Configure-Request (id $37) is answered with a Configure-Ack', sc)
sane(st, sc, 'pppnetd')

# fsck (A2-924) had a 1,115-byte main() frame (the superblock rewrite buffer, inlined)
# and 14 bytes of room, and recursed one 244-byte frame per directory level with no
# room at all. Two small Minix images ride on the card: a chain of 16 directories
# (the deepest this fsck walks) and one of 17 (it reports that, and never repairs it).
def deep_image(n):
    img = os.path.join(W, 'deep%d.img' % n)
    if os.path.exists(img):
        os.remove(img)
    subprocess.run([A2M, 'mkfs', '-2', '-n', '30', '-i', '64', '-z', '160', img],
                   check=True, capture_output=True)
    path = ''
    for _ in range(n):
        path += '/d'
        subprocess.run([A2M, 'mkdir', img, path], check=True, capture_output=True)
    return img


disk = os.path.join(W, 'fsck.hdv')
shutil.copyfile(IMAGE, disk)
imgs = {n: deep_image(n) for n in (16, 17)}
for n, img in imgs.items():
    subprocess.run([A2M, 'put', disk, img, '/root/deep%d.img' % n],
                   check=True, capture_output=True)
# the screen holds the last 24 lines, so the read-only runs and the -p runs are two boots
st, sc = run(disk, *steps(
    'fsck /root/deep16.img; echo "rc=$?"',
    'fsck /root/deep17.img; echo "rc=$?"'))
rcs = [l.strip() for l in sc if re.fullmatch(r'\s*rc=\d+', l)]
check(any(re.fullmatch(r'/root/deep16.img: clean, 17 inodes, 17 zones used, s_state=1', l.strip()) for l in sc),
      'fsck walks 16 nested directories and counts every inode and zone', sc)
check(rcs[:1] == ['rc=0'], 'and exits 0', sc)
check(any('fsck: directory chain too deep for this fsck' in l for l in sc)
      and any(re.search(r'/root/deep17.img: \d+ problem\(s\) found', l) for l in sc)
      and rcs[1:2] == ['rc=4'],
      'a 17th level is reported (its own fault class, with the count and bitmap '
      'mismatches that not walking it leaves) and exits 4', sc)
sane(st, sc, 'fsck')
st2, sc2 = run(disk, *steps(
    'fsck -p /root/deep17.img; echo "rc=$?"',
    'fsck -p /root/deep16.img; echo "rc=$?"',
    'fsck /nonexistent; echo "rc=$?"'))
rcs = [l.strip() for l in sc2 if re.fullmatch(r'\s*rc=\d+', l)]
check(any('fsck: directory chain too deep for this fsck' in l for l in sc2)
      and any('unrepairable (no changes marked clean)' in l for l in sc2) and rcs[:1] == ['rc=4'],
      'fsck -p on it fails closed: unrepairable, exit 4', sc2)
check(any(l.strip() == '/root/deep16.img: clean' for l in sc2) and rcs[1:2] == ['rc=0'],
      'fsck -p on the clean 16-deep chain: clean, exit 0', sc2)
check(rcs[2:3] == ['rc=8'], 'fsck on a missing image exits 8', sc2)
for n, img in imgs.items():
    now = subprocess.run([A2M, 'cat', disk, '/root/deep%d.img' % n], capture_output=True).stdout
    check(now == open(img, 'rb').read(),
          'deep%d.img is byte-identical after fsck and fsck -p (no writes)' % n)
sane(st2, sc2, 'fsck -p')

print('options and shutdown')
st, sc = run(os.path.join(W, 'cols40.hdv'), '--until', PROMPT)
check(st['cols'] == '40', 'cols=40 survives /etc/rc', sc)
st, sc = run(IMAGE, '--reboot', '--settle', '150000000', '--on', PROMPT,
             'echo kept >/root/k; bye\\r', '--on', PROMPT,
             'cat /root/k; echo E""ND1\\r', '--until', 'END1')
# A2-1860: the rebooted card proves itself with the motd banner and a live
# prompt as well as its [ OK ] line (robust to a screen clear before motd).
check(st['rebooted'] == '1' and 'kept' in sc and
      '[ OK ] Starting /bin/msh' in sc and
      any('booted directly: no ProDOS' in l for l in sc) and
      any(l.strip().startswith(PROMPTS) for l in sc) and
      not any('for ProDOS' in l for l in sc),
      'bye boots the card again into msh; the file is still there', sc)

print('check-direct-workstation: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
