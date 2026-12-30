#!/usr/bin/env python3
"""A2-3131: deterministic HOST option/edge-case suite for the SHIPPED 65C02
/bin/{whoami,id,uname,hostname} binaries extracted from the maux direct
workstation card (build/disks/maux-direct-workstation.hdv).

No host-GNU mocks: the actual shipped 65C02 binaries run under
os/maux/direct/test/cmdsim_a2_3131.c (vrEmu6502 + $FF00 syscall shim, host
gcc build), with maux's startup ABI (argc $0200, argv pointers $0201,
high-bit strings $0300+).  The C tools (whoami/id/hostname) get the libc
startup wrapper that clears bit 7 of argv; the assembly liba tool (uname)
sees the raw high-bit argv.  Every case compares exact stdout bytes, exact
stderr bytes, the guest exit status, optional writable-file bytes, and the
semantic syscall log (cred calls, optional read/write chunking).

Coverage:
  * whoami: single_user_parse usage errors (-h/--help/--version/flags/'-'/
    operands/-- forms), exit 2; /etc/passwd lookup by effective uid (card
    root/bin/apple, LF/CRLF/CR/Apple II $8D, comments/blank/malformed,
    duplicate uid first wins, 23-char name truncation, 2047-byte slurp cap,
    missing/empty/directory/open error/read error), numeric uid fallback,
    fail-closed SYS_CRED handling (gh#45: one uid pair; a failed read exits
    1 with a credential diagnostic, never root/partial id), stdin ignored
    and stdout pipe parity.
  * id: cli_help -h/--help rc0 vs usage rc2 (unknown options, --bogus,
    clusters, extra operands), '--', '-' and unknown-user rc1 diagnostics;
    default uid/euid/gid/egid/groups formatting and all -u/-g/-G/-n
    combinations/fixed order for self and named users; /etc/passwd and
    /etc/group LF/CR/CRLF/Apple II $8D, mixed LF/CRLF, final unterminated
    record, trailing spaces/tabs before LF/CRLF/EOF (gh#44 CRLF group
    supplementary membership fixed), missing EOF newline, comments,
    malformed/short/overlong ids, duplicate uid/name/gid,
    2047/1023 slurp caps, 16-group cap/dedup, group-name fallback, fail-closed
    SYS_CRED handling (gh#45: one uid+gid read; a failed read exits 1 with a
    credential diagnostic, never uid/gid 0 or partial id), stdin ignored and
    stdout pipe parity.
  * uname: -s/-n/-r/-v/-m/-a clusters, duplicates, fixed field order, '--'
    consumed, '-- -s'/'-'/operands/unknown flags usage rc2 with the contract
    trailing CR ($8D) on tty and pipe-buffered stderr (A2-3554/gh#43);
    /etc/hostname nodename token rules (frozen card fixture low-bit a2e0,
    LF/CR/CRLF/Apple II $8D/$8A,
    high-bit space/tab quirks, 63/64 and 127-byte read cap, missing/empty/
    directory/open/read errors, punctuation/dash/NUL tokens); /etc/wozix-
    release version stamp (frozen card fixture 1.0+g7aa9836e+1903, LF/CR/CRLF/$8D/
    $8A trimming, lowercase hex/length/space/punctuation/range boundaries,
    127-byte read cap, fallback 1.0); stdout tty vs pipe full-buffering write
    chunking, stdout write error exit 1, stdin ignored.
  * hostname: cli_help/-h/--help rc0, usage rc2, invalid RFC 1123 labels rc1
    (empty, '-', leading/trailing dash, 64 bytes, underscore/dot/slash/
    space/non-ASCII, -- forms), 63-byte valid labels, writes raw low-bit LF
    to /etc/hostname (O_TRUNC overwrite), create/open/write error diagnostics
    with exact strerror text; read first-token/fallback (missing/empty/
    directory/open/read error, LF/CR/CRLF, Apple II $8D/$8A preservation
    quirk, whitespace/tab leading/trailing, 63-byte truncation, 256-byte
    read boundary, embedded NUL, high-bit bytes, frozen card fixture a2e0),
    stdin ignored and stdout pipe parity.

Provenance: the four binaries are extracted from the staged card via
build/tools/a2minix and their size and sha256 are printed as provenance only
(no hard-coded binary size/sha equality pins).  When same-checkout seeded or
built outputs exist the suite verifies the extracted bytes equal those
outputs; the behavior cases decide pass/fail.  uname is the patched maux
assembly build; whoami/id/hostname are the LLVM-MOS builds.
Known defects are pinned as named XFAIL cases; fixing one yields XPASS so the
pin must be removed, and --strict fails while any known defect remains.
gh#43 (uname usage missing trailing CR) was fixed in A2-3554, gh#44 (CRLF
/etc/group dropping supplementary membership) was fixed in A2-3555, and gh#45
(failed SYS_CRED reads reporting root/partial ids) was fixed in A2-3519; all
three are now ordinary fail-closed/behavioral coverage and no XFAIL pins remain.
A fresh card-less --host-only checkout runs only tracked structural/wiring
checks and reports SKIP (not PASS) for the unrun shipped-binary stage; an
explicitly missing --card/bin-dir is a setup failure (rc 2), never a pass.

Usage: test-a2-3131-cmd-opt.py [--card HDV] [--bin-dir DIR] [--cardless]
                               [--keep] [--strict]
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("whoami", "id", "uname", "hostname")
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
DEFAULT_CYCLES = 5_000_000

BUILD_PATHS = {
    "whoami": ROOT / "build" / "bin" / "maux-llvm" / "whoami.bin",
    "id": ROOT / "build" / "bin" / "maux-llvm" / "id.bin",
    "uname": ROOT / "third_party" / "src" / "maux-patched" / "build" / "uname.bin",
    "hostname": ROOT / "build" / "bin" / "maux-llvm" / "hostname.bin",
}

CR = 0x8D
DELHI = 0x7F

# Frozen /etc fixtures (captured from base-7aa9836e; NOT a live copy of the
# current checkout's staged card).  They keep behavior checks deterministic
# across card rebuilds; verify_binaries prints the actual extracted binaries
# size/sha256 as provenance.
CARD_PASSWD = (
    b"# /etc/passwd -- name:hash:uid:gid:gecos:dir:shell. A hash is $ and 15 characters\n"
    b"# (apps/maux/pwhash.h); * or x is a locked account; empty, no password.\n"
    b"# Change one with passwd (yours) or chpasswd (root's).\n"
    b"root:$rT.0mroE/iSFyX3:0:0:Super User:/root:/bin/msh\n"
    b"bin:*:1:1:System Binaries:/bin:/bin/false\n"
    b"apple:$aP.1L9Z9gfmH7k7:1000:100:Apple User:/home/apple:/bin/msh\n"
)
CARD_GROUP = (
    b"# /etc/group -- name:password:gid:members\n"
    b"root:x:0:\n"
    b"bin:x:1:\n"
    b"wheel:x:10:apple\n"
    b"users:x:100:apple\n"
)
CARD_HOSTNAME = b"a2e0\n"
CARD_RELEASE = b"7aa9836e2449ca1a3540addce0688764cf3fba6c 2026-12-21T19:03:22Z\n"
PASSWD_NOHDR = CARD_PASSWD.split(b"# Change one with passwd (yours) or chpasswd (root's).\n", 1)[1]
GROUP_NOHDR = CARD_GROUP.split(b"# /etc/group -- name:password:gid:members\n", 1)[1]


# ---------------------------------------------------------------------------
# encoding and shared text helpers
# ---------------------------------------------------------------------------
def hb(s) -> bytes:
    if isinstance(s, str):
        s = s.encode("latin1")
    return bytes((b | 0x80) for b in s)


def hi(s) -> bytes:
    return hb(s) + bytes([CR])


def text_encode(data: bytes) -> bytes:
    """rw.c write(1/2) maux text mode: LF -> $8D, then bit 7 set."""
    return bytes(((0x0D if b == 0x0A else b) | 0x80) for b in data)


def guest_arg_bytes(a) -> bytes:
    if isinstance(a, bytes):
        return a
    return str(a).encode("latin1")


def arg_text(a) -> bytes:
    """ELF/LLVM libc startup clears bit 7 of staged high-bit argv bytes."""
    return bytes((b & DELHI) for b in guest_arg_bytes(a))


WHOAMI_USAGE = text_encode(b"usage: whoami\n")
ID_USAGE = text_encode(b"usage: id [-u] [-g] [-G] [-n] [user]\n")
HOSTNAME_USAGE = text_encode(b"usage: hostname [name]\n")
HOSTNAME_INVALID = text_encode(
    b"hostname: invalid name (RFC 1123 label, 1..63 bytes of [A-Za-z0-9-],\n"
    b"           not starting or ending with '-')\n")
# Contract (A2-3554/gh#43): usage diagnostics end with the house trailing CR
# (text_encode maps "\n" to high-bit CR).  uname.s USAGE now carries its own
# dfb $8D,0 terminator before UTCFMT's leading zero, so the shipped binary
# emits this exact byte string on every usage error.
UNAME_USAGE_CONTRACT = text_encode(b"usage: uname [-snrvma]\n")

ERRNO_TEXT = {
    0x27: "Input/output error",
    0x2B: "Permission denied",
    0x40: "No such file or directory",
    0x43: "Bad file descriptor",
    0x44: "No such file or directory",
    0x45: "No such file or directory",
    0x46: "No such file or directory",
    0x47: "File exists",
    0x48: "No space left on device",
    0x49: "No space left on device",
    0x4A: "Invalid argument",
    0x4B: "Invalid argument",
    0x4E: "Permission denied",
    0x50: "Device or resource busy",
    0x52: "Invalid argument",
    0xE0: "Cannot allocate memory",
    0xE1: "Invalid argument",
    0xE2: "Function not implemented",
    0xE4: "Resource temporarily unavailable",
    0xE5: "Broken pipe",
    0xE8: "Interrupted system call",
}


def os_error_text(code: int) -> str:
    return ERRNO_TEXT.get(code, "Unknown error %03d" % (code & 0xFF))


# ---------------------------------------------------------------------------
# SYS_CRED model (sdk/maux/common/posixextra.c cred_get)
# ---------------------------------------------------------------------------
class CredSim:
    def __init__(self, uid: int = 0, gid: int = 0,
                 fail_ops: Sequence[int] = (),
                 fail_calls: Sequence[Tuple[int, int]] = ()):
        self.uid = uid & 0xFFFF
        self.gid = gid & 0xFFFF
        self.fail_ops = set(fail_ops)
        self.fail_calls = set(fail_calls)
        self.calls: Dict[int, int] = {}
        self.events: List[str] = []

    def call(self, op: int) -> Optional[int]:
        n = self.calls.get(op, 0) + 1
        self.calls[op] = n
        if op in self.fail_ops or (op, n) in self.fail_calls:
            self.events.append("cred op=%d a=0 b=0 result=0xE2" % op)
            return None
        if op == 0:
            val = self.uid & 0xFF
        elif op == 1:
            val = (self.uid >> 8) & 0xFF
        elif op == 2:
            val = self.gid & 0xFF
        else:
            raise AssertionError("unsupported cred op %d" % op)
        self.events.append("cred op=%d a=0 b=0 result=ok val=%d" % (op, val))
        return val

    def get_cred(self, *, need_uid: bool = True,
                 need_gid: bool = True) -> Optional[Tuple[int, int]]:
        """Model maux_getcred(): stop at first failed op, write nothing."""
        uid = gid = 0
        if need_uid:
            lo = self.call(0)
            if lo is None:
                return None
            hi = self.call(1)
            if hi is None:
                return None
            uid = lo | (hi << 8)
        if need_gid:
            g = self.call(2)
            if g is None:
                return None
            gid = g
        return uid, gid


# ---------------------------------------------------------------------------
# /etc/passwd and /etc/group models (sdk/maux/common/pwd_parse.c)
# ---------------------------------------------------------------------------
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
        # A2-3555/gh#44: pwd_parse.c strips the CR of a CRLF terminator and
        # trailing spaces/tabs at end of record; CR-only/$8D stays one record.
        line = data[pos:eol].rstrip(b" \t\r")
        pos = eol + 1
        if not line or line[0] in (0x23, 0x0A, 0x0D):
            continue
        yield line


def pwd_entries(passwd: Optional[bytes]) -> List[Tuple[bytes, int, int]]:
    if passwd is None:
        return []
    out: List[Tuple[bytes, int, int]] = []
    for line in pp_next_lines(passwd, 2047):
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


def pwd_find_uid(passwd: Optional[bytes], uid: int) -> Optional[Tuple[bytes, int, int]]:
    for raw_name, u, g in pwd_entries(passwd):
        if u == uid:
            return (raw_name[:23], u, g)
    return None


def pwd_find_name(passwd: Optional[bytes], name: bytes) -> Optional[Tuple[bytes, int, int]]:
    for raw_name, u, g in pwd_entries(passwd):
        if raw_name == name:
            return (raw_name[:23], u, g)
    return None


def grp_split_members(raw: bytes) -> List[bytes]:
    raw = raw[:127]
    members: List[bytes] = []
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
    out: List[Tuple[bytes, int, List[bytes]]] = []
    for line in pp_next_lines(group, 1023):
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
    if len(lst) >= 16 or gid in lst:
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


# ---------------------------------------------------------------------------
# whoami / id / hostname / uname models
# ---------------------------------------------------------------------------
def whoami_model(args: Sequence, uid: int = 0, gid: int = 0,
                 passwd: Optional[bytes] = CARD_PASSWD,
                 fail_ops: Sequence[int] = (),
                 fail_calls: Sequence[Tuple[int, int]] = ()
                 ) -> Tuple[int, bytes, bytes, List[str]]:
    eff = [arg_text(a) for a in args]
    i = 0
    while i < len(eff):
        a = eff[i]
        if a == b"--":
            i += 1
            break
        if a.startswith(b"-") and len(a) > 1:
            return 2, b"", WHOAMI_USAGE, []
        break
    if i < len(eff):
        return 2, b"", WHOAMI_USAGE, []
    cs = CredSim(uid, gid, fail_ops, fail_calls)
    cred = cs.get_cred(need_uid=True, need_gid=False)
    if cred is None:
        return 1, b"", text_encode(b"whoami: cannot read credentials\n"), cs.events
    euid = cred[0]
    pw = pwd_find_uid(passwd, euid) if passwd is not None else None
    if pw is not None:
        return 0, text_encode(pw[0] + b"\n"), b"", cs.events
    return 0, text_encode(str(euid).encode() + b"\n"), b"", cs.events


def cli_help_scan(args: Sequence) -> bool:
    eff = [arg_text(a) for a in args]
    for a in eff:
        if not a.startswith(b"-"):
            break
        if a == b"--":
            break
        if a == b"--help" or a == b"-h":
            return True
    return False


def id_parse(args: Sequence) -> Optional[Dict[str, object]]:
    eff = [arg_text(a) for a in args]
    o: Dict[str, object] = {"u": False, "g": False, "G": False,
                            "n": False, "user": None}
    i = 0
    ops = 0
    while i < len(eff):
        a = eff[i]
        if a.startswith(b"-") and len(a) > 1 and a[1:2] != b"-":
            for ch in a[1:]:
                if ch == ord("u"):
                    o["u"] = True
                elif ch == ord("g"):
                    o["g"] = True
                elif ch == ord("G"):
                    o["G"] = True
                elif ch == ord("n"):
                    o["n"] = True
                else:
                    return None
            i += 1
        elif a == b"--":
            i += 1
            break
        elif a.startswith(b"-") and len(a) > 1:
            return None
        else:
            break
    while i < len(eff):
        if ops == 0:
            o["user"] = eff[i]
        ops += 1
        i += 1
    if ops > 1:
        return None
    return o


def id_print_name(value: int, is_group: bool,
                  passwd: Optional[bytes], group: Optional[bytes]) -> bytes:
    if is_group:
        name = grp_find_gid(group, value)
        if name is not None:
            return name
    else:
        pw = pwd_find_uid(passwd, value)
        if pw is not None:
            return pw[0]
    return str(value).encode()


def id_model(args: Sequence, uid: int = 0, gid: int = 0,
             passwd: Optional[bytes] = CARD_PASSWD,
             group: Optional[bytes] = CARD_GROUP,
             fail_ops: Sequence[int] = (),
             fail_calls: Sequence[Tuple[int, int]] = ()
             ) -> Tuple[int, bytes, bytes, List[str]]:
    if cli_help_scan(args):
        return 0, b"", ID_USAGE, []
    opts = id_parse(args)
    if opts is None:
        return 2, b"", ID_USAGE, []
    user = opts["user"]
    cs = CredSim(uid, gid, fail_ops, fail_calls)
    events: List[str] = []
    if user is not None:
        pw = pwd_find_name(passwd, user)
        if pw is None:
            msg = b"id: " + user + b": no such user\n"
            return 1, b"", text_encode(msg), []
        t_uid = t_euid = pw[1]
        t_gid = t_egid = pw[2]
        t_name = pw[0]
        have_name = True
    else:
        cred = cs.get_cred(need_uid=True, need_gid=True)
        events = cs.events
        if cred is None:
            return 1, b"", text_encode(b"id: cannot read credentials\n"), events
        t_uid = t_euid = cred[0]
        t_gid = t_egid = cred[1]
        pw = pwd_find_uid(passwd, t_uid)
        if pw is not None:
            t_name = pw[0]
            have_name = True
        else:
            t_name = b""
            have_name = False
    groups = id_collect_groups(t_egid, t_name if have_name else None, group)
    if opts["u"] or opts["g"] or opts["G"]:
        pieces: List[bytes] = []
        if opts["u"]:
            pieces.append(t_name if opts["n"] and have_name
                          else str(t_euid).encode())
        if opts["g"]:
            if opts["n"]:
                pieces.append(id_print_name(t_egid, True, passwd, group))
            else:
                pieces.append(str(t_egid).encode())
        if opts["G"]:
            if opts["n"]:
                pieces.append(b" ".join(
                    id_print_name(g, True, passwd, group) for g in groups))
            else:
                pieces.append(b" ".join(str(g).encode() for g in groups))
        return 0, text_encode(b" ".join(pieces) + b"\n"), b"", events
    if opts["n"]:
        text = t_name if have_name else str(t_euid).encode()
        return 0, text_encode(text + b"\n"), b"", events
    parts = [b"uid=" + str(t_uid).encode() + b"(" +
             id_print_name(t_uid, False, passwd, group) + b")"]
    if t_euid != t_uid:
        parts.append(b"euid=" + str(t_euid).encode() + b"(" +
                     id_print_name(t_euid, False, passwd, group) + b")")
    parts.append(b"gid=" + str(t_gid).encode() + b"(" +
                 id_print_name(t_gid, True, passwd, group) + b")")
    if t_egid != t_gid:
        parts.append(b"egid=" + str(t_egid).encode() + b"(" +
                     id_print_name(t_egid, True, passwd, group) + b")")
    gtxt = b",".join(str(g).encode() + b"(" +
                     id_print_name(g, True, passwd, group) + b")"
                     for g in groups)
    parts.append(b"groups=" + gtxt)
    return 0, text_encode(b" ".join(parts) + b"\n"), b"", events


def hn_valid(s: bytes) -> bool:
    if not s or s[0] == ord("-"):
        return False
    n = 0
    for c in s:
        if not ((ord("a") <= c <= ord("z")) or
                (ord("A") <= c <= ord("Z")) or
                (ord("0") <= c <= ord("9")) or c == ord("-")):
            return False
        n += 1
        if n > 63:
            return False
    return s[-1] != ord("-")


def hn_trim(raw: bytes) -> bytes:
    raw = raw[:256]
    ws = b" \t\n\r"
    i = 0
    out = bytearray()
    while i < len(raw) and raw[i] in ws:
        i += 1
    while i < len(raw) and len(out) + 1 < 64:
        c = raw[i]
        if c in ws:
            break
        out.append(c)
        i += 1
    return bytes(out)


def hostname_model(args: Sequence, body: Optional[bytes] = None,
                   present: bool = True) -> Tuple[int, bytes, bytes]:
    eff = [arg_text(a) for a in args]
    if cli_help_scan(eff):
        return 0, b"", HOSTNAME_USAGE
    if len(eff) > 1:
        return 2, b"", HOSTNAME_USAGE
    if len(eff) == 1:
        if not hn_valid(eff[0]):
            return 1, b"", HOSTNAME_INVALID
        return 0, b"", b""
    if not present or body is None:
        tok = b""
    else:
        tok = hn_trim(body)
    if tok:
        disp = tok.split(b"\x00", 1)[0]
        return 0, text_encode(disp + b"\n"), b""
    return 0, text_encode(b"apple2e\n"), b""


def hostname_write_model(args: Sequence, seed: Optional[bytes],
                         create_error: Optional[int] = None,
                         open_error: Optional[int] = None,
                         write_error: Optional[int] = None
                         ) -> Tuple[int, bytes, bytes, Optional[bytes]]:
    """Model a valid hostname <name> write, incl. failure file outcomes."""
    eff = [arg_text(a) for a in args]
    assert len(eff) == 1 and hn_valid(eff[0])
    if create_error is not None:
        msg = (b"hostname: cannot write /etc/hostname: " +
               os_error_text(create_error).encode() + b"\n")
        return 1, b"", text_encode(msg), seed if seed is not None else b""
    if open_error is not None:
        msg = (b"hostname: cannot write /etc/hostname: " +
               os_error_text(open_error).encode() + b"\n")
        return 1, b"", text_encode(msg), seed if seed is not None else b""
    if write_error is not None:
        msg = (b"hostname: write /etc/hostname failed: " +
               os_error_text(write_error).encode() + b"\n")
        return 1, b"", text_encode(msg), b""
    return 0, b"", b"", eff[0] + b"\n"


def uname_parse(args: Sequence) -> Optional[set]:
    eff = [guest_arg_bytes(a) for a in args]
    flags = set()
    i = 0
    pos = 0
    n = len(eff)
    while True:
        if pos == 0:
            if i >= n:
                break
            w = eff[i]
            if not w.startswith(b"-"):
                break
            if w == b"-":
                break
            if w.startswith(b"--") and w == b"--":
                i += 1
                break
            pos = 1
        w = eff[i]
        if pos >= len(w):
            i += 1
            pos = 0
            continue
        ch = w[pos] & DELHI
        pos += 1
        if ch not in b"snrvma":
            return None
        letter = chr(ch)
        if letter == "a":
            flags.update("snrvm")
        else:
            flags.add(letter)
    if i != n:
        return None
    if not flags:
        flags.add("s")
    return flags


def uname_node(hostname: Optional[bytes]) -> bytes:
    if hostname is None:
        return hb("apple2e")
    raw = hostname[:127]
    ws = {0x20, 0x09, 0x0A, 0x0D, 0x8A, 0x8D}
    i = 0
    while i < len(raw) and raw[i] in ws:
        i += 1
    j = i
    while j < len(raw) and raw[j] not in ws:
        j += 1
    tok = raw[i:j]
    if 1 <= len(tok) <= 63:
        # BUILDNODE copies the token (len checked before any NUL stop) and
        # terminates it; PUTS/STRLEN therefore prints only up to a NUL.
        return tok.split(b"\x00", 1)[0]
    return hb("apple2e")


UTC_RE = re.compile(
    rb"(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})Z")


def uname_version(release: Optional[bytes]) -> bytes:
    if release is None:
        return hb("1.0")
    data = release[:127]
    end = len(data)
    while end > 0 and data[end - 1] in (0x8A, 0x8D, 0x0A, 0x0D):
        end -= 1
    data = data[:end]
    if len(data) != 61:
        return hb("1.0")
    if data[40] != 0x20:
        return hb("1.0")
    if any(c not in b"0123456789abcdef" for c in data[:40]):
        return hb("1.0")
    stamp = data[41:]
    m = UTC_RE.fullmatch(stamp)
    if not m:
        return hb("1.0")
    _y, mo, d, h, mi, sec = (int(x) for x in m.groups())
    if not (1 <= mo <= 12 and 1 <= d <= 31 and 0 <= h <= 23 and
            0 <= mi <= 59 and 0 <= sec <= 59):
        return hb("1.0")
    return hb(b"1.0+g" + data[:8] + b"+" + data[52:54] + data[55:57])


def uname_model(args: Sequence, hostname: Optional[bytes] = None,
                release: Optional[bytes] = None
                ) -> Tuple[int, bytes, bytes, List[str]]:
    flags = uname_parse(args)
    if flags is None:
        return 2, b"", UNAME_USAGE_CONTRACT, []
    fields: List[bytes] = []
    if "s" in flags:
        fields.append(hb("Wozix"))
    if "n" in flags:
        fields.append(uname_node(hostname))
    if "r" in flags:
        fields.append(hb("1.0"))
    if "v" in flags:
        fields.append(uname_version(release))
    if "m" in flags:
        fields.append(hb("65c02"))
    return 0, b"\xa0".join(fields) + bytes([CR]), b"", []



# ---------------------------------------------------------------------------
# HOST runner and setup helpers
# ---------------------------------------------------------------------------
class Failure(AssertionError):
    pass


class SetupError(RuntimeError):
    pass


@dataclass
class Result:
    rc: int
    out: bytes
    err: bytes
    events: List[str]
    exit_line: str
    harness_stderr: str
    wfiles: Dict[str, bytes] = field(default_factory=dict)


def eq(what: str, got, want) -> None:
    if got == want:
        return
    if isinstance(got, bytes) and isinstance(want, bytes):
        raise Failure("%s mismatch\n  got  %r\n       %s\n  want %r\n       %s" %
                      (what, got, got.hex(), want, want.hex()))
    raise Failure("%s mismatch\n  got  %r\n  want %r" % (what, got, want))


def run_cmd(cmd, cwd=None, env=None, timeout=300, input_bytes=None):
    try:
        return subprocess.run(cmd, cwd=None if cwd is None else str(cwd),
                              env=env, input=input_bytes,
                              capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as e:
        raise SetupError("command timed out: %s (%s)" %
                         (" ".join(str(x) for x in cmd), e))


class Guest:
    def __init__(self, bins: Dict[str, Path], sim: Path, work: Path):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.counter = 0
        self.current_case = ""

    def run(self, tool: str, args: Sequence = (), *,
            files: Optional[Dict[str, bytes]] = None,
            wfiles: Optional[Dict[str, Optional[bytes]]] = None,
            dirs: Sequence[str] = (),
            stdin: bytes = b"",
            opts: Sequence[str] = (),
            log_io: bool = False,
            max_cycles: int = DEFAULT_CYCLES) -> Result:
        if tool not in self.bins:
            raise Failure("unknown tool %r" % tool)
        self.counter += 1
        self.runs += 1
        d = self.work / ("r%04d" % self.counter)
        d.mkdir()
        inp = d / "stdin"
        outp = d / "out"
        errp = d / "err"
        logp = d / "log"
        inp.write_bytes(stdin)
        cmd: List[object] = [
            str(self.sim), str(self.bins[tool]), str(inp), str(outp),
            str(errp), str(max_cycles), "--log", str(logp),
        ]
        for a in (tool, *args):
            cmd += ["--arg", guest_arg_bytes(a)]
        for name, data in (files or {}).items():
            p = d / ("r_" + name.replace("/", "_"))
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        wpaths: Dict[str, Path] = {}
        for name, seed in (wfiles or {}).items():
            p = d / ("w_" + name.replace("/", "_"))
            if seed is not None:
                p.write_bytes(seed)
            cmd += ["--wfile", "%s=%s" % (name, p)]
            wpaths[name] = p
        for name in dirs:
            cmd += ["--dir", name]
        cmd += [str(x) for x in opts]
        if log_io:
            cmd += ["--log-io"]
        try:
            r = subprocess.run(cmd, capture_output=True, timeout=120)
        except subprocess.TimeoutExpired:
            raise Failure("harness timed out for %s %r" % (tool, args))
        hstderr = r.stderr.decode("utf-8", "replace")
        if r.returncode in (124, 125):
            raise Failure("harness status %d for %s %r\n%s" %
                          (r.returncode, tool, args, hstderr[-2000:]))
        if "unimplemented syscall" in hstderr:
            raise Failure("unimplemented syscall for %s %r:\n%s" %
                          (tool, args, hstderr[-2000:]))
        out = outp.read_bytes()
        err = errp.read_bytes()
        logtxt = logp.read_text(errors="replace") if logp.is_file() else ""
        lines = logtxt.splitlines()
        if not lines or not lines[-1].startswith("exit status="):
            raise Failure("missing exit status line for %s %r: %r" %
                          (tool, args, lines[-3:]))
        exit_line = lines[-1]
        events = lines[:-1]
        m = re.match(r"exit status=(-?\d+) ", exit_line)
        if not m or int(m.group(1)) != r.returncode:
            raise Failure("exit line %r disagrees with process rc %d" %
                          (exit_line, r.returncode))
        wout: Dict[str, bytes] = {}
        for name, p in wpaths.items():
            wout[name] = p.read_bytes() if p.is_file() else b""
        return Result(r.returncode, out, err, events, exit_line, hstderr,
                      wout)


def verify(g: Guest, tool: str, args: Sequence, want: Sequence, *,
           files: Optional[Dict[str, bytes]] = None,
           wfiles: Optional[Dict[str, Optional[bytes]]] = None,
           dirs: Sequence[str] = (),
           stdin: bytes = b"",
           opts: Sequence[str] = (),
           events: Optional[Sequence[str]] = None,
           want_wfiles: Optional[Dict[str, bytes]] = None,
           log_io: bool = False,
           max_cycles: int = DEFAULT_CYCLES) -> Result:
    res = g.run(tool, args, files=files, wfiles=wfiles, dirs=dirs,
                stdin=stdin, opts=opts, log_io=log_io,
                max_cycles=max_cycles)
    try:
        eq("rc", res.rc, want[0])
        eq("stdout", res.out, want[1])
        eq("stderr", res.err, want[2])
        expected_events = events
        if expected_events is None and len(want) > 3:
            expected_events = want[3]
        if expected_events is not None:
            eq("events", res.events, list(expected_events))
        if want_wfiles is not None:
            eq("wfiles", res.wfiles, want_wfiles)
    except Failure as e:
        raise Failure("%s %r (files=%r opts=%r): %s" %
                      (tool, list(args), sorted((files or {}).keys()),
                       list(opts), e))
    return res


def verify_model(g: Guest, tool: str, args: Sequence,
                 model: Sequence, **kw) -> Result:
    return verify(g, tool, args, model, **kw)


def find_card(arg: Optional[str]) -> Optional[Path]:
    if arg:
        p = Path(arg)
        if not p.is_file() or p.stat().st_size == 0:
            raise SetupError("--card is not a non-empty file: %s" % p)
        return p.resolve()
    envval = os.environ.get("A2_3131_HDV")
    if envval:
        p = Path(envval)
        if not p.is_file() or p.stat().st_size == 0:
            raise SetupError("A2_3131_HDV is not a non-empty file: %s" % p)
        return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix() -> Path:
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    go = shutil.which("go") or os.path.expanduser("~/.local/bin/go")
    if not os.path.exists(go):
        raise SetupError("go toolchain not found; cannot build a2minix")
    env = os.environ.copy()
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    r = run_cmd([go, "build", "-o", str(exe), "./cmd/a2minix"], cwd=ROOT,
                env=env, timeout=600)
    if r.returncode != 0 or not os.access(str(exe), os.X_OK):
        raise SetupError("build a2minix failed: %s" %
                         ((r.stderr + r.stdout)[-1000:]
                          .decode("utf-8", "replace")))
    return exe


def compile_harness(work: Path) -> Path:
    src = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3131.c"
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (src, vr / "vrEmu6502.c", vr / "vrEmu6502.h"):
        if not p.is_file():
            raise SetupError("missing harness source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc is required to build the cmdsim harness")
    out = work / "cmdsim_a2_3131"
    r = run_cmd([gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra",
                 "-Werror", "-Wno-error=maybe-uninitialized",
                 "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(out),
                 str(src), str(vr / "vrEmu6502.c")], timeout=180)
    if r.returncode != 0:
        raise SetupError("harness compile failed:\n%s" %
                         ((r.stderr + r.stdout)[-3000:]
                          .decode("utf-8", "replace")))
    return out


def extract_bins(card: Path, work: Path) -> Dict[str, Path]:
    a2minix = ensure_a2minix()
    bindir = work / "shipped-bin"
    bindir.mkdir()
    bins: Dict[str, Path] = {}
    for tool in TOOLS:
        target = bindir / tool
        r = run_cmd([str(a2minix), "cat", str(card), "/bin/" + tool],
                    timeout=120)
        if r.returncode != 0 or not r.stdout:
            raise SetupError("a2minix cat /bin/%s failed (rc=%d): %s" %
                             (tool, r.returncode,
                              r.stderr.decode("utf-8", "replace")[-1000:]))
        target.write_bytes(r.stdout)
        bins[tool] = target
    return bins


def verify_binaries(bins: Dict[str, Path], card_note: str) -> None:
    print("shipped binary provenance: %s" % card_note)
    for tool in TOOLS:
        p = bins[tool]
        data = p.read_bytes()
        got_sha = hashlib.sha256(data).hexdigest()
        print("prov /bin/%-8s %5d bytes sha256 %s" %
              (tool, len(data), got_sha))
        bp = BUILD_PATHS[tool]
        if bp.is_file():
            bdata = bp.read_bytes()
            bsha = hashlib.sha256(bdata).hexdigest()
            if data != bdata:
                raise SetupError(
                    "extracted/selected /bin/%s (%d bytes sha256 %s) differs "
                    "from same-checkout build output %s (%d bytes sha256 %s)" %
                    (tool, len(data), got_sha, bp.relative_to(ROOT),
                     len(bdata), bsha))
            print("ok   same-checkout build %-31s matches /bin/%s (%d bytes)" %
                  (str(bp.relative_to(ROOT)), tool, len(data)))



# ---------------------------------------------------------------------------
# case registry and option helpers
# ---------------------------------------------------------------------------
CASES = []
_SAME = object()


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


def cred_opts(uid: int = 0, gid: int = 0, fail_ops: Sequence[int] = (),
              fail_calls: Sequence[Tuple[int, int]] = ()) -> List[str]:
    opts = ["--cred", "%d:%d" % (uid, gid)]
    for op in fail_ops:
        opts += ["--cred-fail-op", str(op)]
    for op, n in fail_calls:
        opts += ["--cred-fail-call", "%d:%d" % (op, n)]
    return opts


class Xpass(Failure):
    pass


XFAIL_CASES = []


def xfail(name: str, tool: str, issue: str, detail: str):
    """Register a named known-defect case; tracking issue is gh#N."""
    def deco(fn):
        XFAIL_CASES.append((name, tool, issue, detail, fn))
        return fn
    return deco


