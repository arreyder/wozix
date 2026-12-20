#!/usr/bin/env python3
"""A2-1807: no unguarded IRQ-reachable path to BankCopy.

BankCopy (bankcopy.s) is not re-entrant: its K_BC_* parameters, the saved
80STORE (K_BC_SAVE80), K_BOUNCEBUF and the K_CPY_* window cells are global,
and IRQs are open between its masked windows.  A tick that runs a BankCopy
while a process-context one is in flight corrupts the outer copy (A2-1794:
the saved 80STORE left OFF, wrong DSTBANK/DSTADDR, a rewritten bounce
buffer).  This gate walks the direct kernel's call graph from every IRQ
entry -- each routine stored into a K_*_HOOK cell (`lda #<X` ... `sta
K_TICK_HOOK` and the like) -- and fails if BankCopy is reachable through a
call site that is not guarded.  A call site is GUARDED when, in the same
straight-line block before it, the code loads K_BC_BUSY and branches away
on it (`lda K_BC_BUSY` ... `bne`), as tty.s TTY_TICK does around TTY_POLL.

A hook is not an IRQ root when its dispatch trampoline (`jmp (K_X_HOOK)`)
is only ever called from a K_NOSWITCH-gated region -- `lda K_NOSWITCH` /
`beq L` / `rts`, then `L:` up to the next public label -- as sched2.s
SCH_TICK runs the ^C/^Z sweeps (K_INTR_HOOK/K_STOP_HOOK): the kernel runs
masked except inside its MLI windows, which raise K_NOSWITCH, so with
K_NOSWITCH clear no kernel BankCopy can be in flight.  The tick hook
(K_TICK_HOOK) is called BEFORE that test, so it stays a root.

A2-1820 also checks the invariant those rules rest on -- THE KERNEL RUNS
MASKED: every `cli` in the staged kernel must either sit in a K_NOSWITCH-
raised region (straight-line before it, with no unconditional transfer in
between: `inc K_NOSWITCH`, or `lda #n` + `sta K_NOSWITCH` with n != 0) or
be the explicit interrupt window `cli` / `nop` / `nop` / `sei` (tty.s).  The
unstaged CSEG band ($E000-$FEFF, assembled for split_kseg only) is skipped.

The call graph is check-dead-code.py's (comment-stripped tokens, local
labels, fall-through and same-address aliases, KSEG_CALL/B1_CALL `da`
operands).

usage: check-irq-bankcopy.py [--root DIR] [--listing PATH] [--self-test]
Exit 0 PASS, 1 FAIL (prints every unguarded path), 2 missing build.
"""
import argparse
import collections
import importlib.util
import os
import re
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location('dc', os.path.join(HERE, 'check-dead-code.py'))
dc = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = dc
spec.loader.exec_module(dc)

TARGET = 'BankCopy'
HOOK_RE = re.compile(r'\bsta\s+(K_[A-Z0-9_]*HOOK)(\+1)?\b')
CALL_RE = re.compile(r'^\s*(?:[:A-Za-z_][A-Za-z0-9_]*\s+)?(jsr|jmp)\s+([A-Za-z_][A-Za-z0-9_]*)\b')
UNCOND = re.compile(r'^\s*(?:[:A-Za-z_][A-Za-z0-9_]*\s+)?(rts|rti|jmp|bra)\b')
GUARD_LDA = re.compile(r'\blda\s+K_BC_BUSY\b')
GUARD_BR = re.compile(r'\bbne\b')


def irq_roots(records, labels):
    roots = {}   # label -> sorted hooks it is installed into
    for i, (_f, _l, _t, _s, _a, rest) in enumerate(records):
        src = dc.strip_comment(dc.source_of(rest))
        m = HOOK_RE.search(src or '')
        if not m:
            continue
        for j in range(max(0, i - 4), i):
            s2 = dc.strip_comment(dc.source_of(records[j][5])) or ''
            m2 = re.search(r'lda\s+#[<>]([A-Za-z_][A-Za-z0-9_]*)', s2)
            if m2 and m2.group(1) in labels:
                roots.setdefault(m2.group(1), set()).add(m.group(1))
    return {k: ','.join(sorted(v)) for k, v in roots.items()}


