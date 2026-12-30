#!/usr/bin/env python3
"""A2-3201: deterministic vrEmu6502 (cmdsim) suite for the SHIPPED 65C02
ln / link / unlink / readlink binaries.

Provenance note (card inventory at base 78148546): on
maux-direct-workstation.hdv, /bin/ln and /bin/readlink ARE shipped
(TOOLS list in scripts/build-playground-card.sh, staged by
scripts/build-direct-workstation-image.sh), while /bin/link and
/bin/unlink are NOT shipped at all (a2minix `cat` fails "not found"
for both; pinned by the inventory case below, never mocked). This
suite runs the actual card-extracted /bin/ln and /bin/readlink under
cmdsim (scripts/cmdsim.c, the host-only harness carried from
A2-3128/A2-3187 and kept under scripts/ so the os/ diff stays empty)
with A2-3201 SYS_VLINK(35) + SYS_DESTROY($C1) + --lfile writeback so
the shipped ln -f unlink-then-link path is exercised against staged
files) and pins exact stdout/stderr bytes + exit codes. No host GNU
ln/readlink mocks: every case executes guest 65C02 code.

Shipped behaviour pinned here (apps/maux/ln.c, apps/maux/readlink.c,
apps/maux/ln_core.h):
  ln [-s] [-f] target link_name   (-h/--help -> usage on stderr, rc 0)
  readlink [-f] path              (no cli_help: -h/--help are usage rc 2)
Hard links go through link(2) -> SYS_VLINK; symlink(2) and
readlink(2) are SDK ENOSYS stubs (A2-701: ProDOS has no symlinks), so
ln -s always reports "operation not supported on this filesystem"
rc 1 and plain readlink likewise. readlink -f canonicalises with
realpath(3) first and prints the resolved path when that succeeds.
Neither tool reads stdin: LF/CR/CRLF/$8D stdin variants are pinned
byte-identical (the pipe boundary under cmdsim).

Usage: test-cmdsim-ln-readlink.py [--card HDV] [--bin-dir DIR] [--keep]
"""
import argparse, hashlib, os, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# A2-3360 EVD-02: no hardcoded historical size/SHA-256 pins. A legitimate
# codegen/libc change must not fail this suite on byte drift; the gate is
# fail-closed extraction of a non-empty shipped binary, with size/SHA-256
# logged for provenance only.
SHIPPED = ("ln", "readlink")
ABSENT = ("link", "unlink")  # not shipped on the workstation card

CASES = []
def case(name):
    def deco(fn):
        CASES.append((name, fn)); return fn
    return deco

class Guest:
    def __init__(self, harness, bindir, tmp):
        self.h, self.bindir, self.tmp = harness, bindir, Path(tmp)
        self.n = 0
    def run(self, tool, args, stdin=b"", files=None, wfiles=None, lfiles=None, dirs=None):
        self.n += 1
        d = self.tmp / f"c{self.n}"; d.mkdir()
        (d / "in").write_bytes(stdin)
        cmd = [str(self.h), str(self.bindir / tool), str(d / "in"), str(d / "out"),
               str(d / "err"), "40000000"]
        for a in [tool] + list(args):
            cmd += ["--arg", a]
        for name, data in (files or {}).items():
            p = d / ("r_" + name); p.write_bytes(data)
            cmd += ["--rfile", f"{name}={p}"]
        wpaths = {}
        for name, data in (wfiles or {}).items():
            p = d / ("w_" + name); p.write_bytes(data)
            wpaths[name] = p
            cmd += ["--wfile", f"{name}={p}"]
        lpaths = {}
        for name in (lfiles or []):
            p = d / ("l_" + name); lpaths[name] = p
            cmd += ["--lfile", f"{name}={p}"]
        for name in (dirs or []):
            cmd += ["--dir", name]
        e = dict(os.environ); e["CMDSIM_BINDIR"] = str(self.bindir)
        r = subprocess.run(cmd, capture_output=True, timeout=120, env=e)
        out = (d / "out").read_bytes() if (d / "out").exists() else b""
        err = (d / "err").read_bytes() if (d / "err").exists() else b""
        def untext(bts):
            return bytes(0x0A if b == 0x8D else b & 0x7F for b in bts)
        out, err = untext(out), untext(err)
        if r.returncode == 124:
            raise AssertionError(f"{tool} {args}: harness timeout (124); stderr={r.stderr[:300]}")
        if r.returncode == 125:
            raise AssertionError(f"{tool} {args}: harness internal failure; stderr={r.stderr[:300]}")
        if b"unimplemented syscall" in r.stderr:
            raise AssertionError(f"{tool} {args}: unimplemented syscall; stderr={r.stderr[:300]}")
        # --wfile contents are raw guest file bytes; --lfile likewise.
        wout = {k: (p.read_bytes() if p.exists() else None) for k, p in wpaths.items()}
        lout = {k: (p.read_bytes() if p.exists() else None) for k, p in lpaths.items()}
        return r.returncode, out, err, wout, lout

