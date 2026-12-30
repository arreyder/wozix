#!/usr/bin/env python3
"""a2floppy.py -- a2boot's 140 KB Disk II floppy (A2-932).

  a2floppy.py build  --boot0 B0 --boot1 B1 --stage2 S2 --out OUT.dsk
  a2floppy.py nibble IN.dsk OUT.nib       35 tracks of 6,656 nibbles, as a drive reads them
  a2floppy.py plan   PAGES                where the pages of stage 2 are

A .dsk is 35 tracks of 16 sectors of 256 bytes in DOS 3.3 order: the file's sector L
of a track is the one a drive's physical sector P holds, with the table below. a2boot's
bootstrap reads PHYSICAL sectors, in this layout:

  track 0   physical sector 0 boot0 (the Disk II ROM reads it), 2 and 4 boot1,
            stage 2 in 6 8 10 12 14 1 3 5 7 9 11 13 15
  track n   stage 2 in 0 2 4 6 8 10 12 14 1 3 5 7 9 11 13 15

until its pages are done (the order is every other sector twice round: the decoder is
still busy for part of a sector time after one is read, so the next one asked for is
two on, not the next). Pages of stage 2 are 256 bytes, the last padded with zeros;
every sector not used is zero.

The nibbles are the standard 16-sector format (volume 254): 20 sync bytes, then for each
sector an address field (D5 AA 96, volume, track, sector and checksum in 4-and-4, DE AA
EB), 5 sync, a data field (D5 AA AD, 342 nibbles of 6-and-2, a checksum nibble, DE AA
EB), 20 sync; the rest of the 6,656 sync. scripts/test-a2boot-floppy.sh checks it
byte for byte against what CiderPress II writes.
"""
import argparse
import sys

PHYS_TO_DOS = [0, 7, 14, 6, 13, 5, 12, 4, 11, 3, 10, 2, 9, 1, 8, 15]
TRACKS, SECTORS, SIZE = 35, 16, 256
TRACK_NIBBLES = 6656
VOLUME = 254
STAGE2_MAX = 8704        # 17 sectors (A2-1085: the LC loader grew stage 2)
TR = bytes([
    0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE,
    0xAF, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE,
    0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3, 0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD,
    0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xF2,
    0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF])


def die(msg):
    sys.exit('a2floppy: ' + msg)


def order(i):
    """The physical sector of the i-th (0-15) in reading order."""
    return ((i & 7) << 1) | (i >> 3)


def plan(pages):
    """[(track, physical sector)] for the pages of stage 2, in order."""
    out, t, i = [], 0, 3
    while len(out) < pages:
        out.append((t, order(i)))
        i += 1
        if i == 16:
            t, i = t + 1, 0
    return out


def build(boot0, boot1, stage2):
    if len(boot0) != SIZE:
        die('boot0 is %d bytes, not 256' % len(boot0))
    if len(boot1) != 2 * SIZE:
        die('boot1 is %d bytes, not 512' % len(boot1))
    if len(stage2) > STAGE2_MAX:
        die('stage 2 is %d bytes, over %d' % (len(stage2), STAGE2_MAX))
    pages = (len(stage2) + SIZE - 1) // SIZE
    phys = [[bytes(SIZE)] * SECTORS for _ in range(TRACKS)]
    phys[0][0] = boot0
    phys[0][2], phys[0][4] = boot1[:SIZE], boot1[SIZE:]
    padded = stage2 + bytes(pages * SIZE - len(stage2))
    for n, (t, p) in enumerate(plan(pages)):
        if t >= TRACKS:
            die('stage 2 does not fit')
        phys[t][p] = padded[n * SIZE:(n + 1) * SIZE]
    dsk = bytearray(TRACKS * SECTORS * SIZE)
    for t in range(TRACKS):
        for p in range(SECTORS):
            at = (t * SECTORS + PHYS_TO_DOS[p]) * SIZE
            dsk[at:at + SIZE] = phys[t][p]
    return bytes(dsk), pages


def four(v):
    return bytes([(v >> 1) | 0xAA, v | 0xAA])


def swap2(b):
    return ((b & 1) << 1) | ((b >> 1) & 1)


def sector_nibbles(data):
    """The 343 nibbles of a data field: 86 of two-bit pieces, 256 of six bits, a checksum."""
    sec = [0] * 86
    for i in range(86):
        v = swap2(data[i] & 3)
        v |= swap2(data[i + 86] & 3) << 2
        if i + 172 < 256:
            v |= swap2(data[i + 172] & 3) << 4
        sec[i] = v
    vals = sec + [b >> 2 for b in data]
    out, prev = bytearray(), 0
    for v in vals:
        out.append(TR[v ^ prev])
        prev = v
    out.append(TR[prev])
    return bytes(out)


def nibblize(dsk):
    if len(dsk) != TRACKS * SECTORS * SIZE:
        die('a .dsk is %d bytes, not 143,360' % len(dsk))
    out = bytearray()
    for t in range(TRACKS):
        track = bytearray(b'\xff' * 20)
        for p in range(SECTORS):
            at = (t * SECTORS + PHYS_TO_DOS[p]) * SIZE
            track += b'\xd5\xaa\x96' + four(VOLUME) + four(t) + four(p) + four(VOLUME ^ t ^ p)
            track += b'\xde\xaa\xeb' + b'\xff' * 5
            track += b'\xd5\xaa\xad' + sector_nibbles(dsk[at:at + SIZE]) + b'\xde\xaa\xeb'
            track += b'\xff' * 20
        out += track + b'\xff' * (TRACK_NIBBLES - len(track))
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest='cmd', required=True)
    b = sub.add_parser('build')
    for a in ('--boot0', '--boot1', '--stage2', '--out'):
        b.add_argument(a, required=True)
    n = sub.add_parser('nibble')
    n.add_argument('dsk')
    n.add_argument('nib')
    p = sub.add_parser('plan')
    p.add_argument('pages', type=int)
    a = ap.parse_args()
    if a.cmd == 'build':
        dsk, pages = build(open(a.boot0, 'rb').read(), open(a.boot1, 'rb').read(),
                           open(a.stage2, 'rb').read())
        open(a.out, 'wb').write(dsk)
        print('a2floppy: %s, %d pages of stage 2, last on track %d' %
              (a.out, pages, plan(pages)[-1][0]))
    elif a.cmd == 'nibble':
        open(a.nib, 'wb').write(nibblize(open(a.dsk, 'rb').read()))
    else:
        for t, s in plan(a.pages):
            print('%d %d' % (t, s))


if __name__ == '__main__':
    main()