def defect_probe(probe: str, actual, known, contract_ok) -> None:
    """Pin current known-defect output; flag fixed/changed behavior XPASS."""
    if actual == known:
        return
    if contract_ok(actual):
        raise Xpass("%s: known defect no longer reproduces (actual=%r, "
                    "pinned defect=%r); remove/update the XFAIL pin" %
                    (probe, actual, known))
    raise Failure("%s: unexpected output for known-defect probe\n"
                  "  got    %r\n  pinned %r" % (probe, actual, known))


def check_whoami(g: Guest, args: Sequence, *, uid: int = 0, gid: int = 0,
                 passwd: Optional[bytes] = CARD_PASSWD,
                 fail_ops: Sequence[int] = (),
                 fail_calls: Sequence[Tuple[int, int]] = (),
                 extra_opts: Sequence[str] = (),
                 dirs: Sequence[str] = (),
                 literal: Optional[bytes] = None,
                 model_passwd=_SAME) -> Result:
    opts = cred_opts(uid, gid, fail_ops, fail_calls) + list(extra_opts)
    files = {"PASSWD": passwd} if passwd is not None else {}
    mp = passwd if model_passwd is _SAME else model_passwd
    want = whoami_model(args, uid, gid, mp, fail_ops, fail_calls)
    if literal is not None:
        eq("literal %r" % (list(args),), want[1], literal)
    return verify(g, "whoami", args, want, files=files, dirs=dirs,
                  opts=opts)


