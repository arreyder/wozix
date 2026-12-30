#!/usr/bin/env python3
"""A2-929: the boot-time micro-drivers (/lib/drv/*.drv), through the real boot.

usage: check-direct-drv.py SIM CARDROM WORKDIR IMAGE ROOT

SIM is os/maux/a2boot/test/sim.c built, CARDROM os/maux/direct/test/sp.S, IMAGE a
workstation card (it has /lib/drv/nsc.drv). Every case boots a copy of the card in
the CPU harness, with or without a No-Slot Clock (sim --nsc: a DS1216E that must be
read the way the chip wants it), and reads what the loader wrote to /var/log/dmesg
and what is in the language card afterwards (sim --lc).

  the clock      read at boot, in 24- and 12-hour mode: the boot log, `date`, the time
                 files get; interrupts masked at every access to the chip; no chip, no
                 change; the second boot after `bye`
  nodrv=         nodrv=nsc, nodrv=all (the chip is never read), and the words that
                 look like it but are not (nodrv=ns, nodrv=nscx, xnodrv=nsc)
  the loader     thirteen bad files, each refused with its code and nothing
                 copied, a good driver after them still loads; a driver that is not
                 resident gives its place back, a resident one keeps it, an overlap is
                 refused; an RTC driver other than nsc sets the clock; a failing init;
                 names that are not *.drv; the 12 entries of the first block
"""
import calendar
import os
import re
import resource
import shutil
import struct
import subprocess
import sys

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:6]
A2M = os.path.join(ROOT, 'build/tools/a2minix')
CC65 = os.path.join(ROOT, 'toolchains/.install/cc65/bin')
DRVDIR = os.path.join(ROOT, 'os/maux/direct/drv')
PROMPT = 'a2e0$'  # A2-1814: /etc/profile PS1
fails = []
os.makedirs(W, exist_ok=True)


def check(ok, what, detail=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in detail:
            if line:
                print('      | ' + str(line))


def a2m(*args, data=None):
    """a2minix, with the file size capped (a bad put once made a 3 TB sparse file)."""
    def limit():
        resource.setrlimit(resource.RLIMIT_FSIZE, (24 << 20, 24 << 20))
    return subprocess.run([A2M, *args], capture_output=True, input=data, preexec_fn=limit)


def a2m_ok(*args, data=None):
    r = a2m(*args, data=data)
    if r.returncode:
        raise SystemExit('a2minix %s: %s' % (' '.join(args), r.stderr.decode()))
    return r.stdout


def drv_file(name, blob):
    path = os.path.join(W, 'src-' + name)
    with open(path, 'wb') as f:
        f.write(blob)
    return path


def put(disk, name, blob):
    a2m_ok('put', disk, drv_file(name, blob), '/lib/drv/' + name, '--mode', '0644')


def header(load=0xE200, size=None, init=None, flags=0, typ=0, magic=b'A2DV', ver=1,
          name=b'x', body=b''):
    """A .drv file: the 24-byte header and a body."""
    total = 24 + len(body)
    size = total if size is None else size
    init = load + 24 if init is None else init
    return (magic + bytes([ver, flags, typ, 0]) + struct.pack('<HHHH', load, size, init, 0)
            + name.ljust(8, b'\0') + body)


def assemble(name, load, flags, typ, text, fail=False, secs=None):
    """A tiny driver from the same header macro, linked at `load`: its init counts in its
    own image (so the card is writable), and returns `text` (after `secs` for an RTC)."""
    src = os.path.join(W, name + '.s')
    with open(src, 'w') as f:
        f.write('''        .setcpu "65C02"
        .include "drv.inc"
        .segment "CODE"
        drv_header "%s", %d, %d, init, 0
init:   inc count
        lda #<res
        ldx #>res
        %s
        rts
count:  .byte 0
res:    %s
        .byte "%s", 0
drv_end:
''' % (name[:7], typ, flags, 'sec' if fail else 'clc',
       '.dword %d' % secs if secs is not None else '', text))
    cfg = os.path.join(W, name + '.cfg')
    with open(cfg, 'w') as f:
        f.write('MEMORY { DRV: start = $%04X, size = $0800, file = %%O; }\n'
                'SEGMENTS { CODE: load = DRV, type = ro; }\n' % load)
    obj = os.path.join(W, name + '.o')
    out = os.path.join(W, name + '.drv')
    subprocess.run([os.path.join(CC65, 'ca65'), '--cpu', '65C02', '-I', DRVDIR, '-o', obj, src],
                   check=True)
    subprocess.run([os.path.join(CC65, 'ld65'), '-C', cfg, '-o', out, obj], check=True)
    return open(out, 'rb').read()


def text_of(raw):
    return ''.join('\n' if (b & 0x7F) == 0x0D else chr(b & 0x7F) for b in raw)


def boot(label, mutate=None, cmdline=None, nsc=None, h12=False, steps=None, extra=(), until=None):
    """One boot of a copy of the card. Returns (dmesg lines, sim output lines, screen, lc)."""
    disk = os.path.join(W, label + '.hdv')
    shutil.copyfile(IMAGE, disk)
    if cmdline is not None:
        a2m_ok('put', disk, drv_file(label + '.cmdline', cmdline.encode() + b'\n'), '/boot/cmdline')
    if mutate:
        mutate(disk)
    boot_sector = os.path.join(W, label + '.boot')
    with open(disk, 'rb') as f, open(boot_sector, 'wb') as g:
        g.write(f.read(512))
    save = os.path.join(W, label + '.save')
    lc = os.path.join(W, label + '.lc')
    args = [SIM, boot_sector, ROM, disk, '--mockingboard', '--settle', '12000000',
            '--max', '1500000000', '--dumplc', lc, '--save', save]
    if nsc:
        args += ['--nsc', nsc] + (['--nsc-12h'] if h12 else [])
    args += list(extra)
    if steps:
        for i, c in enumerate(steps, 1):
            args += ['--on', PROMPT if i == 1 else 'END%d' % (i - 1), c + '; echo E""ND%d\\r' % i]
        args += ['--until', 'END%d' % len(steps)]
    else:
        args += ['--until', until or PROMPT]
    r = subprocess.run(args, capture_output=True, timeout=600)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-300:])
    log = text_of(a2m_ok('cat', save, '/var/log/dmesg')).split('\n')
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)
    nscline = re.search(r'(?m)^NSC (.*)$', out)
    stats = dict(re.findall(r'(\w+)=(\d+)', nscline[1])) if nscline else {}
    stats = {k: int(v) for k, v in stats.items()}
    lcdata = open(lc, 'rb').read()
    return {'log': log, 'screen': screen, 'nsc': stats, 'lc': lcdata, 'save': save,
            'drv': [l for l in log if 'Driver ' in l]}


