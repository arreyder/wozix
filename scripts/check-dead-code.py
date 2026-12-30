#!/usr/bin/env python3
"""Static dead-code gate for the direct kernel (A2-1154, P6.2).

Promotes the A2-1081/A2-1090 comment-stripped call-graph audit into a
Tier-1 CI gate. It parses the built direct Merlin listing
(`build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt`, which carries the
flat kernel plus the LSEG/LSEG2/KSEG modules) and the ca65 Bank-1 island
listing (`build/direct/obj/bank1.lst`), computes reachability from the
real roots, and fails non-zero when an unreachable routine of at least
`--min-size` bytes (default 16) appears in one of the five direct
components:

  * LSEG   main `$1300-$1AFF` (loopseg/serlseg/pollnb)
  * FLAT   main `$2000-$A7FF` (kernel + playtestb launcher)
  * LSEG2  LC bank 2 `$D000-$D3FF`
  * KSEG   LC bank 2 `$D400-$DFFF`
  * BANK1  the Apple LC bank 1 island (bank1.lst)

Roots (A2-1090 closure):

  * every label defined in `ffpage.s` (the `$FF00` vector page image),
  * every `dfb <label>` in the `kdisp.s` syscall dispatch table,
  * the indirect hook targets installed by `lda #<target` /
    `lda #>target` + `sta K_TICK_HOOK|K_INTR_HOOK|K_STOP_HOOK|KSTAT_TCKT`
    (and `K_*_HOOK+1`),
  * every label referenced from the direct glue sources
    (`os/maux/direct/**/*.s|*.inc|*.equ`, which includes `direct.s`'s
    `__init`),
  * every `.export` label in the Bank-1 island listing,
  * every target named by the kernel's bank-trampoline idiom
    (`jsr KSEG_CALL` / `jsr B1_CALL` followed by `da <sym>` or
    `da {$ADDR}`, A2-1490): the operand word names the routine that
    actually runs, and the trampoline itself can be entered from the
    Bank-1 island or an indirect cell the flat listing cannot see, so
    the target is reachable even when the enclosing label looks dead
    in the flat graph.

Comment stripping is strict (`;` to end of line, column-1 `*` lines) so a
comment-only mention can never create a fake edge (the A2-1077 bug that
hid the hosted KSEG loader from the first audit).

`--self-test` builds a synthetic listing pair in a temp dir and asserts
three controls: an injected unreachable 32 B routine is caught (exit 1),
a routine mentioned only in `;`/`*` comments stays dead, and a reachable
routine is not flagged.

Usage:
    python3 -I -B scripts/check-dead-code.py [--root DIR]
        [--listing PATH] [--bank1 PATH] [--glue DIR] [--min-size N]
        [--json PATH] [--self-test]
"""

import argparse
import bisect
import collections
import glob
import json
import os
import re
import sys
import tempfile
import time

# ---------------------------------------------------------------- parsing

# Merlin listing columns:
#  Line | # File Line | Line Type | MX | Reloc | Size | Address Object | Source
MERLIN_RE = re.compile(
    r'^\s*\d+\s*\|\s*\d+\s+(\S+)\s+(\d+)\s*\|\s*(\w+)\s*\|'
    r'\s*[\dA-F]+\s*\|\s*[^|]*\|\s*(\d+)\s*\|'
    r'\s*([0-9A-F]{2})/([0-9A-F]{4})(?:\s*:[0-9A-F ]*)?\s*\|(.*)$'
)
OPCODES = set(
    'adc and asl bcc bcs beq bit bmi bne bpl bra brk bvc bvs clc cld cli '
    'clv cmp cpx cpy dec dex dey eor inc inx iny jmp jsr lda ldx ldy lsr '
    'nop ora pha php phx phy pla plp plx ply rol ror rti rts sbc sec sed '
    'sei sta stx sty stz tax tay trb tsb tsx txa txs tya tyx'.split()
)
DIRECTIVES = set(
    'equ org put ds dfb da dw db str ddb incbin hex asc asm end lst cyc '
    'usr xc m8 mx anop assert err'.split()
)
LABEL_TOKEN_RE = re.compile(r'[A-Za-z_][A-Za-z0-9_]*')
TRAMPOLINE_JSR_RE = re.compile(r'\bjsr\s+(KSEG_CALL|B1_CALL)\b')
TRAMPOLINE_DA_RE = re.compile(
    r'\bda\s+(?:\{\$([0-9A-Fa-f]{4})\}|([A-Za-z_][A-Za-z0-9_]*))')

