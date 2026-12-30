#!/usr/bin/env python3
"""A2-3656: shipped 65C02 command option/edge suite for /bin/file,
/bin/man, /bin/groups and /bin/banner on maux-direct-workstation.hdv.

Covers four shipped tools that previously had no dedicated option/edge
host suite:
  * file   -- argument/error behavior, ProDOS storage_type directory
              precedence, the full 11-entry file_type description table,
              unknown-type hex rendering, case-insensitive MLI lookup
              while echoing the operand as typed, mixed success/failure
              ordering and exit-status accumulation.
  * man    -- usage/arity/name-leading-dash and numeric-section parsing,
              ignored section values, /usr/man/NAME uppercase lookup,
              unpaged exact byte copy around the 255-byte refill buffer,
              typed-name no-entry diagnostics, paged-stdout no-pager
              fallback, and the NAMEBUFCAP 22/23-byte name boundary.
  * groups -- single_user_parse shapes (--, lone -, flags, extra
              operands), SYS_CRED self resolution and fail-closed
              credential errors, named-user passwd lookup, /etc/passwd
              and /etc/group LF/CRLF/trailing-whitespace/comment/malformed
              parser rules, CR-only/$8D legacy non-split, primary group
              dedup/order and the 16-group cap, numeric gid fallback,
              setgrent/endgrent membership scan, member-list truncation,
              and whole-file 2 KiB/1 KiB slurp caps.
  * banner -- cli_help scan (including -h after --/-w), option parsing
              (-w attached/separate/missing, atoi forms, repeated -w,
              lone -, --), width limits 8..255 and default 80, 40-glyph
              clipping and width-error text, every 5x7 font glyph,
              lowercase folding, unknown-character/space '?' fallback,
              argv joining, help-vs-usage exit codes.

The suite extracts the actual shipped 65C02 binaries from the staged
maux-direct-workstation.hdv with build/tools/a2minix, pins size + SHA-256
provenance, compiles the tracked $FF00 cmdsim harnesses
(os/maux/direct/test/cmdsim_a2_3204.c for file/banner and
cmdsim_a2_3155.c for man/groups), and runs every fixture under
vrEmu6502.  Stdout, stderr and exit status are compared against
independent source-derived Python models; no host utility is used as an
oracle.  The tests execute only HOST simulation (0 MAME boots, 0 Docker,
0 physical-host access).

The cardless structural stage (--cardless) validates tracked wiring,
compiles both cmdsim harnesses and self-checks the models; without a
staged card this mode reports SKIP (never PASS) and runs 0 guest
binaries.  A normal run without a staged card fails closed (exit 2).

Usage: test-a2-3656-cmd-opt.py [--card HDV] [--bin-dir DIR]
                               [--cardless] [--keep]
"""
import argparse
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESSES = {
    "3204": ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3204.c",
    "3155": ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3155.c",
}
TOOLS = ("file", "man", "groups", "banner")

# Shipped binaries on the staged workstation card (size, sha256).  These
# are provenance pins, not the behavioral oracle.
PINNED = {
    "file": (
        1927,
        "2d4410524ccda050e8072fa331435706eb8d205faaa0782fff49d7884bdb83f3",
    ),
    "man": (
        2925,
        "ddf96766c9b780a07495c7e1846dee2c65fae23308b351a2cca1c00ced5e15de",
    ),
    "groups": (
        15153,
        "96d83504ec6079e3c0dadb5f1857d42414aa09537622bcda96be325cc958287c",
    ),
    "banner": (
        4873,
        "a3344d6bb6bf66813efb6ecc257f36de6d34339232e1a7ef0c68b6c9bdd2f5e6",
    ),
}

MAX_CYCLES = 2_000_000
CASES = []


class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


class Result:
    def __init__(self, rc, out, err, wfiles, cycles):
        self.rc = rc
        self.out = out
        self.err = err
        self.wfiles = wfiles
        self.cycles = cycles


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" %
                      (what, got, want))


# --------------------------------------------------------------- byte helpers

def latin1(value) -> bytes:
    if isinstance(value, bytes):
        return value
    return str(value).encode("latin1")


def hb_bytes(data: bytes) -> bytes:
    """liba asc/GETARG: every byte has bit 7 set."""
    return bytes((b | 0x80) for b in data)


def hb_arg(value) -> bytes:
    return hb_bytes(latin1(value))


def hb_text(text) -> bytes:
    return hb_bytes(latin1(text))


