#!/usr/bin/env python3
"""check-oft-abi.py -- A2-1522: the OFT_* tag table is ABI.

A2-1381 added `OFT_PTYM equ 6` next to the existing `OFT_SOCK equ 6` in
inc/mm.annex2.equ.  ca65 accepts duplicate equate values silently, and the
OFT_TYPE equality dispatch chains sent every chip socket down the PTY-master
arms (0-byte TX/RX, the four-socket EMFILE leak and the inetd wedge).  This
guard rebuilds the *effective* OFT_* equate block -- the maux-patched base
file plus the os/maux/direct/kernel/0*.patch hunks that touch
inc/mm.annex2.equ, applied in numeric order -- and fails if two names share a
value (or a tag reaches OFT_COUNT).

usage: check-oft-abi.py [--self-test] [--verbose]
exit: 0 PASS/SKIP (or a clean self-test), 1 on a collision/diagnostic
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / 'third_party/src/maux-patched/inc/mm.annex2.equ'
PATCH_DIR = ROOT / 'os/maux/direct/kernel'
TARGET = 'inc/mm.annex2.equ'
EQU = re.compile(r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s+equ\s+([^;\s]+)')


def value(tok):
    tok = tok.strip()
    if tok.startswith('$'):
        return int(tok[1:], 16)
    if re.match(r'^-?\d+$', tok):
        return int(tok)
    return tok


def parse_base(text, origin='base'):
    tags = {}
    for n, line in enumerate(text.splitlines(), 1):
        m = EQU.match(line)
        if m and m.group(1).startswith('OFT_'):
            tags[m.group(1)] = (value(m.group(2)), '%s:%d' % (origin, n))
    return tags


def apply_patch(tags, text, origin='patch'):
    target = None
    for n, line in enumerate(text.splitlines(), 1):
        m = re.match(r'^diff --git a/(\S+) b/', line)
        if m:
            target = m.group(1)
            continue
        if target != TARGET or line.startswith(('+++', '---')):
            continue
        if line.startswith('+'):
            m = EQU.match(line[1:])
            if m and m.group(1).startswith('OFT_'):
                tags[m.group(1)] = (value(m.group(2)), '%s:%d' % (origin, n))
        elif line.startswith('-'):
            m = EQU.match(line[1:])
            if m and m.group(1).startswith('OFT_') and m.group(1) in tags:
                del tags[m.group(1)]
    return tags


def effective_tags(base_text, patches, base_origin='base'):
    tags = parse_base(base_text, base_origin)
    for origin, text in patches:
        apply_patch(tags, text, origin)
    return tags


def collisions(tags):
    seen = {}
    bad = []
    for name, (val, origin) in sorted(tags.items(), key=lambda kv: (str(kv[1][0]), kv[0])):
        if val in seen:
            bad.append((val, seen[val], (name, origin)))
        else:
            seen[val] = (name, origin)
    return bad


def over_count(tags):
    count = tags.get('OFT_COUNT')
    bad = []
    if count is not None and isinstance(count[0], int):
        for name, (val, origin) in sorted(tags.items()):
            if name != 'OFT_COUNT' and isinstance(val, int) and val >= count[0]:
                bad.append((name, val, origin, count[0]))
    return bad


def report(tags, verbose=False):
    if verbose:
        for name, (val, origin) in sorted(tags.items()):
            print('  %-12s %-6s %s' % (name, val, origin))
    bad = collisions(tags)
    for val, (n1, o1), (n2, o2) in bad:
        print('check-oft-abi: FAIL %s (%s) and %s (%s) share the OFT_TYPE value %s'
              % (n1, o1, n2, o2, val))
    for name, val, origin, count in over_count(tags):
        print('check-oft-abi: FAIL %s = %s (%s) reaches OFT_COUNT = %s'
              % (name, val, origin, count))
    if bad or over_count(tags):
        return 1
    print('check-oft-abi: PASS (%d OFT_* equates distinct in %s: %s)'
          % (len(tags), TARGET,
             ' '.join('%s=%s' % (n, v) for n, (v, _) in sorted(tags.items()))))
    return 0


def live():
    if not BASE.exists():
        print('check-oft-abi: SKIP (%s is missing; seed the maux-patched tree)'
              % BASE.relative_to(ROOT))
        return 0
    patches = []
    for p in sorted(PATCH_DIR.glob('0*.patch')):
        patches.append((str(p.relative_to(ROOT)), p.read_text(errors='replace')))
    tags = effective_tags(BASE.read_text(errors='replace'), patches,
                          str(BASE.relative_to(ROOT)))
    return report(tags, '--verbose' in sys.argv)


def selftest():
    fails = []

    def case(name, ok, why=''):
        print('  %s %s%s' % ('ok  ' if ok else 'FAIL', name, (' [%s]' % why) if why and not ok else ''))
        if not ok:
            fails.append(name)

    base = ('OFT_FREE    equ   0                ;OFT_TYPE tag: slot unused\n'
            'OFT_PIPE_R  equ   1                ;OFT_TYPE tag: pipe read\n'
            'OFT_FILE    equ   3                ;OFT_TYPE tag: ProDOS\n'
            'OFT_SOCK    equ   6                ;OFT_TYPE tag: chip socket\n'
            'OFT_BLK     equ   4                ;OFT_TYPE tag: block\n'
            'OFT_COUNT   equ   16               ;HARD LIMIT\n')
    add_ok = ('diff --git a/inc/mm.annex2.equ b/inc/mm.annex2.equ\n'
              '@@ -200,2 +200,3 @@\n'
              ' OFT_SOCK    equ   6\n'
              '+OFT_PTYM    equ   7                ;OFT_TYPE tag: PTY master\n'
              '+OFT_PTYS    equ   8                ;OFT_TYPE tag: PTY slave\n')
    add_dup = ('diff --git a/inc/mm.annex2.equ b/inc/mm.annex2.equ\n'
               '@@ -200,2 +200,3 @@\n'
               ' OFT_SOCK    equ   6\n'
               '+OFT_PTYM    equ   6                ;OFT_TYPE tag: PTY master\n')
    add_other = ('diff --git a/inc/sc.proc.equ b/inc/sc.proc.equ\n'
                 '@@ -1,1 +1,2 @@\n'
                 '+OFT_COUNT   equ   3\n')
    remove_and_move = ('diff --git a/inc/mm.annex2.equ b/inc/mm.annex2.equ\n'
                       '@@ -1,1 +1,2 @@\n'
                       '-OFT_SOCK    equ   6\n'
                       '+OFT_SOCK    equ   7\n')

    t = effective_tags(base, [('a.patch', add_ok)])
    case('clean table + distinct additions PASS', not collisions(t) and not over_count(t))

    t = effective_tags(base, [('b.patch', add_dup)])
    dup = collisions(t)
    case('duplicate OFT_PTYM equ 6 at OFT_SOCK equ 6 FAILs',
         len(dup) == 1 and dup[0][0] == 6
         and {dup[0][1][0], dup[0][2][0]} == {'OFT_PTYM', 'OFT_SOCK'},
         repr(dup))

    t = effective_tags(base, [('c.patch', add_other)])
    case('a duplicate in another file is ignored', not collisions(t))

    t = effective_tags(base, [('d.patch', remove_and_move)])
    case('a -/+ move keeps the table unique', not collisions(t) and t['OFT_SOCK'][0] == 7)

    t = effective_tags(base + 'OFT_HUGE     equ   17\n', [])
    case('a tag of OFT_COUNT or more FAILs', bool(over_count(t)), repr(over_count(t)))

    if fails:
        print('check-oft-abi: self-test FAIL (%d case(s): %s)' % (len(fails), ', '.join(fails)))
        return 1
    print('check-oft-abi: self-test PASS')
    return 0


def main():
    if '--self-test' in sys.argv:
        return selftest()
    return live()


if __name__ == '__main__':
    sys.exit(main())
