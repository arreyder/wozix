#!/usr/bin/env python3
"""A2-1018: PRC_INTR_SWP / PRC_STOP_SWP of two built direct kernels, under a2emu65.

usage: run.py BASE_DIR NEW_DIR COPYIN_LC      (DIR holds MAUXPLAY.SYSTEM, _LSEG and _Output.txt)

The same PCB tables (annex bank 0, with K_PAR_SHD built from them as PPCB_WR_PAR keeps it) go
through each kernel's own sweep. The PCB array, both wait/parent shadows and the run queue must
end byte for byte the same; the cycles are printed. Sweep cycles are the run less a run whose
call is replaced by nothing.
"""
import os
import random
import re
import subprocess
import sys
import tempfile

base, new, lcbin = sys.argv[1:4]
NPROC, PCB = 48, 16
UNUSED, RUNNABLE, BLOCKED, ZOMBIE, STOPPED = 0, 1, 3, 4, 5


def kernel(d):
    text = open(os.path.join(d, 'MAUXPLAY.SYSTEM_Output.txt'), errors='replace').read()

    def sym(n):
        return int(re.search(r'^\s+%s\s+=\s+\$([0-9A-Fa-f]+)' % n, text, re.M)[1], 16)
    return d, sym


def table(rng, procs):
    """procs: {pid: (state, parent)}"""
    t = bytearray(NPROC * PCB)
    for pid, (state, parent) in procs.items():
        e = pid * PCB
        t[e:e + PCB] = bytes([rng.randrange(1, 255) for _ in range(PCB)])
        t[e + 1], t[e + 4] = state, parent
        t[e + 3] = pid                       # bank == pid
    for pid in range(NPROC):
        if pid not in procs:                 # free slot: state 0, parent 0 (reap and init)
            t[pid * PCB + 1] = t[pid * PCB + 4] = 0
    shadow = bytearray(NPROC + 1)
    for pid in range(1, NPROC):
        shadow[NPROC - pid] = t[pid * PCB + 4]
    return bytes(t), bytes(shadow)


def run(tmp, k, procs, fg, stop, call=True, seed=1):
    d, sym = k
    a, b = sym('CPILC_SRC'), sym('CPILC_SRC_END')
    image = open(os.path.join(d, 'MAUXPLAY.SYSTEM'), 'rb').read()
    pcbs, shadow = table(random.Random(seed), procs)
    entry = sym('PRC_STOP_SWP' if stop else 'PRC_INTR_SWP')
    code = bytearray([0x78, 0xA2, 0xFF, 0x9A, 0x9C, 0x73, 0xC0,      # sei, S=$FF, bank 0
                      0xAD, 0x8B, 0xC0, 0xAD, 0x8B, 0xC0,            # card: read RAM
                      0xA2, b - a - 1, 0xBD, a & 0xFF, a >> 8, 0x9D, 0x00, 0x01, 0xCA, 0x10, 0xF7,
                      0xA9, 0x01])                                   # A = console 0 + 1
    code += bytes([0x20, entry & 0xFF, entry >> 8]) if call else bytes([0xEA] * 3)
    end = 0x0300 + len(code)
    code += bytes([0x4C, end & 0xFF, end >> 8])
    fgrow = bytes([len(fg)] + (list(fg) + [0, 0, 0])[:3])
    blobs = {'h': bytes(code), 'pcb': pcbs, 'par': shadow, 'wait': bytes(48), 'rq': bytes(51),
             'fg': fgrow, 'ldr': bytes(2), 'cur': bytes([2]), 'zero': bytes(1024)}
    for n, v in blobs.items():
        open(os.path.join(tmp, n), 'wb').write(v)

    def f(n):
        return os.path.join(tmp, n)
    cmd = ['a2emu65', '--lc-ram',
           '--load', 'main:0x2000:' + os.path.join(d, 'MAUXPLAY.SYSTEM'),
           '--load', 'main:0x1300:' + os.path.join(d, 'MAUXPLAY_LSEG'),
           '--load', 'lchi:0xE000:' + lcbin,
           '--load', 'main:0x0300:' + f('h'),
           '--load', 'aux0:0x0800:' + f('pcb'), '--load', 'aux0:0x7680:' + f('fg'),
           '--load', 'main:0x%04X:%s' % (sym('K_PAR_SHD'), f('par')),
           '--load', 'main:0x0EF1:' + f('wait'),
           '--load', 'main:0x%04X:%s' % (sym('RUNQ'), f('rq')),
           '--load', 'main:0x%04X:%s' % (sym('LDR_RUN'), f('ldr')),
           '--load', 'main:0x%04X:%s' % (sym('K_CURPID'), f('cur')),
           '--pc', '0x0300', '--halt-pc', '0x%04X' % end, '--max-cycles', '2000000',
           '--dump', 'aux0:0x0800:768', '--dump', 'main:0x%04X:49' % sym('K_PAR_SHD'),
           '--dump', 'main:0x0EF1:48', '--dump', 'main:0x%04X:51' % sym('RUNQ')]
    assert image
    out = subprocess.run(cmd, capture_output=True, text=True, timeout=60).stdout
    m = re.search(r'HALT=HALT_PC cycles=(\d+)', out)
    if not m:
        sys.exit('sweep-bench: no halt:\n' + out[:600])
    dumps = re.findall(r'(?m)^(?:main|aux0):\$[0-9A-F]+:((?: [0-9A-F]{2})+)', out)
    assert len(dumps) == 4, out[:600]
    return int(m[1]), [bytes.fromhex(x.replace(' ', '')) for x in dumps]