def date_shows(screen, want):
    """A2-1720: the A2-1637 C date prints "YYYY-MM-DD HH:MM ZONE" and, since
    it opens /etc/rc.conf for TZ first, reads the clock after that file call
    has refreshed the Global Page -- so the minute may be one past the boot
    reading (the release date showed the stale snapshot).  Accept WANT or
    the next minute, with or without a trailing zone abbreviation."""
    t0 = calendar.timegm(__import__('time').strptime(want, '%Y-%m-%d %H:%M'))
    ok = {__import__('time').strftime('%Y-%m-%d %H:%M', __import__('time').gmtime(t0 + d))
          for d in (0, 60)}
    for l in screen:
        f = l.strip().split()
        if len(f) >= 2 and ' '.join(f[:2]) in ok and len(f) <= 3:
            return True
    return False


def no_clock_shown(screen):
    """The release date said "no valid clock reading"; the C date says
    "date: no clock" (A2-1637)."""
    return any('no valid clock reading' in l or l.strip() == 'date: no clock' for l in screen)


def epoch(s):
    return calendar.timegm(__import__('time').strptime(s, '%Y-%m-%d %H:%M:%S'))


def mtime_of(save, path):
    out = a2m_ok('stat', save, path).decode()
    return int(re.search(r'atime: (\d+)', out)[1])


# ---------------------------------------------------------------------------- the clock
print('the No-Slot Clock, read at boot')
# /root, not /tmp (A2-1044): /tmp is Bank 58 tmpfs on the workstation
# card, so the stamp would never reach the saved Minix image whose
# inode time this check reads.
r = boot('nsc24', nsc='2026-12-12 14:03:05', steps=['date', 'echo >/root/stamp', 'ls -l /root/stamp'])
check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 2026-12-12 14:03:05'],
      'the boot log says what it read: [ OK ] Driver nsc: No-Slot Clock 2026-12-12 14:03:05', r['log'])
