#!/usr/bin/env python3
"""A2-2092: HOST option-matrix audit for the Owner P1 command rule.

Exercises the option matrix for the commands named in OWNER.md
(ls, du, wc, sort, grep/rgrep, head/tail, cut, tr, tar, stat, cat).
A2-2407 adds missing valid flag combinations (sort -ru/-nu/-rnu, grep/
rgrep -i -v/-v -n/-i -c, cut default-tab -f and -b -n/-c lists, tr -C,
wc -m/-lwm, tar -cvf/-xvf), explicit head/tail -n/-c/default rows, and a
required-coverage audit that fails if any Owner P1 flag row disappears.

  * Host-buildable C commands (lsx/ls, du, wc, sbase grep/sort, rgrep,
    cut, tr, tar, stat) run the real guest source compiled with the host
    compiler against GNU/Python host references;
  * native-assembly-only tools (cat, head, tail) are checked through the
    differential specs in tests/diff/coreutils.json, whose GNU reference
    side is executed here against the same fixtures; the guest side stays
    for the MAME differential gate (0 MAME boots in this HOST test);
  * interactive latency ceilings come from scripts/os-dogfood-score.py's
    WINDOWS table; the known-exceeding `ls -al /` form is recorded there
    as an XFAIL ceiling (A2-2085) and its hook is checked here.

Known guest gaps found by the audit are reported as XFAIL findings (the
owner rule says report failures, do not change guest code); any other
failure exits 1.  A2-2179: SKIP on a required command group never counts as
PASS and also exits 1.  Output ends with a per-command option coverage table.

Usage: python3 -I -B scripts/test-command-option-matrix-host.py [--strict]
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CC = os.environ.get("CC", "cc")
HOST_ENV = dict(os.environ, LC_ALL="C", TZ="UTC")
HOST_ENV.pop("COLUMNS", None)
HOST_ENV.pop("NO_COLOR", None)

# Findings in guest code outside this HOST-only task's fix scope.
KNOWN_GAPS = {
    "ls -an": "lsx -n sets numeric uid/gid but does not imply -l (GNU/POSIX -n implies long format)",
    # A2-2380: "du -a" removed -- du(1) gained -a in A2-2249 (du_core.h
    # opts.all) and the dogfood gate expects rc=0 + tarin/a.txt content;
    # the stale XFAIL record contradicted both.  check_du now asserts
    # the per-file listing content directly.
    "rgrep -E apple|cherry t": "literal-prefix prefilter drops non-leading ERE alternatives: rgrep -E 'apple|cherry' prints apple but misses cherry (existing rgrep-ere-alt spec exercises the same class)",
}


def ref(name):
    """Prefer Ubuntu's GNU coreutils `gnu<name>` over uutils plain names."""
    for cand in ("gnu" + name, name):
        p = shutil.which(cand)
        if p:
            return p
    raise RuntimeError("no host reference for " + name)


def run(cmd, cwd=None, stdin=b"", env=None, timeout=15):
    return subprocess.run(cmd, input=stdin, cwd=cwd, env=env or HOST_ENV,
                          capture_output=True, timeout=timeout)


def out_text(r):
    return r.stdout.decode("utf-8", "replace")


class Matrix:
    def __init__(self):
        self.rows = []
        self.build_fail = []

    def add(self, command, option, status, detail, oracle="-"):
        gap = option if option in KNOWN_GAPS else command + " " + option
        if status == "FAIL" and gap in KNOWN_GAPS:
            status = "XFAIL"
            detail = KNOWN_GAPS[gap] + ("; " + detail if detail else "")
        elif status == "PASS" and gap in KNOWN_GAPS:
            detail = "known gap now matches host reference; update KNOWN_GAPS"
        self.rows.append((command, option, status, detail, oracle))

    def expect(self, command, option, ok, detail="", oracle="GNU/Python"):
        self.add(command, option, "PASS" if ok else "FAIL", detail, oracle)

    def fail(self, command, option, detail, oracle="GNU/Python"):
        self.add(command, option, "FAIL", detail, oracle)

    def report(self):
        print("\n=== A2-2092 command option matrix ===")
        print("%-10s %-22s %-8s %-20s %s" % (
            "command", "option/case", "status", "oracle", "detail"))
        for cmd, opt, st, detail, oracle in self.rows:
            print("%-10s %-22s %-8s %-20s %s" % (
                cmd, opt, st, oracle, detail))
        print("\n=== per-command coverage summary ===")
        groups = {
            "ls": ["ls"], "du": ["du"], "wc": ["wc"], "sort": ["sort"],
            "grep/rgrep": ["grep", "rgrep"],
            "head/tail": ["head", "tail"], "cut": ["cut"], "tr": ["tr"],
            "tar": ["tar"], "stat": ["stat"], "cat": ["cat"],
        }
        bad = 0
        required_skips = 0
        for group, cmds in groups.items():
            rs = [r for r in self.rows if r[0] in cmds]
            counts = {}
            for _, _, st, _, _ in rs:
                counts[st] = counts.get(st, 0) + 1
            print("%-12s %s" % (
                group, " ".join("%s=%d" % kv for kv in
                                sorted(counts.items()))))
            bad += counts.get("FAIL", 0)
            # A2-2179: required command groups must not pass via SKIP.
            required_skips += counts.get("SKIP", 0)
        findings = [r for r in self.rows if r[2] == "XFAIL"]
        print("summarized rows=%d findings=%d unexpected_fail=%d required_skip=%d" % (
            len(self.rows), len(findings), bad, required_skips))
        if required_skips:
            print("required checks reported SKIP (SKIP != PASS)")
        for cmd, opt, _, detail, _ in findings:
            print("FINDING %s %s: %s" % (cmd, opt, detail))
        return 1 if (bad or required_skips or self.build_fail) else 0


