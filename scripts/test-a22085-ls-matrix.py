#!/usr/bin/env python3
"""A2-2085 HOST option-matrix differential for ls/lsx.

Builds the base lsx (apps/maux/lsx.c + lsx_core.h at BASE, e7816eeb -- the
A2-2085 base) and the head lsx for the host, plus an lstat-counting head
and base, then:

  * runs every option combination below against every operand set below
    (with a fixed pipe stdout, TERM unset, NO_COLOR unset, COLUMNS=80, and
    four TZ settings) and requires head == base byte-for-byte on stdout,
    stderr and the exit code for all non-long modes; -l/-al/-n/-an long
    output is compared field-for-field, and the head's A2-4194 12-char date
    is checked against base's full YYYY-MM-DD HH:MM (exact date/TZ parity);
    when -n is present without -l (-n, -an), the old base is invoked with
    -l added because POSIX ls -n implies -l;
  * checks a handful of absolute expectations (no regressions hidden by a
    shared bug): -1 order is bytewise, missing operands exit 1 with the
    'cannot access' diagnostic, -d lists a directory itself, symlinks are
    listed not followed, and -n equals -ln;
  * proves the A2-2085 operand fix: head stats a directory operand once
    (base twice), and a plain listing still stats nothing per entry.

Run twice; both runs must print the same check count with zero failures.
"""
import itertools
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BASE = os.environ.get("A22085_BASE", "e7816eeb")
OUT = os.path.join(ROOT, "build", "a22085-matrix")
FIX = os.path.join(OUT, "fx")
CC = os.environ.get("CC", "cc")
CFLAGS = ["-std=c99", "-Wall", "-Wextra", "-Werror",
          "-D_POSIX_C_SOURCE=200809L", "-D_DEFAULT_SOURCE"]

checks = 0
failures = []


def check(ok, what, detail=""):
    global checks
    checks += 1
    if not ok:
        failures.append(what)
        print(f"  FAIL {what}" + (f": {detail}" if detail else ""))


def run(cmd, env=None, cwd=None):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          stdin=subprocess.DEVNULL, env=env, cwd=cwd, timeout=60)


COUNT_C = r'''
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
int lsx_test_lstat_count;
int lsx_test_lstat(const char *path, struct stat *st)
{
    lsx_test_lstat_count++;
    return lstat(path, st);
}
__attribute__((destructor)) static void lsx_test_report(void)
{
    fprintf(stderr, "LSTAT_COUNT=%d\n", lsx_test_lstat_count);
}
'''


def build(tag, srcdir, extra=()):
    cmd = [CC] + CFLAGS + ["-iquote", srcdir, "-I", os.path.join(ROOT, "apps", "maux"),
                           "-iquote", os.path.join(ROOT, "sdk", "maux", "include")]
    cmd += list(extra) + [os.path.join(srcdir, "lsx.c"),
                          os.path.join(ROOT, "sdk", "maux", "common", "tz.c"),
                          "-o", os.path.join(OUT, tag)]
    r = run(cmd)
    if r.returncode:
        sys.exit(f"{tag}: build failed\n" + r.stderr.decode("utf-8", "replace"))
    return os.path.join(OUT, tag)


def git_show(rev, path):
    r = run(["git", "-C", ROOT, "show", f"{rev}:{path}"])
    if r.returncode:
        sys.exit(f"git show {rev}:{path} failed")
    return r.stdout


def mkfix():
    shutil.rmtree(FIX, ignore_errors=True)
    os.makedirs(FIX)
    d = os.path.join(FIX, "d")
    os.makedirs(os.path.join(d, "sub", "deeper"))
    os.makedirs(os.path.join(d, "zdir"))
    os.makedirs(os.path.join(d, ".hdir"))
    files = {"alpha": 0o644, "Beta": 0o644, "exec.sh": 0o755, ".dot": 0o600,
             "suid": 0o4755, "sticky": 0o1644, "sub/s1": 0o644,
             "sub/deeper/d1": 0o644, "zdir/z1": 0o640, "a b": 0o644}
    for n, mode in files.items():
        p = os.path.join(d, n)
        with open(p, "w") as f:
            f.write(n * 3)
        os.chmod(p, mode)
    os.symlink("alpha", os.path.join(d, "lnk"))
    os.symlink("sub", os.path.join(d, "dlnk"))
    os.symlink("nowhere", os.path.join(d, "dangle"))
    os.chmod(os.path.join(d, "zdir"), 0o2755)
    # fixed mtimes: two minutes, one undated-looking epoch second, one far
    stamps = [1765000000, 1765000030, 1765123456, 1700000000, 60]
    names = sorted(os.listdir(d))
    for i, n in enumerate(names):
        t = stamps[i % len(stamps)]
        os.utime(os.path.join(d, n), (t, t), follow_symlinks=False)
    e = os.path.join(FIX, "empty")
    os.makedirs(e)
    return d


def env_for(tz):
    env = {"PATH": "/usr/bin:/bin", "COLUMNS": "80", "LC_ALL": "C"}
    if tz is not None:
        env["TZ"] = tz
    return env


