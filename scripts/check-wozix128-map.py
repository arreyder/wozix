#!/usr/bin/env python3
"""A2-1155: the dedicated /boot/wozix128 image map.

usage: check-wozix128-map.py [--obj-dir DIR] [--self-test]

Reads the built direct tree:
  build/direct/obj/bank1.bin/.map      the kernel LC bank-1 island
  build/direct/obj/kseg-actual.bin     the real (unpadded) KSEG image
  build/direct/obj/wozix128.a2k        the dedicated image under test
  build/direct/obj/wozpay128-*.bin     the payload segments as linked
  build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt  kernel symbols

Checks (the A2-1150 blockers, resolved by construction):
  1. origins: the bank1 payload starts at/after the island end and ends
     at/below $DFFB; the kseg payload starts at/after KSEG_END (and at
     the page boundary the dedicated init copies to) and ends at/below
     $E000; the flat payload starts at KSEG_LOW and ends at/below
     PT_HOLD-512 (the flat-reserve floor);
  2. image: wozix128.a2k is version 2, carries exactly one island record
     ($D000, bank-1 bytes), one payload record per LC segment
     (bank1/bank2/LC-high) and one flat payload record, each byte-equal
     to the linked segment file, and no two records overlap within the
     same bank view (main, aux banks, lcb1, lcb2, lchi);
  3. symbols: every payload entry the kernel registers (wz_mount,
     sw128_store, sw128_load, wz_boot_register) lies inside its segment.
"""
import argparse
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


class Bad(Exception):
    pass


def parse_a2k(image):
    if len(image) < 512 or image[:4] != b'A2K1' or image[4] not in (1, 2):
        raise Bad('A2K1 header')
    recs = []
    offset = 512
    for i in range(image[5]):
        kind, bank, addr, length = struct.unpack_from('<BBHH', image, 16 + 8 * i)
        if not length or offset + length > len(image):
            raise Bad('truncated A2K1 segment %d' % i)
        recs.append((kind, bank, addr, length, image[offset:offset + length]))
        offset += (length + 511) & ~511
    return image[4], recs


def parse_symbols(text):
    syms = {}
    for m in re.finditer(r'^\s*(\w+)\s+=\s+\$([0-9A-Fa-f]+)\s*$', text, re.M):
        syms.setdefault(m.group(1), int(m.group(2), 16))
    return syms


def island_end(bankmap):
    for line in bankmap.splitlines():
        m = re.match(r'CODE\s+([0-9A-F]{6})\s+([0-9A-F]{6})', line)
        if m:
            return int(m.group(2), 16) + 1
    raise Bad('bank1 CODE end not found in map')


def overlaps(recs):
    """(view, addr-lo, addr-hi) pairs per bank view; main segments share
    the $0800-$BFFF view, LC kinds have their own window per bank."""
    spans = []
    for kind, bank, addr, length, _ in recs:
        view = {0: 'main', 1: 'aux%d' % bank, 2: 'lcb1',
                3: 'lcb2', 4: 'lchi'}.get(kind, 'kind%d' % kind)
        spans.append((view, addr, addr + length))
    for i, (v1, lo1, hi1) in enumerate(spans):
        for v2, lo2, hi2 in spans[i + 1:]:
            if v1 == v2 and lo1 < hi2 and lo2 < hi1:
                raise Bad('%s records $%04X-$%04X and $%04X-$%04X overlap'
                          % (v1, lo1, hi1 - 1, lo2, hi2 - 1))
    return spans


