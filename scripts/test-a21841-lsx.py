#!/usr/bin/env python3
"""A2-1841 host differential & unit tests for lsx(1) multi-column output.

Builds the head tool (plain, ASan/UBSan, and an lstat-counting variant) and
the base tool from 681d2b58, then checks:

  * base/head byte parity for the one-per-line modes A2-4194 did not
    change (plain/-1/-i/-a/-R/-d); -l/-al deliberately changes to the
    12-char POSIX date and fixed-min-width alignment, covered by focused
    A2-4194 exact-output assertions below;
  * A2-1857: head-only exact expected output for nested -R fixtures (a
    nested subdir with many entries followed by a sibling dir, plus
    multi-level nesting), which the A2-1841 cells[] aliasing regression
    and the shared names[] sibling bug both fail;
  * GNU `ls -C` column-assignment parity across widths (LC_ALL=C, literal
    quoting) for the forced layout, a 168-entry /bin-sized listing, -a and
    a listing with dot entries;
  * tty vs pipe defaults through a pty (multi only on a tty; -1 forces one
    per line; -C forces columns anywhere);
  * $COLUMNS parsing (unset/invalid/0/huge fall back to 80; valid widths
    are used; values clamp) and ANSI escapes excluded from the width;
  * an lstat-call count proving a plain listing stats nothing per entry
    (while -l/-i still stat one per entry).

Run twice; both runs must print the same check count with zero failures.
"""

import os
import pty
import re
import select
import shutil
import time
import stat as statmod
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BASE = "681d2b58"
OUT = os.path.join(ROOT, "build", "a21841-lsx")
FIX = os.path.join(OUT, "fx")

CC = os.environ.get("CC", "cc")
CFLAGS = ["-std=c99", "-Wall", "-Wextra", "-Werror",
          "-D_POSIX_C_SOURCE=200809L", "-D_DEFAULT_SOURCE"]

failures = []
checks = 0


def check(ok, what, detail=""):
    global checks
    checks += 1
    if ok:
        print(f"  ok   {what}")
    else:
        failures.append(what)
        print(f"  FAIL {what}" + (f": {detail}" if detail else ""))


def run(cmd, env=None, cwd=None, timeout=60):
    return subprocess.run(cmd, capture_output=True, env=env, cwd=cwd,
                          timeout=timeout)


def clean_env(**extra):
    e = {k: v for k, v in os.environ.items()
         if k not in ("COLUMNS", "TERM", "NO_COLOR", "TABSIZE", "LS_COLORS")}
    e.update(extra)
    return e


def build(tag, source, extra=(), base_headers=False):
    src = os.path.join(OUT, f"{tag}.c")
    with open(src, "w") as f:
        f.write(source)
    cmd = [CC] + CFLAGS + [
        "-I", os.path.join(ROOT, "apps", "maux"),
        "-iquote", os.path.join(ROOT, "sdk", "maux", "include")]
    if base_headers:
        cmd += ["-iquote", os.path.join(OUT, "base-hdr")]
    cmd += list(extra) + [src, "-o", os.path.join(OUT, tag)]
    if "maux_tz_load" in source:
        # A2-1860: the RC4 lsx keeps A2-1637's timezone-aware -l, so it links
        # the SDK's tz.c like scripts/test-tz-host.py does.
        cmd.append(os.path.join(ROOT, "sdk", "maux", "common", "tz.c"))
    r = run(cmd)
    if r.returncode != 0:
        print(r.stderr.decode("utf-8", "replace"))
        sys.exit(f"{tag}: build failed")


def head_source():
    with open(os.path.join(ROOT, "apps", "maux", "lsx.c")) as f:
        return f.read()


def git_show(path):
    r = run(["git", "show", f"{BASE}:{path}"], cwd=ROOT)
    if r.returncode != 0:
        sys.exit(r.stderr.decode())
    return r.stdout.decode()