# Audited allowlist: unreachable labels that are intentional and must not
# fail the gate. Keep every entry justified; the checker reports when an
# allowlisted label is (or stops being) dead so stale entries surface.
ALLOWLIST = {
    # 4 B CSEG helper that cutseg.s calls; the CSEG is assembled but never
    # staged in the direct image (A2-1081 feedback 3). Below the 16 B
    # threshold today, kept here so a future size change is still audited.
    'VFS_SYNC': 'CSEG ABI stub kept for cutseg.s (A2-1081 feedback 3)',
    # 1 B CSEG page counter read by cutseg.s (same A2-1081 note).
    'KL_PGCNT': 'CSEG page counter kept for cutseg.s (A2-1081 feedback 3)',
    # A2-3037: the vroot insert/delete/mount-check cluster (VR_INS,
    # VR_DEL, VR_MNTCK, MC_CMP, MC_KEEP) and LZ_DROPALL were reclaimed by
    # direct kernel patch 0053; their allowlist entries are gone.
}


def strip_comment(text):
    """Strict Merlin comment stripping: `;` to EOL, column-1 `*` lines."""
    i = text.find(';')
    if i >= 0:
        text = text[:i]
    if text.lstrip().startswith('*'):
        return ''
    return text


def source_of(rest):
    return rest[1:] if rest.startswith(' ') else rest


def is_label_line(src):
    if not src or src[0] in ' \t':
        return False
    tok = src.split()[0]
    if not re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', tok):
        return False
    if tok.lower() in OPCODES or tok.lower() in DIRECTIVES:
        return False
    return True


