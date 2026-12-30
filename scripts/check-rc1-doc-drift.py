#!/usr/bin/env python3
"""RC1 doc-drift lint for the direct build's frozen-surface docs (A2-1170).

The A2-1166 pack refresh and the A2-1167 audit had to catch, by hand, prose
that still described retired kernel behavior. This gate makes those catches
permanent and cheap (<1 s, no build needed for the prose rules). It reads:

  * os/maux/direct/README.md
  * docs/architecture/banked-kernel-abi.md
  * docs/architecture/rc1-memory-map.md
  * docs/architecture/maux-optimization-playbook.md
  * docs/release/wozix-first-commit-audit.md (when present)

and fails on:

  1. Retired masked-TX prose -- `SER_HIWATER`, "holds the sender", "stops
     taking at", or the retired `0026` patch quoted as active behavior. A
     line that carries an explicit historical marker (`retired`, `was`,
     `wrote`, `wedge`, `the fix`, `A2-1132`/`A2-1141`, ...) is a
     changelog-style note and stays legal.
  2. Apple LC Bank 1 (`$D000-$DFFF`) called free/unused ("free", "unused",
     "empty", "no code", "available") on a line that never mentions the
     A2-1085/A2-1090 island (`island`, `B1_CALL`, `1,317`, `$D524`).
  3. The Bank-59 ledger invariant in `rc1-memory-map.md`: the `$BA9B`/533 B
     `--tmpfs` and `$B922`/910 B plain rows must be arithmetically correct
     against the fixed `$BCB0` page and, when
     `build/direct/obj/b59.bin.elf` is present, match its `__bank59_end`.
  4. The flat-reserve floor quoted by the docs (`>=512 B`, the ABI output
     block, "enforces the floors (flat N") must equal the constant in
     `scripts/check-banked-kernel-abi.py`.
  5. The flat-kernel end (`KSEG_LOW`) and free bytes, and the `__init`
     end (last staging byte) and free bytes, quoted by the docs must
     match the last direct build (`build/direct/maux/build/MAUXPLAY.SYSTEM`
     + `direct.map`). Skipped when that build is absent, like rule 3's ELF.

`--self-test` injects each drift class into a copy of the real docs (plus a
synthetic ledger for the numeric rules) and asserts the linter reports it,
and that a historical-marker line stays clean (negative control).

Usage:
    python3 -I -B scripts/check-rc1-doc-drift.py [--root DIR] [--self-test]
"""

import argparse
import os
import re
import subprocess
import sys

DOCS = [
    'os/maux/direct/README.md',
    'docs/architecture/banked-kernel-abi.md',
    'docs/architecture/rc1-memory-map.md',
    'docs/architecture/maux-optimization-playbook.md',
]
ABI_CHECK = 'scripts/check-banked-kernel-abi.py'
B59_ELF = os.path.join('build', 'direct', 'obj', 'b59.bin.elf')
FIXED_PAGE = 0xBCB0  # b59.ld ABI window start (ZP save area, A2-3676)
PT_HOLD = 0xA7E8     # flat-kernel limit; KSEG_LOW = 0x2000 + len(flat)
FLAT_BIN = os.path.join('build', 'direct', 'maux', 'build', 'MAUXPLAY.SYSTEM')
DIRECT_MAP = os.path.join('build', 'direct', 'obj', 'direct.map')
MAP_SEG = re.compile(r'^(\w+) +([0-9A-F]{6}) +([0-9A-F]{6}) +', re.MULTILINE)

# A changelog/rejection note, not an active-behavior claim.
HISTORICAL = re.compile(
    r'\b(retired|reverted|superseded|removed|replaced|rejected|rejection|'
    r'was|were|wrote|wedge|wedged|no longer|used to|previously|historical|'
    r'changelog|deadlock|spun|fixed|the fix|the bug|old|'
    r'A2-1132|A2-1141|A2-1146)\b', re.IGNORECASE)

RETIRED = [
    ('SER_HIWATER', re.compile(r'\bSER_HIWATER\b')),
    ('"holds the sender"', re.compile(r'holds the sender', re.IGNORECASE)),
    ('"stops taking at"', re.compile(r'stops? taking at', re.IGNORECASE)),
    ('patch 0026', re.compile(r'(?<![\w-])0026(?![\w-])')),
]
BANK1 = re.compile(r'(?:\bbank\s*1\b|\$D000\s*-\s*\$DFFF)', re.IGNORECASE)
FREEISH = re.compile(r'\b(free|unused|empty|no code|available)\b', re.IGNORECASE)
ISLAND = re.compile(r'(?:island|1,317|lcb1|\$D524)', re.IGNORECASE)

