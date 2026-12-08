#!/usr/bin/env python3
"""A2-625: host check of a maux-minix-rw run's Minix unit 2.

Usage: check-minix-rw-run.py RUN_DIR [--a2minix PATH] [--sh PRODOS_SH_FILE]

Extracts unit 2 (card block 65536, the size of build/maux-vfs/minix-before.po)
from RUN_DIR/disk.hdv, then requires:
  - a2minix fsck clean and /sbin/fsck.minix -f clean;
  - /HELLO == echo's "trunc" line, high-bit ASCII + CR (the redirect
    truncated and rewrote it);
  - /SH.CP == the ProDOS /bin/sh bytes (cp from ProDOS, --sh or the
    copy a2minix reads from the run's unit 1 is not needed: cksum on screen
    is checked by the a2test case; here the size and host cksum are);
  - /NEW absent (rm), and /BIN/MID.BIN unchanged (10240 B, host cksum).
Prints one line per check and "check-minix-rw: PASS|FAIL".
"""
import argparse, os, subprocess, sys, zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ap = argparse.ArgumentParser()
ap.add_argument('run')
ap.add_argument('--a2minix', default=os.environ.get('A2MINIX', os.path.join(ROOT, '..', 'a2-587-vfs', 'build', 'm7e2e', 'a2minix')))
ap.add_argument('--before', default=os.path.join(ROOT, 'build', 'maux-vfs', 'minix-before.po'))
a = ap.parse_args()

def posix_cksum(b):
    # POSIX cksum: CRC-32/CKSUM over the data then the length bytes
    crc = 0
    tab = []
    for i in range(256):
        c = i << 24
        for _ in range(8):
            c = ((c << 1) ^ 0x04C11DB7) if c & 0x80000000 else (c << 1)
        tab.append(c & 0xFFFFFFFF)
    def feed(crc, byte):
        return ((crc << 8) & 0xFFFFFFFF) ^ tab[((crc >> 24) ^ byte) & 0xFF]
    for x in b:
        crc = feed(crc, x)
    n = len(b)
    while n:
        crc = feed(crc, n & 0xFF)
        n >>= 8
    return (~crc) & 0xFFFFFFFF

size = os.path.getsize(a.before)
unit2 = os.path.join(a.run, 'unit2-after.po')
with open(os.path.join(a.run, 'disk.hdv'), 'rb') as f:
    f.seek(65536 * 512)
    data = f.read(size)
open(unit2, 'wb').write(data)
bad = []

def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    return p.returncode, (p.stdout + p.stderr).strip()

rc, out = run([a.a2minix, 'fsck', unit2])
print(f'a2minix fsck rc={rc}: {out.splitlines()[-1] if out else ""}')
if rc:
    bad.append('a2minix fsck not clean')
rc, out = run(['/sbin/fsck.minix', '-f', unit2])
print(f'fsck.minix -f rc={rc}')
if rc:
    bad.append('fsck.minix -f not clean:\n' + out)

def cat(path):
    p = subprocess.run([a.a2minix, 'cat', unit2, path], capture_output=True)
    return p.returncode, p.stdout

rc, b = cat('/HELLO')
print(f'/HELLO rc={rc} bytes={b!r}')
# maux text files are high-bit ASCII with CR line ends (echo's own bytes)
if rc or b != bytes(c | 0x80 for c in b'trunc\r'):
    bad.append('/HELLO is not echo\'s "trunc" (high-bit, CR)')
rc, b = cat('/SH.CP')
print(f'/SH.CP rc={rc} {posix_cksum(b)} {len(b)}')
if rc or (posix_cksum(b), len(b)) != (1483591091, 37647):
    bad.append('/SH.CP is not /bin/sh (want 1483591091 37647)')
rc, b = cat('/NEW')
print(f'/NEW rc={rc} (want absent)')
if rc == 0:
    bad.append('/NEW still exists after rm')
rc, b = cat('/BIN/MID.BIN')
print(f'/BIN/MID.BIN rc={rc} {posix_cksum(b)} {len(b)}')
if rc or (posix_cksum(b), len(b)) != (3071606712, 10240):
    bad.append('/BIN/MID.BIN changed')
for x in bad:
    print('FAIL:', x)
print('check-minix-rw: ' + ('PASS' if not bad else 'FAIL'))
sys.exit(1 if bad else 0)
