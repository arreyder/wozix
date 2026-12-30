#!/usr/bin/env python3
"""A2-614 (N2): can any maux IRQ-side path read ProDOS DEVADR ($BF10-$BF1F)?

Static closure over the Merlin listing (MAUXPLAY.SYSTEM_Output.txt): start at a
generous set of IRQ-side roots (every ISR/tick/serial/Mockingboard/hook entry
named in the symbol table) and follow fall-through, branches, JSR and JMP to
absolute targets. Indirect JMPs end a path; their possible targets are covered
by the root set (all hook defaults are roots). Then list every instruction
whose operand names $BF10-$BF1F (directly, as {$BF10}+n, or via the
RD_NODEV row pointer) and say whether the closure reaches it.

Usage: devadr-irq-audit.py LISTING
"""
import re, sys

lst = sys.argv[1]
rows = []      # (addr, label, mnemonic, operand, srcfile:line)
syms = {}
code_re = re.compile(r'^\s*\d+ \|\s*\d+\s+(\S+)\s+(\d+) \| Code\s+\|.*\| 00/([0-9A-F]{4}) : [0-9A-F ]+\|\s?(.*)$')
sym_re = re.compile(r'^\s+([A-Za-z_][A-Za-z0-9_]*) =\s+\$([0-9A-F]{4})\s*$')
for ln in open(lst, errors='replace'):
    m = code_re.match(ln.rstrip('\n'))
    if m:
        src = m.group(4)
        lab = None
        if src and not src[0].isspace():
            lab, _, src = src.partition(' ')
        parts = src.split(';', 1)[0].split()
        mn = parts[0].lower() if parts else ''
        opnd = parts[1] if len(parts) > 1 else ''
        rows.append((int(m.group(3), 16), lab, mn, opnd, f'{m.group(1)}:{m.group(2)}'))
        continue
    m = sym_re.match(ln)
    if m:
        syms.setdefault(m.group(1), int(m.group(2), 16))
rows.sort()
idx = {a: i for i, (a, *_r) in enumerate(rows)}
local = {}
for a, lab, *_r in rows:
    if lab:
        local.setdefault(lab, a)

def target(opnd, here):
    o = opnd.strip('{}')
    if re.fullmatch(r'\$[0-9A-F]{4}', o):
        return int(o[1:], 16)
    if o in local:
        return local[o]
    if o in syms:
        return syms[o]
    return None

root_pat = re.compile(r'(IRQ|ISR|TICK|TTY_POLL|SERIRQ|_HK|HOOK|NET_ISR|MB_SVC|ACIA_SVC)')
roots = sorted({v for k, v in syms.items() if root_pat.search(k) and v in idx})
seen, work = set(), list(roots)
END = {'rts', 'rti', 'brk'}
while work:
    a = work.pop()
    while a in idx and a not in seen:
        seen.add(a)
        _, _, mn, opnd, _ = rows[idx[a]]
        if mn in ('jsr', 'jmp') and not opnd.startswith('('):
            t = target(opnd, a)
            if t is not None:
                work.append(t)
            if mn == 'jmp':
                break
        elif mn == 'jmp' or mn in END:
            break
        elif mn.startswith('b') and mn not in ('bit',) and len(mn) == 3:
            t = target(opnd, a)
            if t is not None:
                work.append(t)
            if mn == 'bra':
                break
        i = idx[a] + 1
        if i >= len(rows):
            break
        a = rows[i][0]

hits = []
for a, lab, mn, opnd, src in rows:
    o = opnd.upper()
    if '$BF1' in o or 'RD_NODEV' in o:
        hits.append((a, mn, opnd, src, a in seen))
print(f'listing: {lst}')
print(f'IRQ-side roots ({len(roots)}): ' + ', '.join(
    sorted(k for k, v in syms.items() if v in roots and root_pat.search(k))))
print(f'instructions reachable from those roots: {len(seen)} of {len(rows)}')
print('instructions naming $BF10-$BF1F (DEVADR / RD_NODEV):')
for a, mn, opnd, src, r in hits:
    print(f'  ${a:04X}  {mn} {opnd:<14} {src:<26} IRQ-reachable: {"YES" if r else "no"}')
bad = [h for h in hits if h[4]]
print('VERDICT: ' + ('FAIL -- an IRQ-side path can read DEVADR' if bad else
                     'PASS -- no IRQ-side path reaches a DEVADR reference'))
sys.exit(1 if bad else 0)
