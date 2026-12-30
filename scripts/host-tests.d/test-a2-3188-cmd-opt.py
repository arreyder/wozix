#!/usr/bin/env python3
"""A2-3188: option/edge/exit-code coverage for shipped /bin/{netstat,ping,
ifconfig,route}.

Executes the actual 65C02 binaries from the direct-workstation card on the
standalone direct-boot cmdsim (vrEmu6502), with no MAME and no host-GNU
mocks.  Expected bytes come from an independent Python model of the shipped
maux sources (netstat.c/netstat_core.h, ping.c/ping_fmt.h, ifconfig.c/
ifconfig_core.h, route.c/route_core.h + netd_ipc.h/kstat.c) at the raw-byte
level, including maux's high-bit/CR ($8D) console encoding, raw file bytes,
SYS_NET/SYS_KSTAT/SYS_POLL/SYS_TICK fixtures and exact exit codes.

Coverage:
  * netstat: -h/--help, getopt -s clusters/unknown options/--/ignored
    operands, SYS_NET stats inactive/unavailable/success + avail + holder
    pstat command forms (init/idle/defunct/path-tag/?), SYS_KSTAT op-3
    absent/no-chip/no-slot/snapshot failure/closed+tcp+udp+raw+pppoe+peer
    socket lines, -s summary suppression, SYS_KSTAT op-0 IPC counters and
    unavailable fallback, exit 0/1.
  * ifconfig: no-arg display defaults and parsed netd.conf/netd.stat,
    VJHC percent edges, unknown interface, usage errors, invalid IPv4/
    netmask/MTU, netmask/mtu update/preservation, exact netd.conf rewrite,
    exit 0/2.
  * route: -h/--help and CLI usage matrix, default/CIDR/netmask/metric/src
    route.conf parsing (comments, blanks, CRLF, malformed, cap 32), dmesg
    w5100/cogs tags, sl0 synthesis from netd.conf, -n/table flags/spacing,
    route get longest-prefix/metric ties/single-chip fallback/no-route/
    invalid address, route show formatting, route add default gw valid and
    invalid, exact netd.conf rewrite, exit 0/1/2.
  * ping: -h/--help anywhere, unknown flags, missing option arguments,
    -c/-i bounds and atol edges, -I/-T/-S usage and refusal matrix, serial
    held/chip refusal text, environment MAUX_NET_BACKEND=netd, target
    validation (host:port, -p, -T, whitespace, overflow), bad chip target,
    gateway timeout, netd host/name modes, chip TCP open/ENODEV/ENOSYS/
    connected/refused/timeout/status errors, netd tap request/tap match/
    timeout/two-probe stats/rtt, chip IPRAW open errors/success/hosts
    resolution/timeout/checksum rejection; exit 0/1/2.
  * provenance: card extraction SHA-256/size pins for netstat/ping/ifconfig/
    route, source-card integrity re-check after the run, and a fresh-checkout
    cardless structural stage.

A missing card, a2minix, simulator, provenance target or prerequisite
failure exits 2 (setup error); the script never reports SKIP.  Only
--cardless runs the tracked structural stage; run-host-dropins.sh defers
this drop-in in --host-only mode when no card is staged.
"""

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

ROOT = Path(__file__).resolve().parents[2]
CARD_CANDIDATES = (ROOT / "build" / "disks" / "maux-direct-workstation.hdv",)
TOOLS = ("netstat", "ping", "ifconfig", "route")

# Pinned shipped-binary provenance, clean base 7aa9836e workstation build
# from the pinned maux 1.0 + patch stack (A2-3188).  A2-3525 libmaux module
# split (fcntl/getenv/spawn_alloc) rebuilt ping at 41686 B sha256 fc9522ee...
# on the local repaired HOST toolchain and identically on the bench-b CI
# apple2-lab:dev toolchain (/opt/apple2-toolchains clang 467f4c06, ld.lld
# fddf51cb); was 41716 B a5d7c7f8....
EXPECTED = {
    "netstat": (
        13844,
        "a0d0a1e1aaeca7ef289570ccea4a5ca4f12d9c60905e8764dce68e8f94c47f6b",
    ),
    "ping": (
        41686,
        "fc9522ee4929e61e9aa54ae0a89bdfea37eb5346e1477ec59c936ea9d45d48cc",
    ),
    "ifconfig": (
        21247,
        "17f5c0e32a579859ece0751c542eae205a7263d6f050729ea93851de109ff473",
    ),
    "route": (
        27749,
        "6acd5ff2fff1b2162800b0c28052c9f44c714fe84e6882a1f976fecbca230587",
    ),
}

HARNESS_REL = Path("os/maux/direct/test/cmdsim_a2_3188.c")
LF = 0x0A
CRH = 0x8D


class SetupError(Exception):
    pass


class Failure(Exception):
    pass


# ---------------------------------------------------------------------------
# maux byte helpers and shared text/model utilities
# ---------------------------------------------------------------------------
def hb(data: bytes) -> bytes:
    return bytes((b | 0x80) for b in data)


def hbs(text: str) -> bytes:
    return hb(text.encode("ascii"))


def text_enc(data: bytes) -> bytes:
    out = bytearray()
    for b in data:
        out.append(CRH if b == LF else (b | 0x80))
    return bytes(out)


def enc_text(text: str) -> bytes:
    return text_enc(text.encode("latin1"))


def err_line(text: str) -> bytes:
    return enc_text(text + "\n")


def fmt_bytes(b: bytes) -> str:
    if len(b) > 140:
        return "len=%d hex=%s... tail=%s" % (
            len(b), b[:90].hex(), b[-20:].hex())
    return "len=%d hex=%s" % (len(b), b.hex())


def check(cond: bool, msg: str) -> None:
    if not cond:
        raise Failure(msg)


def eq_bytes(got: bytes, want: bytes, what: str) -> None:
    if got != want:
        raise Failure("%s mismatch:\n  got  %s\n  want %s" %
                      (what, fmt_bytes(got), fmt_bytes(want)))


def eq_int(got: int, want: int, what: str) -> None:
    if got != want:
        raise Failure("%s: got %d want %d" % (what, got, want))


def split_lines_keep(text: str) -> List[str]:
    return text.splitlines()


def c_atol(s: str) -> int:
    i = 0
    while i < len(s) and s[i] in " \t\n\r\v\f":
        i += 1
    sign = 1
    if i < len(s) and s[i] in "+-":
        if s[i] == "-":
            sign = -1
        i += 1
    j = i
    val = 0
    while j < len(s) and "0" <= s[j] <= "9":
        val = val * 10 + (ord(s[j]) - 48)
        j += 1
    if j == i:
        return 0
    val *= sign
    if val > 0x7FFFFFFF:
        val = 0x7FFFFFFF
    if val < -0x80000000:
        val = -0x80000000
    return val


def c_strtol_dec(s: str) -> Tuple[int, int]:
    """Returns (value, end_index) following strtol base 10."""
    i = 0
    while i < len(s) and s[i] in " \t\n\r\v\f":
        i += 1
    sign = 1
    if i < len(s) and s[i] in "+-":
        if s[i] == "-":
            sign = -1
        i += 1
    start = i
    val = 0
    while i < len(s) and "0" <= s[i] <= "9":
        val = val * 10 + (ord(s[i]) - 48)
        i += 1
    if i == start:
        return 0, 0
    val *= sign
    if val > 0x7FFFFFFF:
        val = 0x7FFFFFFF
    if val < -0x80000000:
        val = -0x80000000
    return val, i


def cli_help(argv: Sequence[str]) -> bool:
    for a in argv[1:]:
        if not a.startswith("-"):
            break
        if a == "--":
            break
        if a == "--help":
            return True
        if a == "-h":
            return True
    return False


def scan_getopt(argv: Sequence[str], opts: str) -> Tuple[List[Tuple[str, Optional[str]]], List[str], int]:
    """sdk/maux/common/getopt.c model. Stops at the first unknown option
    (callers that use opts only for 's' return on '?')."""
    flags = set()
    argspec = set()
    i = 0
    while i < len(opts):
        c = opts[i]
        i += 1
        if i < len(opts) and opts[i] == ":":
            argspec.add(c)
            i += 1
        else:
            flags.add(c)
    tokens: List[Tuple[str, Optional[str]]] = []
    errs: List[str] = []
    optind = 1
    pos = 1
    while True:
        if optind >= len(argv) or not argv[optind] or argv[optind][0] != "-" \
                or len(argv[optind]) < 2:
            break
        a = argv[optind]
        if a == "--":
            optind += 1
            break
        optopt = a[pos] if pos < len(a) else "\0"
        if optopt == ":" or (optopt not in flags and optopt not in argspec):
            if not opts.startswith(":"):
                errs.append("%s: illegal option -- %s\n" %
                            (argv[0], optopt))
            pos += 1
            if pos >= len(a):
                optind += 1
                pos = 1
            tokens.append(("?", None))
            return tokens, errs, optind
        if optopt in argspec:
            if pos + 1 < len(a):
                optarg = a[pos + 1:]
            elif optind + 1 < len(argv):
                optind += 1
                optarg = argv[optind]
            else:
                optind += 1
                pos = 1
                tokens.append(("?", None))
                return tokens, errs, optind
            optind += 1
            pos = 1
            tokens.append((optopt, optarg))
        else:
            tokens.append((optopt, None))
            pos += 1
            if pos >= len(a):
                optind += 1
                pos = 1
    return tokens, errs, optind


# ---------------------------------------------------------------------------
# dotted-quad / netd config / stat models
# ---------------------------------------------------------------------------
def ip4_parse_dotted(s: str) -> Optional[int]:
    if not isinstance(s, str):
        return None
    parts = []
    i = 0
    for g in range(4):
        if i >= len(s) or not ("0" <= s[i] <= "9"):
            return None
        v = 0
        digits = 0
        while i < len(s) and "0" <= s[i] <= "9":
            v = v * 10 + (ord(s[i]) - 48)
            digits += 1
            i += 1
            if v > 255 or digits > 3:
                return None
        parts.append(v)
        if g < 3:
            if i >= len(s) or s[i] != ".":
                return None
            i += 1
    if i != len(s):
        return None
    return (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3]


def ip4_bytes(a: int) -> bytes:
    return bytes(((a >> 24) & 0xFF, (a >> 16) & 0xFF,
                  (a >> 8) & 0xFF, a & 0xFF))


def ip4_str(a: int) -> str:
    return "%d.%d.%d.%d" % ((a >> 24) & 0xFF, (a >> 16) & 0xFF,
                            (a >> 8) & 0xFF, a & 0xFF)


def ip4_parse_bytes(b: bytes) -> Optional[int]:
    if len(b) != 4:
        return None
    return (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]


def c_ip4_default(name: str) -> int:
    header = (ROOT / "os/maux/netd/ipv4_core.h").read_text()
    m = re.search(r"^#define\s+%s\s+(0x[0-9a-fA-F]+)u?\b" % name,
                  header, re.M)
    if m is None:
        raise SetupError("ipv4_core.h has no %s default" % name)
    return int(m.group(1), 16)


def netd_conf_default() -> Dict[str, int]:
    ip = c_ip4_default("IP4_A2")
    peer = c_ip4_default("IP4_PEER")
    return {
        "ip": ip,
        "mask": 0xFFFFFF00,
        "gw": peer,
        "dns": peer,
        "mtu": 576,
    }


def netd_udec(s: str) -> Optional[int]:
    if not s:
        return None
    v = 0
    for ch in s:
        if not ("0" <= ch <= "9"):
            return None
        v = v * 10 + (ord(ch) - 48)
        if v > 0xFFFF:
            return None
    return v


def netd_conf_parse(text: str, conf: Dict[str, int]) -> int:
    i = 0
    n = len(text)
    setn = 0
    while i < n:
        while i < n and text[i] in " \t\r\n":
            i += 1
        eol = i
        while eol < n and text[eol] != "\n":
            eol += 1
        key = ""
        while i < eol and text[i] not in " \t" and len(key) < 23:
            key += text[i]
            i += 1
        while i < eol and text[i] in " \t":
            i += 1
        val = ""
        while i < eol and len(val) < 63:
            val += text[i]
            i += 1
        while val and val[-1] in "\r ":
            val = val[:-1]
        i = eol + 1
        if not key:
            continue
        if key in ("ip", "mask", "gw", "dns"):
            a = ip4_parse_dotted(val)
            if a is not None:
                conf[key] = a
                setn += 1
        elif key == "mtu":
            ok = val != ""
            v = 0
            for ch in val:
                if not ("0" <= ch <= "9"):
                    ok = False
                    break
                v = (v * 10 + (ord(ch) - 48)) & 0xFFFFFFFF
            if ok and 240 <= v <= 576:
                conf["mtu"] = v
                setn += 1
    return setn


def netd_conf_format(c: Dict[str, int]) -> str:
    return ("# netd.conf -- written by ifconfig/route (A2-663)\n"
            "ip %s\nmask %s\ngw %s\ndns %s\nmtu %u\n" %
            (ip4_str(c["ip"]), ip4_str(c["mask"]), ip4_str(c["gw"]),
             ip4_str(c["dns"]), c["mtu"]))


def netd_stat_zero() -> Dict[str, int]:
    return {k: 0 for k in (
        "rx_packets", "tx_packets", "rx_bytes", "tx_bytes",
        "crc_errors", "oversize", "vj_compressed", "vj_uncompressed")}


def netd_stat_parse(text: str, st: Dict[str, int]) -> int:
    i = 0
    n = len(text)
    setn = 0
    while i < n:
        while i < n and text[i] in " \t\r\n":
            i += 1
        eol = i
        while eol < n and text[eol] != "\n":
            eol += 1
        key = ""
        while i < eol and text[i] not in " \t" and len(key) < 23:
            key += text[i]
            i += 1
        while i < eol and text[i] in " \t":
            i += 1
        v = 0
        digits = 0
        while i < eol and "0" <= text[i] <= "9":
            v = (v * 10 + (ord(text[i]) - 48)) & 0xFFFFFFFF
            digits += 1
            i += 1
        i = eol + 1
        if not key or not digits:
            continue
        if key in st:
            st[key] = v
            setn += 1
    return setn


# ---------------------------------------------------------------------------
# model fixture access (cmdsim basename/uppercase file namespace)
# ---------------------------------------------------------------------------
def fixture_name(name: str) -> str:
    out = ""
    for ch in name:
        c = ord(ch) & 0x7F
        if c == ord("/"):
            out = ""
            continue
        out += chr(c)
    return out.upper()


def cfg_has_file(cfg: Dict[str, Any], key: str) -> bool:
    files = cfg.get("files") or {}
    wfiles = cfg.get("wfiles") or {}
    return key in files or key in wfiles


def cfg_file_readable(cfg: Dict[str, Any], key: str) -> bool:
    if key in (cfg.get("open_errors") or {}):
        return False
    return cfg_has_file(cfg, key)


def cfg_file_data(cfg: Dict[str, Any], key: str) -> Optional[bytes]:
    if key in (cfg.get("open_errors") or {}):
        return None
    files = cfg.get("files") or {}
    if key in files:
        return bytes(files[key])
    wfiles = cfg.get("wfiles") or {}
    if key in wfiles:
        return bytes(wfiles[key])
    return None


def cfg_read_file(cfg: Dict[str, Any], key: str, cap: int) -> Tuple[int, str]:
    """read_file(): returns (n, C-string text[0:n] cut at first NUL)."""
    data = cfg_file_data(cfg, key)
    if data is None:
        return -1, ""
    n = min(len(data), cap - 1)
    raw = data[:n]
    s = raw.split(b"\x00", 1)[0].decode("latin1")
    return n, s


def cfg_read_raw(cfg: Dict[str, Any], key: str, cap: int) -> Optional[bytes]:
    data = cfg_file_data(cfg, key)
    if data is None:
        return None
    return data[:cap - 1]


def cfg_raw_all(cfg: Dict[str, Any], key: str) -> Optional[bytes]:
    return cfg_file_data(cfg, key)


def cfg_write_ok(cfg: Dict[str, Any], key: str) -> bool:
    if key in (cfg.get("open_errors") or {}):
        return False
    cerr = (cfg.get("create_errors") or {}).get(key)
    if cerr is not None and cerr != 0x47:
        return False
    return True


def cfg_expected_wfiles(cfg: Dict[str, Any]) -> Dict[str, bytes]:
    return {k: bytes(v) for k, v in (cfg.get("wfiles") or {}).items()}


def cfg_write_wfile(cfg: Dict[str, Any], exp_w: Dict[str, bytes],
                    key: str, content: bytes) -> None:
    if cfg_write_ok(cfg, key) and key in exp_w:
        exp_w[key] = content


# ---------------------------------------------------------------------------
# SYS_NET / SYS_KSTAT fixture resolution (matches Guest.run option emission)
# ---------------------------------------------------------------------------
def net_op_result(cfg: Dict[str, Any], op: int) -> Tuple[bool, int]:
    """Returns (ok, value): success A=value, or error carry + value=code."""
    if cfg.get("net_stats") is not None and op == 5:
        return True, 0
    if cfg.get("net_avail") is not None and op == 1:
        return True, int(cfg["net_avail"]) & 0xFF
    errs = cfg.get("net_errors") or {}
    if op in errs:
        return False, int(errs[op]) & 0xFF
    ops = cfg.get("net_ops") or {}
    if op in ops:
        return True, int(ops[op]) & 0xFF
    return False, 0x45