check(date_shows(r['screen'], '2026-12-12 14:03'),
      'date shows that time (the Global Page has the minute)', r['screen'])
want = epoch('2026-12-12 14:03:05')
at = mtime_of(r['save'], '/root/stamp')
check(want <= at <= want + 120, 'a file made after it carries it (%d, boot read %d)' % (at, want))
check(want <= mtime_of(r['save'], '/var/log/dmesg') <= want + 120,
      'and so does /var/log/dmesg, written while the kernel started')
want_lc = open(os.path.join(ROOT, 'build/direct/obj/copyin.lc'), 'rb').read()
diff = [i for i in range(len(want_lc)) if r['lc'][i] != want_lc[i]]
check(len(diff) <= 16 and all(want_lc[i] == 0 for i in diff),
      'COPYIN_LC ($E000-$E0BF, A2-909) is where __init put it and the driver arena starts above it '
      '(%d operand bytes patched since)' % len(diff))
n = r['nsc']
check(n.get('pattern') == 64 and n.get('data') == 64 and n.get('miss') == 0,
      'the chip saw its 64 pattern bits, answered 64 data bits, missed none', [n])
check(n.get('irqopen') == 0, 'interrupts were masked at every access to the chip', [n])
check(n.get('c3rom') == 0 and n.get('cxrom') == 0, 'SLOTC3ROM and INTCXROM as they were', [n])
check(r['lc'][0x200:0x218] == open(os.path.join(ROOT, 'build/workstation/drv/nsc.drv'), 'rb').read()[:24],
      'nsc.drv was copied to $E200 in the language card (header intact)')

r = boot('nsc12', nsc='2026-07-04 22:15:10', h12=True, steps=['date'])
check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 2026-07-04 22:15:10'] and
      date_shows(r['screen'], '2026-07-04 22:15'),
      '12-hour mode, PM: 22:15:10 read, logged and set', r['drv'] + r['screen'])
r = boot('nsc12am', nsc='2026-01-01 00:00:09', h12=True, steps=['date'])
check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 2026-01-01 00:00:09'],
      '12-hour mode, 12 AM is hour 0', r['drv'])
r = boot('nsc70', nsc='1999-12-31 23:58:10', steps=['date'])
check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 1999-12-31 23:58:10'] and
      date_shows(r['screen'], '1999-12-31 23:58'),
      'a 1999 date (the year byte 99 is 1999)', r['drv'] + r['screen'])

r = boot('nochip', steps=['date'])
check(r['drv'] == ['[ OK ] Driver nsc: no clock found'],
      'no chip: the boot log says so and boots on', r['log'])
check(no_clock_shown(r['screen']) and mtime_of(r['save'], '/var/log/dmesg') == 0,
      'no chip: the clock is not set (date has no reading, files have time 0)', r['screen'])
check(r['lc'][0x200:0x218] == open(os.path.join(ROOT, 'build/workstation/drv/nsc.drv'), 'rb').read()[:24],
      'no chip: the driver still ran (its image is in the card)')

disk_after = None
r = boot('reboot', nsc='2026-12-12 14:03:05', until='END1',
         extra=['--reboot', '--on', PROMPT, 'bye\\r', '--on', PROMPT, 'date; echo E""ND1\\r'])
# bye reboots; the second boot reaches the prompt again and wrote a new dmesg
check(date_shows(r['screen'], '2026-12-12 14:03'), 'and date shows it again', r['screen'])
check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 2026-12-12 14:03:05'],
      'after bye the cold start loads the driver again and sets the clock again', r['log'])

# ---------------------------------------------------------------------------- nodrv=
print('nodrv= on the command line')
for label, cmd, loaded in (
        ('nodrv_nsc', 'nodrv=nsc', False), ('nodrv_all', 'nodrv=all', False),
        ('nodrv_quiet', 'quiet nodrv=other nodrv=nsc cols=80', False),
        ('nodrv_ns', 'nodrv=ns', True), ('nodrv_nscx', 'nodrv=nscx', True),
        ('nodrv_nsc2', 'nodrv=nsc2 nodrv=all', False),
        ('nodrv_empty', 'nodrv=', True), ('nodrv_none', 'quiet', True)):
    r = boot(label, cmdline=cmd, nsc='2026-12-12 14:03:05')
    n = r['nsc']
    if loaded:
        check(r['drv'] == ['[ OK ] Driver nsc: No-Slot Clock 2026-12-12 14:03:05'] and n.get('data') == 64,
              '"%s": nsc loads and reads the chip' % cmd, r['drv'] or r['log'])
    else:
        check(r['drv'] == ['[ OK ] Driver nsc: off'] and n.get('data') == 0 and n.get('pattern') == 0,
              '"%s": nsc is not opened, the chip is never read' % cmd, [r['drv'], n])
        check(r['lc'][0x200:0x218] != open(os.path.join(ROOT, 'build/workstation/drv/nsc.drv'), 'rb').read()[:24],
              '"%s": and nothing is copied to the card' % cmd)
