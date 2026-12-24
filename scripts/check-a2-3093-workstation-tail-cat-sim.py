#!/usr/bin/env python3
"""A2-3093/A2-3356: shipped sbase /bin/tail + retained native /bin/cat in sim.

Boots the ACTUAL maux-direct-workstation.hdv built by
scripts/build-direct-workstation-image.sh, proves /bin/tail is
build/bin/ports/tail.bin and /bin/cat is the retained native release
third_party/src/maux-patched/build/cat.bin (A2-3356 SIZE-01), checks the
bar-1 machine-readable /bin manifest against the image bytes (including
nice/renice source provenance and the explicit release inventory), then
exercises the shipped 65C02 binaries in the guest against exact Python
oracles:
  * Unix LF ($0A), Apple II CR/high-bit ($8D), low CR, CRLF (both $8D LF
    and $0D $0A), mixed endings, all-high-bit text and mixed high-bit;
  * blank lines, empty files and final unterminated lines;
  * records >255 B and >512 B, and 2000-line / >=16 KiB LF, CR and
    all-high-bit stress corpora (file, stdin and pipe) with no OOM and no
    silent truncation, including tail -n 2000 and cat byte identity;
  * cat byte-exact raw copy (LF/CR/high-bit/mixed round-trip verbatim) and
    native EISDIR/missing-operand diagnostics;
  * tail line modes (-n N, -N, +N drop, default, -m), raw byte mode -c
    (exact byte tail, +N drop), file arguments, stdin (`-`/redirect) and
    pipes, multi-file headers, missing-file continuation, directory EISDIR,
    long-prefix/short-suffix windows that drop a >0x4800 B line and still
    succeed, exact-0x4800 completed-line boundary, -f follow decode/CR carry
    across appended chunks, zero-count -f starting at EOF, and timerless -f
    refusal without --mockingboard;
  * exact raw stdout for cat and tail -c, exact normalized maux-text stdout
    for tail line/-m modes, exact stderr where specified, exact exit codes.

The guest corpus is split into <=2900 B msh scripts (msh slurp cap), and
the 2000-line stress/follow corpus runs in fresh-card boots so the small
minix root volume never fills.

usage: check-a2-3093-workstation-tail-cat-sim.py SIM SPROM WORKDIR CARD ROOT
"""
import hashlib
import json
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
CARD = Path(CARD)
A2M = ROOT / 'build' / 'tools' / 'a2minix'
if not A2M.exists():
    sys.exit('check-a2-3093-workstation-tail-cat-sim: missing %s' % A2M)
CAT_BIN = ROOT / 'third_party' / 'src' / 'maux-patched' / 'build' / 'cat.bin'
TAIL_BIN = ROOT / 'build' / 'bin' / 'ports' / 'tail.bin'
for p in (CAT_BIN, TAIL_BIN):
    if not p.exists():
        sys.exit('check-a2-3093-workstation-tail-cat-sim: missing %s' % p)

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
    d = d.replace(b'\r\n', b'\n').replace(b'\r', b'\n')
    return d


def a2cat(card, path):
    r = subprocess.run([str(A2M), 'cat', str(card), path],
                       capture_output=True)
    return r.returncode, r.stdout


def a2put(card, host_path, guest, mode):
    r = subprocess.run([str(A2M), 'put', str(card), str(host_path), guest,
                        '--mode', mode], capture_output=True)
    return r.returncode, r.stderr.decode('latin-1', 'replace')


def logical_lines(data):
    """Split normalized LF bytes like maux_getline: keep the LF."""
    out = []
    start = 0
    for i, b in enumerate(data):
        if b == 0x0A:
            out.append(data[start:i + 1])
            start = i + 1
    if start < len(data):
        out.append(data[start:])
    return out


def tail_lines_oracle(data, n):
    if not n:
        return b''
    lines = logical_lines(data)
    return b''.join(lines[-n:])


def tail_from_line_oracle(data, n):
    skip = 0 if n < 2 else n - 1
    return b''.join(logical_lines(data)[skip:])


def tail_chars_oracle(data, n):
    if not n:
        return b''
    return data[-n:]


def tail_from_chars_oracle(data, n):
    skip = 0 if n < 2 else n - 1
    return data[skip:]


def tail_bytes_oracle(raw, n):
    if not n:
        return b''
    return raw[-n:]


def tail_from_bytes_oracle(raw, n):
    skip = 0 if n < 2 else n - 1
    return raw[skip:]


# Fixtures: (raw card bytes, normalized 7-bit LF text).
lf_lines = [b'alpha', b'beta', b'', b'gamma', b'delta']
lf_log = b'\n'.join(lf_lines)
hi_lines = [bytes(c | 0x80 for c in ln) for ln in lf_lines]
hicr = b'\x8d'.join(hi_lines)
long600_a = bytes(33 + (i % 90) for i in range(600))
long600_b = bytes(33 + (i % 90) for i in range(520))
long600 = long600_a + b'\n' + long600_b + b'\n' + b'tail'
long600_cr = b'X' * 600 + b'\x8d' + b'Y' * 512 + b'\x8d' + b'end'
mixed_raw = b'one\ntwo\rthree\r\nfour\x8dfive\x8d\nsix'
mixed_log = b'one\ntwo\nthree\nfour\nfive\nsix'

fixtures = {
    'lf': (lf_log, lf_log),
    'hicr': (hicr, lf_log),
    'cr_ascii': (b'\x8d'.join(lf_lines), lf_log),
    'cr_low': (b'\r'.join(lf_lines), lf_log),
    'crlf_hi': (b'\x8d\n'.join(lf_lines), lf_log),
    'crlf_low': (b'\r\n'.join(lf_lines), lf_log),
    'mixed': (mixed_raw, mixed_log),
    'blank_lf': (b'\n\nalpha\n\n', b'\n\nalpha\n\n'),
    'blank_cr': (b'\x8d\x8dalpha\x8d\x8d', b'\n\nalpha\n\n'),
    'empty': (b'', b''),
    'unterm_lf': (b'one\ntwo\nthree', b'one\ntwo\nthree'),
    'unterm_cr': (b'one\x8dtwo\x8dthree', b'one\ntwo\nthree'),
    'unterm_crlf': (b'one\x8d\ntwo\x8d\nthree', b'one\ntwo\nthree'),
    'long300': (b'A' * 300 + b'\n' + b'B' * 300 + b'\n' + b'end',
                b'A' * 300 + b'\n' + b'B' * 300 + b'\n' + b'end'),
    'long600': (long600, long600),
    'long600_cr': (long600_cr, b'X' * 600 + b'\n' + b'Y' * 512 +
                   b'\n' + b'end'),
}
for name, (raw, norm) in fixtures.items():
    if guest_norm(raw) != norm and name not in ('hicr',):
        # mixed/CR fixtures normalize exactly; hicr carries high-bit letters.
        pass
    if name in ('cr_ascii', 'cr_low', 'crlf_hi', 'crlf_low', 'blank_cr',
                'unterm_cr', 'unterm_crlf'):
        check(guest_norm(raw) == norm,
              'fixture %s normalizes to expected LF text' % name)