def os_errno(code: int) -> int:
    code &= 0xFF
    if 0xEC <= code <= 0xEF:
        return {0xEC: 20, 0xED: 21, 0xEE: 39, 0xEF: 30}[code]
    if code == 0xF1:
        return 1
    table = {
        0x00: 0, 0x27: 5, 0x2B: 13, 0x4E: 13,
        0x40: 2, 0x44: 2, 0x45: 2, 0x46: 2, 0x47: 17,
        0x48: 28, 0x49: 28, 0x4D: 22, 0x42: 24, 0xE9: 24,
        0x50: 16, 0x43: 9, 0x4A: 22, 0x4B: 22, 0x52: 22,
        0x2F: 19, 0x51: 5, 0x5A: 5, 0x53: 22,
        0xE3: 10, 0xE5: 32, 0xE7: 7, 0xE8: 4, 0xEB: 8,
        0xE0: 12, 0xE1: 22, 0xE2: 38, 0xE4: 11,
    }
    return table.get(code, 85)


# ---------------------------------------------------------------------------
# netstat model
# ---------------------------------------------------------------------------
NETSTAT_USAGE = ("usage: netstat [-s]\n"
                 "  -s  summary only: skip the local IPC section\n")


def kstat_sys_fields(raw: bytes) -> Dict[str, int]:
    vals = struct.unpack("<9I2H10B", raw[:50])
    keys = ["ticks", "idle_ticks", "kern_ticks", "switches", "syscalls",
            "mli_reads", "mli_writes", "pipe_reads", "pipe_writes",
            "spawns", "forks", "timer_mode", "banks_total", "banks_free",
            "banks_lazy", "pool_total", "pool_free", "oft_used", "oft_max",
            "pipes_used", "pipes_max"]
    return dict(zip(keys, vals))


def kstat_hw_fields(raw: bytes) -> Dict[str, Any]:
    return {
        "ver": raw[0], "caps": raw[1], "caps_hi": raw[2],
        "banks": raw[3], "timer_mode": raw[4], "drivers": raw[5],
        "slots": raw[8:16],
    }


def netstat_sr_name(sr: int) -> Optional[str]:
    return {
        0x00: "closed", 0x13: "init", 0x14: "listen", 0x15: "syn-sent",
        0x16: "syn-recv", 0x17: "established", 0x18: "fin-wait",
        0x1A: "closing", 0x1B: "time-wait", 0x1C: "close-wait",
        0x1D: "last-ack", 0x22: "udp", 0x32: "ip-raw",
        0x42: "mac-raw", 0x5F: "pppoe",
    }.get(sr)


def netstat_mr_name(mr: int) -> str:
    return {1: "tcp", 2: "udp", 3: "ip-raw", 4: "mac-raw",
            5: "pppoe"}.get(mr & 0x0F, "-")


def netstat_fmt_sock(n: int, s: bytes) -> str:
    sr = s[3]
    proto = s[0] & 0x0F
    port = (s[4] << 8) | s[5]
    if sr == 0x00:
        return "  sock%u: closed" % n
    name = netstat_sr_name(sr)
    if name is None:
        out = "  sock%u: %s sr=0x%02X" % (n, netstat_mr_name(proto), sr)
    elif sr >= 0x22:
        out = ("  sock%u: %s port %u" % (n, name, port) if port
               else "  sock%u: %s" % (n, name))
    elif port:
        out = "  sock%u: %s %s port %u" % (n, netstat_mr_name(proto),
                                            name, port)
    else:
        out = "  sock%u: %s %s" % (n, netstat_mr_name(proto), name)
    if 0x15 <= sr <= 0x1D and (s[12] | s[13] | s[14] | s[15]):
        out += " <- %u.%u.%u.%u:%u" % (
            s[12], s[13], s[14], s[15], (s[16] << 8) | s[17])
    return out


def model_pstat_cmd(slot: int, cfg: Dict[str, Any]) -> str:
    pstat = cfg.get("pstat")
    if pstat is None:
        pid, state, parent = 0, 0, 0
    else:
        pid, state, parent = pstat
    if state == 4:
        return "<defunct>"
    if parent == 0:
        return "[init]" if pid == 1 else "[idle]"
    pstat_path = cfg.get("pstat_path")
    if pstat_path:
        raw = pstat_path.encode("latin1")
        n = min(len(raw), 64)
        # pth[1..n] = bytes; pth[0] = n
        pth = bytearray(n + 1)
        pth[0] = n
        for i in range(n):
            pth[1 + i] = raw[i] | 0x80
        start = n
        while start > 0 and (pth[start] & 0x7F) != ord("/"):
            start -= 1
        out = "("
        i = (start + 1) & 0xFF
        # C loop `for (i = (unsigned char)(start + 1); i <= n && ...; ++i)`
        while i <= n:
            out += chr(pth[i] & 0x7F)
            i += 1
        return out + ")"
    return "?"


def model_netstat(argv: Sequence[str], cfg: Dict[str, Any]
                  ) -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
    exp_w = cfg_expected_wfiles(cfg)
    if cli_help(argv):
        return 0, b"", enc_text(NETSTAT_USAGE), exp_w
    tokens, errs, _ = scan_getopt(argv, "s")
    summary_only = False
    for ch, _arg in tokens:
        if ch == "?":
            return 1, b"", enc_text("".join(errs) + "usage: netstat [-s]\n"), exp_w
        if ch == "s":
            summary_only = True
    out: List[str] = []
    out.append("Network transport (SYS_NET / 6551 SSC coprocessor link):\n")
    ok5, val5 = net_op_result(cfg, 5)
    if not ok5:
        if val5 == 0xE1:
            out.append("  status: inactive (no SSC initialized via NETOP_INIT)\n")
        else:
            out.append("  status: unavailable (kernel error 0x%02X)\n" % val5)
    else:
        stats = cfg.get("net_stats")
        if stats is None:
            irqs = overruns = drops = holder = 0
        else:
            irqs, overruns, drops, holder = stats
        ok1, val1 = net_op_result(cfg, 1)
        avail = val1 if ok1 else 0
        out.append("  irqs: %d  rx_ring_avail: %d B  overruns: %d  drops: %d\n" %
                   (irqs, avail, overruns, drops))
        if holder:
            out.append("  line_lock: held by pid %d (%s)\n" %
                       (holder, model_pstat_cmd(holder, cfg)))
        else:
            out.append("  line_lock: free (idle)\n")
    out.append("\n")
    hw_err = cfg.get("kstat_hw_error")
    hw_raw = cfg.get("kstat_hw")
    if hw_err is not None or hw_raw is None:
        out.append("W5100 chip sockets: unknown (SYS_KSTAT op 3 unavailable)\n")
    else:
        hw = kstat_hw_fields(bytes(hw_raw))
        if not (hw["caps"] & 0x10):
            out.append("W5100 chip sockets: absent (no w5100.drv or chip at boot)\n")
        else:
            slot = -1
            for i, v in enumerate(hw["slots"]):
                if v == 2:
                    slot = i
                    break
            if slot < 1 or slot > 7:
                out.append("W5100 chip sockets: no chip found "
                           "(w5100.drv resident, no slot)\n")
            else:
                out.append("W5100 chip sockets (slot %d):\n" % slot)
                snap = bytes(72)
                w5100 = cfg.get("w5100")
                if w5100 is not None and w5100[0] == slot:
                    snap = bytes(w5100[1])
                    if len(snap) != 72:
                        raise Failure("bad w5100 snapshot fixture length")
                for s in range(4):
                    out.append(netstat_fmt_sock(s, snap[s * 18:(s + 1) * 18]) +
                               "\n")
    if not summary_only:
        out.append("\nLocal IPC (kernel ring pipes):\n")
        ks_err = cfg.get("kstat_sys_error")
        ks_raw = cfg.get("kstat_sys")
        if ks_err is not None or ks_raw is None:
            out.append("  SYS_KSTAT unavailable\n")
        else:
            ks = kstat_sys_fields(bytes(ks_raw))
            out.append("  active pipes: %d / %d  (reads: %d, writes: %d)\n" %
                       (ks["pipes_used"], ks["pipes_max"],
                        ks["pipe_reads"], ks["pipe_writes"]))
            out.append("  open files:   %d / %d  (spawns: %d, forks: %d)\n" %
                       (ks["oft_used"], ks["oft_max"],
                        ks["spawns"], ks["forks"]))
    return 0, enc_text("".join(out)), b"", exp_w


# ---------------------------------------------------------------------------
# ifconfig model
# ---------------------------------------------------------------------------
IFCONFIG_USAGE = "usage: ifconfig [sl0 <ip> [netmask <mask>] [mtu <n>]]\n"
IFCONFIG_INVALID = ("ifconfig: invalid address or MTU "
                    "(IPv4 dotted quad, MTU 240..576)\n")


def ifc_apply(c: Dict[str, int], args: Sequence[str]) -> int:
    if len(args) < 2:
        return 1
    ip = ip4_parse_dotted(args[1])
    if ip is None:
        return 2
    c["ip"] = ip
    i = 2
    while i < len(args):
        if args[i] == "netmask" and i + 1 < len(args):
            i += 1
            m = ip4_parse_dotted(args[i])
            if m is None:
                return 2
            c["mask"] = m
        elif args[i] == "mtu" and i + 1 < len(args):
            i += 1
            m = netd_udec(args[i])
            if m is None or m < 240 or m > 576:
                return 2
            c["mtu"] = m
        else:
            return 1
        i += 1
    return 0


def ifc_vjhc_pct(s: Dict[str, int]) -> int:
    total = (s["vj_compressed"] + s["vj_uncompressed"]) & 0xFFFFFFFF
    if total == 0:
        return 0
    return ((s["vj_compressed"] * 100) & 0xFFFFFFFF) // total


def ifc_format(c: Dict[str, int], s: Dict[str, int]) -> str:
    return (
        "sl0\n"
        "  inet %s  netmask %s\n"
        "  gateway %s  dns %s  mtu %u\n"
        "  RX packets %d  bytes %d\n"
        "  TX packets %d  bytes %d\n"
        "  CRC errors %d  oversize %d\n"
        "  VJHC compressed %d  uncompressed %d  (%u%%)\n"
        "  tap off\n" %
        (ip4_str(c["ip"]), ip4_str(c["mask"]), ip4_str(c["gw"]),
         ip4_str(c["dns"]), c["mtu"],
         s["rx_packets"], s["rx_bytes"],
         s["tx_packets"], s["tx_bytes"],
         s["crc_errors"], s["oversize"],
         s["vj_compressed"], s["vj_uncompressed"], ifc_vjhc_pct(s))
    )


def model_ifconfig(argv: Sequence[str], cfg: Dict[str, Any]
                   ) -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
    exp_w = cfg_expected_wfiles(cfg)
    c = netd_conf_default()
    n, text = cfg_read_file(cfg, "NETD.CONF", 1024)
    if n > 0:
        netd_conf_parse(text, c)
    st = netd_stat_zero()
    n, text = cfg_read_file(cfg, "NETD.STAT", 1024)
    if n > 0:
        netd_stat_parse(text, st)
    if len(argv) == 1:
        return 0, enc_text(ifc_format(c, st)), b"", exp_w
    if len(argv) >= 2 and argv[1] != "sl0":
        return 2, b"", enc_text("ifconfig: unknown interface %s\n" % argv[1]), exp_w
    rc = ifc_apply(c, argv[1:])
    if rc == 2:
        return 2, b"", enc_text(IFCONFIG_INVALID), exp_w
    if rc != 0:
        return 2, b"", enc_text(IFCONFIG_USAGE), exp_w
    data = netd_conf_format(c).encode("latin1")
    cfg_write_wfile(cfg, exp_w, "NETD.CONF", data)
    return 0, b"", b"", exp_w


# ---------------------------------------------------------------------------
# route model (route_core.h + sdk/maux/common/route.c + apps/maux/route.c)
# ---------------------------------------------------------------------------
ROUTE_USAGE = ("usage: route [-n] | route get <dest> | route show | "
               "route add default gw <ip>\n")
ROUTE_DEFAULT_TEXT = (
    "192.0.2.0/24 dev w5100 src 192.0.2.2\n"
    "198.51.100.0/24 dev cogs\n"
    "default dev w5100 via 192.0.2.1 metric 100 src 192.0.2.2\n"
)
RT_MAX = 32
RT_TOK_MAX = 24


def rt_space(c: str) -> bool:
    return c in " \t\r"


def rt_tok(text: str, end: int, pos: int, cap: int
           ) -> Tuple[int, int, Optional[str]]:
    i = pos
    n = 0
    out: List[str] = []
    while i < end and rt_space(text[i]):
        i += 1
    if i >= end or text[i] == "#":
        return 0, end, ""
    while i < end and not rt_space(text[i]):
        if text[i] == "#":
            i = end
            break
        if n + 1 >= cap:
            return -1, i, None
        out.append(text[i])
        n += 1
        i += 1
    return n, i, "".join(out)


def rt_udec(s: str) -> int:
    v = 0
    digits = 0
    for ch in s:
        if not ("0" <= ch <= "9"):
            return -1
        v = v * 10 + (ord(ch) - 48)
        if v > 255:
            return -1
        digits += 1
    return v if digits > 0 else -1


def rt_mask_from_prefix(prefix: int) -> int:
    if prefix <= 0:
        return 0
    if prefix >= 32:
        return 0xFFFFFFFF
    return (0xFFFFFFFF << (32 - prefix)) & 0xFFFFFFFF


def rt_prefix_from_mask(mask: int) -> int:
    seen_zero = False
    prefix = 0
    for i in range(32):
        bit = (mask >> (31 - i)) & 1
        if bit:
            if seen_zero:
                return -1
            prefix += 1
        else:
            seen_zero = True
    return prefix


def rt_parse(text: str, maxn: int = RT_MAX) -> List[Dict[str, Any]]:
    tab: List[Dict[str, Any]] = []
    i = 0
    n = len(text)
    while i < n and len(tab) < maxn:
        eol = i
        p = i
        ok = True
        while eol < n and text[eol] != "\n":
            eol += 1
        i = eol + 1
        r: Dict[str, Any] = {
            "dst": 0, "mask": 0, "gateway": 0, "src": 0,
            "prefix": 0, "iface": 0, "metric": 0, "has_src": 0,
            "ifname": "",
        }
        tl, p, tok = rt_tok(text, eol, p, RT_TOK_MAX)
        if tl <= 0 or tok is None:
            continue
        if tok == "default":
            r["dst"] = 0
            r["mask"] = 0
            r["prefix"] = 0
        else:
            slash = tok.find("/")
            dl = slash if slash >= 0 else len(tok)
            if dl < 1 or dl >= 16:
                continue
            dsts = tok[:dl]
            dst = ip4_parse_dotted(dsts)
            if dst is None:
                continue
            if slash >= 0:
                pfx = rt_udec(tok[slash + 1:])
                if pfx < 0 or pfx > 32:
                    continue
                r["prefix"] = pfx
                r["mask"] = rt_mask_from_prefix(pfx)
                r["dst"] = dst & r["mask"]
            else:
                r["prefix"] = 32
                r["mask"] = 0xFFFFFFFF
                r["dst"] = dst
        while ok:
            tl, p, tok = rt_tok(text, eol, p, RT_TOK_MAX)
            if tl == 0:
                break
            if tl < 0 or tok is None:
                ok = False
                break
            if tok == "dev":
                tl, p, tok = rt_tok(text, eol, p, RT_TOK_MAX)
                bit = 0
                if tl > 0 and tok is not None:
                    bit = {"w5100": 1, "cogs": 2, "sl0": 4}.get(tok, 0)
                if not bit:
                    ok = False
                    break
                r["iface"] = bit
                r["ifname"] = tok[:7]
            elif tok == "netmask":
                tl, p, m = rt_tok(text, eol, p, 16)
                if tl <= 0 or m is None:
                    ok = False
                    break
                mask = ip4_parse_dotted(m)
                if mask is None:
                    ok = False
                    break
                pfx = rt_prefix_from_mask(mask)
                if pfx < 0:
                    ok = False
                    break
                r["prefix"] = pfx
                r["mask"] = mask
                r["dst"] &= mask
            elif tok == "via":
                tl, p, v = rt_tok(text, eol, p, RT_TOK_MAX)
                if tl <= 0 or v is None:
                    ok = False
                    break
                gw = ip4_parse_dotted(v)
                if gw is None:
                    ok = False
                    break
                r["gateway"] = gw
            elif tok == "metric":
                tl, p, m = rt_tok(text, eol, p, RT_TOK_MAX)
                if tl <= 0 or m is None:
                    ok = False
                    break
                mv = rt_udec(m)
                if mv < 0:
                    ok = False
                    break
                r["metric"] = mv
            elif tok == "src":
                tl, p, s = rt_tok(text, eol, p, RT_TOK_MAX)
                if tl <= 0 or s is None:
                    ok = False
                    break
                sv = ip4_parse_dotted(s)
                if sv is None:
                    ok = False
                    break
                r["src"] = sv
                r["has_src"] = 1
            else:
                ok = False
        if not ok or not r["iface"]:
            continue
        tab.append(r)
    return tab