def maux_text(data) -> bytes:
    """LLVM-MOS maux text write(1/2): LF -> $8D, then bit 7 set."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in latin1(data))


def mli_base(arg) -> str:
    """cmdsim mli_path(): final segment, 7-bit, uppercased."""
    raw = bytes(b & 0x7F for b in latin1(arg))
    return raw.split(b"/")[-1].upper().decode("latin1")


def norm_guest_path(path) -> str:
    raw = bytes(b & 0x7F for b in latin1(path))
    out = []
    for b in raw:
        c = b - 32 if 0x61 <= b <= 0x7A else b
        if c == 0x2F:
            if not out or out[-1] != 0x2F:
                out.append(c)
        else:
            out.append(c)
    if not out:
        out = [0x2F]
    elif len(out) > 1 and out[-1] == 0x2F:
        out.pop()
    if out[0] != 0x2F:
        out.insert(0, 0x2F)
    return bytes(out[:255]).decode("latin1")


# ------------------------------------------------------------------ file model

FILE_DESCS = {
    0x0F: "directory",
    0x04: "ascii text",
    0x06: "binary",
    0xFF: "system program",
    0xFC: "applesoft program",
    0xFA: "integer basic program",
    0xFB: "applesoft variables",
    0xFE: "relocatable object",
    0xEF: "pascal area",
    0xE2: "appletalk file",
    0xB3: "gs/os application",
}
FILE_USAGE = hb_text("usage: file name...") + b"\x8D"


def file_describe(ftyp: int, storage: int) -> bytes:
    if storage in (0x0D, 0x0F):
        return hb_text("directory")
    if ftyp in FILE_DESCS:
        return hb_text(FILE_DESCS[ftyp])
    return hb_text("unknown type $%02X" % (ftyp & 0xFF))


def file_model(args: Sequence, files: Optional[Dict[str, bytes]] = None,
               dirs: Sequence[str] = (),
               ftyps: Optional[Dict[str, int]] = None):
    files_u = {norm_guest_path(k): bytes(v) for k, v in (files or {}).items()}
    dirs_u = {norm_guest_path(k) for k in dirs}
    ftyp_u = {norm_guest_path(k): int(v) for k, v in (ftyps or {}).items()}
    if not args:
        return 2, b"", FILE_USAGE
    out = bytearray()
    err = bytearray()
    rc = 0
    for arg in args:
        raw = latin1(arg)
        # file.s runs MKPATH on the high-bit argv operand; cmdsim's
        # mli_path normalizes the resulting full guest path.
        base = mli_base(raw)
        key = norm_guest_path(raw)
        if key in dirs_u:
            desc = file_describe(ftyp_u.get(key, 0x04), 0x0D)
        elif key in files_u:
            desc = file_describe(ftyp_u.get(key, 0x04), 0x01)
        elif base and norm_guest_path(base) in dirs_u:
            desc = file_describe(ftyp_u.get(norm_guest_path(base), 0x04), 0x0D)
        elif base and norm_guest_path(base) in files_u:
            desc = file_describe(ftyp_u.get(norm_guest_path(base), 0x04), 0x01)
        else:
            err += hb_arg(raw) + hb_text(": cannot stat") + b"\x8D"
            rc = 1
            continue
        out += hb_arg(raw) + hb_text(": ") + desc + b"\x8D"
    return rc, bytes(out), bytes(err)


# ------------------------------------------------------------------- man model

MAN_USAGE = hb_text("usage: man [section] name") + b"\x8D"
MAN_NOENT = hb_text("man: no manual entry for ")
MAN_PAGER = hb_text("man: cannot run pager") + b"\x8D"
MAN_PREFIX = b"/usr/man/"
MAN_PREFIX_LEN = 9
MAN_NAMEBUF_CAP = 32


def man_digits(raw: bytes) -> bool:
    return bool(raw) and all(0x30 <= b <= 0x39 for b in raw)


def man_build_name(raw_name: bytes) -> Optional[bytes]:
    """man.s BUILDNAME: prefix + uppercase(name), cap NAMEBUFCAP-1=31 bytes."""
    if MAN_PREFIX_LEN + len(raw_name) >= MAN_NAMEBUF_CAP:
        return None
    out = bytearray(MAN_PREFIX)
    for b in raw_name:
        hi = b | 0x80
        low = b & 0x7F
        if 0x61 <= low <= 0x7A:
            hi &= 0xDF
        out.append(hi)
    return bytes(out)


def man_model(args: Sequence, pages: Optional[Dict[str, bytes]] = None,
              tty: bool = False):
    """Source model of man.s.  tty=True is the paged path; this HOST model
    provides no /bin/more fixture, so it discovers only the no-pager path."""
    eff = [latin1(a) for a in args]
    # START: argc<2 (0 args) usage; argc>=4 (3+ args) usage.
    if len(eff) == 0 or len(eff) >= 3:
        return 2, b"", MAN_USAGE
    if len(eff) == 2:
        if not man_digits(eff[0]):
            return 2, b"", MAN_USAGE
        name = eff[1]
    else:
        name = eff[0]
    if name.startswith(b"-"):
        return 2, b"", MAN_USAGE
    built = man_build_name(name)
    if built is None:
        return 1, b"", MAN_NOENT + hb_arg(name) + b"\x8D"
    pages_u = {norm_guest_path(k): bytes(v) for k, v in (pages or {}).items()}
    key = norm_guest_path(built)
    if key not in pages_u:
        return 1, b"", MAN_NOENT + hb_arg(name) + b"\x8D"
    if tty:
        # Default cmdsim FDSTAT for fd 1 is 0x80 (console/tty); with no
        # /bin/more fixture PATHRSLV fails -> :nopager.
        return 1, b"", MAN_PAGER
    return 0, pages_u[key], b""


# ---------------------------------------------------------------- groups model

PASSWD_LIMIT = 2047
GROUP_LIMIT = 1023
ID_MAX_GROUPS = 16
GROUP_USAGE = maux_text("usage: groups [user]\n")


def pp_id(field: bytes) -> Optional[int]:
    if len(field) < 1 or len(field) > 5:
        return None
    value = 0
    for b in field:
        if b < 0x30 or b > 0x39:
            return None
        value = value * 10 + (b - 0x30)
    if value > 65535:
        return None
    return value


def pp_next_lines(data: bytes, limit: int) -> Iterable[bytes]:
    data = data[:limit]
    pos = 0
    n = len(data)
    while pos < n:
        eol = data.find(b"\n", pos)
        if eol < 0:
            eol = n
        line = data[pos:eol].rstrip(b" \t\r")
        pos = eol + 1
        if not line or line[0] in (0x23, 0x0A, 0x0D):
            continue
        yield line


def pwd_entries(passwd: Optional[bytes]) -> List[Tuple[bytes, int, int]]:
    if passwd is None:
        return []
    out = []
    for line in pp_next_lines(passwd, PASSWD_LIMIT):
        fields = line.split(b":")
        if len(fields) < 4:
            continue
        name = fields[0]
        if not name:
            continue
        uid = pp_id(fields[2])
        gid = pp_id(fields[3])
        if uid is None or gid is None:
            continue
        out.append((name, uid, gid))
    return out


def pwd_find_uid(passwd: Optional[bytes], uid: int):
    for raw_name, u, g in pwd_entries(passwd):
        if u == uid:
            return (raw_name[:23], u, g)
    return None


def pwd_find_name(passwd: Optional[bytes], name: bytes):
    for raw_name, u, g in pwd_entries(passwd):
        if raw_name == name:
            return (raw_name[:23], u, g)
    return None


def grp_split_members(raw: bytes) -> List[bytes]:
    raw = raw[:127]
    members = []
    pos = 0
    while pos < len(raw) and len(members) < 8:
        start = pos
        while pos < len(raw) and raw[pos] != 0x2C:
            pos += 1
        tok = raw[start:pos]
        if tok:
            members.append(tok)
        if pos < len(raw) and raw[pos] == 0x2C:
            pos += 1
    return members


def grp_entries(group: Optional[bytes]) -> List[Tuple[bytes, int, List[bytes]]]:
    if group is None:
        return []
    out = []
    for line in pp_next_lines(group, GROUP_LIMIT):
        fields = line.split(b":")
        if len(fields) < 3:
            continue
        name = fields[0]
        if not name:
            continue
        gid = pp_id(fields[2])
        if gid is None:
            continue
        raw_members = fields[3] if len(fields) > 3 else b""
        out.append((name[:23], gid, grp_split_members(raw_members)))
    return out


def grp_find_gid(group: Optional[bytes], gid: int) -> Optional[bytes]:
    for name, g, _ in grp_entries(group):
        if g == gid:
            return name
    return None


def id_add_group(lst: List[int], gid: int) -> None:
    if len(lst) >= ID_MAX_GROUPS or gid in lst:
        return
    lst.append(gid)


def id_collect_groups(primary: int, name: Optional[bytes],
                      group: Optional[bytes]) -> List[int]:
    groups: List[int] = []
    id_add_group(groups, primary)
    if name is None:
        return groups
    for _, gid, members in grp_entries(group):
        if any(m == name for m in members[:16]):
            id_add_group(groups, gid)
    return groups


class CredSim:
    def __init__(self, uid: int = 0, gid: int = 0,
                 fail_ops: Sequence[int] = (),
                 fail_calls: Sequence[Tuple[int, int]] = ()):
        self.uid = uid & 0xFFFF
        self.gid = gid & 0xFFFF
        self.fail_ops = set(fail_ops)
        self.fail_calls = set(fail_calls)
        self.calls: Dict[int, int] = {}

    def call(self, op: int) -> Optional[int]:
        n = self.calls.get(op, 0) + 1
        self.calls[op] = n
        if op in self.fail_ops or (op, n) in self.fail_calls:
            return None
        if op == 0:
            return self.uid & 0xFF
        if op == 1:
            return (self.uid >> 8) & 0xFF
        if op == 2:
            return self.gid & 0xFF
        raise AssertionError("unsupported cred op %d" % op)

    def get_cred(self) -> Optional[Tuple[int, int]]:
        lo = self.call(0)
        if lo is None:
            return None
        hi = self.call(1)
        if hi is None:
            return None
        g = self.call(2)
        if g is None:
            return None
        return lo | (hi << 8), g


def groups_parse(args: Sequence):
    """Source model of single_user_parse(argc, argv, &user)."""
    eff = [latin1(a) for a in args]
    i = 0
    ops = 0
    user = None
    while i < len(eff):
        a = eff[i]
        if a == b"--":
            i += 1
            break
        if a.startswith(b"-") and len(a) > 1:
            return None
        break
    while i < len(eff):
        if ops == 0:
            user = eff[i]
        ops += 1
        i += 1
    if ops > 1:
        return None
    return (user,)


def groups_model(args: Sequence,
                 passwd: Optional[bytes] = None,
                 group: Optional[bytes] = None,
                 uid: int = 0, gid: int = 0,
                 fail_ops: Sequence[int] = (),
                 fail_calls: Sequence[Tuple[int, int]] = ()):
    parsed = groups_parse(args)
    if parsed is None:
        return 2, b"", GROUP_USAGE
    user = parsed[0]
    if user is not None:
        pw = pwd_find_name(passwd, user)
        if pw is None:
            msg = b"groups: " + user + b": no such user\n"
            return 1, b"", maux_text(msg)
        primary = pw[2]
        name = pw[0]
    else:
        cred = CredSim(uid, gid, fail_ops, fail_calls).get_cred()
        if cred is None:
            return 1, b"", maux_text("groups: cannot read credentials\n")
        uid_v, gid_v = cred
        primary = gid_v
        pw = pwd_find_uid(passwd, uid_v)
        name = pw[0] if pw is not None else None
    gids = id_collect_groups(primary, name, group)
    parts = []
    for g in gids:
        gname = grp_find_gid(group, g)
        parts.append(gname if gname is not None else str(g).encode())
    return 0, maux_text(b" ".join(parts) + b"\n"), b""


# ---------------------------------------------------------------- banner model

BANNER_FONT = (
    ("A", (0x7E, 0x09, 0x09, 0x09, 0x7E)),
    ("B", (0x7F, 0x49, 0x49, 0x49, 0x36)),
    ("C", (0x3E, 0x41, 0x41, 0x41, 0x22)),
    ("D", (0x7F, 0x41, 0x41, 0x41, 0x3E)),
    ("E", (0x7F, 0x49, 0x49, 0x49, 0x41)),
    ("F", (0x7F, 0x09, 0x09, 0x09, 0x01)),
    ("G", (0x3E, 0x41, 0x49, 0x49, 0x7A)),
    ("H", (0x7F, 0x08, 0x08, 0x08, 0x7F)),
    ("I", (0x00, 0x41, 0x7F, 0x41, 0x00)),
    ("J", (0x20, 0x40, 0x41, 0x3F, 0x01)),
    ("K", (0x7F, 0x08, 0x14, 0x22, 0x41)),
    ("L", (0x7F, 0x40, 0x40, 0x40, 0x40)),
    ("M", (0x7F, 0x02, 0x0C, 0x02, 0x7F)),
    ("N", (0x7F, 0x02, 0x04, 0x08, 0x7F)),
    ("O", (0x3E, 0x41, 0x41, 0x41, 0x3E)),
    ("P", (0x7F, 0x09, 0x09, 0x09, 0x06)),
    ("Q", (0x3E, 0x41, 0x51, 0x21, 0x5E)),
    ("R", (0x7F, 0x09, 0x19, 0x29, 0x46)),
    ("S", (0x46, 0x49, 0x49, 0x49, 0x31)),
    ("T", (0x01, 0x01, 0x7F, 0x01, 0x01)),
    ("U", (0x3F, 0x40, 0x40, 0x40, 0x3F)),
    ("V", (0x1F, 0x20, 0x40, 0x20, 0x1F)),
    ("W", (0x7F, 0x20, 0x18, 0x20, 0x7F)),
    ("X", (0x63, 0x14, 0x08, 0x14, 0x63)),
    ("Y", (0x03, 0x04, 0x78, 0x04, 0x03)),
    ("Z", (0x61, 0x51, 0x49, 0x45, 0x43)),
    ("0", (0x3E, 0x51, 0x49, 0x45, 0x3E)),
    ("1", (0x00, 0x42, 0x7F, 0x40, 0x00)),
    ("2", (0x42, 0x61, 0x51, 0x49, 0x46)),
    ("3", (0x21, 0x41, 0x45, 0x4B, 0x31)),
    ("4", (0x18, 0x14, 0x12, 0x7F, 0x10)),
    ("5", (0x27, 0x45, 0x45, 0x45, 0x39)),
    ("6", (0x3C, 0x4A, 0x49, 0x49, 0x30)),
    ("7", (0x01, 0x71, 0x09, 0x05, 0x03)),
    ("8", (0x36, 0x49, 0x49, 0x49, 0x36)),
    ("9", (0x06, 0x49, 0x49, 0x29, 0x1E)),
    ("\0", (0x00, 0x00, 0x00, 0x00, 0x00)),
    ("-", (0x08, 0x08, 0x08, 0x08, 0x08)),
    (".", (0x00, 0x60, 0x60, 0x00, 0x00)),
    ("!", (0x00, 0x00, 0x5F, 0x00, 0x00)),
    ("?", (0x02, 0x01, 0x59, 0x09, 0x06)),
)
BN_GLYPH_W = 5
BN_GLYPH_H = 7
BN_SPACING = 1
BN_MAX_GLYPHS = 40
BANNER_USAGE = maux_text("usage: banner [-w cols] <text>\n")
BANNER_WIDTH_ERR = maux_text("banner: -w must be 8..255\n")


def c_atoi(raw: bytes) -> int:
    i = 0
    while i < len(raw) and raw[i] in b" \t\n\r\v\f":
        i += 1
    sign = 1
    if i < len(raw) and raw[i] in (0x2B, 0x2D):
        if raw[i] == 0x2D:
            sign = -1
        i += 1
    val = 0
    while i < len(raw) and 0x30 <= raw[i] <= 0x39:
        val = val * 10 + (raw[i] - 0x30)
        i += 1
    return sign * val


def bn_lookup(ch: int) -> Tuple[int, ...]:
    c = ch
    if 0x61 <= c <= 0x7A:
        c -= 0x20
    for name, cols in BANNER_FONT:
        if name != "\0" and ord(name) == c:
            return cols
    for name, cols in BANNER_FONT:
        if name == "?":
            return cols
    raise AssertionError("banner font lacks ?")


def bn_count(text: bytes) -> int:
    return min(len(text), BN_MAX_GLYPHS)


def bn_width(text: bytes, cols: int) -> int:
    n = bn_count(text)
    w = n * (BN_GLYPH_W + BN_SPACING) - BN_SPACING if n > 0 else 0
    if cols > 0 and w > cols:
        return -1
    return w


def bn_line(text: bytes, row: int) -> Optional[bytes]:
    n = bn_count(text)
    if row < 0 or row >= BN_GLYPH_H:
        return None
    out = bytearray()
    for i in range(n):
        g = bn_lookup(text[i])
        for c in range(BN_GLYPH_W):
            out.append(0x23 if (g[c] & (1 << row)) else 0x20)
        if i + 1 < n:
            out.append(0x20)
    return bytes(out)


def banner_cli_help(args: Sequence[bytes]) -> bool:
    for a in args:
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help" or a == b"-h":
            return True
    return False


def banner_model(args: Sequence):
    eff = [latin1(a) for a in args]
    if banner_cli_help(eff):
        return 0, b"", BANNER_USAGE
    cols = 80
    text = bytearray()
    i = 0
    while i < len(eff):
        a = eff[i]
        if a == b"-w" and i + 1 < len(eff):
            i += 1
            cols = c_atoi(eff[i])
            if cols < 8 or cols > 255:
                return 2, b"", BANNER_WIDTH_ERR
        elif a.startswith(b"-") and len(a) > 1:
            return 2, b"", BANNER_USAGE
        else:
            if 0 < len(text) < BN_MAX_GLYPHS:
                text.append(0x20)
            for b in a:
                if len(text) >= BN_MAX_GLYPHS:
                    break
                text.append(b)
        i += 1
    if not text:
        return 2, b"", BANNER_USAGE
    text_b = bytes(text)
    width = bn_width(text_b, cols)
    if width < 0:
        need = bn_count(text_b) * (BN_GLYPH_W + BN_SPACING) - BN_SPACING
        msg = (b'banner: "' + text_b + b'" needs ' +
               str(need).encode() + b" columns (limit " +
               str(cols).encode() + b")\n")
        return 1, b"", maux_text(msg)
    out = bytearray()
    for r in range(BN_GLYPH_H):
        line = bn_line(text_b, r)
        if line is None:
            return 1, b"", b""
        out += maux_text(line + b"\n")
    return 0, bytes(out), b""


def self_check_models():
    # file: literal byte pins + table/unknown/error behavior.
    eq("file usage", file_model([]), (2, b"", FILE_USAGE))
    eq("file ascii", file_model(["f"], files={"F": b"hi"}),
       (0, hb_arg("f") + b"\xBA\xA0" + hb_text("ascii text") + b"\x8D", b""))
    eq("file unknown case-insensitive lookup",
       file_model(["myfile"], files={"MYFILE": b"x"},
                  ftyps={"MYFILE": 0x7F}),
       (0, hb_arg("myfile") + b"\xBA\xA0" +
        hb_text("unknown type $7F") + b"\x8D", b""))
    eq("file typed-case echo",
       file_model(["MYFILE"], files={"myfile": b"x"},
                  ftyps={"MYFILE": 0x7F}),
       (0, hb_arg("MYFILE") + b"\xBA\xA0" +
        hb_text("unknown type $7F") + b"\x8D", b""))
    eq("file dir precedence",
       file_model(["d"], dirs=["D"], ftyps={"D": 0x06}),
       (0, hb_arg("d") + b"\xBA\xA0" + hb_text("directory") + b"\x8D", b""))
    eq("file error",
       file_model(["missing"]),
       (1, b"", hb_arg("missing") + hb_text(": cannot stat") + b"\x8D"))
    # man: literal usage/noentry/pager/copy pins.
    eq("man usage", man_model([]), (2, b"", MAN_USAGE))
    eq("man copy",
       man_model(["ls"], pages={"/usr/man/LS": b"x\x00\x8dy"}, tty=False),
       (0, b"x\x00\x8dy", b""))
    eq("man noentry",
       man_model(["ls"], pages={}, tty=False),
       (1, b"", hb_text("man: no manual entry for ls") + b"\x8D"))
    eq("man pager",
       man_model(["ls"], pages={"/usr/man/LS": b"x"}, tty=True),
       (1, b"", MAN_PAGER))
    eq("man 22 cap",
       man_model(["a" * 22], pages={"/usr/man/" + "A" * 22: b"ok"},
                 tty=False),
       (0, b"ok", b""))
    eq("man 23 cap",
       man_model(["a" * 23], pages={"/usr/man/" + "A" * 23: b"ok"},
                 tty=False),
       (1, b"", hb_text("man: no manual entry for " + "a" * 23) + b"\x8D"))
    # groups: literal model pins.
    pw = b"root:x:0:0::/:/bin/msh\napple:x:1000:100::/:/bin/msh\n"
    gr = b"root:x:0:\nwheel:x:10:apple\nusers:x:100:apple\n"
    eq("groups named",
       groups_model(["apple"], passwd=pw, group=gr),
       (0, maux_text("users wheel\n"), b""))
    eq("groups self",
       groups_model([], passwd=pw, group=gr, uid=1000, gid=100),
       (0, maux_text("users wheel\n"), b""))
    eq("groups unknown self",
       groups_model([], passwd=pw, group=gr, uid=4242, gid=77),
       (0, maux_text("77\n"), b""))
    eq("groups unknown user",
       groups_model(["nobody"], passwd=pw, group=gr),
       (1, b"", maux_text("groups: nobody: no such user\n")))
    eq("groups usage", groups_model(["-h"]),
       (2, b"", GROUP_USAGE))
    eq("groups cred fail",
       groups_model([], passwd=pw, group=gr, uid=1000, gid=100,
                    fail_ops=[2]),
       (1, b"", maux_text("groups: cannot read credentials\n")))
    # banner: literal A output from source font + width/help pins.
    a_rows = (
        " ### \n#   #\n#   #\n#####\n#   #\n#   #\n#   #\n"
    )
    eq("banner A", banner_model(["A"]),
       (0, maux_text(a_rows), b""))
    eq("banner help", banner_model(["-h"]),
       (0, b"", BANNER_USAGE))
    eq("banner usage", banner_model([]),
       (2, b"", BANNER_USAGE))
    eq("banner width",
       banner_model(["-w", "8", "AB"]),
       (1, b"", maux_text('banner: "AB" needs 11 columns (limit 8)\n')))
    eq("banner casefold",
       banner_model(["abc"]), banner_model(["ABC"]))
    eq("banner unknown?s",
       banner_model(["@"]), banner_model(["?"]))
    # Invariant: 40 glyphs needs 239 columns and fits max width 255.
    glyphs = b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.!?"
    eq("banner glyph count", len(glyphs), 40)
    rc, out, err = banner_model(["-w", "239", glyphs.decode()])
    check(rc == 0 and err == b"" and out.count(b"\x8D") == 7,
          "banner full glyph sheet must render 7 lines")


# ---------------------------------------------------------------- @case runner

def case(name: str, tool: str):
    def wrap(fn):
        CASES.append((name, tool, fn))
        return fn
    return wrap


@case("file: usage, missing/empty/dash operands, mixed order and exit", "file")
def _(g):
    ctx = {"harness": "3204"}
    for args in ([], ["missing"], [""], ["-"], ["--"],
                 ["a", "missing", "b"], ["missing", "missing2"]):
        want = file_model(args)
        r = g.run("file", args, **ctx)
        eq("file %r" % (args,), (r.rc, r.out, r.err), want)
    # Mixed success/failure/empty/dir/typed-case echoes operand as typed.
    files = {"F": b"hi", "MYFILE": b"x"}
    dirs = ("D",)
    args = ["f", "missing", "D", "", "MyFile", "-", "--"]
    want = file_model(args, files=files, dirs=dirs)
    r = g.run("file", args, files=files, dirs=dirs, **ctx)
    eq("file mixed", (r.rc, r.out, r.err), want)
    check(want[0] == 1 and want[1].count(b"\x8D") == 3 and
          want[2].count(b"\x8D") == 4, "mixed fixture must pin 3 ok + 4 errors")


@case("file: storage_type dir, all 11 types, regular 0x0F/0x0D, unknowns", "file")
def _(g):
    ctx = {"harness": "3204"}
    # Directory storage_type beats any file_type, including 0x04 and 0x0D.
    for ft in (0x04, 0x06, 0x0D, 0xFF):
        r = g.run("file", ["d"], dirs=("D",), ftyps={"D": ft}, **ctx)
        eq("file dir ftyp=%02x" % ft, (r.rc, r.out, r.err),
           file_model(["d"], dirs=("D",), ftyps={"D": ft}))
        check(r.out == hb_arg("d") + b"\xBA\xA0" + hb_text("directory") +
              b"\x8D", "file dir must print directory")
    # Every table entry, one fixture per type, in one multi-arg run.
    # mli.equ FTYPE_DIR is $0F; a regular file with file_type $0D has
    # no table entry and renders as unknown type $0D.
    types = [0x0F, 0x04, 0x06, 0xFF, 0xFC, 0xFA, 0xFB,
             0xFE, 0xEF, 0xE2, 0xB3]
    files = {"T%02X" % t: bytes([t]) for t in types}
    args = ["t%02x" % t for t in types]
    ftyps = {"T%02X" % t: t for t in types}
    r = g.run("file", args, files=files, ftyps=ftyps, **ctx)
    want = file_model(args, files=files, ftyps=ftyps)
    eq("file 11 table entries", (r.rc, r.out, r.err), want)
    check(r.rc == 0 and r.out.count(b"\x8D") == 11,
          "table run must describe 11 files")
    # Regular file with file_type 0x0F hits the table "directory";
    # file_type 0x0D does not (it is only a storage_type value).
    for ft, present in ((0x0F, hb_text("directory")),
                        (0x0D, hb_text("unknown type $0D"))):
        r = g.run("file", ["dir"], files={"DIR": b"x"},
                  ftyps={"DIR": ft}, **ctx)
        want = file_model(["dir"], files={"DIR": b"x"},
                          ftyps={"DIR": ft})
        eq("file regular ftyp %02X" % ft, (r.rc, r.out, r.err), want)
        check(present in r.out, "regular ftyp %02X description" % ft)
    # Unknown types: NUL, printable and both hex nibble classes (A-F).
    for t in (0x00, 0x01, 0x42, 0x7F, 0x9A, 0xAB, 0xF0):
        r = g.run("file", ["u"], files={"U": b"x"}, ftyps={"U": t}, **ctx)
        want = file_model(["u"], files={"U": b"x"}, ftyps={"U": t})
        eq("file unknown %02X" % t, (r.rc, r.out, r.err), want)
        check(hb_text(b"$%02X" % t) in r.out,
              "unknown type hex must be uppercase pin")


@case("man: arity, sections, leading dash, empty and name-cap errors", "man")
def _(g):
    ctx = {"harness": "3155"}
    pages = {"/usr/man/LS": b"PAGE", "/usr/man/A": b"PAGE"}
    bad_args = (
        [], ["1", "2", "ls"], ["x", "ls"], ["1x", "ls"], ["+1", "ls"],
        ["-1", "ls"], ["1", "2", "ls"], ["-h"], ["--help"],
        ["1", "-h"], ["--help=x"], ["1", "--help"],
    )
    for args in bad_args:
        want = man_model(args, pages=pages, tty=False)
        r = g.run("man", args, files=pages, extra_fdstat="1:1", **ctx)
        eq("man usage %r" % (args,), (r.rc, r.out, r.err), want)
    # Numeric sections are accepted and ignored (0, 1, 9, many digits).
    for sec in ("0", "1", "9", "999999", "0000000000"):
        want = man_model([sec, "ls"], pages=pages, tty=False)
        r = g.run("man", [sec, "ls"], files=pages, extra_fdstat="1:1", **ctx)
        eq("man section %s" % sec, (r.rc, r.out, r.err), want)
        check(r.rc == 0 and r.out == b"PAGE", "man section must copy page")
    # Missing page echoes typed NAME (case preserved), empty name included.
    for args in (["missing"], ["MiSsInG"], ["1", "missing"], [""],
                 ["1", ""]):
        want = man_model(args, pages=pages, tty=False)
        r = g.run("man", args, files=pages, extra_fdstat="1:1", **ctx)
        eq("man noentry %r" % (args,), (r.rc, r.out, r.err), want)
    # Name buffer boundary: 22 bytes fit, 23 bytes is treated as no entry
    # even when the fixture exists.
    n22, n23 = "a" * 22, "a" * 23
    pages2 = {"/usr/man/" + "A" * 22: b"OK22",
              "/usr/man/" + "A" * 23: b"OK23"}
    for name in (n22, n22.upper(), n23, n23.upper()):
        want = man_model([name], pages=pages2, tty=False)
        r = g.run("man", [name], files=pages2, extra_fdstat="1:1", **ctx)
        eq("man name cap len=%d" % len(name), (r.rc, r.out, r.err), want)
    check(man_model([n22], pages=pages2)[0] == 0 and
          man_model([n23], pages=pages2)[0] == 1,
          "man cap fixture must distinguish 22 vs 23")


@case("man: exact unpaged copies across 255-byte refill boundaries", "man")
def _(g):
    ctx = {"harness": "3155"}
    payloads = (
        b"", b"x", b"line1\x8dline2\nLF\x00\xff\x80",
        bytes(range(256)), b"A" * 254, b"B" * 255, b"C" * 256,
        (b"0123456789abcdef" * 32)[:509],
        b"D" * 510, bytes([(i * 7 + 3) & 0xFF for i in range(600)]),
    )
    for idx, page in enumerate(payloads):
        pages = {"/usr/man/PAGE": page}
        r = g.run("man", ["page"], files=pages, extra_fdstat="1:1", **ctx)
        want = man_model(["page"], pages=pages, tty=False)
        eq("man copy len=%d" % len(page), (r.rc, r.out, r.err), want)
        eq("man copy raw len=%d" % len(page), r.out, page)
    # Section form, mixed-case lookup, and non-tty fdstat value 0 (positive)
    # all take the same raw copy path.
    page = b"case\x00\x8dpage\n"
    for args, fd in ((["1", "pAgE"], "1:1"), (["pAgE"], "1:0"),
                     (["0", "PAGE"], "1:2")):
        pages = {"/usr/man/PAGE": page}
        want = man_model(args, pages=pages, tty=False)
        r = g.run("man", args, files=pages, extra_fdstat=fd, **ctx)
        eq("man copy args=%r fd=%s" % (args, fd), (r.rc, r.out, r.err),
           want)
    # Read-only page fixture passed as --wfile must remain byte-identical.
    pages = {"/usr/man/KEEP": b"unchanged\x00\xff"}
    r = g.run("man", ["keep"], wfiles=pages, extra_fdstat="1:1", **ctx)
    eq("man wfile rc/out/err", (r.rc, r.out, r.err), (0, pages["/usr/man/KEEP"], b""))
    eq("man wfile unchanged", r.wfiles["/usr/man/KEEP"], pages["/usr/man/KEEP"])


@case("man: tty default takes paged branch, no /bin/more -> pager error", "man")
def _(g):
    ctx = {"harness": "3155"}
    pages = {"/usr/man/LS": b"PAGE"}
    # Default cmdsim FDSTAT for fd 1 is 0x80 -> :page; with no /bin/more
    # fixture PATHRSLV fails and :nopager prints the error, exit 1.
    for args in (["ls"], ["1", "ls"]):
        want = man_model(args, pages=pages, tty=True)
        r = g.run("man", args, files=pages, **ctx)
        eq("man tty no pager %r" % (args,), (r.rc, r.out, r.err), want)
        check(r.rc == 1 and r.out == b"" and
              r.err == hb_text("man: cannot run pager") + b"\x8D",
              "tty no-pager diagnostic pin")
    # Missing page fails at open before the tty branch; same no-entry result.
    want = man_model(["missing"], pages=pages, tty=True)
    r = g.run("man", ["missing"], files=pages, **ctx)
    eq("man tty missing", (r.rc, r.out, r.err), want)
    # fdstat 0x80 is negative (bit 7): page; 0x7F positive still copies.
    pages2 = {"/usr/man/LS": b"COPY"}
    r = g.run("man", ["ls"], files=pages2, extra_fdstat="1:0x7F", **ctx)
    eq("man fdstat 0x7F copy", (r.rc, r.out, r.err), (0, b"COPY", b""))


@case("groups: parsing, usage shapes, lone dash/-- and credential errors", "groups")
def _(g):
    ctx = {"harness": "3155"}
    pw = b"root:x:0:0::/:/bin/msh\napple:x:1000:100::/:/bin/msh\n"
    gr = b"root:x:0:\nwheel:x:10:apple\nusers:x:100:apple\n"
    base = dict(passwd=pw, group=gr, uid=1000, gid=100)
    shapes = (
        [], ["--"], ["-"], ["--", "-"], ["--", "--help"], ["--", "-x"],
        ["-h"], ["--help"], ["-x"], ["--x"], ["apple", "extra"],
        ["apple", "--"], ["", ], ["--", ""],
    )
    for args in shapes:
        r = g.run("groups", args, files={"/etc/passwd": pw, "/etc/group": gr},
                  cred=(1000, 100), **ctx)
        want = groups_model(args, **base)
        eq("groups args=%r" % (args,), (r.rc, r.out, r.err), want)
    # Credential failures: each op and call boundary fails closed with rc1.
    for fail_ops, fail_calls, label in (
        ((0,), (), "op0"),
        ((1,), (), "op1"),
        ((2,), (), "op2"),
        ((), ((0, 1),), "call0"),
        ((), ((1, 1),), "call1"),
        ((), ((2, 1),), "call2"),
    ):
        r = g.run("groups", [], files={"/etc/passwd": pw, "/etc/group": gr},
                  cred=(1000, 100), cred_fail_ops=fail_ops,
                  cred_fail_calls=fail_calls, **ctx)
        want = groups_model([], passwd=pw, group=gr, uid=1000, gid=100,
                            fail_ops=fail_ops, fail_calls=fail_calls)
        eq("groups cred fail %s" % label, (r.rc, r.out, r.err), want)
        check(r.rc == 1 and r.out == b"" and
              r.err == maux_text("groups: cannot read credentials\n"),
              "credential failure must fail closed")
    # Named user lookup does not touch SYS_CRED: even failing ops work.
    r = g.run("groups", ["apple"],
              files={"/etc/passwd": pw, "/etc/group": gr},
              cred_fail_ops=(0, 1, 2), **ctx)
    eq("groups named ignores cred failure", (r.rc, r.out, r.err),
       groups_model(["apple"], **base))
    check(r.rc == 0 and r.out == maux_text("users wheel\n"),
          "named lookup must not depend on SYS_CRED")


@case("groups: self/named resolution, unknown ids, missing files, hi uid", "groups")
def _(g):
    ctx = {"harness": "3155"}
    pw = (b"root:x:0:0:Super User:/root:/bin/msh\n"
          b"apple:x:1000:100:Apple User:/home/apple:/bin/msh\n"
          b"nogroup:x:1001:1001::/:/bin/msh\n")
    gr = (b"root:x:0:\n"
          b"users:x:100:apple\n"
          b"wheel:x:10:apple\n"
          b"other:x:200:apple,root\n")
    # Named users: primary gid first, then /etc/group order (users=100,
    # wheel=10, other=200), no duplicate primary.
    for user in ("root", "apple", "nogroup"):
        r = g.run("groups", [user],
                  files={"/etc/passwd": pw, "/etc/group": gr}, **ctx)
        want = groups_model([user], passwd=pw, group=gr)
        eq("groups named %s" % user, (r.rc, r.out, r.err), want)
    check(groups_model(["apple"], passwd=pw, group=gr)[1] ==
          maux_text("users wheel other\n"),
          "named order fixture must pin file order")
    # Named lookup is case-sensitive and requires whole-file /etc/passwd;
    # unknown named user message quotes the operand low-bit.
    for user in ("Apple", "APPLE", "nobody", "a" * 20):
        r = g.run("groups", [user],
                  files={"/etc/passwd": pw, "/etc/group": gr}, **ctx)
        want = groups_model([user], passwd=pw, group=gr)
        eq("groups unknown named %s" % user, (r.rc, r.out, r.err), want)
    # Self credentials: uid/gid decode includes high byte; known user gets
    # supplementaries, unknown uid is primary-only numeric fallback.
    cases = (
        ((0, 0), True, True),
        ((1000, 100), True, True),
        ((1001, 1001), True, True),
        ((1000, 10), True, True),
        ((4242, 77), True, True),
        ((0x1234, 0x0A0B), True, True),
        ((1000, 100), False, True),
        ((1000, 100), True, False),
        ((4242, 77), False, True),
        ((1000, 100), True, None),
    )
    for (u, gi), have_pw, have_gr in cases:
        files = {}
        if have_pw is True:
            files["/etc/passwd"] = pw
        elif have_pw is None:
            files["/etc/passwd"] = b""
        if have_gr is True:
            files["/etc/group"] = gr
        elif have_gr is None:
            files["/etc/group"] = b"# comments only\n"
        r = g.run("groups", [], files=files, cred=(u, gi), **ctx)
        want = groups_model([], passwd=files.get("/etc/passwd"),
                            group=files.get("/etc/group"), uid=u, gid=gi)
        eq("groups self uid=%d gid=%d files=%r" % (u, gi, sorted(files)),
           (r.rc, r.out, r.err), want)
    # Missing /etc/passwd for named user = no such user, exit 1.
    r = g.run("groups", ["apple"], files={"/etc/group": gr}, **ctx)
    want = groups_model(["apple"], passwd=None, group=gr)
    eq("groups named missing passwd", (r.rc, r.out, r.err), want)


@case("groups: LF/CRLF/CR/$8D, comments, whitespace, malformed and id rules", "groups")
def _(g):
    ctx = {"harness": "3155"}
    # CRLF + trailing spaces/tabs + comments + blank + malformed lines;
    # every valid record is modeled by pwd_parse.c stepping.
    pw = (b"# comment\n"
          b"\n"
          b"badline\n"
          b"short:x:5\n"
          b"nan:x:12x:12::/:/bin/msh\n"
          b"big:x:99999:0::/:/bin/msh\n"
          b"neg:x:-1:0::/:/bin/msh\n"
          b"notgid:x:100:99999::/:/bin/msh\n"
          b"dr:x:1000:100\r\n"
          b"  \t \n"
          b"apple:x:1000:100:User Name:/home/a:/bin/msh   \t\r\n"
          b"ghost:x:0:0\n")
    gr = (b"# group comment\r\n"
          b"root:x:0:\r\n"
          b"badline\n"
          b"nan:x:12x:apple\n"
          b"big:x:99999:apple\n"
          b"short:x:5\n"
          b"users:x:100:apple, ghost ,root\r\n"
          b"wheel:x:10:apple\n"
          b"empty:x:60:,,\n"
          b"trail:x:61:apple,\n"
          b"dup:x:62:apple\t \r\n")
    for args, cred in ((["apple"], None), (["root"], None), (["dr"], None),
                       ([], (1000, 100))):
        files = {"/etc/passwd": pw, "/etc/group": gr}
        kw = dict(passwd=pw, group=gr)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups parse args=%r cred=%r" % (args, cred),
           (r.rc, r.out, r.err), want)
    # Legacy CR-only and Apple II high-bit $8D files have no interior LF,
    # so each stays one invalid record (pinned legacy non-split behavior).
    for sep in (b"\r", b"\x8d"):
        pw2 = sep.join((b"apple:x:1000:100", b"root:x:0:0")) + sep
        gr2 = sep.join((b"users:x:100:apple", b"wheel:x:10:apple")) + sep
        for args, cred in ((["apple"], None), ([], (1000, 100))):
            files = {"/etc/passwd": pw2, "/etc/group": gr2}
            kw = dict(passwd=pw2, group=gr2)
            if cred is not None:
                kw.update(uid=cred[0], gid=cred[1])
            r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
            want = groups_model(args, **kw)
            eq("groups legacy %r args=%r" % (sep, args),
               (r.rc, r.out, r.err), want)
    # Duplicate gid: getgrgid returns first matching name; non-matching
    # empty/space tokens in members are not trimmed/matched.
    pw3 = b"u:x:7:7\n"
    gr3 = (b"first:x:7:u\nsecond:x:7:u\n"
           b"spaces:x:70: u ,u2\n"
           b"empties:x:71:,,u\n"
           b"commas:x:72:u,,u\n"
           b"tail:x:73:x,u \n")
    for args, cred in ((["u"], None), ([], (7, 7))):
        files = {"/etc/passwd": pw3, "/etc/group": gr3}
        kw = dict(passwd=pw3, group=gr3)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups dup/space args=%r" % (args,), (r.rc, r.out, r.err), want)


@case("groups: membership order/dedup, 16-group cap and 8-member cap", "groups")
def _(g):
    ctx = {"harness": "3155"}
    pw = b"apple:x:1000:100::/:/bin/msh\n"
    # 20 matching groups after primary 100; id_collect_groups starts with
    # primary and stops adding once ID_MAX_GROUPS=16 is reached.
    lines = [b"users:x:100:apple\n"]
    gids = [100]
    for i in range(30, 50):
        lines.append(b"g%d:x:%d:apple\n" % (i, i))
        gids.append(i)
    gr = b"".join(lines)
    for args, cred in ((["apple"], None), ([], (1000, 100))):
        files = {"/etc/passwd": pw, "/etc/group": gr}
        kw = dict(passwd=pw, group=gr)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups 16 cap args=%r" % (args,), (r.rc, r.out, r.err), want)
        words = r.out.split(b"\xA0")
        check(len(words) == 16, "16-group cap must emit exactly 16 names")
        check(words[0].rstrip(b"\x8D") == hb_text("users"),
              "primary group must be first")
    # Dedup: repeated same gid in two group records matches once (first
    # name wins on output); primary gid repeated in file is not duplicated.
    gr_dedup = (b"users:x:100:apple\n"
                b"wheel:x:10:apple\n"
                b"wheel2:x:10:apple\n"
                b"users2:x:100:apple\n"
                b"last:x:20:apple,wheel\n")
    for args, cred in ((["apple"], None), ([], (1000, 100))):
        files = {"/etc/passwd": pw, "/etc/group": gr_dedup}
        kw = dict(passwd=pw, group=gr_dedup)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups dedup args=%r" % (args,), (r.rc, r.out, r.err), want)
    check(groups_model(["apple"], passwd=pw, group=gr_dedup)[1] ==
          maux_text("users wheel last\n"),
          "dedup fixture must pin first-name and primary dedup")
    # Member-array cap: grp.c fills MAUX_GRP_MAX_MEMBERS=8 nonempty tokens;
    # id_group_has_member only scans the first 16 pointers.  Put apple as
    # the 8th token (matched) and 9th token (not matched).
    gr_mem = (b"m8:x:80:a,b,c,d,e,f,g,apple\n"
              b"m9:x:90:a,b,c,d,e,f,g,h,apple\n")
    r = g.run("groups", ["apple"],
              files={"/etc/passwd": pw, "/etc/group": gr_mem}, **ctx)
    want = groups_model(["apple"], passwd=pw, group=gr_mem)
    eq("groups 8-member cap", (r.rc, r.out, r.err), want)
    check(want[1] == maux_text("100 m8\n"),
          "8-member cap fixture must match m8 only")


@case("groups: whole-file slurp caps 2047/1023 and member raw 127 cap", "groups")
def _(g):
    ctx = {"harness": "3155"}
    # /etc/passwd slurps 2047 bytes.  Put comment padding before apple so
    # the 2048-byte read truncates before apple; named lookup must miss and
    # self uid 1000 has no name (primary numeric only).
    pad_pw = b"# " + b"p" * 2040 + b"\n"
    pw_late = pad_pw + b"apple:x:1000:100::/:/bin/msh\n"
    gr = b"users:x:100:apple\nwheel:x:10:apple\n"
    for args, cred in ((["apple"], None), ([], (1000, 100))):
        files = {"/etc/passwd": pw_late, "/etc/group": gr}
        kw = dict(passwd=pw_late, group=gr)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups passwd cap args=%r" % (args,), (r.rc, r.out, r.err), want)
    check(groups_model(["apple"], passwd=pw_late, group=gr)[0] == 1,
          "passwd cap fixture must hide late user")
    # /etc/group slurps 1023 bytes: early group visible, late group beyond
    # the cap must be invisible.
    pw = b"apple:x:1000:100::/:/bin/msh\n"
    pad_g = b"# " + b"g" * 1020 + b"\n"
    gr_late = (b"users:x:100:apple\n" + pad_g +
               b"late:x:55:apple\n")
    for args, cred in ((["apple"], None), ([], (1000, 100))):
        files = {"/etc/passwd": pw, "/etc/group": gr_late}
        kw = dict(passwd=pw, group=gr_late)
        if cred is not None:
            kw.update(uid=cred[0], gid=cred[1])
        r = g.run("groups", args, files=files, cred=cred or (0, 0), **ctx)
        want = groups_model(args, **kw)
        eq("groups group cap args=%r" % (args,), (r.rc, r.out, r.err), want)
    check(b"late" not in groups_model([], passwd=pw, group=gr_late,
                                      uid=1000, gid=100)[1],
          "group cap fixture must hide late group")
    # MAUX_GRP_MEMBERS_MAX=128 -> raw list truncates at 127 bytes; apple
    # after byte 127 is not a member.
    raw_pad = b"x" * 126 + b",apple"
    gr_raw = (b"users:x:100:apple\n"
              b"cut:x:66:" + raw_pad + b"\n"
              b"edge:x:67:" + b"y" * 121 + b",apple\n")
    r = g.run("groups", ["apple"],
              files={"/etc/passwd": pw, "/etc/group": gr_raw}, **ctx)
    want = groups_model(["apple"], passwd=pw, group=gr_raw)
    eq("groups member raw cap", (r.rc, r.out, r.err), want)
    check(want[1].count(hb_text("cut")) == 0 and
          hb_text("edge") in want[1],
          "member raw cap fixture must include edge only")


@case("banner: cli_help scan, usage, -w parsing forms and option edges", "banner")
def _(g):
    ctx = {"harness": "3204"}
    argsets = (
        [], [""], ["-w"], ["-w", "7", "A"], ["-w", "256", "A"],
        ["-w", "0", "A"], ["-w", "-5", "A"], ["-w", "abc", "A"],
        ["-w", "8", "A"], ["-w", "8x", "A"], ["-w", "+12", "A"],
        ["-w", " 12", "A"], ["-w", "008", "A"],
        ["-h"], ["--help"], ["-h", "A"], ["--help", "A"],
        ["-w", "-h"], ["-", "-h"], ["A", "-h"], ["A", "--help"],
        ["--"], ["--", "A"], ["-w20", "A"], ["--help=x"], ["-x"],
        ["A", "-x"], ["A", "-w"], ["A", "-w", "20"],
        ["-w", "8", "-w", "80", "ABCDEFGHIJKLMN"],
        ["-w", "80", "-w", "8", "AB"],
        ["-w", "20", "A", "-w", "10", "B"],
    )
    for args in argsets:
        want = banner_model(args)
        r = g.run("banner", args, **ctx)
        eq("banner args=%r" % (args,), (r.rc, r.out, r.err), want)
    # A lone "-" is a literal text operand (minus glyph), not an option.
    eq("Banner lone dash", banner_model(["-"])[0], 0)
    # Help exit 0 vs usage exit 2 share the exact usage text.
    eq("Banner help rc", banner_model(["-h"])[0], 0)
    eq("Banner bad option rc", banner_model(["-x"])[0], 2)
    eq("Banner -w missing rc", banner_model(["-w"])[0], 2)


@case("banner: width boundaries, 40-glyph clip, joining and error text", "banner")
def _(g):
    ctx = {"harness": "3204"}
    argsets = (
        ["A" * 13], ["A" * 14], ["A" * 15],
        ["-w", "8", "A"], ["-w", "8", "AB"],
        ["-w", "76", "A" * 13], ["-w", "77", "A" * 13],
        ["-w", "82", "A" * 14], ["-w", "83", "A" * 14],
        ["-w", "88", "A" * 15], ["-w", "89", "A" * 15],
        ["A" * 40], ["-w", "238", "A" * 40], ["-w", "239", "A" * 40],
        ["-w", "255", "A" * 40], ["-w", "255", "A" * 41],
        ["A" * 39, "B"], ["A" * 38, "", "B"],
        ["", "A"], ["A", "", "B"], ["A B"], ["A", "B"],
        ["A", "B", "C"], ["AB", "CD"],
    )
    for args in argsets:
        want = banner_model(args)
        r = g.run("banner", args, **ctx)
        eq("banner width args=%r" % ([x[:12] + ("..." if len(x) > 12 else "")
                                      for x in args],), (r.rc, r.out, r.err),
           want)
    # Clipped 41-char text error quotes exactly the first 40 chars and 239.
    rc, out, err = banner_model(["A" * 41])
    eq("banner clip error rc/out", (rc, out), (1, b""))
    eq("banner clip error text", err,
       maux_text('banner: "' + "A" * 40 +
                 '" needs 239 columns (limit 80)\n'))
    # Empty argv operands do not produce glyphs or spaces of their own:
    # ["", "A"] == ["A"], and ["A", "", "B"] inserts two join spaces.
    eq("banner leading empty", banner_model(["", "A"]), banner_model(["A"]))
    rc, out, err = banner_model(["A", "", "B"])
    check(rc == 0 and out.count(b"\x8D") == 7,
          "empty operand join must render 7 rows")


@case("banner: full glyph sheet, case folding, unknown/space fallback", "banner")
def _(g):
    ctx = {"harness": "3204"}
    glyphs = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-.!?"
    lower = glyphs.lower()
    for args in (["-w", "239", glyphs], ["-w", "239", lower]):
        want = banner_model(args)
        r = g.run("banner", args, **ctx)
        eq("banner glyph sheet %s" % ("lower" if args[-1].islower()
                                      else "upper"),
           (r.rc, r.out, r.err), want)
        check(r.rc == 0 and r.out.count(b"\x8D") == 7,
              "glyph sheet must render 7 lines")
    # Case folding produces identical bytes.
    eq("banner fold", banner_model(["-w", "239", glyphs]),
       banner_model(["-w", "239", lower]))
    # Unknown characters, literal space in an operand, and argv-join space
    # all use the '?' glyph fallback.
    for args in (["@"], ["#"], ["_"], ["~"], ["?"], ["A B"], ["A", "B"],
                 ["@#_?"], ["-"], ["-w", "8", "-"]):
        want = banner_model(args)
        r = g.run("banner", args, **ctx)
        eq("banner glyph args=%r" % (args,), (r.rc, r.out, r.err), want)
    eq("banner space qmark", banner_model(["A B"]), banner_model(["A?B"]))
    eq("banner join space", banner_model(["A", "B"]),
       banner_model(["A B"]))
    eq("banner unknown qmark", banner_model(["@#_"]),
       banner_model(["???"]))


# --------------------------------------------------------------- cardless

def compile_harness(which, work):
    src = HARNESSES[which]
    if not src.is_file():
        raise SetupError("missing harness %s" % src)
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    exe = work / ("cmdsim_" + which)
    cmd = [
        "gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr), "-o", str(exe), str(src),
        str(vr / "vrEmu6502.c"),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim_%s compile failed:\n%s" %
                         (which, r.stderr[-1500:]))
    return exe


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    suite = Path(__file__).resolve()
    ck(suite.is_file(), "tracked suite present: %s" % suite.name)
    src = suite.read_text(encoding="utf-8", errors="replace")
    body = "\n".join(src.splitlines()[1:])
    bad_patterns = [
        ("usr-bin-path", re.compile("/usr/" + "bin/")),
        ("which-lookup", re.compile("shutil" + r"\.which\b")),
        ("system-shell", re.compile("os" + r"\.system\(")),
        ("host-tool-subprocess", re.compile(
            "subprocess" + r"\.(?:run|call|check_output)\(\s*\[[^\]]*"
            r"['\"](?:file|man|groups|banner)['\"]")),
    ]
    for label, rx in bad_patterns:
        ck(not rx.search(body), "no host-tool oracle marker: %s" % label)
    # Card-dependent behavioral drop-in: no host-only opt-in marker, so a
    # cardless standard run defers/fails closed instead of silently skipping.
    head10 = "\n".join(src.splitlines()[:10])
    ck(not re.search(r"^# a2-host-only:\s*yes", head10, re.M),
       "card-dependent suite does not opt into --host-only")
    for which, markers in (
        ("3204", ("SYSCALL_PC 0xFF00", "SYS_GFI", "case 0xC4:",
                  "case 0xC8:", "case 0xCA:", "case 0xCC:",
                  "--rfile", "--wfile", "--dir", "--ftyp",
                  "CMDSIM_STDIN_PIPE", "vrEmu6502")),
        ("3155", ("SYSCALL_PC 0xFF00", "SYS_CRED", "SYS_FDSTAT",
                  "case 36:", "case 11:", "case 0xC4:",
                  "case 0xC8:", "case 0xCA:", "case 0xCC:",
                  "--rfile", "--wfile", "--dir", "--cred",
                  "--cred-fail-op", "--cred-fail-call", "--fdstat",
                  "vrEmu6502")),
    ):
        p = HARNESSES[which]
        ck(p.is_file(), "tracked cmdsim harness present: %s" % p.name)
        text = p.read_text(encoding="utf-8", errors="replace") \
            if p.is_file() else ""
        for marker in markers:
            ck(marker in text, "cmdsim_a2_%s marker: %s" % (which, marker))
    work_root = ROOT / "build" / "tmp"
    work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="a2-3656-cardless-",
                                 dir=str(work_root)))
    try:
        for which in HARNESSES:
            try:
                compile_harness(which, work)
                ck(True, "cmdsim_a2_%s compiles (-Werror, vrEmu6502)" % which)
            except SetupError as exc:
                ck(False, "cmdsim_a2_%s compiles (-Werror, vrEmu6502)" % which,
                   str(exc))
    finally:
        shutil.rmtree(work, ignore_errors=True)
    model_err = ""
    try:
        self_check_models()
    except Exception as exc:
        model_err = "%s: %s" % (type(exc).__name__, exc)
    ck(not model_err, "independent source models self-check", model_err)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3656: FAIL (%d cardless structural failures)" % failed)
        return 1
    print("SUMMARY: %d cardless structural checks passed; shipped-binary "
          "behavioral suite SKIPPED (no staged card; 0 guest runs, "
          "0 MAME boots)" % len(checks))
    print("A2-3656: SKIP (cardless structural stage passed; shipped-binary "
          "behavioral suite skipped without a staged card)")
    # A2_ALLOW_SKIP: explicit --cardless structural-stage contract; never PASS.
    return 0


# ------------------------------------------------------------- card stage

def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


def extract_bins(card, work):
    a2minix = ROOT / "build" / "tools" / "a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card tools "
                         "first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    names = set(listing.stdout.split())
    bindir = work / "bin"
    bindir.mkdir()
    bins = {}
    for t in TOOLS:
        if t not in names:
            raise SetupError("/bin/%s is not present on %s" % (t, card))
        dst = bindir / t
        with open(dst, "wb") as fh:
            r = subprocess.run([str(a2minix), "cat", str(card), "/bin/" + t],
                               stdout=fh, stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise SetupError("a2minix cat /bin/%s failed: %s" %
                             (t, r.stderr.decode("latin1")[:200]))
        bins[t] = dst
    return bins


def verify_binaries(bins, source):
    for t in TOOLS:
        raw = bins[t].read_bytes()
        sha = hashlib.sha256(raw).hexdigest()
        n, h = PINNED[t]
        check(len(raw) == n and sha == h,
              "%s /bin/%s provenance mismatch: size=%d sha256=%s" %
              (source, t, len(raw), sha))


class Guest:
    def __init__(self, bins, sims, work):
        self.bins = bins
        self.sims = sims
        self.work = work
        self.runs = 0
        self.seq = 0

    def run(self, tool, args=(), harness="3204", stdin=b"", files=None,
            wfiles=None, dirs=(), ftyps=None, extra_fdstat=None,
            cred=None, cred_fail_ops=(), cred_fail_calls=()):
        self.seq += 1
        self.runs += 1
        d = self.work / ("r%05d" % self.seq)
        d.mkdir()
        inp = d / "stdin"
        inp.write_bytes(stdin)
        outp = d / "out"
        errp = d / "err"
        cmd = [str(self.sims[harness]), str(self.bins[tool]), str(inp),
               str(outp), str(errp), str(MAX_CYCLES)]
        for a in (tool,) + tuple(args):
            cmd += ["--arg", a]
        wpaths = {}
        for idx, (name, data) in enumerate((files or {}).items()):
            p = d / ("f_%d" % idx)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for idx, (name, data) in enumerate((wfiles or {}).items()):
            p = d / ("w_%d" % idx)
            p.write_bytes(data)
            wpaths[name] = p
            cmd += ["--wfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        for name, val in (ftyps or {}).items():
            cmd += ["--ftyp", "%s=0x%02X" % (name, val)]
        if extra_fdstat is not None:
            cmd += ["--fdstat", extra_fdstat]
        if cred is not None:
            cmd += ["--cred", "%d:%d" % (cred[0], cred[1])]
        for op in cred_fail_ops:
            cmd += ["--cred-fail-op", str(op)]
        for op, call in cred_fail_calls:
            cmd += ["--cred-fail-call", "%d:%d" % (op, call)]
        r = subprocess.run(cmd, capture_output=True)
        hs = r.stderr.decode("latin1", "replace").splitlines()
        if harness == "3204":
            rx = re.compile(r"^cmdsim: cycles=(\d+) syscalls=(\d+) "
                            r"status=(-?\d+) final_pc=[0-9A-F]{4}$")
        else:
            rx = re.compile(r"^cmdsim: cycles=(\d+) syscalls=(\d+) "
                            r"status=(-?\d+) pc=[0-9A-F]{4}$")
        if len(hs) != 1 or not rx.match(hs[0]):
            raise Failure("%s/%s harness stderr unexpected: %r" %
                          (tool, harness, hs))
        m = rx.match(hs[0])
        cycles = int(m.group(1))
        status = int(m.group(3))
        if r.returncode != status or status < 0 or cycles >= MAX_CYCLES:
            raise Failure("%s/%s harness status=%d rc=%d cycles=%d" %
                          (tool, harness, status, r.returncode, cycles))
        wf = {}
        for name, p in wpaths.items():
            wf[name] = p.read_bytes() if p.is_file() else None
        return Result(r.returncode, outp.read_bytes(), errp.read_bytes(),
                      wf, cycles)


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3656 shipped 65C02 file/man/groups/banner option "
                    "and edge suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="pre-extracted /bin dir")
    ap.add_argument("--cardless", action="store_true",
                    help="run tracked structural/model checks only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bins = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            for t, p in bins.items():
                if not p.is_file():
                    raise SetupError("missing %s in --bin-dir" % p)
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                if args.card:
                    raise SetupError("--card not found: %s" % args.card)
                raise SetupError(
                    "workstation card missing: %s (build it with "
                    "scripts/build-direct-workstation-image.sh or pass "
                    "--cardless for the structural stage)" % CARD_DEFAULT)
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3656 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        self_check_models()
        print("A2-3656 oracle: independent source-model self-check PASS")
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3656-", dir=str(work_root)))
        try:
            if bins is None:
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sims = {which: compile_harness(which, work)
                    for which in HARNESSES}
            g = Guest(bins, sims, work)
            failures = []
            for name, tool, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-66s [%-8s] %2d runs" %
                          (name, tool, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-66s [%-8s] %2d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                if g.runs <= before and tool in TOOLS:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" % (len(CASES), g.runs, len(failures)))
                print("A2-3656: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3656: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{file,man,groups,banner})" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3656: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3656: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