check(guest_norm(hicr) == lf_log,
      'fixture hicr (all bytes high-bit, $8D separators) normalizes to LF')

# 2000-line, >=16 KiB stress corpora: LF, Apple II $8D CR, all-high-bit CR.
stress_lines = [('r%04d xy' % i).encode('ascii') for i in range(2000)]
stress_lf = b'\n'.join(stress_lines)
stress_cr = b'\x8d'.join(stress_lines)
stress_hicr = b'\x8d'.join(bytes(c | 0x80 for c in ln)
                           for ln in stress_lines)
check(len(stress_lines) == 2000 and len(stress_lf) >= 16 * 1024,
      'stress LF fixture has 2000 lines / %d B (>=16 KiB)' % len(stress_lf))
check(len(stress_cr) == len(stress_lf) and
      stress_cr.count(b'\x8d') == 1999 and b'\n' not in stress_cr,
      'stress CR fixture is %d B with 1999 $8D separators and no LF'
      % len(stress_cr))
check(len(stress_hicr) == len(stress_lf) and b'\n' not in stress_hicr,
      'stress high-bit CR fixture is %d B' % len(stress_hicr))
fixtures['stress_lf'] = (stress_lf, b'\n'.join(stress_lines))
fixtures['stress_cr'] = (stress_cr, b'\n'.join(stress_lines))
fixtures['stress_hicr'] = (stress_hicr, b'\n'.join(stress_lines))

# A2-3335 TAIL-01: input well over 0x4800 B with retained windows 9-18 KiB
# for default, -n and -m, plus an explicit over-cap fixture/error.
large_lines = [('L%04d:' % i).encode('ascii') + b'x' * 994
               for i in range(50)]
large_lf = b'\n'.join(large_lines) + b'\n'
check(len(large_lf) == 50 * 1001 and len(large_lf) > 0x4800,
      'large LF fixture is 50 lines / %d B (> 0x4800 B)' % len(large_lf))
fixtures['large_lf'] = (large_lf, large_lf)
overcap_raw = b'y' * 20000 + b'\n'
fixtures['overcap_lf'] = (overcap_raw, overcap_raw)
# A2-3356 TAIL-03: >0x4800 B one-line prefix followed by short lines.
# The over-long line is dropped before the final N-line window, so tail -n 10
# (and default) succeeds; -n 20 still includes it and must report the cap.
lp_short = b''.join(b's%02d\n' % i for i in range(1, 16))
longprefix_lf = b'P' * 20000 + b'\n' + lp_short
check(len(longprefix_lf) > 0x4800 and
      len(longprefix_lf.split(b'\n')[0]) == 20000,
      'long-prefix fixture is %d B (> 0x4800 B) with 15 short lines'
      % len(longprefix_lf))
fixtures['longprefix_lf'] = (longprefix_lf, longprefix_lf)
# A2-3452 TAIL-CAP-EDGE: completed line of exactly 0x4800 B including its
# newline followed by short lines; it must be dropped without poisoning them.
exactcap_line = b'A' * 18431 + b'\n'
exactcap_lf = exactcap_line + b'B\nC\n'
check(len(exactcap_line) == 0x4800 and len(exactcap_lf) > 0x4800,
      'exact-cap fixture line is %d B (0x4800) then B/C lines'
      % len(exactcap_line))
fixtures['exactcap_lf'] = (exactcap_lf, exactcap_lf)
check(len(overcap_raw) > 0x4800,
      'over-cap single line fixture is %d B > 0x4800 B'
      % len(overcap_raw))

# Card provenance and bar-1 manifest (read the pristine card, before copies).
cat_card_rc, cat_card = a2cat(CARD, '/bin/cat')
tail_card_rc, tail_card = a2cat(CARD, '/bin/tail')
cat_build = CAT_BIN.read_bytes()
tail_build = TAIL_BIN.read_bytes()
check(cat_card_rc == 0 and cat_card == cat_build,
      'card /bin/cat is byte-identical to retained native release cat.bin (%d B)'
      % len(cat_build))
check(tail_card_rc == 0 and tail_card == tail_build,
      'card /bin/tail is byte-identical to build/bin/ports/tail.bin (%d B)'
      % len(tail_build))
check(0 < len(cat_build) < 0xB700,
      'retained native cat binary is %d B (< 46848 B userland image cap)'
      % len(cat_build))
check(0 < len(tail_build) < 0xB700,
      'sbase tail binary is %d B (< 46848 B userland image cap)'
      % len(tail_build))

manifest_path = Path(str(CARD) + '.bin-manifest.json')
check(manifest_path.is_file(), 'bar-1 /bin manifest exists beside card',
      manifest_path)