def eq(what, got, want):
    if got != want:
        raise AssertionError(f"{what} mismatch:\n got={got!r}\n want={want!r}")

LN_USAGE = b"usage: ln [-s] [-f] target link_name\n"
RL_USAGE = b"usage: readlink [-f] path\n"
def ln_cannot(name, detail):
    return ("ln: cannot create link '" + name + "': " + detail + "\n").encode()
def rl_cannot(path, detail="operation not supported on this filesystem"):
    return ("readlink: '" + path + "': " + detail + "\n").encode()

# ---------------- inventory / provenance ----------------
@case("inventory: /bin/{ln,readlink} shipped non-empty; /bin/{link,unlink} absent")
def _(g):
    for tool in SHIPPED:
        data = (g.bindir / tool).read_bytes()
        if not data:
            raise AssertionError(f"/bin/{tool} extracted empty")
        print(f"provenance /bin/{tool}: size={len(data)} sha256={hashlib.sha256(data).hexdigest()}")
    for tool in ABSENT:
        if (g.bindir / tool).exists():
            raise AssertionError(f"/bin/{tool} unexpectedly present in extracted bin dir")

# ---------------- ln usage / parsing ----------------
@case("ln with no/one/three operands, -f alone, bare -: usage rc 2")
def _(g):
    for args in ([], ["onlyone"], ["a", "b", "c"], ["-f"], ["-"]):
        st, out, err, _w, _l = g.run("ln", args)
        eq(f"status {args}", st, 2); eq(f"stdout {args}", out, b"")
        eq(f"stderr {args}", err, LN_USAGE)

@case("ln -h and --help: usage on stderr, rc 0 (cli_help contract)")
def _(g):
    for args in (["-h"], ["--help"]):
        st, out, err, _w, _l = g.run("ln", args)
        eq(f"status {args}", st, 0); eq(f"stdout {args}", out, b"")
        eq(f"stderr {args}", err, LN_USAGE)

@case("ln unknown flag -x: usage rc 2, nothing created")
def _(g):
    st, out, err, _w, l = g.run("ln", ["-x", "a", "b"], lfiles=["B"])
    eq("status", st, 2); eq("stdout", out, b""); eq("stderr", err, LN_USAGE)
    eq("link", l["B"], None)

@case("ln flag after operand (src1 -s) is parsed as a flag: one operand left, usage rc 2")
def _(g):
    st, out, err, _w, _l = g.run("ln", ["src1", "-s"], files={"SRC1": b"hello\n"})
    eq("status", st, 2); eq("stdout", out, b""); eq("stderr", err, LN_USAGE)

