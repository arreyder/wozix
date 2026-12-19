#!/usr/bin/env python3
"""check-guest-fopen.py -- A2-1744: no guest tool may call the libc fopen().

The guest's libc fopen() allocates the FILE plus its buffer and fails when
the process heap is small -- the A2-1643 inetd lesson ("the fold left no
heap, fopen failed at boot"), and A2-1740 found `service` and `jq` dead on
the card while every host differential passed.  Guest tools read files
with raw open/read/write and normalize maux text (& 0x7F, CR -> LF).

This scan fails when apps/maux/ has an fopen( outside the allowlist:
  *_host_test.c                 host unit tests (glibc stdio)
  cfile.c cposix.c cstdio.c     the stdio conformance fixtures
  spflash_loopback_receiver.c   host-only test peer (documented)
  session.h                     the fopen sits in its #ifdef SESS_HOST block

  scripts/check-guest-fopen.py [--apps DIR]   scan (default: this tree)
  scripts/check-guest-fopen.py --self-test    synthetic trees, 0 scans
"""
import re
import sys
from pathlib import Path

ALLOWLIST = {
    'cfile.c': 'stdio conformance fixture',
    'cposix.c': 'stdio conformance fixture',
    'cstdio.c': 'stdio conformance fixture',
    'spflash_loopback_receiver.c': 'host-only test peer',
    'session.h': 'fopen is inside #ifdef SESS_HOST',
}
FOPEN = re.compile(r'\bfopen\s*\(')


def scan(apps):
    """[(path, line_no, line)] for every fopen( outside the allowlist."""
    out = []
    for p in sorted(Path(apps).glob('*.[ch]')):
        if p.name in ALLOWLIST or p.name.endswith('_host_test.c'):
            continue
        try:
            text = p.read_text(errors='replace')
        except OSError:
            continue
        for i, line in enumerate(text.split('\n'), 1):
            # comments that discuss fopen are not calls
            code = line.split('/*')[0]
            if FOPEN.search(code):
                out.append((p.name, i, line.strip()))
    return out


def self_test(tmp):
    """Synthetic trees: a bad file, the allowlisted files, a comment."""
    tmp = Path(tmp)
    (tmp / 'paired').mkdir(parents=True, exist_ok=True)
    (tmp / 'paired' / 'bad.c').write_text('int f(void){ return fopen("x","r") != 0; }\n')
    (tmp / 'paired' / 'ok_host_host_test.c').write_text('fopen("x","r");\n')
    (tmp / 'paired' / 'cstdio.c').write_text('fopen("/tmp/x","w");\n')
    (tmp / 'paired' / 'session.h').write_text('#ifdef SESS_HOST\nfopen("x","r");\n#endif\n')
    (tmp / 'paired' / 'comment.c').write_text('/* fopen() needs heap */\nint x;\n')
    (tmp / 'paired' / 'clean.c').write_text('int fd = open(path, O_RDONLY);\n')
    bad = scan(tmp / 'paired')
    if len(bad) != 1 or bad[0][0] != 'bad.c':
        print('check-guest-fopen --self-test: FAIL (scan found %r)' % (bad,))
        return 1
    (tmp / 'paired' / 'bad.c').unlink()
    if scan(tmp / 'paired'):
        print('check-guest-fopen --self-test: FAIL (clean tree flagged)')
        return 1
    print('check-guest-fopen --self-test: PASS '
          '(unaided call flagged, allowlist/comments/clean ignored)')
    return 0


def main(argv):
    root = Path(__file__).resolve().parent.parent
    apps = root / 'apps/maux'
    rest = list(argv)
    while rest:
        a = rest.pop(0)
        if a == '--self-test':
            import tempfile
            with tempfile.TemporaryDirectory() as td:
                return self_test(td)
        elif a == '--apps' and rest:
            apps = Path(rest.pop(0))
        else:
            print('usage: check-guest-fopen.py [--apps DIR] [--self-test]', file=sys.stderr)
            return 2
    bad = scan(apps)
    if bad:
        print('check-guest-fopen: FAIL (%d unguarded guest fopen call(s))' % len(bad))
        for name, line, text in bad:
            print('  %s:%d: %s' % (name, line, text))
        print('  fix: raw open/read/write + & 0x7F / CR->LF (A2-1740/A2-1744)')
        return 1
    print('check-guest-fopen: PASS (no unguarded guest fopen in %s)' % apps)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