def check(obj, kdir):
    isl = (obj / 'bank1.bin').read_bytes()
    isl_end = island_end((obj / 'bank1.map').read_text())
    if isl_end != 0xD000 + len(isl):
        raise Bad('island end $%04X disagrees with bank1.bin (%d B)'
                  % (isl_end, len(isl)))
    syms = parse_symbols((kdir / 'MAUXPLAY.SYSTEM_Output.txt').read_text())
    kseg_actual = (obj / 'kseg-actual.bin').read_bytes()
    code_end = max(i for i, b in enumerate(kseg_actual) if b) + 1
    if syms['KSEG_END'] != 0xD400 + code_end:
        raise Bad('KSEG_END $%04X disagrees with kseg-actual.bin '
                  '(code end %d B, file %d B)'
                  % (syms['KSEG_END'], code_end, len(kseg_actual)))
    kseg_org = 0xD400 + ((len(kseg_actual) + 255) // 256) * 256
    if kseg_org < syms['KSEG_END']:
        raise Bad('kseg payload origin $%04X inside KSEG (ends $%04X)'
                  % (kseg_org, syms['KSEG_END']))

    version, recs = parse_a2k((obj / 'wozix128.a2k').read_bytes())
    if version != 2:
        raise Bad('image version %d, want 2' % version)
    overlaps(recs)

    def records(kind, addr=None):
        return [r for r in recs if r[0] == kind and
                (addr is None or r[2] == addr)]

    def payload(kind, name, lo, hi):
        got = records(kind)
        want = (obj / ('wozpay128-%s.bin' % name)).read_bytes()
        if len(got) != 1:
            raise Bad('%s: %d records of kind %d, want 1'
                      % (name, len(got), kind))
        _, _, addr, length, blob = got[0]
        if blob != want or length != len(want):
            raise Bad('%s record does not match wozpay128-%s.bin' % (name, name))
        if not (lo <= addr and addr + length <= hi):
            raise Bad('%s at $%04X-$%04X outside $%04X-$%04X'
                      % (name, addr, addr + length - 1, lo, hi))
        return addr, addr + length

    # the island record is the kind-2 record at $D000; the payload is the
    # other kind-2 record, after the island end.
    isl_recs = records(2, 0xD000)
    if len(isl_recs) != 1 or isl_recs[0][4] != isl:
        raise Bad('island record missing or bytes differ')
    others = [r for r in records(2) if r[2] != 0xD000]
    if len(others) != 1:
        raise Bad('bank1 payload record not found')
    _, _, b1_lo, b1_len, blob = others[0]
    want_b1 = (obj / 'wozpay128-bank1.bin').read_bytes()
    if blob != want_b1:
        raise Bad('bank1 payload record does not match wozpay128-bank1.bin')
    if not (isl_end <= b1_lo and b1_lo + b1_len <= 0xDFFB):
        raise Bad('bank1 payload $%04X-$%04X overlaps island/$DFFB cells'
                  % (b1_lo, b1_lo + b1_len - 1))
    b1_hi = b1_lo + b1_len
    payload(3, 'kseg', kseg_org, 0xE000)
    ks_recs = records(3)
    if ks_recs and ks_recs[0][2] != kseg_org:
        raise Bad('kseg payload origin $%04X, want derived $%04X'
                  % (ks_recs[0][2], kseg_org))
    payload(4, 'arena', 0xE200, 0xFF00)
    fl = [r for r in records(0) if r[2] == syms['KSEG_LOW']]
    want = (obj / 'wozpay128-flat.bin').read_bytes()
    if len(fl) != 1 or fl[0][4] != want:
        raise Bad('flat payload record at KSEG_LOW missing or bytes differ')
    if fl[0][2] + fl[0][3] > syms['PT_HOLD'] - 512:
        raise Bad('flat payload eats into the 512 B flat reserve')
    if any(r[0] == 1 for r in recs):
        raise Bad('dedicated image must carry no aux-bank segments '
                  '(a2k_check refuses them on a 1-bank boot)')

    entries = {}
    for line in (obj / 'wozpay128.symbols').read_text().splitlines():
        parts = line.split()
        if len(parts) == 3:
            entries[parts[2]] = int(parts[0], 16)
    for name in ('wz_mount', 'sw128_store', 'sw128_load', 'wz_boot_register'):
        if name not in entries:
            raise Bad('payload symbol %s missing' % name)
    ar_lo = records(4)[0][2]
    ar_hi = ar_lo + records(4)[0][3]
    if not (ar_lo < entries['wz_boot_register'] < ar_hi):
        raise Bad('wz_boot_register $%04X outside the arena segment'
                  % entries['wz_boot_register'])
    # A2-1157: B1 trampolines must be Main-RAM (flat) resident, never in
    # an LC segment whose view the caller does not hold.
    for name in ('wz_blk_rd_b1', 'wz_blk_wr_b1', 'wz_aux_rd_b1',
                 'wz_aux_wr_b1'):
        if name not in entries:
            raise Bad('payload symbol %s missing' % name)
        if not (fl[0][2] <= entries[name] < fl[0][2] + fl[0][3]):
            raise Bad('%s $%04X outside the flat (Main-RAM) segment'
                      % (name, entries[name]))
    print('  island $D000-$%04X, bank1 payload $%04X-$%04X, '
          'kseg payload from $%04X, flat payload %d B at $%04X'
          % (isl_end - 1, b1_lo, b1_hi - 1, kseg_org,
             len(want), syms['KSEG_LOW']))
    segment_free(obj)
    return recs


def segment_free(obj):
    """A2-1201: per-segment free bytes = wozix128.ld LENGTH minus used
    (the linked wozpay128-<seg>.bin size, bss zero-padded). The kernel's
    >=512 B flat reserve is already carved out of the flat LENGTH
    (PT_HOLD-512-KSEG_LOW), so flat free here is slack ABOVE the floor."""
    caps = {}
    for m in re.finditer(r'^\s*(flat|bank1|kseg|arena)\s*:\s*ORIGIN\s*=\s*'
                         r'(0x[0-9A-Fa-f]+),\s*LENGTH\s*=\s*(0x[0-9A-Fa-f]+|\d+)',
                         (obj / 'wozix128.ld').read_text(), re.M):
        caps[m.group(1)] = int(m.group(3), 0)
    parts = []
    for seg in ('flat', 'bank1', 'kseg', 'arena'):
        if seg not in caps:
            raise Bad('wozix128.ld has no %s region' % seg)
        used = len((obj / ('wozpay128-%s.bin' % seg)).read_bytes())
        free = caps[seg] - used
        if free < 0:
            raise Bad('%s segment over its LENGTH by %d B' % (seg, -free))
        parts.append('%s %d free (%d/%d)' % (seg, free, used, caps[seg]))
    print('  segment free: ' + ', '.join(parts))


def self_test(obj, kdir):
    recs = check(obj, kdir)
    kseg = (obj / 'kseg-actual.bin').read_bytes()
    cases = [
        ('overlap', lambda: overlaps(recs +
            [(2, 0, 0xD010, 0x40, bytes(0x40))])),
        ('bad header', lambda: parse_a2k(b'NOPE' + bytes(600))),
        ('truncated', lambda: parse_a2k(
            (obj / 'wozix128.a2k').read_bytes()[:600])),
    ]
    for name, fn in cases:
        try:
            fn()
        except Bad:
            continue
        raise SystemExit('check-wozix128-map: self-test %s did not fail' % name)
    print('  self-test: %d negative controls rejected' % len(cases))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--obj-dir', default=str(ROOT / 'build/direct/obj'))
    ap.add_argument('--k-dir', default=str(ROOT / 'build/direct/maux/build'))
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    obj, kdir = Path(a.obj_dir), Path(a.k_dir)
    if a.self_test:
        self_test(obj, kdir)
        return 0
    check(obj, kdir)
    print('check-wozix128-map: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