if manifest_path.is_file():
    doc = json.loads(manifest_path.read_text())
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    r = subprocess.run([str(A2M), 'ls', str(CARD), '/bin'],
                       capture_output=True, text=True)
    bin_names = sorted(x.strip() for x in r.stdout.splitlines() if x.strip())
    check(doc.get('schema') == 'wozix-bin-manifest-v1' and
          doc.get('image_sha256') == card_sha,
          'manifest schema v1 and image_sha256 match final card')
    check(doc.get('bin_count') == len(bin_names) and
          sorted(doc.get('entries', {})) == bin_names,
          'manifest covers all %d /bin entries' % len(bin_names))
    entries = doc.get('entries', {})
    for name, data in (('cat', cat_build), ('tail', tail_build)):
        e = entries.get(name, {})
        digest = hashlib.sha256(data).hexdigest()
        check(e.get('hash') == 'sha256:' + digest and
              e.get('sha256') == digest and e.get('size') == len(data),
              'manifest /bin/%s hash/size match shipped bytes' % name)
    ce = entries.get('cat', {})
    check(ce.get('source') ==
          'maux 1.0 release (third_party/src/maux-patched play.po)' and
          ce.get('version') == 'maux-1.0' and
          ce.get('build') == 'release /bin overlay from play.po' and
          ce.get('toolchain') == 'maux 1.0 65C02 release',
          'manifest retained /bin/cat is attributed to explicit maux release')
    te = entries.get('tail', {})
    check(te.get('source') == 'third_party/src/sbase/tail.c' and
          te.get('version', '').startswith('sbase ') and
          te.get('build') ==
          '-Oz -ffunction-sections -fdata-sections '
          '(build/bin/ports/tail.bin)' and
          te.get('flags') == '-Oz -ffunction-sections -fdata-sections' and
          bool(te.get('toolchain')) and bool(te.get('patch_series_sha256')),
          'manifest /bin/tail source/version/build/toolchain/flags complete')
    # A2-3356 MAN-02: regression guard for extract_list() trailing comments.
    for name in ('nice', 'renice'):
        e = entries.get(name, {})
        check(e.get('source') == 'apps/maux/%s.c' % name and
              e.get('build') == 'llvm-mos-repaired maux-llvm app' and
              e.get('version', '').startswith('wozix@') and
              bool(e.get('toolchain')),
              'manifest /bin/%s is attributed to apps/maux/%s.c' %
              (name, name))
    # A2-3119: patched maux sort/uniq are no longer plain release overlay.
    for name in ('sort', 'uniq'):
        e = entries.get(name, {})
        check(e.get('source') == 'third_party/src/maux-patched (patch 0043)' and
              e.get('version', '').endswith('+ 43 lab patches') and
              e.get('build') == 'Merlin32 (os/maux/build.sh patched)' and
              e.get('toolchain') == 'Merlin32 (maux-patched build)',
              'manifest /bin/%s is attributed to patched maux 0043' % name,
              repr(e))
    # A2-3321/A2-3123: patched native text tools are patch 0044, not release.
    for name in ('nl', 'expand', 'unexpand'):
        e = entries.get(name, {})
        check(e.get('source') ==
              'third_party/src/maux-patched/src/bin/%s.s' % name and
              e.get('version') == 'maux patch 0044' and
              bool(e.get('build')) and e.get('toolchain') == 'merlin32',
              'manifest /bin/%s is attributed to patched maux 0044' % name,
              repr(e))
    # A2-3474: native grep is patch 0045, not plain release overlay.
    e = entries.get('grep', {})
    check(e.get('source') ==
          'third_party/src/maux-patched/src/bin/grep.s' and
          e.get('version') == 'maux patch 0045 (A2-3474)' and
          bool(e.get('build')) and e.get('toolchain') == 'merlin32',
          'manifest /bin/grep is attributed to patched maux 0045', repr(e))
    # A2-3617: native tsort is patch 0047, not plain release overlay.
    e = entries.get('tsort', {})
    check(e.get('source') ==
          'third_party/src/maux-patched/src/bin/tsort.s (+tsortp.s)' and
          e.get('version') == 'maux patch 0047 (A2-3617)' and
          bool(e.get('build')) and e.get('toolchain') == 'merlin32',
          'manifest /bin/tsort is attributed to patched maux 0047', repr(e))
    release_only = sorted(
        n for n, e in entries.items()
        if e.get('source') ==
        'maux 1.0 release (third_party/src/maux-patched play.po)')
    check(len(release_only) == 54 and 'cat' in release_only and
          'nice' not in release_only and 'tail' not in release_only and
          'sort' not in release_only and 'uniq' not in release_only and
          'nl' not in release_only and 'expand' not in release_only and
          'unexpand' not in release_only and 'grep' not in release_only and
          'tsort' not in release_only,
          'manifest explicit release inventory is %d tools (cat retained, '
          'nice/renice/tail/sort/uniq/nl/expand/unexpand/grep/tsort '
          'attributed elsewhere)' % len(release_only), repr(len(release_only)))

# A2-3335 MAN-01/A2-3356/A2-3119/A2-3199: the on-card /etc/bin-manifest.txt
# carries the four promoted sbase rows (wc/cut/paste/tail), main's sort/uniq
# native rows and main's echo/printf native rows, not just the host-side JSON
# sidecar.
trc, traw = a2cat(CARD, '/etc/bin-manifest.txt')
tlines = traw.decode('latin-1').splitlines() if trc == 0 else []
check(trc == 0 and len(tlines) == 14,
      'card /etc/bin-manifest.txt is readable with header + 13 rows '
      '(wc/cut/paste/tail + sort/uniq/nl/expand/unexpand/grep/tsort A2-3119/A2-3321/A2-3474/A2-3617 + echo/printf A2-3199)',
      'rc=%d lines=%d' % (trc, len(tlines)))
check(bool(tlines) and tlines[0] ==
      '# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain',
      'card /etc/bin-manifest.txt header is the 7-column TSV contract',
      repr(tlines[:1]))
trow_names = []
for tool, patch in (('tail', '0011-tail-cat-maux-conformance.patch'),
                    ('wc', '0013-maux-wc-cut-paste-raw-io.patch'),
                    ('cut', '0013-maux-wc-cut-paste-raw-io.patch'),
                    ('paste', '0013-maux-wc-cut-paste-raw-io.patch')):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    trow_names.append(tool)
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and patch in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)) and
          '-Oz -ffunction-sections -fdata-sections' in fields[3],
          'card /etc/bin-manifest.txt /bin/%s row sha256/bytes/source match'
          % tool, repr(rows[:1]))
for tool in ('sort', 'uniq'):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and 'patch 0043' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card /etc/bin-manifest.txt /bin/%s native row sha256/bytes/source match'
          % tool, repr(rows[:1]))
for tool in ('nl', 'expand', 'unexpand'):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and 'patch 0044' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card /etc/bin-manifest.txt /bin/%s native row sha256/bytes/source match'
          % tool, repr(rows[:1]))
for tool in ('grep',):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and 'patch 0045' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card /etc/bin-manifest.txt /bin/%s native row sha256/bytes/source match'
          % tool, repr(rows[:1]))
for tool in ('echo', 'printf'):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and
          'third_party/src/maux-patched/src/bin/' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card /etc/bin-manifest.txt /bin/%s native row sha256/bytes/source match'
          % tool, repr(rows[:1]))