# ---------------- ln hard-link behaviour ----------------
@case("ln hard link: rc 0, silent, link carries the target's exact bytes")
def _(g):
    st, out, err, _w, l = g.run("ln", ["src1", "link1"], files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    eq("link bytes", l["LINK1"], b"hello\n")

@case("ln hard link preserves raw source bytes (CR, $8D, high bytes, no trailing newline)")
def _(g):
    payload = b"a\rb\x8dc\xff\x01\x80tail"
    st, out, err, _w, l = g.run("ln", ["src1", "link1"], files={"SRC1": payload}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    eq("link bytes", l["LINK1"], payload)

@case("ln missing target: cannot-create ': 2' rc 1, no link created")
def _(g):
    st, out, err, _w, l = g.run("ln", ["nosuch", "link1"], lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2")); eq("link", l["LINK1"], None)

@case("ln empty target name: cannot-create ': 2' rc 1")
def _(g):
    st, out, err, _w, l = g.run("ln", ["", "link1"], lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2")); eq("link", l["LINK1"], None)

@case("ln target is a directory: cannot-create ': 2' rc 1")
def _(g):
    st, out, err, _w, l = g.run("ln", ["dir1", "link1"], dirs=["DIR1"], lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2")); eq("link", l["LINK1"], None)

@case("ln overlong target (>64 chars): cannot-create ': 2' rc 1 (mkpath limit, no truncation)")
def _(g):
    long = "a" * 70
    st, out, err, _w, l = g.run("ln", [long, "link1"], lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2")); eq("link", l["LINK1"], None)

@case("ln overlong link name (>64 chars): cannot-create ': 2' rc 1, full name in message")
def _(g):
    long = "b" * 70
    st, out, err, _w, _l = g.run("ln", ["src1", long], files={"SRC1": b"hello\n"})
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot(long, "2"))

@case("ln existing destination without -f: ': 17' (EEXIST) rc 1 and destination untouched")
def _(g):
    st, out, err, w, l = g.run("ln", ["src1", "link1"],
                               files={"SRC1": b"hello\n"}, wfiles={"LINK1": b"old\n"}, lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "17"))
    eq("dest preserved", w["LINK1"], b"old\n"); eq("no new link", l["LINK1"], None)

@case("ln -f over existing destination: unlink-then-link replaces it, rc 0 silent")
def _(g):
    st, out, err, _w, l = g.run("ln", ["-f", "src1", "link1"],
                                files={"SRC1": b"hello\n", "LINK1": b"old\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    eq("link bytes", l["LINK1"], b"hello\n")

@case("ln -f with missing target does not destroy the destination (unlink only on EEXIST)")
def _(g):
    st, out, err, w, _l = g.run("ln", ["-f", "nosuch", "link1"], wfiles={"LINK1": b"old\n"})
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2"))
    eq("dest preserved", w["LINK1"], b"old\n")

@case("negative control: ln -f self-link destroys --wfile and it stays gone (EVD-01)")
def _(g):
    # ln -f link1 link1: first link() -> EEXIST, unlink() destroys the
    # staged --wfile, second link() -> ENOENT (target was the dest itself).
    # Cmdsim must unlink the host --wfile on exit, so w is None, not stale.
    st, out, err, w, _l = g.run("ln", ["-f", "link1", "link1"], wfiles={"LINK1": b"old\n"})
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "2"))
    eq("destroyed --wfile", w["LINK1"], None)

@case("ln -- stops flag parsing: -- -s link1 hard-links a file literally named -s")
def _(g):
    st, out, err, _w, l = g.run("ln", ["--", "-s", "link1"], files={"-S": b"x\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    eq("link bytes", l["LINK1"], b"x\n")

@case("ln -- with ordinary operands links normally")
def _(g):
    st, out, err, _w, l = g.run("ln", ["--", "src1", "link1"], files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stdout", out, b""); eq("stderr", err, b"")
    eq("link bytes", l["LINK1"], b"hello\n")

@case("ln absolute paths and uppercase names resolve (ProDOS case-insensitivity)")
def _(g):
    st, out, err, _w, l = g.run("ln", ["/bin/src1", "/bin/link1"], files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stderr", err, b""); eq("link bytes", l["LINK1"], b"hello\n")
    st, out, err, _w, l = g.run("ln", ["SRC1", "LINK1"], files={"SRC1": b"UP\n"}, lfiles=["LINK1"])
    eq("status", st, 0); eq("stderr", err, b""); eq("link bytes", l["LINK1"], b"UP\n")

# ---------------- ln -s (unsupported, ENOSYS stub) ----------------
@case("ln -s: operation-not-supported rc 1, no link created (symlink(2) ENOSYS stub)")
def _(g):
    st, out, err, _w, l = g.run("ln", ["-s", "src1", "link1"], files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "operation not supported on this filesystem"))
    eq("link", l["LINK1"], None)

@case("ln -sf combined flags: same unsupported rc 1")
def _(g):
    st, out, err, _w, l = g.run("ln", ["-sf", "src1", "link1"], files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "operation not supported on this filesystem"))
    eq("link", l["LINK1"], None)

@case("ln -s -f over existing destination: unsupported rc 1, destination preserved (no unlink on ENOSYS)")
def _(g):
    st, out, err, w, _l = g.run("ln", ["-s", "-f", "src1", "link1"],
                                files={"SRC1": b"hello\n"}, wfiles={"LINK1": b"old\n"})
    eq("status", st, 1); eq("stdout", out, b"")
    eq("stderr", err, ln_cannot("link1", "operation not supported on this filesystem"))
    eq("dest preserved", w["LINK1"], b"old\n")

# ---------------- stdin / pipe boundary ----------------
@case("ln ignores stdin entirely: LF/CR/CRLF/$8D/unterminated stdin all identical rc 0")
def _(g):
    for name, stdin in (("LF", b"hello\n"), ("CR", b"hello\r"), ("CRLF", b"hello\r\n"),
                        ("8D", b"hello\x8d"), ("unterminated", b"hello"), ("empty", b"")):
        st, out, err, _w, l = g.run("ln", ["src1", "link1"], stdin=stdin,
                                    files={"SRC1": b"hello\n"}, lfiles=["LINK1"])
        eq(f"status {name}", st, 0); eq(f"stdout {name}", out, b""); eq(f"stderr {name}", err, b"")
        eq(f"link {name}", l["LINK1"], b"hello\n")

# ---------------- readlink usage / parsing ----------------
@case("readlink with no/two operands and unknown flag -x: usage rc 2")
def _(g):
    for args in ([], ["a", "b"], ["-x", "somepath"]):
        st, out, err, _w, _l = g.run("readlink", args)
        eq(f"status {args}", st, 2); eq(f"stdout {args}", out, b"")
        eq(f"stderr {args}", err, RL_USAGE)

@case("readlink -h/--help are NOT help: parser rejects them, usage rc 2 (no cli_help here)")
def _(g):
    for args in (["-h"], ["--help"]):
        st, out, err, _w, _l = g.run("readlink", args)
        eq(f"status {args}", st, 2); eq(f"stdout {args}", out, b"")
        eq(f"stderr {args}", err, RL_USAGE)

@case("readlink -f alone (no operand): usage rc 2")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f"])
    eq("status", st, 2); eq("stdout", out, b""); eq("stderr", err, RL_USAGE)

# ---------------- readlink plain (ENOSYS stub) ----------------
@case("readlink plain on existing file: operation-not-supported rc 1 (readlink(2) ENOSYS stub)")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot("somepath"))

@case("readlink plain on missing/empty path: same unsupported rc 1 with the path echoed")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["nosuchpath"])
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot("nosuchpath"))
    st, out, err, _w, _l = g.run("readlink", [""])
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot(""))

@case("readlink -- -f treats -f as the operand: unsupported rc 1")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["--", "-f"], files={"-F": b"x\n"})
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot("-f"))

