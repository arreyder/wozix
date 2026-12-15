#!/usr/bin/env python3
"""A2-1085: the Apple LC bank 1 island, its A2K1 record and its callers.

usage: check-bank1-map.py [--self-test]

Reads the built direct tree:
  build/direct/obj/bank1.bin/.lbl/.map   the island (ca65, $D000)
  build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt   the kernel listing
  build/direct/obj/maux.a2k              the boot image a2boot loads
  os/maux/a2boot/main.c, core.c          probe -> load ordering

Checks:
  1. extent: the island is non-empty, inside $D000-$DFFF, and never uses
     $DFFB-$DFFF (KSEG's bank 2 IRQ wrapper cells);
  2. vectors: $D000/$D003/$D006 jmp b1_dup2_set/b1_dup2/b1_fdstat and the
     kernel's fixed B1_* constants name exactly those addresses;
  3. callers: the only kernel references to the island are the kdisp.s table
     slots and procfile2.s's `da B1_DUP2_SET` (the IRQ path never sees it);
  4. record: maux.a2k is version 2, carries exactly one LC bank 1 record at
     $D000 with the island's bytes, and no other record overlaps the window;
  5. probe: a2boot probes the Language Card before loading and refuses an LC
     record when the probe failed.

--self-test mutates each of those inputs and requires the matching check to
fail (the negative controls for the map gate).
"""
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OBJ = ROOT / 'build/direct/obj'
K = ROOT / 'build/direct/maux/build'
A2BOOT = ROOT / 'os/maux/a2boot'


class Bad(Exception):
    pass


def parse_labels(text):
    out = {}
    for line in text.splitlines():
        m = re.match(r'al ([0-9A-F]{6}) \.(\w+)$', line)
        if m:
            out.setdefault(m.group(2), int(m.group(1), 16))
    return out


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


def parse_listing(text):
    syms = {}
    for m in re.finditer(r'^\s*(\w+)\s+=\s+\$([0-9A-Fa-f]+)\s*$', text, re.M):
        syms.setdefault(m.group(1), int(m.group(2), 16))
    refs = []
    for line in text.splitlines():
        cols = line.split('|')
        if len(cols) < 8 or ' : ' not in cols[6]:
            continue
        src = cols[7]
        if re.search(r'\bB1_(DUP2_SET|DUP2|FDSTAT)\b', src):
            refs.append((cols[2].strip(), src.strip()))
    return syms, refs


def check_extent(isl):
    if not 0 < len(isl) <= 0x1000:
        raise Bad('island size %d' % len(isl))
    end = 0xD000 + len(isl)
    if end > 0xE000:
        raise Bad('island reaches $%04X past the window' % end)
    if end > 0xDFFB:
        raise Bad('island uses the $DFFB-$DFFF IRQ cells')


def check_vectors(isl, labels, syms):
    for i, (name, entry) in enumerate([('B1_DUP2_SET', 'b1_dup2_set'),
                                       ('B1_DUP2', 'b1_dup2'),
                                       ('B1_FDSTAT', 'b1_fdstat')]):
        vec = 0xD000 + 3 * i
        if entry not in labels:
            raise Bad('%s missing from the island labels' % entry)
        target = labels[entry]
        got = isl[vec - 0xD000:vec - 0xD000 + 3]
        if got != b'\x4c' + target.to_bytes(2, 'little'):
            raise Bad('%s vector $%04X is %s, want jmp $%04X' %
                      (name, vec, got.hex(), target))
        if syms.get(name) != vec:
            raise Bad('kernel %s is $%04X, island vector at $%04X' %
                      (name, syms.get(name, -1), vec))


def check_callers(refs):
    for where, src in refs:
        if not (where.endswith('kdisp.s') or where.endswith('procfile2.s')
                or where.endswith('direct.equ')):
            raise Bad('island referenced from %s: %s' % (where, src[:60]))


