#!/usr/bin/env python3
"""A2-3130: option/edge coverage for shipped /bin/{cal,date,time,uptime}.

Runs the actual 65C02 binaries from the direct-workstation card (the same HDV
used by the direct-boot sim) on the standalone 6502 sim.  Every expected
value comes from an independent Python model of the shipped command contract
(BSD-style cal layout, POSIX TZ/date fields, time's report grammar, uptime's
format), never from host GNU tools.  The only dynamic fields are `time`'s
clock/tick-derived real/user numbers and `uptime`'s live up-time/cpu figures;
those are checked structurally and arithmetically.

Coverage:
  * cal: month/year forms, 22-col and 3-column layouts, 1752 transition,
    leap/century years, leading zeros, 16-bit operand edge, usage errors.
  * date: -u, +FORMAT, all conversion letters and literal text, %n/%t/%%, TZ
    fixed/bare/empty/invalid specs, US DST start/end boundaries, leap day,
    epoch/DOW/DOY edges, zero-clock, help/bad-format/usage precedence.
  * time: concise/posix reports on fd 2, exit-status forwarding, argv after
    the command, -- and help/illegal-option handling, PATH/noexec/missing
    errors, child stdout untouched, stdin with LF/CR/CRLF/Apple-$8D payloads
    and a real pipe.
  * uptime: default/pretty renderings, operand/getopt stop, -- and help,
    illegal-option diagnostics, piped output.
  * a second boot without the DS1216E RTC proves missing-clock failures for
    cal/date, explicit-operand success, and settime recovery.

Missing card, a2minix, simulator, provenance target or prerequisites FAIL;
this script never reports SKIP.
"""

import dataclasses
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Callable, List, Optional