def guarded_sites(records):
    """{(file, index_of_call, target)} for call sites SKIPPED while K_BC_BUSY is
    set: in the same file, `lda K_BC_BUSY` then `bne LBL` precede the call with
    no unconditional transfer between them, and LBL is defined AFTER the call
    (the call lies inside the branch-over region)."""
    out = set()
    label_at = {}
    for i, (f, _l, _t, _s, _a, rest) in enumerate(records):
        src = dc.strip_comment(dc.source_of(rest)) or ''
        if dc.is_label_line(src):
            label_at[(f, src.split()[0])] = i
    for i, (f, _l, typ, _s, _a, rest) in enumerate(records):
        if typ != 'Code':
            continue
        src = dc.strip_comment(dc.source_of(rest)) or ''
        m = CALL_RE.match(src)
        if not m:
            continue
        target_idx = None
        bne_j = None
        for j in range(i - 1, max(-1, i - 48), -1):
            fj, _lj, tj, _sj, _aj, rj = records[j]
            if fj != f:
                break
            sj = dc.strip_comment(dc.source_of(rj)) or ''
            if tj != 'Code':
                continue
            if UNCOND.match(sj):
                break
            mb = re.search(r'\bbne\s+(:?[A-Za-z_][A-Za-z0-9_]*)', sj)
            if mb and target_idx is None:
                lbl = mb.group(1)
                key = (f, ('_' + lbl[1:]) if lbl.startswith(':') else lbl)
                # Merlin local labels: find the next definition after the bne
                cand = [k for k in range(j + 1, min(len(records), j + 400))
                        if records[k][0] == f and
                        (dc.strip_comment(dc.source_of(records[k][5])) or '').split()[:1] == [lbl]]
                target_idx = cand[0] if cand else None
                bne_j = j
                continue
            if target_idx is not None and GUARD_LDA.search(sj):
                # the guard is `lda K_BC_BUSY` IMMEDIATELY followed by that bne
                nxt = next((k for k in range(j + 1, i) if records[k][2] == 'Code'), None)
                if nxt == bne_j and target_idx > i:
                    out.add((f, i, m.group(2)))
                break
    return out


def cli_audit(records):
    """[(file, line, why)] for every `cli` that breaks the masked-kernel rule."""
    bad, ok = [], 0
    code = [(i, r) for i, r in enumerate(records) if r[2] == 'Code']
    pos = {i: k for k, (i, _r) in enumerate(code)}
    def src(r):
        return (dc.strip_comment(dc.source_of(r[5])) or '').strip()
    def mnem(r):
        t = src(r).split()
        if t and dc.is_label_line(src(r)):
            t = t[1:]
        return t[0].lower() if t else ''
    for k, (i, r) in enumerate(code):
        if mnem(r) != 'cli':
            continue
        if 0xE000 <= r[4] < 0xFF00:          # unstaged CSEG
            continue
        nxt = [mnem(code[k + d][1]) for d in (1, 2, 3) if k + d < len(code)
               and code[k + d][1][0] == r[0]]
        if nxt[:3] == ['nop', 'nop', 'sei']:
            ok += 1
            continue
        raised = False
        for d in range(1, 16):
            if k - d < 0 or code[k - d][1][0] != r[0]:
                break
            sj = src(code[k - d][1])
            if UNCOND.match(sj):
                break
            if re.search(r'\binc\s+K_NOSWITCH\b', sj):
                raised = True
                break
            if re.search(r'\bsta\s+K_NOSWITCH\b', sj) and k - d - 1 >= 0:
                prev = src(code[k - d - 1][1])
                mv = re.search(r'\blda\s+#\$?([0-9A-Fa-f]+)', prev)
                if mv and int(mv.group(1), 16 if '$' in prev else 10):
                    raised = True
                break
            if re.search(r'\bstz\s+K_NOSWITCH\b', sj):
                break
        if raised:
            ok += 1
        else:
            bad.append((r[0].split('/')[-1], r[1], src(r)))
    return ok, bad