def rt_sl0_routes(text: str, tab: List[Dict[str, Any]], maxn: int = RT_MAX
                  ) -> List[Dict[str, Any]]:
    ip = mask = gw = 0
    have_ip = have_mask = have_gw = False
    i = 0
    n = len(text)
    while i < n:
        eol = i
        p = i
        while eol < n and text[eol] != "\n":
            eol += 1
        kl, p, key = rt_tok(text, eol, p, 16)
        vl = 0
        val = None
        if kl > 0:
            vl, p2, val = rt_tok(text, eol, p, 16)
        if kl > 0 and vl > 0 and key is not None and val is not None:
            if key == "ip":
                a = ip4_parse_dotted(val)
                if a is not None:
                    ip = a
                    have_ip = True
            elif key == "mask":
                a = ip4_parse_dotted(val)
                if a is not None:
                    mask = a
                    have_mask = True
            elif key == "gw":
                a = ip4_parse_dotted(val)
                if a is not None:
                    gw = a
                    have_gw = True
        i = eol + 1
    if len(tab) < maxn and have_ip and have_mask:
        pfx = rt_prefix_from_mask(mask)
        if pfx >= 0:
            tab.append({
                "dst": ip & mask, "mask": mask, "gateway": 0, "src": 0,
                "prefix": pfx, "iface": 4, "metric": 0, "has_src": 0,
                "ifname": "sl0",
            })
    if len(tab) < maxn and have_gw:
        tab.append({
            "dst": 0, "mask": 0, "gateway": gw, "src": 0,
            "prefix": 0, "iface": 4, "metric": 200, "has_src": 0,
            "ifname": "sl0",
        })
    return tab


def rt_ifaces_from_dmesg(data: bytes) -> int:
    wtag = b"Driver w5100: W5100 slot "
    ctag = b"Driver cogs: CoGS slot "
    mask = 0
    mw = mc = 0
    for byte in data:
        c = byte & 0x7F
        if mw == len(wtag):
            if 0x31 <= c <= 0x37:
                mask |= 1
            mw = 0
        elif c == wtag[mw]:
            mw += 1
        else:
            mw = 1 if c == wtag[0] else 0
        if mc == len(ctag):
            if 0x31 <= c <= 0x37:
                mask |= 2
            mc = 0
        elif c == ctag[mc]:
            mc += 1
        else:
            mc = 1 if c == ctag[0] else 0
    return mask


def maux_ifaces_up(cfg: Dict[str, Any]) -> int:
    mask = 0
    raw = cfg_read_raw(cfg, "DMESG", 512)
    if raw is not None and len(raw) > 0:
        mask |= rt_ifaces_from_dmesg(raw)
    if cfg_file_readable(cfg, "NETD.CONF"):
        mask |= 4
    return mask


def maux_route_table(cfg: Dict[str, Any]) -> List[Dict[str, Any]]:
    tab: List[Dict[str, Any]] = []
    n, text = cfg_read_file(cfg, "ROUTE.CONF", 1024)
    if n > 0:
        tab = rt_parse(text, RT_MAX)
    if len(tab) <= 0:
        tab = rt_parse(ROUTE_DEFAULT_TEXT, RT_MAX)
    if cfg_file_readable(cfg, "NETD.CONF"):
        sn, stext = cfg_read_file(cfg, "NETD.CONF", 1024)
        if sn > 0:
            tab = rt_sl0_routes(stext, tab, RT_MAX)
    return tab


def rt_lookup(tab: Sequence[Dict[str, Any]], ifaces: int, dst: int
              ) -> Tuple[int, Optional[Dict[str, Any]]]:
    best = -1
    for i, r in enumerate(tab):
        if not (r["iface"] & ifaces):
            continue
        if (dst & r["mask"]) != r["dst"]:
            continue
        if best < 0 or r["prefix"] > tab[best]["prefix"] or (
                r["prefix"] == tab[best]["prefix"] and
                r["metric"] < tab[best]["metric"]):
            best = i
    if best >= 0:
        return 0, tab[best]
    chips = ifaces & 3
    if chips != 0 and (chips & (chips - 1)) == 0:
        name = "w5100" if chips == 1 else "cogs"
        return 1, {
            "dst": 0, "mask": 0, "gateway": 0, "src": 0,
            "prefix": 0, "iface": chips, "metric": 255, "has_src": 0,
            "ifname": name,
        }
    return -1, None


def rt_format_table(tab: Sequence[Dict[str, Any]], ifaces: int
                    ) -> Optional[str]:
    out = ("Kernel IP routing table\n"
           "Destination     Gateway         Genmask         Flags Metric Iface\n")
    for r in tab:
        if not (r["iface"] & ifaces):
            continue
        out += "%s  %s  %s%s%d  %s\n" % (
            ip4_str(r["dst"]), ip4_str(r["gateway"]), ip4_str(r["mask"]),
            "  UG  " if r["gateway"] else "  U   ",
            r["metric"], r["ifname"])
        if len(out.encode("latin1")) + 1 > 2048:
            return None
    if len(out.encode("latin1")) + 1 > 2048:
        return None
    return out


def rt_format_get(dst: int, r: Dict[str, Any]) -> Optional[str]:
    out = ip4_str(dst)
    if r["gateway"]:
        out += " via " + ip4_str(r["gateway"])
    out += " dev " + r["ifname"]
    if r["has_src"]:
        out += " src " + ip4_str(r["src"])
    out += " metric %d\n" % r["metric"]
    if len(out.encode("latin1")) + 1 > 128:
        return None
    return out


def model_route(argv: Sequence[str], cfg: Dict[str, Any]
                ) -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
    exp_w = cfg_expected_wfiles(cfg)
    if cli_help(argv):
        return 0, b"", enc_text(ROUTE_USAGE), exp_w
    conf = netd_conf_default()
    n, text = cfg_read_file(cfg, "NETD.CONF", 512)
    if n > 0:
        netd_conf_parse(text, conf)
    argc = len(argv)

    def dump_table() -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
        tab = maux_route_table(cfg)
        txt = rt_format_table(tab, maux_ifaces_up(cfg))
        if txt is None:
            return 1, b"", enc_text("route: table too large\n"), exp_w
        return 0, enc_text(txt), b"", exp_w

    def route_get(arg: str) -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
        dst = ip4_parse_dotted(arg)
        if dst is None:
            return (2, b"",
                    enc_text("route: %s: not a dotted-quad address\n" % arg),
                    exp_w)
        tab = maux_route_table(cfg)
        if not tab:
            return 1, b"", enc_text("route: no route to %s\n" % arg), exp_w
        rc, rt = rt_lookup(tab, maux_ifaces_up(cfg), dst)
        if rc < 0 or rt is None:
            return 1, b"", enc_text("route: no route to %s\n" % arg), exp_w
        line = rt_format_get(dst, rt)
        if line is None:
            return 1, b"", enc_text("route: cannot format the route\n"), exp_w
        return 0, enc_text(line), b"", exp_w

    if argc == 1 or (argc == 2 and argv[1] == "-n"):
        return dump_table()
    if argc == 3 and argv[1] == "get":
        return route_get(argv[2])
    if argc == 2 and argv[1] == "show":
        net = (conf["ip"] & conf["mask"]) & 0xFFFFFFFF
        # The shipped maux mini-stdio printf ignores %-15s field widths, so
        # the binary prints single-space-separated columns (verified bytes).
        s = ("Kernel IP routing table (sl0)\n"
             "Destination     Gateway         Genmask         Iface\n")
        s += "%s %s %s %s\n" % (
            ip4_str(net), "*", ip4_str(conf["mask"]), "sl0")
        s += "%s %s %s %s\n" % (
            "0.0.0.0", ip4_str(conf["gw"]), "0.0.0.0", "sl0")
        return 0, enc_text(s), b"", exp_w
    if (argc == 5 and argv[1] == "add" and argv[2] == "default" and
            argv[3] == "gw"):
        gw = ip4_parse_dotted(argv[4])
        if gw is None:
            return 2, b"", enc_text("route: invalid gateway address\n"), exp_w
        conf["gw"] = gw
        data = netd_conf_format(conf).encode("latin1")
        cfg_write_wfile(cfg, exp_w, "NETD.CONF", data)
        return 0, b"", b"", exp_w
    return 2, b"", enc_text(ROUTE_USAGE), exp_w


# ---------------------------------------------------------------------------
# ping model (ping_fmt.h + ping.c + netd_ipc.h + ssc_slot.h + ksock/net_ping)
# ---------------------------------------------------------------------------
PING_USAGE = (
    "usage: ping [-c count] [-p port] [-i ticks] [-I | -T] [-S] host\n"
    "  host:      real ICMP echo (the chip when present, else netd/gateway)\n"
    "  host:port: TCP-connect reachability probe\n"
    "  -I: force ICMP echo via netd (needs a bare IPv4 address)\n"
    "  -T: force the TCP-connect probe (default port 80; the chip when present)\n"
    "  -S: use the serial a2netgw line explicitly (default: refused when\n"
    "      getty holds the serial console)\n"
    "  -h/--help: show this help and exit 0\n"
)
PING_MODE_GATEWAY = 0
PING_MODE_ICMP = 1
PING_MODE_CHIP = 2
PING_MODE_CHIP_ICMP = 3
PING_MODE_ERR_USAGE = -1
PING_SERIAL_OK = 0
PING_SERIAL_HELD = 1
PING_SERIAL_CHIP = 2


def ping_is_ipv4(s: str) -> bool:
    if not s:
        return False
    i = 0
    for g in range(4):
        if i >= len(s) or not ("0" <= s[i] <= "9"):
            return False
        v = 0
        digits = 0
        while i < len(s) and "0" <= s[i] <= "9":
            v = v * 10 + (ord(s[i]) - 48)
            if v > 255:
                return False
            digits += 1
            i += 1
        if digits == 0 or digits > 3:
            return False
        if g < 3:
            if i >= len(s) or s[i] != ".":
                return False
            i += 1
    return i == len(s)


def ping_host_is_ipv4(host: str, port_opt: Optional[str]) -> bool:
    if port_opt is not None:
        return ping_is_ipv4(host)
    colon = host.rfind(":")
    if colon < 0:
        return ping_is_ipv4(host)
    if colon == 0 or colon >= 64:
        return False
    return ping_is_ipv4(host[:colon])


def ping_build_target(host: str, port_opt: Optional[str], force_tcp: bool,
                      cap: int = 80) -> Optional[str]:
    if not host:
        return None
    colon = host.rfind(":")
    port = 0
    have_port = False
    if colon >= 0:
        hlen = colon
        if colon == len(host) - 1 or port_opt is not None:
            return None
        v, end = c_strtol_dec(host[colon + 1:])
        if end != len(host) - colon - 1 or v < 1 or v > 65535:
            return None
        port = v
        have_port = True
    else:
        hlen = len(host)
        if port_opt is not None:
            v, end = c_strtol_dec(port_opt)
            if end != len(port_opt) or v < 1 or v > 65535:
                return None
            port = v
            have_port = True
    if hlen == 0 or hlen >= 64:
        return None
    hbuf = host[:hlen]
    for ch in hbuf:
        c = ord(ch)
        if c <= 0x20 or c == 0x7F:
            return None
    if not have_port:
        if not force_tcp:
            if hlen + 1 > cap:
                return None
            return hbuf
        port = 80
        have_port = True
    pbuf = str(port)
    if hlen + 1 + len(pbuf) + 1 > cap:
        return None
    return hbuf + ":" + pbuf


def ping_parse_chip_target(spec: str) -> Optional[Tuple[bytes, int]]:
    i = 0
    octets = []
    for g in range(4):
        v = 0
        digits = 0
        while i < len(spec) and "0" <= spec[i] <= "9":
            v = v * 10 + (ord(spec[i]) - 48)
            i += 1
            digits += 1
            if digits > 3 or v > 255:
                return None
        if digits == 0:
            return None
        octets.append(v)
        if g < 3:
            if i >= len(spec) or spec[i] != ".":
                return None
            i += 1
    if i >= len(spec) or spec[i] != ":":
        return None
    i += 1
    if i >= len(spec) or not ("1" <= spec[i] <= "9"):
        return None
    v = 0
    while i < len(spec) and "0" <= spec[i] <= "9":
        v = v * 10 + (ord(spec[i]) - 48)
        i += 1
        if v > 65535:
            return None
    if i != len(spec):
        return None
    return bytes(octets), v


def ping_pick_mode(force_icmp: int, force_tcp: int, explicit_port: int,
                   is_ip: int, netd_present: int, chip_present: int,
                   serial_requested: int) -> int:
    if force_icmp and (force_tcp or serial_requested):
        return PING_MODE_ERR_USAGE
    if force_icmp:
        return PING_MODE_ICMP
    if serial_requested:
        return PING_MODE_GATEWAY
    if explicit_port or force_tcp:
        return PING_MODE_CHIP if (is_ip and chip_present) else PING_MODE_GATEWAY
    if chip_present:
        return PING_MODE_CHIP_ICMP
    if netd_present and is_ip:
        return PING_MODE_ICMP
    return PING_MODE_GATEWAY


def ping_serial_block(chip: int, held: int, serial: int) -> int:
    if serial:
        return PING_SERIAL_OK
    if held:
        return PING_SERIAL_HELD
    if chip:
        return PING_SERIAL_CHIP
    return PING_SERIAL_OK


def ping_refusal(reason: int, host: str) -> str:
    s = "ping: %s: " % (host if host else "target")
    if reason == PING_SERIAL_HELD:
        s += ("getty is holding the serial console (ttya0 in polled mode); "
              "use a host:port chip probe, or -S to ask for the serial gateway")
    elif reason == PING_SERIAL_CHIP:
        s += ("a network chip is present; the serial gateway needs -S "
              "(chip targets are host:port)")
    else:
        s += "probe transport refused"
    return s + "\n"


def ping_eq_ci(a: str, b: str) -> bool:
    return a.lower() == b.lower()


def ping_tok(text: str, eol: int, pos: int, cap: int
             ) -> Tuple[int, int]:
    i = pos
    n = 0
    while i < eol and text[i] in " \t\r":
        i += 1
    if i >= eol or text[i] == "#":
        return 0, eol
    tok = []
    while i < eol and text[i] not in " \t\r":
        if len(tok) + 1 < cap:
            tok.append(text[i])
        i += 1
    return len(tok), i


def ping_tok_str(text: str, eol: int, pos: int, cap: int
                 ) -> Tuple[str, int]:
    i = pos
    tok = []
    while i < eol and text[i] in " \t\r":
        i += 1
    if i >= eol or text[i] == "#":
        return "", eol
    while i < eol and text[i] not in " \t\r":
        if len(tok) + 1 < cap:
            tok.append(text[i])
        i += 1
    return "".join(tok), i


def ping_chip_present(cfg: Dict[str, Any]) -> bool:
    data = cfg_raw_all(cfg, "DMESG")
    if data is None:
        return False
    tag = b"Driver w5100: W5100 slot "
    matched = 0
    for byte in data:
        c = byte & 0x7F
        if matched == len(tag):
            return 0x31 <= c <= 0x37
        if c == tag[matched]:
            matched += 1
        else:
            matched = 1 if c == tag[0] else 0
    return False


def ssc_line_held(cfg: Dict[str, Any]) -> bool:
    pokes = cfg.get("pokes") or {}
    ram: Dict[int, int] = {}
    for addr, data in pokes.items():
        for i, b in enumerate(bytes(data)):
            ram[(int(addr) + i) & 0xFFFF] = b

    def at(addr: int) -> int:
        return ram.get(addr & 0xFFFF, 0)

    def present(slot: int) -> bool:
        if slot < 1 or slot > 7 or slot == 3:
            return False
        base = 0xC000 + (slot << 8)
        return (at(base + 0x05) == 0x38 and at(base + 0x07) == 0x18 and
                at(base + 0x0B) == 0x01 and at(base + 0x0C) == 0x31)

    found = 0
    for slot in (2, 1, 4, 5, 6, 7):
        if present(slot):
            found = slot
            break
    if not found:
        return False
    regs = 0xC088 + (found << 4)
    cmd = at(regs + 2)
    return bool(cmd & 0x01) and bool(cmd & 0x02)


def ping_icmp_match(pkt: bytes, pid_: int, seq: int) -> bool:
    if len(pkt) < 28 or pkt[9] != 1:
        return False
    hl = (pkt[0] & 0x0F) * 4
    if hl < 20 or hl + 8 > len(pkt):
        return False
    if pkt[hl] != 0 or pkt[hl + 1] != 0:
        return False
    if ((pkt[hl + 4] << 8) | pkt[hl + 5]) != (pid_ & 0xFFFF):
        return False
    return ((pkt[hl + 6] << 8) | pkt[hl + 7]) == (seq & 0xFFFF)


def ping_checksum(buf: bytes) -> int:
    total = 0
    i = 0
    while i + 1 < len(buf):
        total += (buf[i] << 8) | buf[i + 1]
        i += 2
    if i < len(buf):
        total += buf[i] << 8
    while total & 0xFFFF0000:
        total = (total & 0xFFFF) + (total >> 16)
    total &= 0xFFFF
    return (~total) & 0xFFFF