B59_TMPFS = re.compile(
    r'ends `\$([0-9A-Fa-f]{4})`,\s*\*\*(\d+)\s*B\*\*\s+below the fixed page `\$BCB0`')
B59_PLAIN = re.compile(r'plain build ends `\$([0-9A-Fa-f]{4})`\s*\((\d+)\s*B below\)')
FLAT_FLOOR_GE = re.compile(r'(?:≥|>=)\s*(\d{2,4})\s*B\s*\*{0,2}\s*flat\s+reserve', re.IGNORECASE)
FLAT_FLOOR_ABI = re.compile(r'flat:\s*\d+\s*B\s+free\s*\(floor\s*(\d+)\)', re.IGNORECASE)
FLAT_FLOOR_ENFORCES = re.compile(r'enforces the floors\s*\(flat\s*(\d+)', re.IGNORECASE)
ABI_FLOOR = re.compile(r"budget\('flat',[^,]+,\s*(\d+)\)")
ELF_END = re.compile(
    r'^\s*\d+:\s+([0-9a-fA-F]+)\s+0\s+NOTYPE\s+GLOBAL\s+DEFAULT\s+\d+\s+__bank59_end\b',
    re.MULTILINE)


def load_docs(root):
    docs = {}
    for rel in DOCS:
        path = os.path.join(root, rel)
        if os.path.isfile(path):
            with open(path, encoding='utf-8') as fh:
                docs[rel] = fh.read()
    return docs


def prose_findings(docs):
    """Rules 1-2: retired masked-TX prose and Bank-1-free claims."""
    findings = []
    for rel, text in sorted(docs.items()):
        for lineno, line in enumerate(text.splitlines(), 1):
            if HISTORICAL.search(line):
                continue
            for label, rx in RETIRED:
                if rx.search(line):
                    findings.append(
                        f'{rel}:{lineno}: retired masked-TX prose ({label}): '
                        f'{line.strip()[:96]}')
                    break
            if BANK1.search(line) and FREEISH.search(line) and not ISLAND.search(line):
                findings.append(
                    f'{rel}:{lineno}: Bank 1 called free/unused without the island: '
                    f'{line.strip()[:96]}')
    return findings


def bank59_findings(ledger, elf_end):
    """Rule 3: the Bank-59 ledger rows must be consistent and match the ELF."""
    findings = []
    rows = [('--tmpfs', B59_TMPFS.search(ledger)), ('plain', B59_PLAIN.search(ledger))]
    for label, m in rows:
        if not m:
            findings.append(
                f'rc1-memory-map: Bank-59 {label} row not found (expected '
                f'"ends `$XXXX`, **NNN B** below the fixed page `$BCB0`" / '
                f'"plain build ends `$XXXX` (NNN B below)")')
            continue
        end, margin = int(m.group(1), 16), int(m.group(2))
        if FIXED_PAGE - end != margin:
            findings.append(
                f'rc1-memory-map: Bank-59 {label} arithmetic: $BCB0 - ${end:04X} = '
                f'{FIXED_PAGE - end} B, doc says {margin} B')
    documented = [int(m.group(1), 16) for _, m in rows if m]
    if elf_end is not None and documented and elf_end not in documented:
        want = ', '.join('$%04X' % end for end in documented)
        findings.append(
            f'rc1-memory-map: Bank-59 live build __bank59_end $%04X matches neither '
            f'documented row ({want})' % elf_end)
    return findings


def flat_floor(abi_text):
    m = ABI_FLOOR.search(abi_text)
    return int(m.group(1)) if m else None


def flat_floor_findings(docs, abi_text):
    """Rule 4: the quoted flat-reserve floor must equal the checker constant."""
    findings = []
    floor = flat_floor(abi_text)
    if floor is None:
        return [f'{ABI_CHECK}: budget(\'flat\', ...) line not found']
    seen = 0
    ledger = docs.get('docs/architecture/rc1-memory-map.md', '')
    for lineno, line in enumerate(ledger.splitlines(), 1):
        for rx, group in ((FLAT_FLOOR_GE, 1), (FLAT_FLOOR_ABI, 1)):
            for num in rx.findall(line):
                seen += 1
                if int(num) != floor:
                    findings.append(
                        f'docs/architecture/rc1-memory-map.md:{lineno}: quoted flat '
                        f'floor {num} B != the checker constant {floor} B')
    for lineno, line in enumerate(docs.get('docs/architecture/banked-kernel-abi.md', '').splitlines(), 1):
        for num in FLAT_FLOOR_ENFORCES.findall(line):
            seen += 1
            if int(num) != floor:
                findings.append(
                    f'docs/architecture/banked-kernel-abi.md:{lineno}: quoted flat '
                    f'floor {num} B != the checker constant {floor} B')
    if not seen:
        findings.append(
            'rc1-memory-map: no flat-reserve floor claim found (expected the '
            '"≥NNN B flat reserve" row)')
    return findings