OPTS = ["", "-a", "-l", "-al", "-an", "-ai", "-1", "-C", "-d", "-R", "-li",
        "-laR", "-ln", "-i", "-1a", "-Ca", "-ld", "-dR", "-lC", "-Cl", "-1C",
        "-C1", "-la", "-lai", "-aRi", "-lR", "-n", "-ldn",
        "--color=never", "--color=always", "--color=auto", "-l --color=always",
        "-C --color=always", "-R --color=always", "-- -l"]


def operand_sets(d):
    return [
        [],                                   # cwd listing
        [d],
        [os.path.join(d, "sub")],
        [os.path.join(d, "alpha")],
        [os.path.join(d, "lnk")],
        [os.path.join(d, "dlnk")],
        [os.path.join(d, "dangle")],
        [os.path.join(d, "missing")],
        [os.path.join(d, "alpha"), os.path.join(d, "missing"), d,
         os.path.join(d, "exec.sh"), os.path.join(d, "zdir")],
        [os.path.join(FIX, "empty")],
        [d, os.path.join(d, "sub")],
        [FIX],                                # a root-like dir of dirs
    ]


LONG_LINE_RE = re.compile(
    r'^(?:(\d+|\?)\s+)?([-dlbcps][rwxsStT-]{9})\s+(\d+)\s+(\S+)\s+(\S+)\s+(\d+)\s+'
    r'((?:[A-Z][a-z]{2} [ 0-9]\d (?:[0-9]{2}:[0-9]{2}| \d{4}))|'
    r'(?:\d{4}-\d{2}-\d{2} \d{2}:\d{2})|-{16}|-{12})\s+(.*)$')


def has_long(opt):
    for tok in opt.split():
        if tok == '--':
            break
        if tok.startswith('-') and not tok.startswith('--') and (
                'l' in tok[1:] or 'n' in tok[1:]):
            return True
    return False


