#!/usr/bin/env python3
"""A2-906: the VFS bank's soft stack, from the linked ELF (HOST).

usage: check-b59-stack.py BANK_ELF LLVM_OBJDUMP [LIMIT]

The bank's C software stack grows down from $C000; A2-3676 moved the register
save and mailbox from $BBD0-$BBFF up to $BCB0-$BCDF, so the gated 800 B stack
window is $BCE0-$BFFF (the link ASSERT in b59.ld keeps the ABI page below the
800 B floor). llvm-mos reserves a frame by adding a negative 16-bit constant
to the stack pointer in $00/$01 (lda $0 / adc #lo /
sta $0 / lda $1 / adc #$ff.. / sta $1); the call graph from __bank59_run gives
the deepest chain. Fails over LIMIT bytes (default 800). A chain through a
call by pointer (the block read and write callbacks) is assembly with no
frame, so the graph is complete.
"""
import re
import subprocess
import sys

elf, objdump = sys.argv[1], sys.argv[2]
limit = int(sys.argv[3]) if len(sys.argv) > 3 else 800
dis = subprocess.run([objdump, '-d', '--no-show-raw-insn', elf], capture_output=True,
                     text=True, check=True).stdout.split('\n')

funcs = {}
cur = None
win = []
for line in dis:
    m = re.match(r'[0-9a-f]{8} <(\S+)>:', line)
    if m:
        cur = m[1]
        funcs[cur] = {'frame': 0, 'calls': set()}
        win = []
        continue
    if cur is None:
        continue
    m = re.match(r'\s+[0-9a-f]+:\s+(\S+)\s*(.*)$', line)
    if not m:
        continue
    op, arg = m[1], m[2]
    t = re.search(r'<([A-Za-z_0-9.]+)(?:\+0x[0-9a-f]+)?>', arg)
    if t and (op == 'jsr' or (op == 'jmp' and '+0x' not in arg and t[1] != cur)):
        funcs[cur]['calls'].add(t[1])
    win.append((op, arg))
    w = win[-6:]
    if len(w) == 6 and w[0][0] == 'lda' and w[0][1].startswith('$0 ') and w[1][0] == 'adc' \
            and w[2][0] == 'sta' and w[2][1].startswith('$0 ') and w[3][0] == 'lda' \
            and w[3][1].startswith('$1 ') and w[4][0] == 'adc' and w[5][0] == 'sta':
        lo = int(w[1][1].split('#$')[1].split()[0], 16)
        hi = int(w[4][1].split('#$')[1].split()[0], 16)
        if hi >= 0xF0:
            funcs[cur]['frame'] = max(funcs[cur]['frame'], 65536 - (hi << 8 | lo))

memo = {}


def depth(f, stack=()):
    if f not in funcs or f in stack:
        return 0
    if f not in memo:
        memo[f] = funcs[f]['frame'] + max([depth(c, stack + (f,)) for c in funcs[f]['calls']] or [0])
    return memo[f]


worst = depth('__bank59_run')
path, f, seen = [], '__bank59_run', set()
while f in funcs and f not in seen:
    seen.add(f)
    path.append('%s %d' % (f, funcs[f]['frame']))
    nxt = max(funcs[f]['calls'] - seen, key=depth, default=None)
    if nxt is None or depth(nxt) <= 0:
        break
    f = nxt
print('bank-59 soft stack: worst chain %d bytes (limit %d of 800 gated bytes $BCE0-$BFFF): %s' % (worst, limit, ' > '.join(path[:6])))
sys.exit(0 if worst <= limit else 1)