def check_id(g: Guest, args: Sequence, *, uid: int = 0, gid: int = 0,
             passwd: Optional[bytes] = CARD_PASSWD,
             group: Optional[bytes] = CARD_GROUP,
             fail_ops: Sequence[int] = (),
             fail_calls: Sequence[Tuple[int, int]] = (),
             extra_opts: Sequence[str] = (),
             dirs: Sequence[str] = (),
             literal: Optional[bytes] = None,
             literal_err: Optional[bytes] = None,
             model_passwd=_SAME,
             model_group=_SAME) -> Result:
    opts = cred_opts(uid, gid, fail_ops, fail_calls) + list(extra_opts)
    files = {}
    if passwd is not None:
        files["PASSWD"] = passwd
    if group is not None:
        files["GROUP"] = group
    mp = passwd if model_passwd is _SAME else model_passwd
    mg = group if model_group is _SAME else model_group
    want = id_model(args, uid, gid, mp, mg, fail_ops, fail_calls)
    if literal is not None:
        eq("literal stdout %r" % (list(args),), want[1], literal)
    if literal_err is not None:
        eq("literal stderr %r" % (list(args),), want[2], literal_err)
    return verify(g, "id", args, want, files=files, dirs=dirs, opts=opts)


def check_hostname_read(g: Guest, data: Optional[bytes], *,
                        present: bool = True,
                        dirs: Sequence[str] = (),
                        opts: Sequence[str] = (),
                        literal: Optional[bytes] = None,
                        model_body=_SAME) -> Result:
    if model_body is _SAME:
        model_body = data if present else None
    want = hostname_model([], body=model_body, present=present)
    if literal is not None:
        eq("literal hostname read", want[1], literal)
    files = {"HOSTNAME": data} if present and data is not None else {}
    return verify(g, "hostname", [], want, files=files, dirs=dirs,
                  opts=opts)


def check_uname(g: Guest, args: Sequence, *, hostname: Optional[bytes] = CARD_HOSTNAME,
                release: Optional[bytes] = CARD_RELEASE,
                files: Optional[Dict[str, bytes]] = None,
                dirs: Sequence[str] = (),
                opts: Sequence[str] = (),
                literal: Optional[bytes] = None,
                model_hostname=_SAME,
                model_release=_SAME) -> Result:
    if files is None:
        files = {}
        if hostname is not None:
            files["HOSTNAME"] = hostname
        if release is not None:
            files["WOZIX-RELEASE"] = release
    mh = hostname if model_hostname is _SAME else model_hostname
    mr = release if model_release is _SAME else model_release
    want = uname_model(args, hostname=mh, release=mr)
    if literal is not None:
        eq("literal uname stdout %r" % (list(args),), want[1], literal)
    return verify(g, "uname", args, want, files=files, dirs=dirs,
                  opts=opts)


CARD_UNAME_A = (hb("Wozix") + b"\xa0" + b"a2e0" + b"\xa0" + hb("1.0") +
                b"\xa0" + hb("1.0+g7aa9836e+1903") + b"\xa0" +
                hb("65c02") + b"\x8d")
CARD_ID_ROOT = hi("uid=0(root) gid=0(root) groups=0(root)")
CARD_ID_APPLE = hi("uid=1000(apple) gid=100(users) groups=100(users),10(wheel)")
CARD_ID_BIN = hi("uid=1(bin) gid=1(bin) groups=1(bin)")


# ---------------------------------------------------------------------------
# whoami cases
# ---------------------------------------------------------------------------
@case("whoami_usage_and_option_errors", "whoami")
def whoami_usage_and_option_errors(g: Guest) -> None:
    eq("WHOAMI_USAGE literal", WHOAMI_USAGE,
       text_encode(b"usage: whoami\n"))
    bad = [
        ["-h"], ["--help"], ["--version"], ["-u"], ["-x"], ["-nu"],
        ["-"], ["root"], ["foo"], [""], ["--", "root"], ["--", "--"],
        ["-h", "root"], ["root", "extra"], ["--", "-h"], ["--help", "x"],
        ["x", "--"], ["-", "x"], ["--", ""], ["--", "-"],
    ]
    for args in bad:
        want = whoami_model(args, 0, 0, CARD_PASSWD)
        eq("model usage rc %r" % (args,), want[0], 2)
        eq("model usage stdout %r" % (args,), want[1], b"")
        eq("model usage stderr %r" % (args,), want[2], WHOAMI_USAGE)
        eq("model usage events %r" % (args,), want[3], [])
        res = check_whoami(g, args, literal=b"")
        eq("usage rc %r" % (args,), res.rc, 2)
        eq("usage stdout %r" % (args,), res.out, b"")
        eq("usage stderr %r" % (args,), res.err, WHOAMI_USAGE)
        eq("usage events %r" % (args,), res.events, [])
    for args in ([], ["--"]):
        check_whoami(g, args, literal=hi("root"))


@case("whoami_lookup_card_and_fallbacks", "whoami")
def whoami_lookup_card_and_fallbacks(g: Guest) -> None:
    check_whoami(g, [], uid=0, gid=0, literal=hi("root"))
    check_whoami(g, [], uid=1, gid=1, literal=hi("bin"))
    check_whoami(g, [], uid=1000, gid=100, literal=hi("apple"))
    for uid in (42, 255, 256, 768, 65534, 65535):
        check_whoami(g, [], uid=uid, literal=hi(str(uid)))
    # effective uid ignores gid; one uid pair serves both lookup and numeric fallback
    want = whoami_model([], 1000, 100, CARD_PASSWD)
    eq("whoami event sequence", want[3], [
        "cred op=0 a=0 b=0 result=ok val=232",
        "cred op=1 a=0 b=0 result=ok val=3",
    ])
    want_missing = whoami_model([], 1000, 100, None)
    eq("whoami numeric events", want_missing[3], [
        "cred op=0 a=0 b=0 result=ok val=232",
        "cred op=1 a=0 b=0 result=ok val=3",
    ])
    # missing, empty, directory, open error, read error all -> numeric fallback
    check_whoami(g, [], uid=1000, passwd=None, literal=hi("1000"))
    check_whoami(g, [], uid=1000, passwd=b"", literal=hi("1000"))
    check_whoami(g, [], uid=1000, passwd=None, dirs=["PASSWD"],
                 literal=hi("1000"))
    check_whoami(g, [], uid=1000, passwd=CARD_PASSWD,
                 extra_opts=["--open-error", "PASSWD:0x2B"],
                 literal=hi("1000"), model_passwd=None)
    check_whoami(g, [], uid=1000, passwd=CARD_PASSWD,
                 extra_opts=["--read-error", "PASSWD:0xE5"],
                 literal=hi("1000"), model_passwd=None)
    check_whoami(g, [], uid=0, passwd=None, literal=hi("0"))