COUNT_TU = """\
/* A2-1841: lstat-call counter injected as LSX_LSTAT.  The destructor prints
 * the count on stderr so the tool's own main() needs no test hook. */
#define _POSIX_C_SOURCE 200809L
#include <sys/stat.h>
#include <stdio.h>

int lsx_test_lstat_count;

int lsx_test_lstat(const char *path, struct stat *st)
{
    lsx_test_lstat_count++;
    return lstat(path, st);
}

__attribute__((destructor)) static void a21841_report(void)
{
    fprintf(stderr, "LSTAT_COUNT=%d\\n", lsx_test_lstat_count);
}
"""


# A2-1857: exact head-only expected output for the nested -R regression
# fixtures (operands are relative, so these run with cwd=FIX).
# A2-1920 boundary lengths: 1, 14, 15, 16, 17, 29, 30.
BOUNDARY_NAMES = [
    "a",
    "abcdefghijklmn",
    "abcdefghijklmno",
    "abcdefghijklmnop",
    "cogs-ab-bench.msh",
    "abcdefghijklmnopqrstuvwxyz123",
    "abcdefghijklmnopqrstuvwxyz1234",
]

RDIR_R = "\n".join(
    ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf",
     "hotel", "india", "juliet", "sub", "zdir", "", "rdir/sub:",
     "sfile1", "sfile2", "", "rdir/zdir:"]) + "\n"
RDIR2_R = "\n".join(
    ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot", "golf",
     "hotel", "india", "juliet", "sub", "zdir", "", "rdir2/sub:"] +
    [f"sfile{k:02d}" for k in range(1, 21)] + ["", "rdir2/zdir:"]) + "\n"
DEEP_R = "\n".join(
    ["aa", "f0", "zz", "", "deep/aa:", "a1", "a2", "a3", "aa1", "",
     "deep/aa/aa1:", "x1", "x2", "", "deep/zz:", "z1"]) + "\n"


def make_fixtures():
    shutil.rmtree(FIX, ignore_errors=True)
    os.makedirs(FIX)
    many = os.path.join(FIX, "many")
    os.makedirs(many)
    names = ["a", "bb", "ccc", "dddd", "eeeee", "f", "ggggggg", "hhhhhhhh",
             "iiiiiiiii", "jjjjjjjjjj", "kkk", "l", "m", "n", "o", "p", "q",
             "r", "s", "t", "u", "v", "w", "xx", "yy", "zz", "f1", "f2"]
    for n in names:
        with open(os.path.join(many, n), "wb") as f:
            f.write(b"x")
    os.makedirs(os.path.join(many, "d2"))
    os.makedirs(os.path.join(many, "sdir"))
    with open(os.path.join(many, "sdir", "inner"), "wb") as f:
        f.write(b"y")
    exe = os.path.join(many, "exe")
    with open(exe, "wb") as f:
        f.write(b"#!/bin/sh\n")
    os.chmod(exe, 0o755)
    os.symlink("a", os.path.join(many, "lnk"))
    for dot in (".hidden", ".a"):
        with open(os.path.join(many, dot), "wb") as f:
            f.write(b"x")

    bin168 = os.path.join(FIX, "bin168")
    os.makedirs(bin168)
    for i in range(168):
        with open(os.path.join(bin168, f"bin{i:03d}"), "wb") as f:
            f.write(b"x")

    eight = os.path.join(FIX, "eight")
    os.makedirs(eight)
    for n in ["one", "two", "three", "four", "five", "six", "seven", "eight"]:
        with open(os.path.join(eight, n), "wb") as f:
            f.write(b"x")

    five = os.path.join(FIX, "five")
    os.makedirs(five)
    for n in ["a", "b", "c", "d", "eeee"]:
        with open(os.path.join(five, n), "wb") as f:
            f.write(b"x")

    # A2-1857: nested -R fixtures.  A nested directory that stores more
    # names than the whole outer directory catches the A2-1841 cells[]
    # aliasing bug (and the shared names[] sibling bug) deterministically,
    # whatever readdir order the host filesystem hands out; rdir is the
    # exact A2-1856 guest fixture shape.
    def _w(path, data=b"x"):
        with open(path, "wb") as f:
            f.write(data)
    rdir = os.path.join(FIX, "rdir")
    os.makedirs(os.path.join(rdir, "sub"))
    os.makedirs(os.path.join(rdir, "zdir"))
    for n in ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot",
              "golf", "hotel", "india", "juliet"]:
        _w(os.path.join(rdir, n))
    _w(os.path.join(rdir, "sub", "sfile1"), b"y")
    _w(os.path.join(rdir, "sub", "sfile2"), b"y")
    rdir2 = os.path.join(FIX, "rdir2")
    os.makedirs(os.path.join(rdir2, "sub"))
    os.makedirs(os.path.join(rdir2, "zdir"))
    for n in ["alpha", "bravo", "charlie", "delta", "echo", "foxtrot",
              "golf", "hotel", "india", "juliet"]:
        _w(os.path.join(rdir2, n))
    for k in range(1, 21):
        _w(os.path.join(rdir2, "sub", f"sfile{k:02d}"), b"y")
    deep = os.path.join(FIX, "deep")
    os.makedirs(os.path.join(deep, "aa", "aa1"))
    os.makedirs(os.path.join(deep, "zz"))
    _w(os.path.join(deep, "f0"))
    for n in ["a1", "a2", "a3"]:
        _w(os.path.join(deep, "aa", n))
    for n in ["x1", "x2"]:
        _w(os.path.join(deep, "aa", "aa1", n))
    _w(os.path.join(deep, "zz", "z1"))

    # A2-1920: Minix v2 boundary-length names (1, 14, 15, 16, 17, 29, 30).
    # The live //e bug listed "cogs-ab-bench.m" (15 chars) and then failed
    # lstat; a host filesystem accepts every length, so this proves lsx's
    # own buffers and path joins keep 16-30 character names whole.
    bnd = os.path.join(FIX, "bnd")
    os.makedirs(bnd)
    for n in BOUNDARY_NAMES:
        _w(os.path.join(bnd, n))
    return many, bin168, eight, five, rdir, rdir2, deep, bnd


