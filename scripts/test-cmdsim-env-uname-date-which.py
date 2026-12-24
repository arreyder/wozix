#!/usr/bin/env python3
"""A2-3063: deterministic cmdsim option & edge-case suite for the SHIPPED
65C02 /bin/{env,uname,date,which} binaries extracted from the built
workstation card. No host-GNU mocks: guest binaries run under cmdsim
(os/maux/direct/test/cmdsim.c) on vrEmu6502; env's utility spawning runs
the real child binary through the same harness (SYS_SPAWN/SYS_WAIT).
Expected outputs are python models of the shipped sources
(src/bin/{env,uname}.s, apps/maux/{date,which}.c + date_core.h/tz.h),
compared as exact bytes + exit codes.

Byte conventions: liba tools (env/uname) print high-bit ASCII with $8D
line ends. The C tools (date/which, SDK tinyfmt) print plain chars
upgraded to high-bit, with '\\n' emitted as $8D (never $0A) and '\\t'
as $89. date_core %n likewise becomes $8D.

Usage: test-cmdsim-env-uname-date-which.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

def hib(s: str) -> bytes:
    return bytes((ord(c) | 0x80) for c in s)
def hi(s: str) -> bytes:
    return hib(s) + b"\x8d"
def cout(s: str) -> bytes:
    """SDK tinyfmt output transform: '\\n'->$8D, '\\t'->$89, else hi-bit."""
    out = bytearray()
    for c in s:
        if c == "\n": out.append(0x8D)
        elif c == "\t": out.append(0x89)
        else: out.append(ord(c) | 0x80)
    return bytes(out)

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, Path(bindir), Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, dirs=(), wfiles=(), attrs=None, env=(), clock=None):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        cmd = [str(self.h), str(self.bindir / tool), str(d / "in"), str(d / "out"), str(d / "err"), "20000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for e in env:
            cmd += ["--env", e]
        if clock:
            cmd += ["--clock", clock]
        wmap = {}
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
        for name, data in (wfiles or {}).items():
            p = d / ("w_" + name); p.write_bytes(data or b"")
            wmap[name] = p
            cmd += ["--wfile", f"{name}={p}"]
        for name in dirs:
            cmd += ["--dir", name]
        for name, a in (attrs or {}).items():
            for k, v in a.items():
                cmd += [f"--{k}", f"{name}={v}"]
        henv = dict(os.environ); henv["CMDSIM_BINDIR"] = str(self.bindir)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=henv)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        got = {k: (v.read_bytes() if v.exists() else None) for k, v in wmap.items()}
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        return r.returncode, out, err, got

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

def check(g, tool, args, want_status, want_out, want_err, **kw):
    st, out, err, _ = g.run(tool, args, **kw)
    eq(f"status {tool} {args}", st, want_status)
    eq(f"stdout {tool} {args}", out, want_out)
    eq(f"stderr {tool} {args}", err, want_err)

# ---------------- env ----------------
ENV_USAGE = hi("usage: env [-i] [name=value ...] [utility [argument...]]")

def env_is_assign(a):
    eqi = a.find("=")
    return 0 < eqi <= 254

def env_merged(args, inherited):
    """returns (merged list, utility index or len(args), iflag) or raises ValueError('usage')"""
    i = 0; iflag = False
    while i < len(args):
        a = args[i]
        if a == "--":
            i += 1; break
        if len(a) > 1 and a[0] == "-":
            for ch in a[1:]:
                if ch == "i": iflag = True
                else: raise ValueError("usage")
            i += 1
        else:
            break
    assigns = []
    while i < len(args) and env_is_assign(args[i]):
        assigns.append(args[i]); i += 1
    merged = []
    seen = set()
    for a in reversed(assigns):
        nm = a.split("=", 1)[0]
        if nm in seen: continue
        seen.add(nm); merged.append(a)
    if not iflag:
        for e in inherited:
            if e.split("=", 1)[0] in seen: continue
            merged.append(e)
    return merged, i, iflag

def env_print_model(merged):
    return b"".join(hib(e) + b"\x8d" for e in merged)

@case("env prints merged environment (assignments last-typed-first, then inherited)")
def _(g):
    st, out, err, _ = g.run("env", [], env=["PATH=/bin", "HOME=/root"])
    eq("status", st, 0); eq("stdout", out, hi("PATH=/bin") + hi("HOME=/root")); eq("stderr", err, b"")
    st, out, err, _ = g.run("env", ["FOO=bar", "A=1", "A=2", "BAZ=qux"], env=["A=inherited", "PATH=/bin"])
    want = b"".join(hib(x) + b"\x8d" for x in ["BAZ=qux", "A=2", "FOO=bar", "PATH=/bin"])
    eq("status shadow", st, 0); eq("stdout shadow", out, want)
    # prefix names do not shadow
    st, out, err, _ = g.run("env", ["PATHX=1"], env=["PATH=/bin"])
    eq("stdout prefix", out, hi("PATHX=1") + hi("PATH=/bin"))

@case("env -i clears inherited; -- stops options; clusters/repeats ok")
def _(g):
    for args in (["-i", "A=1"], ["-i", "-i", "A=1"], ["-ii", "A=1"], ["-i", "--", "A=1"]):
        st, out, err, _ = g.run("env", args, env=["PATH=/bin", "HOME=/root"])
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, hi("A=1")); eq(f"stderr {args}", err, b"")
    st, out, err, _ = g.run("env", ["--", "A=1"], env=["PATH=/bin", "HOME=/root"])
    eq("status --", st, 0)
    eq("stdout --", out, hi("A=1") + hi("PATH=/bin") + hi("HOME=/root"))
    st, out, err, _ = g.run("env", ["-i"], env=["PATH=/bin"])
    eq("status -i alone", st, 0); eq("stdout -i alone", out, b"")

@case("env usage errors are exit 2 (only -i exists; -u unsupported)")
def _(g):
    for args in (["-u", "FOO"], ["-x"], ["-ix"], ["-u"]):
        st, out, err, _ = g.run("env", args, env=["FOO=bar"])
        eq(f"status {args}", st, 2); eq(f"stdout {args}", out, b""); eq(f"stderr {args}", err, ENV_USAGE)

@case("env long values print whole; '=' first is a utility word (127)")
def _(g):
    longv = "V=" + "x" * 600
    st, out, err, _ = g.run("env", ["-i", longv])
    eq("status long", st, 0); eq("stdout long", out, hib(longv) + b"\x8d")
    st, out, err, _ = g.run("env", ["=x"])
    eq("status =x", st, 127); eq("stdout =x", out, b"")
    eq("stderr =x", err, hib("env: ") + hib("=x") + hib(": not found") + b"\x8d")
    st, out, err, _ = g.run("env", ["-"])
    eq("status dash", st, 127); eq("stderr dash", err, hib("env: ") + hib("-") + hib(": not found") + b"\x8d")

@case("env caps: 49th entry and 33rd child argv word are loud exit 1")
def _(g):
    args = [f"V{i}=x" for i in range(49)]
    st, out, err, _ = g.run("env", ["-i"] + args)
    eq("status 49", st, 1); eq("stdout 49", out, b""); eq("stderr 49", err, hi("env: too many environment variables"))
    args = [f"V{i}=x" for i in range(48)]
    st, out, err, _ = g.run("env", ["-i"] + args)
    eq("status 48", st, 0); eq("lines 48", out.count(b"\x8d"), 48)
    st, out, err, _ = g.run("env", ["echo"] + ["a"] * 32, env=["PATH=/bin"], files={"echo": b"x"})
    eq("status argv33", st, 1); eq("stdout argv33", out, b""); eq("stderr argv33", err, hi("env: argument list too long"))

def pf_mini(fmt, args):
    """tiny printf subset for spawn cases: literals, %s, %%, \\n \\t \\\\ escapes."""
    out = bytearray(); ai = 0; i = 0
    while i < len(fmt):
        c = fmt[i]
        if c == "%" and i + 1 < len(fmt) and fmt[i + 1] == "s":
            out += hib(args[ai] if ai < len(args) else ""); ai += 1; i += 2; continue
        if c == "%" and i + 1 < len(fmt) and fmt[i + 1] == "%":
            out.append(0xA5); i += 2; continue
        if c == "\\" and i + 1 < len(fmt):
            e = fmt[i + 1]
            out.append({"n": 0x8D, "t": 0x89, "\\": 0xDC}.get(e, ord(e) | 0x80)); i += 2; continue
        out.append(ord(c) | 0x80); i += 1
    return bytes(out)

@case("env spawns utility with merged env; status and output pass through")
def _(g):
    # printf with FOO from operand env (printf itself does not read FOO; use env child to observe)
    st, out, err, _ = g.run("env", ["FOO=bar", "env"], env=["PATH=/bin"], files={"env": b"x"})
    eq("status env-child", st, 0)
    eq("stdout env-child", out, hi("FOO=bar") + hi("PATH=/bin")); eq("stderr", err, b"")
    st, out, err, _ = g.run("env", ["-i", "FOO=bar", "env"], files={"env": b"x"})
    eq("status -i env-child", st, 0); eq("stdout -i env-child", out, hi("FOO=bar"))
    st, out, err, _ = g.run("env", ["printf", "%s:%s", "hello", "world"], env=["PATH=/bin"], files={"printf": b"x"})
    eq("status printf", st, 0); eq("stdout printf", out, pf_mini("%s:%s", ["hello", "world"]))
    # utility with 'as typed' argv0 containing slash
    st, out, err, _ = g.run("env", ["/bin/echo", "spawned"], files={"echo": b"x"})
    eq("status slash", st, 0); eq("stdout slash", out, hi("spawned"))

@case("env utility not found is 127 with diagnostic; PATH values do not gate resolution in harness")
def _(g):
    # shipped PATHRSLV reads process PATH (default /bin/); under the
    # basename-keyed virtual FS any registered basename resolves.
    st, out, err, _ = g.run("env", ["nosuchcmd123"], env=["PATH=/bin"])
    eq("status nf", st, 127); eq("stdout nf", out, b"")
    eq("stderr nf", err, hib("env: ") + hib("nosuchcmd123") + hib(": not found") + b"\x8d")
    st, out, err, _ = g.run("env", ["PATH=/nonexistent", "printf", "hi"], files={"printf": b"x"})
    eq("status operand-path", st, 0); eq("stdout operand-path", out, hib("hi"))

@case("env child exit status passes through (date with no clock = 1)")
def _(g):
    st, out, err, _ = g.run("env", ["date"], env=["PATH=/bin"], files={"date": b"x"})
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, cout("date: no clock\n"))

@case("env stdin is inherited by utility")
def _(g):
    st, out, err, _ = g.run("env", ["cat"], stdin=b"data\x8d", env=["PATH=/bin"], files={"cat": b"x"} if (g.bindir / "cat").exists() else {})
    # cat may not be in bindir for this suite; only assert when spawned
    if (g.bindir / "cat").exists():
        eq("status", st, 0); eq("stdout", out, b"data\x8d")

# ---------------- uname ----------------
UNAME_USAGE = hib("usage: uname [-snrvma]") + b"\x8d"  # native trailing CR (A2-3554)

def uname_node(hostname):
    if hostname is None: return hib("apple2e")
    data = hostname[:127]
    ws = {0x20, 0x09, 0x0A, 0x0D, 0x8A, 0x8D}
    i = 0
    while i < len(data) and data[i] in ws: i += 1
    j = i
    while j < len(data) and data[j] not in ws: j += 1
    tok = data[i:j]
    if 1 <= len(tok) <= 63: return tok
    return hib("apple2e")

def uname_version(release):
    if release is None: return hib("1.0")
    data = release[:127]
    end = len(data)
    while end > 0 and data[end - 1] in (0x8A, 0x8D, 0x0A, 0x0D): end -= 1
    data = data[:end]
    if len(data) != 61: return hib("1.0")
    s = data.decode("ascii", "replace")
    if s[40] != " ": return hib("1.0")
    if any(c not in "0123456789abcdef" for c in s[:40]): return hib("1.0")
    stamp = s[41:]
    import re
    m = re.fullmatch(r"(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})Z", stamp)
    if not m: return hib("1.0")
    y, mo, d, h, mi, sec = (int(x) for x in m.groups())
    if not (1970 <= y <= 9999 and 1 <= mo <= 12 and 1 <= d <= 31 and h <= 23 and mi <= 59 and sec <= 60):
        return hib("1.0")
    return hib("1.0+g")[:-0] if False else hib("1.0+g" + s[:8] + "+" + s[52:54] + s[55:57])

def uname_model(flags, hostname=None, release=None):
    fields = []
    if "s" in flags: fields.append(hib("Wozix"))
    if "n" in flags: fields.append(uname_node(hostname))
    if "r" in flags: fields.append(hib("1.0"))
    if "v" in flags: fields.append(uname_version(release))
    if "m" in flags: fields.append(hib("65c02"))
    return b"\xa0".join(fields) + b"\x8d"

def uname_run(g, args, flags, hostname=None, release=None):
    files = {}
    if hostname is not None: files["hostname"] = hostname
    if release is not None: files["wozix-release"] = release
    check(g, "uname", args, 0, uname_model(flags, hostname, release), b"", files=files)

@case("uname default and each field; -a; clusters; duplicates; fixed order")
def _(g):
    uname_run(g, [], {"s"})
    for f in "snrvm":
        uname_run(g, [f"-{f}"], {f})
    uname_run(g, ["-a"], set("snrvm"))
    uname_run(g, ["-snr"], set("snr"))
    uname_run(g, ["-a", "-s"], set("snrvm"))
    uname_run(g, ["-m", "-s"], {"s", "m"})
    uname_run(g, ["-s", "-s"], {"s"})
    uname_run(g, ["--"], {"s"})
    uname_run(g, ["-an"], set("snrvm"))

@case("uname usage errors exit 2 (unknown option, operand)")
def _(g):
    for args in (["-x"], ["foo"], ["-s", "foo"], ["-z"]):
        st, out, err, _ = g.run("uname", args)
        eq(f"status {args}", st, 2); eq(f"stdout {args}", out, b""); eq(f"stderr {args}", err, UNAME_USAGE)

@case("uname -n nodename from /etc/hostname: token rules and apple2e fallback")
def _(g):
    uname_run(g, ["-n"], {"n"}, hostname=hib("a2e0") + b"\x8d")
    uname_run(g, ["-n"], {"n"}, hostname=b"  spaced\tname extra\x8d")
    uname_run(g, ["-n"], {"n"}, hostname=b"\x8d\x0d\n lead\x8d")
    uname_run(g, ["-n"], {"n"}, hostname=b"")
    uname_run(g, ["-n"], {"n"}, hostname=b"   \x8d")
    uname_run(g, ["-n"], {"n"}, hostname=b"x" * 64 + b"\x8d")
    uname_run(g, ["-n"], {"n"}, hostname=hib("y" * 63) + b"\x8d")
    uname_run(g, ["-n"], {"n"}, hostname=b"a" * 63 + b" rest")
    uname_run(g, ["-a"], set("snrvm"), hostname=hib("myhost") + b"\x0a")

@case("uname -v version from /etc/wozix-release stamp, fallback 1.0")
def _(g):
    good = b"0123456789abcdef0123456789abcdef01234567 2026-12-21T13:45:00Z"
    uname_run(g, ["-v"], {"v"}, release=good + b"\x8d")
    uname_run(g, ["-v"], {"v"}, release=good + b"\x0a\x0d")
    uname_run(g, ["-v"], {"v"}, release=good)  # no terminator
    uname_run(g, ["-v"], {"v"}, release=b"0123456789ABCDEF0123456789abcdef01234567 2026-12-21T13:45:00Z\x8d")
    uname_run(g, ["-v"], {"v"}, release=b"0123456789abcdef0123456789abcdef01234567 2026-12-21T24:45:00Z\x8d")
    uname_run(g, ["-v"], {"v"}, release=b"0123456789abcdef0123456789abcdef01234567 2026-13-21T13:45:00Z\x8d")
    uname_run(g, ["-v"], {"v"}, release=b"short\x8d")
    uname_run(g, ["-v"], {"v"}, release=good + b"extra\x8d")
    uname_run(g, ["-a"], set("snrvm"), release=good + b"\x8d", hostname=hib("a2e0") + b"\x8d")

# ---------------- date ----------------
import calendar, datetime, re

def clock_hex(y, mo, d, h, mi):
    y7 = y % 100
    b0 = (d & 0x1F) | ((mo & 7) << 5)
    b1 = ((mo >> 3) & 1) | ((y7 & 0x7F) << 1)
    return f"{b0:02x}{b1:02x}{mi:02x}{h:02x}"

def clock_epoch(hexs):
    bs = bytes.fromhex(hexs)
    if bs == b"\x00\x00\x00\x00": return None
    day = bs[0] & 0x1F
    mon = ((bs[0] >> 5) & 7) | ((bs[1] & 1) << 3)
    y7 = bs[1] >> 1
    year = 1900 + y7 if y7 >= 78 else 2000 + y7
    base = datetime.datetime(year, mon, 1, tzinfo=datetime.timezone.utc)
    t = base + datetime.timedelta(days=day - 1, hours=bs[3], minutes=bs[2])
    return calendar.timegm(t.utctimetuple()), t

def tz_parse(spec):
    """returns (std_abbr, std_east, dst_abbr|None, dst_east, start_rule, end_rule) or None.
    rule = ('M', mon, week, dow, secs) | ('J', n, secs) | ('n', n, secs); secs=wall secs."""
    if not spec: return None
    m = re.fullmatch(r"([+-])(\d{1,2})(?::(\d{1,2}))?(?::(\d{1,2}))?", spec)
    if m:
        east = int(m.group(2)) * 3600 + int(m.group(3) or 0) * 60 + int(m.group(4) or 0)
        if m.group(1) == "-": east = -east
        return ("UTC", east, None, east, None, None)
    m = re.match(r"^([A-Za-z]{3,7}|UT|GMT|UTC)(.*)$", spec)
    if not m: return None
    std = m.group(1); rest = m.group(2)
    m2 = re.match(r"^([+-]?\d{1,2}(?::\d{1,2}){0,2})(.*)$", rest)
    if not m2: return None
    def posix_east(txt):
        sign = 1
        if txt[0] == "-": sign = -1; txt = txt[1:]
        elif txt[0] == "+": txt = txt[1:]
        parts = [int(x) for x in txt.split(":")]
        val = parts[0] * 3600 + (parts[1] * 60 if len(parts) > 1 else 0) + (parts[2] if len(parts) > 2 else 0)
        if parts[0] > 24: return None
        return -sign * val  # POSIX: value added to local to get UTC
    std_east = posix_east(m2.group(1))
    if std_east is None: return None
    rest = m2.group(2)
    if not rest:
        return (std, std_east, None, std_east, None, None)
    m3 = re.match(r"^([A-Za-z]{3,7}|UT|GMT|UTC)(.*)$", rest)
    if not m3: return None
    dst = m3.group(1); rest = m3.group(2)
    dst_east = std_east + 3600
    m4 = re.match(r"^([+-]?\d{1,2}(?::\d{1,2}){0,2})(.*)$", rest)
    if m4:
        de = posix_east(m4.group(1))
        if de is None: return None
        dst_east = de; rest = m4.group(2)
    if not rest:
        return (std, std_east, dst, dst_east, ("M", 3, 2, 0, 7200), ("M", 11, 1, 0, 7200))
    if not rest.startswith(","): return None
    rules = rest[1:].split(",")
    if len(rules) != 2: return None
    def rule(txt):
        if "/" in txt:
            daypart, timepart = txt.split("/", 1)
            sign = 1
            if timepart.startswith("-"): sign = -1; tp = timepart[1:]
            elif timepart.startswith("+"): tp = timepart[1:]
            else: tp = timepart
            pp = [int(x) for x in tp.split(":")]
            secs = sign * (pp[0] * 3600 + (pp[1] * 60 if len(pp) > 1 else 0) + (pp[2] if len(pp) > 2 else 0))
        else:
            daypart, secs = txt, 7200
        mm = re.fullmatch(r"M(\d{1,2})\.(\d)\.(\d)", daypart)
        if mm: return ("M", int(mm.group(1)), int(mm.group(2)), int(mm.group(3)), secs)
        mm = re.fullmatch(r"J(\d{1,3})", daypart)
        if mm: return ("J", int(mm.group(1)), secs)
        mm = re.fullmatch(r"(\d{1,3})", daypart)
        if mm: return ("n", int(mm.group(1)), secs)
        return None
    sr, er = rule(rules[0]), rule(rules[1])
    if not sr or not er: return None
    return (std, std_east, dst, dst_east, sr, er)

def rule_instant_utc(r, year, east_before):
    kind = r[0]
    if kind == "M":
        _, mon, week, dow, secs = r
        dim = calendar.monthrange(year, mon)[1]
        first_wd = datetime.date(year, mon, 1).weekday()  # Mon=0
        first_sun0 = (first_wd + 1) % 7  # 0=Sunday for day 1
        day = 1 + ((dow - first_sun0) % 7) + (week - 1) * 7
        while day > dim: day -= 7
        epoch = calendar.timegm((year, mon, day, 0, 0, 0, 0, 0, 0))
    elif kind == "J":
        _, n, secs = r
        leap = calendar.isleap(year)
        doy = n - 1 + (1 if (leap and n >= 60) else 0)  # Jn never counts Feb 29
        epoch = calendar.timegm((year, 1, 1, 0, 0, 0, 0, 0, 0)) + doy * 86400
    else:
        _, n, secs = r
        epoch = calendar.timegm((year, 1, 1, 0, 0, 0, 0, 0, 0)) + n * 86400
    return epoch + secs - east_before

def tz_at(tzspec, epoch):
    """returns (offset_east, abbr)"""
    if tzspec is None:
        return (0, "UTC")
    t = tz_parse(tzspec)
    if t is None:
        return (0, "UTC")
    std, std_east, dst, dst_east, sr, er = t
    if dst is None:
        return (std_east, std)
    year = datetime.datetime.fromtimestamp(epoch, datetime.timezone.utc).year
    start = rule_instant_utc(sr, year, std_east)
    end = rule_instant_utc(er, year, dst_east)
    if start < end:
        isdst = start <= epoch < end
    else:
        isdst = epoch >= start or epoch < end
    return (dst_east, dst) if isdst else (std_east, std)

def tz_from_file(data):
    if data is None: return None
    cut = len(data)
    for i, b in enumerate(data):
        if b in (0x0A, 0x0D): cut = i; break
    s = data[:cut].decode("latin1")
    # trim spaces/tabs at both ends (tz.c trims what strlen sees; $8D is not trimmed)
    return s.strip(" \t")

def date_resolve_tz(envmap, tzfile):
    spec = envmap.get("TZ")
    if spec:
        # cut at \n/\r like tz_read_env (harness env bytes are hi-bit; values here are plain)
        spec = re.split(r"[\n\r]", spec)[0].strip(" \t")
        if spec and tz_parse(spec) is not None:
            return spec
    f = tz_from_file(tzfile)
    if f is not None:
        return f  # invalid file also resolves (parse failure -> UTC in tz_at)
    return None

MONTHN = ["Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"]
DAYN = ["Sun","Mon","Tue","Wed","Thu","Fri","Sat"]

def date_fmt_model(fmt, f):
    out = []
    i = 0
    def num(v, w): return str(max(0, v)).rjust(w, "0")
    while i < len(fmt):
        c = fmt[i]
        if c != "%":
            out.append(c); i += 1; continue
        i += 1
        if i >= len(fmt): return None
        e = fmt[i]; i += 1
        if e == "Y": out.append(num(f["year"], 4))
        elif e == "y": out.append(num(f["year"] % 100, 2))
        elif e == "m": out.append(num(f["mon"], 2))
        elif e == "d": out.append(num(f["day"], 2))
        elif e == "H": out.append(num(f["hour"], 2))
        elif e == "M": out.append(num(f["min"], 2))
        elif e == "S": out.append(num(f["sec"], 2))
        elif e == "j": out.append(num(f["yday"] + 1, 3))
        elif e == "s": out.append(num(f["epoch"], 1))
        elif e == "a": out.append(DAYN[f["wday"]] if 0 <= f["wday"] <= 6 else "???")
        elif e == "b": out.append(MONTHN[f["mon"] - 1] if 1 <= f["mon"] <= 12 else "???")
        elif e == "Z": out.append(f["abbr"][:7])
        elif e == "z":
            a = abs(f["off"]); out.append(("-" if f["off"] < 0 else "+") + num(a // 3600, 2) + num((a % 3600) // 60, 2))
        elif e == "D": out.append(num(f["mon"], 2) + "/" + num(f["day"], 2) + "/" + num(f["year"] % 100, 2))
        elif e == "T": out.append(num(f["hour"], 2) + ":" + num(f["min"], 2) + ":" + num(f["sec"], 2))
        elif e == "R": out.append(num(f["hour"], 2) + ":" + num(f["min"], 2))
        elif e == "F": out.append(num(f["year"], 4) + "-" + num(f["mon"], 2) + "-" + num(f["day"], 2))
        elif e == "n": out.append("\n")
        elif e == "t": out.append("\t")
        elif e == "%": out.append("%")
        else: return None
    return "".join(out)

DATE_USAGE = cout("usage: date [-u] [+FORMAT]\n")
DATE_HELP = cout("usage: date [-u] [+FORMAT]\n       date -h | --help\n  -u       UTC instead of the local zone\n  +FORMAT  %Y %m %d %H %M %S %y %Z %z %s %a %b %j\n           %D %T %R %F %n %t %%\n")

def date_model(args, envmap, tzfile, clock):
    utc = False; fmt = None
    for a in args:
        if a == "-u": utc = True
        elif a in ("-h", "--help"): return (0, DATE_HELP, b"")
        elif a.startswith("+"): fmt = a[1:]
        else: return (2, b"", DATE_USAGE)
    ce = clock_epoch(clock) if clock else None
    if ce is None or ce[0] == 0:
        return (1, b"", cout("date: no clock\n"))
    epoch, _ = ce
    spec = None if utc else date_resolve_tz(envmap, tzfile)
    off, abbr = tz_at(spec, epoch)
    lt = datetime.datetime.fromtimestamp(epoch + off, datetime.timezone.utc)
    f = dict(year=lt.year, mon=lt.month, day=lt.day, hour=lt.hour, min=lt.minute, sec=lt.second,
             wday=(lt.weekday() + 1) % 7, yday=lt.timetuple().tm_yday - 1, epoch=epoch, off=off, abbr=abbr)
    if fmt is None:
        return (0, cout(date_fmt_model("%F %R %Z", f)) + b"\x8d", b"")
    r = date_fmt_model(fmt, f)
    if r is None:
        return (2, b"", cout("date: bad format\n"))
    return (0, cout(r) + b"\x8d", b"")

CLK = clock_hex(2026, 12, 21, 13, 45)

def date_run(g, args, envmap=None, tzfile=None, clock=CLK):
    envmap = envmap or {}
    env = [f"{k}={v}" for k, v in envmap.items()]
    files = {"timezone": tzfile} if tzfile is not None else None
    ws, wo, we = date_model(args, envmap, tzfile, clock)
    check(g, "date", args, ws, wo, we, env=env, files=files, clock=clock)

@case("date default format UTC, -u, -h/--help, usage errors")
def _(g):
    date_run(g, [])
    date_run(g, ["-u"], envmap={"TZ": "CST6"})
    date_run(g, ["-h"], clock=None)
    date_run(g, ["--help"], clock=None)
    date_run(g, ["-x"])
    date_run(g, ["foo"])
    date_run(g, ["-u", "foo"])

@case("date no clock (zero page) refuses exit 1, with and without +fmt")
def _(g):
    date_run(g, [], clock=None)
    date_run(g, ["+%Y"], clock=None)
    date_run(g, [], clock="00000000")

@case("date +FORMAT conversions and composites")
def _(g):
    for fmt in ("%Y-%m-%d %H:%M", "%F %T", "%D", "%R", "%y/%m/%d", "%s", "%a %b %j", "%%|%n|%t|", "plain", "", "%Y%m%d%H%M%S"):
        date_run(g, [f"+{fmt}"])
    date_run(g, ["+%Y"], clock=clock_hex(1999, 6, 15, 8, 30))
    date_run(g, ["+%F %T %s %a"], clock=clock_hex(1999, 6, 15, 8, 30))
    date_run(g, ["+%Y %s"], clock=clock_hex(1978, 1, 1, 0, 0))  # pivot: year7=78 -> 1978

@case("date bad format is exit 2 with no stdout (unknown conv, trailing %)")
def _(g):
    date_run(g, ["+%q"])
    date_run(g, ["+abc%"])
    date_run(g, ["+abc%qdef"])
    date_run(g, ["+%Y-%"])

@case("date timezone: $TZ named/bare/DST, invalid falls through to file then UTC, -u wins")
def _(g):
    date_run(g, [], envmap={"TZ": "CST6"})
    date_run(g, ["+%Z %z"], envmap={"TZ": "CST6"})
    date_run(g, ["+%Z %z"], envmap={"TZ": "+02:00"})
    date_run(g, ["+%Z %z"], envmap={"TZ": "-05:00"})
    date_run(g, ["+%Z %z"], envmap={"TZ": "GMT0"})
    date_run(g, [], envmap={"TZ": "EST5EDT,M3.2.0,M11.1.0"})
    date_run(g, [], envmap={"TZ": "EST5EDT,M3.2.0,M11.1.0"}, clock=clock_hex(2026, 7, 1, 13, 45))
    date_run(g, [], envmap={"TZ": "CST6CDT"})
    date_run(g, [], envmap={"TZ": "garbage zz"})
    date_run(g, [], envmap={"TZ": "garbage zz"}, tzfile=b"CST6\n")
    date_run(g, [], tzfile=b"CST6\n")
    date_run(g, [], tzfile=b"CST6\r")
    date_run(g, [], tzfile=b"  CST6  \n")
    date_run(g, [], tzfile=b"garbage zz\n")
    date_run(g, [], tzfile=b"CST6\x8d")  # hi-bit CR is not a trim char -> invalid -> UTC
    date_run(g, ["-u", "+%H"], envmap={"TZ": "CST6"})

@case("date repeated +fmt: last wins; -u may follow +fmt")
def _(g):
    date_run(g, ["+%Y", "+%d"])
    date_run(g, ["+%H", "-u"], envmap={"TZ": "CST6"})

@case("date long literal format (100B) and hour-24 normalization via epoch")
def _(g):
    date_run(g, ["+" + "a" * 100])
    date_run(g, ["+%F %R"], clock="95352d18")  # hour 24 raw -> next day 00:45 UTC

# ---------------- which ----------------
WHICH_USAGE = cout("usage: which name...\n")

def which_model(args, envmap, files):
    """files: {UPPER basename: (ftyp, is_dir)}"""
    if not args:
        return (2, b"", WHICH_USAGE)
    path = envmap.get("PATH") or "/bin:/usr/bin"
    dirs = path.split(":")
    def is_cmd(p):
        base = p.rsplit("/", 1)[-1].upper()
        e = files.get(base)
        if not e: return False
        ftyp, isdir = e
        return (not isdir) and ftyp in (0x06, 0xFF)
    out = bytearray(); missing = False
    for name in args:
        found = None
        if "/" in name:
            if is_cmd(name): found = name
        else:
            for d in dirs:
                cand = name if d == "" else (d + ("" if d.endswith("/") else "/") + name)
                if len(cand) >= 96: continue
                if is_cmd(cand): found = cand; break
        if found is None:
            missing = True
        else:
            out += cout(found + "\n")
    return (1 if missing else 0, bytes(out), b"")

def which_run(g, args, envmap=None, files=None, dirs=()):
    envmap = envmap or {}
    fmeta = {}
    rfiles = {}
    for nm, (data, ftyp, isdir) in (files or {}).items():
        fmeta[nm.upper()] = (ftyp, isdir)
        if not isdir: rfiles[nm] = data
    for d in dirs:
        fmeta[d.upper()] = (0x04, True)
    env = [f"{k}={v}" for k, v in envmap.items()]
    attrs = {nm: {"ftyp": ftyp} for nm, (data, ftyp, isdir) in (files or {}).items() if not isdir}
    ws, wo, we = which_model(args, envmap, fmeta)
    kw = dict(env=env, files=rfiles, attrs=attrs)
    if dirs: kw["dirs"] = dirs
    check(g, "which", args, ws, wo, we, **kw)

@case("which usage, found in PATH order, slash names, multi-arg exit codes")
def _(g):
    which_run(g, [])
    which_run(g, ["echo"], envmap={"PATH": "/bin"}, files={"echo": (b"x", 0x06, False)})
    which_run(g, ["echo"], envmap={"PATH": "/usr/bin:/bin"}, files={"echo": (b"x", 0x06, False)})
    which_run(g, ["echo"], envmap={"PATH": "/bin/"}, files={"echo": (b"x", 0xFF, False)})
    which_run(g, ["/bin/mytool"], files={"mytool": (b"x", 0xFF, False)})
    which_run(g, ["echo", "nosuch", "uname"], envmap={"PATH": "/bin"},
              files={"echo": (b"x", 0x06, False), "uname": (b"x", 0x06, False)})
    which_run(g, ["nosuch"], envmap={"PATH": "/bin"})

@case("which default PATH (/bin:/usr/bin) when unset or empty; empty PATH entries are cwd")
def _(g):
    which_run(g, ["echo"], files={"echo": (b"x", 0x06, False)})
    which_run(g, ["echo"], envmap={"PATH": ""}, files={"echo": (b"x", 0x06, False)})
    which_run(g, ["echo"], envmap={"PATH": ":/bin"}, files={"echo": (b"x", 0x06, False)})
    which_run(g, ["echo"], envmap={"PATH": "/bin:"}, files={"echo": (b"x", 0x06, False)})

@case("which non-commands: TXT file, directory, overlong candidate")
def _(g):
    which_run(g, ["echo"], envmap={"PATH": "/bin"}, files={"echo": (b"x", 0x04, False)})
    which_run(g, ["echo"], envmap={"PATH": "/bin"}, dirs=("echo",))
    which_run(g, ["n" * 100], envmap={"PATH": "/bin"})
    which_run(g, ["-x"], envmap={"PATH": "/bin"})
    which_run(g, ["--"], envmap={"PATH": "/bin"})

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim3063-"))
    try:
        harness_src = ROOT / "os/maux/direct/test/cmdsim.c"
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        subprocess.run(["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Wno-error=maybe-uninitialized",
                        "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(harness),
                        str(harness_src), str(vr / "vrEmu6502.c")], check=True)
        if a.bin_dir:
            bindir = Path(a.bin_dir)
        else:
            card = Path(a.card)
            if not card.exists():
                print(f"FAIL: card not found: {card} (build the workstation card first)", file=sys.stderr)
                return 2
            bindir = tmp / "bin"; bindir.mkdir()
            a2minix = ROOT / "build/tools/a2minix"
            for t in ("env", "uname", "date", "which", "echo", "printf", "cat"):
                with open(bindir / t, "wb") as fh:
                    subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"], stdout=fh, check=True)
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim env/uname/date/which suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
