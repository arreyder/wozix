#!/usr/bin/env python3
# a2-host-only: no (needs toolchains/.install/cc65 and a2emu65; no build/)
"""A2-4066 (A2-4063): a2emu65 regression for the bulk copy engine.

Assembles bulkio.s (plain and tmpfs) and the LC bank 1 island (bank1.s)
from this checkout against the pinned symbol fixture
os/maux/direct/test/kbind-a2-4066.inc (A2-4071: copied into a temp dir, so
no build/ tree is read or written), then runs the
linked bytes under a2emu65 (cycle-accurate W65C02 + Apple //e banking):
vfs read/write and file read/write, lengths 0..2048, misaligned offsets,
entry with LC bank 1 and bank 2. Every case checks a byte-exact copy, 16 B
guards on both sides of both buffers, unchanged source, $C013/$C014/$C016
clear, I=1 and the entry LC bank restored.

usage: test-a2-4066-bulkio-island-copy.py [--cycles] [--base-rev REV]
  --cycles prints total-run cycles at 0/1/16/255/512/2048 B (vfs read);
  --base-rev also builds REV's pages for an A/B (requires git).
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC65 = ROOT / 'toolchains/.install/cc65/bin'
KBIND = ROOT / 'os/maux/direct/test/kbind-a2-4066.inc'
OBJ = None  # temp include dir holding kbind.inc, set in main()
DIRECT = ROOT / 'os/maux/direct'
G = 16
LENS = [0, 1, 2, 3, 4, 5, 7, 16, 31, 32, 145, 146, 255, 256, 257, 511, 512,
        513, 1024, 2048]
OFFS = [(0, 0), (1, 3), (0xFD, 0x02), (0x83, 0xFE)]


def run(cmd, **kw):
    p = subprocess.run([str(c) for c in cmd], text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kw)
    if p.returncode:
        raise SystemExit('FAIL: %s\n%s' % (' '.join(map(str, cmd)),
                                           p.stdout[-2000:]))
    return p.stdout


def build(src_dir, out, tmpfs):
    out.mkdir(parents=True, exist_ok=True)
    flags = ['-D', 'A2_TMPFS=1'] if tmpfs else []
    run([CC65 / 'ca65', '--cpu', '65C02', '-I', OBJ, *flags, '-o',
         out / 'bulkio.o', src_dir / 'bulkio.s'])
    run([CC65 / 'ld65', '-C', src_dir / 'bulkio.cfg', '-o', out / 'bulkio.lc',
         out / 'bulkio.o'])
    if (src_dir / 'bank1.s').is_file():
        run([CC65 / 'ca65', '--cpu', '65C02', '-I', OBJ, '-I', src_dir, '-o',
             out / 'bank1.o', src_dir / 'bank1.s'])
        run([CC65 / 'ld65', '-C', src_dir / 'bank1.cfg', '-o',
             out / 'bank1.bin', out / 'bank1.o'])
    return out


A2EMU = None


def find_a2emu():
    p = os.environ.get('A2EMU65')
    if p and Path(p).is_file():
        return p
    p = shutil.which('a2emu65')
    if p:
        return p
    cand = ROOT.parent.parent / 'tools/a2emu65'
    return str(cand) if cand.is_file() else None


def dump(text, region, addr):
    pat = r'^%s:\$%04X:((?: [0-9A-F]{2})+)$' % (region, addr)
    for line in text.splitlines():
        m = re.match(pat, line)
        if m:
            return bytes(int(x, 16) for x in m.group(1).split())
    raise AssertionError('no dump %s:%04X' % (region, addr))


def case(work, drv, var, kind, n, aoff, moff, eb):
    aux = 0x4000 + aoff
    main = (0x6000 + moff) if kind < 2 else 0xB800
    src = bytes((i * 89 + 0x5A) & 0xFF for i in range(n))
    to_main = kind in (0, 2)
    # Source and destination guards differ, so an overrun that copies guard
    # to guard is visible (A2-4178).
    def win(is_src, body):
        g = bytes([0x3C if is_src else 0xC3]) * G
        return g + body + g
    blank = bytes([0xC3]) * n
    tag = work / ('%s-%d-%d-%d-%d-%d' % (var.name, kind, n, aoff, moff, eb))
    Path(str(tag) + 'a').write_bytes(win(to_main, src if to_main else blank))
    Path(str(tag) + 'm').write_bytes(
        win(not to_main, blank if to_main else src))
    Path(str(tag) + 'p').write_bytes(bytes([
        n & 0xFF, n >> 8, kind, eb, 0, 0, aux & 0xFF, aux >> 8,
        main & 0xFF, main >> 8]))
    cmd = [A2EMU, '--load', 'main:0x300:%s' % drv,
           '--load', 'main:0x10:%sp' % tag,
           '--load', 'aux59:%#x:%sa' % (aux - G, tag),
           '--load', 'main:%#x:%sm' % (main - G, tag),
           '--load', 'lchi:0xE100:%s' % (var / 'bulkio.lc'),
           '--pc', '0x300', '--halt-pc', '0x500', '--max-cycles', '4000000',
           '--dump', 'main:0x10:15',
           '--dump', 'aux59:%#x:%d' % (aux - G, n + 2 * G),
           '--dump', 'main:%#x:%d' % (main - G, n + 2 * G),
           '--profile', '%s.json' % tag]
    if (var / 'bank1.bin').is_file():
        cmd[cmd.index('--pc'):cmd.index('--pc')] = [
            '--load', 'lcb1:0xD000:%s' % (var / 'bank1.bin')]
    out = run(cmd)
    t = tag.name
    assert 'HALT=HALT_PC' in out, (t, out[-300:])
    assert dump(out, 'aux59', aux - G) == win(to_main, src), (
        t, 'aux buffer/guards')
    assert dump(out, 'main', main - G) == win(not to_main, src), (
        t, 'main buffer/guards')
    st = dump(out, 'main', 0x10)
    assert st[4] == 0xA5, (t, 'no return')
    assert st[0xB] == 0 and st[0xC] == 0 and st[0xE] == 0, (t, 'softswitch')
    assert st[0xD] & 0x04, (t, 'I clear on return')
    assert (st[0xA] & 0x80) == (0 if eb else 0x80), (t, 'LC bank')
    prof = json.loads(Path('%s.json' % tag).read_text())
    return sum(s['cycles'] for s in prof['samples'])


def matrix():
    for kind in range(4):
        for n in LENS:
            if kind >= 2 and n > 1024:
                continue  # $B800+2048 reaches $C000: no trailing guard
            offs = OFFS if kind < 2 else [(a, 0) for a, _ in OFFS]
            for ao, mo in offs:
                for eb in ((0, 1) if n in (0, 5, 146, 512) else (0,)):
                    yield kind, n, ao, mo, eb


PAGE0 = 0x40  # main ZP bytes $40-$BF hold P0PAT for page-0 sources
P0PAT = bytes((i * 37 + 0x11) & 0xFF for i in range(0x80))


def page0_case(work, drv, var, kind, n, addr):
    """A2-4165: source high byte 0 and a borrowing low subtract.

    Kind 0/1 are vfs read/write, kind 2 is file read; in each the source is
    the caller's pointer. Page 0 is not moved by RAMRD, so the bytes come
    from main zero page. Checks the destination and its guards.
    """
    dst = 0x4000 if kind == 1 else (0x6000 if kind == 0 else 0xB800)
    region = 'aux59' if kind == 1 else 'main'
    tag = work / ('p0-%s-%d-%d-%d' % (var.name, kind, n, addr))
    Path(str(tag) + 'z').write_bytes(P0PAT)
    Path(str(tag) + 'd').write_bytes(bytes([0xC3]) * (n + 2 * G))
    aux, main = (dst, addr) if kind == 1 else (addr, dst)
    Path(str(tag) + 'p').write_bytes(bytes([
        n & 0xFF, n >> 8, kind, 0, 0, 0, aux & 0xFF, aux >> 8,
        main & 0xFF, main >> 8]))
    cmd = [A2EMU, '--load', 'main:0x300:%s' % drv,
           '--load', 'main:0x10:%sp' % tag,
           '--load', 'main:%#x:%sz' % (PAGE0, tag),
           '--load', '%s:%#x:%sd' % (region, dst - G, tag),
           '--load', 'lchi:0xE100:%s' % (var / 'bulkio.lc'),
           '--load', 'lcb1:0xD000:%s' % (var / 'bank1.bin'),
           '--pc', '0x300', '--halt-pc', '0x500', '--max-cycles', '4000000',
           '--dump', 'main:0x10:15',
           '--dump', '%s:%#x:%d' % (region, dst - G, n + 2 * G)]
    out = run(cmd)
    t = tag.name
    assert 'HALT=HALT_PC' in out, (t, out[-300:])
    fill = bytes([0xC3]) * G
    exp = fill + P0PAT[addr - PAGE0:addr - PAGE0 + n] + fill
    assert dump(out, region, dst - G) == exp, (t, 'destination/guards')
    st = dump(out, 'main', 0x10)
    assert st[4] == 0xA5 and st[0xB] == 0 and st[0xC] == 0, (t, 'state')


# A2-4178: a tick-like IRQ taken inside the mapped window. The vector enters
# the real bulkio.s BULK_IRQ path; this stand-in for MAIN_IRQ_SHIM does what
# a tick using the ordinary kernel copy primitives may do (overwrites
# $F7-$FC), counts itself at $20 and leaves through BULK_IRQ_EXIT.
SHIM = 0x2C09  # K_MAIN_IRQ_SHIM in the kbind fixture
SHIM_CODE = bytes([0x48, 0xDA, 0x5A,                    # pha phx phy
                   0xA9, 0x80, 0xA2, 0x05,              # lda #$80 ldx #5
                   0x95, 0xF7, 0xCA, 0x10, 0xFB,        # sta $F7,x dex bpl
                   0xE6, 0x20,                          # inc $20
                   0x4C, 0x09, 0xE1])                   # jmp BULK_IRQ_EXIT


def irq_sweep(work, drv, var, kind, n):
    """Inject one IRQ at each cycle of a copy; every result must be exact.

    a2emu65 drops an injected IRQ while I is set, so only the cycles inside
    the engine's IRQ window reach the shim; each of those must be harmless.
    """
    aux, main = 0x4000, 0x6000 if kind < 2 else 0xB800
    src = bytes((i * 89 + 0x5A) & 0xFF for i in range(n))
    sg, dg = bytes([0x3C]) * G, bytes([0xC3]) * G
    srcw, dstw = sg + src + sg, dg + bytes([0xC3]) * n + dg
    to_main = kind in (0, 2)
    want_aux = srcw if to_main else dg + src + dg
    want_main = dg + src + dg if to_main else srcw
    tag = work / ('irq-%s-%d-%d' % (var.name, kind, n))
    Path(str(tag) + 'a').write_bytes(srcw if to_main else dstw)
    Path(str(tag) + 'm').write_bytes(dstw if to_main else srcw)
    Path(str(tag) + 'p').write_bytes(bytes([
        n & 0xFF, n >> 8, kind, 0, 0, 0, aux & 0xFF, aux >> 8,
        main & 0xFF, main >> 8]))
    Path(str(tag) + 's').write_bytes(SHIM_CODE)
    Path(str(tag) + 'v').write_bytes(bytes([0x00, 0xE1]))  # BULK_IRQ
    base = [A2EMU, '--load', 'main:0x300:%s' % drv,
            '--load', 'main:0x10:%sp' % tag,
            '--load', 'aux59:%#x:%sa' % (aux - G, tag),
            '--load', 'main:%#x:%sm' % (main - G, tag),
            '--load', 'main:%#x:%ss' % (SHIM, tag),
            '--load', 'lchi:0xE100:%s' % (var / 'bulkio.lc'),
            '--load', 'lchi:0xFFFE:%sv' % tag,
            '--load', 'lcb1:0xD000:%s' % (var / 'bank1.bin'),
            '--pc', '0x300', '--halt-pc', '0x500', '--max-cycles', '100000',
            '--dump', 'main:0x10:17',
            '--dump', 'aux59:%#x:%d' % (aux - G, n + 2 * G),
            '--dump', 'main:%#x:%d' % (main - G, n + 2 * G)]
    run(base + ['--profile', '%s.json' % tag])
    prof = json.loads(Path('%s.json' % tag).read_text())
    total = sum(s['cycles'] for s in prof['samples'])

    def at(cyc):
        out = run(base + ['--irq-at', str(cyc)])
        t = '%s irq@%d' % (tag.name, cyc)
        assert 'HALT=HALT_PC' in out, (t, out[-300:])
        assert dump(out, 'aux59', aux - G) == want_aux, (t, 'aux buf/guards')
        assert dump(out, 'main', main - G) == want_main, (t, 'main buf/guards')
        st = dump(out, 'main', 0x10)
        assert st[4] == 0xA5 and st[0xB] == 0 and st[0xC] == 0, (t, 'state')
        return st[0x10]

    with ThreadPoolExecutor(4) as ex:
        taken = sum(ex.map(at, range(total)))
    assert taken, (tag.name, 'no IRQ reached the window')
    return taken


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--cycles', action='store_true')
    ap.add_argument('--base-rev')
    a = ap.parse_args()
    global OBJ, A2EMU
    A2EMU = find_a2emu()
    if not A2EMU or not (CC65 / 'ca65').is_file():
        sys.exit('FAIL: a2emu65 or cc65 not available')
    with tempfile.TemporaryDirectory(prefix='a2-4066-') as td:
        work = Path(td)
        OBJ = work / 'inc'
        OBJ.mkdir()
        shutil.copyfile(KBIND, OBJ / 'kbind.inc')
        vars_ = [build(DIRECT, work / 'plain', False),
                 build(DIRECT, work / 'tmpfs', True)]
        if a.base_rev:
            bsrc = work / 'base-src'
            bsrc.mkdir()
            arc = subprocess.run(['git', '-C', str(ROOT), 'archive', a.base_rev,
                                  'os/maux/direct', 'os/maux/vfs'],
                                 check=True, capture_output=True).stdout
            subprocess.run(['tar', '-x', '-C', str(bsrc)], input=arc,
                           check=True)
            bsrc = bsrc / 'os/maux/direct'
            base = build(bsrc, work / 'base', False)
        drv_o = work / 'drv.o'
        run([CC65 / 'ca65', '--cpu', '65C02', '-I', OBJ, '-o', drv_o,
             DIRECT / 'test/bulkio_edge.s'])
        cfg = work / 'drv.cfg'
        cfg.write_text('MEMORY { B: start = $0300, size = $0200, '
                       'file = "%O"; }\nSEGMENTS { CODE: load = B, '
                       'type = rw; }\n')
        drv = work / 'drv.bin'
        run([CC65 / 'ld65', '-C', cfg, '-o', drv, drv_o])
        jobs = [(v,) + c for v in vars_ for c in matrix()]
        with ThreadPoolExecutor(4) as ex:
            cyc = dict(zip(jobs, ex.map(
                lambda j: case(work, drv, *j), jobs)))
        p0 = [(v, k, n, ad) for v in vars_ for k in range(3)
              for n, ad in ((1, 0x40), (5, 0x41), (32, 0x60), (145, 0x40))
              if n + ad <= PAGE0 + len(P0PAT)]
        with ThreadPoolExecutor(4) as ex:
            list(ex.map(lambda j: page0_case(work, drv, *j), p0))
        # A2-4178: short path (1, 5, 145) and the x4 loop (146).
        taken = sum(irq_sweep(work, drv, v, k, n)
                    for v in vars_ for k in range(4)
                    for n in (1, 5, 145, 146) if k in (0, 1) or n == 5)
        print('PASS: %d IRQ-window injections' % taken)
        print('PASS: %d bulk copy cases (plain + tmpfs), %d page-0 source'
              % (len(jobs), len(p0)))
        if a.cycles or a.base_rev:
            for n in (0, 1, 5, 16, 145, 146, 255, 512, 2048):
                after = cyc[(vars_[0], 0, n, 0, 0, 0)]
                line = 'vfs read %4d B: %6d cyc' % (n, after)
                if a.base_rev:
                    b = case(work, drv, base, 0, n, 0, 0, 0)
                    line += '  base %6d  saved %d' % (b, b - after)
                print(line)


if __name__ == '__main__':
    main()