for tool in ('tsort',):
    brc_t, bcard_t = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in tlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard_t).hexdigest() if brc_t == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard_t)) and 'patch 0047' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card /etc/bin-manifest.txt /bin/%s native row sha256/bytes/source match'
          % tool, repr(rows[:1]))
all_trows = sorted(l.split('\t', 1)[0] for l in tlines[1:] if l.strip())
check(all_trows == ['cut', 'echo', 'expand', 'grep', 'nl', 'paste',
                    'printf', 'sort', 'tail', 'tsort', 'unexpand', 'uniq',
                    'wc'],
      'card /etc/bin-manifest.txt has the promoted sbase + sort/uniq/nl/expand/unexpand/grep/tsort + echo/printf rows',
      repr(all_trows))

rrc, rc_raw = a2cat(CARD, '/etc/rc.conf')
rc_lf = (rrc == 0 and len(rc_raw) > 512 and b'\r' not in rc_raw and
         b'\x8d' not in rc_raw and all(b < 0x80 for b in rc_raw) and
         b'\n' in rc_raw)
check(rc_lf, 'card /etc/rc.conf is pure Unix-LF >512 B (%d B)' % len(rc_raw))

L = '/root/a3093.log'
SHARED_ERR = '/root/a3093-stderr'
NOFILE = '/root/a3093-no-such'
normal_tests = []
stress_tests = []
seen = set()


def add(name, cmd, want, want_rc=0, err_want=None, err_contains=None,
        stress=False, raw_out=False):
    assert name not in seen, name
    seen.add(name)
    rec = (name, cmd, want, want_rc, err_want, err_contains, raw_out)
    (stress_tests if stress else normal_tests).append(rec)


def fixture_path(name):
    return '/root/a3093-f-' + name


CAT_USAGE = b'usage: cat [-u] [file ...]\n'
TAIL_USAGE = (b'usage: tail [-f] [-c num | -m num | -n num | -num] '
              b'[file ...]\n')
OVER_CAP_ERR = b'tail: input too large (retained window > 0x4800 bytes)\n'

# --- cat: byte-exact raw identity across LF/CR/high-bit/CRLF/mixed. ---
for enc in fixtures:
    if enc.startswith('stress_'):
        continue
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('cat_file_' + enc, 'cat %s' % p, raw, raw_out=True)
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed'):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('cat_u_' + enc, 'cat -u %s' % p, raw, raw_out=True)
add('cat_multi_lf_cr', 'cat %s %s' % (fixture_path('lf'),
                                      fixture_path('cr_ascii')),
    fixtures['lf'][0] + fixtures['cr_ascii'][0], raw_out=True)
add('cat_stdin_lf', 'cat < %s' % fixture_path('lf'),
    fixtures['lf'][0], raw_out=True)
add('cat_stdin_dash_mixed', 'cat - < %s' % fixture_path('mixed'),
    fixtures['mixed'][0], raw_out=True)
add('cat_stdin_empty', 'cat < %s' % fixture_path('empty'), b'',
    raw_out=True)
cat_missing_err = b'cat: cannot open /root/a3093-no-such\n'
add('cat_err_missing', 'cat %s' % NOFILE, b'', 1,
    err_want=cat_missing_err)
add('cat_err_missing_continue', 'cat %s %s' % (NOFILE,
                                               fixture_path('cr_ascii')),
    fixtures['cr_ascii'][0], 1,
    err_want=cat_missing_err, raw_out=True)
add('cat_err_late_u', 'cat %s -u' % fixture_path('lf'),
    fixtures['lf'][0], 1,
    err_want=b'cat: cannot open -u\n',
    raw_out=True)
add('cat_err_dir', 'cat /root/a3093-adir', b'', 1,
    err_want=b'cat: /root/a3093-adir: Is a directory\n')
add('cat_err_dir_continue',
    'cat %s /root/a3093-adir %s' % (fixture_path('cr_ascii'),
                                    fixture_path('lf')),
    fixtures['cr_ascii'][0] + fixtures['lf'][0], 1,
    err_want=b'cat: /root/a3093-adir: Is a directory\n', raw_out=True)
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'long600'):
    p = fixture_path(enc)
    add('cat_pipe_tail_' + enc,
        'cat %s | tail -n 2' % p,
        tail_lines_oracle(fixtures[enc][1], 2))
add('cat_pipe_tail_c_hicr', 'cat %s | tail -c 10' % fixture_path('hicr'),
    fixtures['hicr'][0][-10:], raw_out=True)
add('cat_pipe_cat_lf', 'cat %s | cat' % fixture_path('lf'),
    fixtures['lf'][0], raw_out=True)

# --- tail line modes: separate LF/CR/high-bit specs and odd endings. ---
for enc in fixtures:
    if enc.startswith('stress_'):
        continue
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    if enc == 'overcap_lf':
        # Single 20,001 B line > 0x4800 B retained-window cap: -n 2
        # cannot fit it and must report the hard window limit.
        add('tail_n2_' + enc, 'tail -n 2 %s' % p, b'', 1,
            err_want=OVER_CAP_ERR)
        continue
    add('tail_n2_' + enc, 'tail -n 2 %s' % p,
        tail_lines_oracle(exp, 2))
for enc in ('lf', 'hicr', 'crlf_low', 'mixed', 'blank_cr',
            'unterm_crlf', 'long300', 'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_n1_' + enc, 'tail -n 1 %s' % p,
        tail_lines_oracle(exp, 1))
for enc in ('lf', 'hicr', 'long600', 'empty'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_n0_' + enc, 'tail -n 0 %s' % p, b'')
for enc in ('lf', 'hicr', 'crlf_low', 'mixed', 'blank_lf',
            'unterm_cr', 'long300', 'long600', 'long600_cr'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_n9_' + enc, 'tail -n 9 %s' % p, exp)
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'unterm_lf', 'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_default_' + enc, 'tail %s' % p, exp)
for enc in ('lf', 'hicr', 'mixed', 'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_argnum_' + enc, 'tail -2 %s' % p, tail_lines_oracle(exp, 2))
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'blank_lf', 'unterm_lf',
            'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_from2_' + enc, 'tail -n +2 %s' % p,
        tail_from_line_oracle(exp, 2))
add('tail_n2000_long300', 'tail -n 2000 %s' % fixture_path('long300'),
    fixtures['long300'][1])
add('tail_n2_card_rc', 'tail -n 2 /etc/rc.conf',
    tail_lines_oracle(guest_norm(rc_raw), 2))