def visible_entries(path):
    return [e for e in os.listdir(path) if not e.startswith(".")]


def strip_ansi(text):
    return re.sub(r"\x1b\[[0-9;]*m", "", text)


def columns_of(text):
    """Rows -> column-major sequences of names (the ls -C grid)."""
    rows = [line.split() for line in text.split("\n") if line.strip()]
    if not rows:
        return []
    ncol = max(len(r) for r in rows)
    return [[r[c] for r in rows if c < len(r)] for c in range(ncol)]


def run_pty(binary, args, env, timeout=10):
    master, slave = pty.openpty()
    try:
        p = subprocess.Popen([binary] + args, stdin=subprocess.DEVNULL,
                             stdout=slave, stderr=subprocess.PIPE,
                             env=env)
        os.close(slave)
        slave = -1
        out = b""
        deadline = time.monotonic() + timeout
        while True:
            if time.monotonic() > deadline:
                p.kill()
                break
            ready, _, _ = select.select([master], [], [], 0.5)
            if not ready:
                if p.poll() is not None:
                    break
                continue
            try:
                chunk = os.read(master, 65536)
            except OSError:
                break
            if not chunk:
                break
            out += chunk
        _, err = p.communicate(timeout=timeout)
        return p.returncode, out.decode("latin1"), err.decode("latin1")
    finally:
        if slave != -1:
            os.close(slave)
        os.close(master)


