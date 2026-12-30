#!/usr/bin/env python3
"""A2-614 (N2, EMU): DEVADR ($BF10-$BF1F) accesses in a MAME A2_PROFILE trace.

Lists every instruction whose effective address is in $BF10-$BF1F, grouped by
PC, and whether it ran inside a VFS downcall (VRES `jsr P1_AUXCALL` $104E to
$1051) and inside an interrupt (from the 6502 IRQ/BRK push sequence: the
first instruction at MAIN_IRQ_SHIM $2990 until the matching RTI). Counts the
IRQs taken inside downcalls. Verdict FAIL if any IRQ-context instruction
touches DEVADR inside a downcall.

Usage: devadr-trace-check.py TRACE[.gz] [--shim 2990]
"""
import argparse, gzip
from collections import Counter

ap = argparse.ArgumentParser()
ap.add_argument('trace')
ap.add_argument('--shim', default='2990')
a = ap.parse_args()
shim = int(a.shim, 16)
op = gzip.open(a.trace, 'rt') if a.trace.endswith('.gz') else open(a.trace)
in_dc = False
irq_depth = 0
irqs_in_dc = 0
hits = Counter()
bad = Counter()
for ln in op:
    if ln.startswith('@'):
        continue
    try:
        f, rest = ln.split(' ', 1)
        fs = f.split('|')
        pc = int(rest.split(':', 1)[0], 16)
    except (ValueError, IndexError):
        continue
    if pc == 0x104E:
        in_dc = True
    if pc == shim:
        irq_depth += 1
        if in_dc:
            irqs_in_dc += 1
    ea = int(fs[7], 16) if len(fs) > 7 and fs[7] else -1
    if 0xBF10 <= ea <= 0xBF1F:
        key = (pc, in_dc, irq_depth > 0)
        hits[key] += 1
        if in_dc and irq_depth > 0:
            bad[pc] += 1
    if ' rti' in rest and irq_depth > 0:
        irq_depth -= 1
    if pc == 0x1051:
        in_dc = False
print(f'trace: {a.trace}')
print(f'IRQs taken inside VFS downcalls (entries at ${shim:04X}): {irqs_in_dc}')
print('instructions with an effective address in $BF10-$BF1F (pc, in downcall, in IRQ): count')
for (pc, dc, irq), n in sorted(hits.items()):
    print(f'  ${pc:04X}  downcall={"y" if dc else "n"}  irq={"y" if irq else "n"}  {n}')
print('VERDICT: ' + ('FAIL -- IRQ-context DEVADR access inside a downcall: ' +
                     ', '.join(f'${p:04X}' for p in bad) if bad else
                     'PASS -- no IRQ-context DEVADR access inside a downcall'))