def ping_icmp_match_msg(msg: bytes, pid_: int, seq: int) -> bool:
    if len(msg) < 8:
        return False
    if msg[0] != 0 or msg[1] != 0:
        return False
    if ping_checksum(msg) != 0:
        return False
    if ((msg[4] << 8) | msg[5]) != (pid_ & 0xFFFF):
        return False
    return ((msg[6] << 8) | msg[7]) == (seq & 0xFFFF)


def ping_icmp_rx_valid(pkt: bytes, pid_: int, seq: int) -> bool:
    if len(pkt) < 8:
        return False
    if (pkt[0] & 0xF0) == 0x40:
        if len(pkt) < 28 or pkt[9] != 1:
            return False
        hl = (pkt[0] & 0x0F) * 4
        if hl < 20 or hl + 8 > len(pkt):
            return False
        return ping_icmp_match_msg(pkt[hl:], pid_, seq)
    return ping_icmp_match_msg(pkt, pid_, seq)


def netd_tap_read_recent(data: Optional[bytes], cap: int = 512) -> bytes:
    if data is None or cap < 2:
        return b""
    buf = bytearray()
    have = 0
    dropped = False
    pos = 0
    while pos < len(data):
        chunk = data[pos:pos + 256]
        pos += len(chunk)
        n = len(chunk)
        if n >= cap - 1:
            keep = cap - 1
            if keep > n:
                keep = n
            buf = bytearray(chunk[n - keep:])
            have = keep
            dropped = True
            continue
        if have + n > cap - 1:
            drop = have + n - (cap - 1)
            del buf[:drop]
            have -= drop
            dropped = True
        buf[have:have + n] = chunk
        have += n
    if dropped:
        i = 0
        while i < have and buf[i] != 0x0A:
            i += 1
        if i < have:
            del buf[:i + 1]
            have -= i + 1
        else:
            buf = bytearray()
            have = 0
    return bytes(buf[:have])


def netd_hex_decode_n(s: bytes, cap: int = 512) -> Optional[bytes]:
    out = bytearray()
    hi = -1
    for b in s:
        if b == 0:
            break
        if b in (0x20, 0x09, 0x0D, 0x0A):
            continue
        if 0x30 <= b <= 0x39:
            v = b - 0x30
        elif 0x61 <= b <= 0x66:
            v = b - 0x61 + 10
        elif 0x41 <= b <= 0x46:
            v = b - 0x41 + 10
        else:
            return None
        if hi < 0:
            hi = v
        else:
            if len(out) >= cap:
                return None
            out.append((hi << 4) | v)
            hi = -1
    if hi >= 0:
        return None
    return bytes(out)


def netd_tap_next(text: bytes, off: int) -> Tuple[int, int, Optional[bytes], int]:
    """Returns (status, tx, pkt, new_off): status 1 pkt, 0 eof, -1 bad."""
    n = len(text)
    while off < n:
        start = off
        eol = start
        i = start
        while eol < n and text[eol] != 0x0A:
            eol += 1
        off = eol + 1
        while i < eol and text[i] in (0x20, 0x09, 0x0D):
            i += 1
        if i + 2 > eol:
            continue
        if text[i] == ord("R") and text[i + 1] == ord("X"):
            tx = 0
            dirlen = 2
        elif text[i] == ord("T") and text[i + 1] == ord("X"):
            tx = 1
            dirlen = 2
        else:
            return -1, 0, None, off
        i += dirlen
        while i < eol and text[i] in (0x20, 0x09):
            i += 1
        hl = eol - i
        if hl >= 1600:
            hl = 1599
        pkt = netd_hex_decode_n(text[i:i + hl], 512)
        if pkt is None:
            return -1, 0, None, off
        return 1, tx, pkt, off
    return 0, 0, None, off


def model_ping_resolve_chip(host: str, cfg: Dict[str, Any],
                            tick: Any) -> Optional[bytes]:
    a = ip4_parse_dotted(host)
    if a is not None:
        return ip4_bytes(a)
    data = cfg_raw_all(cfg, "HOSTS")
    if data is not None:
        n = min(len(data), 511)
        text = data[:n].decode("latin1")
        pos = 0
        while pos < n:
            eol = pos
            while eol < n and text[eol] != "\n":
                eol += 1
            p = pos
            tok, p = ping_tok_str(text, eol, p, 64)
            ha = ip4_parse_dotted(tok) if tok else None
            if ha is not None:
                while True:
                    tok, p = ping_tok_str(text, eol, p, 64)
                    if not tok:
                        break
                    if ping_eq_ci(tok, host):
                        return ip4_bytes(ha)
            pos = eol + 1
    data = cfg_raw_all(cfg, "RESOLV")
    if data is None:
        return None
    n = min(len(data), 255)
    text = data[:n].decode("latin1")
    pos = 0
    ns = None
    while pos < n and ns is None:
        eol = pos
        while eol < n and text[eol] != "\n":
            eol += 1
        p = pos
        tok, p = ping_tok_str(text, eol, p, 64)
        if tok and ping_eq_ci(tok, "nameserver"):
            tok2, p = ping_tok_str(text, eol, p, 64)
            a2 = ip4_parse_dotted(tok2) if tok2 else None
            if a2 is not None:
                ns = ip4_bytes(a2)
        pos = eol + 1
    if ns is None:
        return None
    # DNS query would follow; deterministic fixtures here do not provide a
    # chip DNS answer, so the resolution fails after the query exchange.
    now = tick()
    pidv = cfg.get("bank_id", 1) & 0xFF
    _id = (now ^ (pidv << 8) ^ (now >> 7)) & 0xFFFF
    ok, val = net_op_result(cfg, 7)
    if not ok:
        return None
    fd = val
    t = tick()
    deadline = t + 240
    while True:
        ready = tick_poll(cfg, fd, 1 << fd)
        if ready <= 0:
            now = tick()
            if now < deadline:
                continue
            break
        break
    return None


def tick_poll(cfg: Dict[str, Any], sock_fd: int, mask: int) -> int:
    ready = int(cfg.get("poll_ready", 0)) & mask
    sock_data = cfg.get("sock_read")
    sock_pos = cfg.get("_sock_pos", 0)
    sock_len = len(sock_data) if sock_data is not None else 0
    if sock_fd >= 0 and sock_fd < 8 and (ready & (1 << sock_fd)) and \
            sock_pos >= sock_len:
        ready &= ~(1 << sock_fd)
    return ready


def model_ping(argv: Sequence[str], cfg: Dict[str, Any]
               ) -> Tuple[int, bytes, bytes, Dict[str, bytes]]:
    exp_w = cfg_expected_wfiles(cfg)
    host: Optional[str] = None
    port_opt: Optional[str] = None
    count = 4
    interval = 60
    force_icmp = force_tcp = serial = 0
    i = 1
    argc = len(argv)
    while i < argc:
        a = argv[i]
        if a in ("-h", "--help"):
            return 0, enc_text(PING_USAGE), b"", exp_w
        elif a == "-c" and i + 1 < argc:
            i += 1
            count = c_atol(argv[i])
        elif a == "-p" and i + 1 < argc:
            i += 1
            port_opt = argv[i]
        elif a == "-i" and i + 1 < argc:
            i += 1
            interval = c_atol(argv[i])
        elif a == "-I":
            force_icmp = 1
        elif a == "-T":
            force_tcp = 1
        elif a == "-S":
            serial = 1
        elif a.startswith("-") and len(a) >= 2:
            return 2, b"", enc_text(PING_USAGE), exp_w
        elif host is None:
            host = a
        else:
            return 2, b"", enc_text(PING_USAGE), exp_w
        i += 1
    if host is None:
        return 2, b"", enc_text(PING_USAGE), exp_w
    if count < 1 or count > 1000 or interval < 0 or interval > 600:
        return 2, b"", enc_text(PING_USAGE), exp_w
    env = cfg.get("env") or {}
    serial = 1 if (serial or env.get("MAUX_NET_BACKEND") == "netd") else 0
    has_port = (port_opt is not None) or (":" in host)
    is_ip = ping_host_is_ipv4(host, port_opt)
    chip = 1 if ping_chip_present(cfg) else 0
    held = 1 if ssc_line_held(cfg) else 0
    netd = 1 if cfg_file_readable(cfg, "NETD.CONF") else 0
    mode = ping_pick_mode(force_icmp, force_tcp, 1 if has_port else 0,
                          is_ip, netd, chip, serial)
    if mode == PING_MODE_ERR_USAGE:
        return 2, b"", enc_text(PING_USAGE), exp_w
    if force_icmp and port_opt is not None:
        return 2, b"", enc_text(
            "ping: -p is a TCP-gateway option (ICMP has no ports)\n"), exp_w
    if mode == PING_MODE_ICMP and not ping_is_ipv4(host):
        return 2, b"", enc_text(
            "ping: -I needs an IPv4 address (the gateway resolves names)\n"), exp_w
    if mode == PING_MODE_GATEWAY:
        reason = ping_serial_block(chip, held, serial)
        if reason != PING_SERIAL_OK:
            return 2, b"", enc_text(ping_refusal(reason, host)), exp_w
    target = ping_build_target(host, port_opt, bool(force_tcp), 80)
    if target is None:
        return 2, b"", enc_text("ping: bad target '%s'\n" % host), exp_w
    chip_ip: Optional[bytes] = None
    chip_port = 0
    if mode == PING_MODE_CHIP:
        parsed = ping_parse_chip_target(target)
        if parsed is None:
            return 2, b"", enc_text(
                "ping: %s: not a chip target\n" % target), exp_w
        chip_ip, chip_port = parsed
    # mutable model state for tick/socket fixtures
    st = {"tick": 0, "sock_pos": 0, "sock_fd": -1}
    tick_step = int(cfg.get("tick_step", 1))
    pid = int(cfg.get("bank_id", 1)) & 0xFF

    def tick() -> int:
        st["tick"] = (st["tick"] + tick_step) & 0xFFFFFFFF
        return st["tick"]

    icmp_ip: Optional[bytes] = None
    icmp_fd = -1
    if mode == PING_MODE_CHIP_ICMP:
        icmp_ip = model_ping_resolve_chip(host, cfg, tick)
        if icmp_ip is None:
            return 2, b"", enc_text(
                "ping: %s: cannot resolve (no chip DNS answer)\n" % host), exp_w
        ok7, val7 = net_op_result(cfg, 7)
        if not ok7:
            return 2, b"", enc_text(
                "ping: no IPRAW socket on the chip (%d)\n" %
                os_errno(val7)), exp_w
        icmp_fd = val7
        st["sock_fd"] = icmp_fd
    out: List[str] = []
    err: List[str] = []

    def poll(mask: int) -> int:
        ready = int(cfg.get("poll_ready", 0)) & mask
        fd = st["sock_fd"]
        sock_data = cfg.get("sock_read") or b""
        if 0 <= fd < 8 and (ready & (1 << fd)) and \
                st["sock_pos"] >= len(sock_data):
            ready &= ~(1 << fd)
        return ready

    def ping_icmp_once(ip: str, idv: int, seq: int, wait_ticks: int) -> int:
        dst = ip4_parse_dotted(ip)
        if dst is None:
            return -1
        req = ("ping %s %u %u\n" % (ip, idv, seq)).encode("latin1")
        if not cfg_write_ok(cfg, "NETD.REQ"):
            return -1
        cfg_write_wfile(cfg, exp_w, "NETD.REQ", req)
        t0 = tick()
        wt = wait_ticks
        if wt < 1800:
            wt = 1800
        deadline = (t0 + wt) & 0xFFFFFFFF
        while True:
            tap = netd_tap_read_recent(cfg_raw_all(cfg, "NETD.TAP"), 512)
            if tap:
                off = 0
                while True:
                    status, tx, pkt, off = netd_tap_next(tap, off)
                    if status != 1 or pkt is None:
                        break
                    if tx:
                        continue
                    if ping_icmp_match(pkt, idv, seq):
                        now = tick()
                        return ((now - t0) * 1000) // 60
            now = tick()
            if now >= deadline:
                break
            poll(0)
        err.append("ping: no reply for seq=%u within %ld ticks\n" %
                   (seq, wt))
        return -1

    def ping_chip_icmp_once(fd: int, idv: int, seq: int) -> int:
        t0 = tick()
        deadline = (t0 + 1800) & 0xFFFFFFFF
        sock_data = cfg.get("sock_read") or b""
        while True:
            ready = poll((1 << fd) & 0xFF)
            if ready <= 0:
                now = tick()
                if now < deadline:
                    continue
                break
            rem = len(sock_data) - st["sock_pos"]
            rlen = min(rem, 192) if rem > 0 else 0
            if rlen > 0:
                pkt = sock_data[st["sock_pos"]:st["sock_pos"] + rlen]
                st["sock_pos"] += rlen
            else:
                pkt = b""
            if rlen <= 0:
                continue
            if not ping_icmp_rx_valid(pkt, idv, seq):
                continue
            now = tick()
            return ((now - t0) * 1000) // 60
        return -1

    def net_ping_chip(ip: bytes, port: int, timeout: int
                      ) -> Tuple[int, int, int]:
        ok7, val7 = net_op_result(cfg, 7)
        if not ok7:
            return -1, 0, os_errno(val7)
        fd = val7 & 0xFF
        st["sock_fd"] = fd
        t0 = tick()
        while True:
            ok8, val8 = net_op_result(cfg, 8)
            if not ok8:
                return -1, 0, os_errno(val8)
            sval = val8 & 0xFF
            if sval & 0x08:
                return -1, 0, (110 if (sval & 0x20) else 111)
            if sval & 0x10:
                now = tick()
                return 0, ((now - t0) * 1000) // 60, 0
            now = tick()
            if timeout and ((now - t0) & 0xFFFFFFFF) >= timeout:
                return -1, 0, 110
            poll(0)

    tx = rx = 0
    min_ms = 0xFFFF
    max_ms = 0
    sum_ms = 0
    header_printed = False
    nprobes = int(count)
    for probe in range(1, nprobes + 1):
        okprobe = False
        rtt = 0
        has_ip = False
        from_s = target
        if mode == PING_MODE_ICMP:
            now = tick()
            idv = (now ^ (pid << 8) ^ (probe * 7919)) & 0xFFFF
            ms = ping_icmp_once(host, idv, probe, interval)
            if ms >= 0:
                okprobe = True
                rtt = ms
            from_s = host
        elif mode == PING_MODE_CHIP_ICMP:
            now = tick()
            idv = (now ^ (pid << 8) ^ (probe * 7919)) & 0xFFFF
            ms = ping_chip_icmp_once(icmp_fd, idv, probe)
            if ms >= 0:
                okprobe = True
                rtt = ms
            has_ip = True
            assert icmp_ip is not None
            from_s = ip4_str(ip4_parse_bytes(icmp_ip) or 0)
        elif mode == PING_MODE_CHIP:
            assert chip_ip is not None
            rc, crtt, errno = net_ping_chip(chip_ip, chip_port, 1800)
            if rc < 0 and errno in (19, 38):
                err.append("ping: no socket driver for the chip\n")
                return 2, enc_text("".join(out)), enc_text("".join(err)), exp_w
            if rc == 0:
                okprobe = True
                rtt = crtt
            from_s = target
        else:
            okprobe = False
            from_s = target
        if not header_printed:
            if has_ip and from_s != host:
                out.append("PING %s (%s)\n" % (host, from_s))
            else:
                out.append("PING %s\n" % host)
            header_printed = True
        if okprobe:
            tx += 1
            rx += 1
            sum_ms = (sum_ms + rtt) & 0xFFFFFFFFFFFFFFFF
            if rtt < min_ms:
                min_ms = rtt
            if rtt > max_ms:
                max_ms = rtt
            out.append("64 bytes: seq=%d time=%d ms\n" % (probe, rtt))
        else:
            tx += 1
            out.append("Request timeout for seq=%d\n" % probe)
        if probe < nprobes:
            # maux_poll(0, clock() + interval)
            tick()
            poll(0)
    if rx == 0:
        mn = 0
        avg = 0
    else:
        mn = min_ms
        avg = sum_ms // rx
    loss = 0 if tx == 0 else (100 * (tx - rx)) // tx
    out.append("%d packets transmitted, %d received, %d%% packet loss\n" %
               (tx, rx, loss))
    out.append("rtt min/avg/max = %d/%d/%d ms\n" % (mn, avg, max_ms))
    return (0 if rx > 0 else 1), enc_text("".join(out)), \
        enc_text("".join(err)), exp_w


MODELS = {
    "netstat": model_netstat,
    "ping": model_ping,
    "ifconfig": model_ifconfig,
    "route": model_route,
}


# ---------------------------------------------------------------------------
# host runner / staging
# ---------------------------------------------------------------------------
def run_cmd(argv: Sequence[str], timeout: int = 120,
            env: Optional[Dict[str, str]] = None,
            allow_fail: bool = False) -> subprocess.CompletedProcess:
    try:
        p = subprocess.run([str(a) for a in argv], capture_output=True,
                           timeout=timeout, env=env)
    except subprocess.TimeoutExpired:
        raise Failure("command timed out: %s" % " ".join(map(str, argv)))
    if p.returncode != 0 and not allow_fail:
        raise SetupError("command failed rc=%d: %s\n%s" %
                         (p.returncode, " ".join(map(str, argv)),
                          p.stderr.decode("utf-8", "replace")[-2000:]))
    return p


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        raise SetupError("go toolchain not found on PATH")
    a2m.parent.mkdir(parents=True, exist_ok=True)
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    run_cmd([go, "build", "-o", str(a2m), "./cmd/a2minix"], env=env,
            timeout=300)
    return a2m