# quiet hides the boot messages on the screen, not the log; a2boot does not call nodrv= a typo
r = boot('nodrv_typo', cmdline='nodrv=nsc')
check(not any('unknown words' in l for l in r['screen']), 'a2boot does not report nodrv=nsc as an unknown word', r['screen'])

# ---------------------------------------------------------------------------- the loader
print('the loader: files it must refuse')
good_body = b'\x60' * 40                # an RTS and more RTSes: init is at $E018


def refused(label, files, codes):
    """files: [(name, blob)]; codes: the expected `refused N` of each, in order."""
    def mutate(disk):
        for name, blob in files:
            put(disk, name, blob)
    r = boot(label, mutate=mutate, nsc='2026-12-12 14:03:05')
    got = [l for l in r['drv'] if 'refused' in l]
    want = ['[FAIL] Driver %s: refused %d' % (name[:-4], code)
            for (name, _), code in zip(files, codes)]
    # sorted by path, so "a_" before "nsc"; the log keeps directory order
    check(got == want, '%s' % label, [r['drv'], want])
    check(any('No-Slot Clock 2026-12-12 14:03:05' in l for l in r['drv']),
          '%s: nsc, after them, still loads' % label, r['drv'])
    return r


r = refused('bad1', [('bm.drv', header(magic=b'A2DX', body=good_body)),
                     ('bv.drv', header(ver=2, body=good_body)),
                     ('bt.drv', b'A2DV\x01\0\0\0')], [2, 2, 2])
check(r['lc'][0x200:0x204] != b'A2DX', 'bad magic: not copied to the card')
refused('bad2', [('bs.drv', header(size=600, body=good_body)),
                 ('bl.drv', header(load=0xD000, body=good_body)),
                 ('bh.drv', header(load=0xFE00, size=1000, init=0xFE18, body=good_body[:40]))],
        [3, 1, 1])
refused('bad3', [('ba.drv', header(load=0xE280, body=good_body)),
                 ('bi.drv', header(init=0xE500, body=good_body)),
                 ('bz.drv', header(size=0, body=good_body))], [2, 2, 2])
os.makedirs(os.path.join(W, 'x'), exist_ok=True)


def mk_dir_and_empty(disk):
    a2m_ok('mkdir', disk, '/lib/drv/bd.drv')
    put(disk, 'be.drv', b'')
    put(disk, 'bw.drv', header(size=0x3000, body=good_body))


refused('bad6', [('bc.drv', header(load=0xE000, body=good_body)),
                 ('bu.drv', header(load=0xE100, body=good_body))], [1, 1])  # resident LC pages
refused('bad5', [('bx.drv', header(size=0xFFFF, body=good_body))], [2])   # 256 pages: wraps to 0
r = boot('bad4', mutate=mk_dir_and_empty, nsc='2026-12-12 14:03:05')
want = ['[FAIL] Driver be: refused 4', '[FAIL] Driver bw: refused 1',
        '[FAIL] Driver bd: refused 2']
got = sorted(l for l in r['drv'] if 'refused' in l)
check(got == sorted(want), 'an empty file (4), a size past the arena (1), a directory named x.drv (2)', [r['drv'], want])
check(any('No-Slot Clock 2026-12-12 14:03:05' in l for l in r['drv']), 'bad4: nsc, after them, still loads', r['drv'])

print('the loader: what stays and what goes')
files = {
    'a1.drv': assemble('a1', 0xE200, 0, 0, 'one'),
    'b1.drv': assemble('b1', 0xE200, 1, 0, 'stays'),
    'c1.drv': assemble('c1', 0xE200, 1, 0, 'overlaps'),
    'd1.drv': assemble('d1', 0xE300, 1, 0, 'above'),
    'e1.drv': assemble('e1', 0xE400, 0, 0, 'it failed', fail=True),
}


