#!/usr/bin/env python3
"""A2-3123: shipped native /bin/nl, /bin/expand, /bin/unexpand on the real card.

Boots the ACTUAL maux-direct-workstation.hdv, proves the three /bin
entries are byte-identical to third_party/src/maux-patched/build/{nl,expand,unexpand}.bin,
then exercises the shipped 65C02 binaries against Python oracles for the native commands (including nl padding and its
200-byte record cap):
  * Unix LF, Apple II $8D CR, CRLF and mixed endings; blank lines, empty
    files, final unterminated lines, records >255 B and >512 B;
  * 2000-line / >=16 KiB LF and CR stress (file and pipe), no truncation;
  * file args, redirected stdin and pipes; exact stdout, stderr, exit codes.

usage: check-a2-3123-...-sim.py SIM SPROM WORKDIR CARD ROOT
"""
import shutil
import subprocess
import sys
from pathlib import Path

if len(sys.argv) != 6:
    sys.exit(__doc__)
SIM, SPROM, W, CARD, ROOT = sys.argv[1:6]
ROOT = Path(ROOT)
WORK = Path(W)
WORK.mkdir(parents=True, exist_ok=True)
A2M = ROOT / 'build' / 'tools' / 'a2minix'
if not A2M.exists():
    sys.exit('check-a2-3123-workstation-nl-expand-sim: missing %s' % A2M)
BINS = {t: ROOT / 'third_party' / 'src' / 'maux-patched' / 'build' / (t + '.bin')
        for t in ('nl', 'expand', 'unexpand')}
for t, p in BINS.items():
    if not p.exists():
        sys.exit('check-a2-3123-workstation-nl-expand-sim: missing %s' % p)

checks = fails = 0


def check(ok, what, detail=''):
    global checks, fails
    checks += 1
    if ok:
        print('  ok   ' + what)
    else:
        fails += 1
        print('  FAIL ' + what + ((': ' + str(detail)) if detail else ''))


def guest_norm(raw):
    d = bytes(b & 0x7F for b in raw)
    return d.replace(b'\r\n', b'\n').replace(b'\r', b'\n')


def a2cat(card, path):
    r = subprocess.run([str(A2M), 'cat', str(card), path], capture_output=True)
    return r.returncode, r.stdout


def a2put(card, host_path, guest, mode):
    r = subprocess.run([str(A2M), 'put', str(card), str(host_path), guest,
                        '--mode', mode], capture_output=True)
    return r.returncode, r.stderr.decode('latin-1', 'replace')


def logical_lines(data):
    out, start = [], 0
    for i, b in enumerate(data):
        if b == 0x0A:
            out.append(data[start:i + 1]); start = i + 1
    if start < len(data):
        out.append(data[start:])
    return out


def native_bytes(data):
    return bytes(b | 0x80 for b in data)


def nl_oracle(data, start=1, incr=1, width=6, sep=b'\x89', body='t'):
    out = bytearray(); num = start
    for ln in logical_lines(data):
        record = ln.removesuffix(b'\n')[:200]
        donum = body == 'a' or (body == 't' and bool(record))
        if donum:
            out += native_bytes(('%*d' % (width, num)).encode('ascii'))
            num += incr
        else:
            out += b'\xa0' * width
        out += sep + record + b'\x8d'
    return bytes(out)


def _tabstop(col, tabs):
    for t in tabs:
        if col < t:
            return t
    return tabs[-1] + (col - tabs[-1] + 1)  # sentinel width-1 rule, see expand