@case("whoami_passwd_parser_edges", "whoami")
def whoami_passwd_parser_edges(g: Guest) -> None:
    crlf = CARD_PASSWD.replace(b"\n", b"\r\n")
    check_whoami(g, [], uid=0, passwd=crlf, literal=hi("root"))
    check_whoami(g, [], uid=1000, passwd=crlf, literal=hi("apple"))
    check_whoami(g, [], uid=1, passwd=crlf, literal=hi("bin"))
    cr = PASSWD_NOHDR.replace(b"\n", b"\r")
    check_whoami(g, [], uid=0, passwd=cr, literal=hi("root"))
    check_whoami(g, [], uid=1000, passwd=cr, literal=hi("1000"))
    a2cr = PASSWD_NOHDR.replace(b"\n", b"\x8d")
    check_whoami(g, [], uid=0, passwd=a2cr, literal=hi("root"))
    check_whoami(g, [], uid=1000, passwd=a2cr, literal=hi("1000"))
    check_whoami(g, [], uid=0, passwd=PASSWD_NOHDR.rstrip(b"\n"),
                 literal=hi("root"))
    check_whoami(g, [], uid=1000, passwd=PASSWD_NOHDR.rstrip(b"\n"),
                 literal=hi("apple"))
    mixed = (b"# comment\n\n   \nnot-an-entry\n"
             b"root:bad:x:0:0:/root:/bin/msh\n"
             b"bin:*:1:1\n"
             b"okuser:x:0042:0007:g:/h:/s\n"
             b"later:x:0042:0007:g:/h:/s\n"
             b"maxuid:x:65535:0::/:/bin/sh\n"
             b"toobig:x:65536:0::/:/bin/sh\n"
             b"toomany:x:000042:0::/:/bin/sh\n"
             b"nodigits:x:4x:0::/:/bin/sh\n"
             b"missinggid:x:9\n"
             b"short\n"
             b":x:8:8::/:/bin/sh\n")
    check_whoami(g, [], uid=1, passwd=mixed, literal=hi("bin"))
    check_whoami(g, [], uid=42, passwd=mixed, literal=hi("okuser"))
    check_whoami(g, [], uid=65535, passwd=mixed, literal=hi("maxuid"))
    check_whoami(g, [], uid=0, passwd=mixed, literal=hi("0"))
    # duplicate uid: first valid entry wins
    dup = (b"first:x:1000:100::/:/bin/sh\n"
           b"second:x:1000:100::/:/bin/sh\n")
    check_whoami(g, [], uid=1000, passwd=dup, literal=hi("first"))
    # 23-byte name truncation (field can be longer)
    trunc = (b"n" * 30 + b":x:77:77::/:/bin/sh\n")
    check_whoami(g, [], uid=77, passwd=trunc, literal=hi("n" * 23))
    # slurp cap is 2047 bytes; a line starting at 2030 is still parseable
    hdr2030 = b"#" + b"x" * 2028 + b"\n"
    eq("hdr2030 len", len(hdr2030), 2030)
    check_whoami(g, [], uid=7, passwd=hdr2030 + b"target:x:7:7::/:/bin/sh\n",
                 literal=hi("target"))
    hdr2047 = b"#" + b"x" * 2045 + b"\n"
    eq("hdr2047 len", len(hdr2047), 2047)
    check_whoami(g, [], uid=7, passwd=hdr2047 + b"target:x:7:7::/:/bin/sh\n",
                 literal=hi("7"))
    # CRLF minimal 4-field lines parse cleanly after gh#44 line-end fix
    check_whoami(g, [], uid=5, passwd=b"five:x:5:5\r\n", literal=hi("five"))
    # high-bit name bytes are copied verbatim into passwd name then text-mode
    check_whoami(g, [], uid=9, passwd=b"hi\xe9:x:9:9::/:/bin/sh\n",
                 literal=text_encode(b"hi\xe9\n"))


@case("whoami_cred_failures_stdin_pipe", "whoami")
def whoami_cred_failures_stdin_pipe(g: Guest) -> None:
    # One uid pair only (ops 0/1); op 2 and any second-call failure are
    # unused.  Triggered failure coverage is fail-closed below.
    check_whoami(g, [], uid=1000, fail_ops=[2], literal=hi("apple"))
    check_whoami(g, [], uid=1000, fail_calls=[(1, 2)], literal=hi("apple"))
    want = whoami_model([], 1000, 100, CARD_PASSWD, fail_calls=[(1, 2)])
    eq("single uid pair", len(want[3]), 2)
    # stdin with LF/CR/CRLF is ignored; pipe stdout gives identical bytes
    for stdin in (b"root\n", b"root\r", b"root\r\n", b"\x00\xffjunk"):
        opts = cred_opts(1000, 100) + ["--fdstat", "1:2"]
        res = g.run("whoami", [], files={"PASSWD": CARD_PASSWD},
                    stdin=stdin, opts=opts, log_io=True)
        eq("whoami stdin ignored out", res.out, hi("apple"))
        eq("whoami stdin ignored err", res.err, b"")
        eq("whoami stdin ignored rc", res.rc, 0)
        for ev in res.events:
            if ev.startswith("read fd=0"):
                raise Failure("whoami read stdin: %r" % ev)


# ---------------------------------------------------------------------------
# id cases
# ---------------------------------------------------------------------------
@case("id_usage_help_and_option_errors", "id")
def id_usage_help_and_option_errors(g: Guest) -> None:
    eq("ID_USAGE literal", ID_USAGE,
       text_encode(b"usage: id [-u] [-g] [-G] [-n] [user]\n"))
    helps = [
        ["-h"], ["--help"], ["-h", "apple"], ["--help", "foo"],
        ["-u", "--help"], ["-u", "-h"], ["--help", "--", "x"],
        ["-x", "-h"], ["-u", "-x", "--help"], ["-h", "-u", "-g"],
    ]
    for args in helps:
        want = id_model(args, 0, 0, CARD_PASSWD, CARD_GROUP)
        eq("id help model rc %r" % (args,), want[0], 0)
        eq("id help model out %r" % (args,), want[1], b"")
        eq("id help model err %r" % (args,), want[2], ID_USAGE)
        eq("id help model events %r" % (args,), want[3], [])
        res = check_id(g, args)
        eq("id help rc %r" % (args,), res.rc, 0)
        eq("id help stdout %r" % (args,), res.out, b"")
        eq("id help stderr %r" % (args,), res.err, ID_USAGE)
        eq("id help events %r" % (args,), res.events, [])
    bad = [
        ["-x"], ["-z"], ["-uh"], ["-nuZ"], ["--bogus"], ["--root"],
        ["-u", "-x"], ["apple", "root"], ["foo", "--help"],
        ["root", "--help"], ["-x", "apple"], ["-u", "--", "apple", "root"],
        ["--", "a", "b"], ["-"], ["--", "-u"], ["--", "--"], [""],
        ["unknown"], ["ghost", "extra"], ["-h?"],
    ]
    for args in bad:
        want = id_model(args, 0, 0, CARD_PASSWD, CARD_GROUP)
        if args in (["-"], ["--", "-u"], ["--", "--"], [""], ["unknown"]):
            eq("id bad-user model rc %r" % (args,), want[0], 1)
            eq("id bad-user model out %r" % (args,), want[1], b"")
            eq("id bad-user model events %r" % (args,), want[3], [])
        else:
            eq("id usage model rc %r" % (args,), want[0], 2)
            eq("id usage model err %r" % (args,), want[2], ID_USAGE)
        check_id(g, args)
    # exact unknown-user diagnostics
    check_id(g, ["ghost"], literal_err=text_encode(b"id: ghost: no such user\n"))
    check_id(g, ["-"], literal_err=text_encode(b"id: -: no such user\n"))
    check_id(g, [""], literal_err=text_encode(b"id: : no such user\n"))
    check_id(g, ["--", "-u"],
             literal_err=text_encode(b"id: -u: no such user\n"))
    # '--' ends options; '--' alone is self; '-u --' leaves no user
    check_id(g, ["--"], literal=CARD_ID_ROOT)
    check_id(g, ["-u", "--"], literal=hi("0"))
    check_id(g, ["--", "root"], literal=CARD_ID_ROOT)
    check_id(g, ["--", "apple"], literal=CARD_ID_APPLE)
    check_id(g, ["-u", "--", "apple"], literal=hi("1000"))
    check_id(g, ["--", "root", "--help"])
    res = check_id(g, ["--", "root", "--help"])
    eq("two operands after -- usage", res.rc, 2)
    eq("two operands after -- stderr", res.err, ID_USAGE)
    check_id(g, ["--", "--"],
             literal_err=text_encode(b"id: --: no such user\n"))
    # named user does not consult SYS_CRED at all
    check_id(g, ["apple"], fail_ops=[0, 1, 2], literal=CARD_ID_APPLE)


@case("id_self_named_option_matrix", "id")
def id_self_named_option_matrix(g: Guest) -> None:
    combos = [
        [], ["-u"], ["-g"], ["-G"], ["-n"], ["-un"], ["-gn"], ["-Gn"],
        ["-ug"], ["-uG"], ["-gG"], ["-ugn"], ["-uGn"], ["-gGn"],
        ["-u", "-g"], ["-G", "-u"], ["-n", "-G"], ["-G", "-n"],
        ["-u", "-g", "-G", "-n"], ["-un", "-gn"], ["-n", "-u"],
        ["-n", "-g"], ["-u", "-u"], ["-GG"], ["-nn"], ["-g", "-n", "-g"],
        ["-uGn", "-n"], ["-gG", "-u", "-n"],
    ]
    for args in combos:
        check_id(g, args, uid=1000, gid=100, literal=CARD_ID_APPLE
                 if args == [] else None)
    # literal pins for the rich apple case
    pins = {
        ("-u",): hi("1000"),
        ("-g",): hi("100"),
        ("-G",): hi("100 10"),
        ("-n",): hi("apple"),
        ("-un",): hi("apple"),
        ("-gn",): hi("users"),
        ("-Gn",): hi("users wheel"),
        ("-uGn",): hi("apple users wheel"),
        ("-ugn",): hi("apple users"),
        ("-uG",): hi("1000 100 10"),
        ("-gG",): hi("100 100 10"),
    }
    for args, lit in pins.items():
        check_id(g, list(args), uid=1000, gid=100, literal=lit)
    # root and bin self defaults + a few option forms
    check_id(g, [], uid=0, gid=0, literal=CARD_ID_ROOT)
    for args in (["-u"], ["-g"], ["-G"], ["-n"], ["-un"], ["-Gn"]):
        check_id(g, args, uid=0, gid=0)
    check_id(g, ["-un"], uid=0, gid=0, literal=hi("root"))
    check_id(g, ["-Gn"], uid=0, gid=0, literal=hi("root"))
    check_id(g, [], uid=1, gid=1, literal=CARD_ID_BIN)
    # named users + option combos, no cred calls
    named = [
        (["root"], CARD_ID_ROOT),
        (["apple"], CARD_ID_APPLE),
        (["bin"], CARD_ID_BIN),
        (["--", "apple"], CARD_ID_APPLE),
        (["-u", "apple"], hi("1000")),
        (["-un", "apple"], hi("apple")),
        (["-g", "apple"], hi("100")),
        (["-gn", "apple"], hi("users")),
        (["-G", "apple"], hi("100 10")),
        (["-Gn", "apple"], hi("users wheel")),
        (["-uGn", "apple"], hi("apple users wheel")),
        (["-gG", "apple"], hi("100 100 10")),
        (["-n", "apple"], hi("apple")),
        (["-u", "root"], hi("0")),
        (["-un", "root"], hi("root")),
        (["-Gn", "root"], hi("root")),
        (["-G", "bin"], hi("1")),
        (["-u", "--", "bin"], hi("1")),
        (["-uGn", "bin"], hi("bin bin")),
        (["-n", "bin"], hi("bin")),
        (["-gG", "bin"], hi("1 1")),
    ]
    for args, lit in named:
        res = check_id(g, args, uid=0, gid=0, literal=lit)
        eq("named events %r" % (args,), res.events, [])
    # named 4-field and multi-field formatting with no passwd/group files
    check_id(g, ["-u", "apple"], passwd=CARD_PASSWD, group=None,
             literal=hi("1000"))
    check_id(g, ["-Gn", "apple"], passwd=CARD_PASSWD, group=None,
             literal=hi("100"))
    check_id(g, ["-n", "apple"], passwd=CARD_PASSWD, group=None,
             literal=hi("apple"))



