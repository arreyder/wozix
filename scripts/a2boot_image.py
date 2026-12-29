#!/usr/bin/env python3
"""A2-878: build a bootable Minix v2 volume for a2boot.

The volume is an ordinary Minix v2 file system (30-character names, 1 KiB
zones). Stage 1 goes in the boot block. Stage 2 is the file /boot/a2boot;
stage 1 is given the sectors it occupies, so replacing that file means
installing again (this script's `install`).

  a2boot_image.py build --a2minix BIN --stage1 F --stage2 F --out IMG
                        --kernel F [--old F] [--wozix128 F] [--cmdline TEXT]
                        [--zones N]
  a2boot_image.py install --stage1 F --image IMG
  a2boot_image.py kernel --out F --entry ADDR SEGMENT...
      SEGMENT is main:ADDR:FILE, auxN:ADDR:FILE, top1/top2/kext:ADDR:FILE
      (version-3/4 top-relative: top1 the VFS, top2 the tmpfs, kext the
      dedicated kernel bank banks-4; tmpfs must be last unless followed by
      kext, and kext must be last) or lcb1:ADDR:FILE (Apple LC bank 1,
      $D000-$DFFF; makes the image version 2)
"""
import argparse
import os
import struct
import subprocess
import sys
import tempfile

SECTOR, ZONE = 512, 1024
MARK = b'S2@'
MAX_SECTORS = 17          # 8.5 KiB of stage 2
EXTENTS = 3


def die(msg):
    raise SystemExit('a2boot_image: ' + msg)


# ---------------------------------------------------------------- reading Minix
class Minix:
    def __init__(self, data):
        self.d = data
        sb = data[ZONE:ZONE + 24]
        (self.ninodes, _, self.imap, self.zmap, _, logz, _, magic) = \
            struct.unpack('<HHHHHHIH', sb[:18])
        if magic not in (0x2468, 0x2478) or logz:
            die('not a Minix v2 volume with 1 KiB zones')
        self.entry = 16 if magic == 0x2468 else 32
        self.itab = (2 + self.imap + self.zmap) * ZONE

    def inode(self, n):
        raw = self.d[self.itab + (n - 1) * 64:self.itab + n * 64]
        size = struct.unpack_from('<I', raw, 8)[0]
        return size, list(struct.unpack_from('<10I', raw, 24))

    def zones(self, n):
        """Data zone numbers of inode n, in file order."""
        size, z = self.inode(n)
        count = (size + ZONE - 1) // ZONE
        out = z[:min(count, 7)]
        if count > 7:
            ind = z[7] * ZONE
            out += struct.unpack_from('<%dI' % min(count - 7, 256), self.d, ind)
        if len(out) != count or 0 in out:
            die('inode %d is sparse or too large' % n)
        return size, out

    def lookup(self, path):
        ino = 1
        for part in path.strip('/').split('/'):
            size, zones = self.zones(ino)
            blob = b''.join(self.d[z * ZONE:(z + 1) * ZONE] for z in zones)[:size]
            for at in range(0, len(blob), self.entry):
                child = struct.unpack_from('<H', blob, at)[0]
                name = blob[at + 2:at + self.entry].split(b'\0')[0]
                if child and name == part.encode():
                    ino = child
                    break
            else:
                die(path + ' is not on the volume')
        return ino


def runs(sectors):
    """[(start, count)] covering the sectors in order."""
    out = []
    for s in sectors:
        if out and out[-1][0] + out[-1][1] == s:
            out[-1][1] += 1
        else:
            out.append([s, 1])
    return out


def install(stage1, image):
    """Point stage 1 at /boot/a2boot and write it to the boot block."""
    data = bytearray(open(image, 'rb').read())
    fs = Minix(data)
    size, zones = fs.zones(fs.lookup('/boot/a2boot'))
    count = (size + SECTOR - 1) // SECTOR
    if not 0 < count <= MAX_SECTORS:
        die('/boot/a2boot is %d bytes; 1..%d fit' % (size, MAX_SECTORS * SECTOR))
    if data[zones[0] * ZONE:zones[0] * ZONE + 4] != b'A2S2':
        die('/boot/a2boot is not a stage 2')
    sectors = [z * 2 + h for z in zones for h in (0, 1)][:count]
    table = runs(sectors)
    if len(table) > EXTENTS:
        die('/boot/a2boot is in %d pieces; stage 1 follows %d (copy it onto '
            'a volume with free space in a row)' % (len(table), EXTENTS))
    boot = bytearray(open(stage1, 'rb').read())
    if len(boot) > SECTOR:
        die('stage 1 is %d bytes' % len(boot))
    boot += bytes(SECTOR - len(boot))
    at = boot.find(MARK)
    if at < 0 or boot.find(MARK, at + 1) >= 0:
        die('stage 1 has no single patch mark')
    at += len(MARK)
    for i in range(EXTENTS):
        start, n = table[i] if i < len(table) else (0, 0)
        boot[at + 4 * i:at + 4 * i + 4] = struct.pack('<I', start)[:3] + bytes([n])
    data[:SECTOR] = boot
    with open(image, 'wb') as f:
        f.write(data)
    return table