# ---------------- readlink -f (realpath canonicalisation) ----------------
@case("readlink -f on existing relative path prints the resolved absolute path rc 0")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f", "somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/IN/somepath\n"); eq("stderr", err, b"")

@case("readlink -f with -ff (repeated flag) resolves identically")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-ff", "somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/IN/somepath\n"); eq("stderr", err, b"")

@case("readlink -f resolves ./ and ../ components against the prefix")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f", "./somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/IN/somepath\n"); eq("stderr", err, b"")
    st, out, err, _w, _l = g.run("readlink", ["-f", "../somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/somepath\n"); eq("stderr", err, b"")
    st, out, err, _w, _l = g.run("readlink", ["-f", "/tmp/../somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/somepath\n"); eq("stderr", err, b"")

@case("readlink -f on absolute path prints it back (normalised) rc 0")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f", "/tmp/somepath"], files={"SOMEPATH": b"data\n"})
    eq("status", st, 0); eq("stdout", out, b"/tmp/somepath\n"); eq("stderr", err, b"")

@case("readlink -f - : bare dash is an operand, resolves to /IN/- when staged")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f", "-"], files={"-": b"x\n"})
    eq("status", st, 0); eq("stdout", out, b"/IN/-\n"); eq("stderr", err, b"")

@case("readlink -f on missing path falls back to plain readlink: unsupported rc 1")
def _(g):
    st, out, err, _w, _l = g.run("readlink", ["-f", "nosuchpath"])
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot("nosuchpath"))
    st, out, err, _w, _l = g.run("readlink", ["-f", ""])
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot(""))

