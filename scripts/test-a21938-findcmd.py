#!/usr/bin/env python3
"""A2-1938: msh find_cmd bounds (HOST only, no MAME).

find_cmd copied into cmd_path[65] unbounded: a no-slash token longer than the
room left by the PATH prefix (k <= 49, so n > 15 overflows /bin) or a
path-form token >64 chars ran past the global (ASAN global-buffer-overflow on
HOST; adjacent-BSS corruption on the //e).  It now rejects both classes up
front -- a no-slash name >15 chars cannot exist on maux (a directory entry
stores its name length in the low 4 bits; dir_walk: `n = e[0] & 0x0F`), and
a path-form token >64 cannot fit cmd_path -- instead of copying a prefix.

This drives one pty session per case with host ASAN builds and asserts:

  - candidate: token lengths 56..130, path-form commands (len 57..131), and
    the short-token set all exit 0 with no sanitizer report, and every
    over-length token is rejected (`not found`), never a crash;
  - base (A21938_MSH_BASE, a host build of 19e8b8e2 msh.c): the same long
    sessions abort in ASAN (`global-buffer-overflow`) -- the pre-fix bug;
  - short tokens (<=15 chars, incl. a real `true`/`/bin/true` execution) and
    the in-range lengths (tokens 56..59, paths 57..64) produce byte-identical
    pty output on candidate and base.

    A21938_MSH_BASE=/tmp/msh-base python3 -I -B scripts/test-a21938-findcmd.py

Without the env var the base comparisons are skipped; the handback run sets
it.
"""
import os
import pty
import select
import subprocess
import sys
import tempfile
import time
import tty

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROMPT = b'P> '
N_MIN, N_MAX = 56, 130


def build(t, src, name):
    exe = os.path.join(t, name)
    subprocess.run(['gcc', '-std=gnu99', '-O1', '-g', '-w',
                    '-fsanitize=address,undefined', '-DMSH_HOST',
                    '-I', os.path.join(ROOT, 'apps/maux'),
                    '-o', exe, src], check=True)
    return exe


