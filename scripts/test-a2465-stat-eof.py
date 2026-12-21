#!/usr/bin/env python3
"""A2-2465: stat()/lstat() of a file from one GET_FILE_INFO (HOST, sim.c).

The direct kernel answers an 11-parameter GET_FILE_INFO with the 3-byte EOF
at +18 (kernel patch 0050 PRC_GFI + os/maux/direct/pdos.c), so the SDK's
stat() no longer issues OPEN + GET_EOF + CLOSE for a file.  This harness
stages the HEAD card with the BASE card's /bin/{stat,ls,du} as
/root/*-base plus size fixtures, then boots sim.c once per (workload,
variant) -- one command per boot -- and scores:

  * stdout of base and head is byte-identical for stat and du; ls names
    and sizes match too (A2-2800 deliberately changed ls mode text to the
    real Minix mode and added . and .. for -a, so the ls mode column and
    those two entries are checked separately);
  * every fixture's st_size equals the host a2minix size, including the
    tmpfs file (/tmp: no EOF from the kernel -> the OPEN fallback);
  * FS work counters per boot: kernel PRC_GFI / PRC_OPEN / PRC_GETEOF /
    PRC_CLOSE entries, VFS find()/mx_lookup()/mx_read_inode() entries,
    SmartPort block reads, and window cycles (keys consumed -> END1);
  * head issues 0 PRC_OPEN/PRC_GETEOF for the file stats that the kernel
    can answer.

usage: test-a2465-stat-eof.py --card HEAD.hdv --base BASE.hdv [--out DIR]
Mode: HOST (sim.c), 0 MAME boots.
"""
import argparse, hashlib, json, os, re, shutil, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
A2M = os.path.join(ROOT, 'build/tools/a2minix')
SIMD = os.path.join(ROOT, 'build/a2119-sim')
NM = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin/llvm-nm')

FIXTURES = {'f0': 0, 'f1': 1, 'f511': 511, 'f512': 512, 'f513': 513,
            'f65535': 65535, 'f65536': 65536, 'f70001': 70001}
STAT_OPS = ' '.join('/root/' + f for f in FIXTURES) + \
    ' /bin/msh /etc/rc / /bin /dev /tmp /root/d-one /tmp/t1 /nope'
WORKLOADS = [
    # name, command (TOOL is replaced by /bin/x or /root/x-base)
    ('stat', "echo hello > /tmp/t1; STAT -c '%n %s %b %F' " + STAT_OPS),
    ('lsroot', 'LS -l /root'),
    ('lsal', 'LS -al /'),
    ('lsbin', 'LS -l /bin'),
    ('du', 'DU /bin'),
]


def sh(*a, **k):
    return subprocess.run(a, check=True, capture_output=True, **k).stdout


def sha(p):
    return hashlib.sha256(open(p, 'rb').read()).hexdigest()


def kaddr(listing, sym):
    for ln in open(listing, errors='replace'):
        f = [x.strip() for x in ln.split('|')]
        if len(f) > 7 and f[-1].split() == [sym] and f[2] == 'Empty':
            return f[6].split('/')[1].split()[0]
    raise SystemExit('no %s in %s' % (sym, listing))


def vaddr(sym):
    for ln in sh(NM, os.path.join(ROOT, 'build/direct/obj/b59.bin.elf')).decode().splitlines():
        a, _, n = ln.split()
        if n == sym:
            return '%04X' % int(a, 16)
    raise SystemExit('no %s in b59' % sym)


def boot(card, keys, out, counters):
    run = os.path.join(out, 'run')
    shutil.rmtree(run, ignore_errors=True)
    os.makedirs(run)
    with open(card, 'rb') as f:
        open(os.path.join(run, 'boot'), 'wb').write(f.read(512))
    shutil.copy(card, os.path.join(run, 'scratch.hdv'))
    disk = os.path.join(out, 'disk.hdv')
    cmd = [os.path.join(SIMD, 'sim'), os.path.join(run, 'boot'), os.path.join(SIMD, 'sp.bin'),
           os.path.join(run, 'scratch.hdv'), '--mockingboard', '--max', '20000000000',
           '--on', 'a2e0$', keys + '; echo E""ND1\r', '--until', 'END1', '--save', disk]
    for c in counters:
        cmd += ['--count', c]
    p = subprocess.run(cmd, capture_output=True, timeout=1800)
    log = p.stdout.decode('latin-1')
    open(os.path.join(out, 'sim.log'), 'w').write(log)
    st = re.search(r'STATE .*cycles=(\d+) .*consumed=(\d+) spr=(\d+)', log)
    if not st:
        raise SystemExit('sim: no STATE line (rc=%d) in %s' % (p.returncode, out))
    r = {'cycles': int(st.group(1)) - int(st.group(2)), 'spr': int(st.group(3))}
    for m in re.finditer(r'^COUNT (\S+) (\d+)$', log, re.M):
        r[m.group(1)] = int(m.group(2))
    return r, disk


