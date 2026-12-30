#!/usr/bin/env python3
"""A2-3140: option/edge coverage for shipped /bin/{stty,tty,mesg,wall}.

Executes the actual 65C02 binaries from the direct-workstation card on the
standalone direct-boot sim (vrEmu6502), with no MAME and no host GNU mocks.
Every expected value is produced by an independent Python model of the
shipped command contract (stty's SSC/console parser and register arithmetic,
tty's fdstat result, mesg's utmp session/nomsg rules, wall's cli_help,
argv/stdin body rules, line sanitizer, utmp delivery and SSC wire bytes).

Coverage:
  * tty: /dev/tty1-tty4, /dev/ttya0 with the card, /dev/null/file/pipe/
    bare stdin, closed stdin, all operand/help/usage rejections.
  * stty: console mode reports/sets on a real tty stdout (screen oracle),
    serial reports and no-card/slot errors, baud/framing aliases and edge
    values, parse/help precedence, console-verb-with-file-stdout errors,
    netd-held line refusals and -F overrides, ACIA command tap and final
    STATE 69/B3 oracles.
  * mesg: no-record forms, argument validation, setuid 4755 provenance,
    login -f apple session clean/ dirty n/y query and set sequences,
    utmp nomsg byte updates, is y/is n stdout and exit status.
  * wall: argv join/empty/space/help-precedence cases, stdin LF/CR/$8D/
    CRLF/NUL/control/high-bit/TAB and 317-byte clamp, pipes, MAUX_TTY
    fallback headers, utmp fixture delivery across open/dead/invalid/
    UT_MAX/all-nomsg/root-exempt cases, SSC wire oracle for ttya0,
    apple allowed vs blocked, and no-recipient rc 1.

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

ROOT = Path(__file__).resolve().parent.parent
CARD = Path(os.environ.get(
    "A2_3140_HDV", str(ROOT / "build" / "disks" / "maux-direct-workstation.hdv")))
A2MINIX = Path(os.environ.get(
    "A2_MINIX", str(ROOT / "build" / "tools" / "a2minix")))
RUNROOT = "/root/a3140"
TOOLS = ("stty", "tty", "mesg", "wall")
HELPERS = ("cat", "clear", "cp", "echo", "login", "msh", "service", "sh",
           "sleep", "sync", "true")

STTY_USAGE = (b"usage: stty [-f /dev/ttya0] [-s slot] [-F] [BAUD] [FRAMING] "
              b"[raw|cooked|[-]echo|[-]opost|sane]\n")
TTY_USAGE = b"usage: tty\n"
MESG_USAGE = b"usage: mesg [y|n]\n"
MESG_NORECORD = b"mesg: this session has no record in utmp\n"
WALL_USAGE = b"usage: wall [message...]\n"
SSC_BANNER = b"\r\nWozix ttya0 -- press Return\r\n"


def fail(msg):
    print("A2-3140: FAIL: %s" % msg)
    sys.exit(1)


# --------------------------------------------------------------------------
# maux text wire format (newline is $8D, every text byte has bit 7 set)
# --------------------------------------------------------------------------

def guest_norm(raw):
    out = bytearray()
    for b in raw:
        c = b & 0x7F
        out.append(0x0A if b == 0x8D or c in (0x0A, 0x0D) else c)
    return bytes(out)


def guest_encode(norm):
    out = bytearray()
    for b in norm:
        if b > 0x7F:
            fail("internal: non-ASCII byte %#x in model text" % b)
        out.append(0x8D if b == 0x0A else (b | 0x80))
    return bytes(out)


def run_cmd(argv, timeout=600, allow_fail=False, cwd=None, env=None):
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
        return '""'
    if re.fullmatch(r"[A-Za-z0-9_./:=+,-]+", s):
        return s
    return "'" + s.replace("'", "'\"'\"'") + "'"


def shell_join(cmd, args):
    return " ".join([cmd] + [sh_quote(a) for a in args])


# --------------------------------------------------------------------------
# Independent command/contract models
# --------------------------------------------------------------------------

def ascii_lower(s):
    return "".join(chr(ord(c) | 0x20) if "A" <= c <= "Z" else c for c in s)


def cli_help_scan(args):
    """argv includes program name at index 0."""
    for a in args[1:]:
        if not a or a[0] != "-":
            break
        if a == "--":
            break
        if a == "--help":
            return True
        if a == "-h":
            return True
    return False


# ---- tty ----

def tty_model(args):
    if args:
        return 2, b"", TTY_USAGE
    fail("internal: tty_model needs a stdin mode")


# ---- stty ----

STTY_VERBS = {
    "raw": (0, 1),
    "-raw": (1, 0),
    "cooked": (1, 0),
    "echo": (2, 0),
    "-echo": (0, 2),
    "opost": (4, 0),
    "-opost": (0, 4),
    "sane": (7, 0),
}
SSC_BAUDS = (115200, 50, 75, 109, 134, 150, 300, 600,
             1200, 1800, 2400, 3600, 4800, 7200, 9600, 19200)


def st_digits(s):
    return bool(s) and all("0" <= c <= "9" for c in s)


def ssc_baud_code(s):
    if not s:
        return -1
    v = 0
    for ch in s:
        if ch < "0" or ch > "9" or v > 100000:
            return -1
        v = v * 10 + (ord(ch) - ord("0"))
    if v == 110:
        v = 109
    if v == 135:
        v = 134
    for i, b in enumerate(SSC_BAUDS):
        if b == v:
            return i
    return -1


def ssc_framing(s):
    if len(s) != 3:
        return None
    if not ("5" <= s[0] <= "8"):
        return None
    p = chr(ord(s[1]) | 0x20)
    if p not in "noems":
        return None
    if s[2] not in "12":
        return None
    return int(s[0]), p, int(s[2])


def ssc_control_bits(bits, stop, code):
    c = 0x10 | (code & 0x0F)
    c |= ((8 - bits) << 5) & 0xFF
    if stop == 2:
        c |= 0x80
    return c & 0xFF


def ssc_command_bits(parity, low):
    mode = {"o": 0x20, "e": 0x60, "m": 0xA0, "s": 0xE0}.get(parity, 0)
    return (mode | (low & 0x1F)) & 0xFF


def stty_console_report(state):
    ic, ec, op = state
    return ((b"ICANON " if ic else b"-ICANON ") +
            (b"ECHO " if ec else b"-ECHO ") +
            (b"OPOST\n" if op else b"-OPOST\n"))


def stty_model(args, card_present, netd_alive, stdout_console=False,
               console_state=(False, False, True)):
    """Return dict(rc, out, err, tap, ssc_state, console_state)."""
    full = ["stty"] + args
    res = dict(rc=0, out=b"", err=b"", tap=None, ssc_state=None,
               console_state=console_state)
    if cli_help_scan(full):
        res["err"] = STTY_USAGE
        return res

    serial = False
    force = False
    slot = 0
    setm = 0
    clrm = 0
    have_code = False
    code = 0
    have_frame = False
    frame = (8, "n", 1)
    bad = None
    i = 0
    while i < len(args):
        a = args[i]
        if a == "-f":
            i += 1
            if i >= len(args) or ascii_lower(args[i]) != "/dev/ttya0":
                bad = "-f takes /dev/ttya0"
                break
            serial = True
        elif a == "-F":
            force = True
        elif a == "-s":
            i += 1
            if (i >= len(args) or len(args[i]) != 1 or
                    args[i][0] < "1" or args[i][0] > "7"):
                bad = "-s takes a slot, 1 to 7"
                break
            slot = ord(args[i][0]) - ord("0")
        else:
            low = ascii_lower(a)
            if low in STTY_VERBS:
                vset, vclr = STTY_VERBS[low]
                setm = (setm & ~vclr) | vset
                clrm = (clrm & ~vset) | vclr
            elif st_digits(a):
                c = ssc_baud_code(a)
                if c < 0:
                    bad = "unsupported baud rate"
                    break
                have_code = True
                code = c
            elif ssc_framing(a) is not None:
                have_frame = True
                frame = ssc_framing(a)
            else:
                bad = "unknown argument"
                break
        i += 1
    if bad is not None:
        res["rc"] = 2
        res["err"] = b"stty: " + bad.encode() + b"\n" + STTY_USAGE
        return res
    if serial:
        if setm or (clrm & ~1):
            res["rc"] = 2
            res["err"] = (b"stty: /dev/ttya0 is always raw: "
                          b"no console modes\n" + STTY_USAGE)
            return res
        clrm = 0

    line_change = have_code or have_frame
    if slot:
        reg_slot = slot if (card_present and slot == 2) else 0
    else:
        reg_slot = 2 if card_present else 0
    reg = bool(reg_slot)

    if line_change:
        if not reg:
            res["rc"] = 1
            res["err"] = b"stty: no Super Serial Card\n"
            return res
        if not force and netd_alive:
            res["rc"] = 1
            res["err"] = (b"stty: netd or pppnetd holds the line "
                          b"(-F changes it)\n")
            return res
        # The sim's ACIA register readback is 0/0 (external clock, 8n1,
        # DTR off); stty_registers starts from that and keeps RX IRQ on.
        old_command, old_control = 0, 0
        bits = 8 - ((old_control >> 5) & 3)
        stop = 2 if (old_control & 0x80) else 1
        if old_command & 0x20:
            parity = "oems"[old_command >> 6]
        else:
            parity = "n"
        nc_code = (old_control & 0x0F) if (old_control & 0x10) else 14
        if have_code:
            nc_code = code
        if have_frame:
            bits, parity, stop = frame
        lowcmd = ((old_command & 0x1F) & ~0x02
                  if (old_command & 0x01) else 0x09)
        nc = ssc_control_bits(bits, stop, nc_code)
        ncmd = ssc_command_bits(parity, lowcmd)
        res["tap"] = ncmd
        res["ssc_state"] = (ncmd, nc)

    if setm or clrm:
        if not stdout_console:
            res["rc"] = 1
            res["err"] = b"stty: stdout is not a console\n"
            return res
        ic, ec, op = console_state
        if setm & 1:
            ic = True
        if clrm & 1:
            ic = False
        if setm & 2:
            ec = True
        if clrm & 2:
            ec = False
        if setm & 4:
            op = True
        if clrm & 4:
            op = False
        console_state = (ic, ec, op)
        res["console_state"] = console_state

    if len(args) == 0 or (serial and not line_change and not setm and not clrm):
        if reg:
            line = (b"ttya0: slot 2, external clock baud, 8n1, DTR off" +
                    (b", held by netd/pppnetd" if netd_alive else b"") +
                    b"\n")
        else:
            line = b"ttya0: no Super Serial Card\n"
        res["out"] += line
        if not serial and stdout_console:
            res["out"] += stty_console_report(console_state)
    return res


# ---- mesg ----

def mesg_model(args, has_record, nomsg=False):
    """Return (rc, out, err, new_nomsg)."""
    if len(args) > 1:
        return 2, b"", MESG_USAGE, nomsg
    if len(args) == 1 and args[0] not in ("y", "n"):
        return 2, b"", MESG_USAGE, nomsg
    if not has_record:
        return 2, b"", MESG_NORECORD, nomsg
    if len(args) == 0:
        return (1 if nomsg else 0,
                b"is n\n" if nomsg else b"is y\n", b"", nomsg)
    if args[0] == "n":
        return 1, b"", b"", True
    return 0, b"", b"", False


# ---- wall ----

def translate_stdin(data):
    out = bytearray()
    for b in data:
        c = b & 0x7F
        out.append(0x0A if c == 0x0D else c)
    return bytes(out)


def msg_line(text, maxlen):
    out = bytearray()
    n = 0
    for b in text:
        if n >= maxlen - 3:
            break
        if b in (0x0A, 0x0D):
            break
        c = b & 0x7F
        if c == 0x09 or (0x20 <= c < 0x7F):
            out.append(c)
        else:
            out.append(ord("?"))
        n += 1
    out += b"\r\n"
    return bytes(out)


def wall_split(body):
    out = bytearray()
    start = 0
    n = len(body)
    for i in range(n + 1):
        if i == n or body[i] == 0x0A:
            if i > start or i < n:
                out += msg_line(body[start:i], 360 - len(out))
            start = i + 1
    return bytes(out)


def wall_argv_body(args):
    body = bytearray()
    for idx, arg in enumerate(args):
        b = arg.encode("latin1")
        if idx > 0:
            body.append(0x20)
        k = len(b)
        if len(body) + k + 2 >= 320:
            k = 320 - 3 - len(body)
        if k < 0:
            fail("internal: wall argv clamp went negative (avoided crash case)")
        body += b[:k]
    return bytes(body)


def wall_header(user, line):
    out = bytearray(b"\r\nMessage from ")
    n = len(out)
    for ch in user.encode("latin1"):
        if n < 40:
            out.append(ch)
            n += 1
    out.append(ord("@"))
    n += 1
    for ch in line.encode("latin1"):
        if n < 52:
            out.append(ch)
            n += 1
    out += b"\r\n"
    return bytes(out)


def msg_line_ok(line):
    if not line.startswith("tty") or len(line) < 4:
        return False
    for i, ch in enumerate(line):
        if i < 3:
            continue
        if not (("0" <= ch <= "9") or ("a" <= ch <= "z")) or i > 8:
            return False
    return True


def utmp_rec(line, pid=1, getty=66, user="root", login=0, nomsg=0,
             typ=1, magic=0xA2):
    r = bytearray(32)
    r[0] = magic
    r[1] = typ
    r[2] = pid & 0xFF
    r[3] = getty & 0xFF
    lb = line.encode("latin1")
    ub = user.encode("latin1")
    if len(lb) > 10 or len(ub) > 12:
        fail("internal: utmp field too long %r/%r" % (line, user))
    r[4:4 + len(lb)] = lb
    r[14:14 + len(ub)] = ub
    r[26:30] = int(login).to_bytes(4, "little")
    r[30] = nomsg & 0xFF
    return bytes(r)


def ut_decode_records(data):
    recs = []
    off = 0
    while off + 32 <= len(data):
        r = data[off:off + 32]
        off += 32
        if r[0] != 0xA2 or r[1] != 1:
            continue
        lineb = r[4:14]
        userb = r[14:26]
        line = lineb.split(b"\x00", 1)[0].decode("latin1")
        user = userb.split(b"\x00", 1)[0].decode("latin1")
        recs.append(dict(
            typ=r[1], pid=r[2], getty=r[3], line=line, user=user,
            login=int.from_bytes(r[26:30], "little"),
            nomsg=(r[30] == 1)))
    return recs


def ut_read_any(data, maxn=8):
    recs = []
    off = 0
    while off + 32 <= len(data):
        if len(recs) >= maxn:
            break
        r = data[off:off + 32]
        off += 32
        if r[0] != 0xA2 or r[1] != 1:
            continue
        lineb = r[4:14].split(b"\x00", 1)[0].decode("latin1")
        userb = r[14:26].split(b"\x00", 1)[0].decode("latin1")
        recs.append(dict(
            typ=r[1], pid=r[2], getty=r[3], line=lineb, user=userb,
            login=int.from_bytes(r[26:30], "little"),
            nomsg=(r[30] == 1)))
    return recs


def wall_alive_pid(pid):
    return pid == 1


def wall_sendable(line):
    if line == "ttya0":
        return True
    return line in ("tty1", "tty2", "tty3", "tty4")


def wall_model(args, stdin_raw=None, fixture=b"", sender="root", myline="tty1"):
    """Return (rc, out, err, wire_bytes).  args excludes the program name."""
    full = ["wall"] + args
    if cli_help_scan(full):
        return 0, b"", WALL_USAGE, b""
    if args and args[0] and args[0][0] == "-":
        return 2, b"", WALL_USAGE, b""
    if args:
        body = wall_split(wall_argv_body(args))
    else:
        if stdin_raw is None:
            fail("internal: wall_model stdin case needs stdin_raw")
        body = wall_split(translate_stdin(stdin_raw[:317]))
    head = wall_header(sender, myline)
    recs = ut_read_any(fixture, 8)
    is_root = (sender == "root")
    sent = 0
    wire = bytearray()
    for u in recs:
        if not wall_alive_pid(u["pid"]) or not msg_line_ok(u["line"]) or \
                not (is_root or not u["nomsg"]):
            continue
        if wall_sendable(u["line"]):
            if u["line"] == "ttya0":
                wire += head + body
            sent += 1
    for k in range(1, 5):
        name = "tty%d" % k
        covered = any(u["line"] == name and wall_alive_pid(u["pid"])
                      for u in recs)
        if not covered and wall_sendable(name):
            sent += 1
    return (0 if sent else 1), b"", b"", bytes(wire)


def env_ttyname(val):
    if val is not None and len(val) == 4 and val[:3] == "tty" and val[3] in "1234":
        return val
    return "?"


# --------------------------------------------------------------------------
# Fixtures and payloads (model inputs and card files)
# --------------------------------------------------------------------------

FIX_OPEN_RECS = (
    utmp_rec("ttya0", pid=1, nomsg=0),
    utmp_rec("tty1", pid=1, nomsg=0),
    utmp_rec("tty3", pid=1, nomsg=0),
    utmp_rec("tty4", pid=1, nomsg=0),
)
FIX_OPEN = b"".join(FIX_OPEN_RECS)
FIX_ALL = b"".join(utmp_rec(l, pid=1, nomsg=1)
                   for l in ("ttya0", "tty1", "tty2", "tty3", "tty4"))
FIX_DEAD = b"".join([
    utmp_rec("ttya0", pid=250, nomsg=0),
    utmp_rec("foo", pid=1, nomsg=0),
    utmp_rec("tty", pid=1, nomsg=0),
    utmp_rec("ttyA", pid=1, nomsg=0),
    utmp_rec("tty1!", pid=1, nomsg=0),
    utmp_rec("../ttya0", pid=1, nomsg=0),
    utmp_rec("ttyq", pid=1, nomsg=0),
])
FIX_UT8 = b"".join([utmp_rec("ttyq", pid=1, nomsg=0)] * 7 +
                   [utmp_rec("ttya0", pid=1, nomsg=0)])
FIX_UT9 = b"".join([utmp_rec("ttyq", pid=1, nomsg=0)] * 8 +
                   [utmp_rec("ttya0", pid=1, nomsg=0)])
FIXTURES = {
    "fix_open": FIX_OPEN,
    "fix_all": FIX_ALL,
    "fix_dead": FIX_DEAD,
    "fix_ut8": FIX_UT8,
    "fix_ut9": FIX_UT9,
}


def fixture_with_apple(fixture, nomsg):
    recs = [u for u in ut_decode_records(fixture) if u["line"] != "tty2"]
    recs.append(dict(typ=1, pid=1, getty=1, line="tty2", user="apple",
                     login=1, nomsg=bool(nomsg)))
    out = bytearray()
    for u in recs:
        out += utmp_rec(u["line"], pid=u["pid"], getty=u["getty"],
                        user=u["user"], login=u["login"],
                        nomsg=1 if u["nomsg"] else 0, typ=u["typ"])
    return bytes(out)


PAYLOADS = {
    "empty": b"",
    "lf": b"alpha\nbeta\n",
    "lf_noeol": b"alpha\nbeta",
    "cr": b"alpha\rbeta",
    "cr_only": b"\r",
    "lf_only": b"\n",
    "crlf": b"alpha\r\nbeta\r\n",
    "crlf_only": b"\r\n",
    "8d": b"alpha\x8dbeta",
    "8d_only": b"\x8d",
    "8d_lf": b"\x8d\n",
    "mixed": b"a\tb\x01c\x7fd\xc1\xc2e\xff\nsecond line",
    "nul": b"a\x00b\n",
    "blanklines": b"a\n\nb\n",
    "crlfmix": b"one\rtwo\r\nthree\x8dfour\nend",
    "longline": b"L" * 400,
    "longmulti": b"A" * 200 + b"\n" + b"B" * 200,
}

APPLE_DIR = "/home/apple/a3140/m"
APPLE_AM1 = """D=/home/apple/a3140/m
mesg > $D/a1 2> $D/a1e; echo $? > $D/a1r
mesg n > $D/a2 2> $D/a2e; echo $? > $D/a2r
mesg > $D/a3 2> $D/a3e; echo $? > $D/a3r
exit
"""
APPLE_AM2 = """D=/home/apple/a3140/m
mesg n > $D/b1 2> $D/b1e; echo $? > $D/b1r
mesg x > $D/b2 2> $D/b2e; echo $? > $D/b2r
mesg > $D/b3 2> $D/b3e; echo $? > $D/b3r
exit
"""
APPLE_AM3 = """D=/home/apple/a3140/m
mesg y > $D/c1 2> $D/c1e; echo $? > $D/c1r
mesg > $D/c2 2> $D/c2e; echo $? > $D/c2r
mesg Y > $D/c3 2> $D/c3e; echo $? > $D/c3r
mesg > $D/c4 2> $D/c4e; echo $? > $D/c4r
exit
"""
APPLE_AO = """D=/home/apple/a3140/m
mesg n > $D/wa1 2> $D/wa1e; echo $? > $D/wa1r
MAUX_TTY=tty2 wall appleopen > $D/wa2 2> $D/wa2e; echo $? > $D/wa2r
exit
"""
APPLE_AB = """D=/home/apple/a3140/m
mesg n > $D/wb1 2> $D/wb1e; echo $? > $D/wb1r
MAUX_TTY=tty2 wall appleblocked > $D/wb2 2> $D/wb2e; echo $? > $D/wb2r
exit
"""
APPLE_SCRIPTS = {
    "am1": APPLE_AM1,
    "am2": APPLE_AM2,
    "am3": APPLE_AM3,
    "ao": APPLE_AO,
    "ab": APPLE_AB,
}
APPLE_EXPECTED = {
    "a1": b"is y\n", "a1e": b"", "a1r": b"0\n",
    "a2": b"", "a2e": b"", "a2r": b"1\n",
    "a3": b"is n\n", "a3e": b"", "a3r": b"1\n",
    "b1": b"", "b1e": b"", "b1r": b"1\n",
    "b2": b"", "b2e": MESG_USAGE, "b2r": b"2\n",
    "b3": b"is n\n", "b3e": b"", "b3r": b"1\n",
    "c1": b"", "c1e": b"", "c1r": b"0\n",
    "c2": b"is y\n", "c2e": b"", "c2r": b"0\n",
    "c3": b"", "c3e": MESG_USAGE, "c3r": b"2\n",
    "c4": b"is y\n", "c4e": b"", "c4r": b"0\n",
    "wa1": b"", "wa1e": b"", "wa1r": b"1\n",
    "wa2": b"", "wa2e": b"", "wa2r": b"0\n",
    "wb1": b"", "wb1e": b"", "wb1r": b"1\n",
    "wb2": b"", "wb2e": b"", "wb2r": b"1\n",
}


# --------------------------------------------------------------------------
# Case construction
# --------------------------------------------------------------------------

@dataclasses.dataclass
class Case:
    cid: str
    tool: str
    profile: str
    cmd: str
    rc: int
    out: bytes = b""
    err: bytes = b""
    note: str = ""
    wire: bytes = b""
    prelude: tuple = ()


CONSOLE_CASES = []
SSC_CASES = []
SSc_TAPS = []           # filled in case order while building ssc stty cases
SSC_FINAL_STATE = [None, None]
SEEN_IDS = set()


def add_case(profile, cid, tool, cmd, rc, out=b"", err=b"", note="",
             wire=b"", prelude=()):
    if cid in SEEN_IDS:
        fail("duplicate case id %s" % cid)
    SEEN_IDS.add(cid)
    c = Case(cid=cid, tool=tool, profile=profile, cmd=cmd, rc=rc,
             out=out, err=err, note=note, wire=wire,
             prelude=tuple(prelude))
    (CONSOLE_CASES if profile == "console" else SSC_CASES).append(c)
    return c


def add_stty(profile, cid, args, card_present, netd_alive=False,
             stdout_console=False, console_state=(False, False, True),
             note="", prelude=()):
    res = stty_model(args, card_present, netd_alive,
                     stdout_console=stdout_console,
                     console_state=console_state)
    cmd = shell_join("stty", args)
    add_case(profile, cid, "stty", cmd, res["rc"], res["out"], res["err"],
             note, prelude=prelude)
    if profile == "ssc":
        if res["tap"] is not None:
            SSc_TAPS.append(res["tap"])
        if res["ssc_state"] is not None:
            SSC_FINAL_STATE[0], SSC_FINAL_STATE[1] = res["ssc_state"]
    return res


def add_tty(profile, cid, cmd, rc, out=b"", err=b"", note="", prelude=()):
    add_case(profile, cid, "tty", cmd, rc, out, err, note, prelude=prelude)


def add_mesg(profile, cid, args, has_record=False, nomsg=False, note=""):
    rc, out, err, _ = mesg_model(args, has_record, nomsg)
    add_case(profile, cid, "mesg", shell_join("mesg", args), rc, out, err,
             note)


def add_wall(profile, cid, args, cmd, stdin_raw=None, fixture=b"",
             sender="root", myline="tty1", note="", prelude=()):
    rc, out, err, wire = wall_model(args, stdin_raw=stdin_raw,
                                     fixture=fixture, sender=sender,
                                     myline=myline)
    add_case(profile, cid, "wall", cmd, rc, out, err, note, wire=wire,
             prelude=prelude)


def add_setup(profile, cid, cmd, note=""):
    add_case(profile, cid, "setup", cmd, 0, b"", b"", note)


def add_wall_payload(cid, payload_name, fixture=FIX_OPEN, sender="root",
                     myline="tty1", note=""):
    data = PAYLOADS[payload_name]
    add_wall("ssc", cid, [], "wall < $P/%s" % payload_name,
             stdin_raw=data, fixture=fixture, sender=sender, myline=myline,
             note=note or ("wall stdin %s -> line/CRLF model" % payload_name))


def add_wall_pipe(cid, payload_name, fixture=FIX_OPEN, note=""):
    data = PAYLOADS[payload_name]
    add_wall("ssc", cid, [], "cat $P/%s | wall" % payload_name,
             stdin_raw=data, fixture=fixture,
             note=note or ("cat | wall pipe %s" % payload_name))


def login_cmd(script):
    return ("sh -c 'login -f apple -l tty2 -r < %s/%s.msh "
            "> /dev/null 2>&1'" % (RUNROOT, script))


def build_console_cases():
    # ---- tty ----
    add_tty("console", "tty1", "tty < /dev/tty1", 0, b"/dev/tty1\n",
            note="tty console device 1")
    add_tty("console", "tty2", "tty < /dev/tty2", 0, b"/dev/tty2\n",
            note="tty console device 2")
    add_tty("console", "tty3", "tty < /dev/tty3", 0, b"/dev/tty3\n",
            note="tty console device 3")
    add_tty("console", "tty4", "tty < /dev/tty4", 0, b"/dev/tty4\n",
            note="tty console device 4")
    add_tty("console", "tty_null", "tty < /dev/null", 1, b"not a tty\n",
            note="tty /dev/null is not a tty rc1")
    add_tty("console", "tty_file", "tty < /etc/passwd", 1, b"not a tty\n",
            note="tty regular file is not a tty rc1")
    add_tty("console", "tty_empty", "tty < $P/empty", 1, b"not a tty\n",
            note="tty empty file is not a tty rc1")
    add_tty("console", "tty_lf", "tty < $P/lf", 1, b"not a tty\n",
            note="tty payload file is not a tty rc1")
    add_tty("console", "tty_pipe", "cat $P/lf | tty", 1, b"not a tty\n",
            note="tty pipe is not a tty rc1")
    add_tty("console", "tty_default", "tty", 1, b"not a tty\n",
            note="tty bare relay fd is not a console tty")
    add_tty("console", "tty_closed", "tty <&-", 2, b"", b"",
            note="tty closed stdin rc2 silent")
    add_tty("console", "tty_closed0", "tty 0<&-", 2, b"", b"",
            note="tty 0<&- closed stdin rc2 silent")
    for cid, cmd, note in (
        ("tty_extra", "tty extra", "tty extra operand usage rc2"),
        ("tty_h", "tty -h", "tty -h usage rc2 (no help flag)"),
        ("tty_help", "tty --help", "tty --help usage rc2"),
        ("tty_s", "tty -s", "tty -s usage rc2"),
        ("tty_dash", "tty -", "tty - operand usage rc2"),
        ("tty_dd", "tty --", "tty -- operand usage rc2"),
        ("tty_x", "tty -x", "tty -x usage rc2"),
        ("tty_2args", "tty a b", "tty two operands usage rc2"),
        ("tty_emptyarg", "tty ''", "tty empty operand usage rc2"),
    ):
        add_tty("console", cid, cmd, 2, b"", TTY_USAGE, note=note)

    # ---- stty with no SSC and stdout redirected to a file ----
    NOCARD = [
        ("stty_nc_bare", [], "stty no card reports only serial line rc0"),
        ("stty_nc_f", ["-f", "/dev/ttya0"],
         "stty -f reports no card rc0"),
        ("stty_nc_s1", ["-s", "1"], "stty -s 1 silent rc0"),
        ("stty_nc_s2", ["-s", "2"], "stty -s 2 silent rc0"),
        ("stty_nc_s3", ["-s", "3"], "stty -s 3 silent rc0"),
        ("stty_nc_s2f", ["-s", "2", "-f", "/dev/ttya0"],
         "stty -s 2 -f reports no card rc0"),
        ("stty_nc_fF", ["-f", "/dev/ttya0", "-F"],
         "stty -f -F reports no card rc0"),
        ("stty_nc_s2F", ["-s", "2", "-F"], "stty -s 2 -F silent rc0"),
        ("stty_nc_2400", ["2400"], "stty baud no card rc1"),
        ("stty_nc_f2400", ["-f", "/dev/ttya0", "2400"],
         "stty -f baud no card rc1"),
        ("stty_nc_2400_7E1", ["2400", "7E1"],
         "stty baud+framing no card rc1"),
        ("stty_nc_s3_2400", ["-s", "3", "2400"],
         "stty slot3 no card rc1"),
        ("stty_nc_F2400", ["-F", "2400"],
         "stty -F no card rc1"),
        ("stty_nc_2400raw", ["2400", "raw"],
         "stty line_change card check precedes console-mode failure"),
        ("stty_nc_fraw", ["-f", "/dev/ttya0", "raw"],
         "stty -f raw reports no card rc0"),
        ("stty_nc_fFraw", ["-f", "/dev/ttya0", "-F", "raw"],
         "stty -f -F raw reports no card rc0"),
        ("stty_nc_fcooked", ["-f", "/dev/ttya0", "cooked"],
         "stty -f cooked always-raw parse error rc2"),
    ]
    for cid, args, note in NOCARD:
        add_stty("console", cid, args, card_present=False, note=note)

    # Console verbs with stdout a file fail before changing the console.
    for vi, verb in enumerate(("raw", "cooked", "echo", "-echo", "opost",
                               "-opost", "sane", "-raw", "RAW", "COOKED",
                               "ECHO", "-ECHO", "OPOST", "-OPOST", "SANE",
                               "SaNe")):
        cid = "stty_file_%02d_%s" % (
            vi, re.sub(r"[^A-Za-z0-9]", "_", verb))
        add_stty("console", cid, [verb], card_present=False,
                 note="stty %s with file stdout rc1" % verb)
    add_stty("console", "stty_nc_parse_first", ["raw", "extra"],
             card_present=False,
             note="parse error before console-mode check")
    add_stty("console", "stty_nc_baud_first", ["cooked", "123"],
             card_present=False,
             note="unsupported baud parse error after verb")

    # ---- mesg with no session record ----
    NO_REC = [
        ("mesg_norec", [], "mesg query no utmp record rc2"),
        ("mesg_norec_y", ["y"], "mesg y no utmp record rc2"),
        ("mesg_norec_n", ["n"], "mesg n no utmp record rc2"),
        ("mesg_bad_x", ["x"], "mesg x usage rc2"),
        ("mesg_bad_Y", ["Y"], "mesg uppercase Y usage rc2"),
        ("mesg_bad_N", ["N"], "mesg uppercase N usage rc2"),
        ("mesg_bad_yes", ["yes"], "mesg yes usage rc2"),
        ("mesg_bad_no", ["no"], "mesg no usage rc2"),
        ("mesg_bad_yy", ["yy"], "mesg yy usage rc2"),
        ("mesg_bad_h", ["-h"], "mesg -h usage rc2 (no help flag)"),
        ("mesg_bad_help", ["--help"], "mesg --help usage rc2"),
        ("mesg_bad_dash", ["-"], "mesg - usage rc2"),
        ("mesg_bad_dd", ["--"], "mesg -- usage rc2"),
        ("mesg_bad_empty", [""], "mesg empty arg usage rc2"),
        ("mesg_bad_yn", ["y", "n"], "mesg two args usage rc2"),
        ("mesg_bad_nx", ["n", "extra"], "mesg n extra usage rc2"),
        ("mesg_bad_one", ["1"], "mesg 1 usage rc2"),
    ]
    for cid, args, note in NO_REC:
        add_mesg("console", cid, args, has_record=False, note=note)

    # ---- wall help/usage (cli_help stops at first operand or --) ----
    WALL_HELP = [
        "wall -h", "wall --help", "wall -x -h", "wall -x --help",
        "wall -h -x", "wall --help -x", "wall -h foo", "wall --help foo",
        "wall -s -h", "wall -x -y -h",
    ]
    WALL_USAGE_CMDS = [
        "wall -x", "wall --", "wall -", "wall --foo", "wall -help",
        "wall --helpfoo", "wall -H", "wall -s foo", "wall -F",
        "wall -f /dev/null", "wall -x foo -h", "wall -x -- -h",
        "wall -- -h", "wall -x -y", "wall -hfoo", "wall -x -y foo -h",
    ]
    for cmd in WALL_HELP:
        args = cmd.split()[1:]
        add_wall("console", "wall_help_" + re.sub(r"[^A-Za-z0-9]", "_",
                                                  cmd.split(None, 1)[1]),
                 args, cmd, note="wall cli_help rc0")
    for cmd in WALL_USAGE_CMDS:
        args = cmd.split()[1:]
        add_wall("console", "wall_bad_" + re.sub(r"[^A-Za-z0-9]", "_",
                                                 cmd.split(None, 1)[1]),
                 args, cmd, note="wall usage error rc2")


def build_ssc_cases():
    # ---- stty reports, serial settings and parse errors before netd ----
    pre_stty = [
        ("stty_bare", [], "stty bare reports serial line on file stdout"),
        ("stty_f", ["-f", "/dev/ttya0"], "stty -f report"),
        ("stty_f_upper", ["-f", "/DEV/TTYA0"],
         "stty -f path case-insensitive report"),
        ("stty_s2", ["-s", "2"], "stty -s 2 silent rc0"),
        ("stty_s1", ["-s", "1"], "stty -s 1 silent rc0"),
        ("stty_s3", ["-s", "3"], "stty -s 3 skipped silent rc0"),
        ("stty_s3_f", ["-s", "3", "-f", "/dev/ttya0"],
         "stty -s 3 -f reports no card rc0"),
        ("stty_s1_f", ["-s", "1", "-f", "/dev/ttya0"],
         "stty -s 1 -f reports no card rc0"),
        ("stty_f_F", ["-f", "/dev/ttya0", "-F"],
         "stty -f -F reports serial line"),
        ("stty_s2_F", ["-s", "2", "-F"], "stty -s 2 -F silent rc0"),
        ("stty_s2_2400", ["-s", "2", "2400"], "stty -s 2 2400 writes BRG"),
        ("stty_2400_7E1", ["2400", "7E1"], "stty 2400 7E1 writes cmd69/ctl3A"),
        ("stty_rep_mid", ["-f", "/dev/ttya0"],
         "stty report still reads ACIA external 8n1 DTR off"),
        ("stty_19200_5o2", ["19200", "5o2"], "stty 19200 5o2 cmd29"),
        ("stty_110_7E2", ["110", "7E2"], "stty 110 alias code3 cmd69"),
        ("stty_135_8N1", ["135", "8N1"], "stty 135 alias code4 cmd09"),
        ("stty_115200_6m2", ["115200", "6m2"],
         "stty 115200 6m2 cmdA9 ctlD0"),
        ("stty_50_5s1", ["50", "5s1"], "stty 50 5s1 cmdE9 ctl71"),
        ("stty_09600", ["09600"], "stty leading-zero baud 9600"),
        ("stty_f_8n1", ["-f", "/dev/ttya0", "8n1"], "stty -f framing only"),
        ("stty_2400_4800", ["2400", "4800"],
         "stty multiple bauds last wins"),
        ("stty_7E1_8N1", ["7E1", "8N1"],
         "stty multiple framings last wins"),
        ("stty_F_4800_pre", ["-F", "4800"],
         "stty -F without holder still writes"),
        ("stty_s2_2400_7E1", ["-s", "2", "2400", "7E1"],
         "stty slot+baud+framing combined"),
        ("stty_19200", ["19200"], "stty 19200 code15"),
        ("stty_110_plain", ["110"], "stty 110 plain baud"),
        ("stty_300_7O1", ["300", "7O1"],
         "stty uppercase framing 7O1 accepted"),
        ("stty_8O2", ["8O2"], "stty framing 8O2 only"),
        ("stty_2400_raw_nof", ["2400", "raw"],
         "line write happens before stdout-not-console failure"),
        ("stty_4800_echo_nof", ["4800", "echo"],
         "line write then console failure rc1"),
        ("stty_f_raw", ["-f", "/dev/ttya0", "raw"],
         "stty -f raw reports serial line rc0"),
        ("stty_f_F_raw", ["-f", "/dev/ttya0", "-F", "raw"],
         "stty -f -F raw reports serial line rc0"),
        ("stty_f_2400_raw", ["-f", "/dev/ttya0", "2400", "raw"],
         "stty -f baud+raw allowed serial raw rc0"),
        ("stty_f_minusraw_raw", ["-f", "/dev/ttya0", "-raw", "raw"],
         "stty -f -raw raw final clear allowed report rc0"),
    ]
    for cid, args, note in pre_stty:
        add_stty("ssc", cid, args, card_present=True, netd_alive=False,
                 note=note)

    serial_errors = [
        ("stty_f_minusraw", ["-f", "/dev/ttya0", "-raw"]),
        ("stty_f_cooked", ["-f", "/dev/ttya0", "cooked"]),
        ("stty_f_echo", ["-f", "/dev/ttya0", "echo"]),
        ("stty_f_minus_echo", ["-f", "/dev/ttya0", "-echo"]),
        ("stty_f_opost", ["-f", "/dev/ttya0", "opost"]),
        ("stty_f_minus_opost", ["-f", "/dev/ttya0", "-opost"]),
        ("stty_f_sane", ["-f", "/dev/ttya0", "sane"]),
        ("stty_f_raw_minusraw", ["-f", "/dev/ttya0", "raw", "-raw"]),
        ("stty_f_raw_minus_echo", ["-f", "/dev/ttya0", "raw", "-echo"]),
        ("stty_f_2400_cooked", ["-f", "/dev/ttya0", "2400", "cooked"]),
        ("stty_f_2400_raw_minus_echo",
         ["-f", "/dev/ttya0", "2400", "raw", "-echo"]),
    ]
    for cid, args in serial_errors:
        add_stty("ssc", cid, args, card_present=True, netd_alive=False,
                 note="serial console-mode parse error rc2, no write")

    parse_cases = [
        ("stty_h", ["-h"], "stty -h help rc0"),
        ("stty_help", ["--help"], "stty --help help rc0"),
        ("stty_x_h", ["-x", "-h"], "stty -x -h help rc0"),
        ("stty_h_x", ["-h", "-x"], "stty -h -x help rc0"),
        ("stty_help_x", ["--help", "-x"], "stty --help -x help rc0"),
        ("stty_x_help", ["-x", "--help"], "stty -x --help help rc0"),
        ("stty_s_h", ["-s", "-h"], "stty -s -h help rc0"),
        ("stty_F_h", ["-F", "-h"], "stty -F -h help rc0"),
        ("stty_f_h", ["-f", "/dev/ttya0", "-h"],
         "stty help scan stops at operand -> unknown rc2"),
        ("stty_f_help", ["-f", "/dev/ttya0", "--help"],
         "stty --help after operand -> unknown rc2"),
        ("stty_123_h", ["123", "-h"],
         "stty help scan stops at 123 -> unsupported rc2"),
        ("stty_x", ["-x"], "stty unknown argument rc2"),
        ("stty_dd", ["--"], "stty -- unknown rc2"),
        ("stty_dash", ["-"], "stty - unknown rc2"),
        ("stty_ddfoo", ["--foo"], "stty --foo unknown rc2"),
        ("stty_f_missing", ["-f"], "stty -f missing arg rc2"),
        ("stty_f_bad1", ["-f", "/dev/ttya1"], "stty -f wrong path rc2"),
        ("stty_f_bad2", ["-f", "/dev/ttya00"], "stty -f path too long rc2"),
        ("stty_f_bad3", ["-f", "/dev/null"], "stty -f null path rc2"),
        ("stty_s_missing", ["-s"], "stty -s missing arg rc2"),
        ("stty_s_0", ["-s", "0"], "stty -s 0 rc2"),
        ("stty_s_8", ["-s", "8"], "stty -s 8 rc2"),
        ("stty_s_12", ["-s", "12"], "stty -s 12 rc2"),
        ("stty_s_x", ["-s", "x"], "stty -s x rc2"),
        ("stty_s_neg1", ["-s", "-1"], "stty -s -1 rc2"),
        ("stty_baud_0", ["0"], "stty baud 0 unsupported rc2"),
        ("stty_baud_123", ["123"], "stty baud 123 unsupported rc2"),
        ("stty_baud_1100", ["1100"], "stty baud 1100 not alias rc2"),
        ("stty_baud_9601", ["9601"], "stty baud 9601 unsupported rc2"),
        ("stty_baud_999999", ["999999"], "stty baud 999999 unsupported rc2"),
        ("stty_baud_1234567", ["1234567"],
         "stty baud overflow guard unsupported rc2"),
        ("stty_baud_huge", ["10000000000"],
         "stty baud huge unsupported rc2"),
        ("stty_baud_plus", ["+9600"], "stty +9600 unknown rc2"),
        ("stty_baud_minus", ["-9600"], "stty -9600 unknown rc2"),
        ("stty_baud_suffix", ["9600x"], "stty 9600x unknown rc2"),
        ("stty_frame_9n1", ["9n1"], "stty 9n1 unknown rc2"),
        ("stty_frame_8n3", ["8n3"], "stty 8n3 unknown rc2"),
        ("stty_frame_8x1", ["8x1"], "stty 8x1 unknown rc2"),
        ("stty_frame_8n", ["8n"], "stty 8n unknown rc2"),
        ("stty_frame_8n11", ["8n11"], "stty 8n11 unknown rc2"),
        ("stty_frame_48n1", ["48n1"], "stty 48n1 unknown rc2"),
        ("stty_frame_8Z1", ["8Z1"], "stty 8Z1 unknown rc2"),
        ("stty_abc", ["abc"], "stty abc unknown rc2"),
        ("stty_empty", [""], "stty empty argument unknown rc2"),
    ]
    for cid, args, note in parse_cases:
        add_stty("ssc", cid, args, card_present=True, netd_alive=False,
                 note=note)

    # ---- start netd holder; holder refusals and -F overrides ----
    netd_pre = (
        "cp /bin/sleep $R/netd",
        "$R/netd 9999 < /dev/null > /dev/null 2>&1 &",
    )
    add_stty("ssc", "stty_hold_rep", ["-f", "/dev/ttya0"],
             card_present=True, netd_alive=True, prelude=netd_pre,
             note="netd starts; serial report includes held suffix")
    add_stty("ssc", "stty_hold_bare", [], card_present=True,
             netd_alive=True,
             note="bare stty with netd reports serial held line only")
    add_stty("ssc", "stty_hold_2400_f", ["-f", "/dev/ttya0", "2400"],
             card_present=True, netd_alive=True,
             note="held line refuses baud change rc1")
    add_stty("ssc", "stty_hold_2400", ["2400"], card_present=True,
             netd_alive=True, note="held line refuses auto-slot baud rc1")
    add_stty("ssc", "stty_hold_7E1_f", ["-f", "/dev/ttya0", "7E1"],
             card_present=True, netd_alive=True,
             note="held line refuses framing-only change rc1")
    add_stty("ssc", "stty_hold_2400_raw_f",
             ["-f", "/dev/ttya0", "2400", "raw"],
             card_present=True, netd_alive=True,
             note="held refusal precedes console-mode check")
    add_stty("ssc", "stty_hold_force_4800",
             ["-f", "/dev/ttya0", "-F", "4800"],
             card_present=True, netd_alive=True,
             note="-F forces 4800 write cmd09")
    add_stty("ssc", "stty_hold_force_2400_7E1",
             ["-f", "/dev/ttya0", "-F", "2400", "7E1"],
             card_present=True, netd_alive=True,
             note="-F forces 2400 7E1 write cmd69")
    add_stty("ssc", "stty_hold_force_19200", ["-F", "19200"],
             card_present=True, netd_alive=True,
             note="-F forces auto-slot 19200 write cmd09")
    add_stty("ssc", "stty_hold_rep2", ["-f", "/dev/ttya0"],
             card_present=True, netd_alive=True,
             note="held report after force writes")
    add_stty("ssc", "stty_hold_F_raw", ["-f", "/dev/ttya0", "-F", "raw"],
             card_present=True, netd_alive=True,
             note="serial raw report held")
    add_stty("ssc", "stty_hold_raw", ["-f", "/dev/ttya0", "raw"],
             card_present=True, netd_alive=True,
             note="serial raw without -F needs no line change, report held")
    add_stty("ssc", "stty_hold_F", ["-f", "/dev/ttya0", "-F"],
             card_present=True, netd_alive=True,
             note="serial report held with -F")
    add_stty("ssc", "stty_hold_badbaud", ["-f", "/dev/ttya0", "-F", "123"],
             card_present=True, netd_alive=True,
             note="parse error before holder check rc2")
    add_stty("ssc", "stty_hold_cooked", ["-f", "/dev/ttya0", "-F", "cooked"],
             card_present=True, netd_alive=True,
             note="serial always-raw parse error before holder rc2")

    # ---- root wall matrix under FIX_OPEN ----
    add_setup("ssc", "fix_open1", "cp $R/fix_open /var/run/utmp",
              "install FIX_OPEN utmp fixture")
    add_mesg("ssc", "mesg_ssc_norec", [], has_record=False,
             note="root session has no matching utmp record even with fixture")
    add_mesg("ssc", "mesg_ssc_norec_y", ["y"], has_record=False,
             note="root mesg y no session record rc2")

    argv_cases = [
        ("wall_hello", ["hello"], "wall single argv message"),
        ("wall_two", ["hello", "world"], "wall argv join with space"),
        ("wall_three", ["a", "b", "c"], "wall three argv join"),
        ("wall_spaces", ["hello   world"],
         "wall quoted multiple spaces preserved"),
        ("wall_lead_trail", [" lead "], "wall leading/trailing spaces kept"),
        ("wall_empty_arg", [""], "wall empty arg sends header only"),
        ("wall_empty_x", ["", "x"], "wall empty first arg joins leading space"),
        ("wall_a_empty_b", ["a", "", "b"],
         "wall empty middle arg makes double space"),
        ("wall_empty_empty", ["", ""],
         "wall two empty args produce one space"),
        ("wall_operand_help", ["foo", "--help"],
         "wall foo --help is message, not help"),
        ("wall_operand_h", ["foo", "-h"],
         "wall foo -h is message, not help"),
        ("wall_operand_x", ["hi", "-x"], "wall hi -x is message"),
        ("wall_empty_h", ["", "-h"],
         "wall empty operand then -h is message delimiter"),
        ("wall_arg200", ["A" * 200],
         "wall single 200-byte argv message"),
        ("wall_long2", ["A" * 200, "A" * 200],
         "wall argv clamp: 200 A + space + 116 A"),
    ]
    for cid, args, note in argv_cases:
        add_wall("ssc", cid, args, shell_join("wall", args),
                 fixture=FIX_OPEN, note=note)

    for name in ("empty", "lf", "lf_noeol", "cr", "cr_only", "lf_only",
                 "8d", "8d_only", "8d_lf", "crlf", "crlf_only", "mixed",
                 "nul", "blanklines", "crlfmix", "longline", "longmulti"):
        add_wall_payload("wall_in_" + name, name, fixture=FIX_OPEN)

    add_wall("ssc", "wall_in_null", [], "wall < /dev/null",
             stdin_raw=b"", fixture=FIX_OPEN,
             note="wall /dev/null stdin header only")

    add_wall_pipe("wall_pipe_lf", "lf", fixture=FIX_OPEN)
    add_wall_pipe("wall_pipe_crlf", "crlf", fixture=FIX_OPEN)
    add_wall_pipe("wall_pipe_mixed", "mixed", fixture=FIX_OPEN)
    add_wall_pipe("wall_pipe_longmulti", "longmulti", fixture=FIX_OPEN)

    env_cases = [
        ("wall_env1", "tty1", "tty1", "MAUX_TTY tty1 header root@tty1"),
        ("wall_env2", "tty2", "tty2", "MAUX_TTY tty2 header root@tty2"),
        ("wall_env3", "tty3", "tty3", "MAUX_TTY tty3 header root@tty3"),
        ("wall_env4", "tty4", "tty4", "MAUX_TTY tty4 header root@tty4"),
        ("wall_env5", "tty5", "?", "MAUX_TTY tty5 invalid -> ?"),
        ("wall_env9", "tty9", "?", "MAUX_TTY tty9 invalid -> ?"),
        ("wall_env10", "tty10", "?", "MAUX_TTY tty10 invalid -> ?"),
        ("wall_envA", "ttyA", "?", "MAUX_TTY ttyA invalid -> ?"),
        ("wall_envT", "TTY2", "?", "MAUX_TTY TTY2 invalid -> ?"),
        ("wall_envE", "", "?", "MAUX_TTY empty invalid -> ?"),
    ]
    for cid, val, myline, note in env_cases:
        args = ["env-" + cid]
        cmd = "MAUX_TTY=%s wall %s" % (sh_quote(val), sh_quote(args[0]))
        add_wall("ssc", cid, args, cmd, fixture=FIX_OPEN, myline=myline,
                 note=note)

    # ---- dead pid / invalid line / UT_MAX fixtures ----
    add_setup("ssc", "fix_dead", "cp $R/fix_dead /var/run/utmp",
              "install dead/invalid fixtures")
    add_wall("ssc", "wall_dead", ["deadcheck"], "wall deadcheck",
             fixture=FIX_DEAD,
             note="dead pid and invalid/traversal lines skipped, no ttya0 wire")
    add_setup("ssc", "fix_ut8", "cp $R/fix_ut8 /var/run/utmp",
              "install UT_MAX 8 fixture")
    add_wall("ssc", "wall_ut8", ["ut8msg"], "wall ut8msg",
             fixture=FIX_UT8,
             note="eighth record ttya0 delivered")
    add_setup("ssc", "fix_ut9", "cp $R/fix_ut9 /var/run/utmp",
              "install 9-record fixture")
    add_wall("ssc", "wall_ut9", ["ut9msg"], "wall ut9msg",
             fixture=FIX_UT9,
             note="ninth record ttya0 ignored by UT_MAX=8")

    # ---- apple sessions: mesg set/query/setuid/utmp artifacts ----
    add_setup("ssc", "fix_open_am1", "cp $R/fix_open /var/run/utmp",
              "reset fixture before apple mesg am1")
    add_case("ssc", "login_am1", "mesg", login_cmd("am1"), 0, b"", b"",
             "apple login script am1 (mesg query/n/query)")
    add_setup("ssc", "cp_utmp_am1", "cp /var/run/utmp $R/utmp_am1",
              "capture utmp after am1")
    add_setup("ssc", "fix_open_am2", "cp $R/fix_open /var/run/utmp",
              "reset fixture before apple mesg am2")
    add_case("ssc", "login_am2", "mesg", login_cmd("am2"), 0, b"", b"",
             "apple login script am2 (mesg n/x/query)")
    add_setup("ssc", "fix_open_am3", "cp $R/fix_open /var/run/utmp",
              "reset fixture before apple mesg am3")
    add_case("ssc", "login_am3", "mesg", login_cmd("am3"), 0, b"", b"",
             "apple login script am3 (mesg y/query/Y/query)")
    add_setup("ssc", "cp_utmp_am3", "cp /var/run/utmp $R/utmp_am3",
              "capture utmp after am3")

    # ---- apple wall open and blocked, then root exempt ----
    add_setup("ssc", "fix_open_ao", "cp $R/fix_open /var/run/utmp",
              "reset fixture before apple wall open")
    add_case("ssc", "login_ao", "wall", login_cmd("ao"), 0, b"", b"",
             "apple login script ao (mesg n + wall allowed)")
    # Model wire is also attached to the wrapper login case above by build
    # post-pass; we compute it here for clarity and assign to that case.
    fix_ao = fixture_with_apple(FIX_OPEN, 1)
    rc, out, err, wire_ao = wall_model(
        ["appleopen"], fixture=fix_ao, sender="apple", myline="tty2")
    if (rc, out, err) != (0, b"", b""):
        fail("internal: apple open model failed")
    SSC_CASES[-1].wire = wire_ao

    add_setup("ssc", "fix_all_ab", "cp $R/fix_all /var/run/utmp",
              "install all-nomsg fixture before apple wall block")
    add_case("ssc", "login_ab", "wall", login_cmd("ab"), 0, b"", b"",
             "apple login script ab (mesg n + wall blocked)")
    fix_ab = fixture_with_apple(FIX_ALL, 1)
    rc, out, err, wire_ab = wall_model(
        ["appleblocked"], fixture=fix_ab, sender="apple", myline="tty2")
    if (rc, out, err, wire_ab) != (1, b"", b"", b""):
        fail("internal: apple blocked model failed")
    SSC_CASES[-1].wire = wire_ab

    add_setup("ssc", "fix_all_root", "cp $R/fix_all /var/run/utmp",
              "install all-nomsg fixture before root exempt wall")
    add_wall("ssc", "wall_rootexempt", ["rootexempt"], "wall rootexempt",
             fixture=FIX_ALL, sender="root", myline="tty1",
             note="root bypasses nomsg and sends despite all-nomsg fixture")

    # ---- tty on /dev/ttya0 after stopping getty, then final serial state ----
    add_tty("ssc", "tty_a0", "tty < /dev/ttya0", 0, b"/dev/ttya0\n",
            note="tty /dev/ttya0 works after stopping getty",
            prelude=("service getty stop < /dev/null > /dev/null 2>&1",))

    add_stty("ssc", "stty_final_set", ["-f", "/dev/ttya0", "-F", "110", "7E2"],
             card_present=True, netd_alive=True,
             note="final force write 110 7E2 -> 69/B3")
    add_stty("ssc", "stty_final_rep", ["-f", "/dev/ttya0"],
             card_present=True, netd_alive=True,
             note="final serial report still held, external 8n1 DTR off")


# --------------------------------------------------------------------------
# Console tty stdout screen script (stty reports and OPOST effect)
# --------------------------------------------------------------------------

def build_console_screen():
    """Return (script_text, expected_rows, expected_log_norm)."""
    state = (False, False, True)
    rows = []
    log_norm = bytearray()
    lines = ["L=%s/clog" % RUNROOT, "true > $L",
             "clear >/dev/tty1; echo CLR=$? >> $L"]
    log_norm += b"CLR=0\n"
    ops = [
        ("report", [], "C0"),
        ("set", ["cooked"], "S1"),
        ("report", [], "C1"),
        ("set", ["echo"], "S2"),
        ("report", [], "C2"),
        ("set", ["-echo"], "S3"),
        ("report", [], "C3"),
        ("set", ["raw"], "S4"),
        ("report", [], "C4"),
        ("set", ["-raw", "echo"], "S5"),
        ("report", [], "C5"),
        ("set", ["SaNe"], "S6"),
        ("report", [], "C6"),
        ("set", ["-raw", "-echo", "-opost"], "S7"),
        ("offtest", [], None),
        ("set", ["opost"], "S8"),
        ("report", [], "C7"),
        ("set", ["raw", "echo"], "S9"),
        ("report", [], "C8"),
        ("set", ["sane", "-echo"], "S10"),
        ("report", [], "C9"),
    ]
    for kind, args, label in ops:
        if kind == "offtest":
            if state != (True, False, False):
                fail("internal: console offtest state %r" % (state,))
            lines += ["echo OFF1 >/dev/tty1",
                      "echo OFF2 >/dev/tty1",
                      "cat %s/p/lf_only >/dev/tty1" % RUNROOT]
            rows.append("OFF2")
            continue
        res = stty_model(args, card_present=False, netd_alive=False,
                         stdout_console=True, console_state=state)
        state = res["console_state"]
        if res["rc"] != 0 or res["err"]:
            fail("internal: console op %r failed model" % (args,))
        cmd = "stty" + ("" if not args else " " + " ".join(args))
        lines.append("%s >/dev/tty1; echo %s=$? >> $L" % (cmd, label))
        log_norm += ("%s=%d\n" % (label, res["rc"])).encode()
        outn = guest_norm(res["out"])
        if outn:
            for ln in outn.decode("latin1").splitlines():
                rows.append(ln)
    lines.append("sync")
    return "\n".join(lines) + "\n", rows, bytes(log_norm)


# --------------------------------------------------------------------------
# Script generation / card staging / run / verify
# --------------------------------------------------------------------------

def script_for_chunk(chunk, idx, profile):
    lines = ["R=%s" % RUNROOT, "P=%s/p" % RUNROOT,
             "L=%s/l%s_%d" % (RUNROOT, profile, idx),
             "O=%s/o%s_%d" % (RUNROOT, profile, idx),
             "true > $L", "true > $O"]
    for c in chunk:
        for pre in c.prelude:
            if len(pre) > 500:
                fail("case %s prelude line too long (%d)" % (c.cid, len(pre)))
            lines.append(pre)
        w = ["echo A3140X:%s >> $O" % c.cid,
             "echo A3140X:%s >> $L" % c.cid,
             "%s >> $O 2>> $L" % c.cmd,
             "echo A3140R:%s=$? >> $L" % c.cid,
             "echo A3140Y:%s >> $O" % c.cid]
        for line in w:
            if len(line) > 500:
                fail("case %s wrapper line is %d chars (>500): %r" % (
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
    overhead = len("\n".join(["R=%s" % RUNROOT, "P=%s/p" % RUNROOT,
                              "L=%s/lssc_00" % RUNROOT,
                              "O=%s/ossc_00" % RUNROOT,
                              "true > $L", "true > $O", "sync"])) + 12
    for c in cases:
        plen = sum(len(x) + 1 for x in c.prelude)
        wlen = plen + sum(len(x) + 1 for x in (
            "echo A3140X:%s >> $O" % c.cid,
            "echo A3140X:%s >> $L" % c.cid,
            "%s >> $O 2>> $L" % c.cmd,
            "echo A3140R:%s=$? >> $L" % c.cid,
            "echo A3140Y:%s >> $O" % c.cid))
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
    rc_conf = run_cmd([a2m, "cat", card, "/etc/rc.conf"]).stdout
    for needle in (b"LOGIN_REQUIRED=NO", b"ENABLE_GETTY=AUTO",
                   b'GETTY_ARGS="9600 8n1"'):
        if needle not in rc_conf:
            fail("card /etc/rc.conf lacks %r needed by the console/getty model"
                 % needle)
    expected = {
        "stty": ROOT / "build" / "bin" / "maux-llvm" / "stty.bin",
        "tty": ROOT / "third_party" / "src" / "maux-patched" / "build" /
               "tty.bin",
        "mesg": ROOT / "build" / "bin" / "maux-llvm" / "mesg.bin",
        "wall": ROOT / "build" / "bin" / "maux-llvm" / "wall.bin",
    }
    bins = {}
    for t in TOOLS:
        p = "/bin/" + t
        data = run_cmd([a2m, "cat", card, p]).stdout
        if not data:
            fail("a2minix cat card %s returned empty" % p)
        st = run_cmd([a2m, "stat", card, p]).stdout.decode()
        m = re.search(r"mode:\s*([0-7]+)", st)
        if not m:
            fail("cannot parse card stat mode for %s: %r" % (p, st))
        mode = int(m.group(1), 8)
        if t == "mesg":
            if mode != 0o4755:
                fail("card /bin/mesg mode %04o != 4755 setuid" % mode)
        elif not (mode & 0o111) or (mode & 0o4000):
            fail("card %s mode %04o not executable non-setuid" % (p, mode))
        exp = expected[t]
        if not exp.exists():
            fail("local provenance target missing for %s: %s" % (t, exp))
        if exp.read_bytes() != data:
            fail("provenance drift: card %s differs from %s" % (p, exp))
        bins[t] = data
        print("  card /bin/%-4s %5d B mode=%04o sha256=%s (matches target)" % (
            t, len(data), mode, hashlib.sha256(data).hexdigest()[:16]))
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


def put_bytes(a2m, card, tmp, rel, data, mode="0644"):
    src = tmp / ("put_" + re.sub(r"[^A-Za-z0-9_.-]", "_", rel))
    src.write_bytes(data)
    run_cmd([a2m, "put", card, src, "%s/%s" % (RUNROOT, rel),
             "--mode", mode], timeout=60)


def run_guest(a2m, card, sim, sp, tmp, chunks, profile):
    if RUNROOT in run_cmd([a2m, "ls", card, "/root"]).stdout.decode(
            "latin-1").split():
        fail("card already contains %s; use a fresh card" % RUNROOT)
    run_card = tmp / ("run_%s.hdv" % profile)
    shutil.copyfile(str(card), str(run_card))
    run_cmd([a2m, "mkdir", run_card, RUNROOT, "--mode", "0755"])
    run_cmd([a2m, "mkdir", run_card, RUNROOT + "/p", "--mode", "0755"])
    if profile == "console":
        payload_names = ("empty", "lf", "lf_only")
    else:
        payload_names = tuple(PAYLOADS)
        run_cmd([a2m, "mkdir", run_card, "/home/apple/a3140", "--mode", "0777"])
        run_cmd([a2m, "mkdir", run_card, APPLE_DIR, "--mode", "0777"])
        for name, data in FIXTURES.items():
            put_bytes(a2m, run_card, tmp, name, data)
        for name, script in APPLE_SCRIPTS.items():
            put_bytes(a2m, run_card, tmp, name + ".msh", script.encode(),
                      "0755")
    for name in payload_names:
        put_bytes(a2m, run_card, tmp, "p/" + name, PAYLOADS[name])

    script_paths = []
    for ci, ch in enumerate(chunks):
        src = tmp / ("%s_c%d.msh" % (profile, ci))
        src.write_bytes(script_for_chunk(ch, ci, profile))
        dst = "%s/%s_c%d.msh" % (RUNROOT, profile, ci)
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        script_paths.append(dst)

    console_extra = None
    if profile == "console":
        con_text, con_rows, con_log = build_console_screen()
        src = tmp / "con.msh"
        src.write_bytes(con_text.encode())
        dst = "%s/con.msh" % RUNROOT
        run_cmd([a2m, "put", run_card, src, dst, "--mode", "0755"])
        console_extra = dst

    master_lines = ["msh %s" % p for p in script_paths]
    if console_extra:
        master_lines.append("msh %s" % console_extra)
    master_lines.append("sync")
    master_bytes = ("\n".join(master_lines) + "\n").encode()
    if len(master_bytes) >= 2800:
        fail("master script too long: %d B" % len(master_bytes))
    mpath = "%s/%s_master.msh" % (RUNROOT, profile)
    msrc = tmp / ("%s_master.msh" % profile)
    msrc.write_bytes(master_bytes)
    run_cmd([a2m, "put", run_card, msrc, mpath, "--mode", "0755"])

    boot = tmp / ("boot_%s.bin" % profile)
    boot.write_bytes(card.read_bytes()[:512])
    saved = tmp / ("after_%s.hdv" % profile)
    ssc_path = tmp / ("ssc_%s.out" % profile)
    tap_path = tmp / ("tap_%s.out" % profile)
    ssc_path.write_bytes(b"")
    tap_path.write_bytes(b"")
    argv = [
        sim, boot, sp, run_card,
        "--mockingboard",
        "--settle", "12000000", "--max", "2500000000",
        "--save", saved,
    ]
    if profile == "ssc":
        argv += ["--nsc", "2024-01-01 00:00:00",
                 "--ssc", ssc_path, "--ssc-tap", tap_path]
    argv += [
        "--on", "a2e0$",
        'msh %s; echo A""3140DONE\\r' % mpath,
        "--until", "A3140DONE",
    ]
    r = run_cmd(argv, timeout=600)
    if b"A3140DONE" not in r.stdout:
        fail("%s sim did not reach A3140DONE; tail=%r" % (
            profile, r.stdout[-500:]))
    if profile == "ssc" and not ssc_path.exists():
        fail("ssc wire capture missing")
    os.replace(str(saved), str(run_card))
    return dict(run_card=run_card, sim_stdout=r.stdout,
                ssc_path=ssc_path, tap_path=tap_path)


def verify_chunks(a2m, run_card, chunks, profile):
    fails = 0
    ran = 0
    for ci, chunk in enumerate(chunks):
        raw_out = run_cmd([a2m, "cat", run_card,
                           "%s/o%s_%d" % (RUNROOT, profile, ci)]).stdout
        raw_log = run_cmd([a2m, "cat", run_card,
                           "%s/l%s_%d" % (RUNROOT, profile, ci)]).stdout
        for label, raw in (("stdout", raw_out), ("log", raw_log)):
            if b"\n" in raw or b"\r" in raw:
                fails += 1
                print("FAIL [sim] %s %s chunk %d has raw CR/LF: %r" % (
                    profile, label, ci, raw[:120]))
            low = [b for b in raw if b < 0x80]
            if low:
                fails += 1
                print("FAIL [sim] %s %s chunk %d has %d low-bit bytes: %r" % (
                    profile, label, ci, len(low), raw[:120]))
        out = guest_norm(raw_out)
        log = guest_norm(raw_log)
        pos_o = 0
        pos_l = 0
        for c in chunk:
            ran += 1
            hdr_o = ("A3140X:%s\n" % c.cid).encode()
            if not out.startswith(hdr_o, pos_o):
                fails += 1
                print("FAIL [sim] %s missing stdout header at %d: %r" % (
                    c.cid, pos_o, out[pos_o:pos_o + 120]))
                break
            pos_o += len(hdr_o)
            tail_o = ("A3140Y:%s\n" % c.cid).encode()
            end_o = out.find(tail_o, pos_o)
            if end_o < 0:
                fails += 1
                print("FAIL [sim] %s missing stdout trailer" % c.cid)
                break
            got_out = out[pos_o:end_o]
            pos_o = end_o + len(tail_o)
            if not log.startswith(hdr_o, pos_l):
                fails += 1
                print("FAIL [sim] %s missing log header at %d: %r" % (
                    c.cid, pos_l, log[pos_l:pos_l + 120]))
                break
            pos_l += len(hdr_o)
            rmk = ("A3140R:%s=" % c.cid).encode()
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
            if got_err != c.err:
                ok = False
                fails += 1
                print("FAIL [sim] %s stderr got %r want %r (%s)" % (
                    c.cid, got_err[:240], c.err[:240], c.note))
            if got_out != c.out:
                ok = False
                fails += 1
                print("FAIL [sim] %s stdout got %r want %r (%s)" % (
                    c.cid, got_out[:240], c.out[:240], c.note))
            if ok:
                print("ok   [sim] %-7s %-26s rc=%d out=%-6s err=%3dB %s" % (
                    profile, c.cid, c.rc, repr(c.out[:40]), len(got_err),
                    c.note))
        if pos_o != len(out):
            fails += 1
            print("FAIL [sim] %s chunk %d trailing stdout: %r" % (
                profile, ci, out[pos_o:pos_o + 120]))
        if pos_l != len(log):
            fails += 1
            print("FAIL [sim] %s chunk %d trailing log: %r" % (
                profile, ci, log[pos_l:pos_l + 120]))
        print("  %s chunk %d: %d cases, stdout %d B, log %d B" % (
            profile, ci, len(chunk), len(raw_out), len(raw_log)))
    return fails, ran


def verify_console_extra(a2m, run_card, sim_stdout):
    fails = 0
    _text, want_rows, want_log = build_console_screen()
    raw_log = run_cmd([a2m, "cat", run_card,
                       "%s/clog" % RUNROOT]).stdout
    if b"\n" in raw_log or b"\r" in raw_log or any(b < 0x80 for b in raw_log):
        fails += 1
        print("FAIL [screen] console log raw text not clean: %r" % raw_log[:160])
    got_log = guest_norm(raw_log)
    if got_log != want_log:
        fails += 1
        print("FAIL [screen] console log got %r want %r" % (
            got_log[:300], want_log[:300]))
    rows = {}
    for line in sim_stdout.decode("latin-1").splitlines():
        m = re.match(r"^SCREEN\s+(\d+)\|(.*)$", line)
        if m:
            rows[int(m.group(1))] = m.group(2)
    if len(rows) != 24:
        fails += 1
        print("FAIL [screen] expected 24 SCREEN rows, got %d" % len(rows))
        return fails
    want = list(want_rows) + ["A3140DONE"] + [""] * (23 - len(want_rows))
    got = [rows[i] for i in range(24)]
    if got != want:
        fails += 1
        print("FAIL [screen] console stty screen mismatch:")
        for i in range(24):
            if got[i] != want[i]:
                print("  row %2d got %r want %r" % (i, got[i], want[i]))
    else:
        print("ok   [screen] console stty report/OPOST rows (%d) exact" %
              len(want_rows))
    return fails


def verify_ssc_extra(a2m, run_card, st, cases):
    fails = 0
    # Final ACIA write state from the sim's STATE line.
    m = re.search(br"^STATE\b.*?\bssc=([0-9A-F]{2})/([0-9A-F]{2})",
                  st["sim_stdout"], re.M)
    if not m:
        fails += 1
        print("FAIL [ssc] STATE ssc=.. mark missing")
    else:
        got = (m.group(1).decode(), m.group(2).decode())
        want = ("%02X" % SSC_FINAL_STATE[0], "%02X" % SSC_FINAL_STATE[1])
        if got != want:
            fails += 1
            print("FAIL [ssc] final STATE ssc=%s/%s want %s/%s" % (
                got[0], got[1], want[0], want[1]))
        else:
            print("ok   [ssc] final STATE ssc=%s/%s (forced 110 7E2)" % got)
    # ACIA command tap sequence: getty banner write 09, then modeled writes.
    tap_raw = st["tap_path"].read_text("latin-1")
    got_taps = re.findall(r"^CMD ([0-9A-F]{2}) @", tap_raw, re.M)
    want_taps = ["09"] + ["%02X" % c for c in SSc_TAPS]
    if got_taps != want_taps:
        fails += 1
        print("FAIL [ssc] command tap got %r want %r" % (
            got_taps, want_taps))
    else:
        print("ok   [ssc] ACIA command tap %s" % " ".join(got_taps))
    # SSC wire byte stream: getty banner + model wire events in case order.
    want_wire = bytearray(SSC_BANNER)
    for c in cases:
        want_wire += c.wire
    got_wire = st["ssc_path"].read_bytes()
    if any(b >= 0x80 for b in got_wire):
        fails += 1
        print("FAIL [ssc] wire stream has high-bit bytes")
    if got_wire != bytes(want_wire):
        fails += 1
        print("FAIL [ssc] wire mismatch got %d B want %d B" % (
            len(got_wire), len(want_wire)))
        # Show first differing segment.
        for i in range(min(len(got_wire), len(want_wire))):
            if got_wire[i] != want_wire[i]:
                print("  first diff at %d: got %r want %r" % (
                    i, got_wire[max(0, i - 30):i + 80],
                    bytes(want_wire[max(0, i - 30):i + 80])))
                break
        else:
            print("  got tail %r want tail %r" % (
                got_wire[-120:], bytes(want_wire[-120:])))
    else:
        print("ok   [ssc] SSC wire %d B (%d wall events) exact" % (
            len(got_wire), sum(1 for c in cases if c.wire)))
    # Apple session output files, raw high-bit maux text.
    for name, want_norm in APPLE_EXPECTED.items():
        raw = run_cmd([a2m, "cat", run_card,
                       "%s/%s" % (APPLE_DIR, name)]).stdout
        want_raw = guest_encode(want_norm)
        if raw != want_raw:
            fails += 1
            print("FAIL [apple] %s got %r want %r" % (
                name, raw[:160], want_raw[:160]))
        elif b"\n" in raw or b"\r" in raw or any(b < 0x80 for b in raw):
            fails += 1
            print("FAIL [apple] %s raw text not clean: %r" % (name, raw[:120]))
    if fails == 0:
        print("ok   [apple] %d mesg/wall output/rc files raw high-bit exact" %
              len(APPLE_EXPECTED))
    # utmp artifacts after apple am1 (mesg n) and am3 (mesg y).
    for fname, want_nomsg in (("utmp_am1", 1), ("utmp_am3", 0)):
        raw = run_cmd([a2m, "cat", run_card,
                       "%s/%s" % (RUNROOT, fname)]).stdout
        if len(raw) != 5 * 32:
            fails += 1
            print("FAIL [apple] %s size %d != 160" % (fname, len(raw)))
            continue
        recs = [raw[i * 32:(i + 1) * 32] for i in range(5)]
        lines = [r[4:14].split(b"\x00", 1)[0] for r in recs]
        want_lines = [b"ttya0", b"tty1", b"tty3", b"tty4", b"tty2"]
        ok = True
        if lines != want_lines:
            ok = False
            fails += 1
            print("FAIL [apple] %s lines got %r want %r" % (
                fname, lines, want_lines))
        for i, orig in enumerate(FIX_OPEN_RECS):
            if recs[i] != orig:
                ok = False
                fails += 1
                print("FAIL [apple] %s fixture record %d changed" % (fname, i))
        r = recs[4]
        if (r[0], r[1], r[2] != 0, r[3] != 0,
                r[4:14].split(b"\x00", 1)[0], r[14:26].split(b"\x00", 1)[0],
                int.from_bytes(r[26:30], "little") != 0,
                r[30], r[31]) != (0xA2, 1, True, True, b"tty2", b"apple",
                                  True, want_nomsg, 0):
            ok = False
            fails += 1
            print("FAIL [apple] %s apple record bad: %s" % (fname, r.hex()))
        if ok:
            print("ok   [apple] %s 5 records, tty2 apple nomsg=%d" % (
                fname, want_nomsg))
    return fails


# --------------------------------------------------------------------------
# Independent model self-checks
# --------------------------------------------------------------------------

def self_check_models():
    raw = guest_encode(b"A\tB\n%\n")
    assert all(b >= 0x80 for b in raw) and 0x8D in raw
    assert guest_norm(raw) == b"A\tB\n%\n"
    # wall translation/split/sanitize vectors.
    assert translate_stdin(b"a\rb\x8dc\n") == b"a\nb\nc\n"
    assert translate_stdin(b"\xc1\xff\x8d") == b"A\x7f\n"
    assert wall_split(wall_argv_body([])) == b""
    assert wall_split(translate_stdin(PAYLOADS["lf"])) == b"alpha\r\nbeta\r\n"
    assert wall_split(translate_stdin(PAYLOADS["cr"])) == b"alpha\r\nbeta\r\n"
    assert wall_split(translate_stdin(PAYLOADS["8d"])) == b"alpha\r\nbeta\r\n"
    assert wall_split(translate_stdin(PAYLOADS["crlf"])) == \
        b"alpha\r\n\r\nbeta\r\n\r\n"
    assert wall_split(translate_stdin(PAYLOADS["crlf_only"])) == b"\r\n\r\n"
    assert wall_split(translate_stdin(PAYLOADS["lf_only"])) == b"\r\n"
    assert wall_split(translate_stdin(PAYLOADS["longmulti"][:317])) == \
        b"A" * 200 + b"\r\n" + b"B" * 116 + b"\r\n"
    assert wall_split(translate_stdin(PAYLOADS["longline"][:317])) == \
        b"L" * 317 + b"\r\n"
    assert wall_split(translate_stdin(PAYLOADS["mixed"])) == \
        b"a\tb?c?dABe?\r\nsecond line\r\n"
    assert wall_split(translate_stdin(PAYLOADS["nul"])) == b"a?b\r\n"
    assert wall_split(translate_stdin(PAYLOADS["blanklines"])) == \
        b"a\r\n\r\nb\r\n"
    assert wall_header("root", "tty1") == b"\r\nMessage from root@tty1\r\n"
    assert env_ttyname("tty4") == "tty4" and env_ttyname("tty9") == "?"
    assert env_ttyname("tty10") == "?" and env_ttyname("") == "?"
    assert msg_line_ok("ttya0") and msg_line_ok("tty123456") and \
        not msg_line_ok("../ttya0") and not msg_line_ok("ttyA") and \
        not msg_line_ok("tty")
    # wall model fixture vectors.
    rc, out, err, wire = wall_model(["hello"], fixture=FIX_OPEN)
    assert (rc, out, err, wire) == (
        0, b"", b"", b"\r\nMessage from root@tty1\r\nhello\r\n")
    rc, out, err, wire = wall_model(["deadcheck"], fixture=FIX_DEAD)
    assert (rc, out, err, wire) == (0, b"", b"", b"")  # consoles sent
    rc, out, err, wire = wall_model(["ut8msg"], fixture=FIX_UT8)
    assert rc == 0 and wire == \
        b"\r\nMessage from root@tty1\r\nut8msg\r\n"
    rc, out, err, wire = wall_model(["ut9msg"], fixture=FIX_UT9)
    assert (rc, out, err, wire) == (0, b"", b"", b"")
    rc, out, err, wire = wall_model(
        ["appleopen"], fixture=fixture_with_apple(FIX_OPEN, 1),
        sender="apple", myline="tty2")
    assert (rc, out, err, wire) == (
        0, b"", b"", b"\r\nMessage from apple@tty2\r\nappleopen\r\n")
    rc, out, err, wire = wall_model(
        ["appleblocked"], fixture=fixture_with_apple(FIX_ALL, 1),
        sender="apple", myline="tty2")
    assert (rc, out, err, wire) == (1, b"", b"", b"")
    rc, out, err, wire = wall_model(
        ["rootexempt"], fixture=FIX_ALL, sender="root", myline="tty1")
    assert rc == 0 and wire == \
        b"\r\nMessage from root@tty1\r\nrootexempt\r\n"
    assert wall_model(["-h"], fixture=FIX_OPEN) == (
        0, b"", WALL_USAGE, b"")
    assert wall_model(["foo", "--help"], fixture=FIX_OPEN)[3] == \
        b"\r\nMessage from root@tty1\r\nfoo --help\r\n"
    assert wall_model(["-x", "foo", "-h"], fixture=FIX_OPEN) == (
        2, b"", WALL_USAGE, b"")
    assert wall_model(["", ""], fixture=FIX_OPEN)[3] == \
        b"\r\nMessage from root@tty1\r\n \r\n"
    assert wall_argv_body(["A" * 200, "A" * 200]) == \
        b"A" * 200 + b" " + b"A" * 116
    assert wall_argv_body(["B" * 318]) == b"B" * 317
    # decode nomsg only equals 1.
    assert ut_decode_records(utmp_rec("ttya0", nomsg=2))[0]["nomsg"] is False
    # stty model vectors.
    r = stty_model([], card_present=False, netd_alive=False)
    assert (r["rc"], r["out"], r["err"]) == (
        0, b"ttya0: no Super Serial Card\n", b"")
    r = stty_model(["-f", "/dev/ttya0", "raw"], card_present=False,
                   netd_alive=False)
    assert (r["rc"], r["out"], r["err"]) == (
        0, b"ttya0: no Super Serial Card\n", b"")
    r = stty_model(["-f", "/dev/ttya0", "cooked"], card_present=True,
                   netd_alive=False)
    assert r["rc"] == 2 and b"always raw: no console modes" in r["err"]
    r = stty_model(["-x", "-h"], card_present=True, netd_alive=False)
    assert r["rc"] == 0 and r["err"] == STTY_USAGE
    r = stty_model(["123", "-h"], card_present=True, netd_alive=False)
    assert r["rc"] == 2 and r["err"].startswith(
        b"stty: unsupported baud rate\n")
    r = stty_model(["2400", "raw"], card_present=True, netd_alive=False)
    assert r["rc"] == 1 and r["err"] == b"stty: stdout is not a console\n"
    assert r["tap"] == 0x09 and r["ssc_state"] == (0x09, 0x1A)
    r = stty_model(["2400", "raw"], card_present=False, netd_alive=False)
    assert r["rc"] == 1 and r["err"] == b"stty: no Super Serial Card\n"
    assert r["tap"] is None
    r = stty_model(["110", "7E2"], card_present=True, netd_alive=False)
    assert r["tap"] == 0x69 and r["ssc_state"] == (0x69, 0xB3)
    r = stty_model(["115200", "6m2"], card_present=True, netd_alive=False)
    assert r["tap"] == 0xA9 and r["ssc_state"] == (0xA9, 0xD0)
    r = stty_model(["135", "8N1"], card_present=True, netd_alive=False)
    assert r["tap"] == 0x09 and r["ssc_state"] == (0x09, 0x14)
    r = stty_model(["2400"], card_present=True, netd_alive=True)
    assert r["rc"] == 1 and b"holds the line" in r["err"] and r["tap"] is None
    r = stty_model(["-f", "/dev/ttya0", "-F", "2400"], card_present=True,
                   netd_alive=True)
    assert r["rc"] == 0 and r["tap"] == 0x09 and r["ssc_state"] == (0x09, 0x1A)
    r = stty_model([], card_present=False, netd_alive=False,
                   stdout_console=True)
    assert r["out"] == (b"ttya0: no Super Serial Card\n"
                        b"-ICANON -ECHO OPOST\n")
    r = stty_model(["sane", "-echo"], card_present=False, netd_alive=False,
                   stdout_console=True)
    assert r["console_state"] == (True, False, True)
    # mesg model vectors.
    assert mesg_model([], False) == (2, b"", MESG_NORECORD, False)
    assert mesg_model(["y"], False) == (2, b"", MESG_NORECORD, False)
    assert mesg_model(["x"], True) == (2, b"", MESG_USAGE, False)
    assert mesg_model([], True, False) == (0, b"is y\n", b"", False)
    assert mesg_model(["n"], True, False) == (1, b"", b"", True)
    assert mesg_model([], True, True) == (1, b"is n\n", b"", True)
    assert mesg_model(["y"], True, True) == (0, b"", b"", False)


# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------

def main():
    if not CARD.is_file() or CARD.stat().st_size == 0:
        fail("workstation card missing/empty: %s "
             "(build scripts/build-direct-workstation-image.sh)" % CARD)
    card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
    a2m = ensure_a2minix()
    print("A2-3140 card: %s sha256=%s" % (CARD, card_sha))
    print("A2-3140 binaries:")
    bins = check_card_tools(a2m, CARD)
    if len(bins) != len(TOOLS):
        fail("not all shipped tools extracted")
    self_check_models()
    print("A2-3140 oracle: independent model vectors self-check PASS")
    build_console_cases()
    build_ssc_cases()
    by_profile = {"console": CONSOLE_CASES, "ssc": SSC_CASES}
    counts = {}
    for c in CONSOLE_CASES + SSC_CASES:
        key = (c.profile, c.tool)
        counts[key] = counts.get(key, 0) + 1
    tmp_base = ROOT / "build" / "tmp"
    tmp_base.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="a2-3140-", dir=str(tmp_base)))
    try:
        sim, sp = compile_sim(tmp)
        total_fails = 0
        total_ran = 0
        for profile in ("console", "ssc"):
            cases = by_profile[profile]
            chunks = chunk_cases(cases)
            print("A2-3140 %s matrix: %d cases in %d msh chunks: %s" % (
                profile, len(cases), len(chunks),
                " ".join("%s=%d" % (t, counts.get((profile, t), 0))
                         for t in TOOLS)))
            st = run_guest(a2m, CARD, sim, sp, tmp, chunks, profile)
            fails, ran = verify_chunks(a2m, st["run_card"], chunks, profile)
            total_fails += fails
            total_ran += ran
            if profile == "console":
                total_fails += verify_console_extra(
                    a2m, st["run_card"], st["sim_stdout"])
            else:
                total_fails += verify_ssc_extra(
                    a2m, st["run_card"], st, cases)
            for t in TOOLS:
                got = run_cmd([a2m, "cat", st["run_card"], "/bin/" + t]).stdout
                if got != bins[t]:
                    total_fails += 1
                    print("FAIL [sim] %s run card /bin/%s changed during suite"
                          % (profile, t))
            fsck = run_cmd([a2m, "fsck", st["run_card"]], allow_fail=True)
            if fsck.returncode != 0 or b"clean" not in fsck.stdout:
                total_fails += 1
                print("FAIL [sim] %s run card fsck rc=%d out=%r" % (
                    profile, fsck.returncode, fsck.stdout[:240]))
        after_card_sha = hashlib.sha256(CARD.read_bytes()).hexdigest()
        if after_card_sha != card_sha:
            total_fails += 1
            print("FAIL [sim] source card was modified")
        if total_fails:
            print("A2-3140: FAIL (%d checks, %d cases on card)" % (
                total_fails, total_ran))
            return 1
        print("A2-3140: PASS (%d cases/2 boots, console+ssc; shipped "
              "/bin/{stty,tty,mesg,wall} on %s) (%s)" % (
                  total_ran, CARD,
                  " ".join("%s=%d" % (
                      t, counts.get(("console", t), 0) +
                      counts.get(("ssc", t), 0)) for t in TOOLS)))
        return 0
    finally:
        shutil.rmtree(str(tmp), ignore_errors=True)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print("A2-3140: FAIL: %s" % exc)
        if os.environ.get("A2_3140_DEBUG"):
            raise
        sys.exit(1)