def analyze(listing):
    records, labels, _spans, _code, edges, _tr = dc.parse_merlin(listing)
    roots = irq_roots(records, labels)
    # Enclosing label of each call record, the same way parse_merlin does.
    all_labels = collections.defaultdict(list)
    for f, _l, typ, _s, addr, rest in records:
        src = dc.strip_comment(dc.source_of(rest))
        if dc.is_label_line(src) and typ in ('Empty', 'Code', 'Data'):
            all_labels[f].append((addr, src.split()[0]))
    for f in all_labels:
        all_labels[f].sort()
    import bisect
    addrs = {f: [a for a, _ in v] for f, v in all_labels.items()}
    sites = collections.defaultdict(lambda: [0, 0])   # (encl, tgt) -> [total, guarded]
    gset = guarded_sites(records)
    for i, (f, _l, typ, _s, addr, rest) in enumerate(records):
        if typ != 'Code' or f not in all_labels:
            continue
        m = CALL_RE.match(dc.strip_comment(dc.source_of(rest)) or '')
        if not m or m.group(2) not in labels:
            continue
        k = bisect.bisect_right(addrs[f], addr) - 1
        if k < 0:
            continue
        key = (all_labels[f][k][1], m.group(2))
        sites[key][0] += 1
        if (f, i, m.group(2)) in gset:
            sites[key][1] += 1
    cut = {k for k, (tot, g) in sites.items() if tot and tot == g}
    # K_NOSWITCH-gated regions: lda K_NOSWITCH / beq L / rts ; L .. next public label
    gated_idx = set()
    for i, (f, _l, typ, _s, _a, rest) in enumerate(records):
        src = dc.strip_comment(dc.source_of(rest)) or ''
        if typ != 'Code' or not re.search(r'\blda\s+K_NOSWITCH\b', src):
            continue
        nxt = [k for k in range(i + 1, min(len(records), i + 6)) if records[k][2] == 'Code']
        if len(nxt) < 2:
            continue
        b = dc.strip_comment(dc.source_of(records[nxt[0]][5])) or ''
        r2 = dc.strip_comment(dc.source_of(records[nxt[1]][5])) or ''
        mb = re.search(r'\bbeq\s+(:?[A-Za-z_][A-Za-z0-9_]*)', b)
        if not mb or not re.search(r'\brts\b', r2):
            continue
        lbl = mb.group(1)
        k = next((k for k in range(nxt[1], min(len(records), nxt[1] + 40))
                  if records[k][0] == f and
                  (dc.strip_comment(dc.source_of(records[k][5])) or '').split()[:1] == [lbl]), None)
        if k is None:
            continue
        while k < len(records) and records[k][0] == f:
            sk = dc.strip_comment(dc.source_of(records[k][5])) or ''
            tok = sk.split()[:1]
            if k > nxt[1] and tok and dc.is_label_line(sk) and \
                    not tok[0].startswith((':', '_')) and not tok[0].startswith('ozunid_') \
                    and sk.split()[0] != lbl:
                break
            gated_idx.add(k)
            k += 1
    # hook trampolines: label whose code is `jmp (K_X_HOOK)`
    tramp = {}
    for i, (f, _l, typ, _s, _a, rest) in enumerate(records):
        src = dc.strip_comment(dc.source_of(rest)) or ''
        m = re.search(r'\bjmp\s+\((K_[A-Z0-9_]*HOOK)\)', src)
        if m:
            k = bisect.bisect_right(addrs.get(f, []), records[i][4]) - 1
            if k >= 0:
                tramp[all_labels[f][k][1]] = m.group(1)
    hook_gated = {}
    for t, hook in tramp.items():
        calls = [i for i, r in enumerate(records) if r[2] == 'Code' and
                 re.match(r'^\s*(?:[:A-Za-z_][A-Za-z0-9_]*\s+)?jsr\s+%s\b' % re.escape(t),
                          dc.strip_comment(dc.source_of(r[5])) or '')]
        if calls:
            hook_gated[hook] = hook_gated.get(hook, True) and all(c in gated_idx for c in calls)
    gated_hooks = sorted(h for h, v in hook_gated.items() if v)
    roots = {r: h for r, h in roots.items()
             if not all(x in gated_hooks for x in h.split(','))}
    g = {a: {b for b in bs if (a, b) not in cut} for a, bs in edges.items()}
    paths = []
    for root, hook in sorted(roots.items()):
        par = {root: None}
        q = collections.deque([root])
        while q:
            x = q.popleft()
            for y in sorted(g.get(x, ())):
                if y not in par:
                    par[y] = x
                    q.append(y)
        if TARGET in par:
            p, x = [], TARGET
            while x:
                p.append(x)
                x = par[x]
            paths.append((hook, list(reversed(p))))
    cli_ok, cli_bad = cli_audit(records)
    return {'roots': roots, 'cut': sorted(cut), 'paths': paths,
            'has_target': TARGET in labels, 'gated_hooks': gated_hooks,
            'cli_ok': cli_ok, 'cli_bad': cli_bad, 'busy': busy_setter(records)}


