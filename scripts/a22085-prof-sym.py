#!/usr/bin/env python3
"""A2-2085: fold a sim.c --profile file ("ctx pc cycles") by symbol.

usage: a22085-prof-sym.py ROOT PROF [TOP]

k/v PCs resolve against the kernel/VFS listings, u PCs against ls.map
(a2trace-sym --bin ls).  A symbol is the first a2trace-sym candidate for
the context ("kern:"/"lc:"/"vfs:" for k/v, "ls:" for u), offset stripped.
"""
import re
import subprocess
import sys
from collections import defaultdict

root, prof = sys.argv[1], sys.argv[2]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
rows = defaultdict(int)
pcs = defaultdict(set)
data = []
for line in open(prof):
    c, pc, n = line.split()
    data.append((c, pc, int(n)))
    pcs[c].add(pc)


def resolve(addrs, extra):
    out = subprocess.run(['a2trace-sym', '--root', root] + extra + sorted(addrs),
                         capture_output=True, text=True).stdout
    m = {}
    for l in out.splitlines():
        mm = re.match(r'\$([0-9A-F]{4})\s+(.*)$', l)
        if mm:
            m[mm.group(1)] = [s.strip() for s in mm.group(2).split('|')]
    return m


def pick(cands, ctx):
    want = ('ls:',) if ctx == 'u' else ('lc:', 'kern:', 'vfs:', 'vres:', 'kseg:', 'lseg:', 'cseg:')
    for s in cands:
        if s.startswith(want):
            return re.sub(r'\+0x[0-9A-F]+', '', s.split(' (')[0])
    return '?'


sym = {}
for c in pcs:
    r = resolve(pcs[c], ['--bin', 'ls'] if c == 'u' else [])
    for pc in pcs[c]:
        sym[(c, pc)] = pick(r.get(pc, []), c)
tot = defaultdict(int)
for c, pc, n in data:
    s = sym[(c, pc)]
    if s == '?':
        s = '?%s' % pc[:2]
    rows[(c, s)] += n
    tot[c] += n
print('total ' + ' '.join('%s=%d' % kv for kv in sorted(tot.items())))
for (c, s), n in sorted(rows.items(), key=lambda kv: -kv[1])[:top]:
    print('%s %-40s %9d' % (c, s, n))