# A2-1239: the flat-kernel and __init headroom the docs quote must match the
# last direct build. The flat kernel's end is its exclusive limit `KSEG_LOW`
# (0x2000 + the flat image length); __init's end is the highest transient
# staging segment end in direct.map, and free = 0xB400 - 1 - that end.
FLAT_END = [
    re.compile(r'`\$2000-\$([0-9A-Fa-f]{4})`'),
    re.compile(r'`KSEG_LOW`\s*\$([0-9A-Fa-f]{4})'),
]
FLAT_FREE = [
    re.compile(r'flat kernel[^\n]*?\*\*([\d,]+) B free\*\*', re.IGNORECASE),
    re.compile(r'\|\s*Flat main kernel\s*\|[^\n]*?\*\*([\d,]+)\*\*\s*\|'),
]
INIT_END = [
    re.compile(r'`__init`[^\n]*?code and strings to `\$([0-9A-Fa-f]{4})`'),
    re.compile(r'`\$A800-\$([0-9A-Fa-f]{4})`\s*\|\s*\*\*\d+ B free\*\*'),
    re.compile(r'\|\s*__init[^\n]*?\|\s*\$A800\s*\|\s*\$([0-9A-Fa-f]{4})\s*\|'),
]
INIT_FREE = [
    re.compile(r'`__init`[^\n]*?\*\*(\d+) bytes? free\*\*'),
    re.compile(r'`\$A800-\$[0-9A-Fa-f]{4}`\s*\|\s*\*\*(\d+) B free\*\*'),
    re.compile(r'\|\s*__init[^\n]*?\|\s*\$B400\s*\|\s*(\d+)\s*\|'),
]
INIT_USED = [
    re.compile(r'strings are ([\d,]+) of 3,072 bytes'),
]


def read_live_budgets(root):
    """Flat/__init end + free from the last direct build, or None."""
    flat_path = os.path.join(root, FLAT_BIN)
    map_path = os.path.join(root, DIRECT_MAP)
    if not (os.path.isfile(flat_path) and os.path.isfile(map_path)):
        return None
    flat_end = 0x2000 + os.path.getsize(flat_path)   # KSEG_LOW
    with open(map_path, encoding='utf-8') as fh:
        segs = [(int(a, 16), int(b, 16)) for _, a, b in MAP_SEG.findall(fh.read())]
    ends = [end for start, end in segs if 0xA800 <= start < 0xB400]
    if not ends:
        return None
    init_end = max(ends)
    init_free = 0xB400 - 1 - init_end
    return {'flat_end': flat_end, 'flat_free': PT_HOLD - flat_end,
            'init_end': init_end, 'init_free': init_free,
            'init_used': 0xC00 - init_free}


def _claim_lines(patterns, docs):
    out = []
    for rel, text in sorted(docs.items()):
        for lineno, line in enumerate(text.splitlines(), 1):
            if HISTORICAL.search(line):
                continue
            for rx in patterns:
                for m in rx.finditer(line):
                    out.append((rel, lineno, m.group(1), line.strip()))
    return out


def live_budget_findings(docs, live):
    """Rule 5: flat/__init end + free bytes must match the last direct build."""
    if live is None:
        return []
    findings = []
    for label, patterns, key, base in (
            ('flat-kernel end', FLAT_END, 'flat_end', 16),
            ('flat-kernel free', FLAT_FREE, 'flat_free', 10),
            ('__init end', INIT_END, 'init_end', 16),
            ('__init free', INIT_FREE, 'init_free', 10),
            ('__init used', INIT_USED, 'init_used', 10)):
        want = live[key]
        shown = '$%04X' % want if base == 16 else str(want)
        claims = _claim_lines(patterns, docs)
        if not claims:
            findings.append('doc drift: no %s claim found (live %s)' % (label, shown))
            continue
        for rel, lineno, raw, line in claims:
            got = int(raw.replace(',', ''), base)
            if got != want:
                gotshown = '$%04X' % got if base == 16 else str(got)
                findings.append('%s:%d: %s %s != live %s: %s'
                                % (rel, lineno, label, gotshown, shown, line[:96]))
    return findings