def busy_setter(records):
    """A2-1860 (A2-1821 blind spot): the K_BC_BUSY guard is only real if the
    code that falls through from the shared BC_ENTRY label stores to it.
    None = no K_BC_BUSY in the kernel (nothing to prove); True/False."""
    srcs = [(r[0], r[2], dc.strip_comment(dc.source_of(r[5])) or '') for r in records]
    if not any(re.search(r'\bK_BC_BUSY\b', s) for _f, _t, s in srcs):
        return None
    for i, (f, _t, s) in enumerate(srcs):
        if s.split()[:1] != ['BC_ENTRY']:
            continue
        for f2, t2, s2 in srcs[i + 1:]:
            tok = s2.split()[:1]
            if f2 != f or (tok and dc.is_label_line(s2) and
                           not tok[0].startswith((':', '_', 'ozunid_'))):
                break
            if t2 == 'Code' and re.search(r'\bsta\s+K_BC_BUSY\b', s2):
                return True
        return False
    return False


def report(r, stream=sys.stdout):
    print('check-irq-bankcopy: %d IRQ roots (%s); %d guarded edge(s) cut: %s'
          % (len(r['roots']), ', '.join('%s<-%s' % (k, v) for k, v in sorted(r['roots'].items())),
             len(r['cut']), ', '.join('%s->%s' % c for c in r['cut']) or '-'), file=stream)
    if r.get('gated_hooks'):
        print('  K_NOSWITCH-gated hooks (not IRQ roots): %s' % ', '.join(r['gated_hooks']), file=stream)
    for hook, p in r['paths']:
        print('  FAIL unguarded IRQ path (%s): %s' % (hook, ' -> '.join(p)), file=stream)
    print('  cli audit: %d cli in K_NOSWITCH regions or the cli/nop/nop/sei window, %d unguarded'
          % (r['cli_ok'], len(r['cli_bad'])), file=stream)
    for f, line, txt in r['cli_bad']:
        print('  FAIL unguarded cli: %s line %d: %s' % (f, line, txt), file=stream)
    if r.get('busy') is not None:
        print('  K_BC_BUSY setter on the BC_ENTRY fall-through: %s'
              % ('present' if r['busy'] else 'MISSING'), file=stream)
        if not r['busy']:
            print('  FAIL K_BC_BUSY is read but never set on the BC_ENTRY path (A2-1821)',
                  file=stream)
    ok = r['has_target'] and r['roots'] and not r['paths'] and not r['cli_bad'] \
        and r.get('busy') is not False
    print('check-irq-bankcopy: %s' % ('PASS' if ok else 'FAIL'), file=stream)
    return 0 if ok else 1


