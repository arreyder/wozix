#!/usr/bin/env python3
"""A2-3035: shipped 65C02 /bin/{find,xargs,which,env} differential sim suite.

The suite boots the real maux direct-workstation card under os/maux/a2boot/test/sim
(vrEmu6502) and drives the shipped /bin binaries from msh with fixed fixtures.
Every case checks raw stdout, raw stderr (separate guest files), and the exit
status; Apple II high-bit text and CR ($8D) line endings are asserted byte for
byte.  Nothing is normalized except the optional structural checks for find
sets (which still require high-bit CR-terminated lines).

Provenance: the four binaries are extracted from the workstation HDV via
build/tools/a2minix and, when the build tree is present, cross-checked against
the patched maux / llvm-mos build outputs.  Missing card/emulator/toolchain is
a setup failure (rc 2), never a silent pass: by default this script requires
the staged workstation HDV and runs the 65C02 binary sim cases.  The explicit
--cardless-structural-only flag (used by --host-only and by pre-card
host-scripts) runs only tracked structural/wiring/fixture invariants, with
0 binary cases, no compilation and no boots.

Pinned known gaps (XFAIL): xargs only treats high-bit CR ($8D) as a token
delimiter, so low LF/CRLF input is not split; xargs' 255-byte token buffer
silently truncates longer tokens; xargs -s budgets only the STDIN-derived
argument bytes, excluding the utility name, initial arguments and terminating
NULs, so it batches or runs a utility where POSIX/GNU accounting needs more
than the -s limit and requires an error when the command cannot fit; env
resolves a bare utility using the inherited PATH rather than the PATH
assignment it is applying; xargs and env return 126 (cannot invoke/execute)
for a nonexistent absolute utility where the contract requires 127 (not
found); xargs accepts non-positive -n and -s values and runs the utility
where the contract requires an error.  Each pinned case asserts the exact
shipped bytes and prints XFAIL with the contract gap.  The 126/127 exit-status,
non-positive -n/-s, and -s accounting cases are follow-up candidates for
/bin/xargs and /bin/env (recorded here and in the PR body because the
repository has issues disabled).

Wait-status note for xargs_rc130: maux SC_WAIT returns a single legacy status
byte where signal death is 0x80|signo, so a plain `exit 130` has the same
bit-7 shape as SIGINT (130) and xargs.s folds any bit-7 status into its fatal
rc 124 abort.  POSIX requires that abort only for exit 255 or termination by
a signal; xargs_rc130 documents this wait-status ABI limitation rather than a
conformant strict PASS.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PREFIX = "/root/a3035"
CR = b"\x8d"
HSP = b"\xa0"
LF = b"\x0a"

CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)

# Controlled clock and fixture mtimes for the find -newer/-mtime positive
# controls: 2026-01-01 12:00:00 UTC.  Each timed case runs /bin/settime first,
# so the calendar-day ages are deterministic (0, 1, 7, and 10 days).
TIMED_EPOCH = 1767268800
TIMED_FILES = (
    ("old.txt", TIMED_EPOCH - 10 * 86400),
    ("week.txt", TIMED_EPOCH - 7 * 86400),
    ("yest.txt", TIMED_EPOCH - 1 * 86400),
    ("today.txt", TIMED_EPOCH - 3600),
)


def hb(s):
    """Apple II high-bit (negative ASCII) spelling of a text string."""
    return bytes((ord(c) | 0x80) for c in s)


def hcr(lines):
    """High-bit lines each terminated by guest CR."""
    return b"".join(hb(x) + CR for x in lines)


def echo_groups(groups):
    """Raw `echo` output for groups of args: high-bit spaces and CR lines."""
    return b"".join(HSP.join(g) + CR for g in groups)


def hgroups(groups):
    return echo_groups([[hb(x) for x in g] for g in groups])


def find_usage():
    return hcr([
        "usage: find PATH [expression]",
        "  ! expr | expr -a expr | expr -o expr | ( expr )",
        "  -name PAT -type f|d -path PAT -print",
        "  -prune -newer FILE -mtime +-N -size +-N[c]",
        "  -links +-N -xdev -nouser -nogroup",
        "  -exec CMD ... ;",
    ])


FIND_USAGE = find_usage()
XARGS_USAGE = hb("usage: xargs [-n num] [-s size] [-t]") + CR
ENV_USAGE = hb("usage: env [-i] [name=value ...] [utility [argument...]]") + CR
WHICH_USAGE = hb("usage: which name...") + CR


class Case:
    __slots__ = ("name", "cmd", "out", "err", "rc", "cwd", "xfail",
                 "set_paths", "postorder_root")

    def __init__(self, name, cmd, out=b"", err=b"", rc=0, cwd=None,
                 xfail=None, set_paths=None, postorder_root=None):
        name = name.lower()
        if len(name) > 24 or not re.fullmatch(r"[a-z0-9_]+", name):
            raise ValueError("bad case name: %r" % name)
        self.name = name
        self.cmd = cmd
        self.out = out
        self.err = err
        self.rc = rc
        self.cwd = cwd
        self.xfail = xfail
        self.set_paths = set_paths
        self.postorder_root = postorder_root


def split_dirs(total, ch):
    """Split a total component-character budget into <=28 char components."""
    if total < 1:
        raise ValueError("non-positive path budget")
    parts = []
    while total > 28:
        parts.append(ch * 28)
        total -= 29  # 28 chars plus '/'
    if total > 0:
        parts.append(ch * total)
    return "/".join(parts)


def make_paths():
    d = {}
    d["WH"] = WH = PREFIX + "/wh"
    d["BIN1"] = WH + "/bin1"
    d["BIN2"] = WH + "/bin2"
    d["F"] = F = PREFIX + "/find"
    d["TREE"] = TREE = F + "/tree"
    d["X"] = X = PREFIX + "/x"
    d["ENV"] = ENV = PREFIX + "/env"
    d["O"] = PREFIX + "/o"
    # Candidate pathname of exactly 63 chars (within the kernel's 64-byte
    # pathname buffer) and one of 95 chars (beyond it).
    lp_base = WH + "/lp/"
    lp_dirs = split_dirs(63 - len(lp_base) - len("/t"), "A")
    d["LP_DIR"] = LP_DIR = lp_base + lp_dirs
    d["LP_CAND"] = LP_DIR + "/t"
    if len(d["LP_CAND"]) != 63:
        raise ValueError("LP candidate length %d" % len(d["LP_CAND"]))
    ov_base = WH + "/ov/"
    ov_dirs = split_dirs(95 - len(ov_base) - len("/t"), "C")
    d["OV_DIR"] = OV_DIR = ov_base + ov_dirs
    d["OV_CAND"] = OV_DIR + "/t"
    if len(d["OV_CAND"]) != 95:
        raise ValueError("OV candidate length %d" % len(d["OV_CAND"]))
    d["DEEP_A"] = "A" * 28
    d["DEEP_B"] = "B" * 28
    d["LONG_A"] = F + "/long/" + d["DEEP_A"]
    d["LONG_B"] = d["LONG_A"] + "/" + d["DEEP_B"]
    return d


def fixture_files(paths, echo_data):
    """Return [(guest-rel, mode, bytes)] for the staged /root/a3035 tree."""
    files = []
    dirs = []

    def add(rel, data, mode=0o644):
        files.append((rel, mode, data))

    def d(rel):
        dirs.append(rel)

    # -- find tree ---------------------------------------------------------
    for rel, data in (
        ("find/tree/a.txt", b"alpha\n"),
        ("find/tree/b.dat", b"beta\n12345"),
        ("find/tree/big600", b"x" * 600),
        ("find/tree/empty", b""),
        ("find/tree/space name.txt", b"space\n"),
        ("find/tree/d1/c.txt", b"deep c\n"),
        ("find/tree/d1/d2/deep.txt", b"deep\n"),
    ):
        add(rel, data)
    for rel in ("find/tree/dir.d", "find/emptydir"):
        d(rel)
    deep = "find/deep"
    d(deep)
    cur = deep
    for i in range(1, 11):
        cur += "/d%d" % i
        d(cur)
    add(cur + "/leaf", b"leaf\n")
    add("find/long/" + paths["DEEP_A"] + "/" + paths["DEEP_B"] + "/leaf",
        b"leaf\n")

    # -- which fixtures ----------------------------------------------------
    BIN1_REL = "wh/bin1"
    BIN2_REL = "wh/bin2"
    d(BIN1_REL)
    d(BIN1_REL + "/subdir")
    d(BIN2_REL)
    add(BIN1_REL + "/tool", b"tool\n", 0o755)
    add(BIN1_REL + "/noexec", b"noexec\n", 0o644)
    add(BIN1_REL + "/other", b"other\n", 0o711)
    add(BIN1_REL + "/weird", b"weird\n", 0o655)
    add(BIN1_REL + "/realtool", echo_data, 0o755)
    add(BIN2_REL + "/tool", b"tool2\n", 0o755)
    add(BIN2_REL + "/tool2", b"tool2\n", 0o755)
    add(BIN2_REL + "/only2", b"only2\n", 0o755)
    for key, mode_rel in (("LP_DIR", "lp"), ("OV_DIR", "ov")):
        guest = paths[key] + "/t"
        if not guest.startswith(PREFIX + "/"):
            raise ValueError(guest)
        add(guest[len(PREFIX) + 1:], b"long\n", 0o755)

    # -- xargs fixtures ----------------------------------------------------
    def xput(name, data):
        add("x/" + name, data)

    xput("in_cr", hcr(["a", "b", "c"]))
    xput("in_space", hcr(["a b", "c"]))
    xput("in_quotes", hb("'a b' \"c d\" e\\ f") + CR)
    xput("in_dq", hb('"a b" c') + CR)
    xput("in_tabs", hb("a\tb") + CR + hb("c") + CR)
    xput("in_bs", hb("a\\ b") + CR)
    xput("in_noeol", hb("a") + CR + hb("b"))
    xput("in_lf", b"a b\nc\n")
    xput("in_crlf", b"a b\r\nc\r\n")
    xput("in_hicrlf", hb("a b") + CR + LF + hb("c") + CR + LF)
    xput("in_nul", b"a\x00b c\x00\x00d\x00")
    xput("in_nul_i", b"  a b  \x00c\x00\x00")
    xput("in_long255", hb("A" * 255) + CR + hb("z") + CR)
    xput("in_long256", hb("A" * 256) + CR + hb("z") + CR)
    xput("in_iinput", hb("  a   b  ") + CR + hb("\t c \t") + CR)
    xput("in_blank", hcr(["", "a", "", "b", ""]))
    xput("in_onlyblank", hcr(["", "   ", ""]))
    xput("in_zero", b"")
    xput("in_ascii_low", b"a\x8db\x8dc\x8d")
    xput("in_130", hcr(["t%03d" % i for i in range(1, 131)]))
    xput("in_many", hcr(["t%02d" % i for i in range(1, 13)]))
    xput("in_eof", hcr(["a", "STOP", "b"]))
    xput("in_lines5", hcr(["l1", "l2", "l3", "l4", "l5"]))
    xput("in_unmatched", hb("'abc") + CR)
    xput("in_unmatched_dq", hb('"abc') + CR)
    xput("in_bs_eof", hb("a\\"))
    xput("in_one", hcr(["only"]))

    # -- env fixtures ------------------------------------------------------
    add("env/tok31", hcr(["a"] * 31))
    add("env/tok32", hcr(["a"] * 32))
    add("env/assign48", hcr(["V%02d=1" % i for i in range(1, 49)]))
    add("env/assign49", hcr(["V%02d=1" % i for i in range(1, 50)]))
    d("o")
    return files, dirs


def build_fixture_host(work, paths, echo_data):
    files, dirs = fixture_files(paths, echo_data)
    root = work / "fixtures"
    root.mkdir()
    for rel in dirs:
        (root / rel).mkdir(parents=True, exist_ok=True)
    for rel, mode, data in files:
        p = root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        os.chmod(p, mode)
    for p in [root] + list(root.rglob("*")):
        if p.is_dir():
            os.chmod(p, 0o755)
    return root


def build_find_cases(paths):
    F = paths["F"]
    TREE = paths["TREE"]
    T = lambda rel: TREE + "/" + rel  # noqa: E731
    TXT = [T("a.txt"), T("d1/c.txt"), T("d1/d2/deep.txt"),
           T("space name.txt")]
    FILES = [T("a.txt"), T("b.dat"), T("big600"), T("d1/c.txt"),
             T("d1/d2/deep.txt"), T("empty"), T("space name.txt")]
    DIRS = [TREE, T("d1"), T("d1/d2"), T("dir.d")]
    ALL = FILES + DIRS
    cases = []

    def add(name, cmd, **kw):
        cases.append(Case(name, cmd, **kw))

    def add_set(name, cmd, expected, **kw):
        cases.append(Case(name, cmd, set_paths=expected, **kw))

    def add_usage(name, cmd):
        add(name, cmd, err=FIND_USAGE, rc=2)

    add_usage("find_noargs", "/bin/find")
    add_set("find_tree", "/bin/find " + TREE, ALL)
    add_set("find_tree_file", "/bin/find " + T("a.txt"), [T("a.txt")])
    add_set("find_tree_dot", "/bin/find .",
            [".", "./d1", "./d1/d2", "./d1/d2/deep.txt", "./d1/c.txt",
             "./dir.d", "./a.txt", "./b.dat", "./empty", "./big600",
             "./space name.txt"], cwd=TREE)
    add_set("find_name_txt", "/bin/find %s -name '*.txt'" % TREE, TXT)
    add_set("find_name_q", "/bin/find %s -name '?.txt'" % TREE,
            [T("a.txt"), T("d1/c.txt")])
    add_set("find_name_space", "/bin/find %s -name 'space name.txt'" % TREE,
            [T("space name.txt")])
    add_set("find_name_nomatch", "/bin/find %s -name '*.zzz'" % TREE, [])
    add_set("find_type_f", "/bin/find %s -type f" % TREE, FILES)
    add_set("find_type_d", "/bin/find %s -type d" % TREE, DIRS)
    add_usage("find_type_bad", "/bin/find %s -type x" % TREE)
    add_set("find_path_d1", "/bin/find %s -path '*/d1/*'" % TREE,
            [T("d1/d2"), T("d1/d2/deep.txt"), T("d1/c.txt")])
    add_set("find_path_exact",
            "/bin/find %s -path '%s'" % (TREE, T("a.txt")), [T("a.txt")])
    add_set("find_size_0c", "/bin/find %s -type f -size 0c" % TREE,
            [T("empty")])
    add_set("find_size_p0c", "/bin/find %s -type f -size +0c" % TREE,
            [T("a.txt"), T("b.dat"), T("big600"), T("d1/c.txt"),
             T("d1/d2/deep.txt"), T("space name.txt")])
    add_set("find_size_m1c", "/bin/find %s -type f -size -1c" % TREE,
            [T("empty")])
    add_set("find_size_1", "/bin/find %s -type f -size 1" % TREE,
            [T("a.txt"), T("b.dat"), T("d1/c.txt"), T("d1/d2/deep.txt"),
             T("space name.txt")])
    add_set("find_size_2", "/bin/find %s -type f -size 2" % TREE,
            [T("big600")])
    add_set("find_size_600c", "/bin/find %s -type f -size 600c" % TREE,
            [T("big600")])
    add_set("find_size_p512c", "/bin/find %s -type f -size +512c" % TREE,
            [T("big600")])
    add_usage("find_size_bad", "/bin/find %s -size x" % TREE)
    add_set("find_links_1", "/bin/find %s -name '*.txt' -links 1" % TREE, TXT)
    add_set("find_links_2", "/bin/find %s -name '*.txt' -links 2" % TREE, [])
    add_usage("find_links_bad", "/bin/find %s -links x" % TREE)
    add_set("find_nouser", "/bin/find %s -nouser -name a.txt" % TREE,
            [T("a.txt")])
    add_set("find_nogroup", "/bin/find %s -nogroup -name a.txt" % TREE,
            [T("a.txt")])
    add_set("find_xdev", "/bin/find %s -xdev -name a.txt" % TREE,
            [T("a.txt")])
    add_set("find_newer_self", "/bin/find %s -newer %s" % (TREE, T("a.txt")),
            [])
    add("find_newer_missing",
        "/bin/find %s -newer %s" % (TREE, T("nope")),
        err=hcr(["find: %s: cannot access" % T("nope")]), rc=1)
    for nm, arg in (("0", "0"), ("p0", "+0"), ("m0", "-0")):
        add_set("find_mtime_" + nm, "/bin/find %s -mtime %s" % (TREE, arg), [])
    add_usage("find_mtime_bad", "/bin/find %s -mtime x" % TREE)
    add_set("find_and", "/bin/find %s -type f -a -name '*.txt'" % TREE, TXT)
    add_set("find_or", "/bin/find %s -name '*.txt' -o -name '*.dat'" % TREE,
            TXT + [T("b.dat")])
    add_set("find_not", "/bin/find %s ! -name '*.txt'" % TREE,
            [p for p in ALL if p not in TXT])
    add_set("find_parens",
            "/bin/find %s '(' -name '*.txt' -o -name '*.dat' ')' -type f"
            % TREE, TXT + [T("b.dat")])
    add_set("find_prec",
            "/bin/find %s -name a.txt -o -name b.dat -a -type d" % TREE,
            [T("a.txt")])
    add_set("find_nested_parens",
            "/bin/find %s '(' '(' '(' '(' -name a.txt ')' ')' ')' ')'" % TREE,
            [T("a.txt")])
    add_set("find_print_explicit",
            "/bin/find %s -name '*.dat' -print" % TREE, [T("b.dat")])
    add_set("find_prune", "/bin/find %s -name d1 -prune -o -print" % TREE,
            [p for p in ALL if p != T("d1") and
             not p.startswith(T("d1") + "/")])
    add_set("find_prune_root",
            "/bin/find %s -name tree -prune -o -print" % TREE, [])
    add_set("find_depth", "/bin/find %s -depth" % TREE, ALL,
            postorder_root=TREE)
    add_set("find_depth_name", "/bin/find %s -depth -name '*.txt'" % TREE,
            TXT)
    a = T("a.txt")
    add("find_exec_echo",
        "/bin/find %s -name a.txt -exec /bin/echo F '{}' ';'" % TREE,
        out=echo_groups([[hb("F"), hb(a)]]))
    add("find_exec_echo_path",
        "/bin/find %s -name a.txt -exec echo F '{}' ';'" % TREE,
        out=echo_groups([[hb("F"), hb(a)]]))
    add("find_exec_twice",
        "/bin/find %s -name a.txt -exec /bin/echo X '{}' Y '{}' ';'" % TREE,
        out=echo_groups([[hb("X"), hb(a), hb("Y"), hb(a)]]))
    add("find_exec_embed",
        "/bin/find %s -name a.txt -exec /bin/echo 'PRE{}POST' ';'" % TREE,
        out=hcr(["PRE{}POST"]))
    add("find_exec_false",
        "/bin/find %s -name a.txt -exec /bin/false '{}' ';'" % TREE)
    add("find_exec_false_print",
        "/bin/find %s -name a.txt -exec /bin/false '{}' ';' -print" % TREE)
    add("find_exec_true_print",
        "/bin/find %s -name a.txt -exec /bin/true '{}' ';' -print" % TREE,
        out=hcr([a]))
    add("find_exec_missing",
        "/bin/find %s -name a.txt -exec no-such-cmd '{}' ';'" % TREE,
        err=hcr(["find: no-such-cmd: exec failed"]), rc=1)
    add_usage("find_exec_nosemi",
              "/bin/find %s -name a.txt -exec /bin/echo '{}'" % TREE)
    add("find_exec_nocmd",
        "/bin/find %s -name a.txt -exec ';'" % TREE,
        err=hcr(["find: : exec failed"]), rc=1)
    add_usage("find_exec_4",
              "/bin/find %s -exec /bin/true ';' -exec /bin/true ';' "
              "-exec /bin/true ';' -exec /bin/true ';'" % TREE)
    add("find_ok",
        "/bin/find %s -name a.txt -ok /bin/echo '{}' ';'" % TREE,
        err=hb("< /bin/echo ... " + a + " > ? "))
    for nm, opt in (("perm", "-perm 0644"), ("user", "-user root"),
                    ("group", "-group root"), ("badprimary", "-bogus")):
        add_usage("find_" + nm, "/bin/find %s %s" % (TREE, opt))
    for nm, tail in (
        ("name_missing", "-name"), ("type_missing", "-type"),
        ("size_missing", "-size"), ("unclosed", "'(' -name a.txt"),
        ("unopened", "-name a.txt ')'"), ("lone_not", "!"),
        ("trailing_and", "-name a.txt -a"),
        ("trailing_or", "-name a.txt -o"),
        ("semicolon_absent", "-name a.txt -exec"),
    ):
        add_usage("find_" + nm, "/bin/find %s %s" % (TREE, tail))
    deep_paths = [F + "/deep"]
    cur = F + "/deep"
    for i in range(1, 10):
        cur += "/d%d" % i
        deep_paths.append(cur)
    add_set("find_deep", "/bin/find %s/deep" % F, deep_paths,
            err=hcr(["find: max depth exceeded"]), rc=2)
    add_set("find_long", "/bin/find %s/long" % F,
            [F + "/long", paths["LONG_A"]],
            err=hcr(["find: %s: pathname too long" % paths["LONG_B"]]), rc=1)
    add_set("find_empty_dir", "/bin/find %s/emptydir" % F,
            [F + "/emptydir"])
    add("find_missing_root", "/bin/find %s/nope" % F,
        err=hcr(["find: %s: cannot access" % (F + "/nope")]), rc=1)
    add_usage("find_root_file_bad_expr",
              "/bin/find %s -bogus" % T("a.txt"))
    # EVID-03: positive controls for -newer and -mtime.  These run last in
    # the find stage so the earlier clockless -mtime cases (above) still see
    # an unset clock; each case sets the same fixed clock explicitly.
    TIMED = F + "/timed"
    TT = lambda rel: TIMED + "/" + rel  # noqa: E731

    def add_timed(name, expr, expected):
        add_set(name, "/bin/settime %d; /bin/find %s -type f %s" % (
            TIMED_EPOCH, TIMED, expr), expected)

    add_timed("find_newer_timed", "-newer %s" % TT("old.txt"),
              [TT("week.txt"), TT("yest.txt"), TT("today.txt")])
    add_timed("find_newer_latest", "-newer %s" % TT("today.txt"), [])
    add_timed("find_mtime_today", "-mtime 0", [TT("today.txt")])
    add_timed("find_mtime_p0_timed", "-mtime +0",
              [TT("old.txt"), TT("week.txt"), TT("yest.txt")])
    add_timed("find_mtime_m1_timed", "-mtime -1", [TT("today.txt")])
    add_timed("find_mtime_1_timed", "-mtime 1", [TT("yest.txt")])
    add_timed("find_mtime_p7_timed", "-mtime +7", [TT("old.txt")])
    add_timed("find_mtime_m10_timed", "-mtime -10",
              [TT("week.txt"), TT("yest.txt"), TT("today.txt")])
    return cases


def build_xargs_cases(paths):
    X = paths["X"]
    x = lambda n: X + "/" + n  # noqa: E731
    cases = []

    def add(name, cmd, **kw):
        cases.append(Case(name, cmd, **kw))

    def add_groups(name, cmd, groups, **kw):
        add(name, cmd, out=hgroups(groups), **kw)

    add_groups("xargs_noargs", "/bin/xargs < %s" % x("in_cr"),
               [["a", "b", "c"]])
    add_groups("xargs_pipe", "cat %s | /bin/xargs echo" % x("in_cr"),
               [["a", "b", "c"]])
    add_groups("xargs_n1", "/bin/xargs -n 1 echo < %s" % x("in_cr"),
               [["a"], ["b"], ["c"]])
    add_groups("xargs_n2", "/bin/xargs -n 2 echo < %s" % x("in_cr"),
               [["a", "b"], ["c"]])
    add_groups("xargs_n2_att", "/bin/xargs -n2 echo < %s" % x("in_cr"),
               [["a", "b"], ["c"]])
    add_groups("xargs_n0", "/bin/xargs -n 0 echo < %s" % x("in_cr"),
               [["a"], ["b"], ["c"]],
               xfail="xargs accepts -n 0 and falls back to default batching; "
                     "contract requires a positive -n (usage error)")
    for nm, tail in (("nbad", "-n x echo"), ("nmissing", "-n"),
                     ("sbad", "-s x echo"), ("smissing", "-s"),
                     ("l0", "-L 0 echo"), ("lmissing", "-L"),
                     ("imissing", "-I"), ("bad_opt", "-q echo"),
                     ("x", "-x echo"), ("z", "-Z echo"),
                     ("p", "-P 2 echo")):
        add("xargs_usage_" + nm, "/bin/xargs %s < %s" % (tail, x("in_cr")),
            err=XARGS_USAGE, rc=1)
    add_groups("xargs_s10", "/bin/xargs -s 10 echo < %s" % x("in_cr"),
               [["a", "b", "c"]],
               xfail="xargs -s 10 budgets only STDIN token bytes (a+b+c = 6) "
                     "and omits the utility name, initial arguments and "
                     "terminating NULs; POSIX/GNU count 'echo\\0a\\0b\\0c\\0' "
                     "= 11 B > 10, so the command cannot fit and must error "
                     "or run a smaller batch")
    for nm, val in (("s2", "2"), ("s1", "1"), ("s0", "0")):
        add_groups("xargs_" + nm,
                   "/bin/xargs -s %s echo < %s" % (val, x("in_cr")),
                   [["a"], ["b"], ["c"]],
                   xfail="xargs accepts -s %s (non-positive) and runs one "
                         "token per batch; contract requires positive -s "
                         "and an error when the command cannot fit" % val)
    add_groups("xargs_t", "/bin/xargs -t echo < %s" % x("in_cr"),
               [["a", "b", "c"]])
    cases[-1].err = hcr(["echo a b c"])
    add_groups("xargs_t_att", "/bin/xargs -tn1 echo < %s" % x("in_cr"),
               [["a"], ["b"], ["c"]])
    cases[-1].err = hcr(["echo a", "echo b", "echo c"])
    add_groups("xargs_tr", "/bin/xargs -tr echo < %s" % x("in_cr"),
               [["a", "b", "c"]])
    cases[-1].err = hcr(["echo a b c"])
    add("xargs_I", "/bin/xargs -I {} echo '<{}>' < %s" % x("in_cr"),
        out=hcr(["<a>", "<b>", "<c>"]))
    add("xargs_I_att", "/bin/xargs -I{} echo '<{}>' < %s" % x("in_cr"),
        out=hcr(["<a>", "<b>", "<c>"]))
    add("xargs_I_space", "/bin/xargs -I {} echo '<{}>' < %s" % x("in_space"),
        out=hcr(["<a b>", "<c>"]))
    add("xargs_I_lines",
        "/bin/xargs -I {} echo '[{}]' < %s" % x("in_iinput"),
        out=hcr(["[a   b  ]", "[c \t]"]))
    add("xargs_I_lines5",
        "/bin/xargs -I X echo A X B X < %s" % x("in_lines5"),
        out=hcr(["A l1 B l1", "A l2 B l2", "A l3 B l3", "A l4 B l4",
                 "A l5 B l5"]))
    add("xargs_I_blank",
        "/bin/xargs -I {} echo '<{}>' < %s" % x("in_blank"),
        out=hcr(["<a>", "<b>"]))
    add("xargs_I_onlyblank",
        "/bin/xargs -I {} echo '<{}>' < %s" % x("in_onlyblank"))
    add("xargs_I_dis_n",
        "/bin/xargs -n 1 -I {} echo '<{}>' < %s" % x("in_cr"),
        out=hcr(["<a>", "<b>", "<c>"]))
    add("xargs_I_no_match",
        "/bin/xargs -I Q echo fixed < %s" % x("in_lines5"),
        out=hcr(["fixed"] * 5))
    add("xargs_I_empty_repl",
        "/bin/xargs -I '' echo '<{}>' < %s" % x("in_cr"),
        out=hcr(["<{}>"] * 3))
    add("xargs_I_longrepl",
        "/bin/xargs -I ABCD echo ABCD < %s" % x("in_lines5"),
        out=hcr(["l1", "l2", "l3", "l4", "l5"]))
    add("xargs_I_nomatch",
        "/bin/xargs -I {} echo < %s" % x("in_lines5"),
        out=hcr(["", "", "", "", ""]))
    add("xargs_0", "/bin/xargs -0 echo < %s" % x("in_nul"),
        out=echo_groups([[b"a", b"b c", b"d"]]))
    add("xargs_0_n1", "/bin/xargs -0 -n 1 echo < %s" % x("in_nul"),
        out=echo_groups([[b"a"], [b"b c"], [b"d"]]))
    add("xargs_0_i", "/bin/xargs -0 -I {} echo '<{}>' < %s" % x("in_nul_i"),
        out=hb("<") + b"  a b  " + hb(">") + CR +
            hb("<") + b"c" + hb(">") + CR)
    add("xargs_0_empty", "/bin/xargs -0 echo < %s" % x("in_onlyblank"),
        out=CR + HSP * 3 + CR + CR + CR)
    add("xargs_E", "/bin/xargs -E STOP echo < %s" % x("in_eof"),
        out=hcr(["a"]))
    add("xargs_E_att", "/bin/xargs -ESTOP echo < %s" % x("in_eof"),
        out=hcr(["a"]))
    add("xargs_E_empty", "/bin/xargs -E '' echo < %s" % x("in_eof"),
        out=hcr(["a STOP b"]))
    add("xargs_E_fixed",
        "/bin/xargs -E STOP echo fixed < %s" % x("in_eof"),
        out=hcr(["fixed a"]))
    add("xargs_E_no_match",
        "/bin/xargs -E X echo < %s" % x("in_cr"),
        out=hcr(["a b c"]))
    add_groups("xargs_L2", "/bin/xargs -L 2 echo < %s" % x("in_lines5"),
               [["l1", "l2"], ["l3", "l4"], ["l5"]])
    add_groups("xargs_L1", "/bin/xargs -L 1 echo < %s" % x("in_lines5"),
               [["l1"], ["l2"], ["l3"], ["l4"], ["l5"]])
    add_groups("xargs_L3", "/bin/xargs -L 3 echo < %s" % x("in_lines5"),
               [["l1", "l2", "l3"], ["l4", "l5"]])
    add_groups("xargs_L_and_n",
               "/bin/xargs -L 2 -n 1 echo < %s" % x("in_lines5"),
               [["l1"], ["l2"], ["l3"], ["l4"], ["l5"]])
    add_groups("xargs_n_and_L",
               "/bin/xargs -n 1 -L 2 echo < %s" % x("in_lines5"),
               [["l1"], ["l2"], ["l3"], ["l4"], ["l5"]])
    add("xargs_p", "/bin/xargs -p echo < %s" % x("in_cr"),
        err=hb("echo a b c?..."))
    add("xargs_p_I",
        "/bin/xargs -p -I {} echo '<{}>' < %s" % x("in_lines5"),
        err=b"".join(hb("echo <l%d>?..." % i) for i in range(1, 6)))
    add("xargs_r", "/bin/xargs -r echo < %s" % x("in_zero"))
    add_groups("xargs_dashdash", "/bin/xargs -- echo < %s" % x("in_cr"),
               [["a", "b", "c"]])
    add_groups("xargs_quotes",
               "/bin/xargs -n 1 echo < %s" % x("in_quotes"),
               [["a b"], ["c d"], ["e f"]])
    add_groups("xargs_dq", "/bin/xargs -n 1 echo < %s" % x("in_dq"),
               [["a b"], ["c"]])
    add_groups("xargs_tabs", "/bin/xargs -n 1 echo < %s" % x("in_tabs"),
               [["a"], ["b"], ["c"]])
    add("xargs_bs", "/bin/xargs -n 1 echo < %s" % x("in_bs"),
        out=hb("a b") + CR)
    add_groups("xargs_space", "/bin/xargs -n 1 echo < %s" % x("in_space"),
               [["a"], ["b"], ["c"]])
    add_groups("xargs_noeol", "/bin/xargs -n 1 echo < %s" % x("in_noeol"),
               [["a"], ["b"]])
    add("xargs_empty", "/bin/xargs echo < %s" % x("in_zero"))
    add("xargs_onlyblank",
        "/bin/xargs echo < %s" % x("in_onlyblank"))
    add("xargs_unmatched", "/bin/xargs echo < %s" % x("in_unmatched"),
        err=hcr(["xargs: unmatched quote"]), rc=1)
    add("xargs_unmatched_dq",
        "/bin/xargs echo < %s" % x("in_unmatched_dq"),
        err=hcr(["xargs: unmatched quote"]), rc=1)
    add_groups("xargs_bs_eof", "/bin/xargs echo < %s" % x("in_bs_eof"),
               [["a"]])
    add("xargs_ascii_cr",
        "/bin/xargs -n 1 echo < %s" % x("in_ascii_low"),
        out=echo_groups([[b"a"], [b"b"], [b"c"]]))
    add_groups("xargs_long255",
               "/bin/xargs -n 1 echo < %s" % x("in_long255"),
               [["A" * 255], ["z"]])
    add("xargs_long256",
        "/bin/xargs -n 1 echo < %s" % x("in_long256"),
        out=echo_groups([[hb("A" * 255)], [hb("z")]]),
        xfail="xargs TOKBUF=255 silently truncates a 256-byte token; "
              "contract requires no truncation")
    add("xargs_lf", "/bin/xargs -n 1 echo < %s" % x("in_lf"),
        out=b"a b\nc\n" + CR,
        xfail="low LF is not a token delimiter; contract splits lines")
    add("xargs_crlf", "/bin/xargs -n 1 echo < %s" % x("in_crlf"),
        out=b"a b\r\nc\r\n" + CR,
        xfail="low CRLF is not a token delimiter; contract splits lines")
    add("xargs_hicrlf", "/bin/xargs -n 1 echo < %s" % x("in_hicrlf"),
        out=b"\xe1" + CR + b"\xe2" + CR + LF + b"\xe3" + CR + LF + CR,
        xfail="low LF after guest CR stays inside the next token")
    add_groups("xargs_130_default",
               "/bin/xargs echo < %s" % x("in_130"),
               [["t%03d" % i for i in range(1, 127)],
                ["t127", "t128", "t129", "t130"]])
    for nm, opt in (("n127", "-n 127"), ("n128", "-n 128")):
        add_groups("xargs_130_" + nm,
                   "/bin/xargs %s echo < %s" % (opt, x("in_130")),
                   [["t%03d" % i for i in range(1, 127)],
                    ["t127", "t128", "t129", "t130"]])
    add_groups("xargs_s20",
               "/bin/xargs -s 20 echo < %s" % x("in_130"),
               [["t%03d" % i for i in range(j, j + 4)]
                for j in range(1, 129, 4)] +
               [["t129", "t130"]],
               xfail="xargs -s 20 budgets only STDIN token bytes (4 x 4 = 16) "
                     "and omits the utility name and NULs; POSIX/GNU count "
                     "'echo\\0' (5) + 4 x 'tNNN\\0' (20) = 25 B > 20, so "
                     "four tokens per batch is non-conformant")
    add_groups("xargs_s5", "/bin/xargs -s 5 echo < %s" % x("in_cr"),
               [["a", "b"], ["c"]],
               xfail="xargs -s 5 runs 'echo a b' although POSIX/GNU count "
                     "'echo\\0a\\0b\\0' = 9 B > 5; contract requires an error "
                     "when the command cannot fit")
    add_groups("xargs_s5_long",
               "/bin/xargs -s 5 echo < %s" % x("in_130"),
               [["t%03d" % i] for i in range(1, 131)],
               xfail="xargs -s 5 runs 'echo tNNN' although POSIX/GNU count "
                     "'echo\\0' (5) + 'tNNN\\0' (5) = 10 B > 5 for every "
                     "token; contract requires an error when the command "
                     "cannot fit")
    add_groups("xargs_s4_fixed",
               "/bin/xargs -s 4 echo fixed < %s" % x("in_one"),
               [["fixed", "only"]],
               xfail="xargs -s 4 runs 'echo fixed only' although POSIX/GNU "
                     "count 'echo\\0' (5) + 'fixed\\0' (6) + 'only\\0' (5) = "
                     "16 B > 4; contract requires an error when the command "
                     "cannot fit")
    add_groups("xargs_s100",
               "/bin/xargs -s 100 echo < %s" % x("in_many"),
               [["t%02d" % i for i in range(1, 13)]])
    add("xargs_true", "/bin/xargs /bin/true < %s" % x("in_cr"))
    add("xargs_false", "/bin/xargs /bin/false < %s" % x("in_cr"), rc=123)
    add_groups("xargs_abs_echo", "/bin/xargs /bin/echo hi < %s" % x("in_cr"),
               [["hi", "a", "b", "c"]])
    add("xargs_missing_rel",
        "/bin/xargs no-such-util-xyz < %s" % x("in_cr"),
        err=hcr(["xargs: no-such-util-xyz: No such file or directory"]),
        rc=127)
    add("xargs_missing_abs",
        "/bin/xargs /bin/no-such-util < %s" % x("in_cr"),
        err=hcr(["xargs: cannot invoke utility"]), rc=126,
        xfail="xargs returns 126 (cannot invoke utility) for a missing "
              "absolute utility; contract requires 127 (not found); "
              "follow-up to fix /bin/xargs")
    add("xargs_empty_util", "/bin/xargs '' < %s" % x("in_cr"),
        err=hcr(["xargs: cannot invoke utility"]), rc=126)
    add("xargs_sh_ok",
        "/bin/xargs /bin/sh -c 'echo ok' < %s" % x("in_cr"),
        out=hcr(["ok"]))
    add("xargs_rc3",
        "/bin/xargs /bin/sh -c 'exit 3' < %s" % x("in_cr"), rc=123)
    add("xargs_rc125",
        "/bin/xargs /bin/sh -c 'exit 125' < %s" % x("in_cr"), rc=123)
    add("xargs_rc126",
        "/bin/xargs /bin/sh -c 'exit 126' < %s" % x("in_cr"), rc=123)
    # maux SC_WAIT is one byte (signal death = 0x80|signo), so a plain
    # `exit 130` is indistinguishable from SIGINT (130) and xargs.s folds
    # any bit-7 status into fatal rc 124.  POSIX requires abort only for
    # exit 255 or signal termination; see module wait-status note.
    for nm, code in (("rc130", "130"), ("rc255", "255")):
        add("xargs_" + nm,
            "/bin/xargs /bin/sh -c 'exit %s' < %s" % (code, x("in_cr")),
            err=hcr(["xargs: utility exited abnormally; aborting"]), rc=124)
    add("xargs_t_empty", "/bin/xargs -t echo < %s" % x("in_zero"))
    add("xargs_t_false", "/bin/xargs -t /bin/false < %s" % x("in_cr"),
        err=hcr(["/bin/false a b c"]), rc=123)
    add("xargs_double_dash_util",
        "/bin/xargs -- /bin/echo hi < %s" % x("in_cr"),
        out=hcr(["hi a b c"]))
    add("xargs_util_starts_dash",
        "/bin/xargs -- -x < %s" % x("in_cr"),
        err=hcr(["xargs: -x: No such file or directory"]), rc=127)
    add("xargs_opt_order",
        "/bin/xargs echo -n 1 < %s" % x("in_cr"),
        out=hb("1") + HSP + hb("a") + HSP + hb("b") + HSP + hb("c"))
    return cases


def build_which_cases(paths):
    WH = paths["WH"]
    BIN1 = paths["BIN1"]
    BIN2 = paths["BIN2"]
    LP = paths["LP_DIR"]
    OV = paths["OV_DIR"]
    cases = []

    def add(name, cmd, **kw):
        cases.append(Case(name, cmd, **kw))

    add("which_noargs", "/bin/which", err=WHICH_USAGE, rc=2)
    add("which_abs_ls", "/bin/which /bin/ls", out=hcr(["/bin/ls"]))
    add("which_abs_tool", "/bin/which %s/tool" % BIN1,
        out=hcr([BIN1 + "/tool"]))
    add("which_abs_other", "/bin/which %s/other" % BIN1,
        out=hcr([BIN1 + "/other"]))
    for nm, domino in (("weird", "weird"), ("noexec", "noexec"),
                       ("dir", "subdir")):
        add("which_abs_" + nm, "/bin/which %s/%s" % (BIN1, domino), rc=1)
    add("which_path_tool", "PATH=%s /bin/which tool" % BIN1,
        out=hcr([BIN1 + "/tool"]))
    add("which_path_order", "PATH=%s:%s /bin/which tool" % (BIN1, BIN2),
        out=hcr([BIN1 + "/tool"]))
    add("which_path_order2", "PATH=%s:%s /bin/which tool" % (BIN2, BIN1),
        out=hcr([BIN2 + "/tool"]))
    add("which_missing_then_good",
        "PATH=/no/such:%s:%s /bin/which tool" % (BIN2, BIN1),
        out=hcr([BIN2 + "/tool"]))
    add("which_path_multi",
        "PATH=/bin:/usr/bin /bin/which cat", out=hcr(["/bin/cat"]))
    add("which_unset_path", "env -i /bin/which cat", out=hcr(["/bin/cat"]))
    add("which_empty_path", "env -i PATH= /bin/which cat",
        out=hcr(["/bin/cat"]))
    add("which_env_path_bin", "env -i PATH=/bin /bin/which cat",
        out=hcr(["/bin/cat"]))
    add("which_env_path_bin_tool", "env -i PATH=%s /bin/which tool" % BIN1,
        out=hcr([BIN1 + "/tool"]))
    add("which_missing_name", "PATH=%s /bin/which noexec" % BIN1, rc=1)
    add("which_weird_mode", "PATH=%s /bin/which other weird" % BIN1,
        out=hcr([BIN1 + "/other"]), rc=1)
    add("which_path_dir_match",
        "PATH=%s:%s /bin/which subdir tool" % (BIN1, BIN2),
        out=hcr([BIN1 + "/tool"]), rc=1)
    add("which_noexec_then_good",
        "PATH=%s:%s /bin/which noexec tool" % (BIN2, BIN1),
        out=hcr([BIN2 + "/tool"]), rc=1)
    add("which_mixed",
        "/bin/which /bin/ls /bin/no-such %s/tool" % BIN1,
        out=hcr(["/bin/ls", BIN1 + "/tool"]), rc=1)
    add("which_multi_dup", "/bin/which /bin/ls /bin/ls",
        out=hcr(["/bin/ls", "/bin/ls"]))
    add("which_dashx", "/bin/which -x", rc=1)
    add("which_dashdash", "/bin/which --", rc=1)
    add("which_empty_arg", "/bin/which ''", rc=1)
    add("which_notfound_abs", "/bin/which /bin/no-such", rc=1)
    add("which_dotrel", "/bin/which ./tool", cwd=BIN1,
        out=hcr(["./tool"]))
    add("which_trailing_slash",
        "PATH=%s /bin/which tool/" % BIN1, rc=1)
    add("which_empty_entry",
        "PATH=/bin: /bin/which tool", cwd=BIN1, out=hcr(["tool"]))
    add("which_double_colon",
        "PATH=/bin::/bin /bin/which tool", cwd=BIN1, out=hcr(["tool"]))
    add("which_lead_empty",
        "PATH=:/bin /bin/which tool", cwd=BIN1, out=hcr(["tool"]))
    add("which_trailing_colon",
        "PATH=%s: /bin/which tool" % BIN1, out=hcr([BIN1 + "/tool"]))
    add("which_relative_path", "PATH=bin1 /bin/which tool", cwd=WH,
        out=hcr(["bin1/tool"]))
    add("which_relative_dotpath", "PATH=./bin1 /bin/which tool", cwd=WH,
        out=hcr(["./bin1/tool"]))
    add("which_long_ok", "PATH=%s /bin/which t" % LP,
        out=hcr([LP + "/t"]))
    add("which_long_path", "PATH=%s /bin/which t" % OV, rc=1)
    add("which_long_slash", "/bin/which %s/t" % OV, rc=1)
    return cases


def build_env_cases(paths):
    ENV = paths["ENV"]
    WH = paths["WH"]
    BIN1 = paths["BIN1"]
    e = lambda n: ENV + "/" + n  # noqa: E731
    cases = []

    def add(name, cmd, **kw):
        cases.append(Case(name, cmd, **kw))

    add("env_noargs_i", "/bin/env -i")
    add("env_two", "/bin/env -i A=1 B=2", out=hcr(["B=2", "A=1"]))
    add("env_dup", "/bin/env -i A=1 A=2", out=hcr(["A=2"]))
    add("env_dupmix", "/bin/env -i B=2 A=1 B=3",
        out=hcr(["B=3", "A=1"]))
    add("env_empty_vals", "/bin/env -i A= B=", out=hcr(["B=", "A="]))
    add("env_eq_val", "/bin/env -i A=1=2", out=hcr(["A=1=2"]))
    add("env_spaces", "/bin/env -i 'A=a b'", out=hcr(["A=a b"]))
    add("env_double_i", "/bin/env -i -i A=1", out=hcr(["A=1"]))
    add("env_i_after_assign", "/bin/env -i A=1 -i /bin/env",
        err=hcr(["env: -i: not found"]), rc=127)
    add("env_dashdash", "/bin/env -i -- /bin/env")
    add("env_dashdash_assign", "/bin/env -i -- A=1 /bin/env",
        out=hcr(["A=1"]))
    add("env_usage_badopt", "/bin/env -x", err=ENV_USAGE, rc=2)
    add("env_usage_dash", "/bin/env -i - A=1",
        err=hcr(["env: -: not found"]), rc=127)
    add("env_assign_empty_util", "/bin/env -i A= B /bin/env",
        err=hcr(["env: B: not found"]), rc=127)
    add("env_eq_first", "/bin/env -i =z /bin/env",
        err=hcr(["env: =z: not found"]), rc=127)
    add("env_utility_echo", "/bin/env -i /bin/echo ok", out=hcr(["ok"]))
    add("env_utility_args", "/bin/env -i A=1 /bin/echo one two three",
        out=hcr(["one two three"]))
    add("env_utility_true", "/bin/env -i /bin/true")
    add("env_utility_false", "/bin/env -i /bin/false", rc=1)
    add("env_utility_rc3", "/bin/env -i /bin/sh -c 'exit 3'", rc=3)
    add("env_utility_rc7", "/bin/env -i /bin/sh -c 'exit 7'", rc=7)
    add("env_utility_sh_env", "/bin/env -i A=1 B=2 /bin/sh -c '/bin/env'",
        out=hcr(["B=2", "A=1"]))
    add("env_utility_sh_empty", "/bin/env -i /bin/sh -c '/bin/env'")
    add("env_utility_which_slash", "/bin/env -i /bin/which /bin/ls",
        out=hcr(["/bin/ls"]))
    add("env_which_default", "/bin/env -i /bin/which cat",
        out=hcr(["/bin/cat"]))
    add("env_missing_util", "/bin/env -i no-such-util",
        err=hcr(["env: no-such-util: not found"]), rc=127)
    add("env_abs_missing", "/bin/env -i /no/such",
        err=hcr(["env: /no/such: cannot execute"]), rc=126,
        xfail="env returns 126 (cannot execute) for a missing absolute "
              "utility; contract requires 127 (not found); follow-up to "
              "fix /bin/env")
    add("env_abs_noexec", "/bin/env -i %s/noexec" % BIN1,
        err=hcr(["env: %s/noexec: cannot execute" % BIN1]), rc=126)
    add("env_abs_dir", "/bin/env -i %s/subdir" % BIN1,
        err=hcr(["env: %s/subdir: cannot execute" % BIN1]), rc=126)
    add("env_rel_noexec", "PATH=%s /bin/env -i noexec" % BIN1,
        err=hcr(["env: noexec: cannot execute"]), rc=126)
    add("env_rel_dir", "PATH=%s /bin/env -i subdir" % BIN1,
        err=hcr(["env: subdir: cannot execute"]), rc=126)
    # env resolves a bare utility using the inherited PATH, not the
    # assignments it is applying (pinned XFAIL for the contract gap).
    add("env_oldpath_gap",
        "env -i PATH=%s realtool hi" % BIN1,
        err=hcr(["env: realtool: not found"]), rc=127,
        xfail="env PATHRSLV uses inherited PATH; contract resolves the "
              "assigned PATH and runs realtool")
    add("env_oldpath_positive",
        "PATH=%s /bin/env -i realtool hi" % BIN1,
        out=hcr(["hi"]), rc=0,
        xfail="env PATHRSLV still uses the inherited PATH after -i "
              "clears it; contract -i clears PATH so realtool is not found")
    add("env_newpath_notused",
        "PATH=%s /bin/env -i PATH=/nope realtool hi" % BIN1,
        out=hcr(["hi"]), rc=0,
        xfail="env PATHRSLV uses inherited PATH=/bin1 even after -i "
              "PATH=/nope; contract must fail not found")
    add("env_abs_realtool", "/bin/env -i %s/realtool hi" % BIN1,
        out=hcr(["hi"]))
    add("env_which_oldpath",
        "PATH=%s:/bin /bin/env -i /bin/which realtool" % BIN1, rc=1)
    add("env_which_newpath",
        "/bin/env -i PATH=%s /bin/which realtool" % BIN1,
        out=hcr([BIN1 + "/realtool"]))
    add("env_cap31",
        "/bin/xargs -n 31 /bin/env -i /bin/echo < %s" % e("tok31"),
        out=hgroups([["a"] * 31]))
    add("env_cap32",
        "/bin/xargs -n 32 /bin/env -i /bin/echo < %s" % e("tok32"),
        err=hcr(["env: argument list too long"]), rc=123)
    add("env_assign48",
        "/bin/xargs -n 48 /bin/env -i < %s" % e("assign48"),
        out=hcr(["V%02d=1" % i for i in range(48, 0, -1)]))
    add("env_assign49",
        "/bin/xargs -n 49 /bin/env -i < %s" % e("assign49"),
        err=hcr(["env: too many environment variables"]), rc=123)
    return cases


def run(cmd, cwd=None, env=None, timeout=300):
    try:
        p = subprocess.run([str(c) for c in cmd], cwd=None if cwd is None
                           else str(cwd), env=env, capture_output=True,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))
    return p


def check(p, what):
    if p.returncode != 0:
        tail = (p.stderr + p.stdout)[-3000:].decode("utf-8", "replace")
        raise RuntimeError("%s failed (rc %d): %s\n%s" % (
            what, p.returncode, " ".join(map(str, p.args)), tail))
    return p


def find_card():
    for var in ("A2_3035_HDV", "A2_WORKSTATION_HDV"):
        val = os.environ.get(var)
        if val:
            p = Path(val)
            if not p.is_file() or p.stat().st_size == 0:
                raise RuntimeError("%s is not a non-empty file: %s" % (var, p))
            return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    check(run(["go", "build", "-o", str(exe), "./cmd/a2minix"],
              cwd=ROOT, env=env, timeout=600), "build a2minix")
    if not os.access(str(exe), os.X_OK):
        raise RuntimeError("a2minix build produced no executable")
    return exe


def mos_toolchain():
    tc = ROOT / "toolchains" / ".install"
    mos = tc / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        check(run(["bash", "-c",
                   '. "$1/scripts/lib/stage-preflight.sh"; '
                   'stage_preflight_link_toolchain "$1"', "_", str(ROOT)],
                  cwd=ROOT, timeout=300), "stage toolchain")
    for p in (mos,):
        if not os.access(str(p), os.X_OK):
            raise RuntimeError("missing pinned toolchain executable: %s" % p)
    return mos


def card_stat(a2m, card, guest):
    r = run([a2m, "stat", card, guest], timeout=30)
    if r.returncode != 0:
        return None
    return r.stdout.decode("utf-8", "replace")


def load_card_binaries(a2m, card):
    print("binaries: HDV %s (staged workstation card)" % card)
    raw = card.read_bytes()
    print("ok   card     %s %d B sha256 %s" % (
        card, len(raw), hashlib.sha256(raw).hexdigest()))
    out = {}
    for tool in ("find", "xargs", "which", "env", "echo"):
        p = run([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if p.returncode != 0 or not p.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st = card_stat(a2m, card, "/bin/" + tool)
        if st is None or "aux: $0800" not in st:
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        data = p.stdout
        out[tool] = data
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" % (
            tool, len(data), hashlib.sha256(data).hexdigest()))
    # Cross-check against build-tree provenance when the build outputs exist.
    for tool in ("find", "xargs", "env"):
        built = ROOT / "third_party" / "src" / "maux-patched" / "build" / (
            tool + ".bin")
        if built.is_file() and built.read_bytes() != out[tool]:
            raise RuntimeError("card /bin/%s differs from %s "
                               "(card/binary provenance drift)" % (tool, built))
    built = ROOT / "build" / "bin" / "maux-llvm" / "which.bin"
    if built.is_file() and built.read_bytes() != out["which"]:
        raise RuntimeError("card /bin/which differs from %s "
                           "(card/binary provenance drift)" % built)
    return out


def stage_fixtures(a2m, card, template, paths, echo_data, work):
    host = build_fixture_host(work, paths, echo_data)
    shutil.copyfile(str(card), str(template))
    p = run([a2m, "populate", str(template), str(host), "--dest", PREFIX,
             "--exec-aux", "$0800", "--aux", "0", "--replace"], timeout=120)
    check(p, "populate fixture tree")
    # EVID-03: layer the timed fixtures into find/timed with distinct mtimes
    # (populate directories are reused, so each layer adds one file with its
    # own --mtime while leaving earlier files untouched).
    timed_dest = paths["F"] + "/timed"
    for name, mtime in TIMED_FILES:
        layer = work / ("timed-" + name)
        layer.mkdir()
        (layer / name).write_text("timed\n")
        os.chmod(layer / name, 0o644)
        p = run([a2m, "populate", str(template), str(layer),
                 "--dest", timed_dest, "--aux", "0",
                 "--mtime", str(mtime)], timeout=120)
        check(p, "populate timed fixture %s" % name)
        st = card_stat(a2m, template, timed_dest + "/" + name)
        if st is None or ("mtime: %d " % mtime) not in st:
            raise RuntimeError("timed fixture %s did not stage mtime %d"
                               % (name, mtime))
    st = card_stat(a2m, template, PREFIX + "/wh/bin1/realtool")
    if st is None or "aux: $0800" not in st:
        raise RuntimeError("staged realtool is not exec-aux $0800")
    for tool in ("find", "xargs", "which", "env"):
        st = card_stat(a2m, template, "/bin/" + tool)
        if st is None or "aux: $0800" not in st:
            raise RuntimeError("card /bin/%s lost aux $0800 after populate"
                               % tool)


def compile_sim(work, mos):
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (vr / "vrEmu6502.c", vr / "vrEmu6502.h",
              ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.S",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"):
        if not p.is_file():
            raise RuntimeError("missing direct-boot sim source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the direct-boot sim")
    sim = work / "sim"
    sp = work / "sp.bin"
    check(run([gcc, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
               "-I", str(vr), "-o", str(sim),
               str(ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c"),
               str(vr / "vrEmu6502.c")], timeout=180), "compile sim")
    check(run([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"),
               "-o", str(sp),
               str(ROOT / "os" / "maux" / "direct" / "test" / "sp.S")],
              timeout=120), "compile sp.bin")
    return sim, sp


def put_bytes(a2m, card, host_work, guest_path, data, mode="0644"):
    host = host_work / ("stage-%d.bin" % abs(hash((guest_path, len(data)))) )
    host.write_bytes(data)
    p = run([a2m, "put", card, host, guest_path, "--mode", mode], timeout=60)
    check(p, "put %s" % guest_path)
    got = check(run([a2m, "cat", card, guest_path], timeout=60),
                "read-back %s" % guest_path).stdout
    if got != data:
        raise RuntimeError("staged %s drifted (%d B != %d B)" %
                           (guest_path, len(got), len(data)))


def cat_guest(a2m, card, guest):
    p = run([a2m, "cat", card, guest], timeout=60)
    if p.returncode != 0:
        return None
    return p.stdout


def parse_hb_lines(raw):
    if raw and not raw.endswith(CR):
        raise ValueError("find output does not end with guest CR: %r" %
                         raw[-40:])
    parts = raw.split(CR)
    if parts[-1] != b"":
        raise ValueError("trailing bytes after last CR")
    out = []
    for line in parts[:-1]:
        if any(b < 0x80 for b in line):
            raise ValueError("non-high-bit byte in find pathname: %r" % line)
        out.append(bytes(b & 0x7f for b in line).decode("ascii"))
    return out


def validate_case(case, out, err, rc):
    """Return (ok, message, is_xfail_pass)."""
    if case.set_paths is not None:
        try:
            got = parse_hb_lines(out)
        except ValueError as e:
            return False, str(e), False
        exp = list(case.set_paths)
        if len(got) != len(exp) or set(got) != set(exp):
            missing = sorted(set(exp) - set(got))
            extra = sorted(set(got) - set(exp))
            return False, "path set mismatch missing=%r extra=%r" % (
                missing[:6], extra[:6]), False
        if case.postorder_root:
            idx = {p: i for i, p in enumerate(got)}
            root = case.postorder_root
            if got[-1] != root:
                return False, "postorder: root %r is not last" % root, False
            for p in got:
                for q in got:
                    if q.startswith(p + "/") and idx[q] > idx[p]:
                        return False, (
                            "postorder: child %r after parent %r" % (q, p)), False
        if err != case.err or rc != case.rc:
            return False, "err/rc mismatch got=(%r,%d) want=(%r,%d)" % (
                err, rc, case.err, case.rc), False
        return True, "paths %d" % len(got), case.xfail is not None
    ok = out == case.out and err == case.err and rc == case.rc
    if ok:
        if case.xfail:
            return True, "XFAIL %s" % case.xfail, True
        return True, "out %d B err %d B rc %d" % (len(out), len(err), rc), False
    return False, (
        "mismatch: out %d/%d B err %d/%d B rc %d/%d\n"
        "  got out=%r err=%r rc=%d\n"
        "  want out=%r err=%r rc=%d" % (
            len(out), len(case.out), len(err), len(case.err), rc, case.rc,
            out[:240], err[:240], rc,
            case.out[:240], case.err[:240], case.rc)), False


def run_stage(stage, cases, a2m, sim, sp, template, work):
    print("== stage %s: %d cases ==" % (stage, len(cases)))
    names = [c.name for c in cases]
    if len(set(names)) != len(names):
        dup = sorted(n for n in set(names) if names.count(n) > 1)
        raise RuntimeError("duplicate case names in %s: %s" % (stage, dup))
    card = work / ("%s.hdv" % stage)
    boot = work / ("%s.boot" % stage)
    saved = work / ("%s-after.hdv" % stage)
    if saved.exists():
        saved.unlink()
    # CI-02: release each stage's card and saved image even on failure so
    # peak scratch stays at template + active card + saved (3 HDV copies).
    try:
        shutil.copyfile(str(template), str(card))
        blocks = []
        for c in cases:
            blocks.append([
                "cd " + (c.cwd or "/"),
                "%s > %s/o/%s 2> %s/o/%s.e" % (
                    c.cmd, PREFIX, c.name, PREFIX, c.name),
                "echo $? > %s/o/%s.r" % (PREFIX, c.name),
            ])
        chunks, cur = [], []
        for block in blocks:
            cand = cur + block
            if cur and len(("\n".join(cand) + "\n").encode("ascii")) > 2800:
                chunks.append(cur)
                cur = []
            cur.extend(block)
        if cur:
            chunks.append(cur)
        chunk_paths = []
        for i, clines in enumerate(chunks):
            data = ("\n".join(clines) + "\n").encode("ascii")
            if len(data) > 3000:
                raise RuntimeError("%s chunk %d exceeds 3000 B" % (stage, i))
            guest = "%s/%s-p%d.msh" % (PREFIX, stage, i)
            put_bytes(a2m, card, work, guest, data, "0755")
            chunk_paths.append(guest)
        driver = ("\n".join("msh " + p for p in chunk_paths) +
                  "\nsync\n").encode("ascii")
        if len(driver) > 3000:
            raise RuntimeError("%s driver exceeds 3000 B" % stage)
        driver_guest = "%s/%s-driver.msh" % (PREFIX, stage)
        put_bytes(a2m, card, work, driver_guest, driver, "0755")
        boot.write_bytes(card.read_bytes()[:512])
        marker = "A3035%sDONE" % stage
        typed = 'msh %s; echo A3035""%sDONE\\r' % (driver_guest, stage)
        try:
            p = run([sim, boot, sp, card, "--mockingboard",
                     "--settle", "12000000", "--max", "4000000000",
                     "--save", saved, "--on", "a2e0$", typed,
                     "--until", marker], timeout=300)
        except RuntimeError as e:
            raise RuntimeError("sim %s: %s" % (stage, e))
        if p.returncode != 0:
            raise RuntimeError("sim %s exited %d: %s" % (
                stage, p.returncode,
                (p.stdout + p.stderr)[-2000:].decode("utf-8", "replace")))
        if marker.encode("ascii") not in p.stdout:
            tail = p.stdout[-2000:].decode("utf-8", "replace")
            raise RuntimeError("sim %s did not reach marker %s (possible hang "
                               "or guest crash):\n%s" % (stage, marker, tail))
        if not saved.is_file():
            raise RuntimeError("sim %s produced no saved card" % stage)
        passed = xfails = failed = 0
        for c in cases:
            out = cat_guest(a2m, saved, "%s/o/%s" % (PREFIX, c.name))
            err = cat_guest(a2m, saved, "%s/o/%s.e" % (PREFIX, c.name))
            rcraw = cat_guest(a2m, saved, "%s/o/%s.r" % (PREFIX, c.name))
            if out is None or err is None or rcraw is None:
                print("FAIL [%s] %-22s missing guest output file(s)" % (
                    stage, c.name))
                failed += 1
                continue
            try:
                rctxt = bytes(b & 0x7f for b in rcraw).replace(
                    b"\r", b"").replace(b"\n", b"").strip()
                if not re.fullmatch(rb"-?[0-9]+", rctxt):
                    raise ValueError("non-numeric rc %r" % rctxt)
                rc = int(rctxt)
            except ValueError as e:
                print("FAIL [%s] %-22s bad rc file: %s" % (stage, c.name, e))
                failed += 1
                continue
            ok, msg, xfp = validate_case(c, out, err, rc)
            if ok:
                if xfp:
                    xfails += 1
                    print("XFAIL [%s] %-22s %s" % (stage, c.name, msg))
                else:
                    passed += 1
                    print("ok   [%s] %-22s %s" % (stage, c.name, msg))
            else:
                failed += 1
                print("FAIL [%s] %-22s %s" % (stage, c.name, msg))
        print("stage %-5s: %d cases, %d strict PASS, %d pinned XFAIL, %d failed"
              % (stage, len(cases), passed, xfails, failed))
        return len(cases), passed, xfails, failed
    finally:
        for path in (card, saved, boot):
            try:
                path.unlink()
            except FileNotFoundError:
                pass


def cardless_check():
    required = [
        ROOT / "apps" / "maux" / "which.c",
        ROOT / "apps" / "maux" / "which_core.h",
        ROOT / "scripts" / "test-a2-3035-cmd-sim.py",
        ROOT / "scripts" / "test-host-scripts.sh",
        ROOT / "scripts" / "test-trunk-ci.sh",
        ROOT / "scripts" / "integration-gate.sh",
    ]
    for p in required:
        if not p.is_file():
            raise RuntimeError("tracked file missing: %s" % p)
    patch_dir = ROOT / "third_party" / "patches" / "maux"
    if not patch_dir.is_dir() or not list(patch_dir.glob("*.patch")):
        raise RuntimeError("tracked maux patch stack missing")
    host = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    trunk = (ROOT / "scripts" / "test-trunk-ci.sh").read_text()
    for label, txt in (("test-host-scripts.sh", host),
                       ("test-trunk-ci.sh", trunk)):
        if "test-a2-3035-cmd-sim.py --cardless-structural-only" not in txt:
            raise RuntimeError("%s does not explicitly wire the cardless "
                               "structural mode of test-a2-3035-cmd-sim.py" %
                               label)
    card_required = ("env A2_3035_HDV=\"$card\" python3 -I -B "
                     "scripts/test-a2-3035-cmd-sim.py")
    if card_required not in trunk:
        raise RuntimeError("test-trunk-ci.sh does not wire the card-required "
                           "test-a2-3035-cmd-sim.py invocation with the "
                           "freshly built card path")
    gate = (ROOT / "scripts" / "integration-gate.sh").read_text()
    if card_required not in gate:
        raise RuntimeError("integration-gate.sh does not wire the "
                           "card-required test-a2-3035-cmd-sim.py invocation "
                           "with the staged card path")
    if "--cardless-structural-only" in gate:
        raise RuntimeError("integration-gate.sh must not pass "
                           "--cardless-structural-only to the card-required "
                           "cmd-sim stage")
    # Keep the case/fixture tables fail-closed even without a card.
    paths = make_paths()
    files, dirs = fixture_files(paths, b"placeholder-echo")
    if len(files) < 30 or not dirs or len(TIMED_FILES) < 4:
        raise RuntimeError("fixture model unexpectedly small")
    for stage, fn in (("find", build_find_cases), ("xargs", build_xargs_cases),
                      ("which", build_which_cases), ("env", build_env_cases)):
        cs = fn(paths)
        ns = [c.name for c in cs]
        if len(cs) < 10 or len(set(ns)) != len(ns):
            raise RuntimeError("case table %s is not unique/non-trivial" %
                               stage)
        if stage == "find":
            by_name = {c.name: c for c in cs}
            for name in ("find_newer_timed", "find_newer_latest",
                         "find_mtime_today", "find_mtime_p0_timed"):
                if name not in by_name:
                    raise RuntimeError("find positive-control case missing: "
                                       "%s" % name)
            if (not by_name["find_newer_timed"].set_paths or
                    not by_name["find_mtime_today"].set_paths):
                raise RuntimeError("find -newer/-mtime positive-control "
                                   "expected sets must be non-empty")
    print("note: --cardless-structural-only: 65C02 binary sim not run "
          "(set A2_3035_HDV or build build/disks/maux-direct-workstation.hdv "
          "and invoke without the flag for the card-required suite)")
    print("ok   host     tracked suite/wiring/source contracts present; "
          "fixture/case tables valid (%d staged files)" % len(files))
    print("A2-3035: cardless structural checks PASS (0 binary cases; "
          "explicit --cardless-structural-only)")
    return 0


def parse_args(argv):
    ap = argparse.ArgumentParser(
        description="A2-3035 shipped 65C02 find/xargs/which/env sim suite")
    ap.add_argument(
        "--cardless-structural-only", action="store_true",
        help="run only tracked structural/wiring/fixture checks (0 binary "
             "cases, no compilation, no boots); default requires the staged "
             "workstation HDV and fails closed rc 2 if it is missing")
    return ap.parse_args(argv)


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    if args.cardless_structural_only:
        try:
            return cardless_check()
        except RuntimeError as e:
            print("A2-3035 setup failure: %s" % e, file=sys.stderr)
            return 2
    try:
        card = find_card()
        if card is None:
            raise RuntimeError(
                "staged workstation card missing (set A2_3035_HDV or build "
                "build/disks/maux-direct-workstation.hdv); use "
                "--cardless-structural-only only for tracked structural checks")
        print("== A2-3035 shipped 65C02 find/xargs/which/env sim suite ==")
        mos = mos_toolchain()
        a2m = ensure_a2minix()
        with tempfile.TemporaryDirectory(prefix="a2-3035-suite.") as td:
            work = Path(td)
            bins = load_card_binaries(a2m, card)
            paths = make_paths()
            template = work / "template.hdv"
            stage_fixtures(a2m, card, template, paths, bins["echo"], work)
            sim, sp = compile_sim(work, mos)
            totals = {}
            grand = [0, 0, 0, 0]
            for stage, fn in (("find", build_find_cases),
                              ("xargs", build_xargs_cases),
                              ("which", build_which_cases),
                              ("env", build_env_cases)):
                cases = fn(paths)
                n, p, x, f = run_stage(stage, cases, a2m, sim, sp,
                                       template, work)
                totals[stage] = (n, p, x, f)
                grand = [grand[0] + n, grand[1] + p, grand[2] + x,
                         grand[3] + f]
            n, p, x, f = grand
            print("A2-3035: %d/%d cases pass (%d strict contract PASS, "
                  "%d pinned XFAIL)" % (n - f, n, p, x))
            print("A2-3035: %d cases checked: find %d/%d, xargs %d/%d, "
                  "which %d/%d, env %d/%d (0 MAME boots)" % (
                      n, totals["find"][0] - totals["find"][3],
                      totals["find"][0],
                      totals["xargs"][0] - totals["xargs"][3],
                      totals["xargs"][0],
                      totals["which"][0] - totals["which"][3],
                      totals["which"][0],
                      totals["env"][0] - totals["env"][3],
                      totals["env"][0]))
            if f:
                print("A2-3035: FAIL %d case(s) did not match shipped oracles"
                      % f)
                return 1
            print("A2-3035: PASS")
            return 0
    except RuntimeError as e:
        print("A2-3035 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
