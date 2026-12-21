#!/usr/bin/env python3
"""check-ptmp-clobber.py -- A2-1524: P_TMP/P_TMP2 live across a B1_CALL.

B1_CALL (procdev.s, the Apple LC bank-1 trampoline) builds its inline return
pointer in P_TMP/P_TMP2 and leaves them holding that pointer.  A2-1521 found
the hard way that PRC_INC_OBJ_A's PTY arm reached PRC_PTY_SYNC (a B1_CALL
wrapper) while PRC_DFLT_FDS / FRK_DUP_FDS kept the child's fd OBJECT in
P_TMP2: the object was replaced by the trampoline's pointer and the spawn /
fork got a garbage fd (the A2-1516 mshwrap relay lost every child write).
The fix (patch 0045) saves/restores the two cells around the PTY sync.

This guard replays the direct kernel patch series over the maux-patched base
(the same effective-source method as check-oft-abi.py), builds a per-routine
control-flow graph, and flags a call site only when a path reaches it with

  * a write to P_TMP or P_TMP2 (directly or through a non-clobbering callee),
  * a call to a routine that reaches B1_CALL and does not preserve that cell,
  * a later read of the cell (directly or through a callee) before any write.

Branch-exclusive paths are not merged: PRC_FDACTIONS' :dup arm takes the
B1_CALL and its :close arm reads P_TMP, but no path runs both (the A2-1085
review would otherwise get a false positive).

usage: check-ptmp-clobber.py [--self-test] [--verbose]
exit: 0 PASS/SKIP (or a clean self-test), 1 on a live clobber finding.

`--self-test` runs synthetic unpatched/patched/branch shapes on every
checkout.  When third_party/src/maux-patched is present it also replays the
real series twice: without the 0045 fix (must be flagged) and with it (must
be clean).  The live run SKIPs when the patched base is absent (git-ignored).
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASE = ROOT / 'third_party/src/maux-patched'
PATCH_DIR = ROOT / 'os/maux/direct/kernel'
TARGET_PREFIX = 'src/kernel/'
CELLS = ('P_TMP', 'P_TMP2')
B1 = 'B1_CALL'
# Alternate manifestations of the same labels (the kernel links exactly one):
#   procdevs.s  documented STUB twin of procdev.s (segment-less manifests)
#   spawnbl.s   builtin-image spawn; MAUXPLAY links spawnpl.s (its plain twin)
ALTERNATES = {'src/kernel/procdevs.s', 'src/kernel/spawnbl.s'}
WRITE_OPS = {'sta', 'stz'}
READ_OPS = {'lda', 'ora', 'and', 'eor', 'adc', 'sbc', 'cmp', 'bit', 'inc',
            'dec'}
RW_OPS = {'inc', 'dec'}
BRANCHES = {'beq', 'bne', 'bcc', 'bcs', 'bpl', 'bmi', 'bvc', 'bvs'}
JUMPS = {'bra', 'jmp'}
ENDS = {'rts', 'rti'}


def strip_comments(text):
    out = []
    for line in text.splitlines():
        if line.startswith('*'):
            out.append('')
            continue
        semi = line.find(';')
        out.append(line if semi < 0 else line[:semi])
    return out


def cell_of(arg):
    a = arg.strip()
    if not a:
        return None
    if a.startswith('('):
        a = a[1:]
    m = re.match(r'([A-Za-z_][A-Za-z0-9_]*)', a)
    if not m:
        return None
    return m.group(1) if m.group(1) in CELLS else None


class Insn:
    __slots__ = ('op', 'arg', 'line')

    def __init__(self, op, arg, line):
        self.op = op
        self.arg = arg
        self.line = line

    def __repr__(self):
        return '%s %s' % (self.op, self.arg)


class Routine:
    __slots__ = ('name', 'ins', 'labels')

    def __init__(self, name):
        self.name = name
        self.ins = []
        self.labels = {}

    def __repr__(self):
        return 'Routine(%s, %d ins)' % (self.name, len(self.ins))


DIRECTIVES = {'equ', 'ds', 'dfb', 'da', 'dw', 'db', 'asc', 'hex', 'org',
              'dfw', 'mxe', 'dda', 'dend'}


def _label_and_rest(line):
    """Split a column-0 token into (label, rest)."""
    parts = line.split(None, 1)
    return parts[0], (parts[1] if len(parts) > 1 else '')


def parse_routines(text):
    """Return {global_label: Routine} preserving local labels inline."""
    routines = {}
    cur = None
    for raw in strip_comments(text):
        line = raw.rstrip()
        if not line:
            continue
        label = None
        rest = line
        if not line[0].isspace():
            label, rest = _label_and_rest(line)
            if label.endswith(':'):
                label = label[:-1]
        if label:
            if label.startswith(':'):
                if cur is not None:
                    cur.labels[label] = len(cur.ins)
                if not rest.strip():
                    continue
                m = re.match(r'([A-Za-z]{3})(?:\s+(.*))?$', rest.strip())
                if not m:
                    continue
                if m.group(1).lower() in DIRECTIVES:
                    continue
                cur.ins.append(Insn(m.group(1).lower(),
                                    (m.group(2) or '').strip(), raw))
                continue
            # A global label: a new routine (or a data label with `equ`).
            if not rest.strip():
                cur = Routine(label)
                routines.setdefault(label, cur)
                continue
            m = re.match(r'([A-Za-z]{3})(?:\s+(.*))?$', rest.strip())
            if not m:
                continue
            op, arg = m.group(1).lower(), (m.group(2) or '').strip()
            if op in DIRECTIVES:
                continue
            cur = Routine(label)
            routines.setdefault(label, cur)
            cur.ins.append(Insn(op, arg, raw))
            continue
        if rest.strip() and cur is not None:
            m = re.match(r'([A-Za-z]{3})(?:\s+(.*))?$', rest.strip())
            if not m:
                continue
            op, arg = m.group(1).lower(), (m.group(2) or '').strip()
            if op in DIRECTIVES:
                continue
            cur.ins.append(Insn(op, arg, raw))
    return routines


def call_target(insn):
    if insn.op in JUMPS or insn.op == 'jsr':
        t = insn.arg.split(',')[0].strip()
        if re.match(r'^[A-Za-z_][A-Za-z0-9_]*$', t):
            return t
    return None


def presets(routines):
    """Per-routine effects.  All sets are transitive over jsr/jmp, but the
    B1_CALL trampoline's own reads/writes are its inline pointer, not a
    caller's value, so propagation stops there.

      may_write  -- some path stores the cell (directly or via a callee)
      must_write -- every path stores it before the routine returns
      uses_in    -- some path reads it before any store (a callee's read of
                    the caller's live value counts)
    """
    direct_w = {}
    direct_r = {}
    for r, rout in routines.items():
        ins = rout.ins
        direct_w[r] = {c for c in CELLS if any(
            i.op in WRITE_OPS and cell_of(i.arg) == c for i in ins)}
        direct_r[r] = {c for c in CELLS if any(
            i.op in READ_OPS and cell_of(i.arg) == c for i in ins)}

    def fixpoint(sets):
        cur = {r: set(s) for r, s in sets.items()}
        for _ in range(16):
            nxt = {r: set(cur[r]) for r in routines}
            for r, rout in routines.items():
                for i in rout.ins:
                    t = call_target(i)
                    if t in cur and t != B1 and t != r:
                        nxt[r] |= cur[t]
            if nxt == cur:
                break
            cur = nxt
        return cur

    may_w = fixpoint(direct_w)

    # must_write: least fixpoint; a routine must write C when at least one
    # direct store dominates every path, or a callee that must write runs on
    # every path.  A linear, no-branch under-approximation is NOT sound for
    # "every path", so use the block graph with an AND merge.
    must = {}
    for r, rout in routines.items():
        must[r] = set()
    for _ in range(12):
        changed = False
        for r, rout in routines.items():
            got = set()
            for c in CELLS:
                if _must_linear(rout, c, must):
                    got.add(c)
            if got != must[r]:
                must[r] = got
                changed = True
        if not changed:
            break

    uses = {}
    for r, rout in routines.items():
        uses[r] = set()
    for _ in range(12):
        changed = False
        for r, rout in routines.items():
            got = {c for c in CELLS if _uses_linear(rout, c, must, uses)}
            if got != uses[r]:
                uses[r] = got
                changed = True
        if not changed:
            break

    def preserves(r, c):
        ins = routines[r].ins if r in routines else []
        for k in range(len(ins) - 1):
            if (ins[k].op == 'lda' and cell_of(ins[k].arg) == c
                    and ins[k + 1].op == 'pha'):
                for j in range(k + 2, len(ins) - 1):
                    if (ins[j].op == 'pla' and ins[j + 1].op == 'sta'
                            and cell_of(ins[j + 1].arg) == c):
                        return True
        return False

    return may_w, must, uses, preserves


def _must_linear(rout, c, must):
    """Conservative every-path store test: walk the block graph with an AND
    merge of the 'stored' bit; the entry starts unstored."""
    bl = blocks(rout)
    if not bl:
        return False
    inp = {b[0]: None for b in bl}
    inp[bl[0][0]] = False
    out = {}
    for _ in range(64):
        changed = False
        for start, end in bl:
            if inp[start] is None:
                continue
            st = inp[start]
            for i in range(start, end):
                x = rout.ins[i]
                t = call_target(x)
                if x.op in WRITE_OPS and cell_of(x.arg) == c:
                    st = True
                elif t in must and c in must[t]:
                    st = True
            if out.get(start) != st:
                out[start] = st
                changed = True
            for s2 in block_successors(rout, start, end):
                if s2 not in inp:
                    continue
                if inp[s2] is None:
                    inp[s2] = st
                    changed = True
                elif st is False and inp[s2] is True:
                    inp[s2] = False
                    changed = True
        if not changed:
            break
    # every reachable exit must be stored
    for start, end in bl:
        if out.get(start) is None:
            continue
        succ = block_successors(rout, start, end)
        if not succ and out[start] is not True:
            return False
    return True


def _uses_linear(rout, c, must, uses):
    """May read-before-store: a read (direct or a callee's uses_in) reached
    with the cell not definitely stored."""
    bl = blocks(rout)
    if not bl:
        return False
    inp = {b[0]: None for b in bl}
    inp[bl[0][0]] = False
    for _ in range(64):
        changed = False
        for start, end in bl:
            if inp[start] is None:
                continue
            st = inp[start]
            for i in range(start, end):
                x = rout.ins[i]
                t = call_target(x)
                if not st:
                    if x.op in READ_OPS and cell_of(x.arg) == c:
                        return True
                    if t in uses and c in uses[t]:
                        return True
                if x.op in WRITE_OPS and cell_of(x.arg) == c:
                    st = True
                elif t in must and c in must[t]:
                    st = True
            for s2 in block_successors(rout, start, end):
                if s2 not in inp:
                    continue
                if inp[s2] is None:
                    inp[s2] = st
                    changed = True
                elif inp[s2] is False and st is False:
                    continue
                elif st is False and inp[s2] is True:
                    inp[s2] = False
                    changed = True
        if not changed:
            break
    return False


def reaches_b1(routines, start, cache):
    if start in cache:
        return cache[start]
    seen = set()
    todo = [start]
    hit = start == B1
    while todo and not hit:
        r = todo.pop()
        if r in seen:
            continue
        seen.add(r)
        if r == B1:
            hit = True
            break
        for i in routines.get(r, Routine(r)).ins:
            t = call_target(i)
            if t and t in routines and t not in seen:
                todo.append(t)
    cache[start] = hit
    return hit


def blocks(routine):
    """Split a routine at labels and at branch/jump/end instructions.
    Return [(start, end)] instruction ranges."""
    n = len(routine.ins)
    if not n:
        return []
    bounds = {0, n}
    bounds |= {p for p in routine.labels.values() if 0 <= p < n}
    for i, ins in enumerate(routine.ins):
        if ins.op in BRANCHES or ins.op in JUMPS or ins.op in ENDS:
            if i + 1 < n:
                bounds.add(i + 1)
    pts = sorted(bounds)
    return [(pts[k], pts[k + 1]) for k in range(len(pts) - 1)]


def branch_target(insn):
    """The raw branch operand, including local `:name` labels."""
    return insn.arg.split(',')[0].strip()


def block_successors(routine, start, end):
    """Successor block start indices (within the routine)."""
    last = routine.ins[end - 1]
    succ = []
    if last.op in JUMPS:
        t = branch_target(last)
        if t in routine.labels and routine.labels[t] < len(routine.ins):
            succ.append(routine.labels[t])
        return succ
    if last.op in BRANCHES:
        t = branch_target(last)
        if t in routine.labels and routine.labels[t] < len(routine.ins):
            succ.append(routine.labels[t])
        # conditional fall-through
    elif last.op in ENDS:
        return []
    if end < len(routine.ins):
        succ.append(end)
    return succ


def analyse(routines, verbose=False):
    rw, must, uses, preserves = presets(routines)
    b1_cache = {}
    findings = []
    for r, rout in routines.items():
        if r == B1:
            continue
        ins = rout.ins
        bl = blocks(rout)
        if not bl:
            continue
        inp = {b[0]: None for b in bl}
        inp[bl[0][0]] = {c: (False, None) for c in CELLS}
        changed = True
        rounds = 0
        while changed and rounds < 500:
            changed = False
            rounds += 1
            for start, end in bl:
                if inp[start] is None:
                    continue
                st = {c: inp[start][c] for c in CELLS}
                for i in range(start, end):
                    x = ins[i]
                    t = call_target(x)
                    clob = t in routines and reaches_b1(routines, t, b1_cache)
                    for c in CELLS:
                        written, site = st[c]
                        read = ((x.op in READ_OPS and cell_of(x.arg) == c)
                                or (t in uses and c in uses[t]))
                        if read and site is not None:
                            findings.append({
                                'routine': r, 'cell': c,
                                'callee': ins[site].arg.split()[0],
                                'line': ins[site].line.strip(),
                                'read': ins[i].line.strip(),
                            })
                        if clob and not preserves(t, c) and written \
                                and site is None:
                            site = i
                        # Only the caller's OWN store establishes a value it
                        # later reads; a callee's scratch store in the same
                        # cell is not the caller's value (documented limit).
                        wrote = (x.op in WRITE_OPS and cell_of(x.arg) == c)
                        if x.op in RW_OPS and cell_of(x.arg) == c:
                            wrote = True
                        if wrote:
                            written, site = True, None
                        st[c] = (written, site)
                for s2 in block_successors(rout, start, end):
                    if s2 not in inp:
                        continue
                    cur = inp[s2]
                    if cur is None:
                        inp[s2] = {c: st[c] for c in CELLS}
                        changed = True
                    else:
                        for c in CELLS:
                            w, site = cur[c]
                            nw, nsite = st[c]
                            merged = (w or nw, site if site is not None else nsite)
                            if merged != cur[c]:
                                cur[c] = merged
                                changed = True
    uniq = []
    seen = set()
    for f in findings:
        key = (f['routine'], f['cell'], f['line'], f['read'])
        if key not in seen:
            seen.add(key)
            uniq.append(f)
    if verbose:
        print('check-ptmp-clobber: %d routine(s), %d finding(s)'
              % (len(routines), len(uniq)))
    return uniq


# ---------------------------------------------------------------- replay

def parse_hunks(patch_text, target):
    """Return (start, body) for each hunk of TARGET.  The header counts bound
    the body: git diff writes a blank context line as a single space, but
    whitespace-stripped patch files carry it as an empty line, so a blank is
    a CONTEXT line until the counts are satisfied.  Some hand-edited sections
    carry only the ---/+++ pair, so the target is also taken from those."""
    cur = None
    hunks = []
    lines = patch_text.splitlines()
    k = 0
    while k < len(lines):
        line = lines[k]
        m = re.match(r'^diff --git a/(\S+) b/', line)
        if not m:
            m = re.match(r'^(?:\+\+\+ b/|--- a/)(\S+)', line)
        if m:
            cur = m.group(1)
            k += 1
            continue
        if cur == target and line.startswith('@@'):
            m = re.match(r'^@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@', line)
            if not m:
                raise SystemExit('bad hunk header: %r' % line)
            start = int(m.group(1)) - 1
            old_n = int(m.group(2) or '1')
            new_n = int(m.group(4) or '1')
            body = []
            seen_o = seen_n = 0
            k += 1
            while k < len(lines) and (seen_o < old_n or seen_n < new_n):
                ln = lines[k]
                if ln.startswith('\\'):
                    k += 1
                    continue
                if ln.startswith('+'):
                    body.append(ln)
                    seen_n += 1
                elif ln.startswith('-'):
                    body.append(ln)
                    seen_o += 1
                elif ln.startswith(' '):
                    body.append(ln)
                    seen_o += 1
                    seen_n += 1
                elif ln == '':
                    body.append(' ')
                    seen_o += 1
                    seen_n += 1
                else:
                    raise SystemExit('bad hunk body line: %r' % ln)
                k += 1
            hunks.append((start, body))
            continue
        k += 1
    return hunks


def apply_hunks(text, hunks):
    """Apply hunks in order; git's -start is in pre-patch coordinates, so
    carry the running line delta to place each hunk at its current line."""
    lines = text.splitlines()
    delta = 0
    for start, body in hunks:
        old = [ln[1:] for ln in body if ln.startswith((' ', '-'))]
        new = [ln[1:] for ln in body if ln.startswith((' ', '+'))]
        pos = max(0, start + delta)
        if old and lines[pos:pos + len(old)] != old:
            for cand in range(max(0, pos - 3), min(len(lines), pos + 3) + 1):
                if lines[cand:cand + len(old)] == old:
                    pos = cand
                    break
            else:
                raise ValueError('hunk does not apply at %d (+%d)'
                                 % (start, delta))
        lines[pos:pos + len(old)] = new
        delta += len(new) - len(old)
    return '\n'.join(lines) + ('\n' if lines else '')


def load_sources(base_dir, patch_dir, skip_patches=()):
    files = {}
    kdir = base_dir / 'src/kernel'
    if kdir.is_dir():
        for p in sorted(kdir.glob('*.s')):
            files['src/kernel/' + p.name] = p.read_text()
    for patch in sorted(Path(patch_dir).glob('0*.patch')):
        if patch.name in skip_patches:
            continue
        text = patch.read_text()
        targets = set(re.findall(r'^diff --git a/(\S+) b/', text, re.M))
        targets |= set(re.findall(r'^\+\+\+ b/(\S+)', text, re.M))
        for t in sorted(targets):
            if not t.startswith(TARGET_PREFIX) or not t.endswith('.s'):
                continue
            hunks = parse_hunks(text, t)
            if not hunks:
                continue
            files[t] = apply_hunks(files.get(t, ''), hunks)
    return files


def all_routines(files):
    routines = {}
    dups = []
    for path in sorted(files):
        for name, rout in parse_routines(files[path]).items():
            if name in routines:
                dups.append((name, path))
            else:
                routines[name] = rout
    return routines, dups


# ---------------------------------------------------------------- self-test

def selftest():
    fails = []

    def case(name, ok, extra=''):
        if not ok:
            fails.append(name)
            print('  FAIL %s %s' % (name, extra))
        else:
            print('  ok   %s' % name)

    min_base = '''PRC_SET_FDOBJ
             phx
             lda   P_TMP2
             rts

PRC_PTY_SYNC
             jsr   B1_CALL
             da    B1_PTY_SYNC
             rts

B1_CALL
             pla
             sta   P_TMP
             pla
             sta   P_TMP2
             rts
'''
    full_base = min_base + '''
PRC_INC_OBJ_A
             cmp   #FD_DEV_BASE
             bcs   :done
             tax
             inc   OFT_REFCNT,x
:ptyincd     jsr   PRC_PTY_SYNC
             plx
             rts
:done        rts

PRC_DFLT_FDS
             stz   P_FD
:loop        lda   P_FD
             sta   P_TMP2
             jsr   PRC_INC_OBJ_A
             lda   PRC_CHILD_PID
             sta   P_PID
             jsr   PRC_SET_FDOBJ
             inc   P_FD
             bra   :loop
'''
    patched = full_base.replace(
        ':ptyincd     jsr   PRC_PTY_SYNC',
        ':ptyincd     lda   P_TMP\n'
        '             pha\n'
        '             lda   P_TMP2\n'
        '             pha\n'
        '             jsr   PRC_PTY_SYNC\n'
        '             pla\n'
        '             sta   P_TMP2\n'
        '             pla\n'
        '             sta   P_TMP')

    def run(text):
        routines, _ = all_routines({'src/kernel/t.s': text})
        return analyse(routines)

    f = run(full_base)
    case('unpatched PRC_INC_OBJ_A -> PRC_DFLT_FDS P_TMP2 clobber flagged',
         any(x['routine'] == 'PRC_DFLT_FDS' and x['cell'] == 'P_TMP2'
             and x['callee'] == 'PRC_INC_OBJ_A' for x in f), repr(f))
    case('patched PRC_INC_OBJ_A (save/restore) is clean', not run(patched))

    routines, _ = all_routines({'src/kernel/t.s': min_base.replace(
        'jsr   PRC_INC_OBJ_A', 'jsr   PRC_SET_FDOBJ')})
    case('a non-B1_CALL callee is ignored', not analyse(routines))

    caller = '''PRC_FOO
             sta   P_TMP2
             lda   P_TMP2
             pha
             jsr   PRC_PTY_SYNC
             pla
             sta   P_TMP2
             lda   P_TMP2
             rts
'''
    case('caller-side save/restore is clean',
         not run(caller + min_base))

    dead = '''PRC_FOO
             sta   P_TMP
             jsr   PRC_PTY_SYNC
             sta   P_TMP
             lda   P_TMP
             rts
'''
    case('a rewrite between clobber and read is clean',
         not run(dead + min_base))

    # Branch-exclusive arms must not merge (PRC_FDACTIONS :dup / :close).
    branchy = '''PRC_FOO
             cmp   #1
             beq   :dup
             cmp   #2
             beq   :close
             rts
:dup         jsr   PRC_PTY_SYNC
             bra   :adv
:close       lda   P_TMP
             rts
:adv         clc
             rts
'''
    case('branch-exclusive arms are not merged', not run(branchy + min_base))

    # A write in one arm and a read after the merge IS a real path.
    merged = '''PRC_FOO
             sta   P_TMP
             jsr   PRC_PTY_SYNC
             bra   :join
             nop
:join        lda   P_TMP
             rts
'''
    case('write->clobber->read along a path is flagged',
         any(x['routine'] == 'PRC_FOO' for x in run(merged + min_base)))

    # The real series, when the patched base exists: 535678eb shape (no 0045)
    # must be flagged, 8a9948d5 shape (with 0045) must be clean.
    if (BASE / 'src/kernel').is_dir():
        try:
            # Apply the full series, then reverse 0045's procfd2 hunk for
            # the no-0045 control.  Skipping 0045 in load_sources shifts
            # later procfd2 hunks (e.g. A2-2518's tail call) by 8 lines
            # and fails on line offset rather than the clobber.
            files = load_sources(BASE, PATCH_DIR)
            patch45 = PATCH_DIR / '0045-A2-1521-pty-inc-preserve-ptmp.patch'
            target = 'src/kernel/procfd2.s'
            rev = []
            for start, body in parse_hunks(patch45.read_text(), target):
                rbody = []
                for ln in body:
                    if ln.startswith('+'):
                        rbody.append('-' + ln[1:])
                    elif ln.startswith('-'):
                        rbody.append('+' + ln[1:])
                    else:
                        rbody.append(ln)
                rev.append((start, rbody))
            no45 = dict(files)
            no45[target] = apply_hunks(no45[target], rev)
            routines, _ = all_routines(no45)
            f = analyse(routines)
            hit = any(x['routine'] in ('PRC_DFLT_FDS', 'FRK_DUP_FDS')
                      and x['cell'] == 'P_TMP2' for x in f)
            case('real 535678eb series (no 0045) is flagged', hit, repr(f))
            routines, _ = all_routines(files)
            f = analyse(routines)
            case('real 8a9948d5 series (with 0045) is clean', not f, repr(f))
        except Exception as exc:                       # noqa: BLE001
            case('real series replay', False, repr(exc))
    else:
        print('  skip real-series replay (no %s)' % BASE)

    if fails:
        print('check-ptmp-clobber: self-test FAIL (%d: %s)'
              % (len(fails), ', '.join(fails)))
        return 1
    print('check-ptmp-clobber: self-test PASS')
    return 0


# ---------------------------------------------------------------- live

def live(verbose=False):
    if not (BASE / 'src/kernel').is_dir():
        print('check-ptmp-clobber: SKIP (no %s)' % BASE)
        return 0
    files = load_sources(BASE, PATCH_DIR)
    for alt in ALTERNATES:
        files.pop(alt, None)
    routines, dups = all_routines(files)
    if dups:
        print('check-ptmp-clobber: unexpected duplicate routine label(s): %s'
              % ', '.join('%s(%s)' % (n, p) for n, p in sorted(dups)))
        return 1
    findings = analyse(routines, verbose=verbose)
    print('check-ptmp-clobber: %d file(s), %d routine(s)'
          % (len(files), len(routines)))
    if findings:
        for x in findings:
            print('  CLOBBER %s holds %s across %s'
                  % (x['routine'], x['cell'], x['callee']))
            print('    call: %s' % x['line'])
            print('    read: %s' % x['read'])
        print('check-ptmp-clobber: FAIL (%d live clobber site(s))'
              % len(findings))
        return 1
    print('check-ptmp-clobber: PASS (no P_TMP/P_TMP2 live across B1_CALL)')
    return 0


def main():
    verbose = '--verbose' in sys.argv or '-v' in sys.argv
    if '--self-test' in sys.argv:
        return selftest()
    return live(verbose)


if __name__ == '__main__':
    sys.exit(main())