ROOT = Path(__file__).resolve().parent.parent
CARD = Path(os.environ.get(
    "A2_3130_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3130"
TOOLS = ("cal", "date", "time", "uptime")
HELPERS = ("settime", "sh", "cat")

CAL_USAGE = b"usage: cal [[month] year]\n"
CAL_NOCLOCK = b"cal: no valid clock reading\n"
DATE_USAGE = b"usage: date [-u] [+FORMAT]\n"
DATE_HELP = (
    b"usage: date [-u] [+FORMAT]\n"
    b"       date -h | --help\n"
    b"  -u       UTC instead of the local zone\n"
    b"  +FORMAT  %Y %m %d %H %M %S %y %Z %z %s %a %b %j\n"
    b"           %D %T %R %F %n %t %%\n"
)
DATE_NOCLOCK = b"date: no clock\n"
DATE_BADFMT = b"date: bad format\n"
TIME_USAGE = b"usage: time [-p] command [args...]\n"
UPTIME_USAGE = b"usage: uptime [-p]\n"

MONTHS = (
    "January", "February", "March", "April", "May", "June",
    "July", "August", "September", "October", "November", "December",
)
# Sunday == 0, matching maux_tz_civil()/date_core.h.
WEEKDAYS_SUN = ("Sunday", "Monday", "Tuesday", "Wednesday", "Thursday",
                "Friday", "Saturday")


def fail(msg):
    print("A2-3130: FAIL: %s" % msg)
    sys.exit(1)


# --------------------------------------------------------------------------
# maux text wire format (newline is $8D, every text byte has bit 7 set)
# --------------------------------------------------------------------------

def guest_norm(raw):
    """Guest maux text bytes -> plain ASCII with LF line endings."""
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if b == 0x8D or c in (0x0A, 0x0D) else c)
    return bytes(out)


def guest_encode(norm):
    """Plain ASCII expected text -> raw guest maux text bytes."""
    out = bytearray()
    for b in norm:
        if b > 0x7F:
            fail("internal: non-ASCII byte %#x in model text" % b)
        out.append(0x8D if b == 0x0A else (b | 0x80))
    return bytes(out)


def run_cmd(argv, timeout=60, allow_fail=False, cwd=None, env=None):
    p = subprocess.run([str(a) for a in argv], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout,
                       cwd=(str(cwd) if cwd is not None else None), env=env)
    if p.returncode != 0 and not allow_fail:
        raise RuntimeError("command failed rc=%d: %s\nstdout: %r\nstderr: %r" % (
            p.returncode, " ".join(str(a) for a in argv),
            p.stdout[:300], p.stderr[:300]))
    return p


def build_env():
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    return env


def ensure_a2minix():
    if A2MINIX.is_file() and os.access(str(A2MINIX), os.X_OK):
        return A2MINIX
    exe = ROOT / "build" / "tools" / "a2minix"
    if not os.access(str(exe), os.X_OK):
        run_cmd(["go", "build", "-o", str(exe), "./cmd/a2minix"],
                cwd=ROOT, env=build_env(), timeout=300)
    if not os.access(str(exe), os.X_OK):
        fail("a2minix build did not produce %s" % exe)
    return exe


def sh_quote(s):
    if s == "":
        return "''"
    if re.fullmatch(r"[A-Za-z0-9_./:=+,-]+", s):
        return s
    return "'" + s.replace("'", "'\"'\"'") + "'"


def env_assign(name, value):
    return name + "=" + ("" if value == "" else sh_quote(value))


def cmd_join(cmd, args):
    return " ".join([cmd] + [sh_quote(a) for a in args])


# --------------------------------------------------------------------------
# Calendar model (independent of cal.s/calcalc.s)
# --------------------------------------------------------------------------

def is_leap(y):
    return y % 4 == 0 and (y % 100 != 0 or y % 400 == 0)


def days_in_month(y, m):
    base = (31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31)
    return 29 if m == 2 and is_leap(y) else base[m - 1]


def days_from_civil(y, m, d):
    """Days since 1970-01-01 (Howard Hinnant's proleptic Gregorian)."""
    y -= 1 if m <= 2 else 0
    era = (y if y >= 0 else y - 399) // 400
    yoe = y - era * 400
    doy = (153 * (m + (-3 if m > 2 else 9)) + 2) // 5 + d - 1
    doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
    return era * 146097 + doe - 719468


def civil_from_days(z):
    """days since 1970-01-01 -> (Y, M, D), proleptic Gregorian."""
    z += 719468
    era = (z if z >= 0 else z - 146096) // 146097
    doe = z - era * 146097
    yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
    y = yoe + era * 400
    doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
    mp = (5 * doy + 2) // 153
    d = doy - (153 * mp + 2) // 5 + 1
    m = mp + 3 if mp < 10 else mp - 9
    if m <= 2:
        y += 1
    return y, m, d


def weekday_sun(y, m, d):
    return (days_from_civil(y, m, d) + 4) % 7


def epoch_from_civil(y, m, d, hh=0, mm=0, ss=0):
    return days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss


def yday_1based(y, m, d):
    return days_from_civil(y, m, d) - days_from_civil(y, 1, 1) + 1


def cal_month_lines(m, y, title_only=False):
    """BSD 3-column month: 22 columns, 8 lines (6 week rows incl. blanks)."""
    title = MONTHS[m - 1] + ("" if title_only else " %d" % y)
    left = (20 - len(title)) // 2
    right = 20 - len(title) - left
    lines = [" " * left + title + " " * (right + 2),
             "Su Mo Tu We Th Fr Sa  "]
    first = weekday_sun(y, m, 1)
    ndays = days_in_month(y, m)
    for row in range(6):
        cells = []
        for col in range(7):
            n = row * 7 + col - first + 1
            cells.append("%2d" % n if 1 <= n <= ndays else "  ")
        line = " ".join(cells) + "  "
        assert len(line) == 22
        lines.append(line)
    assert len(lines) == 8 and all(len(l) == 22 for l in lines)
    return lines


def cal_year_lines(y):
    """BSD three-column-year (four quarters, 60-col body + 2 margin)."""
    ys = str(y)
    lines = [" " * ((60 - len(ys)) // 2) + ys]
    for q in range(4):
        ms = [cal_month_lines(q * 3 + i + 1, y, title_only=True)
              for i in range(3)]
        for row in range(8):
            lines.append("".join(ms[i][row] for i in range(3)))
        if q != 3:
            lines.append("")
    assert len(lines) == 36
    return lines


def cal_parse_num(s):
    """calcalc.s PARSENUM: ASCII digits, 16-bit accumulate, no sign/space."""
    if not s:
        return None
    v = 0
    for ch in s:
        if ch < "0" or ch > "9":
            return None
        v = (v * 10 + (ord(ch) - 48)) & 0xFFFF
    return v


def cal_model_args(args):
    """Return (rc, normalized_stdout, normalized_stderr) for cal args."""
    if len(args) == 0:
        raise ValueError("cal_model_args needs >=1 operand")
    if len(args) > 2:
        return 2, b"", CAL_USAGE
    if len(args) == 1:
        y = cal_parse_num(args[0])
        if y is None or not (1 <= y <= 9999):
            return 2, b"", CAL_USAGE
        return 0, ("\n".join(cal_year_lines(y)) + "\n").encode(), b""
    m = cal_parse_num(args[0])
    y = cal_parse_num(args[1])
    if (m is None or y is None or not (1 <= m <= 12) or not (1 <= y <= 9999)):
        return 2, b"", CAL_USAGE
    return 0, ("\n".join(cal_month_lines(m, y)) + "\n").encode(), b""


def cal_model_month(m, y):
    return 0, ("\n".join(cal_month_lines(m, y)) + "\n").encode(), b""


# --------------------------------------------------------------------------
# POSIX TZ + date model (independent of sdk/maux/common/tz.c & date_core.h)
# --------------------------------------------------------------------------

@dataclasses.dataclass
class Tz:
    std: str = "UTC"
    dst: str = ""
    std_off: int = 0        # seconds east of UTC
    dst_off: int = 0        # seconds east of UTC
    has_dst: bool = False
    start: Optional[dict] = None
    end: Optional[dict] = None


def _parse_name(s, i):
    m = re.match(r"[A-Za-z]{3,7}", s[i:])
    if not m:
        raise ValueError("tz name")
    return m.group(0), i + m.end()


def _parse_hms(s, i):
    sign = 1
    if i < len(s) and s[i] in "+-":
        sign = -1 if s[i] == "-" else 1
        i += 1
    m = re.match(r"(\d{1,2})(?::(\d{2})(?::(\d{2}))?)?", s[i:])
    if not m:
        raise ValueError("tz hms")
    hh = int(m.group(1))
    mm = int(m.group(2) or 0)
    ss = int(m.group(3) or 0)
    if hh > 24 or mm > 59 or ss > 59:
        raise ValueError("tz range")
    return sign * (hh * 3600 + mm * 60 + ss), i + m.end()


def _parse_rule(s, i):
    rule = {"at": 2 * 3600}
    if i < len(s) and s[i] == "M":
        m = re.match(r"M(\d{1,2})\.(\d)\.(\d)", s[i:])
        if not m:
            raise ValueError("tz M rule")
        mon, week, dow = (int(x) for x in m.groups())
        if not (1 <= mon <= 12 and 1 <= week <= 5 and 0 <= dow <= 6):
            raise ValueError("tz M value")
        rule.update(kind=2, mon=mon, week=week, dow=dow)
        i += m.end()
    else:
        julian = i < len(s) and s[i] == "J"
        if julian:
            i += 1
        m = re.match(r"(\d{1,3})", s[i:])
        if not m:
            raise ValueError("tz day rule")
        n = int(m.group(1))
        i += m.end()
        if n > 365 or (julian and n < 1):
            raise ValueError("tz day range")
        rule.update(kind=1 if julian else 0, day=n)
    if i < len(s) and s[i] == "/":
        at, i = _parse_hms(s, i + 1)
        rule["at"] = at
    return rule, i


def parse_tz(spec):
    """Parser for maux_tz_parse plus the bare +HH:MM extension."""
    if not spec or len(spec) + 4 >= 72:
        return None
    if any(ch in " \t\r\n" for ch in spec):
        return None
    tz = Tz()
    if spec[0] in "+-":
        try:
            off, i = _parse_hms(spec, 1)
        except ValueError:
            return None
        if i != len(spec):
            return None
        # tz.c prepends "UTC", flips the POSIX sign, then negates again:
        # the intuitive mathematical offset survives; abbreviation stays UTC.
        tz.std = "UTC"
        tz.std_off = off
        return tz
    try:
        name, i = _parse_name(spec, 0)
        tz.std = name
        if i == len(spec):
            return tz if name in ("UTC", "GMT", "UT") else None
        off, i = _parse_hms(spec, i)
        tz.std_off = -off
        if i == len(spec):
            return tz
        if not spec[i].isalpha():
            return None
        dname, i = _parse_name(spec, i)
        tz.dst = dname
        tz.has_dst = True
        tz.dst_off = tz.std_off + 3600
        if i < len(spec) and spec[i] != ",":
            doff, i = _parse_hms(spec, i)
            tz.dst_off = -doff
        if i < len(spec) and spec[i] == ",":
            i += 1
            tz.start, i = _parse_rule(spec, i)
            if i >= len(spec) or spec[i] != ",":
                return None
            i += 1
            tz.end, i = _parse_rule(spec, i)
            if i != len(spec):
                return None
        elif i == len(spec):
            tz.start = {"kind": 2, "mon": 3, "week": 2, "dow": 0,
                        "at": 2 * 3600}
            tz.end = {"kind": 2, "mon": 11, "week": 1, "dow": 0,
                      "at": 2 * 3600}
        else:
            return None
        return tz
    except ValueError:
        return None


def active_tz(env):
    """$TZ -> /etc/timezone (UTC on the card) -> UTC, as maux_tz_load does."""
    if env is not None:
        raw = env.strip(" \t\r\n")
        if raw and not any(ch in " \t\r\n" for ch in raw):
            tz = parse_tz(raw)
            if tz is not None:
                return tz
    return Tz()  # card /etc/timezone == UTC


def _tz_rule_days(rule, year):
    if rule["kind"] == 2:
        dim = days_in_month(year, rule["mon"])
        first_wd = weekday_sun(year, rule["mon"], 1)
        day = 1 + (rule["dow"] - first_wd + 7) % 7 + (rule["week"] - 1) * 7
        while day > dim:
            day -= 7
        return days_from_civil(year, rule["mon"], day)
    n = rule["day"]
    if rule["kind"] == 1:
        if n > 365:
            return None
        if is_leap(year) and n >= 60:
            n += 1
        n -= 1
    else:
        if n > (365 if is_leap(year) else 364):
            return None
    return days_from_civil(year, 1, 1) + n


def _tz_rule_utc(tz, rule, year, end):
    days = _tz_rule_days(rule, year)
    if days is None:
        return None
    return days * 86400 + rule["at"] - (tz.dst_off if end else tz.std_off)


def tz_isdst(tz, epoch):
    if not tz.has_dst or tz.start is None or tz.end is None:
        return False
    y, _, _ = civil_from_days((epoch + tz.std_off) // 86400)
    start = _tz_rule_utc(tz, tz.start, y, False)
    end = _tz_rule_utc(tz, tz.end, y, True)
    if start is None or end is None:
        return False
    if start <= end:
        return start <= epoch < end
    return epoch >= start or epoch < end


def tz_offset(tz, epoch):
    return tz.std_off + ((tz.dst_off - tz.std_off)
                         if tz_isdst(tz, epoch) else 0)


def tz_abbr(tz, epoch):
    if tz.has_dst and tz_isdst(tz, epoch):
        return tz.dst
    return tz.std


def local_civil(epoch, tz):
    off = tz_offset(tz, epoch)
    local = epoch + off
    days = local // 86400
    sod = local - days * 86400
    y, m, d = civil_from_days(days)
    return y, m, d, sod // 3600, (sod // 60) % 60, sod % 60, off


def date_render(fmt, epoch, tz, utc=False):
    if utc:
        tz = Tz()
    y, m, d, hh, mm, ss, off = local_civil(epoch, tz)
    wday = weekday_sun(y, m, d)
    yday = yday_1based(y, m, d)
    vals = {
        "Y": "%04d" % y,
        "m": "%02d" % m,
        "d": "%02d" % d,
        "H": "%02d" % hh,
        "M": "%02d" % mm,
        "S": "%02d" % ss,
        "y": "%02d" % (y % 100),
        "Z": tz_abbr(tz, epoch),
        "z": ("+" if off >= 0 else "-") + "%02d%02d" % (
            abs(off) // 3600, (abs(off) % 3600) // 60),
        "s": str(epoch),
        "a": WEEKDAYS_SUN[wday][:3],
        "b": MONTHS[m - 1][:3],
        "j": "%03d" % yday,
        "D": "%02d/%02d/%02d" % (m, d, y % 100),
        "T": "%02d:%02d:%02d" % (hh, mm, ss),
        "R": "%02d:%02d" % (hh, mm),
        "F": "%04d-%02d-%02d" % (y, m, d),
        "n": "\n",
        "t": "\t",
        "%": "%",
    }
    out = []
    i = 0
    while i < len(fmt):
        ch = fmt[i]
        i += 1
        if ch != "%":
            out.append(ch)
            continue
        if i >= len(fmt):
            return None
        key = fmt[i]
        i += 1
        if key not in vals:
            return None
        out.append(vals[key])
    return "".join(out)


def date_model(args, clock, tz_env=None):
    """Return (rc, normalized_stdout, normalized_stderr)."""
    utc = False
    fmt = None
    for a in args:
        if a == "-u":
            utc = True
        elif a in ("-h", "--help"):
            return 0, DATE_HELP, b""
        elif a.startswith("-") and a != "-":
            return 2, b"", DATE_USAGE
        elif a.startswith("+"):
            fmt = a[1:]
        else:
            return 2, b"", DATE_USAGE
    if clock is None or int(clock) == 0:
        return 1, b"", DATE_NOCLOCK
    tz = Tz() if utc else active_tz(tz_env)
    use_fmt = fmt if fmt is not None else "%F %R %Z"
    rendered = date_render(use_fmt, clock, tz, utc=utc)
    if rendered is None:
        return 2, b"", DATE_BADFMT
    if len(rendered) >= 159:
        fail("internal: date model output exceeds shipped 159-byte buffer")
    return 0, (rendered + "\n").encode(), b""


# --------------------------------------------------------------------------
# time report validators (dynamic real/user only; sys is always 0.00)
# --------------------------------------------------------------------------

TIME_CONCISE_RE = re.compile(
    r"real (\d+)\.(\d{2})  user (\d+)\.(\d{2})  sys 0\.00\n")
TIME_POSIX_RE = re.compile(
    r"real (\d+)\.(\d{2})\nuser (\d+)\.(\d{2})\nsys 0\.00\n")


def _time_report_fails(text, posix):
    fails = []
    if not isinstance(text, (bytes, bytearray)):
        return ["validator wants bytes"]
    s = text.decode("latin-1")
    rx = TIME_POSIX_RE if posix else TIME_CONCISE_RE
    m = rx.fullmatch(s)
    if not m:
        return ["not a %s time report: %r" % (
            "posix" if posix else "concise", s[:160])]
    real_cs = int(m.group(1)) * 100 + int(m.group(2))
    user_cs = int(m.group(3)) * 100 + int(m.group(4))
    if not (1 <= real_cs <= 6000):
        fails.append("real %d.%02d s outside (0, 60] s" % (
            real_cs // 100, real_cs % 100))
    if not (0 <= user_cs <= real_cs):
        fails.append("user %d.%02d s outside [0, real]" % (
            user_cs // 100, user_cs % 100))
    return fails


def time_validator_concise(text):
    return _time_report_fails(text, False)


def time_validator_posix(text):
    return _time_report_fails(text, True)


# --------------------------------------------------------------------------
# uptime validators
# --------------------------------------------------------------------------

UPTIME_DEF_RE = re.compile(
    r" up (?:(\d+) (day|days), )?"
    r"(\d{2}):(\d{2}):(\d{2}),  "
    r"(\d+) procs \((\d+) runnable\),  "
    r"timer: (none|mouse-vbl|mb-via|coop),  "
    r"cpu\(meas\): (\d+)% us, (\d+)% sy, (\d+)% id\n")
UPTIME_PRETTY_RE = re.compile(
    r"up (?:(\d+) (day|days), )?(?:(\d+) (hour|hours), )?"
    r"(\d+) min, (\d+) sec\n")


def uptime_default_validator(text):
    fails = []
    s = text.decode("latin-1")
    m = UPTIME_DEF_RE.fullmatch(s)
    if not m:
        return ["not a default uptime report: %r" % s[:200]]
    day_s, day_w, hh, mm, ss, procs, runnable, timer, us, sy, idle = m.groups()
    if day_s is not None:
        days = int(day_s)
        if days < 1 or day_w != ("day" if days == 1 else "days"):
            fails.append("bad day singular/plural: %r" % s[:60])
    if not (0 <= int(hh) <= 23 and 0 <= int(mm) <= 59
            and 0 <= int(ss) <= 59):
        fails.append("bad hh:mm:ss: %s:%s:%s" % (hh, mm, ss))
    p, r = int(procs), int(runnable)
    if not (4 <= p <= 48):
        fails.append("procs %d outside [4,48]" % p)
    if not (1 <= r <= p):
        fails.append("runnable %d outside [1,procs=%d]" % (r, p))
    u, y, i = int(us), int(sy), int(idle)
    for name, val in (("us", u), ("sy", y), ("id", i)):
        if not (0 <= val <= 100):
            fails.append("cpu %s=%d outside [0,100]" % (name, val))
    if not (97 <= u + y + i <= 100):
        fails.append("cpu percentages do not sum near 100: %d+%d+%d=%d" % (
            u, y, i, u + y + i))
    if timer not in ("none", "mouse-vbl", "mb-via", "coop"):
        fails.append("unknown timer: %s" % timer)
    return fails


def uptime_pretty_validator(text):
    fails = []
    s = text.decode("latin-1")
    m = UPTIME_PRETTY_RE.fullmatch(s)
    if not m:
        return ["not a pretty uptime report: %r" % s[:200]]
    day_s, day_w, hour_s, hour_w, mins, secs = m.groups()
    if day_s is not None:
        days = int(day_s)
        if days < 1 or day_w != ("day" if days == 1 else "days"):
            fails.append("bad day singular/plural: %r" % s[:60])
    if hour_s is not None:
        hours = int(hour_s)
        if not (1 <= hours <= 23) or hour_w != (
                "hour" if hours == 1 else "hours"):
            fails.append("bad hour singular/plural/range: %r" % s[:80])
    if not (0 <= int(mins) <= 59 and 0 <= int(secs) <= 59):
        fails.append("bad min/sec: %s min %s sec" % (mins, secs))
    return fails


# --------------------------------------------------------------------------
# Cases
# --------------------------------------------------------------------------

@dataclasses.dataclass
class Case:
    cid: str
    tool: str
    profile: str
    cmd: str
    rc: int
    note: str
    out: Optional[bytes] = None
    err: Optional[bytes] = None
    out_validator: Optional[Callable[[bytes], List[str]]] = None
    err_validator: Optional[Callable[[bytes], List[str]]] = None


CASES: List[Case] = []
_SEEN = set()


def add_case(cid, tool, profile, cmd, rc, note, out=None, err=None,
             out_validator=None, err_validator=None):
    if cid in _SEEN:
        fail("duplicate case id: %s" % cid)
    if len(cmd) > 220:
        fail("case %s command too long (%d chars) for 250-col msh limit" % (
            cid, len(cmd)))
    _SEEN.add(cid)
    CASES.append(Case(cid=cid, tool=tool, profile=profile, cmd=cmd, rc=rc,
                      note=note, out=out, err=err,
                      out_validator=out_validator,
                      err_validator=err_validator))


def add_static(cid, tool, profile, cmd, rc, out, err, note):
    add_case(cid, tool, profile, cmd, rc, note, out=out, err=err)


def add_cal(cid, args, note, profile="clock", cmd=None):
    rc, out, err = cal_model_args(args)
    add_static(cid, "cal", profile, cmd or cmd_join("cal", args),
               rc, out, err, note)


def add_cal_err(cid, args, note, profile="clock", cmd=None):
    add_static(cid, "cal", profile, cmd or cmd_join("cal", args),
               2, b"", CAL_USAGE, note)


def add_date_exact(cid, epoch, args, tz_env=None, note="", extra_tail="",
                   cmd_override=None):
    rc, out, err = date_model(args, epoch, tz_env)
    if rc != 0:
        fail("internal: date exact case %s model rc=%d" % (cid, rc))
    if cmd_override is not None:
        cmd = cmd_override
    else:
        prefix = "settime %d; " % epoch
        env = ((env_assign("TZ", tz_env) + " ")
               if tz_env is not None else "")
        cmd = prefix + env + cmd_join("date", args) + extra_tail
    add_static(cid, "date", "clock", cmd, 0, out, err, note)


def add_date_static(cid, args, clock, tz_env, note, profile="clock", cmd=None):
    rc, out, err = date_model(args, clock, tz_env)
    add_static(cid, "date", profile, cmd or cmd_join("date", args),
               rc, out, err, note)


def add_date_zero_clock(cid, settime_args, args, note):
    cmdtxt = "settime " + " ".join(sh_quote(a) for a in settime_args) + \
        "; " + cmd_join("date", args)
    rc, out, err = date_model(args, 0, None)
    add_static(cid, "date", "clock", cmdtxt, rc, out, err, note)


def add_cal_noargs_epoch(cid, epoch, note, profile="clock"):
    y, m, _, _, _, _, _ = local_civil(epoch, Tz())
    rc, out, err = cal_model_month(m, y)
    cmd = "settime %d; cal" % epoch
    add_static(cid, "cal", profile, cmd, rc, out, err, note)


def add_time_ok(cid, cmd, rc, posix, out=b"", note="", profile="clock"):
    validator = time_validator_posix if posix else time_validator_concise
    add_case(cid, "time", profile, cmd, rc, note,
             out=out, err=None, err_validator=validator)


def add_time_err(cid, cmd, rc, err, note="", profile="clock"):
    add_static(cid, "time", profile, cmd, rc, b"", err, note)


def add_uptime(cid, cmd, pretty, note="", profile="clock"):
    validator = uptime_pretty_validator if pretty else uptime_default_validator
    add_case(cid, "uptime", profile, cmd, 0, note,
             out=None, err=b"", out_validator=validator)


def add_uptime_help(cid, cmd, note="", profile="clock"):
    add_static(cid, "uptime", profile, cmd, 0, b"", UPTIME_USAGE, note)


def add_uptime_illegal(cid, cmd, optchar, note="", profile="clock"):
    err = ("uptime: illegal option -- %s\n" % optchar).encode() + UPTIME_USAGE
    add_static(cid, "uptime", profile, cmd, 1, b"", err, note)


PAYLOADS = {
    "lf": b"alpha\nbeta\n",
    "cr": b"alpha\rbeta\r",
    "crlf": b"alpha\r\nbeta\r\n",
    "apple": b"alpha\x8dbeta\x8d",
}
NOEXEC_BYTES = b"#!/bin/sh\nexit 0\n"
ARTIFACT_CASES = (
    ("lf", "time -p cat < %s/lf.bin > %s/out_lf 2> %s/log_lf" % (
        RUNROOT, RUNROOT, RUNROOT)),
    ("cr", "time -p cat < %s/cr.bin > %s/out_cr 2> %s/log_cr" % (
        RUNROOT, RUNROOT, RUNROOT)),
    ("crlf", "time -p cat < %s/crlf.bin > %s/out_crlf 2> %s/log_crlf" % (
        RUNROOT, RUNROOT, RUNROOT)),
    ("apple", "time -p cat < %s/apple.bin > %s/out_apple 2> %s/log_apple" % (
        RUNROOT, RUNROOT, RUNROOT)),
    ("pipe", "cat %s/crlf.bin | time -p cat > %s/out_pipe 2> %s/log_pipe" % (
        RUNROOT, RUNROOT, RUNROOT)),
)


def build_cases():
    # ===== clock profile: cal =====
    add_cal("cal_m_2024_02", ["2", "2024"], "month 22-col February 2024 (leap)")
    add_cal("cal_m_abs_2024_02", ["2", "2024"],
            "absolute /bin/cal month form",
            cmd="/bin/cal 2 2024")
    add_cal("cal_m_1900_02", ["2", "1900"], "century non-leap February 1900")
    add_cal("cal_m_2000_02", ["2", "2000"], "400-year leap February 2000")
    add_cal("cal_m_2100_02", ["2", "2100"], "century non-leap February 2100")
    add_cal("cal_m_0001_01", ["1", "1"], "minimum year/month 1 1")
    add_cal("cal_m_9999_12", ["12", "9999"], "maximum year/month 12 9999")
    add_cal("cal_m_1752_09", ["9", "1752"],
            "September 1752 (proleptic Gregorian; documented gap vs old cal.1)")
    add_cal("cal_m_2024_05", ["5", "2024"], "month layout May 2024")
    add_cal("cal_m_2024_12", ["12", "2024"], "month layout December 2024")
    add_cal("cal_m_lead_m02", ["02", "2024"], "leading zero month")
    add_cal("cal_m_lead_m0002", ["0002", "2024"], "four-digit leading zero month")
    add_cal("cal_m_lead_y02024", ["2", "02024"], "leading zero year")
    add_cal("cal_m_lead_y002024", ["2", "002024"], "two leading zero year digits")
    add_cal("cal_y_2024", ["2024"], "single-year 3-column year layout 2024")
    add_cal("cal_y_0001", ["1"], "single-year year layout 1")
    add_cal("cal_y_9999", ["9999"], "single-year year layout 9999")
    add_cal("cal_y_1752", ["1752"], "single-year 1752")
    add_cal("cal_y_2000", ["2000"], "single-year leap 2000")
    add_cal("cal_wrap_y67536", ["67536"], "1-arg 16-bit wrap 67536 -> 2000 year")
    # no-arg uses clock (mid-month noon UTC so month/year are unambiguous)
    add_cal_noargs_epoch("cal_noargs_2024_02",
                         epoch_from_civil(2024, 2, 15, 12, 0, 0),
                         "no-arg cal reads clock February 2024")
    add_cal_noargs_epoch("cal_noargs_2000_01",
                         epoch_from_civil(2000, 1, 15, 12, 0, 0),
                         "no-arg cal reads clock January 2000")
    add_cal_noargs_epoch("cal_noargs_1999_12",
                         epoch_from_civil(1999, 12, 15, 12, 0, 0),
                         "no-arg cal reads clock December 1999 (pivot)")
    rc, out, err = cal_model_args(["2", "2024"])
    add_static("cal_pipe_cat", "cal", "clock", "cal 2 2024 | cat",
               rc, out, err, "cal output through a pipe to cat")
    add_static("cal_stdin_ignored", "cal", "clock",
               "echo junk | cal 2 2024", rc, out, err,
               "cal ignores piped stdin")
    # operand range/parse errors
    add_cal_err("cal_m_65536", ["2", "65536"], "16-bit year wraps to 0 -> usage")
    add_cal_err("cal_m_65535", ["2", "65535"], "16-bit year 65535 > 9999 -> usage")
    rc, out, err = cal_model_args(["2", "67536"])
    add_static("cal_m_67536", "cal", "clock", "cal 2 67536",
               rc, out, err, "16-bit year wraps 67536 -> 2000 (shipped edge)")
    add_cal_err("cal_0", ["0"], "year 0 invalid")
    add_cal_err("cal_10000", ["10000"], "year 10000 invalid")
    add_cal_err("cal_m0", ["0", "2024"], "month 0 invalid")
    add_cal_err("cal_m13", ["13", "2024"], "month 13 invalid")
    add_cal_err("cal_y0", ["2", "0"], "year 0 invalid with month")
    add_cal_err("cal_y10000", ["2", "10000"], "year 10000 invalid with month")
    add_cal_err("cal_abc", ["abc"], "non-numeric year")
    add_cal_err("cal_m2abc", ["2abc", "2024"], "non-numeric month")
    add_cal_err("cal_y2024x", ["2", "2024x"], "trailing junk year")
    add_cal_err("cal_plus", ["+2", "2024"], "leading plus rejected")
    add_cal_err("cal_neg", ["2", "-2024"], "negative year rejected")
    add_cal_err("cal_empty", [""], "empty operand rejected")
    add_cal_err("cal_extra", ["2", "2024", "extra"], "third operand rejected")
    add_cal_err("cal_extra2", ["1", "2", "3"], "three numeric operands rejected")
    add_cal_err("cal_spacelead", [" 2", "2024"], "leading blank rejected")
    add_cal_err("cal_spacetrail", ["2 ", "2024"], "trailing blank rejected")
    add_cal_err("cal_h", ["-h"], "cal has no -h option (usage rc 2)")
    add_cal_err("cal_help", ["--help"], "cal has no --help option")
    add_cal_err("cal_x", ["-x"], "unknown cal option")

    # ===== clock profile: date =====
    E = 1709210040  # 2024-02-29 12:34:00 UTC
    add_date_exact("date_default", E, [], note="default %F %R %Z")
    add_date_exact("date_u_default", E, ["-u"], note="-u default")
    add_date_exact("date_all_tokens", E,
                   ["+%Y|%m|%d|%H|%M|%S|%y|%Z|%z|%s|%a|%b|%j|%D|%T|%R|%F|%%"],
                   note="all date conversion letters and %% literal")
    add_date_exact("date_n_t", E, ["+A%nB%tC%%"], "embedded %n CR and %t tab")
    add_date_exact("date_empty_fmt", E, ["+"], "bare + is empty format")
    add_date_exact("date_pluslit", E, ["+%F+%T"], "literal + inside format")
    add_date_exact("date_space_fmt", E, ["+%F %T"], "quoted format with space")
    add_date_exact("date_long_lit", E,
                   ["+literal_text_0123456789-%F-%T-end"],
                   "literal text around fields")
    add_date_exact("date_uu", E, ["-u", "-u", "+%Z_%z"], "repeated -u")
    add_date_exact("date_lastfmt", E, ["+%Y", "+%m"],
                   "multiple +args: last format wins")
    add_date_exact("date_abs", E, ["-u", "+%F_%T"], note="absolute /bin/date",
                   cmd_override=f"settime {E}; /bin/date -u '+%F_%T'")
    add_date_exact("date_pipe", E, ["-u", "+%F_%T"],
                   note="date through pipe to cat", extra_tail=" | cat")
    add_date_exact("date_stdin_ignored", E, ["-u", "+%F_%T"],
                   note="date ignores piped stdin",
                   cmd_override=f"settime {E}; echo junk | date -u '+%F_%T' | cat")
    # TZ handling
    add_date_exact("date_est5", E, ["+%F_%T_%Z_%z_%s"], tz_env="EST5",
                   note="TZ=EST5 fixed -05:00")
    add_date_exact("date_est5_utc", E, ["-u", "+%F_%T_%Z_%z_%s"],
                   tz_env="EST5", note="-u overrides TZ=EST5")
    add_date_exact("date_utcm6", E, ["+%F_%T_%Z_%z"], tz_env="UTC-6",
                   note="TZ=UTC-6 POSIX sign gives +0600")
    add_date_exact("date_plus02", E, ["+%F_%T_%Z_%z"], tz_env="+02:00",
                   note="bare TZ=+02:00 extension gives +0200")
    add_date_exact("date_edt_winter", E, ["+%F_%T_%Z_%z_%s"],
                   tz_env="EST5EDT", note="TZ=EST5EDT standard time in Feb")
    add_date_exact("date_dst_spring_before", 1710053940,
                   ["+%F_%T_%Z_%z_%s"], tz_env="EST5EDT",
                   note="US DST start 01:59 EST 2024-03-10")
    add_date_exact("date_dst_spring_at", 1710054000,
                   ["+%F_%T_%Z_%z_%s"], tz_env="EST5EDT",
                   note="US DST start jumps to 03:00 EDT")
    add_date_exact("date_dst_fall_before", 1730613540,
                   ["+%F_%T_%Z_%z_%s"], tz_env="EST5EDT",
                   note="US DST end 01:59 EDT 2024-11-03")
    add_date_exact("date_dst_fall_at", 1730613600,
                   ["+%F_%T_%Z_%z_%s"], tz_env="EST5EDT",
                   note="US DST end repeats 01:00 EST")
    add_date_exact("date_dst_year_end", 1735689540,
                   ["+%F_%T_%Z_%z_%s"], tz_env="EST5EDT",
                   note="TZ EST5EDT at year end")
    add_date_exact("date_tz_empty", E, ["+%Z_%z"], tz_env="",
                   note="empty TZ falls back to /etc/timezone UTC")
    add_date_exact("date_tz_space", E, ["+%Z_%z"], tz_env=" ",
                   note="blank TZ trims empty and falls back UTC")
    add_date_exact("date_tz_bad", E, ["+%Z_%z"], tz_env="BAD",
                   note="invalid TZ silently falls back UTC")
    add_date_exact("date_1970_1m", 60, ["+%s_%F_%T_%a_%j"],
                   note="epoch 60 non-zero clock boundary")
    add_date_exact("date_1999_end", 946684740,
                   ["+%s_%F_%T_%D_%a_%j"],
                   note="1999-12-31 23:59 UTC DOW/DOY/year-end")
    add_date_exact("date_2000_leap", 951825600,
                   ["+%s_%F_%T_%a_%b_%j"],
                   note="2000-02-29 leap day")
    add_date_exact("date_2024_leap", E,
                   ["+%F_%T_%a_%b_%j_%y_%D_%R"],
                   note="2024-02-29 all civil fields")
    add_date_zero_clock("date_zero_clock", ["1970-01-01", "00:00:00"], [],
                        "epoch 0 is reported as no clock rc 1")
    add_date_zero_clock("date_zero_clock_fmt", ["1970-01-01", "00:00:00"],
                        ["+%s"], "epoch 0 no clock even with format")
    add_date_exact("date_num_settime", 1709210100,
                   ["+%s_%F_%T"], note="numeric settime + date")
    # help / usage / bad format (clock profile has a clock, so format errors
    # are reached)
    add_date_static("date_h", ["-h"], E, None, "date -h help on stdout")
    add_date_static("date_help", ["--help"], E, None, "date --help on stdout")
    add_date_static("date_help_after_fmt", ["+%F", "--help"], E, None,
                    "help after format still prints help")
    add_date_static("date_help_after_u", ["-u", "--help"], E, None,
                    "help after -u prints help")
    add_date_static("date_h_then_bad", ["-h", "-x"], E, None,
                    "help wins before later bad option")
    add_date_static("date_bad_then_h", ["-x", "-h"], E, None,
                    "bad option before help is usage rc 2")
    add_date_static("date_uh", ["-uh"], E, None,
                    "combined -uh is invalid usage rc 2")
    add_date_static("date_dd", ["--"], E, None, "-- alone is usage rc 2")
    add_date_static("date_dash", ["-"], E, None,
                    "lone - is not operand/option -> usage rc 2")
    add_date_static("date_operand", ["foo"], E, None,
                    "date takes no operand -> usage rc 2")
    add_date_static("date_yeararg", ["2024"], E, None,
                    "bare year is usage rc 2")
    add_date_static("date_pct", ["+%"], E, None, "trailing % bad format")
    add_date_static("date_pct_suffix", ["+abc%"], E, None,
                    "trailing % after literal bad format")
    add_date_static("date_bad_conversion", ["+%Q"], E, None,
                    "unknown conversion %Q bad format")
    add_date_static("date_partial_bad", ["+%F%Q"], E, None,
                    "bad conversion suppresses all formatted output")

    # ===== clock profile: time =====
    add_time_ok("time_true_concise", "time true", 0, False,
                note="concise report on fd 2")
    add_time_ok("time_p_true", "time -p true", 0, True,
                note="-p POSIX report on fd 2")
    add_time_ok("time_abs_true", "time /bin/true", 0, False,
                note="absolute child path")
    add_time_ok("time_dd_true", "time -- true", 0, False,
                note="-- ends options")
    add_time_ok("time_p_dd_true", "time -p -- true", 0, True,
                note="-p -- child")
    add_time_ok("time_pp_true", "time -p -p true", 0, True,
                note="repeated -p")
    add_time_ok("time_true_p_arg", "time true -p", 0, False,
                note="option-looking arg after command goes to child")
    add_time_ok("time_echo_p", "time -p echo -p", 0, True, b"-p\n",
                "child stdout untouched, -p forwarded as arg")
    add_time_ok("time_echo_hello", "time -p echo hello", 0, True, b"hello\n",
                "child stdout plus -p report")
    add_time_ok("time_echo_args", "time -p echo a b", 0, True, b"a b\n",
                "multiple child args")
    add_time_ok("time_echo_h", "time echo -h", 0, False, b"-h\n",
                "child arg -h is not time help")
    add_time_ok("time_path_bin", "PATH=/bin time true", 0, False,
                note="PATH=/bin finds true")
    add_time_ok("time_path_empty", "PATH= time true", 0, False,
                note="empty PATH falls back to /bin")
    add_time_ok("time_false_concise", "time false", 1, False,
                note="child exit 1 forwarded, concise report")
    add_time_ok("time_p_false", "time -p false", 1, True,
                note="child exit 1 forwarded, -p")
    add_time_ok("time_sh_exit7", "time -p sh -c 'exit 7'", 7, True,
                note="exit status 7 forwarded (runtime, not exec failure)")
    add_time_ok("time_p_sh_exit42", "time -p sh -c 'exit 42'", 42, True,
                note="exit status 42 forwarded")
    add_time_ok("time_abs_sh_exit5", "time -p /bin/sh -c 'exit 5'", 5, True,
                note="absolute /bin/sh child exit 5 forwarded")
    # time help/diagnostics
    add_time_err("time_h", "time -h", 0, TIME_USAGE,
                 "time -h usage on stderr rc 0")
    add_time_err("time_help", "time --help", 0, TIME_USAGE,
                 "time --help usage on stderr rc 0")
    add_time_err("time_h_dd_bad", "time -h -- -x", 0, TIME_USAGE,
                 "help anywhere before command wins")
    add_time_err("time_h_foo", "time -h foo", 0, TIME_USAGE,
                 "help with operand prints usage rc 0")
    add_time_err("time_x_h", "time -x -h echo", 0, TIME_USAGE,
                 "help later in option list wins over bad option")
    add_time_err("time_h_x", "time -h -x echo", 0, TIME_USAGE,
                 "help first wins over bad option")
    add_time_err("time_help_x", "time --help -x echo", 0, TIME_USAGE,
                 "--help wins over later bad option")
    add_time_err("time_noargs", "time", 2, TIME_USAGE,
                 "no command usage rc 2")
    add_time_err("time_p_only", "time -p", 2, TIME_USAGE,
                 "-p without command usage rc 2")
    add_time_err("time_dd_only", "time --", 2, TIME_USAGE,
                 "-- without command usage rc 2")
    add_time_err("time_x_only", "time -x", 2, TIME_USAGE,
                 "illegal option rc 2")
    add_time_err("time_p_x", "time -p -x true", 2, TIME_USAGE,
                 "illegal option after -p rc 2")
    add_time_err("time_ph", "time -ph true", 2, TIME_USAGE,
                 "combined -ph illegal usage rc 2")
    add_time_err("time_notfound", "time nosuch", 127,
                 b"time: nosuch: command not found\n",
                 "PATH lookup failure rc 127")
    add_time_err("time_dash", "time -", 127,
                 b"time: -: command not found\n",
                 "lone dash treated as command name rc 127")
    add_time_err("time_dd_p", "time -- -p", 127,
                 b"time: -p: command not found\n",
                 "-- makes -p a command name rc 127")
    add_time_err("time_dd_h", "time -- -h", 127,
                 b"time: -h: command not found\n",
                 "-- makes -h a command name rc 127")
    add_time_err("time_path_missing", "PATH=/nonexistent time true", 127,
                 b"time: true: command not found\n",
                 "PATH without true -> rc 127")
    add_time_err("time_abs_missing", "time -p %s/missing" % RUNROOT, 127,
                 ("time: %s/missing: command not found\n" % RUNROOT).encode(),
                 "absolute missing path rc 127")
    add_time_err("time_dir", "time /bin", 126,
                 b"time: /bin: cannot execute\n",
                 "directory exec fails EACCES? shipped says cannot execute")
    add_time_err("time_noexec_abs", "time -p %s/noexec" % RUNROOT, 126,
                 ("time: %s/noexec: cannot execute\n" % RUNROOT).encode(),
                 "non-executable file rc 126")
    add_time_err("time_noexec_path", "PATH=%s time noexec" % RUNROOT, 126,
                 b"time: noexec: cannot execute\n",
                 "PATH non-executable file rc 126")
    # time stdin / payload passthrough cases (artifacts validated after boot)
    for name, inner in ARTIFACT_CASES:
        cmd = "sh -c " + sh_quote(inner)
        add_static("time_art_" + name, "time", "clock", cmd, 0, b"", b"",
                   "time -p stdin pipe payload %s (%s)" % (name, inner))

    # ===== clock profile: uptime =====
    add_uptime("uptime_default", "uptime", False,
               "default report: up/procs/timer/cpu")
    add_uptime("uptime_abs_p", "/bin/uptime -p", True,
               "absolute /bin/uptime pretty")
    add_uptime("uptime_p", "uptime -p", True, "-p pretty report")
    add_uptime("uptime_pp", "uptime -pp", True, "repeated -p pretty")
    add_uptime("uptime_ppp", "uptime -ppp", True, "triple -p pretty")
    add_uptime("uptime_p_p", "uptime -p -p", True, "separate -p -p pretty")
    add_uptime("uptime_extra", "uptime extra", False,
               "non-option operand ignored; default report")
    add_uptime("uptime_p_extra", "uptime -p extra", True,
               "-p then operand; pretty report")
    add_uptime("uptime_extra_p", "uptime extra -p", False,
               "getopt stops at operand; -p ignored; default report")
    add_uptime("uptime_dd", "uptime --", False, "-- alone; default report")
    add_uptime("uptime_dd_p", "uptime -- -p", False,
               "-- makes -p operand; default report")
    add_uptime("uptime_dd_h", "uptime -- -h", False,
               "-- makes -h operand; default report")
    add_uptime("uptime_p_dd", "uptime -p --", True,
               "-p --; pretty report")
    add_uptime("uptime_dash", "uptime -", False,
               "lone dash operand; default report")
    add_uptime("uptime_p_dash", "uptime -p -", True,
               "-p then lone dash; pretty report")
    add_uptime("uptime_p_p_true", "uptime -p -p true", True,
               "pretty with extra operands")
    add_uptime("uptime_pipe", "uptime -p | cat", True,
               "pretty output through pipe to cat")
    add_uptime_help("uptime_h", "uptime -h", "-h usage stderr rc 0")
    add_uptime_help("uptime_help", "uptime --help", "--help usage rc 0")
    add_uptime_help("uptime_h_extra", "uptime -h extra",
                    "-h with extra usage rc 0")
    add_uptime_help("uptime_p_help", "uptime -p --help",
                    "-p --help usage rc 0")
    add_uptime_help("uptime_x_help", "uptime -x --help",
                    "help later wins over illegal option")
    add_uptime_help("uptime_help_x", "uptime --help -x",
                    "--help first wins over illegal option")
    add_uptime_help("uptime_x_h", "uptime -x -h",
                    "help later wins over illegal option")
    add_uptime_help("uptime_p_h", "uptime -p -h",
                    "-p -h usage rc 0")
    add_uptime("uptime_extra_h", "uptime extra -h", False,
               "help after operand not seen; default report")
    add_uptime_illegal("uptime_x", "uptime -x", "x",
                       "illegal option -x rc 1")
    add_uptime_illegal("uptime_px", "uptime -px", "x",
                       "combined -px illegal x rc 1")
    add_uptime_illegal("uptime_xp", "uptime -xp", "x",
                       "combined -xp illegal x rc 1")
    add_uptime_illegal("uptime_ph", "uptime -ph", "h",
                       "combined -ph illegal h rc 1")
    add_uptime_illegal("uptime_hp", "uptime -hp", "h",
                       "combined -hp illegal h rc 1")
    add_uptime_illegal("uptime_p_x", "uptime -p -x", "x",
                       "-p -x illegal x rc 1")
    add_uptime_illegal("uptime_x_p", "uptime -x -p", "x",
                       "-x -p illegal x rc 1")

    # ===== no-RTC profile =====
    add_static("nc_cal_noargs", "cal", "noclk", "cal", 1, b"", CAL_NOCLOCK,
               "no RTC -> cal no-arg fails rc 1")
    add_date_static("nc_date_default", [], None, None,
                    "no RTC -> date default fails rc 1",
                    profile="noclk", cmd="date")
    add_date_static("nc_date_u", ["-u"], None, None,
                    "no RTC -> date -u fails rc 1",
                    profile="noclk", cmd="date -u")
    add_date_static("nc_date_fmt", ["+%F"], None, None,
                    "no RTC -> date +FORMAT fails rc 1",
                    profile="noclk", cmd="date '+%F'")
    add_date_static("nc_date_badfmt_precedence", ["+%Q"], None, None,
                    "no clock error precedes bad format check",
                    profile="noclk", cmd="date '+%Q'")
    add_date_static("nc_date_help", ["--help"], None, None,
                    "date --help works without RTC",
                    profile="noclk", cmd="date --help")
    add_date_static("nc_date_bad_opt", ["-x"], None, None,
                    "date -x usage works without RTC",
                    profile="noclk", cmd="date -x")
    rc, out, err = cal_model_args(["2", "2024"])
    add_static("nc_cal_explicit", "cal", "noclk", "cal 2 2024", rc, out, err,
               "explicit cal operands work without RTC")
    add_cal_err("nc_cal_bad", ["13", "2024"],
                "cal bad operands fail rc 2 without RTC", profile="noclk")
    add_time_ok("nc_time_p_true", "time -p true", 0, True,
                note="time works without RTC (tick source only)",
                profile="noclk")
    add_time_ok("nc_time_p_false", "time -p false", 1, True,
                note="time exit forwarding without RTC", profile="noclk")
    add_uptime("nc_uptime_default", "uptime", False,
               "uptime default works without RTC", profile="noclk")
    add_uptime("nc_uptime_p", "uptime -p", True,
               "uptime -p works without RTC", profile="noclk")
    add_uptime_help("nc_uptime_help", "uptime -h",
                    "uptime help works without RTC", profile="noclk")
    # Recovery: settime works without an RTC and revives date/cal.
    E2 = 1709210040
    rc, out, err = date_model(["+%s_%F_%T_%Z"], E2, None)
    add_static("nc_settime_date", "date", "noclk",
               "settime %d; date '+%%s_%%F_%%T_%%Z'" % E2, rc, out, err,
               "settime restores date without RTC")
    add_cal_noargs_epoch("nc_settime_cal",
                         epoch_from_civil(2024, 2, 15, 12, 0, 0),
                         "settime restores cal no-arg without RTC",
                         profile="noclk")


# --------------------------------------------------------------------------
# Script generation and verification
# --------------------------------------------------------------------------

def script_for_chunk(chunk, idx, profile):
    lines = ["L=%s/l%s_%d" % (RUNROOT, profile, idx),
             "O=%s/o%s_%d" % (RUNROOT, profile, idx),
             "true > $L", "true > $O"]
    for c in chunk:
        w = ["echo A3130X:%s >> $O" % c.cid,
             "echo A3130X:%s >> $L" % c.cid,
             "%s >> $O 2>> $L" % c.cmd,
             "echo A3130R:%s=$? >> $L" % c.cid,
             "echo A3130Y:%s >> $O" % c.cid]
        for line in w:
            if len(line) > 250:
                fail("case %s wrapper line is %d chars (>250): %r" % (
                    c.cid, len(line), line))
        lines.extend(w)
    lines.append("sync")
    data = ("\n".join(lines) + "\n").encode()
    if len(data) > 2150:
        fail("chunk %d script too large (%d B) for msh" % (idx, len(data)))
    return data


def chunk_cases(cases):
    chunks = []
    cur = []
    cur_len = 0
    overhead = len("\n".join(["L=%s/l00" % RUNROOT, "O=%s/o00" % RUNROOT,
                              "true > $L", "true > $O", "sync"])) + 6
    for c in cases:
        wlen = sum(len(x) + 1 for x in (
            "echo A3130X:%s >> $O" % c.cid,
            "echo A3130X:%s >> $L" % c.cid,
            "%s >> $O 2>> $L" % c.cmd,
            "echo A3130R:%s=$? >> $L" % c.cid,
            "echo A3130Y:%s >> $O" % c.cid))
        if cur and cur_len + wlen + overhead > 1900:
            chunks.append(cur)
            cur = []
            cur_len = 0
        cur.append(c)
        cur_len += wlen
    if cur:
        chunks.append(cur)
    return chunks


def check_card_tools(a2m, card):
    listing = run_cmd([a2m, "ls", card, "/bin"]).stdout.decode("latin-1").split()
    for t in TOOLS + HELPERS:
        if t not in listing:
            fail("/bin/%s missing from card /bin" % t)
    expected = {
        "cal": ROOT / "third_party" / "src" / "maux-patched" / "build" / "cal.bin",
        "date": ROOT / "build" / "bin" / "maux-llvm" / "date.bin",
        "time": ROOT / "build" / "bin" / "maux-llvm" / "time.bin",
        "uptime": ROOT / "build" / "bin" / "maux-llvm" / "uptime.bin",
    }
    bins = {}
    for t in TOOLS:
        p = "/bin/" + t
        data = run_cmd([a2m, "cat", card, p]).stdout
        if not data:
            fail("a2minix cat card %s returned empty" % p)
        st = run_cmd([a2m, "stat", card, p]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m or not (int(m.group(1), 8) & 0o111):
            fail("card %s is not executable: %r" % (p, st))
        exp = expected[t]
        if not exp.exists():
            fail("local provenance target missing for %s: %s" % (t, exp))
        if exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-6s %5d B sha256=%s (matches local target)" % (
            t, len(data), hashlib.sha256(data).hexdigest()[:16]))
    # settime is the clock-setup helper used by date/cal cases.
    set_st = run_cmd([a2m, "stat", card, "/bin/settime"]).stdout.decode()
    m = re.search(r"mode:\s*([0-7]+)", set_st)
    if not m or not (int(m.group(1), 8) & 0o111):
        fail("card /bin/settime is not executable: %r" % set_st)
    tz = run_cmd([a2m, "cat", card, "/etc/timezone"]).stdout.strip()
    if tz != b"UTC":
        fail("card /etc/timezone is %r, expected b'UTC' (default date/TZ model)" % tz)
    return bins


def compile_sim(tmp):
    vr = Path(os.environ.get(
        "A2_VRCPU",
        "~/wozix/tools/vendor/vrEmu6502/src"))
    if not (vr / "vrEmu6502.c").exists():
        fail("vrEmu6502 source not found at %s (set A2_VRCPU)" % vr)
    sim = tmp / "sim"
    run_cmd(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
             "-I", vr, "-o", sim,
             ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
             vr / "vrEmu6502.c"], timeout=120)
    mos = (ROOT / "toolchains" / ".install" / "llvm-mos-repaired" / "bin" /
           "mos-common-clang")
    if not os.access(str(mos), os.X_OK):
        fail("missing pinned llvm-mos compiler: %s" % mos)
    sp = tmp / "sp.bin"
    run_cmd([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
             ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
             "-o", sp, ROOT / "os" / "maux" / "direct" / "test" / "sp.S"],
            timeout=120)
    return sim, sp


def run_guest(a2m, card, sim, sp, tmp, chunks, profile):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode("latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / ("run_%s.hdv" % profile)
    shutil.copyfile(str(card), str(run_card))
    run_cmd([a2m, "mkdir", run_card, RUNROOT, "--mode", "0755"])
    if profile == "clock":
        payload_tmp = tmp / "payload"
        payload_tmp.mkdir()
        for name, data in PAYLOADS.items():
            src = payload_tmp / (name + ".bin")
            src.write_bytes(data)
            run_cmd([a2m, "put", run_card, src,
                     "%s/%s.bin" % (RUNROOT, name), "--mode", "0644"])
        noexec = payload_tmp / "noexec"
        noexec.write_bytes(NOEXEC_BYTES)
        run_cmd([a2m, "put", run_card, noexec,
                 RUNROOT + "/noexec", "--mode", "0644"])
    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("%s_c%d.msh" % (profile, ci))
        src.write_bytes(script_for_chunk(ch, ci, profile))
        dst = "%s/%s_c%d.msh" % (RUNROOT, profile, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)
    master = tmp / ("%s_master.msh" % profile)
    master_bytes = ("\n".join("msh %s" % p for p in script_paths) +
                    "\nsync\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too long: %d B" % len(master_bytes))
    master.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, master,
             "%s/%s_master.msh" % (RUNROOT, profile), "--mode", "0755"])
    boot = tmp / ("boot_%s.bin" % profile)
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / ("after_%s.hdv" % profile)
    argv = [
        sim, boot, sp, run_card,
        "--mockingboard",
        "--settle", "12000000", "--max", "2500000000",
        "--save", saved,
        "--on", "a2e0$",
        'msh %s/%s_master.msh; echo A""3130DONE\\r' % (RUNROOT, profile),
        "--until", "A3130DONE",
    ]
    if profile == "clock":
        argv[4:4] = ["--nsc", "2024-01-01 00:00:00"]
    r = run_cmd(argv, timeout=300)
    if b"A3130DONE" not in r.stdout:
        fail("%s sim did not reach A3130DONE; tail=%r" % (
            profile, r.stdout[-400:]))
    os.replace(str(saved), str(run_card))
    return run_card


def verify_chunks(a2m, run_card, chunks, profile):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card,
                           "%s/o%s_%d" % (RUNROOT, profile, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card,
                           "%s/l%s_%d" % (RUNROOT, profile, ci)]).stdout
        # All maux text output is high-bit ASCII with $8D newlines; raw LF/CR
        # or low-bit bytes mean a tool bypassed maux stdio or corrupted text.
        for label, raw in (("stdout", raw_out), ("log", raw_log)):
            if b"\n" in raw or b"\r" in raw:
                fails += 1
                print("FAIL [sim] %s %s chunk %d has raw CR/LF: %r" % (
                    profile, label, ci, raw[:120]))
            low = [b for b in raw if b < 0x80]
            if low:
                fails += 1
                print("FAIL [sim] %s %s chunk %d has %d low-bit bytes "
                      "(not maux text): %r" % (
                          profile, label, ci, len(low), raw[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr_o = ("A3130X:%s\n" % c.cid).encode()
            hdr_l = hdr_o
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr_o)
            tail_o = ("A3130Y:%s\n" % c.cid).encode()
            end_o = out.find(tail_o, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail_o)
            if not log.startswith(hdr_l, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr_l)
            rmk = ("A3130R:%s=" % c.cid).encode()
            end_l = log.find(rmk, pos_l)
            if end_l < 0:
                fails += 1
                print("FAIL [sim] %s missing rc marker" % c.cid)
                break
            eol = log.find(b"\n", end_l)
            if eol < 0:
                fails += 1
                print("FAIL [sim] %s unterminated rc marker" % c.cid)
                break
            got_err = log[pos_l:end_l]
            got_rc_s = log[end_l + len(rmk):eol]
            pos_l = eol + 1
            ok = True
            if got_rc_s != str(c.rc).encode():
                ok = False
                fails += 1
                print("FAIL [sim] %s rc got %r want %d (%s)" % (
                    c.cid, got_rc_s, c.rc, c.note))
            if c.err_validator is not None:
                vf = c.err_validator(got_err)
                if vf:
                    ok = False
                    fails += len(vf)
                    print("FAIL [sim] %s dynamic stderr check (%s):" % (
                        c.cid, c.note))
                    for msg in vf[:8]:
                        print("  %s" % msg)
                    print("  got  %r" % (got_err[:300],))
            elif got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_err), len(c.err), c.note))
                print("  got  %r" % (got_err[:300],))
                print("  want %r" % (c.err[:300],))
            if c.out_validator is not None:
                vf = c.out_validator(got_out)
                if vf:
                    ok = False
                    fails += len(vf)
                    print("FAIL [sim] %s dynamic stdout check (%s):" % (
                        c.cid, c.note))
                    for msg in vf[:8]:
                        print("  %s" % msg)
                    print("  got  %r" % (got_out[:300],))
            elif got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout mismatch (%d B != %d B) (%s)" % (
                    c.cid, len(got_out), len(c.out), c.note))
                print("  got  %r" % (got_out[:300],))
                print("  want %r" % (c.out[:300],))
            if ok:
                shown = ("%d B" % len(got_out)
                         if c.out_validator is not None
                         else "%r" % (got_out[:60],))
                print("ok   [sim] %-5s %-26s rc=%d out=%-8s err=%3dB  %s" % (
                    profile, c.cid, c.rc, shown, len(got_err), c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] %s chunk %d trailing stdout at %d: %r" % (
                profile, ci, pos_o, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] %s chunk %d trailing log at %d: %r" % (
                profile, ci, pos_l, log[pos_l:pos_l + 120]))
        print("  %s chunk %d: %d cases, stdout %d B, log %d B" % (
            profile, ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def verify_artifacts(a2m, run_card):
    fails = 0
    for name, _ in ARTIFACT_CASES:
        if name == "pipe":
            data_name = "crlf"
        else:
            data_name = name
        raw_out = run_cmd([a2m, "cat", run_card,
                           "%s/out_%s" % (RUNROOT, name)]).stdout
        want = PAYLOADS[data_name]
        if raw_out != want:
            fails += 1
            print("FAIL [art] %s raw payload mismatch: got %r want %r" % (
                name, raw_out, want))
        else:
            print("ok   [art] %-5s raw stdin/pipe %-4s preserved exact bytes %r" % (
                name, data_name, raw_out))
        raw_log = run_cmd([a2m, "cat", run_card,
                           "%s/log_%s" % (RUNROOT, name)]).stdout
        if b"\n" in raw_log or b"\r" in raw_log:
            fails += 1
            print("FAIL [art] %s report log has raw CR/LF: %r" % (
                name, raw_log[:120]))
        if any(b < 0x80 for b in raw_log):
            fails += 1
            print("FAIL [art] %s report log has low-bit bytes: %r" % (
                name, raw_log[:120]))
        log = guest_norm(raw_log)
        vf = time_validator_posix(log)
        if vf:
            fails += len(vf)
            print("FAIL [art] %s time -p report log check:" % name)
            for msg in vf[:8]:
                print("  %s" % msg)
            print("  got  %r" % (log[:200],))
        else:
            print("ok   [art] %-5s time -p report log %r" % (
                name, log.decode("latin-1").replace("\n", " | ")))
    return fails


# --------------------------------------------------------------------------
# Independent model self-check
# --------------------------------------------------------------------------

def self_check_models():
    # Calendar arithmetic vectors.
    assert days_from_civil(1970, 1, 1) == 0
    assert weekday_sun(1970, 1, 1) == 4
    assert weekday_sun(2024, 2, 29) == 4
    assert weekday_sun(2000, 2, 29) == 2
    assert weekday_sun(1999, 12, 31) == 5
    assert is_leap(2000) and not is_leap(1900) and not is_leap(2100)
    assert days_in_month(2024, 2) == 29 and days_in_month(1900, 2) == 28
    feb = cal_month_lines(2, 2024)
    assert len(feb) == 8 and all(len(l) == 22 for l in feb)
    assert feb[0] == "   February 2024      ", repr(feb[0])
    assert feb[1] == "Su Mo Tu We Th Fr Sa  "
    assert feb[2] == "             1  2  3  ", repr(feb[2])
    assert feb[3] == " 4  5  6  7  8  9 10  ", repr(feb[3])
    assert feb[6] == "25 26 27 28 29        ", repr(feb[6])
    assert feb[7] == " " * 22
    sep = cal_month_lines(9, 1752)
    assert sep[2] == "                1  2  ", repr(sep[2])
    yr = cal_year_lines(2024)
    assert len(yr) == 36 and yr[0] == " " * 28 + "2024"
    assert yr[1] == cal_month_lines(1, 2024, True)[0] + \
        cal_month_lines(2, 2024, True)[0] + cal_month_lines(3, 2024, True)[0]
    assert len(yr[1]) == 66 and all(len(l) == 66 for l in yr[1:9])
    assert cal_model_args(["13", "2024"]) == (2, b"", CAL_USAGE)
    rc, out, _ = cal_model_args(["2", "2024"])
    assert rc == 0 and out.split(b"\n")[6] == b"25 26 27 28 29        "
    rc, out, _ = cal_model_args(["2", "67536"])
    assert rc == 0 and out == ("\n".join(cal_month_lines(2, 2000)) +
                               "\n").encode()
    # Date/TZ vectors.
    e = 1709210040
    assert date_model([], e, None) == (0, b"2024-02-29 12:34 UTC\n", b"")
    assert date_model(["-u"], e, "EST5") == (0, b"2024-02-29 12:34 UTC\n", b"")
    assert date_model(["+%F_%T_%Z_%z_%s"], e, None) == (
        0, b"2024-02-29_12:34:00_UTC_+0000_1709210040\n", b"")
    assert date_model(["+%Z_%z"], e, "EST5")[1] == b"EST_-0500\n"
    assert date_model(["+%Z_%z"], e, "UTC-6")[1] == b"UTC_+0600\n"
    assert date_model(["+%Z_%z"], e, "+02:00")[1] == b"UTC_+0200\n"
    assert date_model(["+%Z_%z"], e, "BAD")[1] == b"UTC_+0000\n"
    assert date_model(["+%Z_%z"], e, "")[1] == b"UTC_+0000\n"
    assert date_model(["+%Z_%z"], e, " ")[1] == b"UTC_+0000\n"
    tz_edt = active_tz("EST5EDT")
    assert tz_abbr(tz_edt, 1710053940) == "EST"
    assert tz_abbr(tz_edt, 1710054000) == "EDT"
    assert tz_abbr(tz_edt, 1730613540) == "EDT"
    assert tz_abbr(tz_edt, 1730613600) == "EST"
    assert date_model(["+%F_%T_%Z_%z_%s"], 1710053940, "EST5EDT")[1] == (
        b"2024-03-10_01:59:00_EST_-0500_1710053940\n")
    assert date_model(["+%F_%T_%Z_%z_%s"], 1710054000, "EST5EDT")[1] == (
        b"2024-03-10_03:00:00_EDT_-0400_1710054000\n")
    assert date_model(["+%s_%F_%T_%a_%j"], 946684740, None)[1] == (
        b"946684740_1999-12-31_23:59:00_Fri_365\n")
    assert date_model(["+%s_%F_%T_%a_%b_%j"], 951825600, None)[1] == (
        b"951825600_2000-02-29_12:00:00_Tue_Feb_060\n")
    assert date_model([], None, None) == (1, b"", DATE_NOCLOCK)
    assert date_model(["--help"], None, None) == (0, DATE_HELP, b"")
    assert date_model(["-x"], None, None) == (2, b"", DATE_USAGE)
    assert date_model(["+%Q"], e, None) == (2, b"", DATE_BADFMT)
    assert date_model(["+%Q"], None, None) == (1, b"", DATE_NOCLOCK)
    assert date_render("%n%t%%", e, Tz()) == "\n\t%"
    # Dynamic validators.
    good_c = guest_norm(guest_encode(b"real 0.43  user 0.00  sys 0.00\n"))
    assert time_validator_concise(good_c) == []
    assert time_validator_concise(b"real 0.43  user 0.00  sys 0.01\n")
    assert time_validator_concise(b"real 0.43  user 0.50  sys 0.00\n")
    good_p = guest_norm(guest_encode(b"real 2.61\nuser 0.13\nsys 0.00\n"))
    assert time_validator_posix(good_p) == []
    assert time_validator_posix(b"real 0.00\nuser 0.00\nsys 0.00\n")
    assert uptime_default_validator(guest_norm(guest_encode(
        b" up 00:03:42,  7 procs (3 runnable),  timer: mb-via,  "
        b"cpu(meas): 47% us, 51% sy, 1% id\n"))) == []
    assert uptime_default_validator(guest_norm(guest_encode(
        b" up 1 day, 02:03:04,  8 procs (2 runnable),  timer: coop,  "
        b"cpu(meas): 50% us, 50% sy, 0% id\n"))) == []
    assert uptime_default_validator(guest_norm(guest_encode(
        b" up 00:01:02,  7 procs (3 runnable),  timer: mb-via,  "
        b"cpu(meas): 60% us, 50% sy, 1% id\n")))
    assert uptime_pretty_validator(guest_norm(guest_encode(
        b"up 3 min, 49 sec\n"))) == []
    assert uptime_pretty_validator(guest_norm(guest_encode(
        b"up 1 hour, 2 min, 3 sec\n"))) == []
    assert uptime_pretty_validator(guest_norm(guest_encode(
        b"up 2 hours, 2 min, 3 sec\n"))) == []
    assert uptime_pretty_validator(guest_norm(guest_encode(
        b"up 1 hours, 2 min, 3 sec\n")))
    # maux wire round trip.
    raw = guest_encode(b"A\tB\n%\n")
    assert all(b >= 0x80 for b in raw) and 0x8D in raw
    assert guest_norm(raw) == b"A\tB\n%\n"


def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s "
             "(build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3130 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3130 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3130 oracle: independent model vectors self-check PASS")
    build_cases()
    by_profile = {"clock": [], "noclk": []}
    for c in CASES:
        if c.profile not in by_profile:
            fail("unknown profile: %s" % c.profile)
        by_profile[c.profile].append(c)
    counts = {}
    for c in CASES:
        key = (c.profile, c.tool)
        counts[key] = counts.get(key, 0) + 1
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3130-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        total_fails = 0
        total_ran = 0
        for profile in ("clock", "noclk"):
            cases = by_profile[profile]
            chunks = chunk_cases(cases)
            print("A2-3130 %s matrix: %d cases in %d msh chunks: %s" % (
                profile, len(cases), len(chunks),
                " ".join("%s=%d" % (t, counts.get((profile, t), 0))
                         for t in TOOLS)))
            run_card = run_guest(a2m, CARD, sim, sp, tmp, chunks, profile)
            fails, ran = verify_chunks(a2m, run_card, chunks, profile)
            total_fails += fails
            total_ran += ran
            if profile == "clock":
                total_fails += verify_artifacts(a2m, run_card)
            for t in TOOLS:
                got = run_cmd([a2m, "cat", run_card, "/bin/" + t]).stdout
                if got != bins[t]:
                    total_fails += 1
                    print("FAIL [sim] %s run card /bin/%s changed during suite" % (
                        profile, t))
            fsck = run_cmd([a2m, "fsck", run_card], allow_fail=True)
            if fsck.returncode != 0 or b"clean" not in fsck.stdout:
                total_fails += 1
                print("FAIL [sim] %s run card fsck rc=%d out=%r" % (
                    profile, fsck.returncode, fsck.stdout[:200]))
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            total_fails += 1
            print("FAIL [sim] source card was modified")
        if total_fails:
            print("A2-3130: FAIL (%d checks, %d cases on card)" % (
                total_fails, total_ran))
            return 1
        print("A2-3130: PASS (%d cases/2 boots, clock+noclk; shipped "
              "/bin/{cal,date,time,uptime} on %s) (%s)" % (
                  total_ran, CARD,
                  " ".join("%s=%d" % (
                      t, counts.get(("clock", t), 0) +
                      counts.get(("noclk", t), 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3130: FAIL: %s" % exc)
        if os.environ.get("A2_3130_DEBUG"):
            raise
        sys.exit(1)
