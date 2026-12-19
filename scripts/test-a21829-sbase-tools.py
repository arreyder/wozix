#!/usr/bin/env python3
"""A2-1829: host differential + maux text-decode tests for the sbase
`grep`/`sort` ports.

The patched sbase sources are compiled on the host (plain `cc` and
`-fsanitize=address,undefined`) and compared against GNU `grep`/`sort`
for the supported subset.  The fd>=3 decode cases are maux-specific: a
file whose lines end in CR (0x0D, as a maux `open()`ed file arrives) must
be treated as LF-terminated text, which GNU tools deliberately do not do.

  python3 -I -B scripts/test-a21829-sbase-tools.py
"""
import os
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
S = ROOT / 'build/ports/sbase/src'
OUT = pathlib.Path('/tmp/a21829-sbase-test')
COMMON = [
    'libutil/eprintf.c', 'libutil/fshut.c', 'libutil/ealloc.c',
    'libutil/getlines.c', 'libutil/linecmp.c', 'libutil/strlcpy.c',
    'libutil/strlcat.c', 'libutil/reallocarray.c', 'libutil/strsep.c',
    'libutil/strtonum.c', 'libutil/memmem.c', 'libutil/unescape.c',
    'libutf/rune.c', 'libutf/utf.c', 'libutf/runetype.c', 'libutf/fgetrune.c',
    'libutf/fputrune.c', 'libutf/utftorunestr.c',
]
GREP_EXTRA = ['libutil/strcasestr.c', 'libutil/eregcomp.c']

failures = 0
checks = 0


def build(tool, flags, tag):
    srcs = [S / f'{tool}.c'] + [S / f for f in COMMON]
    if tool == 'grep':
        srcs += [S / f for f in GREP_EXTRA]
    out = OUT / f'{tool}-{tag}'
    r = subprocess.run(['cc'] + flags + ['-I', str(S), '-o', str(out)]
                       + [str(p) for p in srcs],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f'{tool} {tag} build failed\n{r.stderr}')
    return out


def run(cmd, data, cwd):
    env = dict(os.environ, LC_ALL='C')
    p = subprocess.run(cmd, input=data, capture_output=True, cwd=cwd, env=env)
    return p.returncode, p.stdout


def check(what, got, want):
    global failures, checks
    checks += 1
    if got != want:
        failures += 1
        print(f'FAIL {what}: got {got!r} want {want!r}')


def crlf_fixture(d):
    # CR-terminated lines with the high bit set on one line (maux file fd).
    (d / 'crlf.txt').write_bytes(
        b'alpha\r\xe2eta\rgamma needle\r' + bytes([ord('d') | 0x80]) + b'elta\r')


def main():
    global failures, checks
    OUT.mkdir(parents=True, exist_ok=True)
    d = OUT / 'data'
    d.mkdir(exist_ok=True)
    (d / 'a.txt').write_text('alpha\nbeta needle\nGamma\nneedle x\n')
    (d / 'nums.txt').write_text('10\n2\n-3\n2.5\n0\n-0.5\n')
    (d / 'colon.txt').write_text('b:2\na:10\nc:1\n')
    crlf_fixture(d)
    # A2-1846: pattern files, including one with no trailing newline (the
    # fmemopen/getc-after-EOF trap the guest hit) and an ERE pattern set.
    (d / 'pats.txt').write_bytes(b'alpha\nneedle\n')
    (d / 'pats_noeol.txt').write_bytes(b'alpha\nneedle')
    (d / 'epats.txt').write_bytes(b'a.*a\nne+dle\n')
    lf = (d / 'a.txt').read_bytes()
    nums = (d / 'nums.txt').read_bytes()
    colon = (d / 'colon.txt').read_bytes()

    grep_cases = [
        (['-F', 'needle'], lf),
        (['-i', 'gamma'], lf),
        (['-n', 'needle'], lf),
        (['-c', 'needle'], lf),
        (['-v', 'needle'], lf),
        (['-x', 'alpha'], lf),
        (['-w', 'needle'], lf),
        (['-e', 'alpha', '-e', 'Gamma'], lf),
        (['needle', 'a.txt'], b''),
        (['-c', 'needle', 'a.txt'], b''),
        (['-F', 'zz'], lf),
        (['needle', 'missing.txt'], b''),
        (['-f', 'pats.txt', 'a.txt'], b''),
        (['-f', 'pats_noeol.txt', 'a.txt'], b''),
        (['-F', '-f', 'pats.txt', 'a.txt'], b''),
        (['-v', '-f', 'pats.txt', 'a.txt'], b''),
        (['-c', '-f', 'pats.txt', 'a.txt'], b''),
        (['-n', '-f', 'pats.txt', 'a.txt'], b''),
        (['-E', '-f', 'epats.txt', 'a.txt'], b''),
        (['-e', 'needle', '-e', 'zz', '-e', 'Gamma'], lf),
    ]
    sort_cases = [
        ([], lf),
        (['-r'], lf),
        (['-u'], lf),
        (['-n'], nums),
        (['-nr'], nums),
        (['-k2', '-t:'], colon),
        (['-k2n', '-t:'], colon),
        (['-f'], lf),
        (['-b'], lf),
        (['a.txt'], b''),
    ]

    for tag, flags in (('plain', ['-O2']),
                       ('asan', ['-O1', '-g', '-fsanitize=address,undefined',
                                 '-fno-sanitize-recover=all',
                                 '-D_FORTIFY_SOURCE=0'])):
        env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0')
        os.environ['ASAN_OPTIONS'] = 'detect_leaks=0'
        grep = build('grep', flags, tag)
        sort = build('sort', flags, tag)
        for args, data in grep_cases:
            ref = run(['grep'] + args, data, d)
            got = run([str(grep)] + args, data, d)
            check(f'[{tag}] grep {" ".join(args)}', got, ref)
        for args, data in sort_cases:
            ref = run(['sort'] + args, data, d)
            got = run([str(sort)] + args, data, d)
            check(f'[{tag}] sort {" ".join(args)}', got, ref)

        # maux fd>=3 decode: CR must be a line ending, high bit cleared.
        rc, out = run([str(grep), '-c', 'needle', 'crlf.txt'], b'', d)
        check(f'[{tag}] crlf grep -c', (rc, out), (0, b'1\n'))
        rc, out = run([str(grep), '-x', 'alpha', 'crlf.txt'], b'', d)
        check(f'[{tag}] crlf grep -x', (rc, out), (0, b'alpha\n'))
        rc, out = run([str(grep), '-x', 'delta', 'crlf.txt'], b'', d)
        check(f'[{tag}] crlf high-bit clear', (rc, out), (0, b'delta\n'))
        rc, out = run([str(grep), '-c', 'needle', 'crlf.txt'], b'', d)
        check(f'[{tag}] crlf rc', rc, 0)
        rc, out = run([str(sort), 'crlf.txt'], b'', d)
        check(f'[{tag}] crlf sort order', (rc, out),
              (0, b'alpha\nbeta\ndelta\ngamma needle\n'))
        os.environ.pop('ASAN_OPTIONS', None)
        del env

    print(f'{checks} checks, {failures} failures')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
