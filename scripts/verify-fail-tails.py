#!/usr/bin/env python3
"""A2-625: verify the PRC_FAIL_A tail rewrite from the before/after listings.

Compares the flat code streams (source text of every Code line, $2000-$BFFF,
in listing order). Every difference must be one rewritten site, either
  nosec: jsr PRC_FAIL_A / rts        -> jmp PRC_FAIL_A
  sec:   jsr PRC_FAIL_A / sec / rts  -> jmp PRC_FAIL_S
with the preceding lda #imm unchanged, or the new PRC_FAIL_S stub
(jsr PRC_FAIL_A / sec / rts) inserted once. Anything else fails.

Usage: verify-fail-tails.py BEFORE_LISTING AFTER_LISTING
"""
import difflib, re, sys

code_re = re.compile(r'^\s*\d+ \|\s*\d+\s+(\S+)\s+(\d+) \| Code\s+\|.*\| 00/([0-9A-F]{4}) : [0-9A-F ]+\|\s?(.*)$')

def stream(path):
    out = []
    for ln in open(path, errors='replace'):
        m = code_re.match(ln.rstrip('\n'))
        if not m or not 0x2000 <= int(m.group(3), 16) < 0xC000:
            continue
        src = m.group(4).split(';')[0]
        toks = src.split()
        if src and not src[0].isspace():
            toks = toks[1:]            # drop the label column
        out.append(' '.join(toks).lower())
    return out

a, b = stream(sys.argv[1]), stream(sys.argv[2])
sm = difflib.SequenceMatcher(a=a, b=b, autojunk=False)
nos = sec = stub = 0
bad = []
for tag, i1, i2, j1, j2 in sm.get_opcodes():
    if tag == 'equal':
        continue
    old, new = a[i1:i2], b[j1:j2]
    if old == ['jsr prc_fail_a', 'rts'] and new == ['jmp prc_fail_a'] and a[i1 - 1].startswith('lda #'):
        nos += 1
    elif old == ['jsr prc_fail_a', 'sec', 'rts'] and new == ['jmp prc_fail_s'] and a[i1 - 1].startswith('lda #'):
        sec += 1
    elif old == [] and stub == 0 and new in (['jsr prc_fail_a', 'sec', 'rts'],
                                             ['rts', 'jsr prc_fail_a', 'sec']):
        # the second form is the same insertion aligned one line earlier
        # (PRC_FAIL_A's own rts matched as the stub's)
        stub += 1
    else:
        bad.append((tag, old, new, i1))
print(f'flat code lines: before {len(a)}, after {len(b)}')
print(f'rewritten: nosec {nos}, sec {sec}; stub inserted: {stub}')
for x in bad[:20]:
    print('UNEXPECTED', x)
ok = not bad and stub == 1
print('VERDICT: ' + ('PASS -- only the tail rewrites and the stub differ' if ok else 'FAIL'))
sys.exit(0 if ok else 1)
