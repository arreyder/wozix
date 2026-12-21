#!/usr/bin/env python3
"""A2-2118: end-to-end accounting of the cold executable-load path, warm-spawn
effectiveness, and filesystem work counters, in the sim.c harness (HOST,
cycle-exact 65C02, instant card, 0 MAME boots).

usage: a22118-exec-acct.py SIM SP_BIN CARD OUTDIR [--jobs N] [--only SECTION]

Sections:
  load   two probe programs that differ only in 27,000 B of .rodata (same
         code, same BSS) are spawned cold; the profile difference, folded
         by symbol and stage, is the per-byte cost of loading, and the work
         counters say how many calls/blocks/chunks each byte took.
  warm   `X` vs `X; X` in one boot for true, lsslot, ls /, ls /bin and
         du /bin: the second run's cycles are the warm spawn, and the
         lazy-free counters say whether it hit.
  fs     counter table for each workload (VFS calls by MLI command, cache
         hits/misses, SmartPort reads, directory synthesis, BankCopy calls,
         loader chunks, warm-spawn tries/hits/stale/misses).

Addresses come from this tree's build: build/direct/obj/b59.map (VFS bank),
build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt (kernel), and
build/direct/obj/{bulkio,copyin}.lbl (the LC copy engines).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
HZ = 1021800.0
JOBS = 8
ONLY = None
SIM = SP = CARD = None
OUT = None


def configure(sim, sp, card, out):
    global SIM, SP, CARD, OUT
    SIM, SP, CARD = str(sim), str(sp), str(card)
    OUT = Path(out)
    OUT.mkdir(parents=True, exist_ok=True)


def parse_cli(argv):
    global JOBS, ONLY
    if '--jobs' in argv:
        JOBS = int(argv[argv.index('--jobs') + 1])
    if '--only' in argv:
        ONLY = argv[argv.index('--only') + 1]
    pos = [a for i, a in enumerate(argv)
           if not a.startswith('--') and (i == 0 or argv[i - 1] not in ('--jobs', '--only'))]
    if len(pos) < 4:
        sys.exit(__doc__)
    configure(*pos[:4])


B59MAP = ROOT / 'build/direct/obj/b59.map'
KLIST = ROOT / 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt'
LBLS = [ROOT / 'build/direct/obj/bulkio.lbl', ROOT / 'build/direct/obj/copyin.lbl']


# ---- symbols --------------------------------------------------------------
def lld_syms(path):
    """[(start, size, name)] from an LLD map (symbol lines only)."""
    out = []
    for l in open(path):
        p = l.split()
        if len(p) == 5 and not p[4].startswith(('/', '<', '.', '__')) and \
                re.fullmatch(r'[0-9a-f]+', p[0]):
            out.append((int(p[0], 16), int(p[2], 16), p[4]))
    return out


def merlin_labels(path):
    """{label: addr} for global labels (and the address-ordered list)."""
    d = {}
    for l in open(path, errors='replace'):
        f = l.split('|')
        if len(f) < 8 or f[2].strip() not in ('Code', 'Data', 'Macro', 'Empty'):
            continue
        src = f[7]
        if not src or src[1:2] in (' ', '\t', '*', ';', ':', ']', ''):
            continue
        lab = src[1:].split()[0]
        m = re.match(r'\s*([0-9A-F]{2})/([0-9A-F]{4})', f[6])
        if m and lab not in d and re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*', lab):
            d[lab] = int(m.group(2), 16)
    return d


def ca65_labels(paths):
    d = {}
    for p in paths:
        if not p.exists():
            continue
        for l in open(p):
            m = re.match(r'al ([0-9A-F]{6}) \.(\S+)', l)
            if m and not m.group(2).startswith('@'):
                d[m.group(2)] = int(m.group(1), 16) & 0xFFFF
    return d


B59 = lld_syms(B59MAP)
B59D = {n: a for a, _, n in B59}
B59 = [t for t in B59 if t[1]]
KL = merlin_labels(KLIST)
LC = ca65_labels(LBLS)


def need(table, name):
    if name not in table:
        sys.exit('a22118-exec-acct: no symbol %s' % name)
    return table[name]


def klocal(after, text):
    """Address of the first listing line at/after `after` whose source
    contains `text` (for local-label paths inside a routine)."""
    for l in open(KLIST, errors='replace'):
        f = l.split('|')
        if len(f) < 8:
            continue
        m = re.match(r'\s*[0-9A-F]{2}/([0-9A-F]{4}) :', f[6])
        if m and int(m.group(1), 16) >= after and text in f[7]:
            return int(m.group(1), 16)
    sys.exit('a22118-exec-acct: no "%s" after $%04X' % (text, after))


TRY = need(KL, 'LZ_TRY_WARM')


def ld_chunk_pc():
    """One loader chunk: A2-2932's 1 KB READ setup in PRC_LD_FL_IMG, or
    PRC_PCK_CHUNK on a tree before it (512 B through XFER_BUF)."""
    base = need(KL, 'PRC_LD_FL_IMG')
    for l in open(KLIST, errors='replace'):
        f = l.split('|')
        if len(f) >= 8 and '1 KB a READ (A2-2932)' in f[7]:
            m = re.match(r'\s*[0-9A-F]{2}/([0-9A-F]{4}) :', f[6])
            if m and int(m.group(1), 16) >= base:
                return int(m.group(1), 16), 1024
    return need(KL, 'PRC_PCK_CHUNK'), 512


# LD_CHUNK_BYTES: what one loader READ asks for on this tree
LDCHUNK, LD_CHUNK_BYTES = ld_chunk_pc()
COUNTERS = [
    ('vfs_call', 'v', need(B59D, 'bank59_entry'), '@BF10'),
    ('vfs_rdblk', 'v', need(B59D, 'b59_read_blk512'), ''),
    ('cache_lookup', 'v', need(B59D, 'mx_cache_fetch'), ''),
    ('cache_miss', 'v', need(B59D, 'mx_cache_miss'), ''),
    ('dir_synth_blk', 'v', need(B59D, 'make_dirblk'), ''),
    ('dir_count', 'v', need(B59D, 'count_files'), ''),
    ('vfs_copyout', 'v', need(B59D, 'pd_cout'), ''),
    ('bankcopy', 'k', need(KL, 'BankCopy'), ''),
    ('vfs_hook', 'k', need(KL, 'VFS_HOOK'), ''),
    ('ld_chunk', 'k', LDCHUNK, ''),
    ('alloc_bank', 'k', need(KL, 'PRC_ALLC_BANK'), ''),
    ('sch_switch', 'k', need(KL, 'SCH_SWITCH'), ''),
    ('lz_try', 'k', TRY, ''),
    ('lz_hit', 'k', klocal(TRY, 'sta   LZ_WARM'), ''),
    ('lz_stale', 'k', klocal(TRY, 'jsr   LZ_DROP'), ''),
    ('lz_miss', 'k', klocal(TRY, 'sec'), ''),
]
# A2-2134: zone lookups through pd_zone_src (absent on a tree before it);
# the blocks it read straight into XFER_BUF are spr - vfs_rdblk
if 'pd_zone_src' in B59D:
    COUNTERS.append(('zone_src', 'v', B59D['pd_zone_src'], ''))


def counter_args():
    a = []
    for name, c, addr, mem in COUNTERS:
        a += ['--count-a' if mem else '--count', '%s=%s:%04X%s' % (name, c, addr, mem)]
    return a


# ---- stage classification ---------------------------------------------------
KSORT = sorted((a, n) for n, a in KL.items())
LCSORT = sorted((a, n) for n, a in LC.items())


def nearest(sorted_list, pc):
    lo, hi = 0, len(sorted_list)
    while lo < hi:
        mid = (lo + hi) // 2
        if sorted_list[mid][0] <= pc:
            lo = mid + 1
        else:
            hi = mid
    return sorted_list[lo - 1][1] if lo else '?'


def vsym(pc):
    best = None
    for a, n, name in B59:
        if a <= pc < a + n and (best is None or n < best[1]):
            best = (a, n, name)
    return best[2] if best else '?v%02X' % (pc >> 8)


def kfile_map(path):
    """{addr: source file} for kernel code lines (main-RAM kernel only:
    relocated segments reuse addresses, so callers use this for $2000+)."""
    d = {}
    for l in open(path, errors='replace'):
        f = l.split('|')
        if len(f) < 8:
            continue
        m = re.match(r'\s*[0-9A-F]{2}/([0-9A-F]{4}) :', f[6])
        if m:
            fn = f[1].split()[1].split('/')[-1] if len(f[1].split()) > 1 else '?'
            d.setdefault(int(m.group(1), 16), fn)
    return sorted(d.items())


KFILE = kfile_map(KLIST)
GAP = need(ca65_labels([ROOT / 'build/direct/obj/direct.lbl']), 'vfs_irq_gap') \
    if (ROOT / 'build/direct/obj/direct.lbl').exists() else 0x1082

# kernel source files -> stage (A2-2118 cold-load accounting)
KSTAGES = [
    (('entry2.s',), '3. COPYOUT_ENTRY: kernel $B800 -> child aux bank (entry2.s)'),
    (('bankcopy.s',), '3a. BankCopy setup per chunk (bankcopy.s)'),
    (('tty.s', 'tty2.s', 'tty3.s', 'tty4.s', 'tty5.s', 'tty6.s', 'tty7.s', 'tty8.s', 'tty9.s',
      'timer.s', 'ser.s', 'sched.s', 'sched2.s', 'mouse.s'),
     '6. timer tick / tty / scheduler tax during the load'),
    (('procspawn.s', 'procspawn2.s', 'procspawn3.s', 'lazyfree.s', 'spawnpl.s', 'spawnbl.s',
      'process.s', 'process2.s', 'procfd.s', 'procfd2.s', 'procmli.s', 'procmli2.s',
      'procmli3.s', 'procfile.s', 'procfile2.s', 'procfile3.s', 'procfile4.s',
      'procfile5.s', 'mli.s', 'vroot.s'),
     '4. loader loop + kernel MLI/VFS_HOOK per 512-B chunk'),
]


def kstage(pc):
    if 0xE000 <= pc <= 0xE0FF:
        return '4a. COPYIN_ENTRY in the LC (copyin.s: mailbox/params)'
    if 0xE100 <= pc <= 0xE1FF:
        return '1. bulk engine, kernel side: SmartPort block -> VFS cache slot'
    if 0xC800 <= pc <= 0xCFFF or 0xC000 <= pc <= 0xC7FF:
        return '7. SmartPort card firmware (sim fake-card model)'
    if GAP <= pc < GAP + 0x22:
        return '5. vfs_irq_gap: IRQ window per VFS copy piece (direct.s)'
    if 0x1000 <= pc <= 0x12FF:
        return '4b. direct.s glue (dv_mli / dv_send / sp_read_blk512)'
    if pc < 0x0200:
        return '4c. page-0/1 entry stubs (syscall / copy entry)'
    if 0x2000 <= pc <= 0xBFFF and KFILE:
        lo, hi = 0, len(KFILE)
        while lo < hi:
            mid = (lo + hi) // 2
            if KFILE[mid][0] <= pc:
                lo = mid + 1
            else:
                hi = mid
        fn = KFILE[lo - 1][1] if lo else '?'
        for files, label in KSTAGES:
            if fn in files:
                return label
        return '8. kernel other (%s)' % fn
    return '8. kernel other ($%02Xxx)' % (pc >> 8)


VSTAGE = [
    (('mx_cache_miss', 'mx_evict', 'b59_read_blk512', 'mx_pick_victim', 'mx_flush'),
     '1a. VFS cache miss / block-read request (bank 59)'),
    (('pd_cout', 'pd_cin', 'b59_copy'), '2a. VFS copy-out call setup (bank 59)'),
    (('pd_zone_src',), '2d. pd_zone_src: block straight into XFER_BUF (bank 59, A2-2134)'),
    (('mx_zone_at', 'mx_cache_fetch', 'mx_cache_get', 'mx_read_inode', 'mx_'),
     '2b. VFS Minix zone/inode/cache lookup (bank 59)'),
]


def stage(ctx, pc):
    if ctx == 'v':
        if 0xE100 <= pc <= 0xE1FF:
            return '2. bulk engine, VFS side: cache slot -> kernel $B800', 'bulk'
        n = vsym(pc)
        for keys, label in VSTAGE:
            if any(n.startswith(k) for k in keys):
                return label, n
        return '2c. VFS dispatch / READ bookkeeping (bank 59: %s)' % (
            'entry+glue' if pc < 0x0A00 else 'pdos'), n
    if ctx == 'u':
        return '9. process itself (crt0)', '?u'
    st = kstage(pc)
    return st, nearest(KSORT, pc) if 0x2000 <= pc <= 0xBFFF else '$%04X' % pc


# ---- runs -----------------------------------------------------------------
def boot(card, cmd, profile=False, tag='x', extra=()):
    with tempfile.TemporaryDirectory(dir=str(OUT)) as t:
        b = os.path.join(t, 'b')
        with open(card, 'rb') as f, open(b, 'wb') as g:
            g.write(f.read(512))
        c = os.path.join(t, 'c')
        shutil.copyfile(card, c)
        prof = os.path.join(t, 'p')
        save = os.path.join(t, 'saved')
        a = [SIM, b, SP, c, '--mockingboard', '--max', '20000000000',
             '--on', 'a2e0$', cmd + '; echo E""ND1\r', '--until', 'END1'] + list(extra) + counter_args()
        if profile:
            a += ['--profile', prof]
        a += ['--save', save]
        out = subprocess.run(a, capture_output=True, timeout=3600).stdout.decode('latin-1')
        files = {}
        for want in WANT_FILES:
            r = subprocess.run([str(ROOT / 'build/tools/a2minix'), 'cat', save, want],
                               capture_output=True)
            files[want] = r.stdout if r.returncode == 0 else None
        pr = defaultdict(int)
        if profile:
            for l in open(prof):
                cx, pc, n = l.split()
                pr[(cx, int(pc, 16))] += int(n)
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out).group(0)))
    cnt = {m.group(1): int(m.group(2)) for m in re.finditer(r'(?m)^COUNT (\S+) (\d+)$', out)}
    hist = defaultdict(dict)
    for m in re.finditer(r'(?m)^COUNTA (\S+) \$([0-9A-F]{2}) (\d+)$', out):
        hist[m.group(1)][int(m.group(2), 16)] = int(m.group(3))
    done = any('END1' in l and 'E""ND1' not in l for l in out.split('\n') if l.startswith('SCREEN'))
    cnt['spr'] = int(st['spr'])
    return {'cmd': cmd, 'files': files, 'cycles': int(st['cycles']) - int(st['consumed']), 'done': done,
            'cnt': cnt, 'hist': dict(hist), 'prof': pr}


WANT_FILES = []

MLI = {0xC0: 'CREATE', 0xC1: 'DESTROY', 0xC2: 'RENAME', 0xC3: 'SETINFO', 0xC4: 'GFI',
       0xC5: 'ONLINE', 0xC6: 'SETPFX', 0xC7: 'GETPFX', 0xC8: 'OPEN', 0xCA: 'READ',
       0xCB: 'WRITE', 0xCC: 'CLOSE', 0xCD: 'FLUSH', 0xCE: 'SETMARK', 0xCF: 'GETMARK',
       0xD0: 'SETEOF', 0xD1: 'GETEOF'}


def vfs_line(r):
    h = r['hist'].get('vfs_call', {})
    return ' '.join('%s=%d' % (MLI.get(k, '$%02X' % k), v) for k, v in sorted(h.items()))


def delta_cnt(a, b):
    return {k: a['cnt'].get(k, 0) - b['cnt'].get(k, 0) for k in a['cnt']}


def delta_hist(a, b):
    ha, hb = a['hist'].get('vfs_call', {}), b['hist'].get('vfs_call', {})
    return {k: ha.get(k, 0) - hb.get(k, 0) for k in set(ha) | set(hb)}


# ---- probes ----------------------------------------------------------------
PROBE_C = r'''
/* A2-2118 load probe: identical code; PAD adds .rodata only. */
#ifdef PAD
const volatile char pad[PAD] = {1};
#endif
int main(int argc, char **argv)
{
    (void)argv;
#ifdef PAD
    if (argc < 0) return pad[argc & 1];
#endif
    return argc > 100;
}
'''


def build_probes():
    """pz (no pad) and pp (+27,000 B .rodata) staged as /bin/pz, /bin/pp."""
    src = OUT / 'probe.c'
    src.write_text(PROBE_C)
    pb = OUT / 'pbin'
    pb.mkdir(exist_ok=True)
    env = dict(os.environ, MAUX_NOSTDIO='1', TMPDIR=str(ROOT / 'build' / 'tmp'))
    for name, extra in (('pz', []), ('pp', ['-DPAD=27000'])):
        r = subprocess.run([str(ROOT / 'sdk/maux/bin/mos-maux-clang'), '-Oz'] + extra +
                           ['-o', str(pb / name), str(src)], capture_output=True, env=env, cwd=ROOT)
        if r.returncode:
            sys.exit(r.stderr.decode())
    card = OUT / 'probe.hdv'
    shutil.copyfile(CARD, card)
    subprocess.run([str(ROOT / 'build/tools/a2minix'), 'populate', str(card), str(pb), '--dest', '/bin',
                    '--mode', '0755', '--exec-aux', '$0800', '--replace'], check=True,
                   capture_output=True)
    return card, (pb / 'pz').stat().st_size, (pb / 'pp').stat().st_size


def main():
    parse_cli(sys.argv[1:])
    card, sz, sp = build_probes()
    nbytes = sp - sz
    print('probes: pz %d B, pp %d B (delta %d B); card %s' % (sz, sp, nbytes, CARD))
    jobs = []
    if ONLY in (None, 'load'):
        # same command length: "pz" vs "pp"
        jobs += [('load-small', card, 'pz', True), ('load-big', card, 'pp', True),
                 ('load-small-warm', card, 'pz; pz', True), ('load-big-warm', card, 'pp; pp', True)]
    WARM = [('true', 'true'), ('lsslot', 'lsslot > /tmp/o'), ('ls /', 'ls / > /tmp/o'),
            ('ls /bin', 'ls /bin > /tmp/o'), ('du /bin', 'du /bin > /tmp/o')]
    if ONLY in (None, 'warm', 'fs'):
        for name, cmd in WARM:
            jobs += [('cold ' + name, card, cmd, False), ('twice ' + name, card, cmd + '; ' + cmd, False)]
        jobs += [('baseline', card, ':', False), ('baseline2', card, ':; :', False)]
    with ThreadPoolExecutor(JOBS) as ex:
        res = dict(zip([j[0] for j in jobs],
                       ex.map(lambda j: boot(j[1], j[2], j[3], j[0]), jobs)))
    for k, r in res.items():
        if not r['done']:
            print('WARNING: %s did not finish' % k)

    if 'load-big' in res:
        a, b = res['load-big'], res['load-small']
        d = a['cycles'] - b['cycles']
        print('\n== cold load: %d extra bytes cost %d cycles = %.2f cycles/byte ==' % (nbytes, d, d / nbytes))
        rows = defaultdict(int)
        syms = defaultdict(int)
        with open(OUT / 'load-diff.prof', 'w') as f:
            for key in sorted(set(a['prof']) | set(b['prof'])):
                v = a['prof'].get(key, 0) - b['prof'].get(key, 0)
                if v:
                    f.write('%s %04X %d\n' % (key[0], key[1], v))
        for key in set(a['prof']) | set(b['prof']):
            v = a['prof'].get(key, 0) - b['prof'].get(key, 0)
            if not v:
                continue
            st, n = stage(*key)
            rows[st] += v
            syms[(key[0], n)] += v
        tot = sum(rows.values())
        print('%-58s %10s %8s %6s' % ('stage', 'cycles', 'c/byte', 'share'))
        for st, v in sorted(rows.items(), key=lambda kv: -kv[1]):
            print('%-58s %10d %8.2f %5.1f%%' % (st, v, v / nbytes, 100.0 * v / d))
        print('%-58s %10d %8.2f %5.1f%%  (profile total vs cycle delta %d)' % (
            'sum', tot, tot / nbytes, 100.0 * tot / d, d))
        print('top symbols:')
        for (cx, n), v in sorted(syms.items(), key=lambda kv: -kv[1])[:14]:
            print('   %s %-32s %9d %7.2f c/B' % (cx, n, v, v / nbytes))
        dc = delta_cnt(a, b)
        dh = delta_hist(a, b)
        print('work per extra byte: ' + ' '.join('%s=%d' % (k, v) for k, v in sorted(dc.items()) if v))
        print('  VFS calls delta: ' + ' '.join('%s=%d' % (MLI.get(k, '$%02X' % k), v)
                                                for k, v in sorted(dh.items()) if v))
        for tag in ('small', 'big'):
            c1, c2 = res['load-%s' % tag], res['load-%s-warm' % tag]
            print('probe %-5s cold %9d  second (warm) %9d  (lz_hit %d, chunks %d)' % (
                tag, c1['cycles'], c2['cycles'] - c1['cycles'],
                c2['cnt']['lz_hit'] - c1['cnt']['lz_hit'], c2['cnt']['ld_chunk'] - c1['cnt']['ld_chunk']))

    if 'cold true' in res:
        base = res['baseline']['cycles']
        base2 = res['baseline2']['cycles'] - base
        print('\n== cold vs warm spawn (one boot; second run = warm) ==')
        print('(":" builtin baseline %d; a second ":" adds %d -- subtracted from both columns)' % (base, base2))
        print('%-10s %11s %11s %9s %6s %6s %6s %6s %7s %7s' % (
            'command', 'cold cyc', 'warm cyc', 'saved', 'tries', 'hits', 'stale', 'miss', 'chunks1', 'chunks2'))
        for name, _ in WARM:
            c1, c2 = res['cold ' + name], res['twice ' + name]
            cold = c1['cycles'] - base
            warm = c2['cycles'] - c1['cycles'] - base2
            d = delta_cnt(c2, c1)
            print('%-10s %11d %11d %8.1f%% %6d %6d %6d %6d %7d %7d' % (
                name, cold, warm, 100.0 * (cold - warm) / cold if cold else 0,
                c2['cnt']['lz_try'], c2['cnt']['lz_hit'], c2['cnt']['lz_stale'],
                c2['cnt']['lz_miss'] - c2['cnt']['lz_stale'], c1['cnt']['ld_chunk'], d['ld_chunk']))
        print('\n== filesystem work counters (cold single run, net of nothing) ==')
        keys = [k for k, *_ in COUNTERS if k != 'vfs_call'] + ['spr']
        print('%-10s ' % 'workload' + ' '.join('%s' % k for k in keys))
        for name, _ in WARM:
            r = res['cold ' + name]
            print('%-10s ' % name + ' '.join('%d' % r['cnt'].get(k, 0) for k in keys))
            print('%-10s   VFS: %s' % ('', vfs_line(r)))


if __name__ == '__main__':
    main()