@case("id_passwd_group_parser_edges", "id")
def id_passwd_group_parser_edges(g: Guest) -> None:
    crlf_pw = CARD_PASSWD.replace(b"\n", b"\r\n")
    crlf_grp = CARD_GROUP.replace(b"\n", b"\r\n")
    # gh#44 fixed: CRLF /etc/group and /etc/passwd keep supplementary group
    # membership (LF/CRLF native text line endings).
    check_id(g, ["apple"], passwd=crlf_pw, group=CARD_GROUP,
             literal=CARD_ID_APPLE)
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=crlf_grp,
             literal=CARD_ID_APPLE)
    check_id(g, ["apple"], passwd=crlf_pw, group=crlf_grp,
             literal=CARD_ID_APPLE)
    check_id(g, ["-Gn", "apple"], passwd=CARD_PASSWD, group=crlf_grp,
             literal=hi("users wheel"))
    check_id(g, ["-Gn", "apple"], passwd=crlf_pw, group=crlf_grp,
             literal=hi("users wheel"))
    check_id(g, ["-G", "apple"], passwd=crlf_pw, group=crlf_grp,
             literal=hi("100 10"))
    check_id(g, [], uid=1000, gid=100, passwd=crlf_pw, group=crlf_grp,
             literal=CARD_ID_APPLE)
    # mixed LF/CRLF records and a final unterminated CRLF record
    mixed_grp = (b"root:x:0:\n"
                 b"wheel:x:10:apple\r\n"
                 b"bin:x:1:\r\n"
                 b"users:x:100:apple\r\n")
    check_id(g, ["-Gn", "apple"], passwd=CARD_PASSWD, group=mixed_grp,
             literal=hi("users wheel"))
    unterminated_grp = (b"root:x:0:\r\n"
                        b"wheel:x:10:apple\r\n"
                        b"users:x:100:apple")
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=unterminated_grp,
             literal=CARD_ID_APPLE)
    # trailing spaces/tabs before LF/CRLF/EOF are ignored per record
    ws_grp = (b"root:x:0: \t\n"
              b"wheel:x:10:apple \t\r\n"
              b"users:x:100:apple  \n")
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=ws_grp,
             literal=CARD_ID_APPLE)
    check_id(g, ["-Gn", "apple"], passwd=CARD_PASSWD, group=ws_grp,
             literal=hi("users wheel"))
    ws_pw = (b"root:x:0:0:root:/root:/bin/msh \t\r\n"
             b"apple:x:1000:100:Apple User:/home/apple:/bin/msh  \n")
    check_id(g, ["apple"], passwd=ws_pw, group=CARD_GROUP,
             literal=CARD_ID_APPLE)
    check_id(g, ["apple"], passwd=CARD_PASSWD,
             group=b"wheel:x:10:apple \t",
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100),10(wheel)"))
    # exit codes on CRLF/trailing-whitespace fixtures: unknown rc1, usage rc2
    check_id(g, ["ghost"], passwd=crlf_pw, group=crlf_grp,
             literal_err=text_encode(b"id: ghost: no such user\n"))
    check_id(g, ["-x"], passwd=ws_pw, group=ws_grp)
    cr_pw = PASSWD_NOHDR.replace(b"\n", b"\r")
    a2_pw = PASSWD_NOHDR.replace(b"\n", b"\x8d")
    check_id(g, ["root"], passwd=cr_pw, group=CARD_GROUP,
             literal=CARD_ID_ROOT)
    check_id(g, ["apple"], passwd=cr_pw, group=CARD_GROUP,
             literal_err=text_encode(b"id: apple: no such user\n"))
    check_id(g, ["root"], passwd=a2_pw, group=CARD_GROUP,
             literal=CARD_ID_ROOT)
    check_id(g, ["apple"], passwd=a2_pw, group=CARD_GROUP,
             literal_err=text_encode(b"id: apple: no such user\n"))
    cr_grp = GROUP_NOHDR.replace(b"\n", b"\r")
    a2_grp = GROUP_NOHDR.replace(b"\n", b"\x8d")
    check_id(g, ["root"], passwd=CARD_PASSWD, group=cr_grp,
             literal=CARD_ID_ROOT)
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=cr_grp,
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"))
    check_id(g, ["-Gn", "apple"], passwd=CARD_PASSWD, group=cr_grp,
             literal=hi("100"))
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=a2_grp,
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"))
    check_id(g, ["-gn", "apple"], passwd=CARD_PASSWD, group=a2_grp,
             literal=hi("100"))
    # no final LF on passwd and group lines is still parsed
    check_id(g, ["apple"], passwd=PASSWD_NOHDR.rstrip(b"\n"),
             group=GROUP_NOHDR.rstrip(b"\n"), literal=CARD_ID_APPLE)
    # comments, blank, malformed, duplicate uid/gid, name truncation
    pw = (b"# comment\n\nbadline\n"
          b"okuser:x:42:7:u:/h:/bin/sh\n"
          b"dup:x:42:7:d:/h:/bin/sh\n"
          b"toolongu:x:99999:7::/:/bin/sh\n"
          b"short:x:5\n"
          b":x:9:9::/:/bin/sh\n"
          b"good2:x:43:7:u:/h:/bin/sh\n")
    grp = (b"# comment\n\nbad\n"
           b"noid:x:notnum:\n"
           b"okgrp:x:7:okuser,other\n"
           b"okgrp2:x:7:okuser\n"
           b"empty:x:8:\n"
           b"trunc:x:9:" + b"m" * 30 + b"\n")
    check_id(g, ["okuser"], passwd=pw, group=grp,
             literal=hi("uid=42(okuser) gid=7(okgrp) groups=7(okgrp)"))
    check_id(g, ["dup"], passwd=pw, group=grp,
             literal=hi("uid=42(okuser) gid=7(okgrp) groups=7(okgrp)"))
    check_id(g, ["good2"], passwd=pw, group=grp,
             literal=hi("uid=43(good2) gid=7(okgrp) groups=7(okgrp)"))
    check_id(g, [], uid=42, gid=7, passwd=pw, group=grp,
             literal=hi("uid=42(okuser) gid=7(okgrp) groups=7(okgrp)"))
    check_id(g, ["-Gn", "okuser"], passwd=pw, group=grp,
             literal=hi("okgrp"))
    check_id(g, ["-gG", "okuser"], passwd=pw, group=grp,
             literal=hi("7 7"))
    check_id(g, ["-gGn", "okuser"], passwd=pw, group=grp,
             literal=hi("okgrp okgrp"))
    check_id(g, ["-u", "dup"], passwd=pw, group=grp, literal=hi("42"))
    # long names truncate to 23 bytes in passwd/group display; member
    # comparison uses the truncated target name, so long member misses.
    longname = b"n" * 30
    longgrp = b"g" * 30
    pw2 = (longname + b":x:50:60::/:/bin/sh\n"
           b"short:x:51:61::/:/bin/sh\n")
    grp2 = (longgrp + b":x:60:" + longname + b"\n"
            b"shortgrp:x:61:short\n")
    n23 = b"n" * 23
    g23 = b"g" * 23
    check_id(g, ["-un", longname], passwd=pw2, group=grp2,
             literal=hi(n23))
    check_id(g, ["-Gn", longname], passwd=pw2, group=grp2,
             literal=hi(g23))
    check_id(g, [longname], passwd=pw2, group=grp2,
             literal=hi(b"uid=50(" + n23 + b") gid=60(" + g23 +
                        b") groups=60(" + g23 + b")"))
    check_id(g, ["short"], passwd=pw2, group=grp2,
             literal=hi("uid=51(short) gid=61(shortgrp) groups=61(shortgrp)"))
    # group member array caps at 8 tokens; 9th token is ignored
    pw3 = b"u:x:100:100::/:/bin/sh\n"
    grp3 = (b"g1:x:10:a,b,c,d,e,f,g,h,u\n"
            b"g2:x:20:a,b,c,d,e,f,u,z\n"
            b"g3:x:30:u\n")
    check_id(g, ["u"], passwd=pw3, group=grp3,
             literal=hi("uid=100(u) gid=100(100) groups=100(100),20(g2),30(g3)"))
    check_id(g, ["-Gn", "u"], passwd=pw3, group=grp3,
             literal=hi("100 g2 g3"))
    # passwd slurp cap 2047: a line starting at 2030 has its first 17
    # bytes (name/passwd/uid/gid fields + colon) inside the slurp window.
    hdr2030 = b"#" + b"x" * 2028 + b"\n"
    simple_apple = b"apple:x:1000:100::/:/bin/sh\n"
    eq("simple apple prefix", simple_apple[:17], b"apple:x:1000:100:")
    check_id(g, ["apple"], passwd=hdr2030 + simple_apple,
             literal=CARD_ID_APPLE)
    hdr2047 = b"#" + b"x" * 2045 + b"\n"
    check_id(g, ["apple"], passwd=hdr2047 + simple_apple,
             literal_err=text_encode(b"id: apple: no such user\n"))
    # group slurp cap 1023
    ghdr1000 = b"#" + b"x" * 998 + b"\n"
    eq("ghdr1000 len", len(ghdr1000), 1000)
    check_id(g, ["apple"], passwd=CARD_PASSWD,
             group=ghdr1000 + b"wheel:x:10:apple\n",
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100),10(wheel)"))
    ghdr1023 = b"#" + b"x" * 1021 + b"\n"
    eq("ghdr1023 len", len(ghdr1023), 1023)
    check_id(g, ["apple"], passwd=CARD_PASSWD,
             group=ghdr1023 + b"wheel:x:10:apple\n",
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"))
    # passwd/group missing, directory, open/read errors
    check_id(g, [], uid=1000, gid=100, passwd=None,
             literal=hi("uid=1000(1000) gid=100(users) groups=100(users)"))
    check_id(g, ["apple"], passwd=None,
             literal_err=text_encode(b"id: apple: no such user\n"))
    check_id(g, ["apple"], passwd=None, dirs=["PASSWD"],
             literal_err=text_encode(b"id: apple: no such user\n"))
    check_id(g, ["apple"], extra_opts=["--open-error", "PASSWD:0x2B"],
             literal_err=text_encode(b"id: apple: no such user\n"),
             model_passwd=None)
    check_id(g, ["apple"], extra_opts=["--read-error", "PASSWD:0xE5"],
             literal_err=text_encode(b"id: apple: no such user\n"),
             model_passwd=None)
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=None,
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"))
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=None,
             dirs=["GROUP"],
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"))
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=CARD_GROUP,
             extra_opts=["--open-error", "GROUP:0x2B"],
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"),
             model_group=None)
    check_id(g, ["apple"], passwd=CARD_PASSWD, group=CARD_GROUP,
             extra_opts=["--read-error", "GROUP:0xE5"],
             literal=hi("uid=1000(apple) gid=100(100) groups=100(100)"),
             model_group=None)
    # 16-group cap with dedup (primary + first 15 unique file gids)
    pw4 = b"u:x:1000:100::/:/bin/sh\n"
    grp4 = (b"g100:x:100:u\n" +
            b"".join(b"g%d:x:%d:u\n" % (10 + i, 10 + i)
                     for i in range(20)))
    want_gids = "100 " + " ".join(str(10 + i) for i in range(15))
    check_id(g, ["-G", "u"], passwd=pw4, group=grp4,
             literal=hi(want_gids))
    check_id(g, ["u"], passwd=pw4, group=grp4)


@case("id_cred_failures_stdin_pipe", "id")
def id_cred_failures_stdin_pipe(g: Guest) -> None:
    # Triggered self SYS_CRED failures are fail-closed coverage below
    # (gh#45): named users ignore cred failures entirely.
    for args in (["apple"], ["-Gn", "apple"], ["root"]):
        res = check_id(g, args, fail_ops=[0, 1, 2],
                       fail_calls=[(0, 1), (1, 1), (2, 1)])
        eq("named ignores cred %r" % (args,), res.events, [])
    # stdin (LF/CR/CRLF) ignored and stdout pipe parity
    for stdin in (b"root\n", b"root\r", b"root\r\n", b"\x00\xffjunk"):
        opts = cred_opts(1000, 100) + ["--fdstat", "1:2"]
        res = g.run("id", ["apple"], files={"PASSWD": CARD_PASSWD,
                                            "GROUP": CARD_GROUP},
                    stdin=stdin, opts=opts, log_io=True)
        eq("id stdin out", res.out, CARD_ID_APPLE)
        eq("id stdin err", res.err, b"")
        eq("id stdin rc", res.rc, 0)
        for ev in res.events:
            if ev.startswith("read fd=0"):
                raise Failure("id read stdin: %r" % ev)