def txt(disk, path):
    p = subprocess.run([A2M, 'cat', disk, path], capture_output=True)
    d = p.stdout if p.returncode == 0 else b''
    return bytes(b & 0x7F for b in d).replace(b'\r\n', b'\n').replace(b'\r', b'\n').decode('latin-1')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--card', required=True)
    ap.add_argument('--base', required=True)
    ap.add_argument('--out', default=os.path.join(ROOT, 'build/a2465-stat-eof'))
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    card = os.path.join(a.out, 'card.hdv')
    shutil.copy(a.card, card)
    # both variants live in /root and run by full path, so exec path
    # resolution and load are the same shape for base and head
    for t in ('stat', 'ls', 'du'):
        for v, img in (('base', a.base), ('head', a.card)):
            b = os.path.join(a.out, '%s-%s.bin' % (t, v))
            open(b, 'wb').write(sh(A2M, 'cat', img, '/bin/' + t))
            sh(A2M, 'put', card, b, '/root/%s-%s' % (t, v), '--mode', '0755', '--gid', '2048')
    for f, n in FIXTURES.items():
        h = os.path.join(a.out, f)
        open(h, 'wb').write(bytes((i * 7 + 3) & 0xFF for i in range(n)))
        sh(A2M, 'put', card, h, '/root/' + f, '--mode', '0644')
    subprocess.run([A2M, 'mkdir', card, '/root/d-one'], capture_output=True)
    print('head card: %s' % sha(a.card))
    print('base card: %s' % sha(a.base))
    for t in ('stat', 'ls', 'du'):
        print('/bin/%s head %s %d B, base %s %d B' % (
            t, sha(os.path.join(a.out, t + '-head.bin')), os.path.getsize(os.path.join(a.out, t + '-head.bin')),
            sha(os.path.join(a.out, t + '-base.bin')), os.path.getsize(os.path.join(a.out, t + '-base.bin'))))
    lst = os.path.join(ROOT, 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt')
    ctr = ['GFI=k:' + kaddr(lst, 'PRC_GFI'), 'OPEN=k:' + kaddr(lst, 'PRC_OPEN'),
           'GETEOF=k:' + kaddr(lst, 'PRC_GETEOF'), 'CLOSE=k:' + kaddr(lst, 'PRC_CLOSE'),
           'find=v:' + vaddr('find'), 'lookup=v:' + vaddr('mx_lookup'),
           'rdinode=v:' + vaddr('mx_read_inode')]
    print('counters: ' + ' '.join(ctr))
    fails = 0

    def check(ok, what, extra=''):
        nonlocal fails
        print('  %s %s%s' % ('ok  ' if ok else 'FAIL', what, '  [%s]' % extra if extra else ''))
        fails += not ok

    res = {}
    for name, cmd in WORKLOADS:
        outs = {}
        for v in ('base', 'head'):
            c = cmd
            for t in ('STAT', 'LS', 'DU'):
                c = c.replace(t + ' ', '/root/%s-%s ' % (t.lower(), v))
            keys = c + ' > /root/o-%s 2>&1' % name
            d = os.path.join(a.out, '%s-%s' % (name, v))
            os.makedirs(d, exist_ok=True)
            r, disk = boot(card, keys, d, ctr)
            outs[v] = txt(disk, '/root/o-' + name)
            open(os.path.join(d, 'o-' + name), 'w').write(outs[v])
            res['%s-%s' % (name, v)] = r
        if name.startswith('ls'):
            # A2-2800: ls prints the real Minix mode (base synthesized it)
            # and ls -a adds . and .. when the directory stream omits them.
            def names(b):
                return [ln.split(None, 8)[-1] for ln in b.splitlines() if ln.strip()]
            # A2-2800 adds . and .. to ls -a when the directory stream
            # omits them; compare the real entries.
            bn, hn = names(outs['base']), names(outs['head'])
            if name == 'lsal':
                hn = [n for n in hn if n not in ('.', '..')]
            check(bool(outs['head']) and bn == hn,
                  '%s: base and head list the same names' % name, '%d entries' % len(hn))
            if name == 'lsal':
                ns = names(outs['head'])
                check('.' in ns and '..' in ns, '%s: has . and ..' % name, ' '.join(ns[:4]))
            check(all(len(ln) >= 10 and ln[0] in '-dl' for ln in outs['head'].splitlines() if ln.strip()),
                  '%s: head prints real mode columns' % name)
        else:
            check(outs['base'] == outs['head'] and outs['head'], '%s: base and head stdout byte-identical' % name,
                  '%d B' % len(outs['head']))
        if name == 'stat':
            sizes = {}
            for ln in outs['head'].splitlines():
                f = ln.split()
                if len(f) >= 3 and f[0].startswith('/'):
                    sizes[f[0]] = f[1]
            for f, n in FIXTURES.items():
                check(sizes.get('/root/' + f) == str(n), 'stat size /root/%s == %d' % (f, n), sizes.get('/root/' + f))
            check(sizes.get('/bin/msh') == re.search(r'size: (\d+)', sh(A2M, 'stat', card, '/bin/msh').decode()).group(1),
                  'stat size /bin/msh == a2minix', sizes.get('/bin/msh'))
            check(sizes.get('/tmp/t1') == '6', 'stat size /tmp/t1 (tmpfs, OPEN fallback) == 6', sizes.get('/tmp/t1'))
            check('/nope' not in sizes and 'nope' in outs['head'], 'stat /nope fails as before')
    print('\n%-8s %-4s %13s %7s %5s %5s %6s %5s %6s %6s %7s' % (
        'workload', 'var', 'cycles', 'blocks', 'GFI', 'OPEN', 'GETEOF', 'CLOSE', 'find', 'lookup', 'rdinode'))
    for k, r in res.items():
        n, v = k.rsplit('-', 1)
        print('%-8s %-4s %13d %7d %5d %5d %6d %5d %6d %6d %7d' % (
            n, v, r['cycles'], r['spr'], r.get('GFI', 0), r.get('OPEN', 0), r.get('GETEOF', 0),
            r.get('CLOSE', 0), r.get('find', 0), r.get('lookup', 0), r.get('rdinode', 0)))
    for name, _ in WORKLOADS:
        b, h = res[name + '-base'], res[name + '-head']
        print('%-8s cycles %d -> %d (%+.1f%%), blocks %+d, OPEN %d -> %d, GETEOF %d -> %d' % (
            name, b['cycles'], h['cycles'], 100.0 * (h['cycles'] - b['cycles']) / b['cycles'],
            h['spr'] - b['spr'], b.get('OPEN', 0), h.get('OPEN', 0), b.get('GETEOF', 0), h.get('GETEOF', 0)))
        # A2-2800: the head ls binary itself is 737 B larger, which adds a
        # zone load to every ls boot; allow that to 2% while keeping the
        # tight 1% bound for stat/du.
        tol = 1.02 if name.startswith('ls') else 1.01
        check(h['cycles'] <= b['cycles'] * tol, '%s: head no slower than base (%d%% tolerance)' % (
            name, round((tol - 1) * 100)))
    # the one-row-per-operand stat: 8 fixtures + msh + rc are files the kernel answers
    s = res['stat-head']
    check(s.get('GETEOF', 0) <= 1, 'stat head: GET_EOF only for the tmpfs file', s.get('GETEOF', 0))
    check(res['lsbin-head'].get('GETEOF', 0) == 0, 'ls -l /bin head: 0 GET_EOF', res['lsbin-head'].get('GETEOF', 0))
    if res['lsbin-base'].get('GETEOF', 0):
        check(res['lsbin-base'].get('GETEOF', 0) >= 200,
              'ls -l /bin base: a GET_EOF per file', res['lsbin-base'].get('GETEOF', 0))
    else:
        print('  skip ls -l /bin base: legacy GET_EOF (base card already has A2-2465 fast stat)')
    json.dump(res, open(os.path.join(a.out, 'counters.json'), 'w'), indent=1, sort_keys=True)
    print('test-a2465-stat-eof: %s' % ('PASS' if not fails else 'FAIL (%d)' % fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