def parse_merlin(path):
    """Return (records, labels, spans, edges).

    records: (file, line, type, size, addr, source)
    labels:  label -> (file, addr)
    spans:   label -> bytes of Code/Data in its address span
    edges:   label -> set(referenced labels)
    """
    records = []
    with open(path, errors='replace') as fh:
        for line in fh:
            m = MERLIN_RE.match(line)
            if m:
                records.append((m.group(1), int(m.group(2)), m.group(3),
                                int(m.group(4)), int(m.group(6), 16), m.group(7)))

    labels = {}
    per_file = collections.defaultdict(list)   # public labels: spans/findings
    all_labels = collections.defaultdict(list)  # + local labels: graph/fall-through
    for f, _lno, typ, _size, addr, rest in records:
        src = strip_comment(source_of(rest))
        if not is_label_line(src):
            continue
        tok = src.split()[0]
        if tok in labels:
            continue
        labels[tok] = (f, addr)
        # Only address-space definitions (a label on an Empty/Code/Data
        # line) may claim a span; an `equ` line is a value alias and must
        # not absorb the code that follows it (TTY_ISL_N equ 64 bug).
        if typ in ('Empty', 'Code', 'Data'):
            all_labels[f].append((addr, tok))
            if not (tok.startswith('_') or tok.startswith('ozunid_')):
                per_file[f].append((addr, tok))
    for f in per_file:
        per_file[f].sort()
    for f in all_labels:
        all_labels[f].sort()

    # One pass for spans: enclosing label by bisect on the file's labels.
    # `spans` counts Code+Data; `code_spans` only executable bytes, so a
    # pure data table is not reported as an unreachable routine.
    spans = collections.Counter()
    code_spans = collections.Counter()
    file_addrs = {f: [a for a, _ in lst] for f, lst in per_file.items()}
    for f, _lno, typ, size, addr, _rest in records:
        if typ not in ('Code', 'Data') or f not in per_file:
            continue
        lst = per_file[f]
        i = bisect.bisect_right(file_addrs[f], addr) - 1
        if i >= 0:
            spans[lst[i][1]] += size
            if typ == 'Code':
                code_spans[lst[i][1]] += size

    # Edges from Code/Data source tokens (comments already stripped),
    # plus absolute `{$ADDR}` calls resolved to the label at that address
    # (e.g. `jsr {$A803}` glue calls and `jsr $D009` island vectors do
    # not name a symbol).
    edges = collections.defaultdict(set)
    all_file_addrs = {f: [a for a, _ in lst] for f, lst in all_labels.items()}
    by_addr = {}
    for tok, (f, addr) in labels.items():
        by_addr.setdefault(addr, tok)
    for f, _lno, typ, _size, addr, rest in records:
        if typ not in ('Code', 'Data') or f not in all_labels:
            continue
        src = strip_comment(source_of(rest))
        if not src:
            continue
        lst = all_labels[f]
        i = bisect.bisect_right(all_file_addrs[f], addr) - 1
        if i < 0:
            continue
        encl = lst[i][1]
        defining = src.split()[0] if is_label_line(src) else None
        for m in LABEL_TOKEN_RE.finditer(src):
            tok = m.group(0)
            if tok in labels and tok != defining:
                edges[encl].add(tok)
        if typ == 'Code':
            for m in re.finditer(r'\{\$([0-9A-Fa-f]{4})\}', src):
                tok = by_addr.get(int(m.group(1), 16))
                if tok and tok != encl:
                    edges[encl].add(tok)
    # Fall-through edges: code that runs off the end of a label into the
    # next label is reachable without naming it. The last instruction of
    # the span decides (`jmp`/`rts`/`rti`/`brk`/`bra` do not fall through).
    terminators = {'jmp', 'rts', 'rti', 'brk', 'bra'}
    per_file_code = collections.defaultdict(list)
    for f, _lno, typ, _size, addr, rest in records:
        if typ == 'Code' and f in all_labels:
            src = strip_comment(source_of(rest))
            mnem = next((t.lower() for t in src.split() if t.lower() in OPCODES), '')
            per_file_code[f].append((addr, mnem))
    for f, lst in all_labels.items():
        code = sorted(per_file_code.get(f, []))
        for i in range(len(lst) - 1):
            a, ta = lst[i]
            b, tb = lst[i + 1]
            span = [mn for ad, mn in code if a <= ad < b]
            if span and span[-1] not in terminators:
                edges[ta].add(tb)
    # Same-address aliases (a public routine entry and the anonymous local
    # Merlin emits for it) are one reachability unit.
    for f, lst in all_labels.items():
        by_addr = collections.defaultdict(list)
        for ad, tok in lst:
            by_addr[ad].append(tok)
        for toks in by_addr.values():
            for x in toks:
                for y in toks:
                    if x != y:
                        edges[x].add(y)
    # A2-1490: bank-trampoline targets. `jsr KSEG_CALL` / `jsr B1_CALL`
    # plus the following `da` operand is the direct kernel's only
    # indirect-call idiom; the `da` word names the routine that runs.
    # The call site can be entered from the Bank-1 island or an
    # indirect hook the flat listing cannot see, so the target is a
    # root even when the enclosing flat trampoline is unreachable here.
    tramp_roots = set()
    for i, (f, _lno, typ, _size, addr, rest) in enumerate(records):
        if typ != 'Code' or f not in all_labels:
            continue
        src = strip_comment(source_of(rest))
        if not TRAMPOLINE_JSR_RE.search(src):
            continue
        lst = all_labels[f]
        j0 = bisect.bisect_right(all_file_addrs[f], addr) - 1
        if j0 < 0:
            continue
        encl = lst[j0][1]
        for j in range(i + 1, len(records)):
            f2, _l2, typ2, _s2, _a2, rest2 = records[j]
            if f2 != f:
                break
            if typ2 in ('Comment', 'Empty', 'Directive', 'Equivalence'):
                continue
            if typ2 not in ('Code', 'Data'):
                break
            m = TRAMPOLINE_DA_RE.search(strip_comment(source_of(rest2)))
            if not m:
                break   # the next instruction is not the operand word
            if m.group(1):
                # by_addr was rebound to addr -> [labels] after the
                # same-address alias pass; take one public name.
                toks = by_addr.get(int(m.group(1), 16))
                tok = toks[0] if toks else None
            else:
                tok = m.group(2)
            if tok and tok in labels and tok != encl:
                tramp_roots.add(tok)
                edges[encl].add(tok)
            break
    return records, labels, spans, code_spans, edges, tramp_roots