# ---------------------------------------------------------------------------
# hostname cases
# ---------------------------------------------------------------------------
@case("hostname_usage_help_invalid_and_writes", "hostname")
def hostname_usage_help_invalid_and_writes(g: Guest) -> None:
    eq("HOSTNAME_USAGE literal", HOSTNAME_USAGE,
       text_encode(b"usage: hostname [name]\n"))
    helps = [
        ["-h"], ["--help"], ["-h", "x"], ["--help", "foo"],
        ["-x", "--help"], ["-u", "-h"], ["--help", "--"], ["-h", "a", "b"],
    ]
    for args in helps:
        want = hostname_model(args)
        eq("host help model %r" % (args,), want, (0, b"", HOSTNAME_USAGE))
        res = verify(g, "hostname", args, want, wfiles={"HOSTNAME": b"old\n"},
                     want_wfiles={"HOSTNAME": b"old\n"})
        eq("host help rc %r" % (args,), res.rc, 0)
        eq("host help stderr %r" % (args,), res.err, HOSTNAME_USAGE)
    usages = [
        ["-x", "foo"], ["-u", "foo"], ["--", "x"], ["--", "foo", "bar"],
        ["foo", "bar"], ["foo", "-h"], ["foo", "--help"],
        ["--", "-h"], ["a", "b", "c"], ["-x", "-y"],
    ]
    for args in usages:
        want = hostname_model(args)
        eq("host usage model %r" % (args,), want, (2, b"", HOSTNAME_USAGE))
        res = verify(g, "hostname", args, want,
                     wfiles={"HOSTNAME": b"old\n"},
                     want_wfiles={"HOSTNAME": b"old\n"})
        eq("host usage rc %r" % (args,), res.rc, 2)
        eq("host usage stderr %r" % (args,), res.err, HOSTNAME_USAGE)
    # invalid names (validation happens before any file syscall)
    invalids = [
        "-", "--", "", "-x", "--version", "--help=1", "-V", "-h?",
        "-foo", "foo-", "a_b", "a.b", "a/b", "a b", "a\tb", "a\nb",
        "a" * 64, "a" * 63 + "-",
        b"\x80",       # C argv bit-7 clear turns $80 into NUL
        b"\xc3\xa9",  # clears to "C)" -> invalid ')'
    ]
    for name in invalids:
        want = hostname_model([name])
        eq("invalid hostname model %r" % (name,), want,
           (1, b"", HOSTNAME_INVALID))
        res = verify(g, "hostname", [name], want,
                     wfiles={"HOSTNAME": b"seed\n"},
                     want_wfiles={"HOSTNAME": b"seed\n"})
        eq("invalid hostname rc %r" % (name,), res.rc, 1)
        eq("invalid hostname stderr %r" % (name,), res.err,
           HOSTNAME_INVALID)
    # valid labels: writes raw low-bit LF, O_TRUNC overwrites old content
    valids = [
        ("a2e0", None), ("a", None), ("A", None), ("0", None),
        ("123", None), ("UPPER-Case-09", None), ("my-host-2", None),
        ("a" * 63, None), ("a" * 62 + "b", None),
        ("a2e0", b"oldhostname\n"), ("x", b"x" * 100),
        ("a" * 63, b"short"), ("new", b""),
        (b"\xe9", None), (b"\xc1", None),
    ]
    for name, seed in valids:
        eff = arg_text(name)
        if isinstance(eff, bytes) and len(eff) == 1 and eff[0] == 0:
            raise Failure("unexpected empty decoded name")
        want = hostname_write_model([name], seed)
        erc, eout, eerr, efile = want
        res = verify(g, "hostname", [name], (erc, eout, eerr),
                     wfiles={"HOSTNAME": seed},
                     want_wfiles={"HOSTNAME": efile})
        eq("valid hostname rc %r" % (name,), res.rc, 0)
        eq("valid hostname stdout %r" % (name,), res.out, b"")
        eq("valid hostname stderr %r" % (name,), res.err, b"")
        eq("valid hostname file %r" % (name,), res.wfiles["HOSTNAME"],
           eff + b"\n")
    # exact literal pin for card hostname + LF write
    res = verify(g, "hostname", ["a2e0"],
                 (0, b"", b""), wfiles={"HOSTNAME": b"old\n"},
                 want_wfiles={"HOSTNAME": b"a2e0\n"})
    eq("hostname write raw LF", res.wfiles["HOSTNAME"], b"a2e0\n")
    # create/open/write error diagnostics and file outcomes
    err_cases = [
        ("create", 0x2B, b"old\n"),
        ("create", 0x48, None),
        ("create", 0x4E, b"keep\n"),
        ("open", 0x2B, b"keepme\n"),
        ("open", 0xE2, None),
        ("write", 0x48, b"longer old\n"),
        ("write", 0x27, b"old\n"),
        ("write", 0xE5, b""),
    ]
    for kind, code, seed in err_cases:
        kw = {}
        opts = []
        if kind == "create":
            kw["create_error"] = code
            opts = ["--create-error", "HOSTNAME:0x%02X" % code]
        elif kind == "open":
            kw["open_error"] = code
            opts = ["--open-error", "HOSTNAME:0x%02X" % code]
        else:
            kw["write_error"] = code
            opts = ["--write-error", "HOSTNAME:0x%02X" % code]
        erc, eout, eerr, efile = hostname_write_model(
            ["a2e0"], seed, **kw)
        verify(g, "hostname", ["a2e0"], (erc, eout, eerr),
               wfiles={"HOSTNAME": seed}, opts=opts,
               want_wfiles={"HOSTNAME": efile})
        if kind == "write":
            eq("write error truncates %02X" % code, efile, b"")
    # literal error text pins
    lit = text_encode(
        b"hostname: cannot write /etc/hostname: Permission denied\n")
    res = verify(g, "hostname", ["a2e0"],
                 (1, b"", lit), wfiles={"HOSTNAME": b"old\n"},
                 opts=["--create-error", "HOSTNAME:0x2B"],
                 want_wfiles={"HOSTNAME": b"old\n"})
    eq("create error literal", res.err, lit)
    lit2 = text_encode(
        b"hostname: write /etc/hostname failed: No space left on device\n")
    res = verify(g, "hostname", ["a2e0"],
                 (1, b"", lit2), wfiles={"HOSTNAME": b"old\n"},
                 opts=["--write-error", "HOSTNAME:0x48"],
                 want_wfiles={"HOSTNAME": b""})
    eq("write error literal", res.err, lit2)


@case("hostname_read_edges_and_line_endings", "hostname")
def hostname_read_edges_and_line_endings(g: Guest) -> None:
    check_hostname_read(g, CARD_HOSTNAME, literal=hi("a2e0"))
    for data, lit in [
        (b"host\n", hi("host")),
        (b"host\r", hi("host")),
        (b"host\r\n", hi("host")),
        (b"host", hi("host")),
        (b" \t \r\nhost \t\n", hi("host")),
        (b" \t\r\n  host\rextra", hi("host")),
        (b"\tfirst\tsecond\n", hi("first")),
        (b"host\nsecond\n", hi("host")),
    ]:
        check_hostname_read(g, data, literal=lit)
    # fallbacks: missing/empty/whitespace/directory/open/read errors
    fallback = hi("apple2e")
    check_hostname_read(g, None, present=False, literal=fallback)
    for data in (b"", b"\n", b"\r", b"\r\n", b" \t \r\n"):
        check_hostname_read(g, data, literal=fallback)
    check_hostname_read(g, None, present=True, dirs=["HOSTNAME"],
                        literal=fallback)
    check_hostname_read(g, CARD_HOSTNAME, present=True,
                        opts=["--open-error", "HOSTNAME:0x2B"],
                        literal=fallback, model_body=None)
    check_hostname_read(g, CARD_HOSTNAME, present=True,
                        opts=["--read-error", "HOSTNAME:0xE5"],
                        literal=fallback, model_body=None)
    # Apple II high-bit CR/LF are NOT whitespace to hn_trim; copied verbatim
    check_hostname_read(g, b"a2e0\x8d", literal=hb("a2e0") + b"\x8d\x8d")
    check_hostname_read(g, b"a2e0\x8dignored\n",
                        literal=hb("a2e0\x8dignored") + b"\x8d")
    check_hostname_read(g, b"a2e0\x8a", literal=hb("a2e0") + b"\x8a\x8d")
    check_hostname_read(g, b"a2e0\x8d\x8a\n",
                        literal=hb("a2e0\x8d\x8a") + b"\x8d")
    check_hostname_read(g, b"\xe1\xb2\xe5\xb0\n", literal=hi("a2e0"))
    check_hostname_read(g, b"a2e0\xa0extra\n",
                        literal=hb("a2e0\xa0extra") + b"\x8d")
    # 63-byte token cap and 256-byte read boundary
    check_hostname_read(g, b"a" * 63 + b"\n", literal=hb("a" * 63) + b"\x8d")
    check_hostname_read(g, b"a" * 64 + b"\n", literal=hb("a" * 63) + b"\x8d")
    check_hostname_read(g, b"b" * 255 + b"x\n", literal=hb("b" * 63) + b"\x8d")
    check_hostname_read(g, b" " * 255 + b"x\n", literal=hi("x"))
    check_hostname_read(g, b" " * 256 + b"x\n", literal=fallback)
    check_hostname_read(g, b" " * 254 + b"xy\n", literal=hi("xy"))
    # embedded NUL: hn_trim keeps it in the buffer, tf_puts stops at NUL
    check_hostname_read(g, b"foo\x00bar\n", literal=hi("foo"))
    check_hostname_read(g, b"\x00foo\n", literal=b"\x8d")
    check_hostname_read(g, b"foo\x00", literal=hi("foo"))
    # read path does not RFC-1123 validate
    for data in (b"bad!name\n", b"-dash\n", b"dot.name\n", b"#comment\n"):
        check_hostname_read(g, data,
                            literal=text_encode(data.split(b"\n")[0] + b"\n"))
    # stdin ignored and pipe stdout parity (read and write)
    for stdin in (b"junk\r\n", b"a2e0\n", b""):
        opts = ["--fdstat", "1:2"]
        res = g.run("hostname", [], files={"HOSTNAME": CARD_HOSTNAME},
                    stdin=stdin, opts=opts, log_io=True)
        eq("hostname pipe read out", res.out, hi("a2e0"))
        eq("hostname pipe read err", res.err, b"")
        eq("hostname pipe read rc", res.rc, 0)
        for ev in res.events:
            if ev.startswith("read fd=0"):
                raise Failure("hostname read stdin: %r" % ev)
    res = g.run("hostname", ["a2e0"], stdin=b"ignored\r\n",
                wfiles={"HOSTNAME": b"old\n"}, opts=["--fdstat", "1:2"],
                log_io=True)
    eq("hostname pipe write rc", res.rc, 0)
    eq("hostname pipe write file", res.wfiles["HOSTNAME"], b"a2e0\n")
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("hostname write read stdin: %r" % ev)



# ---------------------------------------------------------------------------
# uname cases
# ---------------------------------------------------------------------------
@case("uname_option_parsing_and_usage", "uname")
def uname_option_parsing_and_usage(g: Guest) -> None:
    # A2-3554/gh#43: the usage diagnostic now ends with exactly one native
    # high-bit CR ($8D) in the contract position, over both tty-like and
    # pipe-buffered stderr, with exit 2 and no stdout.
    # default / single options / fixed field order / clusters / duplicates
    check_uname(g, [], literal=hi("Wozix"))
    check_uname(g, ["-s"], literal=hi("Wozix"))
    check_uname(g, ["-r"], literal=hi("1.0"))
    check_uname(g, ["-m"], literal=hi("65c02"))
    check_uname(g, ["-n"], literal=b"a2e0\x8d")
    check_uname(g, ["-v"], literal=hb("1.0+g7aa9836e+1903") + b"\x8d")
    check_uname(g, ["-a"], literal=CARD_UNAME_A)
    check_uname(g, ["-sn"],
                literal=hb("Wozix") + b"\xa0" + b"a2e0" + b"\x8d")
    check_uname(g, ["-nr"],
                literal=b"a2e0" + b"\xa0" + hb("1.0") + b"\x8d")
    check_uname(g, ["-rvm"],
                literal=hb("1.0") + b"\xa0" + hb("1.0+g7aa9836e+1903") +
                b"\xa0" + hb("65c02") + b"\x8d")
    check_uname(g, ["-ms"],
                literal=hb("Wozix") + b"\xa0" + hb("65c02") + b"\x8d")
    check_uname(g, ["-m", "-v", "-r", "-n", "-s"], literal=CARD_UNAME_A)
    check_uname(g, ["-a", "-s"], literal=CARD_UNAME_A)
    check_uname(g, ["-s", "-a"], literal=CARD_UNAME_A)
    check_uname(g, ["-ams"], literal=CARD_UNAME_A)
    check_uname(g, ["-an"], literal=CARD_UNAME_A)
    check_uname(g, ["--"], literal=hi("Wozix"))
    check_uname(g, ["-s", "--"], literal=hi("Wozix"))
    check_uname(g, ["-sn", "--"],
                literal=hb("Wozix") + b"\xa0" + b"a2e0" + b"\x8d")
    valid_misc = [
        ["-ss"], ["-nn"], ["-aa"], ["-s", "-n"], ["-n", "-s"],
        ["-snrvma"], ["-am"], ["-n", "-v", "-m", "-s", "-r"],
        ["-s", "-s", "-n", "-n"], ["--"],
    ]
    for args in valid_misc:
        want = uname_model(args, hostname=CARD_HOSTNAME,
                           release=CARD_RELEASE)
        eq("uname valid rc %r" % (args,), want[0], 0)
        check_uname(g, args)
    bad = [
        ["-h"], ["--help"], ["-x"], ["-z"], ["-V"], ["-"], ["--", "-s"],
        ["--x"], ["---"], ["-s-"], ["-snrvmaX"], ["-s", "foo"], ["foo"],
        ["foo", "-s"], ["-a", "foo"], ["-s", ""], [""], ["-s", "-"],
        ["-s", "--", "foo"], ["-s=x"], ["-sn", "--", "-m"], ["--", "--"],
        ["-sn", "-?"], ["--="], ["-s", "a", "b"], ["-an", "x"],
    ]
    for args in bad:
        want = uname_model(args, hostname=CARD_HOSTNAME,
                           release=CARD_RELEASE)
        eq("uname bad model rc %r" % (args,), want[0], 2)
        eq("uname bad model out %r" % (args,), want[1], b"")
        res = g.run("uname", args,
                    files={"HOSTNAME": CARD_HOSTNAME,
                           "WOZIX-RELEASE": CARD_RELEASE})
        eq("uname bad actual rc %r" % (args,), res.rc, 2)
        eq("uname bad actual out %r" % (args,), res.out, b"")
        eq("uname bad actual events %r" % (args,), res.events, [])
        eq("uname bad actual err %r" % (args,), res.err,
           UNAME_USAGE_CONTRACT)
    # A2-3554: exact usage bytes on tty and pipe-buffered stderr; exit 2,
    # one stderr write, no stdout and no file reads.
    for args in (["-h"], ["--help"], ["-x"], ["foo"], ["-s", "foo"]):
        for fdstat in (None, "2:2"):
            opts = ["--fdstat", fdstat] if fdstat else []
            res = g.run("uname", args,
                        files={"HOSTNAME": CARD_HOSTNAME,
                               "WOZIX-RELEASE": CARD_RELEASE},
                        opts=opts, log_io=True)
            eq("uname usage rc %r %s" % (args, fdstat), res.rc, 2)
            eq("uname usage out %r %s" % (args, fdstat), res.out, b"")
            eq("uname usage err %r %s" % (args, fdstat), res.err,
               UNAME_USAGE_CONTRACT)
            eq("uname usage events %r %s" % (args, fdstat), res.events,
               ["write fd=2 req=%d" % len(UNAME_USAGE_CONTRACT)])
    # options are only read when needed: -s/-r/-m do not touch files
    res = g.run("uname", ["-s"], files={}, opts=[], log_io=True)
    eq("uname -s no files out", res.out, hi("Wozix"))
    eq("uname -s no files events",
       res.events, ["write fd=1 req=5", "write fd=1 req=1"])
    res = g.run("uname", ["-r"], files={}, opts=[], log_io=True)
    eq("uname -r no files out", res.out, hi("1.0"))
    eq("uname -r no files events",
       res.events, ["write fd=1 req=3", "write fd=1 req=1"])


