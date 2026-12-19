#!/usr/bin/env python3
"""The installed CoGS driver and cogsctl on the real kernel, in sim.c's model of the card.

usage: check-cogs-boot.py sim sp.bin workdir image.hdv repo-root"""
import re
import shutil
import subprocess
import sys
from pathlib import Path

SIM, ROM, W, IMAGE, ROOT = sys.argv[1:]
W, ROOT = Path(W), Path(ROOT)
A2M = ROOT / 'build/tools/a2minix'
W.mkdir(parents=True, exist_ok=True)


def boot(name, slot=None, extra=(), cmdline=None, commands=(), other=()):
    disk = W / (name + '.hdv')
    bootfile, saved = W / (name + '.boot'), W / (name + '.save')
    shutil.copyfile(IMAGE, disk)
    if cmdline is not None:
        path = W / (name + '.txt')
        path.write_text(cmdline + '\n')
        subprocess.run([A2M, 'put', disk, path, '/boot/cmdline'], check=True, capture_output=True)
    bootfile.write_bytes(disk.read_bytes()[:512])
    args = [SIM, bootfile, ROM, disk, '--mockingboard', '--settle', '12000000',
            '--max', '3000000000', '--save', saved]
    if slot:
        args += ['--cogs', str(slot), *extra]
    args += other
    wait = 'a2e0$'  # A2-1814: /etc/profile PS1
    for i, command in enumerate(commands, 1):
        # A2-1633: pace the marker.  A command with a long output (cogsctl's
        # usage is ~300 bytes) can still be draining through the wrapper's
        # relay when the shell's next write (the marker) lands; the marker
        # then renders out of order and the wait chain stalls.  One second
        # is enough for the relay to drain and does not change what the
        # command itself proves.
        args += ['--on', wait, command + '; sleep 1; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    args += ['--until', wait]
    p = subprocess.run(args, capture_output=True, text=True, timeout=600, check=True)
    screen = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', p.stdout)
    io = re.search(r'(?m)^IO cogs pops=(\d+) empty=(\d+) pushes=(\d+) ctrl=(\d+)$', p.stdout)
    w5 = re.search(r'(?m)^IO w47 .* w5100 mr=\w\w ar=\w{4} reads=(\d+) writes=(\d+)$', p.stdout)
    raw = subprocess.run([A2M, 'cat', saved, '/var/log/dmesg'], capture_output=True, check=True).stdout
    log = ''.join('\n' if (b & 127) == 13 else chr(b & 127) for b in raw)
    assert any(wait in s for s in screen), (name, screen)
    disk.unlink()
    saved.unlink()
    if other:
        return screen, log, tuple(map(int, w5.groups()))
    return screen, log, tuple(map(int, io.groups())) if io else None


def has(screen, text):
    assert any(text in s for s in screen), (text, screen)


def has_wrapped(screen, text):
    """A2-1360: STATUS is one line (status_line, shared with `watch`) that the
    80-col screen wraps mid-token, so match against the joined rows."""
    assert text in ''.join(screen), (text, screen)


# Slot 5 is where the kernel's mouse probe writes $FF to +0 and reads it back after __init:
# cogsctl must still talk to the card. Events ahead of every reply are skipped.
sc, log, io = boot('cogs-slot5', slot=5, extra=['--cogs-events'], commands=('cogsctl',))
assert 'Driver cogs: CoGS slot 5 fw 1.36' in log, log
has(sc, 'slot 5 id a2 version 04 status 50 TX LINK rx 0 linkq 0')
has(sc, 'firmware 1.36 protocol 4 capabilities ff')
has(sc, 'link up ip 10.42.0.7 rssi -48 heap 312 KB sockets 1')
has_wrapped(sc, 'temp 31.5 C')
has_wrapped(sc, 'supply 5012 mV uptime 3600 s')
assert io == (88, 1, 19, 4), io  # probe read + boot timesync TIME txn (A2-1492 lease now opens) + cogsctl resync

sc, log, io = boot('cogs-cmd', slot=5, commands=(
    'cogsctl cmd 30 de ad be ef',
    'cogsctl cmd 7e; echo rc=$?',
    'cogsctl resync; cogsctl ping'))
has(sc, 'reply b0, 4 bytes, 0 frames skipped')
has(sc, 'de ad be ef')
has(sc, 'cogsctl: the card refused the command, code 11')
has(sc, 'rc=1')
has(sc, 'resynchronized')
has(sc, 'firmware 1.36')
assert io[1] == 1, io

sc, log, io = boot('cogs-args', slot=2, commands=(
    'cogsctl --slot 9; echo rc=$?',
    'cogsctl bogus; echo rc=$?',
    'cogsctl cmd 80; echo rc=$?',
    'cogsctl --slot 4; echo rc=$?',
    'cogsctl regs; echo rc=$?'))
assert 'Driver cogs: CoGS slot 2 fw 1.36' in log, log
has(sc, 'cogsctl: slot must be 1..7')
has(sc, 'usage: cogsctl')
has(sc, 'cmd takes an opcode')
has(sc, 'cogsctl: no CoGS found')
has(sc, 'slot 2 id a2 version 04')
assert sum(s.strip() == 'rc=2' for s in sc) == 3 and sum(s.strip() == 'rc=1' for s in sc) == 1, sc
assert io == (37, 0, 12, 2), io  # __init PING + boot timesync TIME txn; cogsctl usage paths touch no FIFO

# Slot 3 has no ROM to see, and on the owner's bench holds the Uthernet II: a CoGS there is
# found, and w5100.drv, which probes slot 3 first, writes nothing to its CONTROL register.
sc, log, io = boot('cogs-slot3', slot=3, commands=('cogsctl ping',))
assert 'Driver w5100: no W5100 found' in log, log
assert 'Driver cogs: CoGS slot 3 fw 1.36' in log, log
has(sc, 'firmware 1.36')
assert io == (44, 0, 15, 4), io  # boot timesync flush (2) + cogsctl resync (2)

sc, log, io = boot('cogs-off', slot=2, cmdline='nodrv=cogs')
assert 'Driver cogs: off' in log, log
assert 'Driver w5100: no W5100 found' in log, log
assert io == (0, 0, 0, 0), io

# A Uthernet II in slot 3, as on the bench: looking for a CoGS there reads one register (the
# W5100's address high byte, no side effect) and writes none.
sc, log, w5 = boot('cogs-w5100', cmdline='nodrv=w5100', other=['--w5100', '3', '03', '1234'])
assert 'Driver w5100: off' in log and 'Driver cogs: no CoGS found' in log, log
assert w5 == (1, 0), w5

sc, log, _ = boot('cogs-absent', commands=('cogsctl; echo rc=$?',))
assert 'Driver cogs: no CoGS found' in log, log
has(sc, 'cogsctl: no CoGS found')
has(sc, 'rc=1')
# A2-1492: the FIFO lease on the tmpfs /var/run. The old mkdir lease
# could never succeed there (tmpfs creates no directories), so every
# cogs_aq session failed to open; the lease is now an O_EXCL file.
lease_img = W / 'cogs-lease.hdv'
shutil.copyfile(IMAGE, lease_img)
subprocess.run([ROOT / 'sdk/maux/bin/mos-maux-clang', '-Os', '-o', W / 'coglease',
                ROOT / 'os/maux/direct/test/coglease.c'], check=True)
subprocess.run([A2M, 'put', lease_img, W / 'coglease', '/bin/coglease',
                '--mode', '755', '--gid', '2048'], check=True)
IMAGE = lease_img
sc, log, io = boot('cogs-lease-run', slot=5, commands=('coglease 5',))
has(sc, 'LEASE-OPEN1')
has(sc, 'LEASE-BUSY-OK')
has(sc, 'LEASE-REOPEN-OK')
has(sc, 'LEASE-OK')

print('check-cogs-boot: PASS (slots 2/3/5, the slot 5 stray write, commands, opt-out, absence, tmpfs lease)')