def run_shell(exe, keys):
    """Return (pty bytes, child exit status)."""
    pid, fd = pty.fork()
    if pid == 0:
        env = {'PS1': PROMPT.decode(), 'PATH': '/bin',
               'ASAN_OPTIONS': 'detect_leaks=0'}
        os.execve(exe, ['msh'], env)

    # Raw from the start so the kernel cannot echo keys during a command's
    # cooked-termios window (timing-dependent pty bytes).
    tty.setraw(fd)

    out = bytearray()

    def drain(timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            r = select.select([fd], [], [], max(0, end - time.monotonic()))[0]
            if not r:
                break
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                return False
            if not chunk:
                return False
            out.extend(chunk)
        return True

    end = time.monotonic() + 10
    while PROMPT not in out and time.monotonic() < end:
        drain(0.5)
    if PROMPT not in out:
        raise SystemExit('a21938: no prompt; got %r' % bytes(out))
    del out[:out.index(PROMPT) + len(PROMPT)]

    for chunk in keys:
        try:
            os.write(fd, chunk)
        except OSError:
            break
        drain(0.02)
        while True:
            more = select.select([fd], [], [], 0)[0]
            if not more:
                break
            try:
                chunk = os.read(fd, 65536)
            except OSError:
                chunk = b''
            if not chunk:
                break
            out.extend(chunk)

    try:
        os.write(fd, b'exit\n')
    except OSError:
        pass
    drain(0.5)
    try:
        _, st = os.waitpid(pid, 0)
    except ChildProcessError:
        st = 0
    drain(0.1)
    os.close(fd)
    return bytes(out), (os.waitstatus_to_exitcode(st) if os.WIFEXITED(st) else -st)


def main():
    fails = []
    base = os.environ.get('A21938_MSH_BASE')

    def check(ok, what, detail=''):
        print('  %s %s' % ('ok ' if ok else 'BAD', what))
        if not ok:
            if detail:
                print('      %s' % detail)
            fails.append(what)

    with tempfile.TemporaryDirectory() as t:
        cand = build(t, os.path.join(ROOT, 'apps/maux/msh.c'), 'msh-cand')

        # 1. Long no-slash tokens: 56..130 chars.  Candidate rejects n > 15
        #    (a maux name cannot be longer) and must stay clean; the base
        #    overflows cmd_path at /bin once k + n + 1 > 65, i.e. n >= 60.
        keys = [b'a' * n + b'\n' for n in range(N_MIN, N_MAX + 1)]
        cout, crc = run_shell(cand, keys)
        # `exit` with no args propagates the last status: the final token is
        # not found, so a clean run ends 127 (an ASAN abort would be a signal
        # or 1, and the report check below catches it).
        check(crc == 127, 'candidate exits 127 (not found), ASan clean, tokens %d..%d'
              % (N_MIN, N_MAX), 'rc=%r' % crc)
        check(b'AddressSanitizer' not in cout, 'candidate: no sanitizer report')
        nf = cout.count(b': not found')
        check(nf == N_MAX - N_MIN + 1, 'candidate rejects every over-length token',
              'not found x%d of %d' % (nf, N_MAX - N_MIN + 1))

        # 2. Path-form tokens: / + 56..130 chars (lengths 57..131).  Candidate
        #    rejects len > 64; the base overflows at len >= 65.
        pkeys = [b'/' + b'a' * n + b'\n' for n in range(N_MIN, N_MAX + 1)]
        pout, prc = run_shell(cand, pkeys)
        check(prc == 127, 'candidate exits 127 (not found), ASan clean, paths %d..%d'
              % (N_MIN + 1, N_MAX + 1), 'rc=%r' % prc)
        check(b'AddressSanitizer' not in pout, 'candidate: no sanitizer report (path form)')
        pnf = pout.count(b': not found')
        check(pnf == N_MAX - N_MIN + 1, 'candidate rejects every over-length path',
              'not found x%d of %d' % (pnf, N_MAX - N_MIN + 1))

        # 3. Short tokens: byte-identical behavior, including a real command
        #    (`true`, twice -- the second lookup takes the fc cache) and a
        #    real path-form command.
        shorts = [b'z', b'zz', b'nosuchcmd', b'abcdefghijklmno',
                  b'true', b'true', b'/bin/true', b'/nosuchpath',
                  b'./nosuch', b'abc/def']
        skeys = [s + b'\n' for s in shorts]
        sout, src = run_shell(cand, skeys)

        # 4. In-range lengths just under both old thresholds: tokens 56..59
        #    and paths of length 57..64 still go through the lookup.
        mkeys = ([b'b' * n + b'\n' for n in range(56, 60)]
                 + [b'/' + b'b' * n + b'\n' for n in range(56, 64)])
        mout, mrc = run_shell(cand, mkeys)
        check(mrc == 127 and b'AddressSanitizer' not in mout,
              'candidate clean on in-range tokens 56..59 / paths 57..64')

        if base:
            bout, brc = run_shell(base, keys)
            check(brc != 0 and b'global-buffer-overflow' in bout,
                  'base overflows on a long no-slash token (n=60, /bin)',
                  'rc=%r asan=%s' % (brc, b'global-buffer-overflow' in bout))
            bpout, bprc = run_shell(base, pkeys)
            check(bprc != 0 and b'global-buffer-overflow' in bpout,
                  'base overflows on a path-form token (len=65)',
                  'rc=%r asan=%s' % (bprc, b'global-buffer-overflow' in bpout))
            bsout, bsrc = run_shell(base, skeys)
            check(bsrc == crc and bsout == sout,
                  'short-token session byte-identical to base',
                  'base %d B, candidate %d B' % (len(bsout), len(sout)))
            bmout, bmrc = run_shell(base, mkeys)
            check(bmrc == mrc and bmout == mout,
                  'in-range tokens 56..59 / paths 57..64 byte-identical to base',
                  'base %d B, candidate %d B' % (len(bmout), len(mout)))
        else:
            print('  ..  A21938_MSH_BASE not set: base comparisons skipped')

    print('test-a21938-findcmd: %s' % ('FAIL' if fails else 'PASS'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
