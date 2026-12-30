#!/usr/bin/env python3
"""A2-625: find the flat PRC_FAIL_A error tails in a maux play listing.

Families (byte patterns, consecutive code lines, flat $2000-$BFFF only):
  sec:   lda #imm / jsr PRC_FAIL_A / sec / rts   (A9 xx 20 lo hi 38 60)
  nosec: lda #imm / jsr PRC_FAIL_A / rts         (A9 xx 20 lo hi 60)
A site qualifies only if the jsr/sec/rts lines carry no label (so nothing can
branch into the middle of the tail; a label on the lda line is fine) and the
four/three lines are adjacent in the listing and in memory.

Usage: fail-tails.py LISTING [--json OUT]
Prints a per-family table and the expected flat saving:
  nosec -> lda #imm / jmp PRC_FAIL_A          (1 B per site, no stub)
  sec   -> lda #imm / jmp PRC_FAIL_S          (2 B per site, 5 B stub)
"""
import json, re, sys

lst = sys.argv[1]
out = sys.argv[3] if len(sys.argv) > 3 and sys.argv[2] == '--json' else None
code_re = re.compile(r'^\s*\d+ \|\s*\d+\s+(\S+)\s+(\d+) \| (\w[\w ]*?)\s+\|.*\| 00/([0-9A-F]{4})(?: : ([0-9A-F ]+?))?\s*\|\s?(.*)$')
rows = []
fail = None
for ln in open(lst, errors='replace'):
    m = re.match(r'^\s+PRC_FAIL_A =\s+\$([0-9A-F]{4})\s*$', ln)
    if m:
        fail = int(m.group(1), 16)
    m = code_re.match(ln.rstrip('\n'))
    if not m:
        continue
    f, line, typ, addr, obj, src = m.groups()
    if typ.strip() != 'Code':
        continue
    label = None
    if src and not src[0].isspace():
        label = src.split()[0]
    rows.append(dict(file=f, line=int(line), addr=int(addr, 16),
                     obj=(obj or '').split(), label=label, src=src))
assert fail, 'PRC_FAIL_A not in the symbol table'
lo, hi = fail & 0xFF, fail >> 8
sites = []
i = 0
while i < len(rows) - 2:
    a, b = rows[i], rows[i + 1]
    if (a['obj'][:1] == ['A9'] and len(a['obj']) == 2 and
            b['obj'] == ['20', f'{lo:02X}', f'{hi:02X}'] and
            0x2000 <= a['addr'] < 0xC000 and b['addr'] == a['addr'] + 2 and
            a['file'] == b['file'] and b['label'] is None):
        c = rows[i + 2]
        fam = None
        if c['obj'] == ['38'] and c['label'] is None and i + 3 < len(rows):
            d = rows[i + 3]
            if d['obj'] == ['60'] and d['label'] is None and \
                    c['addr'] == b['addr'] + 3 and d['addr'] == c['addr'] + 1:
                fam = ('sec', [a, b, c, d])
        elif c['obj'] == ['60'] and c['label'] is None and c['addr'] == b['addr'] + 3:
            fam = ('nosec', [a, b, c])
        if fam:
            sites.append(dict(family=fam[0], file=a['file'], addr=a['addr'],
                              lines=[r['line'] for r in fam[1]]))
            i += len(fam[1])
            continue
    i += 1
n_sec = sum(1 for s in sites if s['family'] == 'sec')
n_nos = sum(1 for s in sites if s['family'] == 'nosec')
files = sorted({s['file'] for s in sites})
print(f'listing: {lst}; PRC_FAIL_A = ${fail:04X}')
print(f'sec family:   {n_sec} sites -> {2 * n_sec} B - 5 B stub = {2 * n_sec - 5} B')
print(f'nosec family: {n_nos} sites -> {n_nos} B (tail call, no stub)')
print(f'expected flat saving: {2 * n_sec - 5 + n_nos} B over {len(files)} files')
for s in sites:
    print(f"  {s['family']:<5} ${s['addr']:04X} {s['file']}:{s['lines'][0]}")
if out:
    json.dump(sites, open(out, 'w'), indent=1)
