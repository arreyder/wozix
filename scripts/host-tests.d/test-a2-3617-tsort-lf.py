#!/usr/bin/env python3
"""A2-3617: shipped-binary LF token-delimiter suite for native 65C02 /bin/tsort.

Fixes and proves TSORT-LF-NOT-DELIMITER on the actual card /bin/tsort:
  * CR ($0D/$8D), LF ($0A/$8A), space ($20/$A0), tab ($09/$89) delimiters,
    CRLF in all four polarity pairs, mixed line endings, blank lines,
    empty input, and final unterminated lines.
  * Exact stdout/stderr/exit status and final virtual files against an
    independent source-derived Python model; file, stdin-tty and pipe paths.
  * Bar 1: shipped-binary provenance (old 2276 B -> new 2268 B, -8 B),
    on-card /etc/bin-manifest.txt + JSON sidecar row, and identical
    `dum` BSS/arena (1058 B, 0 B delta; tripwire */$BF00 intact).
  * Bar 2/4: 2000-line 24 KiB LF/CR stress, 64 KiB streaming input,
    >512 B single line, token/CRLF crossing the 255-byte read boundary,
    large-input odd-token error, bounded batched READ syscalls and linear
    cycle scaling (2000/1000 lines <= 2.4x; no O(N^2) scan).
  * Bar 3: deterministic cold cmdsim/vrEmu6502 cycle profile of the new
    shipped binary vs the rebuilt incumbent on >=16 KiB native CR corpora,
    asserting <= +10% (observed about -0.9%).
  * Bar 5: the full delimiter/semantics matrix above runs on the shipped card
    binary under the tracked $FF00 cmdsim harness (0 MAME boots).
  * Bar 6 offload: N/A (tsort has no crypto/checksum/compression/network path).

Usage: test-a2-3617-tsort-lf.py [--card HDV] [--old-tsort FILE] [--keep]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3204.c"

OLD_SIZE = 2276
OLD_SHA = "d545f374f1a3aa52bce9470bac61833e72bf7258b5d71be241be102777b5bbe2"  # A2-3765 re-pin: incumbent reassembles against liba with RD_GD* cells; size unchanged
NEW_SIZE = 2268
NEW_SHA = "b1bc45041b86d19347dcf40237497d5c0db09508e3129eda1d45cb2f3df77dd2"
ARENA_BYTES = 1058
MAX_CYCLE_DELTA = 1.10
CR = b"\x8d"
TS_WS = {0x8D, 0x0D, 0xA0, 0x89, 0x20, 0x09, 0x0A, 0x8A}


class SetupError(RuntimeError):
    pass


class Failure(AssertionError):
    pass


class Result:
    def __init__(self, rc, out, err, files, cycles, syscalls):
        self.rc = rc
        self.out = out
        self.err = err
        self.files = files
        self.cycles = cycles
        self.syscalls = syscalls


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def eq(what, got, want):
    if got != want:
        raise Failure("%s mismatch:\n  got  %r\n  want %r" % (what, got, want))


def hb(raw):
    if isinstance(raw, str):
        raw = raw.encode("ascii")
    return bytes(c | 0x80 for c in raw)


def maux_encode(text):
    if isinstance(text, str):
        text = text.encode("ascii")
    return bytes(0x8D if c in (0x0A, 0x0D) else (c | 0x80) for c in text)


def maux_line(text):
    return maux_encode(text) + b"\x8D"


def hb_arg(text):
    return bytes(c | 0x80 for c in text.encode("latin1"))


TSORT_USAGE = maux_line("usage: tsort [file]")


def mli_base(name):
    if isinstance(name, bytes):
        raw = bytes(b & 0x7F for b in name)
        seg = raw.split(b"/")[-1]
        return seg.upper().decode("latin1")
    seg = name.split("/")[-1]
    return "".join(chr(ord(ch) & 0x7F) for ch in seg).upper()


def initial_files(files):
    out = {}
    for name, data in (files or {}).items():
        out[name.upper().lower()] = bytes(data)
    return out


def tsort_model(args, stdin=b"", files=None, dirs=()):
    files = files or {}
    final = initial_files(files)
    files_u = {k.upper(): bytes(v) for k, v in files.items()}
    dirs_u = {d.upper() for d in dirs}
    if len(args) >= 2:
        return 2, b"", maux_line("usage: tsort [file]"), final
    if args:
        key = mli_base(args[0])
        if key in dirs_u or key not in files_u:
            return (1, b"",
                    maux_encode("tsort: cannot open ") + hb_arg(args[0]) + b"\x8D",
                    final)
        data = files_u[key]
    else:
        data = stdin
    tokens = []
    i = 0
    n = len(data)
    while True:
        while i < n and data[i] in TS_WS:
            i += 1
        if i >= n:
            break
        tok = bytearray()
        if len(tok) < 15:
            tok.append(data[i])
        i += 1
        while i < n and data[i] not in TS_WS:
            if len(tok) < 15:
                tok.append(data[i])
            i += 1
        tokens.append(bytes(tok))
    if len(tokens) % 2:
        return 1, b"", maux_line("tsort: odd number of tokens"), final
    names = []
    edges = []

    def lookup(tok):
        for idx, nm in enumerate(names):
            if nm == tok:
                return idx
        if len(names) >= 32:
            return 31
        names.append(tok)
        return len(names) - 1

    for j in range(0, len(tokens), 2):
        a = lookup(tokens[j])
        b = lookup(tokens[j + 1])
        if a != b and len(edges) < 64:
            edges.append((a, b))
    nnodes = len(names)
    indeg = [0] * nnodes
    outflag = [False] * nnodes
    for _, v in edges:
        indeg[v] += 1
    out = bytearray()
    err = bytearray()
    cycleflag = False
    warndone = False
    outcnt = 0
    while outcnt < nnodes:
        chosen = None
        for idx in range(nnodes):
            if not outflag[idx] and indeg[idx] == 0:
                chosen = idx
                break
        if chosen is None:
            for idx in range(nnodes):
                if not outflag[idx]:
                    chosen = idx
                    break
            cycleflag = True
            if not warndone:
                warndone = True
                err += maux_encode("tsort: cycle in data") + b"\x8D"
                for idx in range(nnodes):
                    if not outflag[idx]:
                        err += names[idx] + b"\x8D"
        outflag[chosen] = True
        outcnt += 1
        out += names[chosen] + b"\x8D"
        for u, v in edges:
            if u == chosen:
                indeg[v] -= 1
    return (1 if cycleflag else 0), bytes(out), bytes(err), final


CASES = []


def case(name):
    def deco(fn):
        CASES.append((name, fn))
        return fn
    return deco


class Guest:
    def __init__(self, harness, tmp):
        self.harness = harness
        self.tmp = tmp
        self.runs = 0

    def run(self, binpath, args, stdin=b"", files=None, dirs=(), pipe=True,
            maxcycles=300_000_000):
        self.runs += 1
        d = self.tmp / ("r%05d" % self.runs)
        d.mkdir(parents=True)
        (d / "stdin").write_bytes(stdin)
        cmd = [str(self.harness), str(binpath), str(d / "stdin"),
               str(d / "stdout"), str(d / "stderr"), str(maxcycles)]
        for a in ["tsort"] + list(args):
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("f_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        for name in dirs:
            cmd += ["--dir", name]
        dumpdir = d / "dump"
        dumpdir.mkdir()
        cmd += ["--dumpdir", str(dumpdir)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        else:
            env.pop("CMDSIM_STDIN_PIPE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=180, env=env)
        if r.returncode in (124, 125):
            raise Failure("tsort %r: harness rc=%d stderr=%r" %
                          (args, r.returncode, r.stderr[-400:]))
        if (b"unimplemented syscall" in r.stderr or
                b"cmdsim:" in r.stderr.replace(b"cmdsim: cycles=", b"")):
            raise Failure("tsort %r: harness diagnostic: %r" %
                          (args, r.stderr[-400:]))
        m = re.search(rb"cmdsim: cycles=(\d+) syscalls=(\d+)", r.stderr)
        check(m is not None, "harness missing cycle/syscall counters: %r" %
              r.stderr[-300:])
        files_out = {p.name: p.read_bytes()
                     for p in sorted(dumpdir.iterdir()) if p.is_file()}
        return Result(r.returncode, (d / "stdout").read_bytes(),
                      (d / "stderr").read_bytes(), files_out,
                      int(m.group(1)), int(m.group(2)))


class Suite:
    def __init__(self, guest, oldp, newp, card, patch):
        self.g = guest
        self.oldp = oldp
        self.newp = newp
        self.card = card
        self.patch = patch
        self.new_runs = 0
        self.old_runs = 0
        self.cycle_rows = []
        self.metrics = {}

    def new(self, args, **kw):
        self.new_runs += 1
        return self.g.run(self.newp, args, **kw)

    def old(self, args, **kw):
        self.old_runs += 1
        return self.g.run(self.oldp, args, **kw)

    def checked(self, args=(), stdin=b"", files=None, dirs=(), pipe=True,
                maxcycles=300_000_000):
        files = files or {}
        res = self.new(list(args), stdin=stdin, files=files, dirs=dirs,
                       pipe=pipe, maxcycles=maxcycles)
        mrc, mout, merr, mfiles = tsort_model(list(args), stdin=stdin,
                                              files=files, dirs=dirs)
        eq("tsort %r rc" % (list(args),), res.rc, mrc)
        eq("tsort %r stdout" % (list(args),), res.out, mout)
        eq("tsort %r stderr" % (list(args),), res.err, merr)
        eq("tsort %r files" % (list(args),), res.files, mfiles)
        return res


def lf_stress(nlines):
    return b"".join(b"node%d node%d\n" % (i % 8, (i * 3 + 1) % 8)
                    for i in range(nlines))


def hb_cr_stress(nlines):
    return hb(b"node0 node1\r") * nlines


def hb_space_stress(nlines):
    return hb(b"alpha bravo\r") * nlines


@case("Bar 5: LF/high-LF/CR/high-CR/space/tab delimiters, CRLF, mixed, blank, unterminated")
def _(s):
    for d in (0x0A, 0x8A, 0x0D, 0x8D, 0x20, 0xA0, 0x09, 0x89):
        data = b"a b" + bytes([d]) + b"b c" + bytes([d]) + b"c d" + bytes([d])
        for pipe in (True, False):
            s.checked(stdin=data, pipe=pipe)
    s.checked(stdin=b"")
    for blank in (b"\n", b"\r", b"\r\n", b"\x0A\x8A", b"\x0D\x8D",
                  b"\n\r\n\r\r\n \t\xA0\x89\n\n"):
        s.checked(stdin=blank)
    # CRLF in all four bit-polarity pairs, plus mixed line endings.
    for crb in (b"\r", b"\x8d"):
        for lfb in (b"\n", b"\x8a"):
            eol = crb + lfb
            s.checked(stdin=b"a b" + eol + b"b c" + eol + b"c d" + eol)
            s.checked(stdin=b"\n" + eol + b"\na b" + eol + eol +
                      b"b c" + eol)
            s.checked(stdin=b"a b\nb c" + eol + b"c d\r")
            for pipe in (True, False):
                s.checked(stdin=b"a b\nb c\r\nc d", pipe=pipe)
    # Blank lines with spaces/tabs and final unterminated lines.
    s.checked(stdin=b"\n\r\n\r\r\n \t\xA0\x89\n\n")
    s.checked(stdin=b" \t\n\r")
    for tail in (b"", b"\n", b"\r", b"\r\n", b"\x8a", b"\x8d", b"\x8a\x8d"):
        s.checked(stdin=b"a b\nb c" + tail)
    # Polarity is preserved per token; paired tokens may mix polarities.
    s.checked(stdin=hb(b"a b\nb c\r\nc d\nc d"))
    s.checked(stdin=hb(b"a b\n") + b"b c\r\n" + b"c d\n")
    s.checked(stdin=b"\xE1 b\nb \xE2\r\n\xE2 c\n")
    s.checked(stdin=b"a b\nb a\n")
    # File operand with LF/CRLF/mixed and unchanged input.
    for data in (b"a b\nb c\nc d\n", b"a b\r\nb c\r\n",
                 b"a b\r\nb c\x8ad\r\n", hb(b"a b\nb c\n")):
        s.checked(["f"], files={"F": data})
        s.checked(["f"], files={"F": data}, pipe=False)
    print("  matrix: %d shipped-binary runs, 0 model mismatches" %
          s.new_runs)


@case("Bar 5: usage/open/odd/cycle/truncation and stdin tty/pipe regressions")
def _(s):
    for args in (["a", "b"], ["f", "g"]):
        s.checked(args)
    s.checked(["missing"])
    s.checked(["d"], dirs=("D",))
    s.checked(["missing"], pipe=False)
    for odd in (b"a b\nc\n", b"a b\r\nc", b"a b\x8dc\n", hb(b"a b\nc\n")):
        for pipe in (True, False):
            s.checked(stdin=odd, pipe=pipe)
    for cyc in (b"a b\nb a\n", b"r a\na b\nb a\n", b"a b\r\nb a\r\n",
                hb(b"x y\ny x\n")):
        s.checked(stdin=cyc)
    s.checked(stdin=b"a b\nb c\nc a\nd d\n")
    s.checked(stdin=b"a b\nb c\na b\n")
    s.checked(stdin=b"a" * 20 + b" " + b"b" * 20 + b"\n")
    s.checked(stdin=b"a" * 15 + b"X a" + b"a" * 15 + b"Y\n")
    s.checked(stdin=b"a b\r" + b"\n" + b"b c\r\n")
    s.checked(stdin=b"a b\nb c\n", files={"F": b"untouched\n"})
    r = s.checked(["f"], files={"F": b"a b\nb c\n"})
    eq("file operand input preserved", r.files.get("f"), b"a b\nb c\n")
    print("  errors/cycles/truncation: PASS")


@case("Bar 2/4: 24 KiB + 64 KiB streaming, >512 B line, 255-byte boundary, batched I/O")
def _(s):
    f1000 = lf_stress(1000)
    f2000 = lf_stress(2000)
    f5462 = lf_stress(5462)
    check(len(f2000) >= 16384, "24 KiB stress fixture too short")
    check(len(f5462) >= 65536, "64 KiB stress fixture too short")
    r1 = s.checked(stdin=f1000)
    r2 = s.checked(stdin=f2000)
    r2f = s.checked(["big"], files={"BIG": f2000})
    r64 = s.checked(stdin=f5462, maxcycles=400_000_000)
    eq("file vs pipe 24 KiB stdout", r2f.out, r2.out)
    eq("file vs pipe 24 KiB stderr", r2f.err, r2.err)
    # Linear scaling and batched reads (255 B BUFSZ; no per-byte syscall).
    cycles_ratio = r2.cycles / r1.cycles
    check(cycles_ratio <= 2.4,
          "24 KiB/12 KiB cycle scaling %.3fx exceeds linear bound 2.4" %
          cycles_ratio)
    for label, res, data in (("12KiB", r1, f1000), ("24KiB", r2, f2000),
                             ("64KiB", r64, f5462)):
        max_syscalls = len(data) // 255 + 80
        check(len(data) // 255 <= res.syscalls <= max_syscalls,
              "%s syscalls %d outside batched range [%d,%d]" %
              (label, res.syscalls, len(data) // 255, max_syscalls))
    # Large-input odd-token error after 24 KiB: exact diagnostic, no stdout.
    r_odd = s.checked(stdin=f2000 + b"node0")
    eq("large odd rc", r_odd.rc, 1)
    eq("large odd stdout", r_odd.out, b"")
    # Single >512-byte unterminated line (100 pairs, 600 B) and 2000 blank lines.
    longline = b"n0 n1 " * 100
    check(len(longline) > 512, "long-line fixture <= 512 B")
    s.checked(stdin=longline)
    s.checked(stdin=longline, pipe=False)
    s.checked(stdin=b"\n" * 2000)
    # Tokens/delimiters crossing the 255-byte READ boundary at every offset.
    for pad in range(248, 259):
        s.checked(stdin=b" " * pad + b"alpha bravo\n")
    for pad in (252, 253, 254, 255):
        s.checked(stdin=b" " * pad + b"a b\r\nc d\n")
    s.metrics.update({
        "lf12k_cycles": r1.cycles, "lf12k_syscalls": r1.syscalls,
        "lf24k_cycles": r2.cycles, "lf24k_syscalls": r2.syscalls,
        "lf64k_cycles": r64.cycles, "lf64k_syscalls": r64.syscalls,
        "lf_scale_ratio": cycles_ratio,
        "file_24k_matches_pipe": r2f.out == r2.out,
    })
    print("  24 KiB cycles=%d syscalls=%d; 64 KiB cycles=%d syscalls=%d; "
          "scaling=%0.3fx" % (r2.cycles, r2.syscalls, r64.cycles,
                              r64.syscalls, cycles_ratio))


@case("Bar 3: deterministic cold cycles vs rebuilt incumbent on native CR stress")
def _(s):
    workloads = (
        ("cr_node_stress", hb_cr_stress(2000)),
        ("cr_space_stress", hb_space_stress(2000)),
    )
    for name, data in workloads:
        check(len(data) >= 16384, "%s fixture < 16 KiB" % name)
        o1 = s.old([], stdin=data)
        o2 = s.old([], stdin=data)
        n1 = s.new([], stdin=data)
        n2 = s.new([], stdin=data)
        eq("%s old deterministic cycles" % name, o1.cycles, o2.cycles)
        eq("%s new deterministic cycles" % name, n1.cycles, n2.cycles)
        eq("%s old/new stdout" % name, n1.out, o1.out)
        eq("%s old/new stderr" % name, n1.err, o1.err)
        eq("%s old/new rc" % name, n1.rc, o1.rc)
        mrc, mout, merr, _ = tsort_model([], stdin=data)
        eq("%s new/model rc" % name, n1.rc, mrc)
        eq("%s new/model stdout" % name, n1.out, mout)
        eq("%s new/model stderr" % name, n1.err, merr)
        check(o1.cycles > 0 and n1.cycles > 0, "%s zero cycles" % name)
        delta = n1.cycles / o1.cycles - 1.0
        check(n1.cycles <= o1.cycles * MAX_CYCLE_DELTA,
              "%s cycles %d vs incumbent %d (%+.2f%%) exceeds +10%%"
              % (name, n1.cycles, o1.cycles, delta * 100.0))
        s.cycle_rows.append((name, o1.cycles, n1.cycles, delta))
    print("  cold cycles: " + ", ".join(
        "%s %d->%d (%+.2f%%)" % (n, o, c, d * 100.0)
        for n, o, c, d in s.cycle_rows))


def parse_arena(path):
    text = path.read_text(encoding="latin-1")
    syms = {"BUFSZ": 255, "TS_MAXN": 32, "TS_MAXE": 64, "TS_TOKCAP": 16}
    for line in text.splitlines():
        code = line.split(";")[0]
        m = re.match(r"^\s*(\w+)\s+equ\s+(.+?)\s*$", code)
        if m:
            expr = m.group(2).strip()
            try:
                syms[m.group(1)] = int(eval(expr, {"__builtins__": {}}, syms))
            except Exception:
                pass
    block = []
    in_dum = False
    total = 0
    for line in text.splitlines():
        code = line.split(";")[0].rstrip()
        stripped = code.strip()
        if re.match(r"^dum\s+LIBA_BSSEND\b", stripped):
            in_dum = True
            block.append(stripped)
            continue
        if in_dum and stripped.startswith("dend"):
            block.append(stripped)
            break
        if not in_dum:
            continue
        block.append(stripped)
        m = re.match(r"^(\w+)\s+ds\s+(.+)$", stripped)
        if m:
            total += int(eval(m.group(2).strip(), {"__builtins__": {}}, syms))
    return total, "\n".join(block), syms


def a2minix_path():
    p = ROOT / "build" / "tools" / "a2minix"
    if p.is_file() and os.access(str(p), os.X_OK):
        return p
    go = shutil.which("go")
    if not go:
        raise SetupError("a2minix missing and go not found")
    env = os.environ.copy()
    env.update(GOCACHE=str(ROOT / "build/gocache"),
               GOPATH=str(ROOT / "build/gopath"), GOFLAGS="-buildvcs=false")
    subprocess.run([go, "build", "-o", str(p), "./cmd/a2minix"],
                   cwd=str(ROOT), env=env, check=True)
    return p


@case("Bar 1: provenance, manifest row/sidecar, binary -8 B, BSS/arena 0 B delta")
def _(s):
    new_bytes = s.newp.read_bytes()
    old_bytes = s.oldp.read_bytes()
    eq("new binary bytes", len(new_bytes), NEW_SIZE)
    eq("new sha256", hashlib.sha256(new_bytes).hexdigest(), NEW_SHA)
    eq("old binary bytes", len(old_bytes), OLD_SIZE)
    eq("old sha256", hashlib.sha256(old_bytes).hexdigest(), OLD_SHA)
    eq("binary size delta", len(new_bytes) - len(old_bytes), -8)
    # Source-derived BSS/arena delta: identical dum block and intact tripwire.
    new_src = ROOT / "third_party/src/maux-patched/src/bin/tsort.s"
    olds = s.g.tmp / "oldsrc" / "src/bin/tsort.s"
    new_arena, new_block, _ = parse_arena(new_src)
    old_arena, old_block, _ = parse_arena(olds)
    eq("old arena BSS", old_arena, ARENA_BYTES)
    eq("new arena BSS", new_arena, ARENA_BYTES)
    eq("arena BSS delta", new_arena - old_arena, 0)
    eq("dum block unchanged", new_block, old_block)
    check("err   */$BF00" in new_block, "arena-end $BF00 tripwire missing")
    # On-card TSV manifest row.
    a2m = a2minix_path()
    p = subprocess.run([str(a2m), "cat", str(s.card),
                        "/etc/bin-manifest.txt"], capture_output=True)
    check(p.returncode == 0, "cannot read card /etc/bin-manifest.txt")
    lines = p.stdout.decode("latin-1").splitlines()
    check(lines and lines[0] ==
          "# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain",
          "manifest header mismatch")
    rows = [l.split("\t") for l in lines[1:]
            if l.startswith("tsort\t")]
    eq("manifest tsort row count", len(rows), 1)
    f = rows[0]
    eq("manifest field count", len(f), 7)
    eq("manifest sha256", f[4], NEW_SHA)
    eq("manifest bytes", f[5], str(NEW_SIZE))
    check("third_party/src/maux-patched (patch 0047)" in f[1],
          "manifest source not patch 0047: %r" % f[1])
    check("0047" in f[2] and "A2-3617" in f[2],
          "manifest version missing 0047/A2-3617: %r" % f[2])
    check("Merlin32" in f[3] and f[6], "manifest build/toolchain missing")
    # JSON sidecar (when staged beside the card): exact tsort provenance.
    sidecars = [Path(str(s.card) + ".bin-manifest.json"),
                s.card.with_suffix(".manifest.json")]
    found = [x for x in sidecars if x.is_file()]
    for jp in found:
        doc = json.loads(jp.read_text(encoding="utf-8"))
        eq("sidecar schema", doc.get("schema"), "wozix-bin-manifest-v1")
        e = doc.get("entries", {}).get("tsort", {})
        eq("sidecar tsort sha256", e.get("sha256"), NEW_SHA)
        eq("sidecar tsort hash", e.get("hash"), "sha256:" + NEW_SHA)
        eq("sidecar tsort size", e.get("size"), NEW_SIZE)
        check("tsort.s" in e.get("source", "") and
              "tsortp.s" in e.get("source", ""),
              "sidecar tsort source missing tsort.s/tsortp.s: %r" %
              e.get("source"))
        eq("sidecar tsort version", e.get("version"),
           "maux patch 0047 (A2-3617)")
        check(bool(e.get("build")) and bool(e.get("toolchain")),
              "sidecar tsort build/toolchain missing")
    s.metrics.update({
        "old_bytes": OLD_SIZE, "old_sha256": OLD_SHA,
        "new_bytes": NEW_SIZE, "new_sha256": NEW_SHA,
        "binary_delta": NEW_SIZE - OLD_SIZE,
        "arena_bytes": new_arena, "arena_delta": 0,
        "manifest_tsv_ok": True,
        "manifest_sidecars": [str(x) for x in found],
    })
    print("  binary %d -> %d B (%+d B), BSS/arena %d B (0 B delta), "
          "manifest TSV%s OK" %
          (OLD_SIZE, NEW_SIZE, NEW_SIZE - OLD_SIZE, new_arena,
           " + JSON" if found else ""))


def compile_harness(work):
    vr = ROOT / "tools/vendor/vrEmu6502/src"
    exe = work / "cmdsim"
    subprocess.run(
        ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
         "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
         "-I", str(vr), "-o", str(exe), str(HARNESS),
         str(vr / "vrEmu6502.c")], check=True)
    return exe


def find_merlin():
    cand = ROOT / "toolchains/.install/maux-tools/bin/merlin32"
    if cand.is_file() and os.access(str(cand), os.X_OK):
        return cand
    w = shutil.which("merlin32")
    if w:
        return Path(w)
    return None


def verify_bin(path, want_size, want_sha, label):
    data = path.read_bytes()
    if len(data) != want_size or hashlib.sha256(data).hexdigest() != want_sha:
        raise SetupError(
            "%s binary provenance mismatch: size=%d sha256=%s (want %d %s)"
            % (label, len(data), hashlib.sha256(data).hexdigest(),
               want_size, want_sha))
    return data


def materialize_old_source(work):
    maux = ROOT / "third_party/src/maux-patched"
    patches = sorted((ROOT / "third_party/patches/maux").glob(
        "*A2-3617*.patch"))
    if len(patches) != 1:
        raise SetupError("expected one *A2-3617*.patch, found %r" %
                         [p.name for p in patches])
    srcdir = work / "oldsrc"
    for rel in ("src/bin/tsort.s", "src/bin/tsortp.s", "docs/man/tsort.1"):
        src = maux / rel
        if not src.is_file():
            raise SetupError("missing %s to derive old source" % src)
        dst = srcdir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(src.read_bytes())
    (srcdir / "build").mkdir(parents=True, exist_ok=True)
    for rel, target in (("inc", maux / "inc"),
                        ("src/liba", maux / "src/liba")):
        dst = srcdir / rel
        if not dst.exists():
            os.symlink(str(target), str(dst))
    p = subprocess.run(["patch", "-R", "-p1", "-d", str(srcdir),
                        "-i", str(patches[0])],
                       capture_output=True, text=True)
    if p.returncode != 0:
        raise SetupError("reverse patch failed:\n%s\n%s" % (p.stdout, p.stderr))
    return srcdir


def build_old_tsort(work):
    merlin = find_merlin()
    if not merlin:
        raise SetupError("merlin32 not found; pass --old-tsort FILE")
    srcdir = materialize_old_source(work)
    p = subprocess.run([str(merlin), "src/bin/tsort.s"], cwd=str(srcdir),
                       capture_output=True, text=True, timeout=120)
    outbin = srcdir / "build/tsort.bin"
    if p.returncode != 0 or not outbin.is_file():
        raise SetupError("old tsort assemble failed:\n%s\n%s" %
                         (p.stdout, p.stderr))
    return outbin


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3617 shipped 65C02 tsort LF-delimiter suite")
    ap.add_argument("--card", default=str(CARD_DEFAULT))
    ap.add_argument("--old-tsort")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args(argv)
    work = Path(tempfile.mkdtemp(prefix="a2-3617-suite-"))
    try:
        card = Path(args.card)
        if not card.is_file() or card.stat().st_size == 0:
            raise SetupError(
                "workstation card missing: %s (build the workstation card "
                "first)" % card)
        a2m = a2minix_path()
        newp = work / "tsort.shipped"
        with open(newp, "wb") as fh:
            p = subprocess.run([str(a2m), "cat", str(card), "/bin/tsort"],
                               stdout=fh, stderr=subprocess.PIPE)
        if p.returncode != 0:
            raise SetupError("a2minix cat /bin/tsort failed: %s" %
                             p.stderr.decode("latin-1", "replace")[:200])
        verify_bin(newp, NEW_SIZE, NEW_SHA, "card /bin/tsort")
        built = ROOT / "third_party/src/maux-patched/build/tsort.bin"
        if not built.is_file():
            raise SetupError("missing %s (build patched maux first)" % built)
        verify_bin(built, NEW_SIZE, NEW_SHA,
                   "third_party/src/maux-patched/build/tsort.bin")
        if newp.read_bytes() != built.read_bytes():
            raise SetupError("shipped /bin/tsort differs from patched build")
        if args.old_tsort:
            oldp = Path(args.old_tsort)
            # Still materialize old source for the BSS/arena source check.
            materialize_old_source(work)
        else:
            oldp = build_old_tsort(work)
        verify_bin(oldp, OLD_SIZE, OLD_SHA, "rebuilt incumbent tsort")
        harness = compile_harness(work)
        guest = Guest(harness, work)
        suite = Suite(guest, oldp, newp, card,
                      sorted((ROOT / "third_party/patches/maux").glob(
                          "*A2-3617*.patch"))[0])
        fails = 0
        passed = 0
        for name, fn in CASES:
            try:
                fn(suite)
                passed += 1
                print("PASS %s" % name)
            except Failure as e:
                fails += 1
                print("FAIL %s: %s" % (name, e))
            except Exception as e:
                fails += 1
                print("FAIL %s: %s: %s" % (name, type(e).__name__, e))
                import traceback
                traceback.print_exc()
        print("card: %s size=%d sha256=%s" %
              (card, card.stat().st_size,
               hashlib.sha256(card.read_bytes()).hexdigest()))
        print("binary: incumbent=%d B %s -> patched=%d B %s (%+d B)" %
              (OLD_SIZE, OLD_SHA, NEW_SIZE, NEW_SHA, NEW_SIZE - OLD_SIZE))
        print("BSS/arena: %d B unchanged (0 B delta); heap: none (native asm)"
              % ARENA_BYTES)
        for name, cyc1, cyc2, delta in suite.cycle_rows:
            print("cycles cold %-16s incumbent=%d patched=%d (%+0.2f%%)" %
                  (name, cyc1, cyc2, delta * 100.0))
        if suite.metrics:
            m = suite.metrics
            print("batching/scaling: lf12k=%d cyc/%d sys; lf24k=%d cyc/%d sys; "
                  "lf64k=%d cyc/%d sys; 2000/1000=%0.3fx" %
                  (m.get("lf12k_cycles", -1), m.get("lf12k_syscalls", -1),
                   m.get("lf24k_cycles", -1), m.get("lf24k_syscalls", -1),
                   m.get("lf64k_cycles", -1), m.get("lf64k_syscalls", -1),
                   m.get("lf_scale_ratio", -1.0)))
        print("Bar 6 offload: N/A (no crypto/checksum/compression/network path)")
        print("SUMMARY: %d cases, %d shipped-binary runs, %d incumbent runs, "
              "%d failed, 0 MAME boots" %
              (len(CASES), suite.new_runs, suite.old_runs, fails))
        if fails:
            print("A2-3617: FAIL (%d failed cases)" % fails)
            return 1
        print("A2-3617: PASS (%d cases, %d shipped + %d incumbent guest runs, "
              "0 MAME boots; tsort %d B %+d B, BSS 0 B, cold cycles <= +10%%)"
              % (passed, suite.new_runs, suite.old_runs, NEW_SIZE,
                 NEW_SIZE - OLD_SIZE))
        return 0
    except SetupError as e:
        print("A2-3617: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    finally:
        if args.keep:
            print("kept %s" % work)
        else:
            shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