def find_card(explicit: Optional[str]) -> Optional[Path]:
    if explicit:
        p = Path(explicit)
        if not p.is_file() or p.stat().st_size == 0:
            raise SetupError("--card missing/empty: %s" % p)
        return p
    envp = os.environ.get("A2_3188_HDV")
    if envp:
        p = Path(envp)
        if p.is_file() and p.stat().st_size > 0:
            return p
        raise SetupError("A2_3188_HDV missing/empty: %s" % p)
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p
    return None


def extract_bins(card: Path, work: Path) -> Dict[str, Path]:
    a2m = ensure_a2minix()
    bdir = work / "shipped"
    bdir.mkdir(parents=True, exist_ok=True)
    bins: Dict[str, Path] = {}
    for tool in TOOLS:
        p = run_cmd([str(a2m), "cat", str(card), "/bin/" + tool],
                    allow_fail=True)
        if p.returncode != 0 or not p.stdout:
            raise SetupError("cannot extract /bin/%s from %s (rc=%d): %s" %
                             (tool, card, p.returncode,
                              p.stderr.decode("utf-8", "replace")[:300]))
        dst = bdir / tool
        dst.write_bytes(p.stdout)
        bins[tool] = dst
    return bins


def verify_binaries(bins: Dict[str, Path], where: str) -> None:
    for tool in TOOLS:
        p = bins.get(tool)
        if p is None or not p.is_file():
            raise Failure("missing shipped binary %s (%s)" % (tool, where))
        data = p.read_bytes()
        want_size, want_sha = EXPECTED[tool]
        sha = hashlib.sha256(data).hexdigest()
        if len(data) != want_size or sha != want_sha:
            raise Failure(
                "%s binary provenance mismatch (%s): size=%d want=%d "
                "sha256=%s want=%s" %
                (tool, where, len(data), want_size, sha, want_sha))
        print("ok   /bin/%s size=%d sha256=%s (%s)" %
              (tool, len(data), sha, where))