@case("uname_nodename_rules", "uname")
def uname_nodename_rules(g: Guest) -> None:
    def check_node(args, fixture, *, model_data=_SAME, opts=(),
                   dirs=(), literal=None):
        md = fixture if model_data is _SAME else model_data
        want = uname_model(args, hostname=md, release=CARD_RELEASE)
        if literal is not None:
            eq("node literal %r" % (fixture,), want[1], literal)
        files = {"WOZIX-RELEASE": CARD_RELEASE}
        if fixture is not None:
            files["HOSTNAME"] = fixture
        verify(g, "uname", args, want, files=files, dirs=dirs, opts=opts)

    # frozen card fixture /etc/hostname is low-bit "a2e0\n"; uname copies
    # the token verbatim (no high-bit conversion), then emits high-bit CR.
    check_node(["-n"], CARD_HOSTNAME, literal=b"a2e0\x8d")
    check_node(["-sn"], CARD_HOSTNAME,
               literal=hb("Wozix") + b"\xa0" + b"a2e0" + b"\x8d")
    check_node(["-rn"], CARD_HOSTNAME,
               literal=b"a2e0" + b"\xa0" + hb("1.0") + b"\x8d")
    check_node(["-an"], CARD_HOSTNAME, literal=CARD_UNAME_A)
    # high-bit / LF / CR / CRLF / no-terminator inputs
    for data in (hb("a2e0") + b"\n", hb("a2e0") + b"\r",
                 hb("a2e0") + b"\r\n", hb("a2e0") + b"\x8d",
                 hb("a2e0") + b"\x8a", hb("a2e0")):
        check_node(["-n"], data, literal=hb("a2e0") + b"\x8d")
    for data in (b"host\n", b"host\r", b"host\r\n", b"host"):
        check_node(["-n"], data, literal=b"host\x8d")
    check_node(["-n"], b" \t\r\n\x8a\x8dhost\r\nnext",
               literal=b"host\x8d")
    check_node(["-n"], b"\x0bhost\n", literal=b"\x0bhost\x8d")
    # high-bit space/tab are NOT ISWS; high-bit CR/LF are ISWS
    check_node(["-n"], b"host\xa0next\n", literal=b"host\xa0next\x8d")
    check_node(["-n"], b"host\x89next\n", literal=b"host\x89next\x8d")
    check_node(["-n"], b"woz\x8dignored\n", literal=b"woz\x8d")
    check_node(["-n"], b"woz\x8aignored\n", literal=b"woz\x8d")
    check_node(["-n"], b"host\x0cnext\n", literal=b"host\x0cnext\x8d")
    # 63/64-byte token limit and 127-byte read cap
    check_node(["-n"], b"a" * 63 + b"\n", literal=b"a" * 63 + b"\x8d")
    check_node(["-n"], b"a" * 64 + b"\n", literal=hi("apple2e"))
    check_node(["-n"], b" " * 126 + b"x\n", literal=b"x\x8d")
    check_node(["-n"], b" " * 127 + b"x\n", literal=hi("apple2e"))
    check_node(["-n"], b"a" * 126 + b"b\n", literal=hi("apple2e"))
    check_node(["-n"], b"a" * 63 + b" " + b"b" * 70 + b"\n",
               literal=b"a" * 63 + b"\x8d")
    check_node(["-n"], b"a" * 64 + b" " + b"b\n", literal=hi("apple2e"))
    # punctuation/dash/comments are not rejected by uname
    for data in (b"bad!name\n", b"-dash\n", b"dot.name\n", b"#comment\n"):
        check_node(["-n"], data,
                   literal=data.split(b"\n")[0] + b"\x8d")
    # embedded NUL: length counted before NUL, output stops at NUL
    check_node(["-n"], b"foo\x00bar\n", literal=b"foo\x8d")
    check_node(["-n"], b"\x00foo\n", literal=b"\x8d")
    check_node(["-n"], b"foo\x00", literal=b"foo\x8d")
    check_node(["-n"], b"a" * 60 + b"\x00" + b"b" * 10 + b"\n",
               literal=hi("apple2e"))
    # fallbacks: missing, empty, whitespace-only, directory, open/read errors
    fb = hi("apple2e")
    check_node(["-n"], None, literal=fb)
    for data in (b"", b"\n", b" \t\r\n", b"\x8a\x8d"):
        check_node(["-n"], data, literal=fb)
    check_node(["-n"], None, dirs=["HOSTNAME"], literal=fb)
    check_node(["-n"], CARD_HOSTNAME, opts=["--open-error", "HOSTNAME:0x2B"],
               model_data=None, literal=fb)
    check_node(["-n"], CARD_HOSTNAME, opts=["--read-error", "HOSTNAME:0xE5"],
               model_data=None, literal=fb)


@case("uname_version_stamp_rules", "uname")
def uname_version_stamp_rules(g: Guest) -> None:
    sha = b"0123456789abcdef0123456789abcdef01234567"
    stamp = b"2026-12-21T13:45:00Z"
    valid = sha + b" " + stamp
    eq("valid stamp len", len(valid), 61)
    good = hb("1.0+g01234567+1345") + b"\x8d"
    fb = hi("1.0")

    def check_ver(args, fixture, *, model_data=_SAME, opts=(),
                  dirs=(), literal=None):
        md = fixture if model_data is _SAME else model_data
        want = uname_model(args, hostname=CARD_HOSTNAME, release=md)
        if literal is not None:
            eq("version literal %r" % (fixture[:20] if fixture else fixture,),
               want[1], literal)
        files = {"HOSTNAME": CARD_HOSTNAME}
        if fixture is not None:
            files["WOZIX-RELEASE"] = fixture
        verify(g, "uname", args, want, files=files, dirs=dirs, opts=opts)

    # frozen card fixture /etc/wozix-release (captured at base-7aa9836e)
    check_ver(["-v"], CARD_RELEASE,
              literal=hb("1.0+g7aa9836e+1903") + b"\x8d")
    check_ver(["-av"], CARD_RELEASE, literal=CARD_UNAME_A)
    # valid terminations (none/LF/CR/CRLF/$8D/$8A/mixed)
    for term in (b"", b"\n", b"\r", b"\r\n", b"\x8d", b"\x8a",
                 b"\n\r\x8d\x8a", b"\x8d\x8d"):
        check_ver(["-v"], valid + term, literal=good)
    # valid boundary values; UTC format is a range check, not a calendar
    for st, outhhmm in [
        (b"0000-01-01T00:00:00Z", b"0000"),
        (b"9999-12-31T23:59:59Z", b"2359"),
        (b"2026-01-31T23:59:59Z", b"2359"),
        (b"2026-02-31T00:00:00Z", b"0000"),
        (b"2026-12-01T00:59:00Z", b"0059"),
    ]:
        check_ver(["-v"], sha + b" " + st,
                  literal=hb(b"1.0+g01234567+" + outhhmm) + b"\x8d")
    check_ver(["-v"], b"f" * 40 + b" 2026-12-21T13:45:00Z",
              literal=hb("1.0+gffffffff+1345") + b"\x8d")
    # -r is unaffected by a bad/absent release file
    check_ver(["-r"], None, literal=hi("1.0"))
    check_ver(["-r"], valid, literal=hi("1.0"))
    check_ver(["-rv"], valid,
              literal=hb("1.0") + b"\xa0" + hb("1.0+g01234567+1345") + b"\x8d")
    # missing/empty/directory/open/read errors -> "1.0"
    check_ver(["-v"], None, literal=fb)
    for data in (b"", b"\n", b"\r\n", b"\x8d", b" \t\r\n"):
        check_ver(["-v"], data, literal=fb)
    check_ver(["-v"], None, dirs=["WOZIX-RELEASE"], literal=fb)
    check_ver(["-v"], valid, opts=["--open-error", "WOZIX-RELEASE:0x2B"],
              model_data=None, literal=fb)
    check_ver(["-v"], valid, opts=["--read-error", "WOZIX-RELEASE:0xE5"],
              model_data=None, literal=fb)
    # malformed length/hex/space/punctuation/range cases
    bad_stamps = [
        valid[:-1], valid + b"x", valid + b" ", valid + b"x\n",
        valid + b"\n\nx\n", valid + b"\n ",
        b" " + valid[1:], valid[:40] + b"\xa0" + valid[41:],
        b"A" + valid[1:], valid[:5] + b"g" + valid[6:],
        valid[:40] + b"\t" + valid[41:],
        sha + b" 2026-00-21T13:45:00Z",
        sha + b" 2026-13-21T13:45:00Z",
        sha + b" 2026-12-00T13:45:00Z",
        sha + b" 2026-12-32T13:45:00Z",
        sha + b" 2026-12-21T24:45:00Z",
        sha + b" 2026-12-21T13:60:00Z",
        sha + b" 2026-12-21T13:45:60Z",
        sha + b" 2026-12-21t13:45:00Z",
        sha + b" 2026-12-21T13:45:00z",
        sha + b" 2026x12-21T13:45:00Z",
        sha + b" 2026-12-21T13-45:00Z",
        sha + b" 2026-12-21T13:45:00",
        sha + b" 2026-12-21T13:45:0xZ",
        sha + b" 2026-12-21T13:45:00ZZ",
        b"g" * 40 + b" 2026-12-21T13:45:00Z",
    ]
    for data in bad_stamps:
        check_ver(["-v"], data, literal=fb)
    # 127-byte read cap: 61-byte stamp + 66 newlines fills the read window
    check_ver(["-v"], valid + b"\n" * 66, literal=good)
    check_ver(["-v"], valid + b"\n" * 67, literal=good)
    check_ver(["-v"], valid + b"\n" + b"x" * 65, literal=fb)
    check_ver(["-v"], b"x" * 200 + valid, literal=fb)
    # -av full combination with custom valid release
    custom_hn = b"lab2\n"
    rel = sha + b" 2026-12-21T13:45:00Z\n"
    want = uname_model(["-av"], hostname=custom_hn, release=rel)
    lit = (hb("Wozix") + b"\xa0" + b"lab2" + b"\xa0" + hb("1.0") +
           b"\xa0" + hb("1.0+g01234567+1345") + b"\xa0" + hb("65c02") +
           b"\x8d")
    eq("uname -av custom model", want[1], lit)
    check_uname(g, ["-av"], hostname=custom_hn, release=rel, literal=lit)


@case("uname_stdout_pipe_buffering_and_write_errors", "uname")
def uname_stdout_pipe_buffering_and_write_errors(g: Guest) -> None:
    # device/line stdout: each PUTS + final CR is a separate SYS_WRITE
    res = g.run("uname", ["-s"], files={}, opts=[], log_io=True)
    eq("uname -s tty out", res.out, hi("Wozix"))
    eq("uname -s tty err", res.err, b"")
    eq("uname -s tty rc", res.rc, 0)
    eq("uname -s tty events", res.events,
       ["write fd=1 req=5", "write fd=1 req=1"])
    card_files = {"HOSTNAME": CARD_HOSTNAME, "WOZIX-RELEASE": CARD_RELEASE}
    tty_a_events = [
        "write fd=1 req=5",
        "read fd=3 req=127 trans=5",
        "write fd=1 req=1",
        "write fd=1 req=4",
        "write fd=1 req=1",
        "write fd=1 req=3",
        "read fd=3 req=127 trans=62",
        "write fd=1 req=1",
        "write fd=1 req=18",
        "write fd=1 req=1",
        "write fd=1 req=5",
        "write fd=1 req=1",
    ]
    res = g.run("uname", ["-a"], files=card_files, opts=[], log_io=True)
    eq("uname -a tty out", res.out, CARD_UNAME_A)
    eq("uname -a tty err", res.err, b"")
    eq("uname -a tty rc", res.rc, 0)
    eq("uname -a tty events", res.events, tty_a_events)
    # pipe/non-device stdout: SIO_MODEOF claims full buffering; EXIT flushes
    # the whole line in ONE SYS_WRITE (req = line length).
    res = g.run("uname", ["-a"], files=card_files,
                opts=["--fdstat", "1:2"], log_io=True)
    eq("uname -a pipe out", res.out, CARD_UNAME_A)
    eq("uname -a pipe rc", res.rc, 0)
    eq("uname -a pipe events", res.events, [
        "read fd=3 req=127 trans=5",
        "read fd=3 req=127 trans=62",
        "write fd=1 req=40",
    ])
    res = g.run("uname", ["-s"], files={},
                opts=["--fdstat", "1:2"], log_io=True)
    eq("uname -s pipe out", res.out, hi("Wozix"))
    eq("uname -s pipe events", res.events, ["write fd=1 req=6"])
    res = g.run("uname", ["-n"],
                files={"HOSTNAME": hb("a2e0") + b"\n"},
                opts=["--fdstat", "1:2"], log_io=True)
    eq("uname -n pipe out", res.out, hb("a2e0") + b"\x8d")
    eq("uname -n pipe events", res.events, [
        "read fd=3 req=127 trans=5",
        "write fd=1 req=5",
    ])
    # stdout write errors: liba records the error and exits 1 (EXIT_WRFAIL),
    # with no bytes in stdout/stderr.
    for args, files, opts in [
        (["-s"], {}, ["--write-error-fd", "1:0xE5"]),
        (["-a"], card_files, ["--write-error-fd", "1:0xE5"]),
        (["-a"], card_files,
         ["--write-error-fd", "1:0x48", "--fdstat", "1:2"]),
    ]:
        res = g.run("uname", args, files=files, opts=opts, log_io=True)
        eq("uname write-error rc %r" % (args,), res.rc, 1)
        eq("uname write-error out %r" % (args,), res.out, b"")
        eq("uname write-error err %r" % (args,), res.err, b"")
        for ev in res.events:
            if ev.startswith("read fd=0"):
                raise Failure("uname write-error read stdin: %r" % ev)
    # stdin ignored while stdout is pipe-buffered
    res = g.run("uname", ["-a"], files=card_files,
                stdin=b"junk\r\nroot\n\x8d\x8a",
                opts=["--fdstat", "1:2"], log_io=True)
    eq("uname stdin pipe out", res.out, CARD_UNAME_A)
    eq("uname stdin pipe rc", res.rc, 0)
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("uname read stdin: %r" % ev)


