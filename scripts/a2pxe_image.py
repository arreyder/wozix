#!/usr/bin/env python3
"""A2-935: build a2pxe.po, the 140 KiB network boot volume.

  a2pxe_image.py --stage1 stage1.bin --loader a2pxe.bin --out a2pxe.po
                 [--w5100-slot 3] [--ip ADDR] [--mask 255.255.255.0]
                 [--gw ADDR] [--server ADDR] [--mac MAC]
  (addresses default from A2_APPLE_IP / A2_GATEWAY_IP / A2_PXE_SERVER /
   A2_PXE_MAC, else RFC 5737 documentation addresses)
                 [--port 6502] [--local-port 6503] [--name NAME]
  a2pxe_image.py --check a2pxe.po      what is in it, and does it hang together

The volume is ProDOS order (a .po: 280 blocks of 512 bytes, 143,360 bytes) and a valid
ProDOS volume (directory in blocks 2-5, bitmap in 6), so CiderPress II and the like can read
it, but nothing of ProDOS is on it. Block 0 is a2boot's stage 1 (an unmodified
build/a2boot/stage1.bin), pointed at the loader: the card's boot ROM (the A2Pico's SmartPort
firmware, or any other) reads block 0 to $0800 and jumps to $0801 with X = slot * 16, stage 1
reads the loader from the blocks recorded in its patch table and runs it at $0C04. The loader
is the file A2PXE (type BIN, aux $0C00): an index block and its data blocks, in a row, from
block 8. The network configuration (px_cfg in os/maux/a2pxe/a2pxe.h) is patched into the loader
at its PXCF mark. Nothing here depends on the time or the host: the same inputs give the same
bytes.
"""
import argparse
import os
import struct
import sys

BLK = 512
BLOCKS = 280
MAX_SECTORS = 16                # what stage 1 reads (MAXSECT)
MARK_S2 = b'S2@'
MARK_CFG = b'PXCF'
NAME_MAX = 32
CFG_LEN = 4 + 1 + 4 * 4 + 6 + 2 + 2 + NAME_MAX + 1
VOLNAME = b'A2PXE'
FILENAME = b'A2PXE'
DATE = (26 << 9) | (12 << 5) | 12        # 2026-12-12; the time is 00:00


def die(msg):
    raise SystemExit('a2pxe_image: ' + msg)


def ip4(text):
    try:
        parts = [int(p) for p in text.split('.')]
    except ValueError:
        parts = []
    if len(parts) != 4 or not all(0 <= p < 256 for p in parts):
        die('not an IPv4 address: %r' % text)
    return bytes(parts)


def mac6(text):
    try:
        parts = [int(p, 16) for p in text.split(':')]
    except ValueError:
        parts = []
    if len(parts) != 6 or not all(0 <= p < 256 for p in parts):
        die('not a MAC address: %r' % text)
    return bytes(parts)


def config(a):
    name = a.name.encode('ascii')
    if len(name) > NAME_MAX:
        die('--name is at most %d characters' % NAME_MAX)
    if not 1 <= a.w5100_slot <= 7:
        die('--w5100-slot is 1 to 7')
    for p in (a.port, a.local_port):
        if not 1 <= p <= 65535:
            die('ports are 1 to 65535')
    blob = (MARK_CFG + bytes([a.w5100_slot]) + ip4(a.ip) + ip4(a.mask) + ip4(a.gw) +
            ip4(a.server) + mac6(a.mac) + struct.pack('<HH', a.port, a.local_port) +
            name + bytes(NAME_MAX + 1 - len(name)))
    assert len(blob) == CFG_LEN
    return blob


def date_time():
    return struct.pack('<HBB', DATE, 0, 0)