# ---------------------------------------------------------------- kernel image
def kernel(out, entry, segments):
    """segments: [(type, bank, addr, bytes)]; type 3 = a top-relative aux
    segment (1 the VFS, 2 the tmpfs); type 4 = the version-4 top-relative
    dedicated kernel bank (bank byte 3 in the image)."""
    if not 0 < len(segments) <= 12:
        die('1 to 12 segments')
    top1 = [i for i, s in enumerate(segments) if s[0] == 3 and s[1] == 1]
    top2 = [i for i, s in enumerate(segments) if s[0] == 3 and s[1] == 2]
    kext = [i for i, s in enumerate(segments) if s[0] == 4]
    if len(top1) > 1 or len(top2) > 1 or len(kext) > 1 or \
       any(s[0] == 3 and s[1] not in (1, 2) for s in segments):
        die('top-relative aux segments: at most one VFS, tmpfs and kext')
    last_tmpfs = len(segments) - 1 - (1 if kext else 0)
    if top2 and top2[0] != last_tmpfs:
        die('tmpfs must be last (or just before the kext segment)')
    if kext and kext[0] != len(segments) - 1:
        die('kext must be the last segment')
    # Version 4 carries the dedicated kernel bank; version 3 the top-relative
    # VFS/tmpfs; version 2 an LC bank 1 segment; version 1 none, and it stays
    # loadable by an old stage 2 (the /boot/maux.old rollback).
    version = 4 if kext else \
              3 if any(kind == 3 for kind, _, _, _ in segments) else \
              2 if any(kind == 2 for kind, _, _, _ in segments) else 1
    head = bytearray(SECTOR)
    head[0:4] = b'A2K1'
    head[4] = version
    head[5] = len(segments)
    struct.pack_into('<H', head, 6, entry)
    body = bytearray()
    for i, (kind, bank, addr, blob) in enumerate(segments):
        if kind in (3, 4):
            kind = 1                 # on the image: an aux segment
        lo, hi = (0xD000, 0xE000) if kind == 2 else (0, 0xC000)
        if not blob or addr < lo or addr + len(blob) > hi:
            die('segment %d does not fit' % i)
        struct.pack_into('<BBHHH', head, 16 + 8 * i, kind, bank, addr,
                         len(blob), 0)
        body += blob + bytes(-len(blob) % SECTOR)
    with open(out, 'wb') as f:
        f.write(head + body)


def segment(spec):
    try:
        where, addr, path = spec.split(':', 2)
        if where == 'main':
            kind, bank = 0, 0
        elif where.startswith('aux'):
            kind, bank = 1, int(where[3:])
        elif where.startswith('top'):
            kind, bank = 3, int(where[3:])     # version-3 top-relative
        elif where == 'kext':
            kind, bank = 4, 3                  # version-4 dedicated bank
        elif where == 'lcb1':
            kind, bank = 2, 0
        else:
            raise ValueError
        return kind, bank, int(addr, 0), open(path, 'rb').read()
    except (ValueError, OSError) as e:
        die('bad segment %r (%s)' % (spec, e))


# ---------------------------------------------------------------- the volume
def build(a):
    def minix(*args):
        r = subprocess.run([a.a2minix, *args], capture_output=True, text=True)
        if r.returncode:
            die('a2minix %s: %s' % (args[0], (r.stdout + r.stderr).strip()))

    if os.path.exists(a.out):
        os.remove(a.out)
    minix('mkfs', '-2', '-n', '30', '-i', str(a.inodes), '-z', str(a.zones),
          a.out)
    for d in ['/boot', '/etc'] + a.mkdir:
        minix('mkdir', a.out, d)
    # first, while free space is still one run
    minix('put', a.out, a.stage2, '/boot/a2boot', '--mode', '0644')
    minix('put', a.out, a.kernel, '/boot/maux', '--mode', '0644')
    if a.old:
        minix('put', a.out, a.old, '/boot/maux.old', '--mode', '0644')
    if a.wozix128:      # P6.10: the stock-128K image, selected on one bank
        minix('put', a.out, a.wozix128, '/boot/wozix128', '--mode', '0644')
    if a.cmdline is not None:
        with tempfile.NamedTemporaryFile('w', delete=False) as t:
            t.write(a.cmdline + '\n')
        minix('put', a.out, t.name, '/boot/cmdline', '--mode', '0644')
        os.remove(t.name)
    if a.manifest:      # a root file system: hostfile path mode aux
        minix('import', a.manifest, a.out)
    table = install(a.stage1, a.out)
    minix('fsck', a.out)
    return table


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    for name in ('--a2minix', '--stage1', '--stage2', '--out', '--kernel'):
        b.add_argument(name, required=True)
    b.add_argument('--old')
    b.add_argument('--wozix128')
    b.add_argument('--cmdline')
    b.add_argument('--zones', type=int, default=1024)
    b.add_argument('--inodes', type=int, default=128)
    b.add_argument('--mkdir', action='append', default=[])
    b.add_argument('--manifest')
    i = sub.add_parser('install')
    i.add_argument('--stage1', required=True)
    i.add_argument('--image', required=True)
    k = sub.add_parser('kernel')
    k.add_argument('--out', required=True)
    k.add_argument('--entry', type=lambda s: int(s, 0), required=True)
    k.add_argument('segment', nargs='+')
    a = ap.parse_args()
    if a.cmd == 'kernel':
        kernel(a.out, a.entry, [segment(s) for s in a.segment])
        return 0
    table = build(a) if a.cmd == 'build' else install(a.stage1, a.image)
    print('a2boot_image: stage 2 at ' +
          ', '.join('sector %d x %d' % (s, n) for s, n in table))
    return 0


if __name__ == '__main__':
    sys.exit(main())
