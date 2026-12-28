#!/usr/bin/env python3
"""A2-1057: deterministic a2emu65 A/B for the A2-1003 bulk copy engine.

Builds the bulk I/O page from two source revisions (the pre-change baseline
and the worktree's current source, plus ioshim when present), assembles the
bulkio_bench driver, and runs one copy per case under a2emu65. The summed
profile cycles for the Language Card page (and ioshim when it exists) are the
hotspot cycles; the dumped buffers must match the source bytes exactly and
must be identical between runs.

usage: scripts/bench-bulkio-copy.py [--base-rev HEAD] [--tmpfs] [--json OUT]
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC65 = ROOT / 'toolchains/.install/cc65/bin'
PAGE_SRC = ROOT / 'os/maux/direct/bulkio.s'
IOSHIM_SRC = ROOT / 'os/maux/direct/ioshim.s'
DRIVER_SRC = ROOT / 'os/maux/direct/test/bulkio_bench.s'

VFS_LENGTHS = [1, 2, 3, 7, 8, 9, 15, 16, 31, 32, 63, 64, 80, 96, 100, 102,
               127, 128, 192, 200, 224, 255]
FILE_LENGTHS = [256, 257, 300, 512, 1024]


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, **kw).stdout


def asm(src, out, defines, obj):
    cmd = [CC65 / 'ca65', '--cpu', '65C02', '-I', obj, '-o', out]
    for name, value in defines:
        cmd += ['-D', '{}={}'.format(name, value)]
    run(cmd + [src])
    return out


def link(obj, cfg, out, lbl=None):
    cmd = [CC65 / 'ld65', '-C', cfg, '-o', out]
    if lbl:
        cmd += ['-Ln', lbl]
    run(cmd + [obj])
    return out


def build_page(src, work, tmpfs, obj):
    """Assemble one bulk I/O page; returns (page bytes, Path)."""
    work.mkdir(parents=True, exist_ok=True)
    o = asm(src, work / 'page.o', [('A2_TMPFS', '1')] if tmpfs else [], obj)
    page = link(o, ROOT / 'os/maux/direct/bulkio.cfg', work / 'page.bin',
                work / 'page.lbl')
    data = page.read_bytes()
    assert 0 < len(data) <= 256, 'page is {} B'.format(len(data))
    return data


def build_ioshim(work, tmpfs, obj):
    work.mkdir(parents=True, exist_ok=True)
    o = asm(IOSHIM_SRC, work / 'ioshim.o', [('A2_TMPFS', '1')] if tmpfs else [], obj)
    blob = link(o, ROOT / 'os/maux/direct/ioshim.cfg', work / 'ioshim.bin',
                work / 'ioshim.lbl')
    return blob.read_bytes()



def parse_dump(text, region, addr, length):
    pat = re.compile(r'^{}:\${:04X}:((?: [0-9A-F]{{2}})+)$'.format(region, addr))
    for line in text.splitlines():
        m = pat.match(line)
        if m:
            values = bytes(int(x, 16) for x in m.group(1).split())
            assert len(values) == length, (line, length)
            return values
    raise SystemExit('no {}:$%04X dump of %d bytes' % (region, addr, length))


def load_arg(region, addr, blob):
    return ['--load', '{}:{:#x}:{}'.format(region, addr, blob)]


def profile_cycles(profile, ioshim):
    total = 0
    for sample in profile['samples']:
        loc = sample['location']
        page, addr = loc.split(':$')
        pc = int(addr, 16)
        if page == 'lchi' and 0xE100 <= pc <= 0xE1FF:
            total += sample['cycles']
        elif ioshim and page == 'main' and 0x1F00 <= pc <= 0x1F5F:
            total += sample['cycles']
    return total


def one_case(a2emu, driver, page, ioshim, kind, low, high, length, work, tag):
    src = bytes(((i * 89 + 0x5A) & 0xFF) for i in range(length))
    # X = 0 loads from the caller's bank (kinds 0 and 2), X = 2 loads main.
    to_aux = kind in (0, 2)          # source in the aux bank
    aux = src if to_aux else bytes(length)
    main = bytes(length) if to_aux else src
    (work / (tag + '-aux.bin')).write_bytes(aux)
    (work / (tag + '-main.bin')).write_bytes(main)
    (work / (tag + '-par.bin')).write_bytes(bytes([low, high, kind]))
    command = [a2emu,
               *load_arg('main', 0x0300, driver),
               *load_arg('main', 0x0010, work / (tag + '-par.bin')),
               *load_arg('aux59', 0x4000, work / (tag + '-aux.bin')),
               *load_arg('main', 0xB800, work / (tag + '-main.bin')),
               *load_arg('lchi', 0xE100, page),
               '--pc', '0x0300', '--halt-pc', '0x0500',
               '--max-cycles', '40000000',
               '--dump', 'main:0x0014:1',
               '--dump', 'main:0xB800:{}'.format(length),
               '--dump', 'aux59:0x4000:{}'.format(length)]
    if ioshim is not None:
        command += load_arg('main', 0x1F00, ioshim)
    plain = run(command)
    assert 'HALT=HALT_PC' in plain, plain[-400:]
    got_aux = parse_dump(plain, 'aux59', 0x4000, length)
    got_main = parse_dump(plain, 'main', 0xB800, length)
    # the source keeps its bytes and the destination gains them, so both
    # windows equal the pattern after a correct copy in either direction.
    assert got_aux == src and got_main == src, (tag, 'copy mismatch')
    result = {}
    for repeat in (1, 2):
        prof = work / (tag + '-{}.json'.format(repeat))
        out = run(command + ['--profile', prof])
        assert out == plain, (tag, 'profile run changed output')
        data = prof.read_bytes()
        result.setdefault('profile', data)
        assert data == result['profile'], (tag, 'nondeterministic profile')
        result.setdefault('cycles', []).append(
            profile_cycles(json.loads(data), ioshim is not None))
    assert result['cycles'][0] == result['cycles'][1], (tag, 'nondeterministic cycles')
    return result['cycles'][0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base-rev', default='HEAD')
    parser.add_argument('--opt-src', type=Path, default=PAGE_SRC,
                        help='engine source for the optimized variant')
    parser.add_argument('--tmpfs', action=argparse.BooleanOptionalAction,
                        default=True, help='build with -D A2_TMPFS=1')
    parser.add_argument('--json', type=Path)
    parser.add_argument('--work', type=Path)
    args = parser.parse_args()
    obj = ROOT / 'build/direct/obj'
    assert (obj / 'kbind.inc').is_file(), 'run scripts/build-direct-minix-image.sh first'
    a2emu = shutil.which('a2emu65')
    assert a2emu, 'a2emu65 not on PATH'
    work = args.work or Path(tempfile.mkdtemp(prefix='a21057-bench-'))
    work.mkdir(parents=True, exist_ok=True)
    # driver
    dsrc = asm(DRIVER_SRC, work / 'driver.o', [], obj)
    driver = link(dsrc, ROOT / 'os/maux/direct/test/bulkio_bench.cfg',
                  work / 'driver.bin')
    # baseline source from git (a copy beside the real one keeps its includes)
    base_src = ROOT / 'os/maux/direct/.bench-baseline.s'
    base_src.write_text(run(['git', '-C', ROOT, 'show',
                             '{}:os/maux/direct/bulkio.s'.format(args.base_rev)]))
    try:
        base_page = build_page(base_src, work / 'base', args.tmpfs, obj)
        opt_page = build_page(args.opt_src, work / 'opt', args.tmpfs, obj)
    finally:
        base_src.unlink()
    ioshim = None
    if IOSHIM_SRC.is_file():
        ioshim = build_ioshim(work / 'opt', args.tmpfs, obj)
    page_bins = {'baseline': base_page, 'optimized': opt_page}
    for name, blob in page_bins.items():
        (work / (name + '-page.bin')).write_bytes(blob)
    if ioshim is not None:
        (work / 'ioshim.bin').write_bytes(ioshim)
    variants = [('baseline', work / 'baseline-page.bin', None)]
    if ioshim is not None:
        variants.append(('optimized', work / 'optimized-page.bin', work / 'ioshim.bin'))
    cases = []
    for low in VFS_LENGTHS:
        cases += [('vfs-read-%d' % low, 0, low, 0, low),
                  ('vfs-write-%d' % low, 1, low, 0, low)]
    for length in FILE_LENGTHS:
        cases += [('file-write-%d' % length, 2, length & 0xFF, length >> 8, length),
                  ('file-read-%d' % length, 3, length & 0xFF, length >> 8, length)]
    results = {}
    for name, page_file, ioshim_file in variants:
        rows = {}
        for tag, kind, low, high, length in cases:
            rows[tag] = one_case(a2emu, driver, page_file, ioshim_file, kind,
                                 low, high, length, work,
                                 '{}-{}'.format(name, tag))
        results[name] = rows
    print('%-22s %12s %12s %9s' % ('case', 'baseline', 'optimized', 'delta'))
    reductions = {}
    for tag, *_ in cases:
        b = results['baseline'][tag]
        o = results['optimized'][tag] if 'optimized' in results else b
        reductions[tag] = (b, o)
        print('%-22s %12d %12d %8.2f%%' % (tag, b, o, 100.0 * (b - o) / b))
    vfs = [tag for tag in reductions if tag.startswith('vfs-')]
    byte_weight = sum(reductions[t][0] for t in vfs)
    got = sum(reductions[t][1] for t in vfs)
    summary = {
        'cases': {t: {'baseline': v[0], 'optimized': v[1]} for t, v in reductions.items()},
        'vfs_byte_cycle_weight_pct': 100.0 * (byte_weight - got) / byte_weight,
        'equal_case_mean_pct': sum(
            100.0 * (v[0] - v[1]) / v[0] for v in reductions.values()) / len(reductions),
    }
    print('byte-weighted vfs reduction: %.2f%%' % summary['vfs_byte_cycle_weight_pct'])
    print('equal-case mean reduction:  %.2f%%' % summary['equal_case_mean_pct'])
    if args.json:
        args.json.write_text(json.dumps(summary, indent=1, sort_keys=True) + '\n')
    print('work=%s' % work)
    return 0


if __name__ == '__main__':
    sys.exit(main())