MONTHS = ("Jan", "Feb", "Mar", "Apr", "May", "Jun",
          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")


def long_dates_match(base_date, head_date):
    """Check the A2-4194 date rewrite preserves the base's exact date/TZ
    value: base YYYY-MM-DD HH:MM must map to head Mon DD HH:MM (recent) or
    Mon DD  YYYY (old/future), with both zero dates as dashes."""
    if set(base_date.replace(' ', '')) == {'-'}:
        return set(head_date.replace(' ', '')) == {'-'}
    bm = re.fullmatch(r'(\d{4})-(\d{2})-(\d{2}) (\d{2}):(\d{2})',
                      base_date)
    if not bm:
        return False
    by, bmo, bd, bhh, bmm = bm.groups()
    bmon = MONTHS[int(bmo) - 1]
    hm = re.fullmatch(r'([A-Z][a-z]{2}) ([ 0-9]\d) (\d{2}):(\d{2})',
                      head_date)
    if hm:
        return (hm.group(1) == bmon and int(hm.group(2)) == int(bd) and
                hm.group(3) == bhh and hm.group(4) == bmm)
    hy = re.fullmatch(r'([A-Z][a-z]{2}) ([ 0-9]\d)  (\d{4})', head_date)
    if hy:
        return (hy.group(1) == bmon and int(hy.group(2)) == int(bd) and
                hy.group(3) == by)
    return False


def long_listing_matches(base_text, head_text):
    """Compare long listings field-for-field while verifying the full
    base date/TZ value against the new 12-char head rendering."""
    brows = base_text.splitlines()
    hrows = head_text.splitlines()
    if len(brows) != len(hrows):
        return False
    for bline, hline in zip(brows, hrows):
        bm = LONG_LINE_RE.match(bline)
        hm = LONG_LINE_RE.match(hline)
        if bm is None or hm is None:
            if bline != hline:
                return False
            continue
        bino, bmode, bnl, buser, bgrp, bsz, bdate, bname = bm.groups()
        hino, hmode, hnl, huser, hgrp, hsz, hdate, hname = hm.groups()
        if ((bino or '', bmode, bnl, buser, bgrp, bsz, bname) !=
                (hino or '', hmode, hnl, huser, hgrp, hsz, hname)):
            return False
        if not long_dates_match(bdate, hdate):
            return False
    return True


def base_opt_for(opt):
    """Old base predates POSIX -n implying -l; add -l when -n lacks it."""
    tokens = opt.split()
    has_n = any(t.startswith("-") and not t.startswith("--") and "n" in t[1:]
                for t in tokens)
    has_l = any(t.startswith("-") and not t.startswith("--") and "l" in t[1:]
                for t in tokens)
    if has_n and not has_l:
        for i, token in enumerate(tokens):
            if (token.startswith("-") and not token.startswith("--")
                    and "n" in token[1:]):
                tokens[i] = "-l" + token[1:]
                break
        else:
            raise AssertionError("no -n option token in %r" % (opt,))
    return " ".join(tokens)


def main():
    os.makedirs(OUT, exist_ok=True)
    bdir = os.path.join(OUT, "base-src")
    os.makedirs(bdir, exist_ok=True)
    for n in ("lsx.c", "lsx_core.h"):
        with open(os.path.join(bdir, n), "wb") as f:
            f.write(git_show(BASE, "apps/maux/" + n))
    hdir = os.path.join(ROOT, "apps", "maux")
    base = build("lsx-base", bdir)
    head = build("lsx-head", hdir)
    cdef = os.path.join(OUT, "count.c")
    with open(cdef, "w") as f:
        f.write(COUNT_C)
    cbase = build("lsx-base-count", bdir, ["-DLSX_LSTAT=lsx_test_lstat", cdef])
    chead = build("lsx-head-count", hdir, ["-DLSX_LSTAT=lsx_test_lstat", cdef])
    d = mkfix()

    print("== option x operand x TZ matrix (head vs base) ==")
    rows = 0
    for tz in (None, "UTC0", "CST6CDT", "+02:00"):
        env = env_for(tz)
        for opt, ops in itertools.product(OPTS, operand_sets(d)):
            argv = opt.split() + ops
            base_argv = base_opt_for(opt).split() + ops
            rb = run([base] + base_argv, env=env, cwd=d)
            rh = run([head] + argv, env=env, cwd=d)
            rows += 1
            what = f"TZ={tz} ls {' '.join(argv)}"
            check(rb.returncode == rh.returncode, what + ": rc",
                  f"{rb.returncode} vs {rh.returncode}")
            if has_long(opt):
                same_out = long_listing_matches(
                    rb.stdout.decode("latin-1"),
                    rh.stdout.decode("latin-1"))
            else:
                same_out = rb.stdout == rh.stdout
            check(same_out, what + ": stdout",
                  f"\nbase={rb.stdout[:300]!r}\nhead={rh.stdout[:300]!r}")
            check(rb.stderr == rh.stderr, what + ": stderr",
                  f"\nbase={rb.stderr[:300]!r}\nhead={rh.stderr[:300]!r}")
    print(f"  {rows} matrix rows x 3 (rc/stdout/stderr)")

    print("== absolute expectations ==")
    env = env_for(None)
    r = run([head, "-1"], env=env, cwd=d)
    names = r.stdout.decode().splitlines()
    check(names == sorted(n for n in os.listdir(d) if not n.startswith(".")),
          "-1 lists visible names in bytewise order", repr(names))
    r = run([head, os.path.join(d, "missing")], env=env)
    check(r.returncode == 1 and b"cannot access '" in r.stderr,
          "missing operand: rc 1 + cannot access")
    r = run([head, "-d", d], env=env)
    check(r.stdout == (d + "\n").encode(), "-d lists the directory itself")
    r = run([head, "-l", os.path.join(d, "dlnk")], env=env)
    check(r.stdout.startswith(b"l") and b"-> sub" in r.stdout,
          "symlink operand is listed, not followed (-> target)")
    r = run([head, "-la", os.path.join(FIX, "empty")], env=env)
    check(r.returncode == 0 and len(r.stdout.splitlines()) == 2,
          "-la of an empty dir prints . and .. only")
    r = run([head, "-ld", d], env=env)
    check(r.stdout.startswith(b"d"), "-ld prints a directory long line")
    r_n = run([head, "-n"], env=env, cwd=d)
    r_ln = run([head, "-ln"], env=env, cwd=d)
    check(r_n.returncode == r_ln.returncode and
          r_n.stdout == r_ln.stdout and r_n.stderr == r_ln.stderr,
          "-n equals -ln (ls -n == ls -ln)",
          f"n={r_n.returncode}/{r_n.stdout[:120]!r} "
          f"ln={r_ln.returncode}/{r_ln.stdout[:120]!r}")

    print("== lstat counts (A2-2085 operand fix) ==")

    def lcount(binary, argv, cwd=None):
        r = run([binary] + argv, env=env, cwd=cwd)
        m = re.search(rb"LSTAT_COUNT=(\d+)", r.stderr)
        if not m:
            sys.exit(f"no lstat count: {r.stderr!r}")
        return int(m.group(1))
    n_ent = len([n for n in os.listdir(d) if not n.startswith(".")])
    check(lcount(cbase, [d]) == 2, "base stats a directory operand twice")
    check(lcount(chead, [d]) == 1, "head stats a directory operand once")
    check(lcount(chead, [d, os.path.join(d, "sub")]) == 2,
          "head: one stat per directory operand (2 operands)")
    check(lcount(chead, ["-l", d]) == 1 + n_ent,
          f"head -l: one operand stat + one per entry (={1 + n_ent})")
    check(lcount(chead, [os.path.join(d, "alpha")]) == 1,
          "head: a file operand is statted once")
    check(lcount(chead, [], cwd=d) == 0, "plain listing stats nothing per entry")
    check(lcount(chead, ["-l"], cwd=d) == n_ent, "-l stats one per entry")

    print(f"A2-2085 ls option matrix: {checks} checks, {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