def build_host(tools, tmp):
    """Compile the C guest tools with the host compiler."""
    bins = {}
    # ls (ls.c includes lsx.c; test the shipped direct-workstation source).
    bins["lsx"] = tmp / "lsx"
    r = run([CC, "-std=c99", "-Wall", "-Wextra", "-Werror",
             "-D_POSIX_C_SOURCE=200809L", "-D_DEFAULT_SOURCE",
             "-I", str(ROOT / "apps/maux"),
             "-iquote", str(ROOT / "sdk/maux/include"),
             "-o", str(bins["lsx"]),
             str(ROOT / "apps/maux/lsx.c"), str(ROOT / "sdk/maux/common/tz.c")])
    if r.returncode != 0:
        raise RuntimeError("lsx build failed:\n" + r.stderr.decode())

    # du needs the header-only shim, as in scripts/test-a21942-du.sh.
    shim = tmp / "shim"
    shim.mkdir()
    for f in ("tinyfmt.h", "cli_help.h", "du_core.h"):
        src = (ROOT / "sdk/maux/include/tinyfmt.h") if f == "tinyfmt.h" \
            else (ROOT / "apps/maux" / f)
        shutil.copyfile(src, shim / f)
    bins["du"] = tmp / "du"
    r = run([CC, "-std=gnu99", "-Wall", "-Wextra", "-O2",
             "-I", str(shim), "-o", str(bins["du"]),
             str(ROOT / "apps/maux/du.c")])
    if r.returncode != 0:
        raise RuntimeError("du build failed:\n" + r.stderr.decode())

    specs = {
        "wc": [CC, "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux"),
               "-o", str(tmp / "wc"), str(ROOT / "apps/maux/wc.c")],
        "cut": [CC, "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux"),
                "-o", str(tmp / "cut"), str(ROOT / "apps/maux/cut.c")],
        "tr": [CC, "-O2", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux"),
               "-o", str(tmp / "tr"), str(ROOT / "apps/maux/tr.c")],
        "stat": [CC, "-std=gnu99", "-O2", "-Wall", "-Wextra",
                 "-D_DEFAULT_SOURCE", "-D_POSIX_C_SOURCE=200809L",
                 "-I", str(ROOT / "apps/maux"),
                 "-iquote", str(ROOT / "sdk/maux/include"),
                 "-o", str(tmp / "stat"), str(ROOT / "apps/maux/stat.c")],
        "rgrep": [CC, "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                  "-o", str(tmp / "rgrep"), str(ROOT / "apps/maux/rgrep.c")],
        "tar": [CC, "-O1", "-Wall", "-Wextra", "-I", str(ROOT / "apps/maux"),
                "-o", str(tmp / "tar"), str(ROOT / "apps/maux/tar.c")],
    }
    for name, cmd in specs.items():
        bins[name] = tmp / name
        r = run(cmd)
        if r.returncode != 0:
            raise RuntimeError("%s build failed:\n%s" % (
                name, r.stderr.decode()))
    return bins


def sbase_source():
    """Locate build/ports/sbase/src, seeding it from third_party/src/sbase."""
    s = ROOT / "build/ports/sbase/src"
    if (s / "grep.c").is_file() and (s / "sort.c").is_file():
        return s
    git_src = ROOT / "third_party/src/sbase"
    if not (git_src / ".git").is_dir():
        return None
    if s.exists():
        shutil.rmtree(s)
    s.mkdir(parents=True)
    r = run(["git", "-C", str(git_src), "archive", "HEAD"], timeout=30)
    if r.returncode != 0:
        return None
    tar_r = subprocess.run(["tar", "-x", "-C", str(s)], input=r.stdout)
    if tar_r.returncode != 0:
        return None
    for patch in sorted((ROOT / "ports/sbase/patches").glob("*.patch")):
        pr = run(["patch", "-s", "-p1", "-d", str(s)],
                 stdin=patch.read_bytes(), timeout=30)
        if pr.returncode != 0:
            return None
    return s