BANK1_DATA_DIRECTIVES = frozenset(
    '.byte .byt .word .addr .dbyt .dword .res .asciiz .incbin '
    '.lobytes .hibytes .bankbytes .faraddr'.split())
BANK1_CHEAP_RE = re.compile(r'@[A-Za-z0-9_]+')


def split_bank1_line(body):
    """Split a ca65 listing body into (label or None, statement tokens).

    The body leads with the emitted bytes (`4C rr rr  jmp ...`, `60 foo:
    rts`); those go first so that an inline label is seen as a label.
    """
    toks = body.split()
    while toks and re.fullmatch(r'[0-9A-Fa-f]{2}|rr', toks[0]):
        toks.pop(0)
    lm = toks and re.match(r'^(@?[A-Za-z_][A-Za-z0-9_]*):(?!=)(.*)$', toks[0])
    if not lm:
        return None, toks
    rest = lm.group(2)
    return lm.group(1), ([rest] if rest else []) + toks[1:]


def parse_bank1(path):
    """Return (labels, edges, exports) for a ca65 listing.

    Each label opens a basic block. `edges` holds named references plus
    fallthrough into the next label. `@local` blocks are nodes named
    `global@wozix.invalid`; they are not reported as symbols. Instructions after
    rts/rti/jmp/bra with no label in between belong to no block, so they
    contribute neither references nor fallthrough (A2-4022). Two passes:
    ca65 emits forward references, so the symbol set must exist first.
    """
    lines = []
    with open(path, errors='replace') as fh:
        for line in fh:
            body = line.split(';', 1)[0]
            m = re.match(r'^[0-9A-F]{6}r?\s+\d+\s+(.*)$', body)
            if m:
                lines.append(split_bank1_line(m.group(1)))

    labels = {}
    exports = set()
    for label, toks in lines:
        if label and not label.startswith('@'):
            labels.setdefault(label, len(labels))
        if toks and toks[0] == '.export':
            for tok in LABEL_TOKEN_RE.findall(' '.join(toks[1:])):
                exports.add(tok)

    edges = collections.defaultdict(set)
    scope = ''      # last global label, the namespace of @locals
    node = None     # block that owns the current line; None = unreachable
    falls = False   # can execution run off the current line into a label?
    for label, toks in lines:
        if label:
            if label.startswith('@'):
                name = scope + label
            else:
                name = scope = label
            if node and falls and name != node:
                edges[node].add(name)
            node = name
            falls = True
        if not toks or not node:
            continue
        op = toks[0].lower()
        data = op in BANK1_DATA_DIRECTIVES
        if not data and (op.startswith('.') or toks[1:2] in (['='], [':='])):
            continue    # .assert/.segment/equates: no code, no references
        operand = ' '.join(toks[1:])
        for local in BANK1_CHEAP_RE.findall(operand):
            edges[node].add(scope + local)
        for tok in LABEL_TOKEN_RE.findall(BANK1_CHEAP_RE.sub(' ', operand)):
            if (tok in labels or tok in exports) and tok != node:
                edges[node].add(tok)
        if data:
            # A data block keeps its references (jump tables) but never
            # falls into the next label.
            falls = False
        elif op in ('rts', 'rti', 'jmp', 'bra'):
            falls = False
            node = None
        else:
            falls = True
    return labels, edges, exports


# ------------------------------------------------------------ reachability

def band(addr):
    if 0x1300 <= addr < 0x1B00:
        return 'LSEG'
    if 0x2000 <= addr < 0xA800:
        return 'FLAT'
    if 0xD000 <= addr < 0xD400:
        return 'LSEG2'
    if 0xD400 <= addr < 0xE000:
        return 'KSEG'
    return None