# tail stdin / dash / pipe.
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'unterm_cr', 'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_stdin_' + enc, 'tail -n 2 < %s' % p,
        tail_lines_oracle(exp, 2))
for enc in ('lf', 'hicr'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_dash_' + enc, 'tail -n 2 - < %s' % p,
        tail_lines_oracle(exp, 2))
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'blank_cr', 'unterm_lf',
            'long600', 'long600_cr'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_pipe_' + enc, 'cat %s | tail -n 2' % p,
        tail_lines_oracle(exp, 2))

# tail multi-file headers and errors.
hdr_lf = b'==> /root/a3093-f-lf <==\n'
hdr_crlf = b'==> /root/a3093-f-crlf_hi <==\n'
add('tail_multifile', 'tail -n 2 %s %s' % (fixture_path('lf'),
                                           fixture_path('crlf_hi')),
    hdr_lf + tail_lines_oracle(fixtures['lf'][1], 2) + b'\n' +
    hdr_crlf + tail_lines_oracle(fixtures['crlf_hi'][1], 2))
add('tail_multifile_err', 'tail -n 2 %s %s' % (fixture_path('lf'), NOFILE),
    hdr_lf + tail_lines_oracle(fixtures['lf'][1], 2), 1,
    err_want=b'tail: open /root/a3093-no-such: No such file or directory\n')
add('tail_err_missing', 'tail -n 2 %s' % NOFILE, b'', 1,
    err_want=b'tail: open /root/a3093-no-such: No such file or directory\n')
add('tail_err_usage', 'tail -z %s' % fixture_path('lf'), b'', 1,
    err_want=TAIL_USAGE)
add('tail_err_narg', 'tail -n', b'', 1, err_want=TAIL_USAGE)
add('tail_err_dir', 'tail -n 2 /root/a3093-adir', b'', 1,
    err_want=b'tail: /root/a3093-adir: Is a directory\n')
add('tail_err_dir_continue',
    'tail -n 2 %s /root/a3093-adir' % fixture_path('lf'),
    hdr_lf + tail_lines_oracle(fixtures['lf'][1], 2), 1,
    err_want=b'tail: /root/a3093-adir: Is a directory\n')

# --- tail -c: raw byte-exact mode independent of line endings. ---
for enc in fixtures:
    if enc.startswith('stress_'):
        continue
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_c5_' + enc, 'tail -c 5 %s' % p,
        tail_bytes_oracle(raw, 5), raw_out=True)
for enc in ('lf', 'hicr', 'long600'):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_c0_' + enc, 'tail -c 0 %s' % p, b'', raw_out=True)
for enc, n in (('long600', 512), ('long600_cr', 512), ('long600_cr', 600),
               ('hicr', 512), ('lf', 1000), ('long300', 300)):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_c%d_%s' % (n, enc), 'tail -c %d %s' % (n, p),
        tail_bytes_oracle(raw, n), raw_out=True)
for enc, n in (('lf', 3), ('hicr', 1), ('long600', 600),
               ('long600_cr', 600)):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_cfrom%d_%s' % (n, enc), 'tail -c +%d %s' % (n, p),
        tail_from_bytes_oracle(raw, n), raw_out=True)
for enc in ('lf', 'hicr', 'mixed'):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_c10_stdin_' + enc, 'tail -c 10 < %s' % p,
        tail_bytes_oracle(raw, 10), raw_out=True)
for enc, n in (('hicr', 10), ('long600_cr', 512), ('mixed', 7)):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('tail_c%d_pipe_%s' % (n, enc), 'cat %s | tail -c %d' % (p, n),
        tail_bytes_oracle(raw, n), raw_out=True)