shell = {1: (BLOCKED, 0), 2: (BLOCKED, 1)}
fixed = [
    ('idle shell, 2 processes', shell, [], False),
    ('one foreground job', dict(shell, **{}) | {5: (BLOCKED, 2)}, [5], False),
    ('two-stage pipeline', shell | {5: (BLOCKED, 2), 6: (RUNNABLE, 2)}, [5, 6], False),
    ('^Z, one foreground job', shell | {5: (BLOCKED, 2)}, [5], True),
    ('40 live, no job', shell | {p: (BLOCKED, 2) for p in range(3, 41)}, [], False),
]
bad = 0
with tempfile.TemporaryDirectory() as tmp:
    ks = [kernel(base), kernel(new)]
    print('%-28s %10s %10s %8s' % ('sweep', 'before', 'after', 'change'))
    for name, procs, fg, stop in fixed:
        got = []
        for k in ks:
            cyc, dumps = run(tmp, k, procs, fg, stop)
            got.append((cyc - run(tmp, k, procs, fg, stop, call=False)[0], dumps))
        same = got[0][1] == got[1][1]
        bad += not same
        changed = got[0][1][0] != table(random.Random(1), procs)[0]
        if bool(fg) != changed:
            bad += 1
            print('  BAD %s: table %schanged' % (name, '' if changed else 'un'))
        print('%-28s %10d %10d %+7.1f%%%s' % (name, got[0][0], got[1][0],
                                             100.0 * (got[1][0] - got[0][0]) / got[0][0],
                                             '' if same else '  STATE DIFFERS'))
    rng = random.Random(0x1018)
    victims = 0
    for n in range(300):
        live = rng.sample(range(2, NPROC), rng.randrange(0, 20))
        procs = {1: (BLOCKED, 0)}
        for p in live:
            procs[p] = (rng.choice([RUNNABLE, BLOCKED, ZOMBIE, STOPPED, BLOCKED]),
                        rng.choice([0, 1] + list(procs)))
        for p in (1, 47):                    # both ends of the shadow
            if n % 3 == 0 and p == 47:
                procs[p] = (BLOCKED, 1)
        fg = rng.sample(sorted(procs), min(len(procs), rng.randrange(0, 4)))
        stop = bool(n & 1)
        r = [run(tmp, k, procs, fg, stop, seed=n)[1] for k in ks]
        victims += r[0][0] != table(random.Random(n), procs)[0]
        if r[0] != r[1]:
            bad += 1
            print('  BAD random table %d' % n)
    print('300 random tables, %d of them with a victim' % victims)
print('sweep-bench: %s' % ('FAIL' if bad else 'PASS'))
sys.exit(1 if bad else 0)
