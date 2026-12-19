#!/usr/bin/env python3
"""check-go-buildvcs.py -- A2-1522: nested go build/test must disable VCS stamping.

A worktree inside ~/wozix carries git metadata while
its parent carries hg metadata, so every `go build` / `go test` run there needs
-buildvcs=false: either in argv, in the call's env (`GOFLAGS=-buildvcs=false`,
which cmd.Env or subprocess env= carries) or exported for the child.  Without
it the toolchain stops with "multiple VCS detected" (A2-1448/A2-1460/A2-1466/
A2-1505).  This guard scans the Python call sites under scripts/ and every Go
exec.Command site in the repo (all *.go outside build/, third_party/,
.git/, node_modules/ -- non-test sources outside cmd/ included, A2-1529)
whose subcommand is go build or go test, and reports every site that has
neither form in its neighbourhood.

A line can opt out with the exact marker `# noqa: buildvcs` (line-scoped, so
it cannot silently disable a whole file; the marker is searched in the site's
line window, not in unrelated far-away lines).

usage: check-go-buildvcs.py [--self-test] [--list]
exit: 0 PASS (or a clean self-test), 1 on an offender/diagnostic
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NOQA = 'noqa: buildvcs'
SKIP_DIRS = {'build', 'third_party', '.git', 'node_modules', '__pycache__'}
WIN = 6          # lines above/below a site that may carry the flag/GOFLAGS

PY_LIST = re.compile(r"""["']go["']\s*,\s*["'](?:build|test)["']""")
PY_STR = re.compile(r"""["']go (?:build|test)\b""")
PY_CALL = re.compile(r"subprocess|Popen\(|os\.system\(|check_call\(|check_output\(|\.run\(|exec\(")
GO_SITE = re.compile(r"""exec\.Command\(\s*["'`]go["'`]\s*,\s*"(?:build|test)\"""")
HAS_FLAG = re.compile(r'-buildvcs=false')


def _line_no(text, off):
    return text.count('\n', 0, off) + 1


def _line_text(text, off):
    i = _line_no(text, off) - 1
    return text.splitlines()[i]


def _window(text, off):
    lines = text.splitlines()
    i = _line_no(text, off) - 1
    return '\n'.join(lines[max(0, i - WIN):i + WIN + 1])


def _compliant(text, off):
    w = _window(text, off)
    return bool(HAS_FLAG.search(w)) or NOQA in w


def sites_in_python(text):
    """[(line, kind)] for go build/test call sites without the flag."""
    out = []
    for m in PY_LIST.finditer(text):
        if not _compliant(text, m.start()):
            out.append((_line_no(text, m.start()), 'list'))
    for m in PY_STR.finditer(text):
        if not PY_CALL.search(_line_text(text, m.start())):
            continue                      # prose/diagnostic string, not a call
        if not _compliant(text, m.start()):
            out.append((_line_no(text, m.start()), 'string'))
    return sorted(out)


def sites_in_go(text):
    """[(line, kind)] for exec.Command("go", build|test) sites without the flag."""
    out = []
    for m in GO_SITE.finditer(text):
        if not _compliant(text, m.start()):
            out.append((_line_no(text, m.start()), 'exec.Command'))
    return sorted(out)


def _files(base, pattern):
    if not base.exists():
        return []
    return sorted(p for p in base.rglob(pattern)
                  if not any(part in SKIP_DIRS for part in p.parts))


def python_files():
    return _files(ROOT / 'scripts', '*.py')


def go_files():
    # A2-1529: every Go source, not just cmd/ + *_test.go -- a go build
    # exec.Command site in an internal/ helper or a non-test file must
    # be caught before it breaks a multi-VCS worktree.
    return _files(ROOT, '*.go')


def selftest():
    fails = []

    def case(name, got, want):
        ok = got == want
        print('  %s %s' % ('ok  ' if ok else 'FAIL', name))
        if not ok:
            fails.append(name)
            print('       got  %r\n       want %r' % (got, want))

    case('python list with the flag is clean',
         sites_in_python('subprocess.run(["go", "build", "-buildvcs=false", "-o", "x"])'), [])
    case('python list without the flag is flagged',
         sites_in_python('subprocess.run(["go", "build", "-o", "x"])'), [(1, 'list')])
    case('python list with GOFLAGS env is clean',
         sites_in_python('env = dict(os.environ, GOFLAGS="-buildvcs=false")\n'
                         'subprocess.run(["go", "build", "-o", "x"], env=env)'), [])
    case('python go test without the flag is flagged',
         sites_in_python('subprocess.run(["go", "test", "./..."])'), [(1, 'list')])
    case('a diagnostic string is not a call site',
         sites_in_python('raise SkipTest("go build a2minix failed: %s" % err)'), [])
    case('a plain prose string is not a call site',
         sites_in_python('print("go build a2minix failed: see the log")'), [])
    case('python shell-string with GOFLAGS is a clean call site',
         sites_in_python('subprocess.run("GOFLAGS=-buildvcs=false go build -o x .", shell=True)'), [])
    case('python shell-string without the flag is flagged',
         sites_in_python('subprocess.run("go build -o x .", shell=True)'), [(1, 'string')])
    case('python noqa marker escapes the line',
         sites_in_python('subprocess.run(["go", "build", "-o", "x"])  # noqa: buildvcs'), [])
    case('go exec.Command with the flag is clean',
         sites_in_go('exec.Command("go", "build", "-buildvcs=false", "-o", bin, ".")'), [])
    case('go exec.Command without the flag is flagged',
         sites_in_go('exec.Command("go", "build", "-o", bin, ".")'), [(1, 'exec.Command')])
    case('go cmd.Env GOFLAGS is clean',
         sites_in_go('cmd := exec.Command("go", "build", "-o", bin, ".")\n'
                     'cmd.Env = append(os.Environ(), "GOFLAGS=-buildvcs=false")'), [])
    case('go go test without the flag is flagged',
         sites_in_go('exec.Command("go", "test", "./...")'), [(1, 'exec.Command')])
    case('go noqa marker escapes the site',
         sites_in_go('// noqa: buildvcs\nexec.Command("go", "build", "-o", bin, ".")'), [])

    if fails:
        print('check-go-buildvcs: self-test FAIL (%d case(s): %s)' % (len(fails), ', '.join(fails)))
        return 1
    print('check-go-buildvcs: self-test PASS')
    return 0


def live(list_only=False):
    bad = 0
    n_py = 0
    for path in python_files():
        n_py += 1
        for line, kind in sites_in_python(path.read_text(errors='replace')):
            bad += 1
            print('check-go-buildvcs: FAIL %s:%d: Python %s site without '
                  '-buildvcs=false (or GOFLAGS / #noqa: buildvcs)'
                  % (path.relative_to(ROOT), line, kind))
    n_go = 0
    for path in go_files():
        n_go += 1
        for line, kind in sites_in_go(path.read_text(errors='replace')):
            bad += 1
            print('check-go-buildvcs: FAIL %s:%d: %s site without '
                  '-buildvcs=false (or GOFLAGS / // noqa: buildvcs)'
                  % (path.relative_to(ROOT), line, kind))
    if bad:
        return 1
    if list_only:
        return 0
    print('check-go-buildvcs: PASS (scanned %d Python + %d Go files; every '
          'go build/test site disables VCS stamping)' % (n_py, n_go))
    return 0


def main():
    if '--self-test' in sys.argv:
        return selftest()
    return live('--list' in sys.argv)


if __name__ == '__main__':
    sys.exit(main())