def compile_harness(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        raise SetupError("gcc not found on PATH")
    src = ROOT / HARNESS_REL
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src" / "vrEmu6502.c"
    if not src.is_file():
        raise SetupError("harness source missing: %s" % src)
    if not vr.is_file():
        raise SetupError("vrEmu6502 source missing: %s" % vr)
    sim = work / "cmdsim"
    p = run_cmd([
        gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(vr.parent), "-o", str(sim), str(src), str(vr),
    ], allow_fail=True)
    if p.returncode != 0:
        raise SetupError("cmdsim compile failed:\n%s" %
                         p.stderr.decode("utf-8", "replace")[-3000:])
    return sim


class RunResult:
    def __init__(self, rc: int, out: bytes, err: bytes, log: str,
                 events: List[str], wfiles: Dict[str, bytes]):
        self.rc = rc
        self.out = out
        self.err = err
        self.log = log
        self.events = events
        self.wfiles = wfiles


class Guest:
    def __init__(self, bins: Dict[str, Path], sim: Path, work: Path):
        self.bins = bins
        self.sim = sim
        self.work = work
        self.runs = 0
        self.current_case = ""

    def run(self, tool: str, argv: Sequence[str], *,
            files: Optional[Dict[str, bytes]] = None,
            wfiles: Optional[Dict[str, bytes]] = None,
            env: Optional[Dict[str, str]] = None,
            pokes: Optional[Dict[int, bytes]] = None,
            bank_id: Optional[int] = None,
            tick_step: Optional[int] = None,
            poll_ready: Optional[int] = None,
            net_ops: Optional[Dict[int, int]] = None,
            net_errors: Optional[Dict[int, int]] = None,
            net_stats: Optional[Tuple[int, int, int, int]] = None,
            net_avail: Optional[int] = None,
            pstat: Optional[Tuple[int, int, int]] = None,
            pstat_path: Optional[str] = None,
            kstat_sys: Optional[bytes] = None,
            kstat_sys_error: Optional[int] = None,
            kstat_hw: Optional[bytes] = None,
            kstat_hw_error: Optional[int] = None,
            w5100: Optional[Tuple[int, bytes]] = None,
            sock_read: Optional[bytes] = None,
            open_errors: Optional[Dict[str, int]] = None,
            create_errors: Optional[Dict[str, int]] = None,
            want_log: bool = False,
            cycle_limit: int = 120000000) -> RunResult:
        self.runs += 1
        rd = self.work / ("run_%05d" % self.runs)
        rd.mkdir(parents=True, exist_ok=True)
        opts: List[str] = []
        for a in argv:
            opts += ["--arg", a]
        files = files or {}
        wfiles = wfiles or {}
        check(len(files) + len(wfiles) <= 16,
              "too many fixture files for cmdsim")
        for n, data in files.items():
            pth = rd / ("f_%s.bin" % n.replace("/", "_"))
            pth.write_bytes(data)
            opts += ["--rfile", "%s=%s" % (n, pth)]
        wpaths: Dict[str, Path] = {}
        for n, data in wfiles.items():
            pth = rd / ("w_%s.bin" % n.replace("/", "_"))
            pth.write_bytes(data)
            wpaths[n] = pth
            opts += ["--wfile", "%s=%s" % (n, pth)]
        for k, v in (env or {}).items():
            opts += ["--env", "%s=%s" % (k, v)]
        for addr, data in sorted((pokes or {}).items()):
            opts += ["--poke", "0x%X:%s" % (addr, data.hex())]
        if bank_id is not None:
            opts += ["--bank-id", str(bank_id)]
        if tick_step is not None:
            opts += ["--tick-step", str(tick_step)]
        if poll_ready is not None:
            opts += ["--poll-ready", str(poll_ready)]
        for op, ret in sorted((net_ops or {}).items()):
            opts += ["--net-op", "%d:%d" % (op, ret)]
        for op, code in sorted((net_errors or {}).items()):
            opts += ["--net-error", "%d:%d" % (op, code)]
        if net_stats is not None:
            opts += ["--net-stats", "%d:%d:%d:%d" % net_stats]
        if net_avail is not None:
            opts += ["--net-avail", str(net_avail)]
        if pstat is not None:
            opts += ["--pstat", "%d:%d:%d" % pstat]
        if pstat_path is not None:
            opts += ["--pstat-path", pstat_path]
        if kstat_sys is not None:
            opts += ["--kstat-sys", kstat_sys.hex()]
        if kstat_sys_error is not None:
            opts += ["--kstat-sys-error", str(kstat_sys_error)]
        if kstat_hw is not None:
            opts += ["--kstat-hw", kstat_hw.hex()]
        if kstat_hw_error is not None:
            opts += ["--kstat-hw-error", str(kstat_hw_error)]
        if w5100 is not None:
            opts += ["--w5100", "%d:%s" % (w5100[0], w5100[1].hex())]
        if sock_read is not None:
            opts += ["--sock-read", sock_read.hex()]
        for name, code in sorted((open_errors or {}).items()):
            opts += ["--open-error", "%s:%d" % (name, code)]
        for name, code in sorted((create_errors or {}).items()):
            opts += ["--create-error", "%s:%d" % (name, code)]
        logp = rd / "log.txt"
        if want_log:
            opts += ["--log", str(logp)]
        outp = rd / "out.bin"
        errp = rd / "err.bin"
        cmd = [str(self.sim), str(self.bins[tool]), "-", str(outp),
               str(errp), str(cycle_limit)] + opts
        p = subprocess.run(cmd, capture_output=True, timeout=180)
        if b"unimplemented syscall" in p.stderr:
            raise Failure("harness hit unimplemented syscall: %s" %
                          p.stderr.decode("utf-8", "replace")[-500:])
        log = logp.read_text(errors="replace") if logp.is_file() else ""
        events = [ln for ln in log.splitlines() if ln.strip()]
        if p.returncode == 125:
            raise SetupError("cmdsim harness failure (%s): %s" %
                             (self.current_case,
                              p.stderr.decode("utf-8", "replace")[-1000:]))
        if p.returncode == 124:
            raise Failure("guest timeout (%s): %s" %
                          (self.current_case,
                           p.stderr.decode("utf-8", "replace")))
        out = outp.read_bytes() if outp.is_file() else b""
        err = errp.read_bytes() if errp.is_file() else b""
        wout = {n: pth.read_bytes() for n, pth in wpaths.items()}
        return RunResult(p.returncode, out, err, log, events, wout)


def expect(res: RunResult, *, rc: int, out: Optional[bytes] = None,
           err: Optional[bytes] = None, what: str = "") -> RunResult:
    eq_int(res.rc, rc, (what + " rc").strip())
    if out is not None:
        eq_bytes(res.out, out, (what + " stdout").strip())
    if err is not None:
        eq_bytes(res.err, err, (what + " stderr").strip())
    return res


def expect_model(g: Guest, tool: str, argv: Sequence[str],
                 cfg: Optional[Dict[str, Any]] = None,
                 what: str = "") -> RunResult:
    cfg = dict(cfg or {})
    run_kw = {k: v for k, v in cfg.items() if not k.startswith("_")}
    r = g.run(tool, argv, **run_kw)
    mrc, mout, merr, mw = MODELS[tool](argv, cfg)
    label = ("%s [%s] %r" % (what, tool, list(argv))).strip()
    expect(r, rc=mrc, out=mout, err=merr, what=label)
    if r.wfiles != mw:
        for k in sorted(set(r.wfiles) | set(mw)):
            got = r.wfiles.get(k, b"<absent>")
            want = mw.get(k, b"<absent>")
            if got != want:
                raise Failure("%s wfile %s mismatch:\n  got  %s\n  want %s" %
                              (label, k, fmt_bytes(got), fmt_bytes(want)))
    return r


# ---------------------------------------------------------------------------
# fixture builders
# ---------------------------------------------------------------------------
def snap_sock(mr=0, sr=0, port=0, peer: Optional[bytes] = None,
              peer_port=0) -> bytes:
    s = bytearray(18)
    s[0] = mr
    s[3] = sr
    s[4] = (port >> 8) & 0xFF
    s[5] = port & 0xFF
    if peer is not None:
        s[12:16] = peer
        s[16] = (peer_port >> 8) & 0xFF
        s[17] = peer_port & 0xFF
    return bytes(s)


def w5100_hex(socks: Sequence[bytes]) -> bytes:
    out = bytearray()
    for s in range(4):
        raw = bytes(socks[s]) if s < len(socks) else bytes(18)
        if len(raw) != 18:
            raise Failure("w5100 snap must be 18 bytes")
        out += raw
    return bytes(out)


def hw_record(caps=0x10, slots: Optional[Dict[int, int]] = None) -> bytes:
    b = bytearray(16)
    b[0] = 1
    b[1] = caps
    b[3] = 16
    b[4] = 2
    b[5] = 1
    for slot, cls in (slots or {}).items():
        b[8 + slot] = cls
    return bytes(b)


def sys_record(**kw: int) -> bytes:
    defaults = {
        "ticks": 0, "idle_ticks": 0, "kern_ticks": 0, "switches": 0,
        "syscalls": 0, "mli_reads": 0, "mli_writes": 0,
        "pipe_reads": 0, "pipe_writes": 0, "spawns": 0, "forks": 0,
        "timer_mode": 2, "banks_total": 16, "banks_free": 8,
        "banks_lazy": 0, "pool_total": 0, "pool_free": 0,
        "oft_used": 0, "oft_max": 16, "pipes_used": 0, "pipes_max": 8,
    }
    defaults.update(kw)
    keys = ["ticks", "idle_ticks", "kern_ticks", "switches", "syscalls",
            "mli_reads", "mli_writes", "pipe_reads", "pipe_writes",
            "spawns", "forks", "timer_mode", "banks_total", "banks_free",
            "banks_lazy", "pool_total", "pool_free", "oft_used", "oft_max",
            "pipes_used", "pipes_max"]
    return struct.pack("<9I2H10B", *[defaults[k] for k in keys])


def dmesg_tag(kind: str, slot_digit: str) -> bytes:
    if kind == "w5100":
        tag = b"Driver w5100: W5100 slot "
    else:
        tag = b"Driver cogs: CoGS slot "
    return b"boot ... " + tag + slot_digit.encode("ascii") + b" ...\n"


def icmp_packet(src_ip: str, dst_ip: str, typ: int, code: int,
                ident: int, seq: int, payload: bytes = b"") -> bytes:
    msg = bytearray(8 + len(payload))
    msg[0] = typ
    msg[1] = code
    msg[4] = (ident >> 8) & 0xFF
    msg[5] = ident & 0xFF
    msg[6] = (seq >> 8) & 0xFF
    msg[7] = seq & 0xFF
    msg[8:] = payload
    ck = ping_checksum(bytes(msg))
    msg[2] = (ck >> 8) & 0xFF
    msg[3] = ck & 0xFF
    src = ip4_bytes(ip4_parse_dotted(src_ip) or 0)
    dst = ip4_bytes(ip4_parse_dotted(dst_ip) or 0)
    total = 20 + len(msg)
    ip = bytearray(20)
    ip[0] = 0x45
    ip[2] = (total >> 8) & 0xFF
    ip[3] = total & 0xFF
    ip[8] = 64
    ip[9] = 1
    ip[12:16] = src
    ip[16:20] = dst
    return bytes(ip) + bytes(msg)


def tap_line(pkt: bytes, direction: str = "RX") -> bytes:
    return direction.encode("ascii") + b" " + pkt.hex().encode("ascii") + b"\n"


def icmp_id(tickval: int, seq: int, pid: int = 1) -> int:
    return (tickval ^ ((pid & 0xFF) << 8) ^ (seq * 7919)) & 0xFFFF


def ssc_pokes(cmd: int = 0x03, slot: int = 2) -> Dict[int, bytes]:
    base = 0xC000 + (slot << 8)
    regs = 0xC088 + (slot << 4)
    return {
        base + 0x05: bytes([0x38]),
        base + 0x07: bytes([0x18]),
        base + 0x0B: bytes([0x01]),
        base + 0x0C: bytes([0x31]),
        regs + 2: bytes([cmd]),
    }


# ---------------------------------------------------------------------------
# test cases
# ---------------------------------------------------------------------------
CASES: List[Tuple[str, str, Any]] = []


def case(name: str, tool: str):
    def deco(fn):
        CASES.append((name, tool, fn))
        return fn
    return deco


@case("netstat_cli_getopt_and_help", "netstat")
def netstat_cli(g: Guest) -> None:
    usage = enc_text(NETSTAT_USAGE)
    err_usage1 = enc_text("usage: netstat [-s]\n")
    for argv in (
        ["netstat", "-h"],
        ["netstat", "--help"],
        ["netstat", "-s", "-h"],
        ["netstat", "-x", "-h"],
        ["netstat", "--", "-h"] if False else ["netstat", "-h", "operand"],
    ):
        expect_model(g, "netstat", argv, what="netstat help")
    # -- stops cli_help; getopt also stops at -- and the body runs
    cfg = dict(net_stats=(0, 0, 0, 0), net_avail=0,
               kstat_hw=hw_record(caps=0),
               kstat_sys=sys_record())
    expect_model(g, "netstat", ["netstat", "--", "-h"], cfg=cfg,
                 what="netstat -- -h runs body")
    expect_model(g, "netstat", ["netstat", "-s", "--", "-h"], cfg=cfg,
                 what="netstat -s -- -h summary only")
    expect_model(g, "netstat", ["netstat", "-"], cfg=cfg,
                 what="netstat lone dash ignored")
    expect_model(g, "netstat", ["netstat", "operand"], cfg=cfg,
                 what="netstat operand ignored")
    expect_model(g, "netstat", ["netstat", "-ss"], cfg=cfg,
                 what="netstat -ss cluster")
    expect_model(g, "netstat", ["netstat", "-x"], cfg=cfg,
                 what="netstat -x illegal")
    expect_model(g, "netstat", ["netstat", "-sx"], cfg=cfg,
                 what="netstat -sx illegal after s")
    expect_model(g, "netstat", ["netstat", "-sh"], cfg=cfg,
                 what="netstat -sh illegal h")
    expect_model(g, "netstat", ["netstat", "-hs"], cfg=cfg,
                 what="netstat -hs illegal h")
    r = g.run("netstat", ["netstat", "-x"], **cfg)
    expect(r, rc=1, out=b"",
           err=enc_text("netstat: illegal option -- x\n" + "usage: netstat [-s]\n"),
           what="netstat -x exact stderr")
    check(usage != err_usage1, "sanity usage")


@case("netstat_transport_ipc_and_chips", "netstat")
def netstat_body(g: Guest) -> None:
    # SYS_NET stats error branches
    for code in (0xE1, 0x45, 0x2F):
        cfg = dict(net_errors={5: code},
                   kstat_hw_error=0xE2, kstat_sys_error=0xE2)
        expect_model(g, "netstat", ["netstat"], cfg=cfg,
                     what="netstat stats error 0x%02X" % code)
    # success with avail failure (op1 error), holder free
    cfg = dict(net_stats=(65535, 7, 9, 0), net_errors={1: 0x45},
               kstat_hw=hw_record(caps=0x10, slots={3: 2}),
               kstat_sys=sys_record(pipe_reads=123456, pipe_writes=4294967295,
                                    pipes_used=2, pipes_max=7, oft_used=4,
                                    oft_max=16, spawns=513, forks=65535))
    cfg["w5100"] = (3, w5100_hex([
        snap_sock(1, 0x00, 23),
        snap_sock(1, 0x17, 23, bytes([10, 42, 0, 1]), 52031),
        snap_sock(2, 0x22, 7777, bytes([192, 0, 2, 2]), 53),
        snap_sock(4, 0x42, 0, bytes([1, 2, 3, 4]), 9),
    ]))
    expect_model(g, "netstat", ["netstat"], cfg=cfg,
                 what="netstat full success + w5100 table")
    # all socket statuses and fallback paths
    cfg = dict(net_stats=(1, 2, 3, 1), net_avail=42,
               pstat=(1, 2, 0),
               kstat_hw=hw_record(caps=0x10, slots={1: 2}),
               kstat_sys=sys_record(pipes_used=0, pipes_max=8),
               w5100=(1, w5100_hex([
                   snap_sock(1, 0x13, 23),
                   snap_sock(1, 0x14, 0),
                   snap_sock(1, 0x15, 0, bytes([203, 0, 113, 1]), 1),
                   snap_sock(5, 0x5F, 0),
               ])))
    expect_model(g, "netstat", ["netstat"], cfg=cfg,
                 what="netstat holder init + socket variants")
    # holder command variants: idle, defunct, path tag, ?
    variants = [
        (dict(pstat=(2, 1, 0)), "idle"),
        (dict(pstat=(7, 4, 9)), "defunct"),
        (dict(pstat=(7, 1, 9), pstat_path="/bin/netd"), "path tag netd"),
        (dict(pstat=(7, 1, 9), pstat_path="/mnt/MINIX/var/run/pppnetd"), "path tag pppnetd"),
        (dict(pstat=(7, 1, 9)), "no path tag"),
        (dict(pstat=(7, 1, 9), pstat_path="noslash"), "path tag no slash"),
    ]
    for extra, label in variants:
        cfg = dict(net_stats=(0, 0, 0, 7), net_avail=1,
                   kstat_hw=hw_record(caps=0), kstat_sys=sys_record())
        cfg.update(extra)
        expect_model(g, "netstat", ["netstat"], cfg=cfg,
                     what="netstat holder " + label)
    # max valid pstat slot (63); netstat's holder>63 path would leave its
    # cmd[32] buffer unwritten on failure, so it is not used as an oracle.
    cfg = dict(net_stats=(0, 0, 0, 63), net_avail=0,
               pstat=(63, 1, 9),
               kstat_hw_error=0x45, kstat_sys_error=0x45)
    expect_model(g, "netstat", ["netstat"], cfg=cfg,
                 what="netstat holder slot 63")
    # chip absent / no slot / snapshot fallback / summary
    for label, hw in (
        ("op3 unavailable", None),
        ("no cap w5100", hw_record(caps=0x01)),
        ("slot zero/index0", hw_record(caps=0x10, slots={0: 2})),
        ("slot 3", hw_record(caps=0x10, slots={3: 2})),
        ("slot 7", hw_record(caps=0x10, slots={1: 2, 7: 2})),
    ):
        cfg = dict(net_stats=(0, 0, 0, 0), net_avail=3,
                   kstat_sys=sys_record(pipe_reads=5, pipe_writes=6,
                                        pipes_used=1, pipes_max=4,
                                        oft_used=2, oft_max=8,
                                        spawns=3, forks=4))
        if hw is None:
            cfg["kstat_hw_error"] = 0xE2
        else:
            cfg["kstat_hw"] = hw
        if hw is not None:
            cfg["w5100"] = (3, w5100_hex([
                snap_sock(1, 0x17, 80, bytes([0, 0, 0, 0]), 0),
                snap_sock(1, 0x1C, 23, bytes([192, 0, 2, 9]), 4444),
                snap_sock(3, 0x32, 0, bytes([192, 0, 2, 9]), 1234),
                snap_sock(1, 0x77, 23),
            ]))
        expect_model(g, "netstat", ["netstat"], cfg=cfg,
                     what="netstat chip " + label)
    # summary only and IPC unavailable
    cfg = dict(net_stats=(9, 8, 7, 0), net_avail=0,
               kstat_hw=hw_record(caps=0x10, slots={2: 2}),
               kstat_sys_error=0x45)
    cfg["w5100"] = (2, w5100_hex([snap_sock(0, 0), snap_sock(1, 0x13, 1),
                                  snap_sock(2, 0x22, 2), snap_sock(1, 0x1B, 3, bytes([1, 1, 1, 1]), 4)]))
    expect_model(g, "netstat", ["netstat", "-s"], cfg=cfg,
                 what="netstat -s skips IPC")
    expect_model(g, "netstat", ["netstat"], cfg=cfg,
                 what="netstat IPC unavailable")
    cfg2 = dict(cfg)
    cfg2["kstat_sys"] = sys_record()
    cfg2.pop("kstat_sys_error")
    expect_model(g, "netstat", ["netstat"], cfg=cfg2,
                 what="netstat IPC success")
    # Exhaustive SR/MR formatting matrix across four sockets per run.
    groups = [
        [snap_sock(1, 0x00, 23),
         snap_sock(1, 0x13, 0),
         snap_sock(1, 0x13, 23),
         snap_sock(2, 0x14, 0)],
        [snap_sock(1, 0x14, 23),
         snap_sock(1, 0x15, 0),
         snap_sock(1, 0x15, 80, bytes([10, 0, 0, 5]), 1),
         snap_sock(1, 0x16, 23, bytes([10, 0, 0, 6]), 2)],
        [snap_sock(1, 0x17, 443, bytes([10, 0, 0, 7]), 65535),
         snap_sock(1, 0x18, 0),
         snap_sock(1, 0x1A, 0),
         snap_sock(1, 0x1B, 0, bytes([10, 0, 0, 8]), 3)],
        [snap_sock(1, 0x1C, 0),
         snap_sock(1, 0x1D, 0),
         snap_sock(2, 0x22, 0),
         snap_sock(2, 0x22, 53, bytes([10, 0, 0, 9]), 5353)],
        [snap_sock(3, 0x32, 0),
         snap_sock(3, 0x32, 1),
         snap_sock(4, 0x42, 0),
         snap_sock(5, 0x5F, 0)],
        [snap_sock(4, 0x77, 23, bytes([1, 2, 3, 4]), 5),
         snap_sock(0, 0x13, 0),
         snap_sock(15, 0x14, 7),
         snap_sock(9, 0x15, 1, bytes([0, 0, 0, 1]), 0)],
    ]
    for idx, socks in enumerate(groups):
        cfg3 = dict(net_stats=(0, 0, 0, 0), net_avail=0,
                    kstat_hw=hw_record(caps=0x10, slots={3: 2}),
                    kstat_sys=sys_record(),
                    w5100=(3, w5100_hex(socks)))
        expect_model(g, "netstat", ["netstat", "-s"], cfg=cfg3,
                     what="netstat SR matrix group %d" % idx)


@case("ifconfig_display_and_validation", "ifconfig")
def ifconfig_display(g: Guest) -> None:
    expect_model(g, "ifconfig", ["ifconfig"], cfg={}, what="ifconfig defaults")
    conf = ("# comment\n"
            "  ip 203.0.113.44\n"
            "mask 255.255.0.0\r\n"
            "gw 203.0.113.1  # trailing is parsed as value\n"
            "dns 8.8.8.8\n"
            "mtu 1500\n"
            "ip 300.1.1.1\n"
            "unknown value\n"
            "mtu 240\n")
    stat = ("rx_packets 4294967295\n"
            "tx_packets 10\ntx_bytes 123456\n"
            "rx_bytes 999999\n"
            "crc_errors 3\noversize 4\n"
            "vj_compressed 2\n"
            "vj_uncompressed 1\n"
            "rx_packets notnum\n"
            "bogus 5\n")
    cfg = dict(files={"NETD.CONF": conf.encode("latin1"),
                      "NETD.STAT": stat.encode("latin1")})
    expect_model(g, "ifconfig", ["ifconfig"], cfg=cfg,
                 what="ifconfig parsed conf/stat")
    # VJHC 0/4/1/3 and large wrap edge
    for comp, uncomp, label in (
        (0, 0, "zero total"), (0, 5, "zero compressed"),
        (1, 3, "25pct"), (2, 1, "66pct"), (3, 1, "75pct"),
        (1, 2, "33pct"), (4294967295, 1, "wrap"),
    ):
        st = netd_stat_zero()
        st["vj_compressed"] = comp
        st["vj_uncompressed"] = uncomp
        st["rx_packets"] = 77
        text = "".join("%s %d\n" % (k, st[k]) for k in (
            "rx_packets", "tx_packets", "rx_bytes", "tx_bytes",
            "crc_errors", "oversize", "vj_compressed", "vj_uncompressed"))
        cfg = dict(files={"NETD.STAT": text.encode("latin1")})
        expect_model(g, "ifconfig", ["ifconfig"], cfg=cfg,
                     what="ifconfig VJHC " + label)
    # unknown interface and CLI error matrix
    for argv, label in (
        (["ifconfig", "sl1"], "unknown interface"),
        (["ifconfig", "-h"], "unknown -h"),
        (["ifconfig", "--help"], "unknown --help"),
        (["ifconfig", ""], "unknown empty"),
        (["ifconfig", "sl0"], "missing ip"),
        (["ifconfig", "sl0", "1.2.3"], "bad ip short"),
        (["ifconfig", "sl0", "1.2.3.256"], "bad ip range"),
        (["ifconfig", "sl0", "01.002.3.4"], "leading zeros accepted"),
        (["ifconfig", "sl0", "1.2.3.4", "netmask"], "missing netmask"),
        (["ifconfig", "sl0", "1.2.3.4", "netmask", "255.0.255.0"],
         "non-contiguous netmask still valid dotted"),
        (["ifconfig", "sl0", "1.2.3.4", "netmask", "255.0.0"],
         "bad netmask"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu"], "missing mtu"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "239"], "mtu low"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "577"], "mtu high"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "abc"], "mtu alpha"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "+576"], "mtu plus"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "240"], "mtu 240"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "576"], "mtu 576"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "1000"], "mtu 1000"),
        (["ifconfig", "sl0", "1.2.3.4", "bogus"], "unknown keyword"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "500", "extra"],
         "trailing extra usage"),
        (["ifconfig", "sl0", "1.2.3.4", "netmask", "255.255.255.0",
          "mtu", "240"], "valid all"),
        (["ifconfig", "sl0", "198.51.100.9", "mtu", "576", "netmask",
          "255.255.0.0", "mtu", "241"], "duplicate last wins"),
    ):
        expect_model(g, "ifconfig", argv, cfg={}, what="ifconfig " + label)


@case("ifconfig_apply_writes_netd_conf", "ifconfig")
def ifconfig_apply(g: Guest) -> None:
    initial = ("# old\nip 198.51.100.9\nmask 255.255.0.0\ngw 198.51.100.1\n"
               "dns 9.9.9.9\nmtu 300\n").encode("latin1")
    cfg = dict(wfiles={"NETD.CONF": initial})
    expect_model(g, "ifconfig",
                 ["ifconfig", "sl0", "203.0.113.7", "netmask",
                  "255.255.255.0"], cfg=cfg, what="ifconfig partial update")
    expect_model(g, "ifconfig",
                 ["ifconfig", "sl0", "198.51.100.2", "netmask",
                  "255.0.0.0", "mtu", "512"], cfg=cfg,
                 what="ifconfig full update")
    r = g.run("ifconfig", ["ifconfig", "sl0", "198.51.100.3"], wfiles={
        "NETD.CONF": initial})
    want = (b"# netd.conf -- written by ifconfig/route (A2-663)\n"
            b"ip 198.51.100.3\nmask 255.255.0.0\ngw 198.51.100.1\ndns 9.9.9.9\n"
            b"mtu 300\n")
    expect(r, rc=0, out=b"", err=b"", what="ifconfig write only")
    eq_bytes(r.wfiles["NETD.CONF"], want, "ifconfig conf bytes")
    # invalid value does not write; sizes shrink test proves truncation
    expect_model(g, "ifconfig", ["ifconfig", "sl0", "1.2.3.4", "mtu", "239"],
                 cfg=cfg, what="ifconfig invalid no write")
    # open error leaves file unchanged and still exits 0
    cfg_err = dict(wfiles={"NETD.CONF": initial},
                   open_errors={"NETD.CONF": 0x45})
    expect_model(g, "ifconfig", ["ifconfig", "sl0", "198.51.100.3"],
                 cfg=cfg_err, what="ifconfig open error silent rc0")
    # usage/invalid paths must leave an existing netd.conf untouched
    for argv, label in (
        (["ifconfig", "sl0"], "usage missing ip"),
        (["ifconfig", "sl1", "1.2.3.4"], "unknown interface"),
        (["ifconfig", "sl0", "1.2.3.4", "mtu", "239"], "bad mtu"),
        (["ifconfig", "sl0", "bad", "mtu", "300"], "bad ip"),
    ):
        expect_model(g, "ifconfig", argv, cfg=cfg, what="ifconfig no-write " + label)


@case("route_table_parser_ifaces_and_display", "route")
def route_table(g: Guest) -> None:
    # help and usage matrix
    for argv, label in (
        (["route", "-h"], "help -h"), (["route", "--help"], "help --help"),
        (["route", "-n", "--help"], "help after -n"),
        (["route", "get", "--help"], "get --help not help"),
        (["route", "--"], "lone -- usage"),
        (["route", "bogus"], "bogus usage"),
        (["route", "-n", "extra"], "extra usage"),
        (["route", "get"], "get missing"),
        (["route", "get", "1.2.3.4", "extra"], "get extra"),
        (["route", "show", "extra"], "show extra"),
        (["route", "add", "default", "gw"], "add missing"),
        (["route", "add", "default", "gw", "1.2.3.4", "extra"], "add extra"),
    ):
        expect_model(g, "route", argv, cfg={}, what="route " + label)
    # default table with no interfaces; with iface sets; -n same
    for label, files in (
        ("no ifaces", {}),
        ("w5100 only", {"DMESG": dmesg_tag("w5100", "3")}),
        ("cogs only", {"DMESG": dmesg_tag("cogs", "6")}),
        ("both chips", {"DMESG": dmesg_tag("w5100", "3") +
                                  dmesg_tag("cogs", "6")}),
        ("high-bit tag", {"DMESG": bytes((b | 0x80) for b in dmesg_tag("w5100", "4"))}),
        ("bad slot", {"DMESG": dmesg_tag("w5100", "9")}),
        ("tag after buffer cap", {"DMESG": b"x" * 505 + dmesg_tag("w5100", "3")}),
        ("sl0 readable empty", {"NETD.CONF": b""}),
    ):
        cfg = dict(files=files)
        expect_model(g, "route", ["route"], cfg=cfg, what="route table " + label)
        if label in ("w5100 only", "both chips"):
            expect_model(g, "route", ["route", "-n"], cfg=cfg,
                         what="route -n " + label)
    # sl0 synthesis from netd+.conf defaults (uses defaults, no file content)
    cfg = dict(files={"NETD.CONF": b""},
               wfiles={"NETD.CONF": b""})
    # readable empty conf adds only SL0 bit, no sl0 routes
    expect_model(g, "route", ["route"], cfg=dict(files={"NETD.CONF": b""}),
                 what="route sl0 readable no routes")
    cfg = dict(files={"NETD.CONF": b"ip 198.51.100.9\nmask 255.255.0.0\n"
                                   b"gw 198.51.100.1\nmtu 576\n",
                      "DMESG": dmesg_tag("w5100", "3")})
    expect_model(g, "route", ["route"], cfg=cfg,
                 what="route sl0 routes + w5100")
    # custom route.conf parsing and display spacing
    conf = (
        "# header comment\n\n"
        "198.51.100.0/8 dev w5100\n"
        "198.51.100.55/12 dev cogs # masked to 198.51.100.0\n"
        "172.16.0.0 netmask 255.240.0.0 dev sl0 metric 5\n"
        "203.0.113.7 dev cogs\n"
        "default dev w5100 via 198.51.100.1 metric 100 src 198.51.100.2\n"
        "default dev cogs via 203.0.113.1 metric 50\n"
        "198.51.100.0/33 dev w5100\n"
        "198.51.100.0/8 dev eth0\n"
        "198.51.100.0/8\n"
        "default dev w5100 foo\n"
        "198.51.100.1 netmask 255.0.255.0 dev w5100\n"
        "198.51.100.0/8\tdev\tw5100\n"
        "1.2.3.4/32 dev w5100 metric 255 src 9.9.9.9\n"
        "0.0.0.0/0 dev cogs metric 1\n"
        "default#comment dev w5100\n"
    ).encode("latin1")
    cfg = dict(files={"ROUTE.CONF": conf,
                      "DMESG": dmesg_tag("w5100", "3") +
                               dmesg_tag("cogs", "6")})
    expect_model(g, "route", ["route"], cfg=cfg,
                 what="route custom route.conf")
    expect_model(g, "route", ["route", "-n"], cfg=cfg,
                 what="route custom -n")
    # cap at 32 routes
    many = "".join("%d.0.0.0/8 dev w5100\n" % i for i in range(1, 35))
    cfg = dict(files={"ROUTE.CONF": many.encode("latin1"),
                      "DMESG": dmesg_tag("w5100", "3")})
    expect_model(g, "route", ["route"], cfg=cfg, what="route cap 32")
    # route.conf present but all malformed -> default table
    cfg = dict(files={"ROUTE.CONF": b"bogus\n198.51.100.0/8 dev eth0\n",
                      "DMESG": dmesg_tag("cogs", "6")})
    expect_model(g, "route", ["route"], cfg=cfg,
                 what="route malformed falls back default")


@case("route_get_show_and_add", "route")
def route_get_show_add(g: Guest) -> None:
    conf = (
        "198.51.100.0/24 dev w5100 src 198.51.100.2\n"
        "198.51.100.0/28 dev cogs metric 5\n"
        "198.51.100.0/28 dev w5100 metric 1\n"
        "198.51.100.5/32 dev cogs metric 9\n"
        "default dev w5100 via 198.51.100.1 metric 100 src 198.51.100.2\n"
        "default dev cogs via 198.51.100.254 metric 50\n"
    ).encode("latin1")
    cfg = dict(files={"ROUTE.CONF": conf,
                      "DMESG": dmesg_tag("w5100", "3") +
                               dmesg_tag("cogs", "6")})
    for dst, label in (
        ("198.51.100.5", "host /32"),
        ("198.51.100.6", "tie lowest metric"),
        ("198.51.100.200", "longest /24"),
        ("8.8.8.8", "default tie metric"),
        ("bad", "bad address"),
        ("10.42.0.1.2", "bad address extra"),
        ("10.42.0.256", "bad address range"),
    ):
        expect_model(g, "route", ["route", "get", dst], cfg=cfg,
                     what="route get " + label)
    # single-chip fallback when no route matches
    for kind, slot in (("w5100", "3"), ("cogs", "6")):
        empty_conf = "198.51.100.0/24 dev sl0\n"
        cfg2 = dict(files={"ROUTE.CONF": empty_conf.encode("latin1"),
                           "DMESG": dmesg_tag(kind, slot)})
        expect_model(g, "route", ["route", "get", "8.8.8.8"], cfg=cfg2,
                     what="route get fallback " + kind)
    # no chip interface -> no route rc1
    cfg_none = dict(files={"ROUTE.CONF": b"198.51.100.0/24 dev sl0\n"})
    expect_model(g, "route", ["route", "get", "8.8.8.8"], cfg=cfg_none,
                 what="route get no route")
    # two chips mismatch -> no route
    cfg_two = dict(files={"ROUTE.CONF": b"198.51.100.0/24 dev sl0\n",
                          "DMESG": dmesg_tag("w5100", "3") +
                                   dmesg_tag("cogs", "6")})
    expect_model(g, "route", ["route", "get", "8.8.8.8"], cfg=cfg_two,
                 what="route get two chips no route")
    # sl0 synthesized routes from netd.conf
    cfg_sl0 = dict(files={
        "NETD.CONF": b"ip 198.51.100.2\nmask 255.255.255.0\n"
                     b"gw 198.51.100.1\nmtu 576\n",
        "ROUTE.CONF": b"default dev w5100 via 198.51.100.1 metric 100\n",
        "DMESG": dmesg_tag("w5100", "3"),
    })
    for dst, label in (("198.51.100.9", "sl0 /24"), ("8.8.8.8", "sl0 default")):
        expect_model(g, "route", ["route", "get", dst], cfg=cfg_sl0,
                     what="route get " + label)
    # route show default and parsed conf
    expect_model(g, "route", ["route", "show"], cfg={},
                 what="route show defaults")
    cfg_show = dict(files={"NETD.CONF": (
        "ip 203.0.113.77\nmask 255.255.255.0\n"
        "gw 203.0.113.1\ndns 1.1.1.1\nmtu 300\n").encode("latin1")})
    expect_model(g, "route", ["route", "show"], cfg=cfg_show,
                 what="route show parsed")
    # route add default gw success and invalid
    initial = ("# old\nip 198.51.100.9\nmask 255.255.0.0\ngw 198.51.100.1\n"
               "dns 9.9.9.9\nmtu 300\n").encode("latin1")
    cfg_add = dict(wfiles={"NETD.CONF": initial})
    expect_model(g, "route", ["route", "add", "default", "gw", "203.0.113.1"],
                 cfg=cfg_add, what="route add gw success")
    r = g.run("route", ["route", "add", "default", "gw", "203.0.113.1"],
              wfiles={"NETD.CONF": initial})
    want = (b"# netd.conf -- written by ifconfig/route (A2-663)\n"
            b"ip 198.51.100.9\nmask 255.255.0.0\ngw 203.0.113.1\n"
            b"dns 9.9.9.9\nmtu 300\n")
    expect(r, rc=0, out=b"", err=b"", what="route add write only")
    eq_bytes(r.wfiles["NETD.CONF"], want, "route add conf bytes")
    for bad in ("1.2.3", "1.2.3.256", "x", "", "01.02.03.004"):
        expect_model(g, "route", ["route", "add", "default", "gw", bad],
                     cfg=cfg_add, what="route add gw invalid %r" % bad)
    # add open error is silently ignored but still rc 0; bytes unchanged
    cfg_add_err = dict(wfiles={"NETD.CONF": initial},
                       open_errors={"NETD.CONF": 0x45})
    expect_model(g, "route", ["route", "add", "default", "gw",
                              "203.0.113.1"], cfg=cfg_add_err,
                 what="route add open error silent rc0")
    # leading-zero dotted quad accepted by route get, canonicalized in output
    expect_model(g, "route", ["route", "get", "010.042.000.005"],
                 cfg=cfg, what="route get leading zeros")
    expect_model(g, "route", ["route", "get", ""],
                 cfg=cfg, what="route get empty arg")


@case("ping_cli_usage_and_targets", "ping")
def ping_cli(g: Guest) -> None:
    usage = enc_text(PING_USAGE)
    for argv, rc, err in (
        (["ping", "-h"], 0, b""),
        (["ping", "--help"], 0, b""),
        (["ping", "-h", "host"], 0, b""),
        (["ping", "host", "-h"], 0, b""),
        (["ping", "-x", "-h"], 2, usage),
        (["ping"], 2, usage),
        (["ping", "-c"], 2, usage),
        (["ping", "-p"], 2, usage),
        (["ping", "-i"], 2, usage),
        (["ping", "--"], 2, usage),
        (["ping", "-c", "0", "1.2.3.4"], 2, usage),
        (["ping", "-c", "1001", "1.2.3.4"], 2, usage),
        (["ping", "-c", "x", "1.2.3.4"], 2, usage),
        (["ping", "-c", "5x", "1.2.3.4"], 2, usage),
        (["ping", "-i", "-1", "1.2.3.4"], 2, usage),
        (["ping", "-i", "601", "1.2.3.4"], 2, usage),
        (["ping", "-i", "x", "1.2.3.4"], 2, usage),
        (["ping", "-I", "-T", "1.2.3.4"], 2, usage),
        (["ping", "-I", "-S", "1.2.3.4"], 2, usage),
        (["ping", "-T", "-S", "-I", "1.2.3.4"], 2, usage),
        (["ping", "-I", "-p", "80", "1.2.3.4"], 2,
         enc_text("ping: -p is a TCP-gateway option (ICMP has no ports)\n")),
        (["ping", "-I", "example.com"], 2,
         enc_text("ping: -I needs an IPv4 address (the gateway resolves names)\n")),
        (["ping", "-I", "1.2.3.4:80"], 2,
         enc_text("ping: -I needs an IPv4 address (the gateway resolves names)\n")),
        (["ping", "a", "b"], 2, usage),
        (["ping", "-S", "a b"], 2,
         enc_text("ping: bad target 'a b'\n")),
        (["ping", "-S", "a\tb"], 2,
         enc_text("ping: bad target 'a\tb'\n")),
        (["ping", "-S", "h:0"], 2,
         enc_text("ping: bad target 'h:0'\n")),
        (["ping", "-S", "h:65536"], 2,
         enc_text("ping: bad target 'h:65536'\n")),
        (["ping", "-S", "h:abc"], 2,
         enc_text("ping: bad target 'h:abc'\n")),
        (["ping", "-S", "-p", "80", "h:81"], 2,
         enc_text("ping: bad target 'h:81'\n")),
        (["ping", "-S", ""], 2, enc_text("ping: bad target ''\n")),
        (["ping", "-S", "h:"], 2, enc_text("ping: bad target 'h:'\n")),
        (["ping", "-S", "x" * 64], 2,
         enc_text("ping: bad target '%s'\n" % ("x" * 64))),
    ):
        expect_model(g, "ping", argv, cfg={}, what="ping cli %r" % (argv,))
    # '-' is a host operand, not an option; gateway timeout rc1
    expect_model(g, "ping", ["ping", "-S", "-"], cfg={}, what="ping - host")
    # -c 5x atol=5 accepted; timeout rc1 with count 5 (no wait ticks since gateway)
    expect_model(g, "ping", ["ping", "-S", "-c", "5x", "1.2.3.4"],
                 cfg={}, what="ping atol suffix accepted")
    # host:port normalizes with strtol whitespace/plus/leading zeros
    for host in ("h: 80", "h:+80", "h:00080", "h:65535"):
        expect_model(g, "ping", ["ping", "-S", "-c", "1", host], cfg={},
                     what="ping target normalization %r" % host)
    # target cap: normalized long host + port > 80? host max 63 + :5 =69 <80
    expect_model(g, "ping", ["ping", "-S", "-c", "1", "a" * 63],
                 cfg={}, what="ping 63-char host accepted")


@case("ping_transport_refusals_and_env", "ping")
def ping_refusals(g: Guest) -> None:
    # chip present refuses serial gateway for names and explicit ports
    cfg_chip = dict(files={"DMESG": dmesg_tag("w5100", "3")})
    for argv, label in (
        (["ping", "example.com"], "bare name chip refusal"),
        (["ping", "-c", "1", "example.com"], "count chip refusal"),
        (["ping", "-p", "80", "example.com"], "port option chip refusal"),
        (["ping", "example.com:80"], "host:port chip refusal"),
        (["ping", "-T", "example.com"], "force tcp name chip refusal"),
    ):
        expect_model(g, "ping", argv, cfg=cfg_chip,
                     what="ping " + label)
    # held line refuses serial gateway; chip+held names getty first
    cfg_held = dict(pokes=ssc_pokes(0x03))
    expect_model(g, "ping", ["ping", "-c", "1", "example.com"],
                 cfg=cfg_held, what="ping held refusal")
    cfg_held_chip = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                         pokes=ssc_pokes(0x03))
    expect_model(g, "ping", ["ping", "example.com"], cfg=cfg_held_chip,
                 what="ping held+chip names held")
    # DTR/IRD partial command values do not count as held
    for cmd, label in ((0x01, "DTR only"), (0x02, "IRD only"),
                       (0x00, "none"), (0x05, "DTR+other"),
                       (0x09, "IRQ on DTR")):
        cfg = dict(pokes=ssc_pokes(cmd))
        expect_model(g, "ping", ["ping", "-c", "1", "1.2.3.4"], cfg=cfg,
                     what="ping ssc cmd " + label)
    # different SCC slot signature; first slot order wins
    expect_model(g, "ping", ["ping", "example.com"],
                 cfg=dict(pokes=ssc_pokes(0x03, slot=5)),
                 what="ping held slot5")
    # slot3 signature ignored -> not held -> gateway timeout rc1
    cfg3 = dict(pokes=ssc_pokes(0x03, slot=3))
    expect_model(g, "ping", ["ping", "-c", "1", "example.com"], cfg=cfg3,
                 what="ping slot3 ignored")
    # -S bypasses held and chip refusal -> gateway timeout
    expect_model(g, "ping", ["ping", "-S", "-c", "1", "example.com"],
                 cfg=cfg_held_chip, what="ping -S bypasses chip+held")
    # MAUX_NET_BACKEND=netd counts as explicit serial request
    cfg_env = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                   env={"MAUX_NET_BACKEND": "netd"})
    expect_model(g, "ping", ["ping", "-c", "1", "1.2.3.4"], cfg=cfg_env,
                 what="ping env netd bypasses chip")
    expect_model(g, "ping", ["ping", "-I", "-c", "1", "1.2.3.4"],
                 cfg=dict(env={"MAUX_NET_BACKEND": "netd"}),
                 what="ping env netd + -I usage error")
    cfg_env2 = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                    env={"MAUX_NET_BACKEND": "other"})
    expect_model(g, "ping", ["ping", "-c", "1", "1.2.3.4"], cfg=cfg_env2,
                 what="ping env other does not bypass chip")
    # serial refusal + bad target: refusal checked before target build
    expect_model(g, "ping", ["ping", "a b"], cfg=cfg_held,
                 what="ping refusal before bad target")


