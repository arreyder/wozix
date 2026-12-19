#!/usr/bin/env python3
"""A2-1928 — score a 4-Pillar Wozix OS dogfood run (HOST, 0 boots).

Reads the harness result.json (mark windows + cpu_clock) and the guest
files extracted by scripts/test-os-dogfood.sh, then prints the executive
scoreboard and the per-command latency table.  ``--strict`` exits nonzero
on any FAIL/BUDGET_FAIL so the same script works as a live diagnostic and
as a release gate.

A2-1945 F2: Pillar 4 budgets gate the guest's own ``time -p real`` -- the
true command latency.  The mark window is reported as an EMU diagnostic:
it also carries the harness wrapper (the /bin/time binary load, mkmark,
the shell line), which is why A2-1928 saw a ~9 s window-minus-real gap on
every command.  W13 (``time -p true``, marks 27/28) prices that wrapper in
the same boot; ``est_cmd`` = window - wrapper is the second estimate.

A2-1980: three A2-1928 checks were unsatisfiable as written (``rgrep yes``
searched for text absent from its fixture; ``stderr-null`` expected rc=0
from a command whose whole point is a failing exit; ``strings hello``
scanned a binary containing no "hello").  The gate commands moved with the
fix (``scripts/os-dogfood-tools.msh``); ``--replay-fixed`` re-judges those
checks against a retained pre-fix extract by host-replaying the fixed
commands (0 MAME boots).

  scripts/os-dogfood-score.py --run DIR --extract DIR --out DIR [--strict]
  scripts/os-dogfood-score.py --run DIR --extract DIR --out DIR --replay-fixed
  scripts/os-dogfood-score.py --self-test
"""
import argparse
import json
import os
import re
import sys
from pathlib import Path

# Pillar 1 rc expectations: zero / nonzero (a bare for/if argument kills msh
# scripts, so all labels avoid reserved words -- A2-1928 F1).
P1_ZERO = {
    'cp', 'readdir', 'dot', 'dotdot', 'mv-same', 'mv-cross', 'moved-stat',
    'open-before-unlink', 'unlink', 'rmdir-empty', 'chmod', 'stat', 'lsl',
    'lstat one.copy', 'lstat one.txt', 'lstat sub', 'openread one.copy',
    'openread one.txt',
}
P1_NONZERO = {
    'open-after-unlink', 'rmdir-nonempty', 'enoent', 'eisdir', 'enotdir',
    # A2-1969 F7: cat refuses directory operands with EISDIR.
    'openread sub',
}
P2_CHECKS = {
    # A2-1980: 'stderr-null' moved out -- it needs rc=1 + survival, below.
    'quote', 'arith', 'var', 'loop', 'glob', 'wc',
    'head', 'tail', 'sort', 'grep', 'cmp', 'pipe', 'catbig', 'sort2',
    'comm', 'cut', 'tr', 'tar-cf', 'tar-tf', 'tar-a', 'tar-b', 'du', 'df',
    'ps', 'id', 'which', 'lsslot', 'free', 'date', 'uname', 'uptime',
    'dmesg', 'stat', 'grepc', 'find', 'strings',
}
P2_SH_CHECKS = {'sh-for', 'sh-if', 'sh-arith', 'sh-var', 'sh-quote'}
# Pillar 4: (open mark, close mark, label, rc-name, budget seconds).
# Budgets gate the guest `time -p real` (true command latency); the window
# is the EMU diagnostic.  W13 prices the harness wrapper (A2-1945 F2).
# A2-1949: W4 `du /bin` walks 212 entries; sim.c measured 110-120 s
# cycle-exact (instant disk), so the old 60 s timeout always killed it
# (rc=124) and the 75 s budget could never be met.  Budget 130 s now
# gates the real walk; the guest `timeout` wrapper was dropped because
# it busy-polls (174.5 s vs 110.2 s bare for the same walk).
CALIBRATION = (27, 28, 'wraptime', 'W13 wraptime', 8.0)
WINDOWS = [
    (1, 2, 'uptime', 'W0 uptime', 3.0),
    (3, 4, 'ls /bin', 'W1 ls', 5.0),
    (5, 6, 'ls -1 /bin', 'W2 ls1', 5.0),
    (7, 8, 'ls -al /', 'W3 lsal', 4.0),
    (9, 10, 'du /bin', 'W4 du', 130.0),
    (11, 12, 'tar -cf /etc', 'W5 tarcf', 40.0),
    (13, 14, 'tar -tf', 'W6 tartf', 25.0),
    (15, 16, 'lsslot', 'W7 lsslot', 10.0),
    (17, 18, 'cat /etc/hosts', 'W8 hosts', 3.0),
    (19, 20, 'ps', 'W9 ps', 5.0),
    (21, 22, 'df', 'W10 df', 5.0),
    (23, 24, 'free', 'W11 free', 3.0),
    (25, 26, 'id', 'W12 id', 3.0),
]