def reach(roots, edges):
    seen = set()
    stack = list(roots)
    while stack:
        x = stack.pop()
        if x in seen:
            continue
        seen.add(x)
        for y in edges.get(x, ()):
            if y not in seen:
                stack.append(y)
    return seen


def merlin_roots(records, labels, glue_dir):
    roots = set()
    kinds = collections.Counter()
    # 1. vector page image
    for f, _lno, _typ, _size, _addr, rest in records:
        if f.endswith('/ffpage.s') or f.endswith('ffpage.s'):
            src = strip_comment(source_of(rest))
            if is_label_line(src):
                roots.add(src.split()[0])
                kinds['vectors'] += 1
    # 2. kdisp syscall dispatch table
    for f, _lno, _typ, _size, _addr, rest in records:
        if not f.endswith('/kdisp.s') and f != 'kdisp.s':
            continue
        src = strip_comment(source_of(rest))
        for m in re.finditer(r'\bdfb\s+<([A-Za-z_][A-Za-z0-9_]*)', src):
            if m.group(1) in labels:
                roots.add(m.group(1))
                kinds['dispatch'] += 1
    # 3. indirect hook/cell closure (A2-1090, generalised): every
    # `lda #<target` / `lda #>target` stored into a kernel cell
    # (`sta K_*`), including K_TICK_HOOK / K_INTR_HOOK / K_STOP_HOOK /
    # KSTAT_TCKT and K_IRQ_HOOK/K_POOL_* style runtime vectors.
    for i, (_f, _lno, _typ, _size, _addr, rest) in enumerate(records):
        src = strip_comment(source_of(rest))
        if not src:
            continue
        m = re.search(r'\bsta\s+(K_[A-Z0-9_]+|\$03F[0-9A-Fa-f])', src)
        if not m:
            continue
        for j in range(max(0, i - 4), i):
            s2 = strip_comment(source_of(records[j][5]))
            m2 = re.search(r'lda\s+#[<>]([A-Za-z_][A-Za-z0-9_]*)', s2)
            if m2 and m2.group(1) in labels:
                roots.add(m2.group(1))
                kinds['cells'] += 1
    # 4. direct glue sources (direct.s __init, copyin.s, ...)
    for pattern in ('**/*.s', '**/*.inc', '**/*.equ'):
        for path in glob.glob(os.path.join(glue_dir, pattern), recursive=True):
            with open(path, errors='replace') as fh:
                for line in fh:
                    t = line.lstrip()
                    if t.startswith('*') or t.startswith(';'):
                        continue
                    for m in LABEL_TOKEN_RE.finditer(line):
                        if m.group(0) in labels:
                            roots.add(m.group(0))
                            kinds['glue'] += 1
    return roots, kinds


# --------------------------------------------------------------- the gate

def analyze(listing, bank1, glue_dir, min_size):
    started = time.monotonic()
    records, labels, spans, code_spans, edges, tramp_roots = parse_merlin(listing)
    roots, root_kinds = merlin_roots(records, labels, glue_dir)
    if tramp_roots:
        roots |= tramp_roots
        root_kinds['trampoline'] = len(tramp_roots)
    live = reach(roots, edges)

    findings = []
    dead_small = 0
    allowlisted = []
    for tok, (f, addr) in labels.items():
        if tok in live or tok in roots:
            continue
        b = band(addr)
        if b is None:
            continue  # CSEG / equates / outside the five components
        size = spans.get(tok, 0)
        if code_spans.get(tok, 0) < min_size:
            dead_small += 1
            continue
        if tok in ALLOWLIST:
            allowlisted.append((tok, b, addr, size, f, ALLOWLIST[tok]))
            continue
        findings.append((b, tok, addr, size, f))

    b_labels, b_edges, b_exports = parse_bank1(bank1)
    b_roots = set(b_exports) if b_exports else set(b_labels)
    b_live = reach(b_roots, b_edges) & set(b_labels)
    for tok in b_labels:
        if tok in b_live:
            continue
        if tok in ALLOWLIST:
            allowlisted.append((tok, 'BANK1', 0xD000, 0, bank1, ALLOWLIST[tok]))
            continue
        # The island listing has no byte spans; flag any dead label there.
        findings.append(('BANK1', tok, 0xD000, 0, bank1))

    elapsed = time.monotonic() - started
    report = {
        'listing': listing,
        'merlin_lines': sum(1 for _ in open(listing, errors='replace')),
        'merlin_labels': len(labels),
        'roots': len(roots),
        'root_kinds': dict(root_kinds),
        'live': len(live),
        'dead_small': dead_small,
        'allowlisted': [list(x) for x in allowlisted],
        'findings': [list(x) for x in findings],
        'bank1_labels': len(b_labels),
        'bank1_live': len(b_live),
        'min_size': min_size,
        'elapsed_seconds': round(elapsed, 3),
    }
    return report