def check_record(isl, version, recs):
    if version != 2:
        raise Bad('image version %d, want 2' % version)
    lc = [(kind, bank, addr, length, blob) for kind, bank, addr, length, blob in recs
          if kind == 2]
    if len(lc) != 1:
        raise Bad('%d LC bank 1 records' % len(lc))
    kind, bank, addr, length, blob = lc[0]
    if addr != 0xD000 or length != len(isl) or blob != isl:
        raise Bad('LC record $%04X/%d does not match the island (%d B)' %
                  (addr, length, len(isl)))
    for kind, bank, addr, length, blob in recs:
        if kind != 2 and addr < 0xE000 and addr + length > 0xD000:
            raise Bad('record $%04X-%04X overlaps the LC window' %
                      (addr, addr + length))


def check_probe(main_c, core_c):
    if 'has_lc()' not in main_c or 'a2k_load(' not in main_c:
        raise Bad('missing the LC probe or the load call')
    body = main_c[main_c.index('int main('):]
    probe = body.find('has_lc()')
    boot_call = re.search(r'\bboot\(', body)
    if probe < 0 or not boot_call or probe > boot_call.start():
        raise Bad('the LC probe does not run before the boot call')
    if 'BI[BI_HW] & BIH_LC' not in main_c:
        raise Bad('boot() does not pass the probe result to a2k_load')
    if '!lc' not in core_c:
        raise Bad('a2k_check does not refuse an LC record without the probe')


def run(root, obj, k, a2boot):
    isl = (obj / 'bank1.bin').read_bytes()
    labels = parse_labels((obj / 'bank1.lbl').read_text())
    listing = (k / 'MAUXPLAY.SYSTEM_Output.txt').read_text()
    syms, refs = parse_listing(listing)
    version, recs = parse_a2k((obj / 'maux.a2k').read_bytes())
    main_c = (a2boot / 'main.c').read_text()
    core_c = (a2boot / 'core.c').read_text()
    check_extent(isl)
    check_vectors(isl, labels, syms)
    check_callers(refs)
    check_record(isl, version, recs)
    check_probe(main_c, core_c)
    return isl


def self_test():
    """Mutate each input; every mutation must fail its check."""
    isl = (OBJ / 'bank1.bin').read_bytes()
    labels = parse_labels((OBJ / 'bank1.lbl').read_text())
    syms, refs = parse_listing((K / 'MAUXPLAY.SYSTEM_Output.txt').read_text())
    version, recs = parse_a2k((OBJ / 'maux.a2k').read_bytes())
    main_c = (A2BOOT / 'main.c').read_text()
    core_c = (A2BOOT / 'core.c').read_text()
    cases = []
    bad_vec = bytearray(isl)
    bad_vec[0] ^= 0xFF                               # vector
    cases.append(('vector', lambda: check_vectors(bytes(bad_vec), labels, syms)))
    bad_rec = bytearray(isl)
    bad_rec[0x20] ^= 0xFF                            # record bytes
    cases.append(('record bytes', lambda: check_record(bytes(bad_rec), version, recs)))
    cases.append(('record version', lambda: check_record(isl, 1, recs)))
    cases.append(('record missing', lambda: check_record(
        isl, version, [r for r in recs if r[0] != 2])))
    cases.append(('caller', lambda: check_callers(refs + [('entry.s', 'jsr B1_DUP2')])))
    cases.append(('constant', lambda: check_vectors(isl, labels,
                                                    dict(syms, B1_FDSTAT=0xD009))))
    cases.append(('extent', lambda: check_extent(isl + bytes(0x1000 - len(isl) + 1))))
    cases.append(('probe', lambda: check_probe(main_c, core_c.replace('!lc', 'lc'))))
    cases.append(('probe order', lambda: check_probe(
        main_c.replace('if (has_lc())', 'if (0)'), core_c)))
    for name, fn in cases:
        try:
            fn()
        except Bad:
            continue
        raise SystemExit('check-bank1-map: self-test %s did not fail' % name)
    print('  self-test: %d negative controls rejected' % len(cases))


def main():
    if '--self-test' in sys.argv:
        self_test()
        return 0
    isl = run(ROOT, OBJ, K, A2BOOT)
    print('  island: %d B at $D000-$%04X, vectors + record + callers checked' %
          (len(isl), 0xD000 + len(isl) - 1))
    print('check-bank1-map: PASS')
    return 0


if __name__ == '__main__':
    sys.exit(main())