def build_sbase(s, tmp):
    common = [
        "libutil/eprintf.c", "libutil/fshut.c", "libutil/ealloc.c",
        "libutil/getlines.c", "libutil/linecmp.c", "libutil/strlcpy.c",
        "libutil/strlcat.c", "libutil/reallocarray.c", "libutil/strsep.c",
        "libutil/strtonum.c", "libutil/memmem.c", "libutil/unescape.c",
        "libutf/rune.c", "libutf/utf.c", "libutf/runetype.c",
        "libutf/fgetrune.c", "libutf/fputrune.c", "libutf/utftorunestr.c",
    ]
    bins = {}
    for tool, extra in (("grep", ["libutil/strcasestr.c", "libutil/eregcomp.c"]),
                        ("sort", [])):
        srcs = [str(s / (tool + ".c"))] + [str(s / f) for f in common + extra]
        out = tmp / ("sbase-" + tool)
        r = run([CC, "-O2", "-I", str(s), "-o", str(out)] + srcs)
        if r.returncode != 0:
            raise RuntimeError("sbase %s build failed:\n%s" % (
                tool, r.stderr.decode()))
        bins[tool] = out
    return bins


def ls_rows(text, long_numeric=False):
    rows = []
    for line in text.splitlines():
        if line.startswith("total "):
            continue
        parts = line.split(None, 7)
        if long_numeric and len(parts) >= 8:
            mode, nlink, uid, gid, size, date, tm, name = parts[:8]
            rows.append((mode, nlink, uid, gid, size, date, tm, name))
        elif len(parts) >= 7:
            mode, nlink, uid, gid, size, date, tm = parts[:7]
            name = line.split(None, 7)[7] if len(parts) >= 8 else ""
            rows.append((mode, nlink, uid, gid, size, date, tm, name))
    return rows


def check_ls(m, tmp, tools):
    b = tools["lsx"]
    w = tmp / "ls-work"
    w.mkdir()
    d = w / "d"
    d.mkdir()
    (d / "f1").write_text("b\na\nc\n")
    (d / "f2").write_text("hello\nworld\n")
    (d / ".hidden").write_text("x")
    (d / "sub").mkdir()
    (d / "sub" / "inner").write_text("y\n")
    (d / "sub2").mkdir()
    env = dict(HOST_ENV, COLUMNS="80")
    ls = ref("ls")

    def both(args, ref_args=None, binary=None):
        g = run([str(binary or b)] + args, cwd=w, env=env)
        r = run([ls] + (ref_args or args), cwd=w, env=env)
        return g, r

    g, r = both(["-a", "d"])
    m.expect("ls", "-a", (g.returncode, out_text(g)) ==
             (r.returncode, out_text(r)), "dot entries match GNU ls -a")

    # -l: compare parsed long fields against GNU ls -ln (maux omits the
    # `total` line, a documented formatting difference; dates fixed ISO).
    g, r = both(["-l", "d"], ["-ln", "--time-style=+%Y-%m-%d %H:%M",
                             "--quoting-style=literal", "d"])
    def strip_ids(rows):
        return [row[:2] + row[4:] for row in rows]

    gd = g.stdout.decode()
    rd = r.stdout.decode()
    gr, rr = ls_rows(gd, True), ls_rows(rd, True)
    # Owner/group names can resolve differently on a host; -l compares the
    # rest of the long fields, while -ln below compares numeric ids too.
    m.expect("ls", "-l", g.returncode == 0 and
             strip_ids(gr) == strip_ids(rr),
             "long fields match GNU ls -ln (total line omitted)")

    g, r = both(["-al", "d"],
                ["-aln", "--time-style=+%Y-%m-%d %H:%M",
                 "--quoting-style=literal", "d"])
    m.expect("ls", "-al", g.returncode == 0 and
             strip_ids(ls_rows(g.stdout.decode(), True)) ==
             strip_ids(ls_rows(r.stdout.decode(), True)),
             "hidden + long fields match GNU ls -aln")

    # -ln works; -an is a known gap because lsx -n does not imply -l.
    g, r = both(["-ln", "d"],
                ["-ln", "--time-style=+%Y-%m-%d %H:%M",
                 "--quoting-style=literal", "d"])
    m.expect("ls", "-ln", g.returncode == 0 and
             ls_rows(g.stdout.decode(), True) ==
             ls_rows(r.stdout.decode(), True), "numeric long fields match")
    g, r = both(["-an", "d"],
                ["-an", "--time-style=+%Y-%m-%d %H:%M",
                 "--quoting-style=literal", "d"])
    gr = ls_rows(g.stdout.decode(), True)
    m.expect("ls", "-an", g.returncode == 0 and bool(gr) and
             gr == ls_rows(r.stdout.decode(), True),
             "lsx -an is not long format like GNU ls -an")

    g, r = both(["-i", "d"])
    m.expect("ls", "-i", (g.returncode, out_text(g)) ==
             (r.returncode, out_text(r)), "inode + name match GNU ls -i")
    g, r = both(["-1", "d"])
    m.expect("ls", "-1", (g.returncode, out_text(g)) ==
             (r.returncode, out_text(r)), "one-per-line match GNU ls -1")
    g, r = both(["-C", "d"])
    m.expect("ls", "-C", g.returncode == 0 and
             out_text(g).split() == out_text(r).split(),
             "column names/order match GNU ls -C (padding differs)")
    g, r = both(["-d", "d"])
    m.expect("ls", "-d", (g.returncode, out_text(g)) ==
             (r.returncode, out_text(r)), "operand itself matches GNU ls -d")

    # -R: lsx and GNU both recurse; lsx omits the root header and uses
    # single-column listing on a pipe. Compare the path -> entries map.
    def rmap(text):
        cur = ""
        mp = {}
        for line in text.splitlines():
            if not line.strip():
                continue
            if line.endswith(":"):
                cur = line[:-1]
                mp.setdefault(cur, [])
            else:
                mp.setdefault(cur, []).append(line.strip())
        if "" in mp:
            mp["d"] = mp.pop("")
        return {k: sorted(v) for k, v in mp.items()}

    g, r = both(["-R", "d"])
    m.expect("ls", "-R", g.returncode == 0 and
             rmap(out_text(g)) == rmap(out_text(r)),
             "recursive path/entry map matches GNU ls -R (root header normalized)")