def print_report(report, stream=sys.stdout):
    print('check-dead-code: listing %s' % report['listing'], file=stream)
    print('  merlin: %d lines, %d labels, %d roots (%s), %d live'
          % (report['merlin_lines'], report['merlin_labels'], report['roots'],
             ', '.join('%s %d' % kv for kv in sorted(report['root_kinds'].items())),
             report['live']), file=stream)
    print('  bank1:  %d labels, %d live'
          % (report['bank1_labels'], report['bank1_live']), file=stream)
    print('  dead labels below %d B: %d; allowlisted dead: %d'
          % (report['min_size'], report['dead_small'],
             len(report['allowlisted'])), file=stream)
    for tok, b, addr, size, f, why in report['allowlisted']:
        print('  allowlisted %-22s %s $%04X %4d B  %s' % (tok, b, addr, size, why),
              file=stream)


def check(listing, bank1, glue_dir, min_size, as_json, stream=sys.stdout):
    report = analyze(listing, bank1, glue_dir, min_size)
    print_report(report, stream)
    if as_json:
        with open(as_json, 'w', encoding='utf-8') as fh:
            json.dump(report, fh, indent=2, sort_keys=True)
    if report['findings']:
        print('check-dead-code: FAIL %d unreachable routine(s) >= %d B'
              % (len(report['findings']), min_size), file=stream)
        for b, tok, addr, size, f in report['findings']:
            print('  %-5s %-24s $%04X %5d B  %s' % (b, tok, addr, size, f),
                  file=stream)
        return 1
    print('check-dead-code: PASS (%.3f s)' % report['elapsed_seconds'],
          file=stream)
    return 0


# --------------------------------------------------------------- self-test

SELF_TEST_FILES = {
    'ffpage.s': [
        ('ROOT_ENTRY', [
            ('Code', 3, 'jsr   LIVE_A'),
            ('Code', 3, 'lda   #0'),
            ('Code', 3, 'rts'),
            # Fake-edge controls: comment-only mentions of dead routines.
            ('Code', 3, 'nop   ;FAKE_REF DEAD_ROUTINE'),
            ('Code', 3, 'nop   ;* DEAD_COMMENTED'),
            ('Comment', 0, '* DEAD_COMMENTED also only a comment'),
        ]),
    ],
    'test.s': [
        ('LIVE_A', [
            ('Code', 3, 'jsr   LIVE_B'),
            ('Code', 3, 'rts'),
        ]),
        ('LIVE_B', [
            ('Code', 3, 'rts'),
        ]),
        ('DEAD_ROUTINE', [
            ('Code', 3, 'lda   #0'),
            ('Code', 3, 'sta   $0600'),
            ('Code', 3, 'ldx   #0'),
            ('Code', 3, 'inx'),
            ('Code', 3, 'bne   DEAD_ROUTINE'),
            ('Code', 3, 'rts'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'rts'),
        ]),
        # A2-1490 trampoline controls: unreferenced trampolines whose
        # `da` operand names a 32 B routine. The targets are live (the
        # island/indirect path cannot be seen here), and the enclosing
        # trampolines are deliberately left unreferenced.
        ('TM_KSEG_TRAMP', [
            ('Code', 3, 'jsr   KSEG_CALL'),
            ('Data', 2, 'da    TM_KSEG_TGT'),
            ('Code', 1, 'rts'),
        ]),
        ('TM_KSEG_TGT', [
            ('Code', 3, 'lda   #0'),
            ('Code', 3, 'sta   $0600'),
            ('Code', 3, 'ldx   #0'),
            ('Code', 3, 'inx'),
            ('Code', 3, 'bne   TM_KSEG_TGT'),
            ('Code', 3, 'rts'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'rts'),
        ]),
        ('TM_B1_TRAMP', [
            ('Code', 3, 'jsr   B1_CALL'),
            ('Data', 2, 'da    TM_B1_TGT'),
            ('Code', 1, 'rts'),
        ]),
        ('TM_B1_TGT', [
            ('Code', 3, 'lda   #1'),
            ('Code', 3, 'sta   $0601'),
            ('Code', 3, 'ldy   #0'),
            ('Code', 3, 'iny'),
            ('Code', 3, 'bne   TM_B1_TGT'),
            ('Code', 3, 'rts'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'rts'),
        ]),
        ('DEAD_COMMENTED', [
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'nop'),
            ('Code', 3, 'rts'),
        ]),
    ],
}