def stack(disk):
    for name, blob in files.items():
        put(disk, name, blob)


r = boot('stack', mutate=stack, nsc='2026-12-12 14:03:05')
want = ['[ OK ] Driver a1: one', '[ OK ] Driver b1: stays',
        '[FAIL] Driver c1: refused 1', '[ OK ] Driver d1: above',
        '[FAIL] Driver e1: it failed']
check([l for l in r['drv'] if 'nsc' not in l] == want, 'one-shot, resident, an overlap refused, a second resident, a failing init', [r['drv'], want])
check(any('No-Slot Clock' in l for l in r['drv']), 'nsc, the first entry, loaded too', r['drv'])
b = files['b1.drv']
at_count = len(b) - len(b'stays\0') - 1             # init counts in its own image
check(r['lc'][0x200:0x200 + at_count] == b[:at_count], 'the resident driver is in the card at its address')
d = files['d1.drv']
at_d = len(d) - len(b'above\0') - 1
check(r['lc'][0x300:0x300 + at_d] == d[:at_d], 'and a second one above it')
# b_res ran and counted in its own image
check(r['lc'][0x200 + at_count] == 1 and r['lc'][0x300 + at_d] == 1,
      'init ran with the card writable (a counter in its own image is 1)')

print('the loader: an RTC driver that is not the nsc')
fake = assemble('r1', 0xE200, 0, 1, 'fake clock', secs=999999900)
r = boot('rtc', mutate=lambda disk: put(disk, 'r1.drv', fake), steps=['date'])
check(any('Driver r1: fake clock' in l for l in r['drv']), 'an RTC driver logs its own text', r['drv'])
check(date_shows(r['screen'], '2001-09-09 01:45'),
      'its seconds (999,999,900) set the clock: date shows 2001-09-09 01:45', r['screen'])
r = boot('rtc2', mutate=lambda disk: put(disk, 'r1.drv', fake), nsc='2026-12-12 14:03:05', steps=['date'])
check(date_shows(r['screen'], '2001-09-09 01:45'),
      'with the nsc as well, the later one in the directory (r1, after nsc) has the last word', r['screen'])
none = assemble('r0', 0xE200, 0, 1, 'zero secs', secs=0)
r = boot('rtc0', mutate=lambda disk: put(disk, 'r0.drv', none), steps=['date'])
check(no_clock_shown(r['screen']), 'an RTC driver with 0 seconds leaves the clock unset', r['screen'])

print('the loader: names, and the first block')
r = boot('names', mutate=lambda disk: (put(disk, 'README', b'not a driver\n'),
                                       put(disk, 'UPPER.DRV', header(body=good_body)),
                                       put(disk, 'drv', header(body=good_body)),
                                       put(disk, '.drv', header(body=good_body)),
                                       put(disk, 'x.drvx', header(body=good_body))))
check(r['drv'] == ['[ OK ] Driver nsc: no clock found'],
      'README, UPPER.DRV, drv, .drv, x.drvx are not drivers: only nsc is said', r['drv'])


def twelve(disk):
    nsc = a2m_ok('cat', disk, '/lib/drv/nsc.drv')
    a2m_ok('rm', disk, '/lib/drv/nsc.drv')
    for i in range(12):
        put(disk, 'a%02d.drv' % i, assemble('t%02d' % i, 0xE200, 0, 0, ''))
    put(disk, 'nsc.drv', nsc)


r = boot('twelve', mutate=twelve, nsc='2026-12-12 14:03:05', steps=['date'])
check(r['nsc'].get('data') == 0 and no_clock_shown(r['screen']),
      'with 12 drivers before it, the 13th entry (nsc) is not looked at: only the first block is read',
      [r['nsc'], r['screen'][-3:]])


def nolib(disk):
    for p in ('/lib/drv/nsc.drv',):
        a2m_ok('rm', disk, p)
    a2m_ok('rmdir', disk, '/lib/drv')
    a2m_ok('rmdir', disk, '/lib')


r = boot('nolib', mutate=nolib, nsc='2026-12-12 14:03:05')
check(r['drv'] == [] and r['nsc'].get('data') == 0 and any('Starting /bin/msh' in l for l in r['log']),
      'no /lib/drv at all: nothing said, boots as before', r['log'])

print('check-direct-drv: ' + ('FAIL' if fails else 'PASS'))
sys.exit(1 if fails else 0)