def expand_oracle(data, tabs=(8,), iflag=False):
    tabs = list(tabs)
    out = bytearray(); bol = 1; col = 0
    for ln in logical_lines(data):
        for c in ln:
            if c in (0x09, 0x89):  # tab
                if len(tabs) == 1:
                    i = 0; stop = tabs[0] * (col // tabs[0] + 1)
                else:
                    stop = next((t for t in tabs if col < t), None)
                    if stop is None:
                        stop = col + 1  # sentinel tablist[i]=1 wrap rule
                if bol or not iflag:
                    while col < stop:
                        out.append(0xA0); col += 1
                else:
                    out.append(0x09); col = stop
            elif c in (0x08, 0x88):
                bol = 0; col = max(0, col - 1); out.append(0x88)
            elif c == 0x0A:
                bol = 1; col = 0; out.append(0x8D)
            else:
                col = min(250, col + 1)
                if c not in (0x20, 0xA0):
                    bol = 0
                out.append(c)
    return bytes(out)


def unexpand_oracle(data, tabs=(8,), aflag=False):
    out = bytearray()
    for ln in logical_lines(data):
        col, bol = 0, True
        run = bytearray()
        run_start = 0

        def flush():
            if len(run) < 2:
                out.extend(run)
            else:
                pos = run_start
                segment = 0
                for i, ch in enumerate(run):
                    if (ch & 0x7F) == 9:
                        pos = _tabstop(pos, tabs)
                    elif (ch & 0x7F) == 8:
                        pos = max(0, pos - 1)
                    else:
                        pos = min(250, pos + 1)
                    at_stop = pos % tabs[0] == 0 if len(tabs) == 1 else pos in tabs
                    if at_stop:
                        out.append(0x89)
                        segment = i + 1
                out.extend(run[segment:])
            run.clear()

        for ch in ln:
            if (ch & 0x7F) in (32, 9, 8) and (bol or aflag):
                if not run:
                    run_start = col
                run.append(ch | 0x80)
                if (ch & 0x7F) == 9:
                    col = _tabstop(col, tabs)
                elif (ch & 0x7F) == 8:
                    col = max(0, col - 1)
                else:
                    col = min(250, col + 1)
            else:
                flush()
                out.append(0x8D if ch == 10 else ch)
                col = min(250, col + 1)
                bol = False
        flush()
    return bytes(out)


# Hardcoded native behavior rows; unnumbered nl lines retain padding.
HARD = [
    (nl_oracle(b'alpha\n\nbeta\n'),
     b'\xa0'*5 + b'\xb1\x89alpha\x8d' + b'\xa0'*6 + b'\x89\x8d' +
     b'\xa0'*5 + b'\xb2\x89beta\x8d'),
    (expand_oracle(b'a\tb\n'), b'a' + b'\xa0'*7 + b'b\x8d'),
    (expand_oracle(b'\tx\n'), b'\xa0'*8 + b'x\x8d'),
    (expand_oracle(b'ab\tc\n', (4,)), b'ab\xa0\xa0c\x8d'),
    (unexpand_oracle(b'        x\n'), b'\x89x\x8d'),
    (unexpand_oracle(b'a       b\n'), b'a       b\x8d'),
    (unexpand_oracle(b'a       b\n', aflag=True), b'a\x89b\x8d'),
    (unexpand_oracle(b'    x\n', (4,)), b'\x89x\x8d'),
    (unexpand_oracle(b' \xa0x\n' + b'\xa0'*8 + b'y'),
     b'\xa0\xa0x\x8d\x89y'),
]
for got, want in HARD:
    if got != want:
        sys.exit('oracle self-test mismatch: %r != %r' % (got, want))

# Card provenance.
for t in ('nl', 'expand', 'unexpand'):
    rc, card_b = a2cat(CARD, '/bin/' + t)
    build_b = BINS[t].read_bytes()
    check(rc == 0 and card_b == build_b,
          'card /bin/%s byte-identical to native build/%s.bin (%d B)'
          % (t, t, len(build_b)))
    check(0 < len(build_b) < 0xB700,
          'native %s binary < 46848 B userland cap' % t)

# Fixtures: raw guest input and logical LF records preserving data polarity.
lf_lines = [b'alpha', b'beta', b'', b'gamma', b'delta']
lf_log = b'\n'.join(lf_lines)
mixed_log = b'one\ntwo\nthree\nfour\nfive\nsix'
tab_log = b'\tindented\nmid\tcol\ttwo\ntrailing\t\n        lead8\n  lead2\nx\n'
long300 = b'L' * 300 + b'\nend\n'
long600 = bytes(33 + (i % 90) for i in range(600)) + b'\n' + b'tail\n'
fixtures = {
    'lf': (lf_log, lf_log),
    'lowcr': (lf_log.replace(b'\n', b'\r'), lf_log),
    'polarity': (b' '*8 + b'x\r\n' + b'\xa0'*8 + b'y\x8d \xa0z',
                 b' '*8 + b'x\n' + b'\xa0'*8 + b'y\n \xa0z'),
    'cr': (b'\x8d'.join(lf_lines), lf_log),
    'crlf': (b'\x8d\x0a'.join(lf_lines), lf_log),
    'mixed': (b'one\x8dtwo\rthree\x8d\x0afour\nfive\r\nsix', mixed_log),
    'blank_lf': (b'\n\nalpha\n\n', b'\n\nalpha\n\n'),
    'blank_cr': (b'\x8d\x8dalpha\x8d\x8d', b'\n\nalpha\n\n'),
    'empty': (b'', b''),
    'tab': (tab_log, tab_log),
    'tab_cr': (tab_log.replace(b'\n', b'\x8d'), tab_log),
    'long300': (long300, long300),
    'long600': (long600, long600),
    'long600cr': (long600.replace(b'\n', b'\r'), long600),
    'long600hi': (long600.replace(b'\n', b'\x8d'), long600),
    'long600crlf': (long600.replace(b'\n', b'\r\n'), long600),
    'splitcrlf': (b'x' * 254 + b'\r\n\tq\n', b'x' * 254 + b'\n\tq\n'),
    'tablfhi': (tab_log.replace(b'\n', b'\x8a'), tab_log),
    'tabcrlf': (tab_log.replace(b'\n', b'\r\n'), tab_log),
}
stress_lines = [('r%04d xy' % i).encode('ascii') for i in range(2000)]
stress_log = b'\n'.join(stress_lines)
fixtures['stress_lf'] = (stress_log, stress_log)
fixtures['stress_cr'] = (b'\x8d'.join(stress_lines), stress_log)
check(len(stress_log) >= 16 * 1024, 'stress fixture %d B >=16 KiB, 2000 lines'
      % len(stress_log))

# Red control: CRLF passthrough would pass the old normalized comparison.
# It must fail the very same byte equality used for shipped stdout.
passthrough = b'alpha\x8d\nbeta'
expected = unexpand_oracle(b'alpha\nbeta')
check(guest_norm(passthrough) == guest_norm(expected) and passthrough != expected,
      'negative control: raw oracle rejects CRLF passthrough')

L = '/root/a3123.log'
SHARED_ERR = '/root/a3123-stderr'
NOFILE = '/root/a3123-no-such'
normal_tests, stress_tests, seen = [], [], set()


def add(name, cmd, want, want_rc=0, err_want=None, err_contains=None,
        stress=False):
    assert name not in seen, name
    seen.add(name)
    (stress_tests if stress else normal_tests).append(
        (name, cmd, want, want_rc, err_want, err_contains))


for enc in ('lf', 'lowcr', 'cr', 'crlf', 'mixed', 'blank_lf', 'blank_cr', 'polarity'):
    exp = fixtures[enc][1]
    p = '/root/a3123-f-' + enc
    add('nl_' + enc, 'nl %s' % p, nl_oracle(exp))
    add('nl_pipe_' + enc, 'cat %s | nl' % p, nl_oracle(exp))
    add('nl_stdin_' + enc, 'nl < %s' % p, nl_oracle(exp))
    add('expand_' + enc, 'expand %s' % p, expand_oracle(exp))
    add('expand_pipe_' + enc, 'cat %s | expand' % p, expand_oracle(exp))
    add('unexpand_' + enc, 'unexpand %s' % p, unexpand_oracle(exp))
    add('unexpand_pipe_' + enc, 'cat %s | unexpand' % p,
        unexpand_oracle(exp))

for enc in ('long600cr', 'long600hi', 'long600crlf', 'splitcrlf', 'tablfhi', 'tabcrlf'):
    exp = fixtures[enc][1]
    p = '/root/a3123-f-' + enc
    for tool, oracle in (('nl', nl_oracle), ('expand', expand_oracle),
                         ('unexpand', unexpand_oracle)):
        add(tool + '_' + enc, tool + ' ' + p, oracle(exp))
        add(tool + '_pipe_' + enc, 'cat ' + p + ' | ' + tool, oracle(exp))

add('nl_empty', 'nl /root/a3123-f-empty', b'')
add('nl_long300', 'nl /root/a3123-f-long300', nl_oracle(long300))
add('nl_long600', 'nl /root/a3123-f-long600', nl_oracle(long600))
add('nl_pipe_long600', 'cat /root/a3123-f-long600 | nl', nl_oracle(long600))
add('nl_v10_w3', 'nl -v 10 -w 3 /root/a3123-f-lf',
    nl_oracle(lf_log, start=10, width=3))
add('nl_i2_s', "nl -i 2 -s ' ' /root/a3123-f-lf",
    nl_oracle(lf_log, incr=2, sep=b'\xa0'))
add('nl_bn', 'nl -b n /root/a3123-f-lf', nl_oracle(lf_log, body='n'))
add('nl_ba', 'nl -b a /root/a3123-f-blank_lf',
    nl_oracle(b'\n\nalpha\n\n', body='a'))
add('nl_rcconf', 'cat /etc/rc.conf | nl',
    nl_oracle(a2cat(CARD, '/etc/rc.conf')[1].replace(b'\x8d', b'\n')))
add('expand_tab', 'expand /root/a3123-f-tab', expand_oracle(tab_log))
add('expand_tab_cr', 'expand /root/a3123-f-tab_cr', expand_oracle(tab_log))
add('expand_t4', 'expand -t 4 /root/a3123-f-tab',
    expand_oracle(tab_log, (4,)))
add('expand_i_t8', 'expand -i -t 8 /root/a3123-f-tab',
    b'', 2, err_contains=b'usage:')
add('expand_tlist', 'expand -t 4,12 /root/a3123-f-tab',
    expand_oracle(tab_log, (4, 12)))
add('expand_pipe_tab', 'cat /root/a3123-f-tab | expand',
    expand_oracle(tab_log))
add('expand_empty', 'expand /root/a3123-f-empty', b'')
add('expand_long600', 'expand /root/a3123-f-long600', expand_oracle(long600))
add('expand_stdin', 'expand < /root/a3123-f-tab', expand_oracle(tab_log))
add('expand_multifile', 'expand /root/a3123-f-lf /root/a3123-f-cr',
    expand_oracle(lf_log) + expand_oracle(lf_log))
add('unexpand_tab', 'unexpand /root/a3123-f-tab', unexpand_oracle(tab_log))
add('unexpand_a', 'unexpand -a /root/a3123-f-tab',
    unexpand_oracle(tab_log, aflag=True))
add('unexpand_t4', 'unexpand -t 4 /root/a3123-f-tab',
    unexpand_oracle(tab_log, (4,), aflag=True))
add('unexpand_pipe_tab', 'cat /root/a3123-f-tab | unexpand',
    unexpand_oracle(tab_log))
add('unexpand_empty', 'unexpand /root/a3123-f-empty', b'')
add('unexpand_long600', 'unexpand /root/a3123-f-long600',
    unexpand_oracle(long600))
add('unexpand_stdin', 'unexpand < /root/a3123-f-tab',
    unexpand_oracle(tab_log))
add('unexpand_multifile', 'unexpand /root/a3123-f-lf /root/a3123-f-cr',
    unexpand_oracle(lf_log) + unexpand_oracle(lf_log))
add('roundtrip', 'expand /root/a3123-f-tab | unexpand',
    unexpand_oracle(expand_oracle(tab_log).replace(b'\x8d', b'\n')))
add('nl_err_missing', 'nl %s' % NOFILE, b'', 1,
    err_contains=b'cannot open')
add('expand_err_missing', 'expand %s' % NOFILE, b'', 1,
    err_contains=b'cannot open')
add('unexpand_err_missing', 'unexpand %s' % NOFILE, b'', 1,
    err_contains=b'cannot open')
add('expand_err_t0', 'expand -t 0 /root/a3123-f-lf', b'', 2,
    err_want=b'usage: expand [-t tablist] [file ...]\n')
add('nl_err_usage', 'nl -z', b'', 2, err_contains=b'usage:')
add('expand_err_usage', 'expand -z', b'', 2, err_contains=b'usage:')
add('unexpand_err_usage', 'unexpand -z', b'', 2, err_contains=b'usage:')

for enc in ('lf', 'cr'):
    p = '/root/a3123-f-stress_' + enc
    add('stress_nl_file_' + enc, 'nl %s' % p, nl_oracle(stress_log),
        stress=True)
    add('stress_nl_pipe_' + enc, 'cat %s | nl' % p, nl_oracle(stress_log),
        stress=True)
    add('stress_expand_file_' + enc, 'expand %s' % p,
        expand_oracle(stress_log), stress=True)
    add('stress_unexpand_pipe_' + enc, 'cat %s | unexpand' % p,
        unexpand_oracle(stress_log), stress=True)

check(len(normal_tests) >= 60 and len(stress_tests) == 8,
      'planned %d normal + %d stress tests' % (len(normal_tests),
                                              len(stress_tests)))



def run_boot(tag, tests, fixture_names, final_marker):
    """Stage one fresh-card corpus, run one sim boot, verify every test."""
    bdir = WORK / tag
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)

    # Chunk guest lines under the 3000 B msh slurp cap.
    parts = []
    cur = []
    cur_len = len('L=/root/a3123.log\ntrue >> $L\n')
    for rec in tests:
        name, cmd = rec[0], rec[1]
        err_want, err_contains = rec[4], rec[5]
        if err_want is not None or err_contains is not None:
            err_redir = '2> /root/e_%s' % name
        else:
            err_redir = '2>> %s' % SHARED_ERR
        line = ('%s > /root/o_%s %s; echo R:%s=$? >>$L'
                % (cmd, name, err_redir, name))
        if len(line) > 1000:
            sys.exit('guest test line too long for %s: %d B'
                     % (name, len(line)))
        if cur and cur_len + len(line) + 1 > 2900:
            parts.append(cur)
            cur = []
            cur_len = len('L=/root/a3123.log\ntrue >> $L\n')
        cur.append(line)
        cur_len += len(line) + 1
    if cur:
        parts.append(cur)
    scripts = []
    for i, lines in enumerate(parts, 1):
        body = 'L=%s\n%s\n%s\n' % (
            L, 'true > $L' if i == 1 else 'true >> $L',
            '\n'.join(lines))
        if len(body.encode('ascii')) > 2900:
            sys.exit('guest script too long: %d B'
                     % len(body.encode('ascii')))
        scripts.append(body)
    driver = ''.join('msh /root/a3123-%d.msh\n' % i
                     for i in range(1, len(scripts) + 1))
    check(all(len(s.encode('ascii')) <= 2900 for s in scripts) and
          len(driver.encode('ascii')) <= 2900,
          '%s: %d msh scripts <=2900 B and %d B driver'
          % (tag, len(scripts), len(driver.encode('ascii'))))

    staged = []
    for fname in fixture_names:
        raw = fixtures[fname][0]
        p = bdir / ('a3123-f-' + fname)
        p.write_bytes(raw)
        staged.append((p, '/root/a3123-f-' + fname, '0644', raw))
    for i, body in enumerate(scripts, 1):
        p = bdir / ('a3123-%d.msh' % i)
        p.write_text(body, encoding='ascii')
        staged.append((p, '/root/a3123-%d.msh' % i, '0755',
                       body.encode('ascii')))
    dp = bdir / 'a3123-driver.msh'
    dp.write_text(driver, encoding='ascii')
    staged.append((dp, '/root/a3123-driver.msh', '0755',
                   driver.encode('ascii')))
    for host, guest, mode, want in staged:
        prc, perr = a2put(card, host, guest, mode)
        check(prc == 0, '%s: staged %s' % (tag, guest), perr)
        crc_c, got = a2cat(card, guest)
        check(crc_c == 0 and got == want,
              '%s: staged %s reads back byte-identical' % (tag, guest))

    boot = bdir / 'card.boot'
    with open(card, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    saved = bdir / 'card-after.hdv'
    typed = 'msh /root/a3123-driver.msh; echo A""3123DONE\\r'
    check(len(typed) <= 240, '%s: typed console command is %d chars'
          % (tag, len(typed)))
    args = [SIM, str(boot), SPROM, str(card),
            '--mockingboard', '--settle', '12000000', '--max',
            '2000000000', '--save', str(saved), '--on', 'a2e0$', typed,
            '--until', 'A3123DONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=1500)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, '%s: sim boot completed within 1500 s' % tag)
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0, '%s: sim boot exited 0 (rc=%d)' % (tag, sim_rc))
    check('A3123DONE' in sim_out,
          '%s: console reached the A3123DONE stop marker' % tag)

    log_rc, log_raw = a2cat(saved, L)
    log = guest_norm(log_raw) if log_rc == 0 else b''
    check(log_rc == 0, '%s: guest log readable' % tag)
    rcs = {}
    duplicate = False
    for line in log.decode('ascii', 'replace').splitlines():
        if line.startswith('R:') and '=' in line:
            name, val = line[2:].split('=', 1)
            name = name.strip()
            if name in rcs:
                duplicate = True
            rcs[name] = (int(val.strip()) if val.strip().isdigit()
                         else val)
    check(not duplicate, '%s: guest exit-code markers unique' % tag)
    names = set(rec[0] for rec in tests)
    missing = sorted(names - set(rcs))
    extra = sorted(set(rcs) - names)
    check(not missing and not extra,
          '%s: all %d exit-code markers present' % (tag, len(names)),
          'missing=%r extra=%r' % (missing, extra))
    check(final_marker in rcs, '%s: final marker %s present'
          % (tag, final_marker))

    shared_erc, shared_raw = a2cat(saved, SHARED_ERR)
    check(shared_erc == 0 and guest_norm(shared_raw) == b'',
          '%s: shared normal-stderr file is empty' % tag,
          repr((guest_norm(shared_raw) if shared_erc == 0 else None) or
               b'')[:160])

    for rec in tests:
        name, cmd, want, want_rc, err_want, err_contains = rec
        check(rcs.get(name) == want_rc, '%s exit code %d'
              % (name, want_rc), rcs.get(name))
        orc, oraw = a2cat(saved, '/root/o_' + name)
        got = oraw if orc == 0 else None
        check(orc == 0 and got == want,
              '%s stdout exact (%d B)' % (name, len(want)),
              'rc=%d got=%r want=%r'
              % (orc, (got[:120] if got is not None else None),
                 want[:120]))
        if err_want is not None or err_contains is not None:
            erc, eraw = a2cat(saved, '/root/e_' + name)
            egot = guest_norm(eraw) if erc == 0 else None
            if err_contains is not None:
                ok = (erc == 0 and egot is not None and
                      err_contains in egot)
            else:
                ok = erc == 0 and egot == err_want
            check(ok, '%s stderr %s' % (
                name, 'contains marker' if err_contains is not None
                else 'exact'),
                repr((egot if egot is not None else b'')[:160]))

    return rcs



normal_fixtures = [n for n in fixtures if not n.startswith('stress_')]
stress_fixtures = ['stress_lf', 'stress_cr']
normal_rcs = run_boot('normal', normal_tests, normal_fixtures,
                      'unexpand_err_usage')
stress_rcs = run_boot('stress', stress_tests, stress_fixtures,
                      'stress_unexpand_pipe_cr')

if fails:
    print('check-a2-3123-workstation-nl-expand-sim: FAIL %d/%d' % (fails, checks))
else:
    print('check-a2-3123-workstation-nl-expand-sim: PASS %d/%d' % (checks, checks))
print('check-a2-3123-workstation-nl-expand-sim: %d checks, %d failed'
      % (checks, fails))
sys.exit(1 if fails else 0)