def volume_directory(nfile_blocks, eof, key):
    """Blocks 2..5: the volume header and one file, A2PXE (a sapling file)."""
    dirs = [bytearray(BLK) for _ in range(4)]
    for i, d in enumerate(dirs):
        struct.pack_into('<HH', d, 0, 2 + i - 1 if i else 0, 2 + i + 1 if i < 3 else 0)
    h = dirs[0]
    e = bytearray(0x27)                         # the volume header entry, at offset 4
    e[0] = 0xF0 | len(VOLNAME)
    e[1:1 + len(VOLNAME)] = VOLNAME
    e[0x18:0x1C] = date_time()                  # creation date and time
    e[0x1C] = 0                                 # version
    e[0x1D] = 0                                 # min version
    e[0x1E] = 0xC3                              # access
    e[0x1F] = 0x27                              # entry length
    e[0x20] = 0x0D                              # entries per block
    struct.pack_into('<H', e, 0x21, 1)          # file count
    struct.pack_into('<H', e, 0x23, 6)          # bit map pointer
    struct.pack_into('<H', e, 0x25, BLOCKS)     # total blocks
    h[4:4 + 0x27] = e
    f = bytearray(0x27)
    f[0] = 0x20 | len(FILENAME)                 # sapling
    f[1:1 + len(FILENAME)] = FILENAME
    f[0x10] = 0x06                              # BIN
    struct.pack_into('<H', f, 0x11, key)
    struct.pack_into('<H', f, 0x13, nfile_blocks)
    f[0x15:0x18] = eof.to_bytes(3, 'little')
    f[0x18:0x1C] = date_time()
    f[0x1C] = 0
    f[0x1D] = 0
    f[0x1E] = 0xC3
    struct.pack_into('<H', f, 0x1F, 0x0C00)     # aux type: where stage 1 loads it
    f[0x21:0x25] = date_time()
    struct.pack_into('<H', f, 0x25, 2)          # header pointer: the volume directory
    h[4 + 0x27:4 + 0x27 + 0x27] = f
    return dirs