def main():
    global checks, failures
    checks = 0
    failures = []
    os.makedirs(OUT, exist_ok=True)
    many, bin168, eight, five, rdir, rdir2, deep, bnd = make_fixtures()

    base_hdr = os.path.join(OUT, "base-hdr")
    os.makedirs(base_hdr, exist_ok=True)
    with open(os.path.join(base_hdr, "lsx_core.h"), "w") as f:
        f.write(git_show("apps/maux/lsx_core.h"))

    print("== builds ==")
    build("lsx-head", head_source())
    build("lsx-base", git_show("apps/maux/lsx.c"), base_headers=True)
    build("lsx-head-asan", head_source(),
          ["-O1", "-g", "-fsanitize=address,undefined",
           "-fno-sanitize-recover=all"])
    with open(os.path.join(OUT, "lstat-count.c"), "w") as f:
        f.write(COUNT_TU)
    build("lsx-count", head_source(), ["-DLSX_LSTAT=lsx_test_lstat",
                                       os.path.join(OUT, "lstat-count.c")])
    head = os.path.join(OUT, "lsx-head")
    base = os.path.join(OUT, "lsx-base")
    asan = os.path.join(OUT, "lsx-head-asan")
    count_bin = os.path.join(OUT, "lsx-count")

    ls = shutil.which("ls") or "/bin/ls"
    oracle_ver = run([ls, "--version"]).stdout.decode().split("\n")[0]
    print(f"   oracle: {ls} -- {oracle_ver}")
    check("coreutils" in oracle_ver, "oracle is a coreutils ls")

    # ---- 1) base/head byte parity for one-per-line modes ----------------
    print("== base/head parity (pipe) ==")
    parity_cases = [
        [], ["-1"], ["-i"], ["-a"], ["-R"], ["-a", "-R"], ["-d"],
    ]
    for args in parity_cases:
        r1 = run([base] + args + [many], env=clean_env())
        r2 = run([head] + args + [many], env=clean_env())
        same = (r1.stdout == r2.stdout and r1.returncode == r2.returncode)
        check(same, f"base/head identical: lsx {' '.join(args) or '(plain)'}")
    for args in ([many + "/a"], [many + "/d2", many + "/a"],
                 ["-i", many + "/a"]):
        r1 = run([base] + args, env=clean_env())
        r2 = run([head] + args, env=clean_env())
        check(r1.stdout == r2.stdout and r1.returncode == r2.returncode,
              f"base/head identical: lsx {' '.join(args)}")
    # -C must not disturb -l, and the -1/-C pair is last-wins
    r_l = run([head, "-l", many], env=clean_env())
    r_lc = run([head, "-l", "-C", many], env=clean_env())
    check(r_l.stdout == r_lc.stdout, "lsx -l -C == lsx -l (long wins)")
    r_1 = run([head, "-1", many], env=clean_env(COLUMNS="40"))
    r_c = run([head, "-C", many], env=clean_env(COLUMNS="40"))
    check(run([head, "-C", "-1", many], env=clean_env(COLUMNS="40")).stdout
          == r_1.stdout, "lsx -C -1 == lsx -1 (last wins)")
    check(run([head, "-1", "-C", many], env=clean_env(COLUMNS="40")).stdout
          == r_c.stdout, "lsx -1 -C == lsx -C (last wins)")

    # ---- 1a) A2-4194 lean 12-char date + fixed-min-width alignment ------
    print("== A2-4194 long format + 12-char date ==")
    fmt_dir = os.path.join(FIX, "lsfmt")
    shutil.rmtree(fmt_dir, ignore_errors=True)
    os.makedirs(fmt_dir)
    now = int(time.time())
    stamps = {
        "zero": 0,
        "recent": now - 3600,
        "old": now - 200 * 86400,
        "future": now + 86400,
    }
    # name, size, date-kind, hardlink-count
    specs = [
        ("zero", 0, "zero", 1),
        ("one", 1, "recent", 1),
        ("small", 5, "recent", 1),
        ("dated_recent", 42, "recent", 1),
        ("dated_old", 43, "old", 1),
        ("dated_future", 44, "future", 1),
        ("mid", 7168, "recent", 12),
        ("big", 123456, "old", 1),
        ("huge", 1234567, "future", 1),
    ]
    for nm, size, kind, nlinks in specs:
        path = os.path.join(fmt_dir, nm)
        with open(path, "wb") as f:
            f.write(b"x" * size)
        os.chmod(path, 0o644)
        t = stamps[kind]
        os.utime(path, (t, t))
    # Give `mid` nlink=12 via hardlinks outside the listing directory.
    links_dir = os.path.join(FIX, "lsfmt-links")
    shutil.rmtree(links_dir, ignore_errors=True)
    os.makedirs(links_dir)
    for k in range(11):
        os.link(os.path.join(fmt_dir, "mid"),
                os.path.join(links_dir, "hl%02d" % k))
    # Capture the clock AFTER all fixture/link writes so the parent FIX
    # (listed as `..` in fmt_dir) has st_mtime <= cur and can never look
    # like a future timestamp across a 1-second boundary.
    cur = int(time.time())
    # Keep the directory itself a recent fixed timestamp.
    os.utime(fmt_dir, (cur - 7200, cur - 7200))

    def expected_date(t, cur):
        if t == 0:
            return "------------"
        tm = time.gmtime(t)
        mon = time.strftime("%b", tm)
        if cur > 0 and t > 0 and t <= cur and t >= cur - 15552000:
            return "%s %2d %02d:%02d" % (mon, tm.tm_mday,
                                         tm.tm_hour, tm.tm_min)
        return "%s %2d  %04d" % (mon, tm.tm_mday, tm.tm_year)

    def expected_long_line(st, name, cur):
        return "%s %2d %-4d %-4d %6d %s %s" % (
            statmod.filemode(st.st_mode), st.st_nlink, st.st_uid,
            st.st_gid, st.st_size, expected_date(int(st.st_mtime), cur),
            name)

    env_utc = clean_env(TZ="UTC")
    for nm, size, kind, nlinks in specs:
        path = os.path.join(fmt_dir, nm)
        st = os.lstat(path)
        exp = expected_long_line(st, nm, cur)
        r = run([head, "-ln", nm], env=env_utc, cwd=fmt_dir)
        got = r.stdout.decode("latin1")
        check(r.returncode == 0 and got == exp + "\n",
              "A2-4194 single-file -ln exact aligned line: %s" % nm,
              "exp=%r got=%r rc=%d" % (exp, got, r.returncode))
        date_field = expected_date(int(st.st_mtime), cur)
        check(len(date_field) == 12 and date_field in got,
              "A2-4194 12-char date field: %s (%r)" % (nm, date_field),
              "got=%r" % got)
    # Mixed nlink and size widths in one directory listing (-al).
    names = sorted([".", ".."] + os.listdir(fmt_dir))
    exp_lines = []
    dates = {}
    for nm in names:
        path = os.path.join(fmt_dir, "." if nm == "." else
                            (".." if nm == ".." else nm))
        st = os.lstat(path)
        exp_lines.append(expected_long_line(st, nm, cur))
        dates[nm] = expected_date(int(st.st_mtime), cur)
    expected_out = "\n".join(exp_lines) + "\n"
    r = run([head, "-lan", fmt_dir], env=env_utc)
    got = r.stdout.decode("latin1")
    check(r.returncode == 0 and got == expected_out,
          "A2-4194 directory -lan exact mixed nlink/size/date lines",
          "exp=%r got=%r" % (expected_out[:500], got[:500]))
    got_rows = [ln.split() for ln in got.splitlines() if ln]
    by_name = {r[-1]: r for r in got_rows}
    check(by_name.get("mid", ["", "", "", "", "", ""])[1] == "12" and
          by_name.get("one", ["", "", "", "", "", ""])[1] == "1" and
          by_name.get("zero", ["", "", "", "", "", ""])[4] == "0" and
          by_name.get("mid", ["", "", "", "", "", ""])[4] == "7168" and
          by_name.get("big", ["", "", "", "", "", ""])[4] == "123456" and
          by_name.get("huge", ["", "", "", "", "", ""])[4] == "1234567",
          "A2-4194 mixed-width nlink=1/12 and size 0..1234567 present",
          repr(got[:500]))
    # Non-numeric directory -la still carries the same exact date fields
    # and minimum nlink alignment.
    r = run([head, "-la", fmt_dir], env=env_utc)
    got_la = r.stdout.decode("latin1")
    la_lines = [ln for ln in got_la.splitlines() if ln]
    la_names = [ln.rsplit(" ", 1)[-1] for ln in la_lines]
    date_ok = all((" %s " % dates.get(nm, "")) in ln
                  for nm, ln in zip(la_names, la_lines)
                  if nm in dates)
    widths_ok = all(len(ln) >= 14 and ln[10] == " " and
                    ln[11:13] == "%2d" % int(ln.split()[1])
                    for ln in la_lines)
    check(r.returncode == 0 and la_names == names and date_ok and widths_ok,
          "A2-4194 directory -la exact dates and min nlink width",
          "names=%r date_ok=%s widths_ok=%s out=%r" %
          (la_names, date_ok, widths_ok, got_la[:500]))

    # ---- 1b) head-only nested -R expectations (A2-1857) ----------------
    print("== nested -R regression (A2-1857) ==")
    for name, expected in (("rdir", RDIR_R), ("rdir2", RDIR2_R),
                           ("deep", DEEP_R)):
        r = run([head, "-R", name], env=clean_env(), cwd=FIX)
        got = r.stdout.decode("latin1")
        check(r.returncode == 0 and got == expected and not r.stderr,
              f"head-only -R {name} exact nested+sibling output",
              f"rc={r.returncode} err={r.stderr[:120]!r} got={got!r}")

    # ---- 1c) boundary-length names (A2-1920) ----------------------------
    print("== boundary-length names (A2-1920) ==")
    bnd_sorted = "\n".join(sorted(BOUNDARY_NAMES)) + "\n"
    for args in ([], ["-1"], ["-C"], ["-a"], ["-i"], ["-l"], ["-R"], ["-al"]):
        r = run([head] + args + [bnd], env=clean_env(COLUMNS="80"))
        txt = r.stdout.decode("latin1")
        err = r.stderr.decode("latin1")
        check(r.returncode == 0 and not err and "cannot stat" not in err,
              f"boundary: lsx {' '.join(args) or '(plain)'} rc 0, no stat error",
              f"rc={r.returncode} err={err[:160]!r}")
        for name in BOUNDARY_NAMES:
            if len(name) > 15:
                check(name in txt,
                      f"boundary: {name!r} is whole in "
                      f"lsx {' '.join(args) or '(plain)'}",
                      f"out={txt[:200]!r}")
    r = run([head, "-1", bnd], env=clean_env())
    check(r.stdout.decode("latin1") == bnd_sorted,
          "boundary: -1 lists exactly the boundary names, sorted")
    r = run([head, "-l", bnd], env=clean_env())
    lines = [ln for ln in r.stdout.decode("latin1").split("\n") if ln]
    check([ln.rsplit(" ", 1)[-1] for ln in lines] == sorted(BOUNDARY_NAMES),
          "boundary: -l shows every full name as the last field")
    # the host oracle agrees byte for byte for -1 (LC_ALL=C ordering)
    g = run([ls, "-1", "--color=never", "--quoting-style=literal", bnd],
            env=clean_env(LC_ALL="C"))
    check(run([head, "-1", bnd], env=clean_env()).stdout == g.stdout,
          "boundary: -1 matches the GNU ls oracle")

    # ---- 2) GNU ls -C column-assignment parity --------------------------
    print("== GNU ls -C parity ==")
    widths = [3, 5, 12, 15, 20, 25, 33, 40, 79, 80, 120, 255]
    parity_fixtures = [(many, []), (many, ["-a"]), (many, ["-C", "-a"]),
                       (bin168, []), (eight, []), (five, [])]
    for d, extra in parity_fixtures:
        for w in widths:
            a = extra
            o = run([head, "-C"] + a + [d], env=clean_env(COLUMNS=str(w)))
            g = run([ls, "-C", "--color=never", "--quoting-style=literal"] +
                    a + [d], env=clean_env(LC_ALL="C", COLUMNS=str(w)))
            if o.returncode != 0 or g.returncode != 0:
                check(False, f"ls -C parity {os.path.basename(d)} "
                             f"{a} COLUMNS={w}", "nonzero rc")
                continue
            check(columns_of(o.stdout.decode("latin1")) ==
                  columns_of(g.stdout.decode("latin1")),
                  f"GNU -C columns: {os.path.basename(d)} "
                  f"{' '.join(a) or '(plain)'} COLUMNS={w}")
            # every rendered row fits (a single overlong name exempt)
            rows = [r for r in o.stdout.decode("latin1").split("\n") if r]
            longest = max((len(e) for e in os.listdir(d)), default=0)
            fits = all(len(r) <= max(w, longest) for r in rows)
            check(fits, f"rows fit: {os.path.basename(d)} "
                        f"{' '.join(a) or '(plain)'} COLUMNS={w}")

    # ---- 3) tty vs pipe defaults ----------------------------------------
    print("== tty vs pipe ==")
    env80 = clean_env(COLUMNS="80")
    def pty_text(binary, args):
        rc, out, err = run_pty(binary, args, env80)
        return rc, out.replace("\r\n", "\n"), err
    rc, tty_out, _ = pty_text(head, [many])
    pipe_c = run([head, "-C", many], env=env80).stdout.decode("latin1")
    check(rc == 0 and tty_out == pipe_c,
          "tty default == forced -C at the same width")
    rc, one_out, _ = pty_text(head, ["-1", many])
    check(rc == 0 and one_out ==
          run([head, "-1", many], env=env80).stdout.decode("latin1"),
          "tty -1 stays one per line")
    check(run([head, many], env=env80).stdout.decode("latin1") ==
          run([head, "-1", many], env=env80).stdout.decode("latin1"),
          "pipe default stays one per line")
    check(tty_out.count("\n") < one_out.count("\n"),
          "tty default really is multi-column")

    # ---- 4) $COLUMNS handling -------------------------------------------
    print("== $COLUMNS ==")
    ref80 = run([head, "-C", many], env=clean_env(COLUMNS="80")).stdout
    for bad in (None, "", "abc", "0", "12x"):
        env = clean_env()
        if bad is not None:
            env["COLUMNS"] = bad
        got = run([head, "-C", many], env=env).stdout
        check(got == ref80, f"COLUMNS {bad!r} falls back to 80")
    wide = run([head, "-C", many], env=clean_env(COLUMNS="20")).stdout
    check(wide != ref80 and columns_of(wide.decode("latin1"))[0] ==
          columns_of(run([head, "-C", many],
                         env=clean_env(COLUMNS="20")).stdout.decode(
                             "latin1"))[0],
          "COLUMNS=20 is honoured")
    clamp_a = run([head, "-C", many], env=clean_env(COLUMNS="99999")).stdout
    clamp_b = run([head, "-C", many], env=clean_env(COLUMNS="255")).stdout
    check(clamp_a == clamp_b, "COLUMNS above 255 clamps")

    # ---- 5) color escapes are excluded from the width -------------------
    print("== color width ==")
    for w in (20, 40):
        colored = run([head, "--color=always", "-C", many],
                      env=clean_env(COLUMNS=str(w)))
        plain = run([head, "--color=never", "-C", many],
                    env=clean_env(COLUMNS=str(w)))
        txt = colored.stdout.decode("latin1")
        check("\x1b[" in txt, f"--color=always emits SGR (COLUMNS={w})")
        check(strip_ansi(txt) == plain.stdout.decode("latin1"),
              f"stripped color == --color=never (COLUMNS={w})")
        stripped_rows = [r for r in strip_ansi(txt).split("\n") if r]
        check(all(len(r) <= w for r in stripped_rows),
              f"stripped color rows fit COLUMNS={w}")
    # -i keeps exact base shape and multi-column order
    r_i = run([base, "-i", many], env=clean_env())
    r_ic = run([head, "-i", "-C", many], env=clean_env(COLUMNS="40"))
    base_names = [line.split(" ", 1)[1]
                  for line in r_i.stdout.decode("latin1").split("\n") if line]
    rows = [line.split() for line in
            r_ic.stdout.decode("latin1").split("\n") if line.split()]
    ncells = max((len(r) // 2 for r in rows), default=0)
    flat = [row[2 * c + 1] for c in range(ncells) for row in rows
            if 2 * c + 1 < len(row)]
    check(flat == base_names and all(len(r) % 2 == 0 for r in rows),
          "lsx -i -C preserves -i shapes in column order")

    # ---- 6) lstat counting ----------------------------------------------
    print("== lstat counts ==")
    n_ent = len(visible_entries(many))
    n_all = len(os.listdir(many)) + 2      # -a also lists . and ..
    def lcount(args):
        # run inside the fixture with no path operand: the count then covers
        # exactly the per-entry list_dir stats (operands stat their paths).
        r = run([count_bin] + args, env=clean_env(), cwd=many)
        m = re.search(rb"LSTAT_COUNT=(\d+)", r.stderr)
        if not m:
            sys.exit(f"lstat count missing: {r.stderr!r}")
        return int(m.group(1))
    check(lcount([]) == 0, f"plain lsx stats nothing per entry "
                           f"({n_ent} entries)")
    check(lcount(["-1"]) == 0, "lsx -1 stats nothing per entry")
    check(lcount(["-C"]) == 0, "lsx -C stats nothing per entry")
    check(lcount(["-R"]) == 0, "lsx -R recurses without statting")
    check(lcount(["-l"]) == n_ent,
          f"lsx -l still stats one per entry (={n_ent})")
    check(lcount(["-i"]) == n_ent,
          f"lsx -i still stats one per entry (={n_ent})")
    check(lcount(["-l", "-a"]) == n_all,
          f"lsx -l -a stats the dot entries too (={n_all})")

    # ---- 7) help/usage contract -----------------------------------------
    print("== help ==")
    r = run([head, "--help"], env=clean_env())
    check(r.returncode == 0 and b"usage: lsx" in r.stderr + r.stdout,
          "lsx --help prints usage, rc 0")
    r = run([head, "-Z"], env=clean_env())
    check(r.returncode == 2 and b"usage: lsx" in r.stderr + r.stdout,
          "lsx -Z is a usage error")

    # ---- 8) ASan/UBSan ---------------------------------------------------
    print("== ASan/UBSan ==")
    asan_env = clean_env()
    for args in ([many], ["-1", many], ["-C", many], ["-l", many],
                 ["-i", many], ["-a", many], ["-R", many],
                 ["-i", "-C", many], ["--color=always", "-C", many],
                 ["-l", "-C", many], ["-d", many]):
        r = run([asan] + args, env=asan_env)
        err = r.stderr.decode("latin1")
        bad = ("runtime error" in err or "AddressSanitizer" in err or
               "LeakSanitizer" in err or "UndefinedBehaviorSanitizer" in err)
        check(r.returncode == 0 and not bad,
              f"sanitizer clean: lsx {' '.join(args)}", err[:200])
    rc, tty_out, tty_err = run_pty(asan, [many], env80)
    check(rc == 0 and "runtime error" not in tty_err and
          "AddressSanitizer" not in tty_err,
          "sanitizer clean: pty default")
    for args in (["-l", bnd], ["-R", bnd], ["-al", bnd]):
        r = run([asan] + args, env=asan_env)
        err = r.stderr.decode("latin1")
        bad = ("runtime error" in err or "AddressSanitizer" in err or
               "LeakSanitizer" in err or "UndefinedBehaviorSanitizer" in err)
        check(r.returncode == 0 and not bad,
              f"sanitizer clean: lsx {' '.join(args)} (boundary)", err[:200])
    for name, expected in (("rdir", RDIR_R), ("rdir2", RDIR2_R),
                           ("deep", DEEP_R)):
        r = run([asan, "-R", name], env=asan_env, cwd=FIX)
        err = r.stderr.decode("latin1")
        bad = ("runtime error" in err or "AddressSanitizer" in err or
               "LeakSanitizer" in err or "UndefinedBehaviorSanitizer" in err)
        check(r.returncode == 0 and not bad and
              r.stdout.decode("latin1") == expected,
              f"sanitizer clean + exact -R {name}", err[:200])

    print(f"A2-1841 lsx host suite: {checks} checks, {len(failures)} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