# ------------------------------------------------------------------ self-test
def _listing(blocks, path):
    lines, n, addr = [], 0, 0x2000
    for fname, label, body in blocks:
        n += 1
        lines.append(' %5d |  1 %20s %5d | Empty       | 11 |         |    0 | 00/%04X               | %s'
                     % (n, fname, n, addr, label))
        for typ, size, src in body:
            n += 1
            lines.append(' %5d |  1 %20s %5d | %-11s | 11 |         | %4d | 00/%04X : %-12s |                 %s'
                         % (n, fname, n, typ, size, addr, ' '.join(['EA'] * size), src))
            addr += size
    open(path, 'w').write('\n'.join(lines) + '\n')


def _fixture(guarded):
    tick = [('Code', 3, 'lda   K_BC_BUSY'), ('Code', 2, 'bne   :skip')] if guarded else []
    return [
        ('init.s', 'INIT', [('Code', 2, 'lda   #<TICK'), ('Code', 3, 'sta   K_TICK_HOOK'),
                            ('Code', 2, 'lda   #>TICK'), ('Code', 3, 'sta   K_TICK_HOOK+1'),
                            ('Code', 1, 'rts')]),
        ('tty.s', 'TICK', tick + [('Code', 3, 'jsr   POLL'), ('Code', 3, ':skip jsr   SERT'),
                                  ('Code', 3, 'lda   FLAG'), ('Code', 2, 'bne   :nb'),
                                  ('Code', 3, 'jsr   BELL'), ('Code', 1, ':nb rts')]),
        ('tty.s', 'BELL', [('Code', 3, 'jsr   BankCopy'), ('Code', 1, 'rts')]),
        ('tty.s', 'POLL', [('Code', 3, 'jsr   HISTSAVE'), ('Code', 1, 'rts')]),
        ('tty.s', 'HISTSAVE', [('Code', 3, 'jsr   BankCopy'), ('Code', 1, 'rts')]),
        ('ser.s', 'SERT', [('Code', 1, 'rts')]),
        ('bankcopy.s', 'BankCopy', [('Code', 1, 'rts')]),
        ('bankcopy.s', 'K_BC_BUSY', [('Data', 1, 'ds    1')]),
    ]


def _cli_fixture(bare):
    body = [('Code', 3, 'inc   K_NOSWITCH'), ('Code', 1, 'cli'), ('Code', 3, 'jsr   MLI'),
            ('Code', 1, 'sei'), ('Code', 3, 'stz   K_NOSWITCH'),
            ('Code', 1, 'cli'), ('Code', 1, 'nop'), ('Code', 1, 'nop'), ('Code', 1, 'sei'),
            ('Code', 2, 'lda   #1'), ('Code', 3, 'sta   K_NOSWITCH'), ('Code', 1, 'cli'),
            ('Code', 1, 'sei'), ('Code', 3, 'stz   K_NOSWITCH')]
    if bare:
        body += [('Code', 1, 'cli'), ('Code', 3, 'jsr   WORK'), ('Code', 1, 'sei')]
    return _fixture(True) + [('proc.s', 'MLI_CALLS', body + [('Code', 1, 'rts')]),
                             ('proc.s', 'MLI', [('Code', 1, 'rts')]),
                             ('proc.s', 'WORK', [('Code', 1, 'rts')])]