def read_b59_end(root):
    """`__bank59_end` from the last direct build, or None when not built."""
    path = os.path.join(root, B59_ELF)
    if not os.path.isfile(path):
        return None
    for tool in ('readelf', 'llvm-readelf'):
        try:
            out = subprocess.run([tool, '-sW', path], capture_output=True,
                                 text=True, timeout=20)
        except (OSError, subprocess.SubprocessError):
            continue
        if out.returncode != 0:
            continue
        m = ELF_END.search(out.stdout)
        if m:
            return int(m.group(1), 16)
    return None


def check(root):
    docs = load_docs(root)
    missing = [rel for rel in DOCS if rel not in docs]
    if missing:
        print('check-rc1-doc-drift: missing doc(s): %s' % ', '.join(missing))
        return 2
    abi_path = os.path.join(root, ABI_CHECK)
    if not os.path.isfile(abi_path):
        print('check-rc1-doc-drift: missing %s' % ABI_CHECK)
        return 2
    with open(abi_path, encoding='utf-8') as fh:
        abi_text = fh.read()

    live = read_live_budgets(root)
    findings = []
    findings += prose_findings(docs)
    findings += bank59_findings(docs['docs/architecture/rc1-memory-map.md'],
                                read_b59_end(root))
    findings += flat_floor_findings(docs, abi_text)
    findings += live_budget_findings(docs, live)

    if findings:
        print('check-rc1-doc-drift: FAIL (%d finding(s))' % len(findings))
        for finding in findings:
            print('  %s' % finding)
        return 1
    elf = read_b59_end(root)
    print('check-rc1-doc-drift: PASS (%d docs; Bank-59: %s; flat floor %d B; '
          'flat %s; __init %s)'
          % (len(docs), '$%04X' % elf if elf is not None else 'no live b59 ELF',
             flat_floor(abi_text),
             '$%04X/%d B' % (live['flat_end'], live['flat_free']) if live else 'no build',
             '$%04X/%d B' % (live['init_end'], live['init_free']) if live else 'no build'))
    return 0


# ----------------------------------------------------------------- self-test

SELF_TEST_BUDGETS = (
    '| Flat kernel | `$2000-$A1FA` | 33,274 B; **1,518 B free** to `PT_HOLD` `$A7E8` |\n'
    '| __init | `$A800-$B3F6` | **9 B free** to `$B400` (floor 3) |\n'
    'strings are 3,063 of 3,072 bytes\n')
SELF_TEST_LIVE = {'flat_end': 0xA1FA, 'flat_free': 1518,
                  'init_end': 0xB3F6, 'init_free': 9, 'init_used': 3063}

SELF_TEST_LEDGER = (
    '| N-1 | VFS / `pdos.c` Minix library | linked image (`.bss` + `.noinit`, merged '
    '`--tmpfs`) ends `$BA9B`, **533 B** below the fixed page `$BCB0`; the plain '
    'build ends `$B922` (910 B below); soft stack gated by `scripts/check-b59-stack.py` |\n'
    '| Flat reserve | `$9F5A-$A7E7` | the **≥512 B** flat reserve gate\'s protected '
    'headroom (2,190 B now) |\n')