def bitmap(used_to):
    """Block 6: one bit a block, 1 = free, block 0 in bit 7 of byte 0; 0..used_to-1 used."""
    b = bytearray(BLK)
    for blk in range(used_to, BLOCKS):
        b[blk // 8] |= 0x80 >> (blk % 8)
    return b


def build(a):
    s1 = bytearray(open(a.stage1, 'rb').read())
    s2 = bytearray(open(a.loader, 'rb').read())
    if len(s1) > BLK:
        die('stage 1 is %d bytes: one block' % len(s1))
    s1 += bytes(BLK - len(s1))
    if s2[:4] != b'A2S2':
        die('the loader does not start with A2S2: not a stage 2')
    n2 = (len(s2) + BLK - 1) // BLK
    if not 0 < n2 <= MAX_SECTORS:
        die('the loader is %d bytes; stage 1 reads at most %d' % (len(s2), MAX_SECTORS * BLK))
    at = s2.find(MARK_CFG)
    if at < 0 or s2.find(MARK_CFG, at + 1) >= 0:
        die('the loader has no single PXCF configuration mark')
    s2[at:at + CFG_LEN] = config(a)
    index, first = 7, 8
    at = s1.find(MARK_S2)
    if at < 0 or s1.find(MARK_S2, at + 1) >= 0:
        die('stage 1 has no single S2@ patch mark')
    at += len(MARK_S2)
    s1[at:at + 4] = struct.pack('<I', first)[:3] + bytes([n2])
    s1[at + 4:at + 12] = bytes(8)               # the other two runs: none
    img = bytearray(BLOCKS * BLK)
    img[0:BLK] = s1
    for i, d in enumerate(volume_directory(1 + n2, len(s2), index)):
        img[(2 + i) * BLK:(3 + i) * BLK] = d
    img[6 * BLK:7 * BLK] = bitmap(first + n2)
    for i in range(n2):                         # the index block: low bytes, then high bytes
        img[index * BLK + i] = (first + i) & 255
        img[index * BLK + 256 + i] = (first + i) >> 8
    img[first * BLK:first * BLK + len(s2)] = s2
    with open(a.out, 'wb') as f:
        f.write(img)
    return n2


def check(path):
    """Read the volume back the way a ProDOS reader would. Prints a summary; dies on a fault."""
    img = open(path, 'rb').read()
    if len(img) != BLOCKS * BLK:
        die('%s is %d bytes, not %d' % (path, len(img), BLOCKS * BLK))
    blk = lambda n: img[n * BLK:(n + 1) * BLK]
    if blk(0)[0] != 0x01:
        die('block 0 does not start with the boot signature $01')
    d = blk(2)
    if struct.unpack_from('<HH', d, 0) != (0, 3) or d[4] >> 4 != 0xF:
        die('block 2 is not a volume directory key block')
    name = d[5:5 + (d[4] & 15)]
    total = struct.unpack_from('<H', d, 4 + 0x25)[0]
    if total != BLOCKS or struct.unpack_from('<H', d, 4 + 0x23)[0] != 6:
        die('volume header: total blocks %d, bitmap block %d' % (
            total, struct.unpack_from('<H', d, 4 + 0x23)[0]))
    f = d[4 + 0x27:4 + 2 * 0x27]
    if f[0] >> 4 != 2:
        die('the file is not a sapling')
    fname = f[1:1 + (f[0] & 15)]
    key, used = struct.unpack_from('<HH', f, 0x11)
    eof = int.from_bytes(f[0x15:0x18], 'little')
    blocks = []
    for i in range((eof + BLK - 1) // BLK):
        blocks.append(blk(key)[i] | blk(key)[256 + i] << 8)
    if used != 1 + len(blocks):
        die('blocks used %d, index lists %d' % (used, len(blocks)))
    data = b''.join(blk(b) for b in blocks)[:eof]
    if data[:4] != b'A2S2':
        die('the file does not start with A2S2')
    bm = blk(6)
    inuse = {n for n in range(BLOCKS) if not bm[n // 8] & (0x80 >> n % 8)}
    want = set(range(0, 7)) | {key} | set(blocks)
    if inuse != want:
        die('the bitmap says %d blocks are used, the files and the system say %d' % (
            len(inuse), len(want)))
    s1 = blk(0)
    at = s1.find(MARK_S2) + len(MARK_S2)
    start = int.from_bytes(s1[at:at + 3], 'little')
    count = s1[at + 3]
    if (start, count) != (blocks[0], len(blocks)) or blocks != list(range(start, start + count)):
        die('stage 1 reads %d x %d, the file is in %s' % (start, count, blocks))
    cfg = data.find(MARK_CFG)
    c = data[cfg:cfg + CFG_LEN]
    off = 4 + 1 + 4 * 4 + 6
    ports = struct.unpack_from('<HH', c, off)
    print('%s: volume %s, file %s: %d bytes in blocks %d-%d (index %d), stage 1 reads %d x %d' % (
        path, name.decode(), fname.decode(), eof, blocks[0], blocks[-1], key, start, count))
    print('  W5100 slot %d, %s mask %s gw %s, server %s port %d (we send from %d), MAC %s' % (
        c[4], '.'.join(map(str, c[5:9])), '.'.join(map(str, c[9:13])),
        '.'.join(map(str, c[13:17])), '.'.join(map(str, c[17:21])), ports[0], ports[1],
        ':'.join('%02X' % x for x in c[21:27])))
    print('  payload name %r' % c[off + 4:off + 4 + NAME_MAX + 1].split(b'\0')[0].decode())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stage1')
    ap.add_argument('--loader')
    ap.add_argument('--out')
    ap.add_argument('--check', metavar='PO')
    ap.add_argument('--w5100-slot', type=int, default=3)
    ap.add_argument('--ip', default=os.environ.get('A2_APPLE_IP', '192.0.2.2'))
    ap.add_argument('--mask', default='255.255.255.0')
    ap.add_argument('--gw', default=os.environ.get('A2_GATEWAY_IP', '192.0.2.1'))
    ap.add_argument('--server', default=os.environ.get('A2_PXE_SERVER', os.environ.get('A2_GATEWAY_IP', '192.0.2.1')))
    ap.add_argument('--mac', default=os.environ.get('A2_PXE_MAC', '02:a2:00:00:00:01'))
    ap.add_argument('--port', type=int, default=6502)
    ap.add_argument('--local-port', type=int, default=6503)
    ap.add_argument('--name', default='')
    a = ap.parse_args()
    if a.check:
        check(a.check)
        return 0
    if not (a.stage1 and a.loader and a.out):
        ap.error('--stage1, --loader and --out (or --check)')
    n2 = build(a)
    print('a2pxe_image: %s: loader %d blocks at 8' % (a.out, n2))
    check(a.out)
    return 0


if __name__ == '__main__':
    sys.exit(main())