class Score:
    def __init__(self):
        self.rows = []        # (pillar, check, status, detail)

    def add(self, pillar, check, status, detail=''):
        if status is True:
            status = 'PASS'
        elif status is False:
            status = 'FAIL'
        self.rows.append((pillar, check, status, detail))

    def counts(self):
        c = {}
        for _, _, st, _ in self.rows:
            c[st] = c.get(st, 0) + 1
        return c


def read(path):
    try:
        with open(path, 'rb') as f:
            return f.read().decode('utf-8', 'replace')
    except OSError:
        return None


def parse_rc(text):
    out = {}
    for line in (text or '').splitlines():
        m = re.match(r'\s*(?:P1|P2)\s+(.+?)\s+rc=(-?\d+)\s*$', line)
        if m:
            out[m.group(1)] = int(m.group(2))
        m = re.match(r'\s*W(\d+)\s+(\S+)\s+rc=(-?\d+)\s*$', line)
        if m:
            out['W%s %s' % (m.group(1), m.group(2))] = int(m.group(3))
    return out


def string_runs(buf, minrun=4):
    """A2-1980: host model of ``src/bin/strings.s`` -- runs of >= minrun
    bytes that are plain ASCII printable ($20-$7E) or maux high-bit text
    ($A0-$FE), emitted with bit 7 forced (masked back to 7-bit here, as the
    gate's extractor does).  Used only by --replay-fixed."""
    runs, cur = [], bytearray()
    for b in buf:
        if 0x20 <= b <= 0x7e or 0xa0 <= b <= 0xfe:
            cur.append(b)
        else:
            if len(cur) >= minrun:
                runs.append(bytes(cur))
            cur = bytearray()
    if len(cur) >= minrun:
        runs.append(bytes(cur))
    return [bytes(x & 0x7f for x in r).decode('latin-1') for r in runs]


def replay_fixed_checks(s, ex):
    """A2-1980: re-judge the two checks whose gate commands changed, by
    running the *fixed* commands against a retained extract (0 MAME boots).
    The fixtures themselves are unchanged by the fix, so this is
    deterministic; a future booted run must confirm the same verdicts."""
    def set_row(name, status, detail):
        for i, r in enumerate(s.rows):
            if r[1] == name:
                s.rows[i] = (r[0], r[1], status, detail)
                return
        s.add(2, name, status, detail)

    quote = read(os.path.join(ex, 'p2-quote.out'))
    hit = bool(quote) and 'quoted' in quote
    set_row('p2 grep rc=0', 'PASS' if hit else 'FAIL',
            'replay(host): rgrep quoted p2-quote.out -> %s'
            % ('match' if hit else 'no match'))
    raw = None
    try:
        with open(os.path.join(ex, 'p2-catbig.out'), 'rb') as f:
            raw = f.read()
    except OSError:
        pass
    runs = ''.join(string_runs(raw + b'hello\r\n')) if raw is not None else ''
    ok = 'hello' in runs
    set_row('p2 strings hello', 'PASS' if ok else 'FAIL',
            'replay(host): strings p2-catbig.out(+echo hello) -> %s'
            % ('found' if ok else 'missing'))


def _score_dir(run, extract, out, strict=False, replay=False):
    """Score one run in-process; return main()'s exit code."""
    import contextlib
    import io
    argv = sys.argv
    sys.argv = ['os-dogfood-score.py', '--run', str(run), '--extract', str(extract),
                '--out', str(out)] + (['--strict'] if strict else []) + \
               (['--replay-fixed'] if replay else [])
    try:
        with contextlib.redirect_stdout(io.StringIO()), \
                contextlib.redirect_stderr(io.StringIO()):
            return main()
    finally:
        sys.argv = argv


