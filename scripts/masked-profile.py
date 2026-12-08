#!/usr/bin/env python3
"""A2-614: masked-stretch profiler for a MAME A2_PROFILE trace.

Usage: masked-profile.py TRACE[.gz] --elf bank59_vfs.bin.elf [--nm llvm-nm] [--top N]

Trace lines: cycles|op|A|X|Y|SP|P|...  PC: disasm ; '@S ... ramrd=R ... rwbank=B'
state lines; '@W cyc ADDR VAL' soft-switch writes ($C002/$C003 RAMRD,
$C073 bank) update the mapping. A downcall runs from VRES `jsr P1_AUXCALL` ($104E) to its return
($1051). A masked stretch is a maximal run of instructions with P.I=1 inside a
downcall, measured from its first instruction to the first instruction with
I=0. Bank-59 code (ramrd=1 and rwbank=$3B) is attributed to the ELF symbol
containing the PC. Prints per-downcall summaries (opcode from the VREQ write
is the A/X/Y register of the last `sta/stx/sty $1009` before the downcall) and a per-function cycle
breakdown of the longest stretches.
"""
import argparse, bisect, gzip, subprocess, sys
from collections import Counter

ap = argparse.ArgumentParser()
ap.add_argument('trace')
ap.add_argument('--elf', required=True)
ap.add_argument('--nm', default='~/wozix/toolchains/.install/llvm-mos-repaired/bin/llvm-nm')
ap.add_argument('--top', type=int, default=4)
a = ap.parse_args()

syms = []
for ln in subprocess.run([a.nm, '-n', a.elf], capture_output=True, text=True).stdout.splitlines():
    p = ln.split()
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
saddr = [s[0] for s in syms]

def sym(pc):
    i = bisect.bisect_right(saddr, pc) - 1
    return syms[i][1] if i >= 0 else f'${pc:04X}'

op = gzip.open(a.trace, 'rt') if a.trace.endswith('.gz') else open(a.trace)
ramrd, bank = 0, 0
in_dc, dc = False, -1
stretch = None      # dict(start, func Counter, dc)
stretches = []
prev = None         # (cycles, pc, b59) of previous instruction
dcs = []
last_op = None
OPS = {1: 'MOUNT', 2: 'OPEN', 3: 'READ', 4: 'WRITE', 5: 'CLOSE', 6: 'CREATE', 7: 'MKDIR',
       8: 'UNLINK', 9: 'RMDIR', 10: 'RENAME', 11: 'STAT', 12: 'TRUNC', 13: 'SYNC', 14: 'SEEK'}
for ln in op:
    if ln.startswith('@S'):
        for kv in ln.split()[1:]:
            k, v = kv.split('=')
            if k == 'ramrd': ramrd = int(v)
            elif k == 'rwbank': bank = int(v.lstrip('$'), 16)
        continue
    if ln.startswith('@W'):
        w = ln.split()
        if len(w) >= 4:
            addr = w[2].upper()
            if addr == 'C002': ramrd = 0
            elif addr == 'C003': ramrd = 1
            elif addr == 'C073': bank = int(w[3], 16)
        continue
    if ln.startswith('@'):
        continue
    try:
        f, rest = ln.split(' ', 1)
        fs = f.split('|')
        cyc = int(fs[0]); P = int(fs[6], 16)
        pc = int(rest.split(':', 1)[0], 16)
    except (ValueError, IndexError):
        continue
    b59 = ramrd == 1 and bank == 0x3B
    if len(fs) > 7 and fs[7].upper() == '1009':
        # A2-632: VFS_MOD stores the opcode with sty (Y), so sta-only
        # matching labelled CREATE/UNLINK as STAT. The opcode register
        # follows the mnemonic: A for sta, X for stx, Y for sty.
        if ' sta ' in rest:
            op_reg = int(fs[2], 16)
        elif ' stx ' in rest:
            op_reg = int(fs[3], 16)
        elif ' sty ' in rest:
            op_reg = int(fs[4], 16)
        else:
            op_reg = None
        if op_reg is not None and op_reg in OPS:
            last_op = op_reg              # the VREQ opcode being stored
    if prev is not None and stretch is not None:
        d = cyc - prev[0]
        key = sym(prev[1]) if prev[2] else f'main ${prev[1] & 0xFF00:04X}'
        stretch['f'][key] += d
    if pc == 0x104E and not in_dc:
        in_dc, dc = True, dc + 1
        dcs.append({'t0': cyc, 'max': 0, 'op': last_op})
    masked = bool(P & 4)
    if in_dc and masked and stretch is None:
        stretch = {'t0': cyc, 'f': Counter(), 'dc': dc, 'pc0': pc}
    elif stretch is not None and (not masked or not in_dc):
        stretch['len'] = cyc - stretch['t0']; stretch['pc1'] = pc
        stretches.append(stretch)
        dcs[stretch['dc']]['max'] = max(dcs[stretch['dc']]['max'], stretch['len'])
        stretch = None
    if pc == 0x1051 and in_dc:
        in_dc = False
        dcs[dc]['t1'] = cyc
    prev = (cyc, pc, b59)

print(f'downcalls: {len(dcs)}; masked stretches inside downcalls: {len(stretches)}')
for i, d in enumerate(dcs):
    print(f'  downcall {i} {OPS.get(d["op"], d["op"])!s:>6}: {d.get("t1", d["t0"]) - d["t0"]:>8} cycles, longest masked {d["max"]:>6}')
per = {}
for d in dcs:
    k = OPS.get(d['op'], str(d['op']))
    n, m = per.get(k, (0, 0))
    per[k] = (n + 1, max(m, d['max']))
print('max masked stretch per op: ' + ', '.join(f'{k} {m} ({n} calls)' for k, (n, m) in sorted(per.items())))
print('masked-stretch length histogram (cycles):')
for lo, hi in ((0, 1000), (1000, 5000), (5000, 17030), (17030, 10**9)):
    n = sum(1 for s in stretches if lo <= s['len'] < hi)
    print(f'  [{lo}, {hi if hi < 10**9 else "inf"}): {n}')
for s in sorted(stretches, key=lambda s: -s['len'])[:a.top]:
    print(f'\nstretch {s["len"]} cycles in downcall {s["dc"]} (${s["pc0"]:04X} -> ${s["pc1"]:04X}); by function (exclusive):')
    for k, v in s['f'].most_common(14):
        print(f'  {v:>7}  {k}')