@case("readlink -f on overlong path (>64 chars): unsupported rc 1, full path echoed (not truncated)")
def _(g):
    long = "a" * 70
    st, out, err, _w, _l = g.run("readlink", ["-f", long])
    eq("status", st, 1); eq("stdout", out, b""); eq("stderr", err, rl_cannot(long))

@case("readlink ignores stdin: LF/CR/CRLF/$8D stdin identical for plain and -f")
def _(g):
    for stdin in (b"hello\n", b"hello\r", b"hello\r\n", b"hello\x8d", b"hello"):
        st, out, err, _w, _l = g.run("readlink", ["somepath"], stdin=stdin, files={"SOMEPATH": b"data\n"})
        eq("plain status", st, 1); eq("plain stdout", out, b""); eq("plain stderr", err, rl_cannot("somepath"))
        st, out, err, _w, _l = g.run("readlink", ["-f", "somepath"], stdin=stdin, files={"SOMEPATH": b"data\n"})
        eq("-f status", st, 0); eq("-f stdout", out, b"/IN/somepath\n"); eq("-f stderr", err, b"")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", default=str(ROOT / "build/disks/maux-direct-workstation.hdv"))
    ap.add_argument("--bin-dir", default=None, help="pre-extracted /bin dir (skip card extraction)")
    ap.add_argument("--keep", action="store_true")
    a = ap.parse_args()
    tmp = Path(tempfile.mkdtemp(prefix="cmdsim-ln-"))
    try:
        harness_src = ROOT / "scripts/cmdsim.c"
        harness = tmp / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        subprocess.run(["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-error=maybe-uninitialized",
                        "-DVR_EMU_6502_STATIC", "-I", str(vr), "-o", str(harness),
                        str(harness_src), str(vr / "vrEmu6502.c")], check=True)
        if a.bin_dir:
            bindir = Path(a.bin_dir)
        else:
            card = Path(a.card)
            if not card.exists() or card.stat().st_size == 0:
                print(f"FAIL: card missing/empty: {card} (build the workstation card first)", file=sys.stderr)
                return 2
            bindir = tmp / "bin"; bindir.mkdir()
            a2minix = ROOT / "build/tools/a2minix"
            extracted = {}
            for t in ("ln", "readlink") + ABSENT:
                out_path = bindir / t
                with open(out_path, "wb") as fh:
                    r = subprocess.run([str(a2minix), "cat", str(card), f"/bin/{t}"],
                                       stdout=fh, stderr=subprocess.PIPE)
                extracted[t] = r.returncode
                if r.returncode == 0 and t in ABSENT:
                    print(f"FAIL: /bin/{t} unexpectedly shipped on the card", file=sys.stderr)
                    return 2
                if r.returncode != 0:
                    out_path.unlink(missing_ok=True)
                    if t in SHIPPED:
                        print(f"FAIL: /bin/{t} missing from card: {r.stderr.decode(errors='replace')[:200]}", file=sys.stderr)
                        return 2
            for t in SHIPPED:
                data = (bindir / t).read_bytes()
                if not data:
                    print(f"FAIL: /bin/{t} extracted empty", file=sys.stderr)
                    return 2
                print(f"provenance /bin/{t}: size={len(data)} sha256={hashlib.sha256(data).hexdigest()}")
        g = Guest(harness, bindir, tmp)
        fails = 0
        for name, fn in CASES:
            try:
                fn(g); print(f"PASS {name}")
            except Exception as e:
                fails += 1; print(f"FAIL {name}: {e}")
        print(f"cmdsim ln/readlink suite: {len(CASES) - fails}/{len(CASES)} passed")
        return 1 if fails else 0
    finally:
        if not a.keep:
            import shutil; shutil.rmtree(tmp, ignore_errors=True)
        else:
            print(f"kept {tmp}")

if __name__ == "__main__":
    sys.exit(main())