@case("stdin_pipe_all_four_tools", "all")
def stdin_pipe_all_four_tools(g: Guest) -> None:
    for stdin in (b"payload\n", b"payload\r", b"payload\r\n"):
        opts = cred_opts(1000, 100) + ["--fdstat", "0:2", "--fdstat", "1:2"]
        res = g.run("whoami", [], files={"PASSWD": CARD_PASSWD},
                    stdin=stdin, opts=opts, log_io=True)
        eq("all-tools whoami out", res.out, hi("apple"))
        eq("all-tools whoami err", res.err, b"")
        eq("all-tools whoami rc", res.rc, 0)
        for ev in res.events:
            if ev.startswith("read fd=0"):
                raise Failure("all-tools whoami read stdin: %r" % ev)
    res = g.run("id", ["-Gn", "apple"],
                files={"PASSWD": CARD_PASSWD, "GROUP": CARD_GROUP},
                stdin=b"root\r\n", opts=cred_opts() + ["--fdstat", "1:2"],
                log_io=True)
    eq("all-tools id out", res.out, hi("users wheel"))
    eq("all-tools id rc", res.rc, 0)
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("all-tools id read stdin: %r" % ev)
    res = g.run("hostname", [],
                files={"HOSTNAME": CARD_HOSTNAME},
                stdin=b"other\r\n", opts=["--fdstat", "1:2"], log_io=True)
    eq("all-tools hostname read out", res.out, hi("a2e0"))
    eq("all-tools hostname read rc", res.rc, 0)
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("all-tools hostname read stdin: %r" % ev)
    res = g.run("hostname", ["a2e0"], stdin=b"other\r\n",
                wfiles={"HOSTNAME": b"old\n"},
                opts=["--fdstat", "1:2"], log_io=True)
    eq("all-tools hostname write file", res.wfiles["HOSTNAME"], b"a2e0\n")
    eq("all-tools hostname write rc", res.rc, 0)
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("all-tools hostname write read stdin: %r" % ev)
    res = g.run("uname", ["-a"],
                files={"HOSTNAME": CARD_HOSTNAME,
                       "WOZIX-RELEASE": CARD_RELEASE},
                stdin=b"root\r\n", opts=["--fdstat", "1:2"], log_io=True)
    eq("all-tools uname out", res.out, CARD_UNAME_A)
    eq("all-tools uname rc", res.rc, 0)
    for ev in res.events:
        if ev.startswith("read fd=0"):
            raise Failure("all-tools uname read stdin: %r" % ev)


# ---------------------------------------------------------------------------
# fail-closed SYS_CRED failure coverage (gh#45)
# ---------------------------------------------------------------------------
@case("whoami_cred_failure_fail_closed", "whoami")
def whoami_cred_failure_fail_closed(g: Guest) -> None:
    fail = text_encode(b"whoami: cannot read credentials\n")
    probes = [
        ("op0_fail", dict(uid=1000, gid=100, fail_ops=[0]),
         ["cred op=0 a=0 b=0 result=0xE2"]),
        ("op1_fail", dict(uid=1000, gid=100, fail_ops=[1]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=0xE2"]),
        ("op0_call1_fail", dict(uid=0, gid=0, fail_calls=[(0, 1)]),
         ["cred op=0 a=0 b=0 result=0xE2"]),
        ("op1_call1_fail", dict(uid=1000, gid=100, fail_calls=[(1, 1)]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=0xE2"]),
        ("op2_unused", dict(uid=1000, gid=100, fail_ops=[2]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=ok val=3"]),
        ("second_call_unused",
         dict(uid=1000, gid=100, fail_calls=[(1, 2)]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=ok val=3"]),
    ]
    for label, credkw, events in probes:
        res = check_whoami(g, [], **credkw)
        eq("whoami %s events" % label, res.events, events)
        if "unused" in label:
            eq("whoami %s rc" % label, res.rc, 0)
            eq("whoami %s out" % label, res.out, hi("apple"))
            eq("whoami %s err" % label, res.err, b"")
        else:
            eq("whoami %s rc" % label, res.rc, 1)
            eq("whoami %s out" % label, res.out, b"")
            eq("whoami %s err" % label, res.err, fail)


@case("id_cred_failure_fail_closed", "id")
def id_cred_failure_fail_closed(g: Guest) -> None:
    fail = text_encode(b"id: cannot read credentials\n")
    probes = [
        ("op0_fail", dict(uid=1000, gid=100, fail_ops=[0]),
         ["cred op=0 a=0 b=0 result=0xE2"]),
        ("op1_fail", dict(uid=1000, gid=100, fail_ops=[1]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=0xE2"]),
        ("op2_fail", dict(uid=1000, gid=100, fail_ops=[2]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=ok val=3",
          "cred op=2 a=0 b=0 result=0xE2"]),
        ("op0_call1_fail", dict(uid=0, gid=0, fail_calls=[(0, 1)]),
         ["cred op=0 a=0 b=0 result=0xE2"]),
        ("op1_call1_fail", dict(uid=1000, gid=100, fail_calls=[(1, 1)]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=0xE2"]),
        ("op2_call1_fail", dict(uid=1000, gid=100, fail_calls=[(2, 1)]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=ok val=3",
          "cred op=2 a=0 b=0 result=0xE2"]),
        ("second_call_unused",
         dict(uid=1000, gid=100, fail_calls=[(1, 2)]),
         ["cred op=0 a=0 b=0 result=ok val=232",
          "cred op=1 a=0 b=0 result=ok val=3",
          "cred op=2 a=0 b=0 result=ok val=100"]),
    ]
    for label, credkw, events in probes:
        res = check_id(g, [], **credkw)
        eq("id %s events" % label, res.events, events)
        if "unused" in label:
            eq("id %s rc" % label, res.rc, 0)
            eq("id %s out" % label, res.out, CARD_ID_APPLE)
            eq("id %s err" % label, res.err, b"")
        else:
            eq("id %s rc" % label, res.rc, 1)
            eq("id %s out" % label, res.out, b"")
            eq("id %s err" % label, res.err, fail)


# ---------------------------------------------------------------------------
# tracked structural stage (fresh card-less checkout) and CLI
# ---------------------------------------------------------------------------
def cardless_check() -> int:
    failures: List[str] = []
    checks: List[Tuple[str, bool, str]] = []

    def ck(cond: bool, name: str, detail: str = "") -> None:
        checks.append((name, bool(cond), detail))
        if not cond:
            failures.append(name + (": " + detail if detail else ""))

    script = ROOT / "scripts" / "test-a2-3131-cmd-opt.py"
    harness = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3131.c"
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3131.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 6:", "case 11:",
                 "case 14:", "case 15:", "case 36:", "case 0xC0:",
                 "case 0xC4:", "case 0xC6:", "case 0xC7:", "case 0xC8:",
                 "case 0xCA:", "case 0xCB:", "case 0xCC:", "case 0xCD:",
                 "case 0xCE:", "case 0xCF:", "case 0xD0:", "case 0xD1:",
                 "--cred-fail-call", "--write-error-fd", "--fdstat",
                 "--log-io", "cmdsim_a2_3131"):
        ck(need in htext, "harness shim marker %r" % need)
    tracked = [
        "apps/maux/whoami.c", "apps/maux/id.c", "apps/maux/id_core.h",
        "apps/maux/id_common.h", "apps/maux/hostname.c",
        "apps/maux/hostname_core.h", "apps/maux/cli_help.h",
        "sdk/maux/common/pwd.c", "sdk/maux/common/pwd_parse.c",
        "sdk/maux/common/grp.c", "sdk/maux/common/posixextra.c",
        "sdk/maux/common/strerror.c", "sdk/maux/common/osmaperrno.c",
        "sdk/maux/include/tinyfmt.h", "sdk/maux/llvm-mos/rw.c",
        "third_party/patches/maux/0031-A2-1335-uname-release-stamp.patch",
        "third_party/patches/maux/0032-A2-1379-uname-wozix-sysname.patch",
        "third_party/patches/maux/0035-A2-1805-uname-nodename-hostname.patch",
        "third_party/patches/maux/0046-A2-3554-uname-usage-trailing-cr.patch",
    ]
    for rel in tracked:
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix",
                   "def verify_binaries", "same-checkout build",
                   "cardless_check", "WHOAMI_USAGE", "ID_USAGE",
                   "HOSTNAME_USAGE", "HOSTNAME_INVALID",
                   "UNAME_USAGE_CONTRACT",
                   "CARD_UNAME_A", "hostname_write_model",
                   "uname_version_stamp_rules", "stdin_pipe_all_four_tools",
                   "XFAIL_CASES", "defect_probe"):
        ck(marker in src, "suite marker %r" % marker)
    ck(("EXPECT" + "ED =") not in src,
       "no hard-coded binary size/sha equality pin table")
    forbidden_markers: List[str] = []
    for t in TOOLS:
        forbidden_markers += [
            "shutil." + 'which("%s")' % t,
            "shutil." + "which('%s')" % t,
        ]
    forbidden_markers += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS]
    for forbidden in forbidden_markers:
        ck(forbidden not in src, "no host-GNU mock marker %r" % forbidden)
    host_sh = ROOT / "scripts" / "test-host-scripts.sh"
    trunk_sh = ROOT / "scripts" / "test-trunk-ci.sh"
    hh = host_sh.read_text(errors="replace") if host_sh.is_file() else ""
    tt = trunk_sh.read_text(errors="replace") if trunk_sh.is_file() else ""
    ck("test-a2-3131-cmd-opt.py" in hh,
       "suite wired into scripts/test-host-scripts.sh")
    ck('"$REPO_ROOT/scripts/test-a2-3131-cmd-opt.py" --card' in hh,
       "suite wired into scripts/test-host-scripts.sh with explicit --card")
    if trunk_sh.is_file():
        ck('scripts/test-a2-3131-cmd-opt.py --card "$card"' in tt,
           "suite wired into scripts/test-trunk-ci.sh --host-only with --card")
        ck("scripts/test-a2-3131-cmd-opt.py --cardless" in tt,
           "suite wired into scripts/test-trunk-ci.sh --host-only cardless stage")
    # Uname's patched assembly source is untracked in fresh checkouts; when
    # a seeded worktree is present, it must contain the patched tool source.
    mp = ROOT / "third_party" / "src" / "maux-patched"
    p = mp / "src" / "bin" / "uname.s"
    if p.parent.is_dir():
        ck(p.is_file(), "patched maux source src/bin/uname.s")
        ut = p.read_text(errors="replace") if p.is_file() else ""
        for marker in ("usage: uname [-snrvma]", "/etc/hostname",
                       "/etc/wozix-release"):
            ck(marker in ut, "patched uname.s marker %r" % marker)
    # Suite syntax check without importing or writing bytecode.
    syntax_ok = False
    syntax_detail = ""
    if script.is_file():
        try:
            compile(src, str(script), "exec")
            syntax_ok = True
        except SyntaxError as e:
            syntax_detail = str(e)
    ck(syntax_ok, "suite script syntax clean", syntax_detail)
    for name, cond, detail in checks:
        if cond:
            print("ok   structure %s" % name)
        else:
            print("FAIL structure %s %s" % (name, detail))
    if failures:
        print("A2-3131: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks ok (cardless; 0 shipped-binary "
          "cases)" % len(checks))
    print("A2-3131: SKIP (cardless structural checks only; 0 shipped-binary "
          "cases, 0 MAME boots; stage build/disks/maux-direct-workstation.hdv "
          "and pass --card to run the shipped binary suite)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3131 shipped 65C02 whoami/id/uname/hostname "
                    "option + edge-case HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "whoami/id/uname/hostname binaries")
    ap.add_argument("--cardless", action="store_true",
                    help="force the tracked structural stage only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture work directory")
    ap.add_argument("--strict", action="store_true",
                    help="fail if any pinned known-defect XFAIL remains")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bins: Optional[Dict[str, Path]] = None
        card: Optional[Path] = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                print("no staged card found; running cardless structural "
                      "stage (0 MAME boots)")
                return cardless_check()
        work = Path(tempfile.mkdtemp(prefix="a2-3131-"))
        try:
            if bins is None:
                assert card is not None
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            g = Guest(bins, sim, work)
            failures: List[Tuple[str, str]] = []
            passed_cases = 0
            xfailed = 0
            for name, tool, fn in CASES:
                g.current_case = name
                before = g.runs
                try:
                    fn(g)
                    passed_cases += 1
                    print("PASS %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" %
                                     (type(e).__name__, e)))
                    print("FAIL %-45s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    import traceback
                    traceback.print_exc()
            for name, tool, issue, detail, fn in XFAIL_CASES:
                g.current_case = name
                before = g.runs
                try:
                    fn(g)
                    xfailed += 1
                    print("XFAIL %-44s [%-8s] %3d runs  issue %s: %s" %
                          (name, tool, g.runs - before, issue, detail))
                except Xpass as e:
                    failures.append((name, "XPASS: %s" % e))
                    print("XPASS %-44s [%-8s] %3d runs  %s" %
                          (name, tool, g.runs - before, e))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL  %-44s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" %
                                     (type(e).__name__, e)))
                    print("FAIL  %-44s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    import traceback
                    traceback.print_exc()
            total_cases = len(CASES) + len(XFAIL_CASES)
            if failures:
                print("SUMMARY: %d cases (%d passed, %d xfail), %d guest "
                      "runs, %d failed, 0 MAME boots" %
                      (total_cases, passed_cases, xfailed, g.runs,
                       len(failures)))
                print("A2-3131: FAIL (%d failed cases)" % len(failures))
                return 1
            if args.strict and xfailed:
                print("STRICT: %d known defects still present (pinned XFAIL)" %
                      xfailed)
                return 1
            print("SUMMARY: %d cases (%d passed, %d xfail), %d shipped-binary "
                  "guest runs, 0 failed, 0 MAME boots" %
                  (total_cases, passed_cases, xfailed, g.runs))
            print("A2-3131: PASS (%d cases, %d passed, %d pinned XFAIL, 0 "
                  "failed, %d guest runs, 0 MAME boots)" %
                  (total_cases, passed_cases, xfailed, g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3131: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2

if __name__ == "__main__":
    sys.exit(main())