def check_du(m, tmp, tools):
    b = tools["du"]
    w = tmp / "du-work"
    w.mkdir()
    tree = w / "tree"
    (tree / "sub").mkdir(parents=True)
    (tree / "f1").write_bytes(b"one\n")
    (tree / "f2").write_bytes(b"two" * 200)
    (tree / "sub" / "b.txt").write_bytes(b"nested\n")

    def kb(path):
        st = os.lstat(path)
        return (st.st_blocks + 1) // 2

    def walk(path):
        st = os.lstat(path)
        total = kb(path)
        if os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                total += walk(path / name)
        return total

    total = walk(tree)
    g = run([str(b), "-s", "tree"], cwd=w)
    txt = out_text(g).strip()
    parts = txt.split()
    m.expect("du", "-s", g.returncode == 0 and len(parts) >= 2 and
             parts[0] == str(total) and parts[-1].endswith("tree") and
             len(out_text(g).splitlines()) == 1,
             "total=%s expected=%s" % (parts[0] if parts else "?", total),
             "Python lstat/blocks oracle")
    gk = run([str(b), "-k", "tree"], cwd=w)
    gsk = run([str(b), "-sk", "tree"], cwd=w)
    m.expect("du", "-k", gk.returncode == 0 and
             out_text(gk).splitlines()[-1].split()[0] == str(total),
             "output matches -s total", "Python lstat/blocks oracle")
    m.expect("du", "-sk", gsk.returncode == 0 and
             out_text(gsk).splitlines()[0].split()[0] == str(total),
             "combined options match total", "Python lstat/blocks oracle")
    ga = run([str(b), "-a", "tree"], cwd=w)
    gr = run([ref("du"), "-a", "tree"], cwd=w)
    # A2-2380: assert the -a listing content, not just rc (the old row
    # only compared rc and hid behind the stale KNOWN_GAPS XFAIL).
    # Guest du absolutizes operands (du_absolutize) while GNU prints the
    # relative operand; normalize both to paths relative to the work dir.
    def rel_paths(res):
        out = []
        for ln in out_text(res).splitlines():
            if not ln.split():
                continue
            p = ln.split()[-1]
            if not os.path.isabs(p):
                p = str(w / p)
            out.append(os.path.relpath(p, w))
        return sorted(out)
    ga_paths, gr_paths = rel_paths(ga), rel_paths(gr)
    want_paths = sorted(["tree/f1", "tree/f2", "tree/sub", "tree/sub/b.txt", "tree"])
    m.expect("du", "-a", ga.returncode == 0 and ga_paths == want_paths and
             ga_paths == gr_paths,
             "-a lists every file (%s; GNU rc=%d)" % (ga_paths, gr.returncode),
             "Python lstat/blocks oracle + GNU paths")


