#!/usr/bin/env python3
"""A2-1509: static uniqueness guard for the OFT_* OFT_TYPE tags.

usage: check-oft-tags.py [EQU_FILE] [--self-test]

A2-1381 added `OFT_PTYM equ 6` beside the existing `OFT_SOCK equ 6`.
ca65 accepts duplicate equate values silently, and every OFT_TYPE test
in the kernel is an equality chain whose order decides which arm runs:
the socket arms after the PTY arms became unreachable, so every chip
socket was dispatched as a PTY master (0-byte TX/RX, EMFILE, the inetd
spawn wedge -- A2-1498).  This checker reads the patch-applied kernel
tree (default build/direct/maux/inc/mm.annex2.equ) and fails if two
different OFT_* names share a value.

--self-test builds a fixture with a duplicate and a control without,
and proves the checker catches the first and clears the second.  Run it
without --self-test for the live table.

A2-1522's check-oft-abi.py rebuilds the same table from
third_party/src/maux-patched plus the kernel patch stack before a build;
this one validates the patch-applied file the assembler actually reads,
so the two cover different failure surfaces.
"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT = ROOT / 'build/direct/maux/inc/mm.annex2.equ'
TAG = re.compile(r'^\s*(OFT_[A-Z0-9_]+)\s+equ\s+\$?([0-9A-Fa-f]+)\s*(;.*)?$')


def scan(text):
    """[(name, value)] in file order, plus [(name_a, name_b, value)] clashes."""
    tags = []
    for line in text.splitlines():
        m = TAG.match(line)
        if not m:
            continue
        name, raw = m.group(1), m.group(2)
        value = int(raw, 16) if line.split('equ', 1)[1].lstrip().startswith('$') else int(raw)
        tags.append((name, value))
    seen = {}
    clashes = []
    for name, value in tags:
        if value in seen and seen[value] != name:
            clashes.append((seen[value], name, value))
        seen.setdefault(value, name)
    return tags, clashes


def check(path):
    path = Path(path)
    if not path.is_file():
        return False, f'{path}: not found (build the direct kernel first)'
    tags, clashes = scan(path.read_text())
    if not tags:
        return False, f'{path}: no OFT_* equates found (wrong file or empty tree?)'
    if clashes:
        detail = '; '.join(f'{a} == {b} == {v}' for a, b, v in clashes)
        return False, f'{path}: duplicate OFT tag value(s): {detail}'
    return True, f'{path}: {len(tags)} OFT_* tags distinct'


def self_test():
    good = 'OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_PTYM equ 7\nOFT_PTYS equ 8\n'
    dup = 'OFT_FREE equ 0\nOFT_PIPE_R equ 1\nOFT_SOCK equ 6\nOFT_PTYM equ 6\nOFT_PTYS equ 7\n'
    ok1, why1 = scan_ok(good)
    ok2, why2 = scan_ok(dup)
    passed = ok1 and not ok2
    print(f'check-oft-tags --self-test: {"PASS" if passed else "FAIL"} '
          f'(control {ok1}: {why1}; duplicate {ok2}: {why2})')
    return 0 if passed else 1


def scan_ok(text):
    with tempfile.TemporaryDirectory() as d:
        p = Path(d) / 'mm.annex2.equ'
        p.write_text(text)
        return check(p)


def main():
    selftest = '--self-test' in sys.argv[1:]
    args = [a for a in sys.argv[1:] if a != '--self-test']
    rc = self_test() if selftest else 0
    # --self-test alone checks only the fixtures; the live table needs a
    # built tree and is skipped cleanly when there is none (a pre-build
    # checkout), exactly like check-oft-abi.py.
    if args:
        path = Path(args[0])
    elif selftest:
        path = None
    else:
        path = DEFAULT
        if not path.is_file():
            print(f'check-oft-tags: SKIP ({path} not built)')
            return rc
    if path is not None:
        ok, why = check(path)
        print(f'check-oft-tags: {"PASS" if ok else "FAIL"} ({why})')
        if not ok:
            rc = 1
    return rc


if __name__ == '__main__':
    sys.exit(main())