SELF_TEST_BANK1 = """\
ca65 V2.19 - selftest
000000r 1                       .segment "VEC"
000000r 1                       .export b1_vec
000000r 1               b1_vec:
000000r 1  4C rr rr             jmp     b1_entry
000003r 1                       .segment "CODE"
000000r 1                       .export b1_entry, b1_helper
000000r 2               b1_entry:
000000r 2  20 rr rr             jsr     b1_helper
000003r 2  60                   rts
000004r 2               b1_helper:
000004r 2  60                   rts
000005r 2               b1_dead:
000005r 2  60                   rts
000006r 1                       .export b1_ft
000006r 2               b1_ft:
000006r 2  A9 00                lda     #0
000008r 2               b1_ft_tail:
000008r 2  60                   rts
00000Ar 1                       .export b1_dd, b1_il
00000Ar 2               b1_dd:
00000Ar 2  A9 00                lda     #0
00000Cr 2  60                   rts
00000Dr 2  00                   b1_dd_cell: .byte 0
00000Er 2               b1_dead_data:
00000Er 2  60                   rts
00000Fr 2               b1_il:
00000Fr 2  A9 00                lda     #0
000011r 2  60                   b1_il_end: rts
000012r 2               b1_dead_inline:
000012r 2  60                   rts
000013r 1                       .export b1_cf
000013r 2               b1_cf:
000013r 2  F0 rr                beq     @out
000015r 2  4C rr rr             jmp     b1_cf_table
000018r 2               @out:
000018r 2  20 rr rr             jsr     b1_cf_local
00001Br 2  60                   rts
00001Cr 2  A9 01                b1_dead_il: lda #1
00001Er 2               b1_dead_after_il:
00001Er 2  60                   rts
00001Fr 2  20 rr rr             jsr     b1_dead_ref
000022r 2  A9 00                lda     #0
000024r 2               b1_dead_after_code:
000024r 2  60                   rts
000025r 2               b1_dead_ref:
000025r 2  60                   rts
000026r 2               b1_cf_local:
000026r 2  A9 00                lda     #0
000028r 2                       .assert * < $E000, error
000028r 2               b1_cf_past_assert:
000028r 2  60                   rts
000029r 2               b1_cf_table:
000029r 2  rr rr                .addr   b1_cf_entry
00002Br 2               b1_cf_entry:
00002Br 2  60                   rts
"""


def write_self_test_listing(directory):
    lines = []
    line_no = 0
    addr = 0x2000
    for fname, blocks in SELF_TEST_FILES.items():
        for label, body in blocks:
            line_no += 1
            lines.append(
                ' %5d |  1 %20s %5d | Empty       | 11 |         |    0 | 00/%04X               | %s'
                % (line_no, fname, line_no, addr, label))
            for typ, size, src in body:
                line_no += 1
                lines.append(
                    ' %5d |  1 %20s %5d | %-11s | 11 |         | %4d | 00/%04X : %-12s |                 %s'
                    % (line_no, fname, line_no, typ, size, addr,
                       ' '.join(['EA'] * size), src))
                addr += size
    path = os.path.join(directory, 'selftest_Output.txt')
    with open(path, 'w', encoding='utf-8') as fh:
        fh.write('\n'.join(lines) + '\n')
    return path