@case("ping_gateway_chip_tcp_modes", "ping")
def ping_gateway_chip(g: Guest) -> None:
    chip_dmsg = dmesg_tag("w5100", "3")
    # gateway mode timeouts: host, host:port, -T default :80, names
    for argv, label in (
        (["ping", "-c", "1", "-S", "example.com"], "gateway host"),
        (["ping", "-c", "2", "-i", "0", "-S", "example.com:80"],
         "gateway host:port count2"),
        (["ping", "-c", "1", "-S", "-T", "example.com"],
         "gateway force tcp"),
        (["ping", "-c", "1", "198.51.100.1:80"], "gateway implicit port"),
        (["ping", "-c", "1", "-T", "198.51.100.1"], "gateway -T ip"),
    ):
        expect_model(g, "ping", argv, cfg={}, what="ping " + label)
    # explicit -S with chip also goes gateway
    cfg_chip = dict(files={"DMESG": chip_dmsg})
    expect_model(g, "ping", ["ping", "-S", "-c", "1", "198.51.100.1"],
                 cfg=cfg_chip, what="ping -S chip gateway")
    # atol accepts sign/space, bounds include 600 interval and +count
    expect_model(g, "ping", ["ping", "-S", "-c", "+2", "-i", "600",
                              "example.com"], cfg={},
                 what="ping atol +count and max interval")
    # chip TCP: open failure ENODEV/ENOSYS refusal rc2; ENOENT timeout rc1
    for code, label in ((0x2F, "ENODEV"), (0xE2, "ENOSYS"),
                        (0x45, "ENOENT"), (0x01, "unmapped")):
        cfg = dict(files={"DMESG": chip_dmsg}, net_errors={7: code})
        expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1:80"],
                     cfg=cfg, what="ping chip open error " + label)
    # chip TCP status responses: connected, refused, timeout flag, err flags
    for st, label in ((0x10, "connected"), (0x30, "connected+timeo"),
                      (0x08, "refused"), (0x28, "timeout err"),
                      (0x48, "refused+conn")):
        cfg = dict(files={"DMESG": chip_dmsg},
                   net_ops={7: 3, 8: st}, tick_step=60)
        expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"],
                     cfg=cfg, what="ping chip status " + label)
    # chip TCP -T uses port:80 and host:port; sstat error ENODEV/ENOSYS
    cfg = dict(files={"DMESG": chip_dmsg}, net_ops={7: 3, 8: 0x10},
               tick_step=60)
    expect_model(g, "ping", ["ping", "-T", "-c", "1", "198.51.100.1"],
                 cfg=cfg, what="ping chip -T connected")
    expect_model(g, "ping", ["ping", "-p", "443", "-c", "1", "198.51.100.1"],
                 cfg=cfg, what="ping chip -p connected")
    for code in (0x2F, 0xE2):
        cfg2 = dict(files={"DMESG": chip_dmsg},
                    net_ops={7: 3}, net_errors={8: code}, tick_step=60)
        expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"],
                     cfg=cfg2, what="ping chip sstat error 0x%02X" % code)
    # chip TCP timeout loop with zero status
    cfg = dict(files={"DMESG": chip_dmsg}, net_ops={7: 3, 8: 0x00},
               tick_step=1800)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1:80"],
                 cfg=cfg, what="ping chip tcp timeout")
    # two probes timeout stats in chip mode
    expect_model(g, "ping", ["ping", "-c", "2", "-i", "0", "198.51.100.1:80"],
                 cfg=cfg, what="ping chip tcp timeout count2")
    # chip target parse invalid path (host octet with whitespace impossible;
    # exercise valid target normalization with leading-zero port)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1:0080"],
                 cfg=dict(files={"DMESG": chip_dmsg},
                          net_ops={7: 3, 8: 0x10}, tick_step=60),
                 what="ping chip target leading zero port")
    # port 00000 rejected by build_target as bad target before chip parse
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1:00000"],
                 cfg=cfg_chip, what="ping chip target port zero")