def self_test():
    fails = []
    with tempfile.TemporaryDirectory(prefix='a2-irqbc-') as tmp:
        for guarded in (False, True):
            p = os.path.join(tmp, 'g%d_Output.txt' % guarded)
            _listing(_fixture(guarded), p)
            r = analyze(p)
            if 'TICK' not in r['roots']:
                fails.append('hook root not found (guarded=%s)' % guarded)
            if guarded and not any(p[-2:] == ['BELL', TARGET] for _h, p in r['paths']):
                fails.append('a call behind an UNRELATED bne (not K_BC_BUSY) was treated as guarded')
            if guarded and any('POLL' in p for _h, p in r['paths']):
                fails.append('guarded POLL call site still reported: %s' % r['paths'])
            if not guarded and not any(p[-1] == TARGET for _h, p in r['paths']):
                fails.append('unguarded TICK -> POLL -> HISTSAVE -> BankCopy not caught')
            if guarded and ('TICK', 'POLL') not in [tuple(c) for c in r['cut']]:
                fails.append('the guarded TICK->POLL edge was not cut')
    with tempfile.TemporaryDirectory(prefix='a2-irqcli-') as tmp:
        for bare in (False, True):
            p = os.path.join(tmp, 'c%d_Output.txt' % bare)
            _listing(_cli_fixture(bare), p)
            r = analyze(p)
            if r['cli_ok'] != 3:
                fails.append('cli audit: %d of 3 guarded/window cli recognised (bare=%s)'
                             % (r['cli_ok'], bare))
            if bare and len(r['cli_bad']) != 1:
                fails.append('cli audit: the bare cli was not caught (%s)' % r['cli_bad'])
            if not bare and r['cli_bad']:
                fails.append('cli audit: false positive %s' % r['cli_bad'])
    with tempfile.TemporaryDirectory(prefix='a2-irqbusy-') as tmp:
        for live in (False, True):
            dead = [('Code', 2, 'lda   #1'), ('Code', 3, 'sta   K_BC_BUSY')]
            entry = (dead if live else []) + [('Code', 3, 'lda   RD80STORE')]
            blocks = [('bankcopy.s', 'BankCopyZ',
                       [('Code', 2, 'lda   #1'), ('Code', 3, 'sta   K_BC_ZPAGE'),
                        ('Code', 2, 'bra   BC_ENTRY')] + ([] if live else dead)),
                      ('bankcopy.s', 'BankCopy', [('Code', 3, 'stz   K_BC_ZPAGE')]),
                      ('bankcopy.s', 'BC_ENTRY', entry + [('Code', 1, 'rts')]),
                      ('tty.s', 'TICKR', [('Code', 3, 'lda   K_BC_BUSY'), ('Code', 1, 'rts')])]
            p = os.path.join(tmp, 'b%d_Output.txt' % live)
            _listing(blocks, p)
            got = busy_setter(dc.parse_merlin(p)[0])
            if got is not live:
                fails.append('K_BC_BUSY setter: live=%s judged %s (A2-1821 dead-setter shape)'
                             % (live, got))
    for f in fails:
        print('check-irq-bankcopy: SELF-TEST FAIL ' + f)
    if not fails:
        print('check-irq-bankcopy: SELF-TEST PASS (unguarded hook->poll->BankCopy caught; '
              'K_BC_BUSY-guarded call site cut; a call behind an unrelated bne stays '
              'unguarded; unrelated hook callee clean; cli audit: inc/sta K_NOSWITCH '
              'regions and the cli/nop/nop/sei window pass, a bare cli fails; a K_BC_BUSY '
              'set-store after bra BC_ENTRY (A2-1821) is dead, one after the label is live)')
    return 1 if fails else 0


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--root', default=os.path.dirname(HERE))
    ap.add_argument('--listing', default='')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    lst = a.listing or os.path.join(a.root, 'build', 'direct', 'maux', 'build',
                                    'MAUXPLAY.SYSTEM_Output.txt')
    if not os.path.isfile(lst):
        print('check-irq-bankcopy: missing %s (build the direct image first)' % lst)
        return 2
    return report(analyze(lst))


if __name__ == '__main__':
    sys.exit(main())