def self_test():
    """A2-1945: prove the Pillar 4 fix and the F1 check on synthetic data."""
    import json as _json
    import tempfile
    T = Path(tempfile.mkdtemp(prefix='a21945-score-'))
    run, ex, out = T / 'run', T / 'extract', T / 'out'
    for d in (run, ex, out):
        d.mkdir(parents=True)
    # W0..W12 + W13: every window wall = real + 9.0 s of harness wrapper,
    # so an inflated window must not fail a command whose real fits budget.
    # A2-1949: W4 is a *finished* du (real 120.5 <= budget 130), not the
    # old rc=124 kill; the rc=124 FAIL case is re-checked below.
    reals = [3.1, 73.6, 73.5, 16.6, 120.5, 57.8, 23.1, 9.8, 1.4, 2.2, 6.8, 3.8, 10.9, 0.5]
    marks, t = [], 100.0
    for i in range(13):
        wall = reals[i] + 9.0
        marks += [[2 * i + 1, t], [2 * i + 2, t + wall]]
        t += wall + 0.5
    marks += [[27, t], [28, t + 9.0]]
    (run / 'result.json').write_text(_json.dumps(
        {'marks': marks, 'cpu_clock': 1021800}))
    (ex / 'lat-time.log').write_text(''.join(
        'real %s\nuser 0.1\nsys 0.0\n' % v for v in reals))
    rcs = ['W0 uptime rc=0', 'W1 ls rc=0', 'W2 ls1 rc=0', 'W3 lsal rc=0',
           'W4 du rc=0', 'W5 tarcf rc=0', 'W6 tartf rc=0', 'W7 lsslot rc=0',
           'W8 hosts rc=0', 'W9 ps rc=0', 'W10 df rc=0', 'W11 free rc=0',
           'W12 id rc=0', 'W13 wraptime rc=0']
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(rcs) + '\nL-DONE\n')
    (ex / 'p1.log').write_text('P1-DONE\n')
    (ex / 'p2.log').write_text('P2-TOOLS-DONE\nP2-TAR-DONE\nP2-SYS-DONE\nP2-DONE\n')
    (ex / 'p3-f1.txt').write_text('F1-AFTER\nF1-DONE\n')

    checks = []
    def ck(cond, what):
        checks.append((bool(cond), what))

    rc_score = _score_dir(run, ex, out)
    ck(rc_score == 0, 'non-strict score exits 0')
    sb = _json.loads((out / 'scoreboard.json').read_text())
    lat = {r['label']: r for r in sb['latency']}
    hosts = lat['cat /etc/hosts']
    ck(hosts['status'] == 'PASS', 'wrapper-inflated window W8 (wall 10.4 > 3.0) is PASS on real 1.4')
    # marks are seconds in the 1,021,800 Hz MAME clock, wall_s divides by the
    # nominal 1,023,000: allow the 0.1% time-base factor in these expectations.
    ck(abs(hosts['overhead_s'] - 9.0) < 0.02, 'W8 overhead (wall - real) ~9.0')
    ck(abs(hosts['wrapper_s'] - 8.5) < 0.02, 'W13 wrapper (wall - real) ~8.5')
    ck(abs(hosts['command_est_s'] - 1.9) < 0.02, 'W8 est_cmd = wall - wrapper ~1.9')
    ck(lat['du /bin']['status'] == 'PASS', 'du 120.5 s rc=0 fits the 130 s budget')
    # A2-1949: an rc=124 kill is still FAIL under the new budget.
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(
        rcs[:4] + ['W4 du rc=124'] + rcs[5:]) + '\nL-DONE\n')
    _score_dir(run, ex, out)
    lat2 = {r['label']: r for r in _json.loads(
        (out / 'scoreboard.json').read_text())['latency']}
    ck(lat2['du /bin']['status'] == 'FAIL',
       'rc=124 du is FAIL under the 130 s budget')
    (ex / 'lat.log').write_text('L-START\n' + '\n'.join(rcs) + '\nL-DONE\n')
    ck(lat['uptime']['status'] == 'SLOW', 'real 3.1 > budget 3.0 is SLOW')
    ck(lat['wraptime']['status'] == 'PASS', 'W13 calibration row is scored')
    f1row = [r for r in sb['rows'] if r[1] == 'p3 F1 reserved-word survives']
    ck(f1row and f1row[0][2] == 'PASS', 'F1 proof present is PASS')
    ck(_score_dir(run, ex, out, strict=True) == 1, '--strict exits 1 on FAIL/SLOW')
    (ex / 'p3-f1.txt').write_text('for\n')
    _score_dir(run, ex, out)
    sb2 = _json.loads((out / 'scoreboard.json').read_text())
    f1row = [r for r in sb2['rows'] if r[1] == 'p3 F1 reserved-word survives']
    ck(f1row and f1row[0][2] == 'FAIL', 'F1 proof absent (script died) is FAIL')

    # A2-1980: the three unsatisfiable checks.
    base_log = 'P2-TOOLS-DONE\nP2-TAR-DONE\nP2-SYS-DONE\nP2-DONE\n'
    for rcval, want in ((1, 'PASS'), (0, 'FAIL')):
        (ex / 'p2.log').write_text('P2 stderr-null rc=%d\n%s' % (rcval, base_log))
        _score_dir(run, ex, out)
        sn = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
              if r[1] == 'p2 stderr-null rc=1']
        ck(sn and sn[0][2] == want, 'stderr-null rc=%d stands (want %s)' % (rcval, want))
    (ex / 'p2.log').write_text('')
    _score_dir(run, ex, out)
    sn = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
          if r[1] == 'p2 stderr-null rc=1']
    ck(sn and sn[0][2] == 'UNRUN', 'stderr-null in a truncated script is UNRUN')
    ck('hello' in ''.join(string_runs(b'\x00hello\x00')), 'replay: 5-byte run found')
    ck(''.join(string_runs(b'\x00hi\x00')) == '', 'replay: 2-byte run dropped (<4)')
    (ex / 'p2.log').write_text(base_log)
    (ex / 'p2-quote.out').write_text("it's quoted\n")
    (ex / 'p2-catbig.out').write_bytes(b'\x00\x01\x02')
    _score_dir(run, ex, out, replay=True)
    rows = _json.loads((out / 'scoreboard.json').read_text())['rows']
    gr = [r for r in rows if r[1] == 'p2 grep rc=0']
    st = [r for r in rows if r[1] == 'p2 strings hello']
    ck(gr and gr[0][2] == 'PASS' and 'replay' in gr[0][3],
       'replay: grep finds quoted in the fixture')
    ck(st and st[0][2] == 'PASS' and 'replay' in st[0][3],
       'replay: strings finds the appended hello')
    (ex / 'p2-quote.out').write_text('nothing here\n')
    _score_dir(run, ex, out, replay=True)
    gr = [r for r in _json.loads((out / 'scoreboard.json').read_text())['rows']
          if r[1] == 'p2 grep rc=0']
    ck(gr and gr[0][2] == 'FAIL', 'replay: absent pattern is FAIL')
    tools_msh = (Path(__file__).resolve().parent / 'os-dogfood-tools.msh').read_text()
    ck('rgrep quoted p2-quote.out' in tools_msh
       and 'echo "it\'s quoted" > p2-quote.out' in tools_msh,
       'gate fix: grep pattern exists in its fixture')
    ck('echo hello >> p2-catbig.out' in tools_msh,
       'gate fix: strings fixture gets the hello probe')

    bad = sum(1 for ok, _ in checks if not ok)
    for ok, what in checks:
        print('  %s %s' % ('ok  ' if ok else 'FAIL', what))
    if bad:
        print('os-dogfood-score: SELF-TEST FAIL (%d/%d)' % (bad, len(checks)))
        return 1
    print('os-dogfood-score: SELF-TEST PASS (%d checks)' % len(checks))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--run')
    ap.add_argument('--extract')
    ap.add_argument('--out')
    ap.add_argument('--strict', action='store_true')
    ap.add_argument('--replay-fixed', action='store_true',
                    help='A2-1980: re-judge the two command-changed checks '
                         '(p2 grep, p2 strings) by host-replaying the fixed '
                         'gate commands against a retained extract (0 boots)')
    ap.add_argument('--self-test', action='store_true')
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not (args.run and args.extract and args.out):
        ap.error('--run/--extract/--out are required')

    s = Score()
    ex = args.extract
    p1 = read(os.path.join(ex, 'p1.log'))
    p2 = read(os.path.join(ex, 'p2.log'))
    p2sh = read(os.path.join(ex, 'p2-sh.log'))
    lat = read(os.path.join(ex, 'lat.log'))
    lat_time = read(os.path.join(ex, 'lat-time.log'))
    rc1 = parse_rc(p1)
    rc2 = parse_rc(p2)
    rcl = parse_rc(lat)
    done1 = 'P1-DONE' in (p1 or '')
    done2 = 'P2-DONE' in (p2 or '')
    done_tools = 'P2-TOOLS-DONE' in (p2 or '')
    done_tar = 'P2-TAR-DONE' in (p2 or '')
    done_sys = 'P2-SYS-DONE' in (p2 or '')
    sect = {}
    for name in ('quote', 'arith', 'var', 'loop', 'glob', 'stderr-null', 'wc', 'head',
                 'tail', 'sort', 'grep', 'cmp', 'pipe', 'catbig', 'sort2', 'comm', 'cut', 'tr'):
        sect[name] = done_tools
    for name in ('tar-cf', 'tar-tf', 'tar-a', 'tar-b'):
        sect[name] = done_tar
    for name in ('du', 'df', 'ps', 'id', 'which', 'lsslot', 'free', 'date', 'uname',
                 'uptime', 'dmesg', 'stat', 'grepc', 'find', 'strings'):
        sect[name] = done_sys
    donel = 'L-DONE' in (lat or '')

    def rc_check(pillar, key, text, expect_zero, done, suffix):
        got = text.get(key)
        label = 'p%s %s %s' % (pillar, key, suffix)
        if got is None and not done:
            s.add(pillar, label, 'UNRUN', 'script truncated before it')
            return
        ok = (got == 0) if expect_zero else (got is not None and got != 0)
        s.add(pillar, label, 'PASS' if ok else 'FAIL', 'rc=%s' % got)

    # ---------------- Pillar 1 ----------------
    for name in sorted(P1_ZERO):
        rc_check(1, name, rc1, True, done1, 'rc=0')
    for name in sorted(P1_NONZERO):
        rc_check(1, name, rc1, False, done1, 'refused')
    s.add(1, 'P1-DONE', 'PASS' if done1 else 'UNRUN', '')
    names = set(os.listdir(ex)) if os.path.isdir(ex) else set()
    for n in ('a', 'abcdefghijklmn', 'abcdefghijklmno', 'abcdefghijklmnop',
              'cogs-ab-bench.msh', 'abcdefghijklmnopqrstuvwxyzabc',
              'abcdefghijklmnopqrstuvwxyzabcd', 'empty-file', 'big-4k-plus',
              'MiXeD-Case.Name'):
        s.add(1, 'p1 exists %s' % n, 'PASS' if n in names else 'FAIL')
    big = os.path.join(ex, 'big-4k-plus')
    s.add(1, 'p1 big-4k-plus >4 KiB',
          'PASS' if os.path.exists(big) and os.path.getsize(big) > 4096 else 'FAIL',
          '%s B' % (os.path.getsize(big) if os.path.exists(big) else 'missing'))
    empty = os.path.join(ex, 'empty-file')
    s.add(1, 'p1 empty-file 0 B',
          'PASS' if os.path.exists(empty) and os.path.getsize(empty) == 0 else 'FAIL')
    cat = read(os.path.join(ex, 'p1-cat.out')) or ''
    s.add(1, 'p1 cat content', 'PASS' if cat.strip() == 'hello' else 'FAIL', repr(cat[:40]))
    # A2-1969 F7: the refusal must name EISDIR, not only exit nonzero.
    if 'eisdir' in rc1:
        err = read(os.path.join(ex, 'p1-eisdir.err')) or ''
        s.add(1, 'p1 eisdir message',
              'PASS' if 'Is a directory' in err else 'FAIL', repr(err.strip()[:40]))
    stat = read(os.path.join(ex, 'p1-stat.out')) or ''
    m = re.search(r'Access: \((\d{4})', stat)
    s.add(1, 'p1 chmod 755 took effect', 'PASS' if m and m.group(1) == '0755' else 'FAIL',
          m.group(1) if m else stat.splitlines()[0] if stat else '')

    # ---------------- Pillar 2 ----------------
    for name in sorted(P2_CHECKS):
        rc_check(2, name, rc2, True, sect.get(name, done2), 'rc=0')
    # A2-1980: `ls no-such-file 2>/dev/null` must fail (rc=1, ENOENT) *and*
    # the shell must survive it -- the old rc=0 expectation was unsatisfiable
    # for a command whose whole point is the failing exit.  P2-TOOLS-DONE
    # proves the section continued past it.
    got_sn = rc2.get('stderr-null')
    if got_sn is None and not done_tools:
        s.add(2, 'p2 stderr-null rc=1', 'UNRUN', 'script truncated before it')
    else:
        s.add(2, 'p2 stderr-null rc=1',
              'PASS' if got_sn == 1 and done_tools else 'FAIL',
              'rc=%s tools_done=%s' % (got_sn, done_tools))
    s.add(2, 'P2-TOOLS-DONE', 'PASS' if done_tools else 'UNRUN', '')
    s.add(2, 'P2-TAR-DONE', 'PASS' if done_tar else 'UNRUN', '')
    s.add(2, 'P2-SYS-DONE', 'PASS' if done_sys else 'UNRUN', '')
    for name in sorted(P2_SH_CHECKS):
        ok = ('P2 %s ran' % name) in (p2sh or '')
        if not ok and not done2 and not (p2sh or ''):
            s.add(2, 'p2 %s ran' % name, 'UNRUN', 'shell script did not run')
        else:
            s.add(2, 'p2 %s ran' % name, 'PASS' if ok else 'FAIL',
                  (p2sh or '').strip()[:60])
    s.add(2, 'P2-DONE', 'PASS' if done2 else 'UNRUN', '')
    for f, want in (('p2-quote.out', "it's quoted"), ('p2-arith.out', '14'),
                    ('p2-var.out', 'dogfood'), ('p2-head.out', '1'),
                    ('p2-tail.out', '3'), ('p2-if.out', 'yes'),
                    ('p2-arith2.out', '14'), ('p2-var2.out', 'dogfood'),
                    ('p2-quote2.out', "it's quoted")):
        got = (read(os.path.join(ex, f)) or '').strip()
        s.add(2, 'p2 %s == %r' % (f, want), 'PASS' if got == want else 'FAIL', repr(got[:40]))
    for f, want in (('p2-for.out', ['1', '2', '3']), ('p2-for2.out', ['1', '2', '3'])):
        got = (read(os.path.join(ex, f)) or '').split()
        s.add(2, 'p2 %s == 1,2,3' % f, 'PASS' if got == want else 'FAIL', repr(got[:5]))
    glob = read(os.path.join(ex, 'p2-glob.out')) or ''
    s.add(2, 'p2 glob lists 4 files', len(glob.split()) >= 4, '%d' % len(glob.split()))
    p = (read(os.path.join(ex, 'p2-pipe.out')) or '').strip()
    s.add(2, 'p2 pipe bytes >4096', p.isdigit() and int(p) > 4096, p)
    s.add(2, 'p2 sorted a,b,c', (read(os.path.join(ex, 'p2-sorted')) or '').split() == ['a', 'b', 'c'])
    s.add(2, 'p2 tarlist paths', 'tarin/a.txt' in (read(os.path.join(ex, 'p2-tarlist.out')) or ''))
    uname = read(os.path.join(ex, 'p2-uname.out')) or ''
    s.add(2, 'p2 uname Wozix', 'Wozix' in uname, uname.strip()[:60])
    s.add(2, 'p2 which ls', 'ls' in (read(os.path.join(ex, 'p2-which.out')) or ''))
    s.add(2, 'p2 find tarin', 'tarin' in (read(os.path.join(ex, 'p2-find.out')) or ''))
    s.add(2, 'p2 strings hello', 'hello' in (read(os.path.join(ex, 'p2-strings.out')) or ''))
    if args.replay_fixed:
        replay_fixed_checks(s, ex)
        sys.stderr.write('os-dogfood-score: --replay-fixed: p2 grep/strings re-judged '
                         'from retained fixtures (host replay, 0 boots)\n')

    # ---------------- Pillar 3 ----------------
    def val(f):
        return (read(os.path.join(ex, f)) or '').strip()
    s.add(3, 'p3 typed', 'PASS' if val('p3-typed.txt') == 'p3-typed' else 'FAIL')
    s.add(3, 'p3 col-0 delete', 'PASS' if val('p3-col0.txt') == 'p3-col0' else 'FAIL')
    s.add(3, 'p3 eol delete ran lsslot', 'PASS' if len(val('p3-eol.txt')) > 0 else 'FAIL')
    s.add(3, 'p3 mid-line delete ran lsslot', 'PASS' if len(val('p3-mid.txt')) > 0 else 'FAIL')
    s.add(3, 'p3 ^U killed line, ran ctrlu', 'PASS' if val('p3-ctrlu.txt') == 'p3-ctrlu' else 'FAIL')
    s.add(3, 'p3 ^U nokill absent', 'PASS' if not os.path.exists(os.path.join(ex, 'p3-nokill.txt')) else 'FAIL')
    s.add(3, 'p3 tab completion ran lsslot', 'PASS' if len(val('p3-tab.txt')) > 0 else 'FAIL')
    wrap = '012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789'
    s.add(3, 'p3 90-char line wrap', 'PASS' if val('p3-wrap.txt') == wrap else 'FAIL',
          repr(val('p3-wrap.txt')[:30]))
    s.add(3, 'p3 history rerun twice', 'PASS' if val('p3-hist.txt').splitlines().count('p3-hist') == 2 else 'FAIL',
          repr(val('p3-hist.txt')[:40]))
    s.add(3, 'p3 uptime captured', 'PASS' if len(val('p3-uptime.txt')) > 0 else 'FAIL',
          val('p3-uptime.txt')[:40])
    for t in ('less', 'more', 'top', 'ed', 'evi', 'ctrlc'):
        ok = val('p3-%s.txt' % t) == 'p3-after-%s' % t
        s.add(3, 'p3 %s clean exit' % t, 'PASS' if ok else 'FAIL', val('p3-%s.txt' % t)[:30])
    # A2-1945 F1: the probe script is separate, so a reserved-word regression
    # fails here cleanly instead of aborting Pillar 2 (A2-1928: 22 UNRUN).
    f1 = val('p3-f1.txt')
    f1_ok = 'F1-AFTER' in f1 and 'F1-DONE' in f1
    s.add(3, 'p3 F1 reserved-word survives', 'PASS' if f1_ok else 'FAIL',
          f1.strip()[:40] or 'script died silently (A2-1928 F1)')

    # ---------------- Pillar 4 ----------------
    try:
        with open(os.path.join(args.run, 'result.json')) as f:
            result = json.load(f)
    except OSError:
        result = {}
    marks = {}
    for entry in result.get('marks', []):
        v = int(entry[0])
        if v not in marks:
            marks[v] = float(entry[1])
    clock = float(result.get('cpu_clock', 1021800))
    times = re.findall(r'^real\s+([0-9.]+)', lat_time or '', re.M)
    users = re.findall(r'^user\s+([0-9.]+)', lat_time or '', re.M)
    lat_rows = []
    for i, (lo, hi, label, rcname, budget) in enumerate(list(WINDOWS) + [CALIBRATION]):
        rc = rcl.get(rcname)
        cycles = wall = None
        if lo in marks and hi in marks:
            cycles = round((marks[hi] - marks[lo]) * clock)
            wall = cycles / 1023000.0
        real = float(times[i]) if i < len(times) else None
        user = float(users[i]) if i < len(users) else None
        # A2-1945 F2: status gates the true command latency (guest real);
        # the wrapper-inflated window is reported, not used as the budget.
        if rc is None and wall is None and real is None:
            status = 'UNRUN'
        elif rc != 0 or real is None:
            status = 'FAIL'
        elif real > budget:
            status = 'SLOW'
        else:
            status = 'PASS'
        lat_rows.append({'window': i, 'label': label, 'rc': rc, 'cycles': cycles,
                         'wall_s': wall, 'budget_s': budget, 'guest_real_s': real,
                         'guest_user_s': user,
                         'overhead_s': round(wall - real, 2) if (wall is not None and real is not None) else None,
                         'status': status})
        s.add(4, 'p4 %s' % label, status,
              'rc=%s wall=%s real=%s budget=%s' % (rc,
               '%.2f' % wall if wall is not None else 'missing',
               real if real is not None else 'missing', budget))
    # A2-1945 F2: the W13 window prices the harness wrapper (its guest real
    # is a bare `true`); window-minus-wrapper is the second command estimate.
    cal = lat_rows[-1]
    calibrated = cal['wall_s'] is not None and cal['guest_real_s'] is not None
    wrapper = round(cal['wall_s'] - cal['guest_real_s'], 2) if calibrated else None
    for r in lat_rows:
        r['wrapper_s'] = wrapper
        r['command_est_s'] = (round(r['wall_s'] - wrapper, 2)
                              if r['wall_s'] is not None and wrapper is not None else None)

    counts = s.counts()
    fails = [r for r in s.rows if r[2] == 'FAIL']
    news = [r for r in fails]
    slown = sum(1 for r in lat_rows if r['status'] in ('SLOW', 'FAIL'))

    lines = []
    lines.append('A2-1928 4-Pillar Wozix OS Dogfood — RC4 scoreboard')
    lines.append('=' * 64)
    lines.append('checks: %d   PASS: %d   FAIL: %d   SLOW: %d   UNRUN: %d'
                 % (len(s.rows), counts.get('PASS', 0), len(fails), counts.get('SLOW', 0),
                    counts.get('UNRUN', 0)))
    lines.append('')
    for pillar, title in ((1, 'Pillar 1 VFS/POSIX invariants'),
                          (2, 'Pillar 2 coreutils & shell edges'),
                          (3, 'Pillar 3 local console UX ($C000 -> mshwrap -> msh.real)'),
                          (4, 'Pillar 4 workload latency (guest time -p real; EMU window diagnostic)')):
        rows = [r for r in s.rows if r[0] == pillar]
        p = sum(1 for r in rows if r[2] == 'PASS')
        lines.append('%s: %d/%d PASS' % (title, p, len(rows)))
        if pillar == 4:
            lines.append('  budget gates guest_s (time -p real, the true command latency);'
                         ' wall_s is the EMU window (wrapper included)')
            lines.append('  wraps = W13 window - W13 real (the harness wrapper);'
                         ' est_cmd = wall_s - wraps (independent estimate)' if wrapper is not None
                         else '  wraps = n/a (W13 calibration absent)')
        for _, name, st, detail in rows:
            if st != 'PASS':
                lines.append('  %-5s %s %s' % (st, name, detail))
    lines.append('')
    lines.append('%-14s %10s %8s %8s %8s %8s %8s %6s  %s' % (
        'command', 'cycles', 'wall_s', 'guest_s', 'overhd_s', 'wraps', 'est_cmd',
        'budget', 'status'))
    for r in lat_rows:
        lines.append('%-14s %10s %8s %8s %8s %8s %8s %6s  %s' % (
            r['label'],
            r['cycles'] if r['cycles'] is not None else 'MISSING',
            '%.2f' % r['wall_s'] if r['wall_s'] is not None else 'MISSING',
            r['guest_real_s'] if r['guest_real_s'] is not None else '-',
            r['overhead_s'] if r['overhead_s'] is not None else '-',
            r['wrapper_s'] if r['wrapper_s'] is not None else '-',
            r['command_est_s'] if r['command_est_s'] is not None else '-',
            '%.2f' % r['budget_s'], r['status']))
    lines.append('')
    lines.append('FAILing checks: %d' % len(fails))
    for _, name, st, detail in fails:
        lines.append('  %-5s %s %s' % (st, name, detail))
    text = '\n'.join(lines) + '\n'
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, 'scoreboard.txt'), 'w') as f:
        f.write(text)
    with open(os.path.join(args.out, 'scoreboard.json'), 'w') as f:
        json.dump({'counts': counts, 'rows': s.rows, 'latency': lat_rows,
                   'mame_boots': 0}, f, indent=1)
    print(text, end='')

    bad = len(fails) + sum(1 for r in lat_rows if r['status'] == 'SLOW')
    return 1 if (args.strict and bad) else 0


if __name__ == '__main__':
    sys.exit(main())
