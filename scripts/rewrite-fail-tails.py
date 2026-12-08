#!/usr/bin/env python3
"""A2-625: rewrite the flat PRC_FAIL_A error tails found by fail-tails.py.

  nosec: lda #imm / jsr PRC_FAIL_A / rts        -> lda #imm / jmp PRC_FAIL_A
  sec:   lda #imm / jsr PRC_FAIL_A / sec / rts  -> lda #imm / jmp PRC_FAIL_S

PRC_FAIL_A ends in rts and never reads its return address or stack depth
(sta K_RESULT / lda #1 / sta K_RESULT_ERR / jsr PRC_SEL_CRBNK / rts), so the
tail call runs the same instructions in the same order and returns to the
same caller with the same A/X/Y/flags, 2 B shallower. PRC_FAIL_S is
jsr PRC_FAIL_A / sec / rts (5 B, next to PRC_FAIL_A).

Usage: rewrite-fail-tails.py SITES.json MAUX_SRC_DIR   (src/test is the listing's base)
Each deleted sec/rts line must be exactly that instruction (a trailing
comment moves onto a comment-only line), else the script aborts.
"""
import json, os, re, sys
from collections import defaultdict

sites = json.load(open(sys.argv[1]))
base = os.path.join(sys.argv[2], 'src', 'test')
by_file = defaultdict(list)
for s in sites:
    by_file[os.path.normpath(os.path.join(base, s['file']))].append(s)
ins_re = re.compile(r'^(\s+)(\w+)(?:(\s+)([^\s;]*))?(\s*)(;.*)?$')
changed = 0
for path, ss in sorted(by_file.items()):
    lines = open(path).read().split('\n')
    for s in sorted(ss, key=lambda s: -s['lines'][0]):
        ln = [n - 1 for n in s['lines']]
        jsr = lines[ln[1]]
        assert re.search(r'\bjsr\s+PRC_FAIL_A\b', jsr), (path, s, jsr)
        tgt = 'PRC_FAIL_A' if s['family'] == 'nosec' else 'PRC_FAIL_S'
        lines[ln[1]] = re.sub(r'\bjsr(\s+)PRC_FAIL_A\b', lambda m: 'jmp' + m.group(1) + tgt, jsr, count=1)
        want = ['sec', 'rts'] if s['family'] == 'sec' else ['rts']
        for k, mn in zip(ln[2:][::-1], want[::-1]):
            m = ins_re.match(lines[k])
            assert m and m.group(2).lower() == mn and not m.group(4), (path, k + 1, lines[k])
            if m.group(6):           # keep the comment on a comment-only line
                lines[k] = ' ' * 34 + m.group(6)
            else:
                del lines[k]
        changed += 1
    open(path, 'w').write('\n'.join(lines))
print(f'rewrote {changed} sites in {len(by_file)} files')