def self_test(root):
    docs = load_docs(root)
    missing = [rel for rel in DOCS if rel not in docs]
    if missing:
        print('check-rc1-doc-drift: SELF-TEST FAIL missing doc(s): %s'
              % ', '.join(missing))
        return 1
    with open(os.path.join(root, ABI_CHECK), encoding='utf-8') as fh:
        abi_text = fh.read()
    floor = flat_floor(abi_text)
    failures = []

    def expect(label, got, token):
        if token not in got:
            failures.append('%s: expected a finding containing %r, got %r'
                            % (label, token, got))

    readme = 'os/maux/direct/README.md'
    playbook = 'docs/architecture/maux-optimization-playbook.md'
    ledger = 'docs/architecture/rc1-memory-map.md'

    # Rule 1: each retired claim is caught, and a marked historical line is not.
    for label, line, token in (
            ('masked-tx SER_HIWATER', '\nThe masked-TX sampler holds the sender at SER_HIWATER.\n', 'SER_HIWATER'),
            ('masked-tx holds', '\nThe receive path holds the sender at the watermark.\n', 'holds the sender'),
            ('masked-tx 0026', '\nPatch 0026 provides the deterministic SSC flow control.\n', '0026')):
        copy = dict(docs)
        copy[readme] = copy[readme] + line
        got = ' | '.join(prose_findings(copy))
        expect(label, got, token)
    base = set(prose_findings(docs))
    copy = dict(docs)
    copy[readme] = copy[readme] + (
        '\nThe sampler used to hold the sender at SER_HIWATER before A2-1141.\n')
    if set(prose_findings(copy)) - base:
        failures.append('masked-tx historical control: marked historical line was flagged')

    # Rule 2: a Bank-1-free claim is caught; the island mention is legal.
    copy = dict(docs)
    copy[playbook] = copy[playbook] + (
        '\nApple LC Bank 1 ($D000-$DFFF) is free for new code.\n')
    expect('bank1-free', ' | '.join(prose_findings(copy)), 'Bank 1')
    copy = dict(docs)
    copy[playbook] = copy[playbook] + (
        '\nApple LC Bank 1 ($D000-$DFFF) holds the island; 1,317 B used.\n')
    if set(prose_findings(copy)) - base:
        failures.append('bank1 island control: island line was flagged')

    # Rule 3: the numeric ledger rules, with and without a live ELF value.
    if bank59_findings(SELF_TEST_LEDGER, None):
        failures.append('bank59 clean ledger: unexpected findings')
    if bank59_findings(SELF_TEST_LEDGER, 0xBA9B) or bank59_findings(SELF_TEST_LEDGER, 0xB922):
        failures.append('bank59 documented ELF variants: unexpected findings')
    if not bank59_findings(SELF_TEST_LEDGER, 0xBA8F):
        failures.append('bank59 wrong live ELF: not caught')
    if not bank59_findings(SELF_TEST_LEDGER.replace('$BA9B', '$BA8F'), 0xBA9B):
        failures.append('bank59 wrong documented end: not caught')
    if not bank59_findings(SELF_TEST_LEDGER.replace('**533 B**', '**545 B**'), 0xBA9B):
        failures.append('bank59 wrong margin arithmetic: not caught')

    # Rule 4: the flat floor claims, clean and injected.
    clean_docs = {ledger: SELF_TEST_LEDGER}
    if floor is None or flat_floor_findings(clean_docs, abi_text):
        failures.append('flat floor clean ledger: unexpected findings')
    bad_docs = {ledger: SELF_TEST_LEDGER.replace('≥512 B', '≥128 B')}
    if not flat_floor_findings(bad_docs, abi_text):
        failures.append('flat floor wrong claim: not caught')
    bad_abi = abi_text.replace(', %d)' % floor, ', %d)' % (floor * 2), 1)
    if not flat_floor_findings(clean_docs, bad_abi):
        failures.append('flat floor checker-constant mismatch: not caught')

    # Rule 5: the live flat/__init pins, clean and injected.
    live_docs = {ledger: SELF_TEST_BUDGETS}
    if live_budget_findings(live_docs, SELF_TEST_LIVE):
        failures.append('live budget clean snippet: unexpected findings')
    for label, bad in (
            ('flat end', SELF_TEST_BUDGETS.replace('$A1FA', '$A172')),
            ('flat free', SELF_TEST_BUDGETS.replace('1,518 B free', '2,190 B free')),
            ('__init end', SELF_TEST_BUDGETS.replace('$B3F6', '$B3F9')),
            ('__init free', SELF_TEST_BUDGETS.replace('**9 B free**', '**6 B free**')),
            ('__init used', SELF_TEST_BUDGETS.replace('3,063 of 3,072', '3,069 of 3,072'))):
        if not live_budget_findings({ledger: bad}, SELF_TEST_LIVE):
            failures.append('live budget %s: mutation not caught' % label)
    if not live_budget_findings(live_docs, dict(SELF_TEST_LIVE, flat_free=2190)):
        failures.append('live budget changed-live value: not caught')
    if live_budget_findings(live_docs, None):
        failures.append('live budget absent-build: should be skipped')

    if failures:
        for failure in failures:
            print('check-rc1-doc-drift: SELF-TEST FAIL %s' % failure)
        return 1
    print('check-rc1-doc-drift: SELF-TEST PASS '
          '(3 masked-TX injections + 1 historical control; Bank-1 injection + '
          'island control; 3 ledger arithmetic/live-ELF controls; 2 flat-floor '
          'controls; 5 live flat/__init budget mutations + 2 live-value controls)')
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', default=os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args(argv)
    if args.self_test:
        return self_test(os.path.abspath(args.root))
    return check(os.path.abspath(args.root))


if __name__ == '__main__':
    sys.exit(main())