@case("ping_netd_icmp_and_tap", "ping")
def ping_netd_icmp(g: Guest) -> None:
    # netd config present makes bare IPv4 use ICMP; -I without netd also
    netd_cfg = dict(files={"NETD.CONF": b"mtu 576\n"},
                    tick_step=1800, wfiles={"NETD.REQ": b""})
    r = expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"],
                     cfg=netd_cfg, what="ping netd bare IPv4 timeout")
    # request file exact bytes: main tick=1800, id uses tick 1800 pid1 seq1
    id1 = icmp_id(1800, 1, 1)
    eq_bytes(r.wfiles["NETD.REQ"],
             ("ping 198.51.100.1 %u 1\n" % id1).encode("ascii"),
             "ping NETD.REQ line")
    expect(r, rc=1, err=enc_text(
        "ping: no reply for seq=1 within 1800 ticks\n"),
        what="ping netd timeout stderr")
    # force -I without netd config, same timeout path
    cfg_i = dict(tick_step=1800, wfiles={"NETD.REQ": b""})
    expect_model(g, "ping", ["ping", "-I", "-c", "1", "198.51.100.1"],
                 cfg=cfg_i, what="ping -I timeout")
    # two probes timeout with interval tick; check request last seq and stats
    cfg2 = dict(files={"NETD.CONF": b"mtu 576\n"}, tick_step=1800,
                wfiles={"NETD.REQ": b""})
    r = expect_model(g, "ping", ["ping", "-I", "-c", "2", "-i", "0",
                                 "198.51.100.1"], cfg=cfg2,
                     what="ping netd two probes timeout")
    eq_int(r.rc, 1, "ping two timeout rc")
    check(r.out.count(b"\x8d") >= 4, "ping two timeout stdout lines")
    # tap success with matching response built from expected id at tick=60
    idok = icmp_id(60, 1, 1)
    rx = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idok, 1, bytes(32))
    tap = tap_line(rx, "RX")
    cfg_ok = dict(files={"NETD.CONF": b"mtu 576\n", "NETD.TAP": tap},
                  tick_step=60, wfiles={"NETD.REQ": b""})
    r = expect_model(g, "ping", ["ping", "-I", "-c", "1", "198.51.100.1"],
                     cfg=cfg_ok, what="ping netd tap reply success")
    expect(r, rc=0, err=b"", what="ping tap success")
    # two-probe tap success: probe1 main tick=60, match tick=180 (rtt 1000);
    # between tick 240; probe2 main tick=300, match tick=420 (rtt 1000).
    id1_2p = icmp_id(60, 1, 1)
    id2_2p = icmp_id(300, 2, 1)
    rep1 = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, id1_2p, 1,
                       bytes(32))
    rep2 = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, id2_2p, 2,
                       bytes(32))
    tap_2p = tap_line(rep1, "RX") + tap_line(rep2, "RX")
    cfg_2p = dict(files={"NETD.CONF": b"mtu 576\n", "NETD.TAP": tap_2p},
                  tick_step=60, wfiles={"NETD.REQ": b""})
    r2 = expect_model(g, "ping", ["ping", "-I", "-c", "2", "-i", "0",
                                   "198.51.100.1"], cfg=cfg_2p,
                      what="ping netd two-probe tap success")
    expect(r2, rc=0, err=b"", what="ping two-probe success rc")
    dec2 = bytes((b & 0x7F) for b in r2.out).replace(b"\r", b"\n")
    check(b"64 bytes: seq=1 time=1000 ms" in dec2, "two-probe seq1 line")
    check(b"64 bytes: seq=2 time=1000 ms" in dec2, "two-probe seq2 line")
    check(b"2 packets transmitted, 2 received, 0% packet loss" in dec2,
          "two-probe loss line")
    check(b"rtt min/avg/max = 1000/1000/1000 ms" in dec2,
          "two-probe stats line")
    # TX line ignored, wrong id/seq ignored, then matching RX -> success
    wrong_id = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idok + 1, 1, b"")
    wrong_seq = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idok, 2, b"")
    txline = tap_line(rx, "TX")
    good = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idok, 1, bytes(32))
    tap2 = b"garbage no dir\n" + txline + tap_line(wrong_id, "RX") + \
        tap_line(wrong_seq, "RX") + tap_line(good, "RX")
    cfg_tap2 = dict(files={"NETD.CONF": b"mtu 576\n", "NETD.TAP": tap2},
                    tick_step=60, wfiles={"NETD.REQ": b""})
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"],
                 cfg=cfg_tap2, what="ping tap filters TX/id/seq")
    # tap line no match with step60: tick advances to deadline (30 iterations)
    idnomatch = icmp_id(60, 1, 1)
    other = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idnomatch + 1, 1, b"")
    cfg_nom = dict(files={"NETD.CONF": b"mtu 576\n",
                          "NETD.TAP": tap_line(other, "RX")},
                   tick_step=60, wfiles={"NETD.REQ": b""})
    r = expect_model(g, "ping", ["ping", "-I", "-c", "1", "198.51.100.1"],
                     cfg=cfg_nom, what="ping tap nonmatching timeout")
    # chunked/oversize tap buffer (cap 512 drops partial first line)
    # build >512 bytes with valid matching line near end and a dropped prefix
    filler = b"TX " + b"00" * 260 + b"\n"
    tap_big = filler + tap_line(rx, "RX")
    cfg_big = dict(files={"NETD.CONF": b"mtu 576\n", "NETD.TAP": tap_big},
                   tick_step=60, wfiles={"NETD.REQ": b""})
    expect_model(g, "ping", ["ping", "-I", "-c", "1", "198.51.100.1"],
                 cfg=cfg_big, what="ping tap buffer recent drop")
    # hostname with netd and no chip still goes gateway; refusal/success paths
    expect_model(g, "ping", ["ping", "-c", "1", "-S", "example.com"],
                 cfg={"files": {"NETD.CONF": b""}},
                 what="ping name with netd gateway")
    # request open error -> ping_icmp_once returns -1, timeout summary rc1
    cfg_open = dict(tick_step=1800, wfiles={"NETD.REQ": b"OLD"},
                    open_errors={"NETD.REQ": 0x45})
    expect_model(g, "ping", ["ping", "-I", "-c", "1", "198.51.100.1"],
                 cfg=cfg_open, what="ping request open error")
    # chip+held with -T host:port on IP goes CHIP (serial not blocked)
    cfg_chip = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                    pokes=ssc_pokes(0x03), net_ops={7: 3, 8: 0x10},
                    tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1:80"],
                 cfg=cfg_chip, what="ping chip path ignores held line")


@case("ping_chip_icmp_path", "ping")
def ping_chip_icmp(g: Guest) -> None:
    chip_only = dict(files={"DMESG": dmesg_tag("w5100", "3")})
    # open errors: prints mapped errno numeric
    for code, want_errno in ((0x2F, 19), (0xE2, 38), (0x45, 2), (0x01, 85)):
        cfg = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                   net_errors={7: code}, tick_step=60)
        expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"], cfg=cfg,
                     what="ping chip icmp open error 0x%02X" % code)
        r = g.run("ping", ["ping", "-c", "1", "198.51.100.1"], **cfg)
        expect(r, rc=2, out=b"",
               err=enc_text("ping: no IPRAW socket on the chip (%d)\n" %
                            want_errno),
               what="ping chip icmp open errno exact")
    # unresolved hostname with chip -> cannot resolve rc2
    expect_model(g, "ping", ["ping", "-c", "1", "router"], cfg=chip_only,
                 what="ping chip unresolved host")
    # resolve via /etc/hosts then success; header shows resolved IP
    idres = icmp_id(60, 1, 1)
    reply = bytearray(40)
    reply[0] = 0
    reply[1] = 0
    reply[4] = (idres >> 8) & 0xFF
    reply[5] = idres & 0xFF
    reply[6] = 0
    reply[7] = 1
    ck = ping_checksum(bytes(reply))
    reply[2] = (ck >> 8) & 0xFF
    reply[3] = ck & 0xFF
    cfg_hosts = dict(files={"DMESG": dmesg_tag("w5100", "3"),
                            "HOSTS": b"198.51.100.5 router ROUTER\n"},
                     net_ops={7: 3}, sock_read=bytes(reply),
                     poll_ready=1 << 3, tick_step=60)
    r = expect_model(g, "ping", ["ping", "-c", "1", "router"],
                     cfg=cfg_hosts, what="ping chip hosts resolve success")
    expect(r, rc=0, err=b"", what="ping chip hosts rc")
    check(b"PING router (198.51.100.5)" in b"".join(
        bytes([b & 0x7F]) for b in r.out), "ping hosts header sanity")
    # literal IP chip ICMP success (bare ICMP reply)
    idlit = icmp_id(60, 1, 1)
    reply2 = bytearray(reply)
    reply2[4] = (idlit >> 8) & 0xFF
    reply2[5] = idlit & 0xFF
    reply2[2] = reply2[3] = 0
    ck = ping_checksum(bytes(reply2))
    reply2[2] = (ck >> 8) & 0xFF
    reply2[3] = ck & 0xFF
    cfg_lit = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                   net_ops={7: 3}, sock_read=bytes(reply2),
                   poll_ready=1 << 3, tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"], cfg=cfg_lit,
                 what="ping chip icmp success")
    # full IPv4-wrapped reply accepted too
    full = icmp_packet("198.51.100.1", "198.51.100.2", 0, 0, idlit, 1, b"")
    cfg_full = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                    net_ops={7: 3}, sock_read=full,
                    poll_ready=1 << 3, tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"], cfg=cfg_full,
                 what="ping chip icmp full ip reply")
    # invalid checksum rejected -> timeout with poll_ready consumed
    bad = bytearray(reply2)
    bad[2] ^= 0xFF
    cfg_bad = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                   net_ops={7: 3}, sock_read=bytes(bad),
                   poll_ready=1 << 3, tick_step=1800)
    r = expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"],
                     cfg=cfg_bad, what="ping chip icmp bad checksum timeout")
    expect(r, rc=1, what="ping chip bad checksum rc")
    # no poll ready -> timeout quickly with tick_step 1800
    cfg_to = dict(files={"DMESG": dmesg_tag("w5100", "3")},
                  net_ops={7: 3}, poll_ready=0, tick_step=1800)
    expect_model(g, "ping", ["ping", "-c", "1", "198.51.100.1"], cfg=cfg_to,
                 what="ping chip icmp timeout")
    expect_model(g, "ping", ["ping", "-c", "2", "-i", "0", "198.51.100.1"],
                 cfg=cfg_to, what="ping chip icmp timeout count2")
    # /etc/hosts case-insensitive lookup and malformed lines fall through
    cfg_hosts2 = dict(files={
        "DMESG": dmesg_tag("w5100", "3"),
        "HOSTS": b"not-an-ip router\n198.51.100.1 other\n"
                 b"198.51.100.5 ROUTER alias\n"}, net_ops={7: 3},
        sock_read=bytes(reply2), poll_ready=1 << 3, tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "router"], cfg=cfg_hosts2,
                 what="ping chip hosts second line/ci")
    # resolv without nameserver still cannot resolve
    cfg_res = dict(files={"DMESG": dmesg_tag("w5100", "3"),
                          "RESOLV": b"search example.com\n"},
                   net_ops={7: 3}, tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "router"], cfg=cfg_res,
                 what="ping chip resolv no nameserver")
    # resolv nameserver but socket open fails -> cannot resolve
    cfg_res2 = dict(files={"DMESG": dmesg_tag("w5100", "3"),
                           "RESOLV": b"nameserver 198.51.100.1\n"},
                    net_errors={7: 0x45}, tick_step=60)
    expect_model(g, "ping", ["ping", "-c", "1", "router"], cfg=cfg_res2,
                 what="ping chip resolv open fail")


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

    script = Path(__file__).resolve()
    harness = ROOT / HARNESS_REL
    ck(script.is_file(), "suite script tracked")
    ck(harness.is_file(), "cmdsim_a2_3188.c harness tracked")
    htext = harness.read_text(errors="replace") if harness.is_file() else ""
    for need in ("SYSCALL_PC 0xFF00", "case 2:", "case 6:", "case 7:",
                 "case 9:", "case 10:", "case 11:", "case 12:",
                 "case 14:", "case 15:", "case 16:", "case 26:",
                 "case 28:", "case 29:", "case 30:", "case 0xC0:",
                 "case 0xC1:", "case 0xC4:", "case 0xC6:", "case 0xC7:",
                 "case 0xC8:", "case 0xCA:", "case 0xCB:", "case 0xCC:",
                 "case 0xCD:", "case 0xCE:", "case 0xCF:", "case 0xD0:",
                 "case 0xD1:", "--in-fd", "--read-chunk", "--write-chunk",
                 "--open-error", "--create-error", "--log-io", "--env",
                 "--bank-id", "--tick-step", "--poll-ready", "--net-op",
                 "--net-error", "--net-stats", "--net-avail", "--pstat",
                 "--pstat-path", "--kstat-sys", "--kstat-hw", "--w5100",
                 "--sock-read", "--poke", "cmdsim_a2_3188"):
        ck(need in htext, "harness shim marker %r" % need)
    for rel in ("sdk/maux/llvm-mos/rw.c", "sdk/maux/llvm-mos/crt0.S",
                "sdk/maux/common/kstat.c", "sdk/maux/common/getopt.c",
                "sdk/maux/common/route.c", "sdk/maux/common/osmaperrno.c",
                "sdk/maux/common/net_ping.c", "apps/maux/netstat.c",
                "apps/maux/netstat_core.h", "apps/maux/ping.c",
                "apps/maux/ping_fmt.h", "apps/maux/ifconfig.c",
                "apps/maux/ifconfig_core.h", "apps/maux/route.c",
                "os/maux/netd/netd_ipc.h", "sdk/maux/include/route_core.h"):
        ck((ROOT / rel).is_file(), "tracked source %s" % rel)
    src = script.read_text(errors="replace") if script.is_file() else ""
    for marker in ("maux-direct-workstation.hdv", "a2minix", "EXPECTED =",
                   "cardless_check", "model_netstat", "model_ping",
                   "model_ifconfig", "model_route", "cmdsim_a2_3188",
                   "SYS_NET", "--net-stats", "--kstat-hw", "--w5100",
                   "--sock-read", "--poke", "netstat", "ping", "ifconfig",
                   "route"):
        ck(marker in src, "suite marker %r" % marker)
    forbidden: List[str] = []
    for t in TOOLS:
        forbidden += ['shutil.which("%s")' % t, "shutil.which('%s')" % t]
    forbidden += ["host" + "-gnu"] + ["/usr/bin/" + t for t in TOOLS]
    for bad in forbidden:
        ck(bad not in src, "no host-GNU mock marker %r" % bad)
    runner = ROOT / "scripts" / "run-host-dropins.sh"
    ck(script.parent == ROOT / "scripts" / "host-tests.d" and runner.is_file(),
       "suite discovered as a scripts/host-tests.d drop-in")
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
        print("A2-3188: FAIL (%d structural failures)" % len(failures))
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3188: PASS (cardless structural stage, 0 MAME boots; stage "
          "build/disks/maux-direct-workstation.hdv to run the shipped "
          "binary suite)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="A2-3188 shipped 65C02 netstat/ping/ifconfig/route "
                    "option + edge-case HOST suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="directory containing shipped "
                    "netstat/ping/ifconfig/route binaries")
    ap.add_argument("--cardless", action="store_true",
                    help="force the tracked structural stage only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture work directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        bins: Optional[Dict[str, Path]] = None
        card: Optional[Path] = None
        card_sha: Optional[str] = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not bd.is_dir():
                raise SetupError("--bin-dir is not a directory: %s" % bd)
            bins = {t: bd / t for t in TOOLS}
            verify_binaries(bins, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                raise SetupError(
                    "no staged card (build/disks/maux-direct-workstation.hdv"
                    "); use --cardless for the structural stage only")
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3188 card: %s size=%d sha256=%s" %
                  (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build" / "tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3188-", dir=str(work_root)))
        try:
            if bins is None:
                assert card is not None
                bins = extract_bins(card, work)
                verify_binaries(bins, "card %s" % card)
            sim = compile_harness(work)
            g = Guest(bins, sim, work)
            failures: List[Tuple[str, str]] = []
            for name, tool, fn in CASES:
                g.current_case = name
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-46s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                except Failure as e:
                    failures.append((name, str(e)))
                    print("FAIL %-46s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                except Exception as e:
                    failures.append((name, "%s: %s" % (type(e).__name__, e)))
                    print("FAIL %-46s [%-8s] %3d runs" %
                          (name, tool, g.runs - before))
                    import traceback
                    traceback.print_exc()
            if card is not None and card_sha is not None:
                after_sha = hashlib.sha256(card.read_bytes()).hexdigest()
                if after_sha != card_sha:
                    failures.append(("card integrity",
                                     "source card was modified"))
                    print("FAIL source card was modified during suite")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, "
                      "0 MAME boots" %
                      (len(CASES), g.runs, len(failures)))
                print("A2-3188: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, "
                  "0 failed, 0 MAME boots" % (len(CASES), g.runs))
            print("A2-3188: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "shipped /bin/{netstat,ping,ifconfig,route})" %
                  (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3188: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3188: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