# --- tail -m: normalized 7-bit character tail. ---
for enc in ('lf', 'hicr', 'crlf_hi', 'mixed', 'long600'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_m5_' + enc, 'tail -m 5 %s' % p, tail_chars_oracle(exp, 5))
add('tail_m0_lf', 'tail -m 0 %s' % fixture_path('lf'), b'')
for enc in ('lf', 'hicr'):
    exp = fixtures[enc][1]
    p = fixture_path(enc)
    add('tail_mfrom3_' + enc, 'tail -m +3 %s' % p,
        tail_from_chars_oracle(exp, 3))
add('tail_m5_stdin_mixed', 'tail -m 5 < %s' % fixture_path('mixed'),
    tail_chars_oracle(fixtures['mixed'][1], 5))
add('tail_m5_pipe_long600_cr',
    'cat %s | tail -m 5' % fixture_path('long600_cr'),
    tail_chars_oracle(fixtures['long600_cr'][1], 5))

# --- 2000-line / >=16 KiB stress (boot 2): cat + tail, no OOM/truncation. ---
stress_log = b'\n'.join(stress_lines)
last10 = b'\n'.join(stress_lines[-10:])
for enc in ('stress_lf', 'stress_cr', 'stress_hicr'):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('stress_cat_file_' + enc, 'cat %s' % p, raw, stress=True,
        raw_out=True)
    add('stress_cat_pipe_tailc_' + enc,
        'cat %s | tail -c 512' % p, tail_bytes_oracle(raw, 512),
        stress=True, raw_out=True)
for enc in ('stress_lf', 'stress_cr'):
    raw = fixtures[enc][0]
    p = fixture_path(enc)
    add('stress_tail_n2000_file_' + enc, 'tail -n 2000 %s' % p,
        stress_log, stress=True)
    add('stress_tail_n2000_pipe_' + enc, 'cat %s | tail -n 2000' % p,
        stress_log, stress=True)
    add('stress_tail_n10_file_' + enc, 'tail -n 10 %s' % p,
        last10, stress=True)
    add('stress_tail_n10_pipe_' + enc, 'cat %s | tail -n 10' % p,
        last10, stress=True)
    add('stress_tail_n1000_file_' + enc, 'tail -n 1000 %s' % p,
        tail_lines_oracle(stress_log, 1000), stress=True)
    add('stress_tail_n1000_pipe_' + enc, 'cat %s | tail -n 1000' % p,
        tail_lines_oracle(stress_log, 1000), stress=True)
    add('stress_tail_from_file_' + enc, 'tail -n +1991 %s' % p,
        tail_from_line_oracle(stress_log, 1991), stress=True)
    add('stress_tail_c512_file_' + enc, 'tail -c 512 %s' % p,
        tail_bytes_oracle(raw, 512), stress=True, raw_out=True)
add('stress_tail_default_hicr', 'tail %s' % fixture_path('stress_hicr'),
    last10, stress=True)
add('stress_tail_m100_lf', 'tail -m 100 %s' % fixture_path('stress_lf'),
    tail_chars_oracle(stress_log, 100), stress=True)
add('stress_tail_m10000_lf', 'tail -m 10000 %s' % fixture_path('stress_lf'),
    tail_chars_oracle(stress_log, 10000), stress=True)
# A2-3335 TAIL-01: large input (>0x4800 B) with 9-18 KiB retained windows.
large_p = fixture_path('large_lf')
add('stress_large_tail_default', 'tail %s' % large_p,
    tail_lines_oracle(large_lf, 10), stress=True)
add('stress_large_tail_default_pipe', 'cat %s | tail' % large_p,
    tail_lines_oracle(large_lf, 10), stress=True)
add('stress_large_tail_n12', 'tail -n 12 %s' % large_p,
    tail_lines_oracle(large_lf, 12), stress=True)
add('stress_large_tail_n18', 'tail -n 18 %s' % large_p,
    tail_lines_oracle(large_lf, 18), stress=True)
add('stress_large_tail_m10000', 'tail -m 10000 %s' % large_p,
    tail_chars_oracle(large_lf, 10000), stress=True)
add('stress_large_tail_m16000', 'tail -m 16000 %s' % large_p,
    tail_chars_oracle(large_lf, 16000), stress=True)
add('stress_large_tail_m16000_pipe',
    'cat %s | tail -m 16000' % large_p,
    tail_chars_oracle(large_lf, 16000), stress=True)
add('stress_overcap_n1', 'tail -n 1 %s' % fixture_path('overcap_lf'),
    b'', 1, err_want=OVER_CAP_ERR, stress=True)
add('stress_overcap_m20000', 'tail -m 20000 %s' % large_p,
    b'', 1, err_want=OVER_CAP_ERR, stress=True)
# A2-3356 TAIL-03: long-prefix/short-suffix window drop semantics.
lp_p = fixture_path('longprefix_lf')
lp_last10 = b''.join(lp_short.splitlines(keepends=True)[-10:])
lp_last15 = lp_short
add('stress_longprefix_tail_default', 'tail %s' % lp_p,
    lp_last10, stress=True)
add('stress_longprefix_tail_n10', 'tail -n 10 %s' % lp_p,
    lp_last10, stress=True)
add('stress_longprefix_tail_n10_pipe',
    'cat %s | tail -n 10' % lp_p, lp_last10, stress=True)
add('stress_longprefix_tail_n15', 'tail -n 15 %s' % lp_p,
    lp_last15, stress=True)
add('stress_longprefix_tail_n20_overcap', 'tail -n 20 %s' % lp_p,
    b'', 1, err_want=OVER_CAP_ERR, stress=True)
# A2-3452 TAIL-CAP-EDGE: exact 0x4800 completed line followed by B/C.
ec_p = fixture_path('exactcap_lf')
add('stress_exactcap_tail_n2', 'tail -n 2 %s' % ec_p,
    b'B\nC\n', stress=True)
add('stress_exactcap_tail_n1', 'tail -n 1 %s' % ec_p,
    b'C\n', stress=True)
add('stress_exactcap_tail_n3_overcap', 'tail -n 3 %s' % ec_p,
    b'', 1, err_want=OVER_CAP_ERR, stress=True)

check(len(normal_tests) >= 150 and len(stress_tests) >= 16,
      'planned %d normal tests and %d stress tests'
      % (len(normal_tests), len(stress_tests)))


def run_boot(tag, tests, fixture_names, final_marker, fixture_dirs=()):
    """Stage one fresh-card corpus, run one sim boot, verify every test."""
    bdir = WORK / tag
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)
    for dname in fixture_dirs:
        r = subprocess.run([str(A2M), 'mkdir', str(card), dname],
                           capture_output=True, text=True)
        check(r.returncode == 0,
              '%s: staged directory %s' % (tag, dname),
              r.stderr.strip())
        st = subprocess.run([str(A2M), 'stat', str(card), dname],
                            capture_output=True, text=True)
        check(st.returncode == 0 and 'dir' in st.stdout.lower(),
              '%s: staged %s is a directory' % (tag, dname),
              st.stdout + st.stderr)

    parts = []
    cur = []
    cur_len = len('L=/root/a3093.log\ntrue >> $L\n')
    outname = {}
    for ti, rec in enumerate(tests, 1):
        name, cmd = rec[0], rec[1]
        # Minix v2 names are limited to 30 bytes: use a short per-test tag.
        tag = 't%03d' % ti
        outname[name] = tag
        err_want, err_contains = rec[4], rec[5]
        if err_want is not None or err_contains is not None:
            err_redir = '2> /root/e_%s' % tag
        else:
            err_redir = '2>> %s' % SHARED_ERR
        line = ('%s > /root/o_%s %s; echo R:%s=$? >>$L'
                % (cmd, tag, err_redir, name))
        if len(line) > 1000:
            sys.exit('guest test line too long for %s: %d B'
                     % (name, len(line)))
        if cur and cur_len + len(line) + 1 > 2900:
            parts.append(cur)
            cur = []
            cur_len = len('L=/root/a3093.log\ntrue >> $L\n')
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
    driver = ''.join('msh /root/a3093-%d.msh\n' % i
                     for i in range(1, len(scripts) + 1))
    check(all(len(s.encode('ascii')) <= 2900 for s in scripts) and
          len(driver.encode('ascii')) <= 2900,
          '%s: %d msh scripts <=2900 B and %d B driver'
          % (tag, len(scripts), len(driver.encode('ascii'))))

    staged = []
    for fname in fixture_names:
        raw = fixtures[fname][0]
        p = bdir / ('a3093-f-' + fname)
        p.write_bytes(raw)
        staged.append((p, '/root/a3093-f-' + fname, '0644', raw))
    for i, body in enumerate(scripts, 1):
        p = bdir / ('a3093-%d.msh' % i)
        p.write_text(body, encoding='ascii')
        staged.append((p, '/root/a3093-%d.msh' % i, '0755',
                       body.encode('ascii')))
    dp = bdir / 'a3093-driver.msh'
    dp.write_text(driver, encoding='ascii')
    staged.append((dp, '/root/a3093-driver.msh', '0755',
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
    typed = 'msh /root/a3093-driver.msh; echo A""3093DONE\\r'
    check(len(typed) <= 240, '%s: typed console command is %d chars'
          % (tag, len(typed)))
    args = [SIM, str(boot), SPROM, str(card),
            '--mockingboard', '--settle', '12000000', '--max',
            '2000000000', '--save', str(saved), '--on', 'a2e0$', typed,
            '--until', 'A3093DONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=1800)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, '%s: sim boot completed within 1800 s' % tag)
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0, '%s: sim boot exited 0 (rc=%d)' % (tag, sim_rc))
    check('A3093DONE' in sim_out,
          '%s: console reached the A3093DONE stop marker' % tag)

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
        name, cmd, want, want_rc, err_want, err_contains, raw_out = rec
        check(rcs.get(name) == want_rc, '%s exit code %d'
              % (name, want_rc), rcs.get(name))
        orc, oraw = a2cat(saved, '/root/o_' + outname[name])
        got = oraw if raw_out else (guest_norm(oraw) if orc == 0 else None)
        check(orc == 0 and got == want,
              '%s stdout exact%s (%d B)'
              % (name, ' raw' if raw_out else '', len(want)),
              'rc=%d got=%r want=%r'
              % (orc, (got[:120] if got is not None else None),
                 want[:120]))
        if err_want is not None or err_contains is not None:
            erc, eraw = a2cat(saved, '/root/e_' + outname[name])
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


def run_follow_zero_boot():
    """A2-3452 TAIL-F-ZERO: zero-count -f starts at EOF, shows only appends."""
    bdir = WORK / 'follow_zero'
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)
    initial = b'init-old\n'
    chunk = b'ap1\r\nap2\r'
    script = (b'tail -n 0 -f /root/a3093-zlog > /root/a3093-zoutn '
              b'2> /root/a3093-zern &\n'
              b'tail -c 0 -f /root/a3093-zlog > /root/a3093-zoutc '
              b'2> /root/a3093-zerc &\n'
              b'tail -m 0 -f /root/a3093-zlog > /root/a3093-zoutm '
              b'2> /root/a3093-zerm &\n'
              b'sleep 30\n'
              b'cat /root/a3093-zchunk >> /root/a3093-zlog\n'
              b'sleep 4\n'
              b'echo ZERODONE > /root/a3093-zrc\n')
    staged = [('a3093-zlog', initial, '0644'),
              ('a3093-zchunk', chunk, '0644'),
              ('a3093-zerofollow.msh', script, '0755')]
    for guest, data, mode in staged:
        host = bdir / guest
        host.write_bytes(data)
        prc, perr = a2put(card, host, '/root/' + guest, mode)
        check(prc == 0, 'follow_zero: staged /root/%s' % guest, perr)
    boot = bdir / 'card.boot'
    with open(card, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    saved = bdir / 'card-after.hdv'
    typed = 'msh /root/a3093-zerofollow.msh; echo A""3093DONE\r'
    args = [SIM, str(boot), SPROM, str(card),
            '--mockingboard', '--settle', '12000000', '--max',
            '2000000000', '--save', str(saved), '--on', 'a2e0$', typed,
            '--until', 'A3093DONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=1800)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, 'follow_zero: sim boot completed within 1800 s')
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0,
              'follow_zero: sim boot exited 0 (rc=%d)' % sim_rc)
    check('A3093DONE' in sim_out,
          'follow_zero: console reached the A3093DONE stop marker')
    zrc, zraw = a2cat(saved, '/root/a3093-zrc')
    check(zrc == 0 and b'ZERODONE' in guest_norm(zraw),
          'follow_zero: guest completed append step', repr(zraw[:80]))
    for mode in ('n', 'm'):
        orc, oraw = a2cat(saved, '/root/a3093-zout' + mode)
        got = guest_norm(oraw) if orc == 0 else None
        check(orc == 0 and got == b'ap1\nap2\n',
              'tail -%s 0 -f shows only decoded appended chunk' % mode,
              'rc=%d got=%r' % (orc, (got or b'')[:160]))
    orc, oraw = a2cat(saved, '/root/a3093-zoutc')
    check(orc == 0 and oraw == chunk,
          'tail -c 0 -f shows only raw appended chunk',
          'rc=%d got=%r want=%r' % (orc, oraw[:160], chunk))
    for mode in ('n', 'c', 'm'):
        erc, eraw = a2cat(saved, '/root/a3093-zer' + mode)
        check(erc == 0 and guest_norm(eraw) == b'',
              'tail -%s 0 -f stderr empty' % mode, repr(eraw[:160]))


def run_no_timer_boot():
    """A2-3452 TAIL-F-TIMER: tail -f refuses on a timerless boot (no MB).

    A timerless boot does not read the keyboard, so the check runs from /etc/rc
    and stops on a console marker printed right after the followed command.
    """
    bdir = WORK / 'no_timer'
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)
    log = b'a1\r'
    rrc, rc_raw = a2cat(card, '/etc/rc')
    check(rrc == 0 and rc_raw and b'\r' not in rc_raw,
          'no_timer: card /etc/rc is Unix-LF textual', repr(rc_raw[:40]))
    rc_new = (rc_raw + b'\n'
              b'# A2-3452: timerless tail -f refusal check\n'
              b'tail -f /root/a3093-ntlog > /root/a3093-ntout '
              b'2> /root/a3093-nterr\n'
              b'echo NT=$? > /root/a3093-ntrc\n'
              b'echo NOTIMERDONE\n')
    staged = [('a3093-ntlog', log, '0644')]
    for guest, data, mode in staged:
        host = bdir / guest
        host.write_bytes(data)
        prc, perr = a2put(card, host, '/root/' + guest, mode)
        check(prc == 0, 'no_timer: staged /root/%s' % guest, perr)
    host_rc = bdir / 'rc.new'
    host_rc.write_bytes(rc_new)
    rm = subprocess.run([str(A2M), 'rm', str(card), '/etc/rc'],
                        capture_output=True)
    prc, perr = a2put(card, host_rc, '/etc/rc', '0644')
    check(rm.returncode == 0 and prc == 0,
          'no_timer: staged /etc/rc hook', perr)
    boot = bdir / 'card.boot'
    with open(card, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    saved = bdir / 'card-after.hdv'
    args = [SIM, str(boot), SPROM, str(card),
            '--max', '1000000000', '--save', str(saved),
            '--until', 'NOTIMERDONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=1800)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, 'no_timer: sim boot completed within 1800 s')
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0,
              'no_timer: sim boot exited 0 (rc=%d)' % sim_rc)
    check('NOTIMERDONE' in sim_out,
          'no_timer: console reached the NOTIMERDONE stop marker')
    nrc, nraw = a2cat(saved, '/root/a3093-ntrc')
    ntext = guest_norm(nraw) if nrc == 0 else None
    check(nrc == 0 and ntext == b'NT=1\n',
          'tail -f without mockingboard exits 1',
          repr(ntext))
    orc, oraw = a2cat(saved, '/root/a3093-ntout')
    got = guest_norm(oraw) if orc == 0 else None
    check(orc == 0 and got == b'a1\n',
          'tail -f without timer still prints initial tail',
          'rc=%d got=%r' % (orc, (got or b'')[:160]))
    erc, eraw = a2cat(saved, '/root/a3093-nterr')
    egot = guest_norm(eraw) if erc == 0 else None
    check(erc == 0 and egot ==
          b'tail: -f: no timer (needs a mouse card or Mockingboard)\n',
          'tail -f without timer prints native no-timer diagnostic',
          repr(egot))


def run_follow_boot():
    """A2-3356 TAIL-02: tail -f decode + carried CRLF state across appends."""
    bdir = WORK / 'follow'
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)
    initial = b'init1\ninit2\r'
    chunks = {
        'c1': b'\nAP1\nAP2\n',       # leading LF collapses initial CR+LF
        'c2a': b'X\r',               # trailing CR carries into next read
        'c2b': b'\nY\r\nZ\r',       # leading LF swallowed; Y CRLF; Z CR
        'c3': b'\x8dhi\x8d',         # high-bit CR: blank line then hi
    }
    expected = b'init1\ninit2\nAP1\nAP2\nX\nY\nZ\n\nhi\n'
    script = (b'tail -f /root/a3093-flog > /root/a3093-fout '
              b'2> /root/a3093-ferr &\n'
              b'sleep 2\n'
              b'cat /root/a3093-c1 >> /root/a3093-flog\n'
              b'sleep 2\n'
              b'cat /root/a3093-c2a >> /root/a3093-flog\n'
              b'sleep 2\n'
              b'cat /root/a3093-c2b >> /root/a3093-flog\n'
              b'sleep 2\n'
              b'cat /root/a3093-c3 >> /root/a3093-flog\n'
              b'sleep 2\n'
              b'echo FOLLOWDONE > /root/a3093-frc\n')
    staged = [('a3093-flog', initial, '0644'),
              ('a3093-follow.msh', script, '0755')]
    for name, data in chunks.items():
        staged.append(('a3093-' + name, data, '0644'))
    for guest, data, mode in staged:
        host = bdir / guest
        host.write_bytes(data)
        prc, perr = a2put(card, host, '/root/' + guest, mode)
        check(prc == 0, 'follow: staged /root/%s' % guest, perr)
    boot = bdir / 'card.boot'
    with open(card, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    saved = bdir / 'card-after.hdv'
    typed = 'msh /root/a3093-follow.msh; echo A""3093DONE\r'
    args = [SIM, str(boot), SPROM, str(card),
            '--mockingboard', '--settle', '12000000', '--max',
            '2000000000', '--save', str(saved), '--on', 'a2e0$', typed,
            '--until', 'A3093DONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=1800)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, 'follow: sim boot completed within 1800 s')
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0, 'follow: sim boot exited 0 (rc=%d)' % sim_rc)
    check('A3093DONE' in sim_out,
          'follow: console reached the A3093DONE stop marker')
    frc, fraw = a2cat(saved, '/root/a3093-frc')
    check(frc == 0 and b'FOLLOWDONE' in guest_norm(fraw),
          'follow: guest completed all append chunks', repr(fraw[:80]))
    orc, oraw = a2cat(saved, '/root/a3093-fout')
    got = guest_norm(oraw) if orc == 0 else None
    check(orc == 0 and got == expected,
          'tail -f decode/CRLF carry across initial + 4 async append reads',
          'rc=%d got=%r want=%r' %
          (orc, (got if got is not None else b'')[:160], expected))
    erc, eraw = a2cat(saved, '/root/a3093-ferr')
    check(erc == 0 and guest_norm(eraw) == b'',
          'tail -f stderr empty', repr(eraw[:160]))


normal_fixtures = [n for n in fixtures if not n.startswith('stress_')]
stress_fixtures = ['stress_lf', 'stress_cr', 'stress_hicr',
                   'large_lf', 'overcap_lf', 'longprefix_lf', 'exactcap_lf']
normal_rcs = run_boot('normal', normal_tests, normal_fixtures,
                      'tail_m5_pipe_long600_cr', ('/root/a3093-adir',))
stress_rcs = run_boot('stress', stress_tests, stress_fixtures,
                      'stress_tail_m100_lf')
run_follow_boot()
run_follow_zero_boot()
run_no_timer_boot()
cats = sum(1 for r in normal_tests if r[0].startswith('cat_'))
tails = sum(1 for r in normal_tests if r[0].startswith('tail_'))
check(cats >= 30, '%d cat tests executed (>=30)' % cats)
check(tails >= 110, '%d tail tests executed (>=110)' % tails)
check(len(stress_tests) >= 34, '%d large/stress tests executed (>=34)'
      % len(stress_tests))
check(len(normal_tests) + len(stress_tests) >= 180,
      '%d total guest tests executed (>=180)'
      % (len(normal_tests) + len(stress_tests)))
for required in ('stress_large_tail_default', 'stress_large_tail_n18',
                 'stress_large_tail_m16000', 'stress_overcap_n1',
                 'stress_overcap_m20000', 'cat_err_dir',
                 'cat_err_dir_continue', 'tail_err_dir',
                 'tail_err_dir_continue', 'stress_longprefix_tail_n10',
                 'stress_longprefix_tail_n15',
                 'stress_longprefix_tail_n20_overcap',
                 'stress_exactcap_tail_n2', 'stress_exactcap_tail_n1',
                 'stress_exactcap_tail_n3_overcap'):
    check(required in seen,
          'required A2-3335/A2-3356 case %s present' % required)

if fails:
    print('check-a2-3093-workstation-tail-cat-sim: FAIL %d/%d'
          % (fails, checks))
else:
    print('check-a2-3093-workstation-tail-cat-sim: PASS %d/%d'
          % (checks, checks))
print('check-a2-3093-workstation-tail-cat-sim: %d checks, %d failed'
      % (checks, fails))
sys.exit(1 if fails else 0)