def self_test():
    with tempfile.TemporaryDirectory(prefix='a2-deadcode-selftest-') as tmp:
        listing = write_self_test_listing(tmp)
        bank1 = os.path.join(tmp, 'bank1.lst')
        with open(bank1, 'w', encoding='utf-8') as fh:
            fh.write(SELF_TEST_BANK1)
        report = analyze(listing, bank1, os.path.join(tmp, 'glue'), 16)
        names = {f[1] for f in report['findings']}
        failures = []
        if 'DEAD_ROUTINE' not in names:
            failures.append('injected unreachable 32 B routine was not caught')
        if 'DEAD_COMMENTED' not in names:
            failures.append('comment-only reference marked a dead routine live')
        if 'LIVE_A' in names or 'LIVE_B' in names:
            failures.append('reachable routine falsely flagged')
        if 'TM_KSEG_TGT' in names or 'TM_B1_TGT' in names:
            failures.append('KSEG_CALL/B1_CALL trampoline target falsely flagged')
        if 'TM_KSEG_TRAMP' in names or 'TM_B1_TRAMP' in names:
            failures.append('trampoline below --min-size still flagged (fixture bug)')
        if 'b1_dead' not in names:
            failures.append('unreachable island label was not caught')
        if 'b1_entry' in names or 'b1_helper' in names:
            failures.append('exported island entry falsely flagged')
        if 'b1_ft_tail' in names:
            failures.append('fallthrough-only island label falsely flagged')
        if 'b1_dead_data' not in names:
            failures.append('dead label after rts + .byte data was not caught')
        if 'b1_dead_inline' not in names:
            failures.append('dead label after inline label: rts was not caught')
        for tok in ('b1_dead_il', 'b1_dead_after_il', 'b1_dead_after_code',
                    'b1_dead_ref'):
            if tok not in names:
                failures.append('code after rts kept %s live' % tok)
        for tok in ('b1_cf_local', 'b1_cf_past_assert', 'b1_cf_table',
                    'b1_cf_entry'):
            if tok in names:
                failures.append('@local/.assert/jump-table flow lost %s' % tok)
        # Exit-code control: the synthetic listing must fail the gate.
        import io
        rc = check(listing, bank1, os.path.join(tmp, 'glue'), 16, None,
                   stream=io.StringIO())
        if rc == 0:
            failures.append('gate exited 0 on a listing with dead routines')
        if failures:
            for f in failures:
                print('check-dead-code: SELF-TEST FAIL %s' % f)
            return 1
        print('check-dead-code: SELF-TEST PASS '
              '(injected 32 B dead routine caught; comment-only FAKE_REF stayed '
              'dead; reachable routines clean; island export control; '
              'KSEG_CALL/B1_CALL trampoline targets rooted; island fallthrough control; '
              'dead-after-data, dead-after-inline-rts and dead-code-after-rts '
              'controls; @local/.assert/jump-table flow)')
        return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', default=os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))))
    parser.add_argument('--listing', default='')
    parser.add_argument('--bank1', default='')
    parser.add_argument('--glue', default='os/maux/direct',
                        help='direct glue source dir (rooted at --root)')
    parser.add_argument('--min-size', type=int, default=16)
    parser.add_argument('--json', default='')
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args(argv)

    if args.self_test:
        return self_test()
    root = os.path.abspath(args.root)
    listing = args.listing or os.path.join(
        root, 'build', 'direct', 'maux', 'build', 'MAUXPLAY.SYSTEM_Output.txt')
    bank1 = args.bank1 or os.path.join(root, 'build', 'direct', 'obj', 'bank1.lst')
    glue = args.glue if os.path.isabs(args.glue) else os.path.join(root, args.glue)
    for path in (listing, bank1):
        if not os.path.isfile(path):
            print('check-dead-code: missing %s (build the direct image first)' % path)
            return 2
    return check(listing, bank1, glue, args.min_size, args.json)


if __name__ == '__main__':
    sys.exit(main())