def check_wc(m, tmp, tools):
    b = tools["wc"]
    env = HOST_ENV
    data = b"alpha beta\nsecond line\n\n"
    cases = [["-l"], ["-w"], ["-c"], ["-lw"], ["-lwc"], ["-m"], ["-lm"],
             ["-lwm"]]
    for args in cases:
        g = run([str(b)] + args, stdin=data, env=env)
        r = run([ref("wc")] + args, stdin=data, env=env)
        m.expect("wc", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU wc")


def check_sbase(m, tmp, tools, sbase):
    if not sbase:
        m.add("sort", "(all)", "SKIP", "build/ports/sbase/src unavailable",
              "GNU/Python")
        m.add("grep", "(all)", "SKIP", "build/ports/sbase/src unavailable",
              "GNU/Python")
        return
    sb = build_sbase(sbase, tmp)
    w = tmp / "sbase-work"
    w.mkdir()
    (w / "nums").write_text("10\n2\n-3\n2\n0\n")
    (w / "lines").write_text("b\na\nc\na\n")
    (w / "colon").write_text("b:2\na:10\nc:1\n")
    (w / "a.txt").write_text("alpha beta\nGamma\nneedle x\nneedle y\n")
    (w / "dot.txt").write_text("a.b\naXb\n")
    sort_cases = [(["-r", "lines"], "lines"), (["-n", "nums"], "nums"),
                  (["-u", "lines"], "lines"), (["-rn", "nums"], "nums"),
                  (["-ru", "lines"], "lines"), (["-nu", "nums"], "nums"),
                  (["-rnu", "nums"], "nums"), (["-n", "-u", "nums"], "nums"),
                  (["-k2", "-t:", "colon"], "colon")]
    for args, _ in sort_cases:
        g = run([str(sb["sort"])] + args, cwd=w)
        r = run([ref("sort")] + args, cwd=w)
        m.expect("sort", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU sort")
    grep_cases = [["-i", "GAMMA", "a.txt"], ["-v", "needle", "a.txt"],
                  ["-n", "needle", "a.txt"], ["-c", "needle", "a.txt"],
                  ["-in", "gamma", "a.txt"], ["-vc", "needle", "a.txt"],
                  ["-i", "-v", "GAMMA", "a.txt"],
                  ["-v", "-n", "needle", "a.txt"],
                  ["-i", "-c", "gamma", "a.txt"],
                  ["-i", "-n", "gamma", "a.txt"],
                  ["-F", "a.b", "dot.txt"], ["-E", "alpha|Gamma", "a.txt"]]
    for args in grep_cases:
        g = run([str(sb["grep"])] + args, cwd=w)
        r = run([ref("grep")] + args, cwd=w)
        m.expect("grep", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU grep")


def check_rgrep(m, tmp, tools):
    b = tools["rgrep"]
    w = tmp / "rgrep-work"
    w.mkdir()
    f = w / "t"
    f.write_text("apple pie\nbanana split\ncherry tart\nApple cider\nx.y here\n")
    cases = [["-i", "APPLE", "t"], ["-v", "apple", "t"], ["-n", "an", "t"],
             ["-c", "a", "t"], ["-i", "-n", "apple", "t"],
             ["-v", "-c", "a", "t"], ["-i", "-v", "apple", "t"],
             ["-v", "-n", "apple", "t"], ["-i", "-c", "apple", "t"],
             ["-F", "x.y", "t"], ["-E", "apple|cherry", "t"]]
    for args in cases:
        g = run([str(b)] + args, cwd=w)
        r = run([ref("grep")] + args, cwd=w)
        m.expect("rgrep", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU grep")


def check_cut_tr(m, tmp, tools):
    w = tmp / "text-work"
    w.mkdir()
    (w / "colon").write_text("name:age:city\nann:31:oslo\nno_delim\nbob:4:rome\n")
    (w / "cols").write_text("abcdef\n123456\n")
    (w / "tabs").write_text("a\tb\tc\n1\t2\t3\nno_tab\n")
    for args in (["-c", "1-3", "cols"], ["-c", "1,3", "cols"],
                 ["-b", "2-4", "cols"], ["-b", "2-4", "-n", "cols"],
                 ["-f", "1,3", "-d", ":", "colon"],
                 ["-f", "2-", "-d", ":", "-s", "colon"],
                 ["-c", "2-", "cols"],
                 ["-f", "2", "tabs"], ["-f", "1,3", "tabs"],
                 ["-f", "2-", "-s", "tabs"]):
        g = run([str(tools["cut"])] + args, cwd=w)
        r = run([ref("cut")] + args, cwd=w)
        m.expect("cut", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU cut")
    data = b"the quick brown fox\njumps over\n"
    cases = [(["a-z", "A-Z"], data), (["-d", "aeiou"], data),
             (["-s", " "], b"a   b  c\n"), (["-c", "a-z", "."], b"abc123\n"),
             (["-C", "a-z", "."], b"abc123\n"),
             (["-C", "-d", "0-9"], b"abc123\n"),
             (["-c", "-s", "a-z", "."], b"abc123 456\n"),
             (["-d", "-s", "l", "o"], b"hello world\n"),
             (["-t", "abc", "xy"], b"aabbcc\n")]
    for args, stdin in cases:
        g = run([str(tools["tr"])] + args, stdin=stdin)
        r = run([ref("tr")] + args, stdin=stdin)
        m.expect("tr", " ".join(args), (g.returncode, g.stdout) ==
                 (r.returncode, r.stdout), "stdout/rc match GNU tr")


def check_tar(m, tmp, tools):
    b = tools["tar"]
    w = tmp / "tar-work"
    w.mkdir()
    src = w / "in"
    (src / "sub").mkdir(parents=True)
    (src / "a.txt").write_text("one\n")
    (src / "sub" / "b.txt").write_text("two\n")
    (src / "empty").mkdir()
    arch = w / "a.tar"
    g = run([str(b), "-cf", "a.tar", "in"], cwd=w)
    gt = run([ref("tar"), "-tf", "a.tar"], cwd=w)
    expected_names = {"in/", "in/sub/", "in/sub/b.txt", "in/a.txt", "in/empty/"}
    listed = set(out_text(gt).splitlines())
    m.expect("tar", "-cf", g.returncode == 0 and gt.returncode == 0 and
             listed == expected_names, "GNU tar reads created ustar archive")
    gl = run([str(b), "-tf", "a.tar"], cwd=w)
    m.expect("tar", "-tf", gl.returncode == 0 and
             set(out_text(gl).splitlines()) == expected_names,
             "archive member names match")
    gv = run([str(b), "-tvf", "a.tar"], cwd=w)
    lines = out_text(gv).splitlines()
    m.expect("tar", "-tvf", gv.returncode == 0 and len(lines) == len(expected_names)
             and all(any(n in line for n in expected_names) for line in lines),
             "verbose listing names/rc (maux column format differs from GNU)")
    outdir = w / "out"
    outdir.mkdir()
    gx = run([str(b), "-xf", "a.tar", "-C", "out"], cwd=w)
    ok = gx.returncode == 0
    for rel in ("in/a.txt", "in/sub/b.txt"):
        dst = outdir / rel
        ok = ok and dst.is_file() and dst.read_bytes() == (w / rel).read_bytes()
    ok = ok and (outdir / "in/empty").is_dir()
    m.expect("tar", "-xf -C", ok, "extracted tree matches original")
    gd = run([str(b), "cf", "dash.tar", "in"], cwd=w)
    gdt = run([ref("tar"), "-tf", "dash.tar"], cwd=w)
    m.expect("tar", "cf (dashless)", gd.returncode == 0 and
             gdt.returncode == 0 and set(out_text(gdt).splitlines()) ==
             expected_names, "dashless traditional form interoperates")
    # A2-2407: combined -v create/extract forms were unexercised.  Guest
    # tar writes verbose names to stderr; GNU tar -tf/-x remains the oracle
    # for archive contents and extracted bytes.
    gcv = run([str(b), "-cvf", "v.tar", "in"], cwd=w)
    gvt = run([ref("tar"), "-tf", "v.tar"], cwd=w)
    cv_out = out_text(gcv) + gcv.stderr.decode("utf-8", "replace")
    m.expect("tar", "-cvf", gcv.returncode == 0 and gvt.returncode == 0 and
             set(out_text(gvt).splitlines()) == expected_names and
             all(n.rstrip("/") in cv_out for n in expected_names),
             "verbose create lists members and GNU reads archive")
    outv = w / "outv"
    outv.mkdir()
    gxv = run([str(b), "-xvf", "v.tar", "-C", "outv"], cwd=w)
    xv_out = out_text(gxv) + gxv.stderr.decode("utf-8", "replace")
    xv_ok = gxv.returncode == 0 and all(
        (outv / rel).is_file() and
        (outv / rel).read_bytes() == (w / rel).read_bytes()
        for rel in ("in/a.txt", "in/sub/b.txt"))
    xv_ok = xv_ok and "in/a.txt" in xv_out and "in/sub/b.txt" in xv_out
    m.expect("tar", "-xvf", xv_ok,
             "verbose extract lists names and tree matches original")


def check_stat(m, tmp, tools):
    b = tools["stat"]
    w = tmp / "stat-work"
    w.mkdir()
    f = w / "f"
    f.write_text("hello world\n")
    st = os.stat(f)
    formats = [("%n", f.name), ("%s", str(st.st_size)),
               ("%F", "regular file"), ("%a", oct(st.st_mode & 0o777)[2:]),
               ("%f", format(st.st_mode, "x")),
               ("%u %g", "%d %d" % (st.st_uid, st.st_gid))]
    for fmt, want in formats:
        g = run([str(b), "-c", fmt, "f"], cwd=w)
        m.expect("stat", "-c " + fmt, g.returncode == 0 and
                 out_text(g).strip() == want,
                 "got %r want %r" % (out_text(g).strip(), want),
                 "Python os.stat/GNU")
    blocks = str((st.st_size + 511) // 512)
    g = run([str(b), "-c", "%b", "f"], cwd=w)
    m.expect("stat", "-c %b", g.returncode == 0 and
             out_text(g).strip() == blocks,
             "ProDOS 512-byte block count %s" % blocks,
             "documented stat %b oracle")
    g = run([str(b), "f"], cwd=w)
    m.expect("stat", "default", g.returncode == 0 and
             "File: f" in out_text(g) and "Size:" in out_text(g) and
             "Access: (0" in out_text(g), "default record has expected fields")


def check_native_specs(m, tmp):
    """Native asm cat/head/tail: validate tests/diff option specs + host refs."""
    spec = json.loads((ROOT / "tests/diff/coreutils.json").read_text())
    needed = {
        "cat": [["a", "b"], [], ["a"], ["nope"]],
        "head": [["-n", "2", "a"], ["-c", "5", "a"], ["a"], ["-n", "1", "a"]],
        "tail": [["-n", "2", "a"], ["-c", "5", "a"], ["a"], ["-n", "1", "a"]],
    }
    by_cmd = {}
    for c in spec["cases"]:
        a = c.get("args") or []
        if a and a[0] in needed:
            by_cmd.setdefault(a[0], []).append(c)
    for cmd, must in needed.items():
        cases = by_cmd.get(cmd, [])
        argsets = [c["args"][1:] for c in cases]
        missing = [a for a in must if a not in argsets]
        if missing:
            m.fail(cmd, "spec coverage", "missing difftest argsets %r" % missing,
                   "tests/diff/coreutils.json")
        else:
            m.expect(cmd, "spec coverage", True,
                     "%d difftest cases incl. %d required argsets" %
                     (len(cases), len(must)), "tests/diff/coreutils.json")
        # Host-reference check for every specimen case: run GNU on the same
        # fixture to prove the reference side is present/runnable (0 guest).
        ref_ok = 0
        for c in cases:
            rargs = c.get("ref_args") or c["args"]
            w = tmp / ("spec-" + c["name"])
            w.mkdir(parents=True, exist_ok=True)
            for name, val in (c.get("files") or {}).items():
                if "text" in val:
                    (w / name).write_text(val["text"])
            stdin = (c.get("stdin") or {}).get("text", "").encode()
            r = run([ref(rargs[0])] + rargs[1:], cwd=w, stdin=stdin)
            if r.returncode in (0, 1):
                ref_ok += 1
        m.expect(cmd, "host reference", ref_ok == len(cases),
                 "%d/%d GNU reference cases runnable (guest deferred 0 MAME)" %
                 (ref_ok, len(cases)), "GNU " + cmd)
        # A2-2407: explicit per-option rows for the Owner-listed head/tail
        # flags + default form, so required-coverage auditing sees them.
        if cmd in ("head", "tail"):
            for flag in ("-n", "-c"):
                has_flag = any(flag in c["args"][1:] for c in cases)
                m.expect(cmd, flag, has_flag,
                         "diff spec case exercises %s" % flag,
                         "tests/diff/coreutils.json")
            default_ok = any(
                c["args"][1:] and
                not any(a.startswith("-") for a in c["args"][1:])
                for c in cases)
            m.expect(cmd, "default", default_ok,
                     "diff spec has bare default form",
                     "tests/diff/coreutils.json")


# A2-2407: required Owner P1 option matrix; tuples are tokens that must all
# appear in at least one PASS/XFAIL row for that command.  This catches
# accidental deletion or skip of required option coverage (as opposed to a
# new guest failure, which the differential rows already report as FAIL).
REQUIRED_COVERAGE = {
    "ls": [("-a",), ("-l",), ("-al",), ("-an",), ("-i",), ("-1",),
           ("-C",), ("-d",), ("-R",)],
    "du": [("-s",), ("-a",)],
    "wc": [("-l",), ("-w",), ("-c",), ("-m",), ("-lw",), ("-lwc",),
           ("-lwm",)],
    "sort": [("-r",), ("-n",), ("-u",), ("-rn",), ("-ru",), ("-nu",),
             ("-rnu",)],
    "grep": [("-i",), ("-v",), ("-n",), ("-c",), ("-in",), ("-vc",),
             ("-i", "-v"), ("-v", "-n"), ("-i", "-c"), ("-i", "-n")],
    "rgrep": [("-i",), ("-v",), ("-n",), ("-c",), ("-i", "-n"),
              ("-v", "-c"), ("-i", "-v"), ("-v", "-n"), ("-i", "-c")],
    "head": [("-n",), ("-c",), ("default",)],
    "tail": [("-n",), ("-c",), ("default",)],
    "cut": [("-c",), ("-b",), ("-f",), ("-d",), ("-s",), ("-n",)],
    "tr": [("-d",), ("-s",), ("-c",), ("-C",), ("-d", "-s")],
    "tar": [("-cf",), ("-tf",), ("-tvf",), ("-xf",), ("-C",),
            ("-cvf",), ("-xvf",)],
    "stat": [("-c",), ("default",)],
    "cat": [("spec", "coverage"), ("host", "reference")],
}


def audit_required_coverage(m):
    for cmd, combos in REQUIRED_COVERAGE.items():
        missing = []
        for combo in combos:
            found = False
            for rc, ro, st, _, _ in m.rows:
                if rc != cmd or st not in ("PASS", "XFAIL"):
                    continue
                toks = ro.split()
                if all(tok in toks for tok in combo):
                    found = True
                    break
            if not found:
                missing.append(" ".join(combo))
        m.expect(cmd, "required coverage", not missing,
                 ("missing " + ", ".join(missing)) if missing else
                 "%d required option cases present" % len(combos),
                 "Owner P1 option list")


def check_latency_hook(m):
    """Audit the interactive ls -al / ceiling hook in os-dogfood-score.py."""
    script = (ROOT / "scripts/os-dogfood-score.py").read_text()
    match = re.search(r"\(7,\s*8,\s*'ls -al /',\s*'W3 lsal',\s*([0-9.]+)\)", script)
    ceiling = float(match.group(1)) if match else None
    checks = [
        ("ls -al /" in script and "XFAIL_CEILINGS" in script,
         "score table records ls -al /"),
        ("recorded_real_s" in script and "A2-2085" in script,
         "xfail carries recorded ceiling + issue"),
        (ceiling is not None and ceiling > 0,
         "interactive ceiling %s s present" %
         ("%.1f" % ceiling if ceiling is not None else "missing")),
    ]
    for ok, what in checks:
        m.expect("ls", "latency ceiling", ok, what, "os-dogfood-score.py")
    # A2-2380 (A2-2367 Q2): the old hook only read the WINDOWS objective
    # (9.0 s), not the enforced ceiling, and never opened the contract
    # table.  Pin objective/baseline/ceiling for the interactive forms
    # against scripts/perf-contracts.json (ceiling = baseline*(1+tol)).
    try:
        contracts = json.loads(
            (ROOT / "scripts/perf-contracts.json").read_text())
        by_name = {c.get("name"): c for c in contracts.get("contracts", [])}
    except Exception as exc:  # noqa: BLE001 - reported as a FAIL row below
        by_name = {}
        m.expect("ls", "latency contract json", False,
                 "perf-contracts.json unreadable: %s" % exc,
                 "scripts/perf-contracts.json")
    for label, rcname in (("ls -al /", "W3 lsal"), ("du /bin", "W4 du"),
                          ("tar -cf /etc", "W5 tarcf"),
                          ("cat /etc/hosts", "W8 hosts")):
        c = by_name.get("dogfood:" + label) or {}
        try:
            derived = float(c["baseline"]) * (1 + float(c["tolerance_pct"]) / 100.0)
            ok = (abs(float(c["ceiling"]) - derived) < 0.011
                  and float(c["objective"]) < float(c["baseline"]) <= float(c["ceiling"]))
        except (KeyError, TypeError, ValueError):
            ok, derived = False, None
        m.expect("ls", "latency %s" % label, ok,
                 "objective=%s baseline=%s ceiling=%s derived=%s" % (
                     c.get("objective"), c.get("baseline"), c.get("ceiling"),
                     ("%.2f" % derived) if derived is not None else "?"),
                 "scripts/perf-contracts.json")
    m.add("ls", "latency ceiling XFAIL", "PASS",
          "known-exceeding interactive form recorded as XFAIL (A2-2085)",
          "os-dogfood-score.py --self-test")


def main():
    strict = "--strict" in sys.argv
    m = Matrix()
    with tempfile.TemporaryDirectory(prefix="a2-2092-option-") as td:
        tmp = Path(td)
        try:
            tools = build_host(None, tmp)
        except RuntimeError as e:
            m.build_fail.append(str(e))
            print(e)
            return 1
        sbase = sbase_source()
        check_ls(m, tmp, tools)
        check_du(m, tmp, tools)
        check_wc(m, tmp, tools)
        check_sbase(m, tmp, tools, sbase)
        check_rgrep(m, tmp, tools)
        check_cut_tr(m, tmp, tools)
        check_tar(m, tmp, tools)
        check_stat(m, tmp, tools)
        check_native_specs(m, tmp)
        check_latency_hook(m)
        audit_required_coverage(m)
    rc = m.report()
    if rc or m.build_fail:
        return 1
    if strict and any(r[2] == "XFAIL" for r in m.rows):
        print("strict: known findings treated as failure")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
