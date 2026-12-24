#!/usr/bin/env python3
"""A2-3616: shipped 65C02 /bin/sum 32-bit block-count regression suite.

P2-SUM-BLOCK-16BIT-WRAP: sum.s counted bytes in a saturating
16-bit BYTES, so BLOCKS ((BYTES+511)>>9) wrapped for inputs
>= 65025 bytes (65025 and 65537 both reported 0 blocks) while
the V7 ROR16 checksum still covered every byte. Patch 0043
widens BYTES/BLKVAL to 32 bits and prints blocks with a local
32-bit decimal printer (PRB32; liba PRNUM/U2DEC are 16-bit).

This suite extracts the actual card /bin/sum with a2minix,
pins size + SHA-256 provenance, compiles the tracked $FF00
cmdsim harness (os/maux/direct/test/cmdsim_a2_3204.c) with
vendored vrEmu6502 (-Werror), and compares exact exit status
and raw stdout bytes (high-bit Apple II text, CR line endings)
against an independent Python model of the documented V7
ROR16 checksum and ceil(bytes/512) block count. No host sum(1)
is used as an oracle. Pipe stdin is exercised with
CMDSIM_STDIN_PIPE=1. 0 MAME boots.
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
HARNESS = ROOT / "os/maux/direct/test/cmdsim_a2_3204.c"
PATCH = ROOT / "third_party/patches/maux/0043-A2-3616-sum-block-32bit.patch"
CARD_DEFAULT = ROOT / "build/disks/maux-direct-workstation.hdv"
PINNED = {"sum": [(2226, "ea4f884dc973b38686c0c0007c7cb6f46dbe003bbc4ee695ac42a0ca866b5bbd")]}


class Failure(Exception):
    pass


class SetupError(Exception):
    pass


def check(cond, msg):
    if not cond:
        raise Failure(msg)


def ror16_checksum(data):
    c = 0
    for b in data:
        c = ((c >> 1) | ((c & 1) << 15)) & 0xFFFF
        c = (c + b) & 0xFFFF
    return c


def model_line(data, name=None):
    text = "%05d %d" % (ror16_checksum(data), (len(data) + 511) // 512)
    if name is not None:
        text += " " + name
    return text


def guest_bytes(text):
    """Expected raw stdout: high-bit text, CR-terminated lines."""
    return bytes((ord(c) | 0x80) for c in text.replace("\n", "\r"))


class Guest:
    def __init__(self, binary, harness, work):
        self.binary = binary
        self.harness = harness
        self.work = work
        self.runs = 0

    def run(self, args, stdin=b"", files=None, pipe=True, maxcycles=500000000):
        self.runs += 1
        d = self.work / ("run%04d" % self.runs)
        d.mkdir()
        (d / "stdin").write_bytes(stdin)
        cmd = [str(self.harness), str(self.binary), str(d / "stdin"),
               str(d / "stdout"), str(d / "stderr"), str(maxcycles)]
        for a in ["sum"] + list(args):
            cmd += ["--arg", a]
        for name, data in sorted((files or {}).items()):
            p = d / ("r_" + name)
            p.write_bytes(data)
            cmd += ["--rfile", "%s=%s" % (name, p)]
        env = dict(os.environ)
        env.pop("CMDSIM_TRACE", None)
        if pipe:
            env["CMDSIM_STDIN_PIPE"] = "1"
        else:
            env.pop("CMDSIM_STDIN_PIPE", None)
        r = subprocess.run(cmd, capture_output=True, timeout=300, env=env)
        out = (d / "stdout").read_bytes() if (d / "stdout").exists() else b""
        err = (d / "stderr").read_bytes() if (d / "stderr").exists() else b""
        if r.returncode in (124, 125):
            raise Failure("args=%r: harness rc=%d stderr=%r"
                          % (args, r.returncode, r.stderr[:400]))
        if b"unimplemented syscall" in r.stderr:
            raise Failure("args=%r: unimplemented syscall: %r"
                          % (args, r.stderr[:400]))
        return r.returncode, out, err

    def expect(self, args, expected_text, stdin=b"", files=None, rc=0, pipe=True):
        got_rc, out, err = self.run(args, stdin=stdin, files=files, pipe=pipe)
        check(got_rc == rc, "args=%r: exit %d != %d (err=%r)"
              % (args, got_rc, rc, err[:200]))
        check(out == guest_bytes(expected_text),
              "args=%r: stdout %r != expected %r" % (args, out, guest_bytes(expected_text)))
        return err


def pattern(n):
    return bytes(((i * 7 + 3) & 0xFF) for i in range(n))


def case_stdin(g):
    g.expect([], model_line(b"") + "\n")
    g.expect([], model_line(b"hello\n") + "\n", stdin=b"hello\n")
    # file-backed stdin (no pipe model) must agree with piped stdin
    g.expect([], model_line(b"hello\n") + "\n", stdin=b"hello\n", pipe=False)
    raw = bytes(range(256)) * 3
    g.expect([], model_line(raw) + "\n", stdin=raw)


def case_boundaries(g):
    for n in (1, 511, 512, 513):
        data = pattern(n)
        g.expect(["f"], model_line(data, "f") + "\n", files={"f": data})


def case_wrap_regression(g):
    # 65024 was the last correct 16-bit count (127 blocks); every
    # size from 65025 up wrapped before the fix (65025/65537 -> 0).
    for n in (65024, 65025, 65535, 65537, 131072):
        data = pattern(n)
        g.expect(["f"], model_line(data, "f") + "\n", files={"f": data})


def case_large_corpus(g):
    corpus = b"".join(b"line %04d some payload text\n" % i for i in range(2000))
    check(len(corpus) >= 16384, "corpus fixture under 16 KiB")
    g.expect(["f"], model_line(corpus, "f") + "\n", files={"f": corpus})
    data = pattern(1048576)
    g.expect(["f"], model_line(data, "f") + "\n", files={"f": data})


def case_missing_and_order(g):
    err = g.expect(["nope", "f"], model_line(b"abc", "f") + "\n",
                   files={"f": b"abc"}, rc=1)
    check(err == guest_bytes("sum: cannot open nope\n"),
          "missing-file stderr %r" % err)
    a, b = pattern(70000), b"xyz"
    g.expect(["a", "b"], model_line(a, "a") + "\n" + model_line(b, "b") + "\n",
             files={"a": a, "b": b})


CASES = [
    ("stdin empty/text/pipe-vs-file", case_stdin),
    ("512-byte block boundaries", case_boundaries),
    ("16-bit wrap regression >=65025B", case_wrap_regression),
    ("large corpus 2000 lines + 1 MiB", case_large_corpus),
    ("missing operand + multi-file order", case_missing_and_order),
]


def cardless_check():
    checks = []

    def ck(cond, name, detail=""):
        checks.append((name, bool(cond), detail))

    ck(PATCH.is_file(), "patch 0043 present in tracked patch stack")
    body = PATCH.read_text(errors="replace") if PATCH.is_file() else ""
    for marker in ("BYTES       ds    4", "BLKVAL      ds    4", "PRB32",
                   "POW10_32", "src/bin/sum.s"):
        ck(marker in body, "patch carries marker %r" % marker)
    src = HARNESS.read_text(errors="replace") if HARNESS.is_file() else ""
    for marker in ("SYSCALL_PC 0xFF00", "CMDSIM_STDIN_PIPE", "--rfile",
                   "vrEmu6502"):
        ck(marker in src, "harness marker %r" % marker)
    ck(len(PINNED["sum"]) == 1 and len(PINNED["sum"][0][1]) == 64,
       "shipped sum provenance pin defined")
    syntax_ok, detail = True, ""
    try:
        compile(Path(__file__).read_text(), str(Path(__file__)), "exec")
    except SyntaxError as e:
        syntax_ok, detail = False, str(e)
    ck(syntax_ok, "suite script syntax clean", detail)
    failed = 0
    for name, ok, detail in checks:
        if ok:
            print("ok   structure %s" % name)
        else:
            failed += 1
            print("FAIL structure %s %s" % (name, detail))
    if failed:
        print("A2-3616: FAIL (%d structural failures)" % failed)
        return 1
    print("SUMMARY: %d structural checks passed (cardless; shipped-binary "
          "stage needs the staged card)" % len(checks))
    print("A2-3616: PASS (cardless structural stage, 0 MAME boots)")
    return 0


def find_card(path):
    if path:
        p = Path(path)
        return p if p.is_file() else None
    return CARD_DEFAULT if CARD_DEFAULT.is_file() else None


def extract_sum(card, work):
    a2minix = ROOT / "build/tools/a2minix"
    if not a2minix.is_file():
        raise SetupError("missing build/tools/a2minix; build the card tools first")
    listing = subprocess.run([str(a2minix), "ls", str(card), "/bin"],
                             capture_output=True, text=True)
    if listing.returncode != 0:
        raise SetupError("a2minix ls failed: %s" % listing.stderr.strip())
    if "sum" not in listing.stdout.split():
        raise SetupError("/bin/sum is not present on %s" % card)
    dst = work / "sum"
    with open(dst, "wb") as fh:
        r = subprocess.run([str(a2minix), "cat", str(card), "/bin/sum"],
                           stdout=fh, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise SetupError("a2minix cat /bin/sum failed: %s"
                         % r.stderr.decode("latin1")[:200])
    return dst


def verify_binary(path, source):
    raw = path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    check(any(len(raw) == n and sha == h for n, h in PINNED["sum"]),
          "sum provenance mismatch (%s): size=%d sha256=%s (expected %r)"
          % (source, len(raw), sha, PINNED["sum"]))


def compile_harness(work):
    if not HARNESS.is_file():
        raise SetupError("missing harness %s" % HARNESS)
    vr = ROOT / "tools/vendor/vrEmu6502/src"
    exe = work / "cmdsim"
    cmd = ["gcc", "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
           "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
           "-I", str(vr), "-o", str(exe), str(HARNESS), str(vr / "vrEmu6502.c")]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SetupError("cmdsim harness compile failed:\n%s" % r.stderr[-1000:])
    return exe


def main(argv=None):
    ap = argparse.ArgumentParser(
        description="A2-3616 shipped 65C02 /bin/sum 32-bit block-count suite")
    ap.add_argument("--card", help="workstation card HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--bin-dir", help="pre-extracted /bin dir containing sum")
    ap.add_argument("--cardless", action="store_true",
                    help="run tracked structural checks only")
    ap.add_argument("--keep", action="store_true",
                    help="keep temporary harness/fixture directory")
    args = ap.parse_args(argv)
    if args.cardless:
        return cardless_check()
    try:
        binary = None
        card = None
        card_sha = None
        if args.bin_dir:
            bd = Path(args.bin_dir)
            if not (bd / "sum").is_file():
                raise SetupError("missing sum in --bin-dir %s" % bd)
            binary = bd / "sum"
            verify_binary(binary, "bin-dir %s" % bd)
        else:
            card = find_card(args.card)
            if card is None:
                if args.card:
                    raise SetupError("--card not found: %s" % args.card)
                print("no staged card found; running cardless structural stage")
                return cardless_check()
            card_sha = hashlib.sha256(card.read_bytes()).hexdigest()
            print("A2-3616 card: %s size=%d sha256=%s"
                  % (card, card.stat().st_size, card_sha))
        work_root = ROOT / "build/tmp"
        work_root.mkdir(parents=True, exist_ok=True)
        work = Path(tempfile.mkdtemp(prefix="a2-3616-", dir=str(work_root)))
        try:
            if binary is None:
                binary = extract_sum(card, work)
                verify_binary(binary, "card %s" % card)
            harness = compile_harness(work)
            g = Guest(binary, harness, work)
            failures = []
            for name, fn in CASES:
                before = g.runs
                try:
                    fn(g)
                    print("PASS %-40s %2d runs" % (name, g.runs - before))
                except Exception as e:
                    failures.append((name, str(e)))
                    print("FAIL %-40s %2d runs" % (name, g.runs - before))
                    print("     %s" % str(e).replace("\n", "\n     "))
                if g.runs <= before:
                    failures.append((name, "case executed zero guest runs"))
            if card is not None and card_sha is not None:
                after = hashlib.sha256(card.read_bytes()).hexdigest()
                check(after == card_sha, "source card was modified")
            if failures:
                print("SUMMARY: %d cases, %d guest runs, %d failed, 0 MAME boots"
                      % (len(CASES), g.runs, len(failures)))
                print("A2-3616: FAIL (%d failed cases)" % len(failures))
                return 1
            print("SUMMARY: %d cases, %d shipped-binary guest runs, 0 failed, "
                  "0 MAME boots" % (len(CASES), g.runs))
            print("A2-3616: PASS (%d cases, %d guest runs, 0 MAME boots; "
                  "/bin/sum blocks are 32-bit, wrap regression clean)"
                  % (len(CASES), g.runs))
            return 0
        finally:
            if args.keep:
                print("work dir kept: %s" % work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    except SetupError as e:
        print("A2-3616: SETUP ERROR: %s" % e, file=sys.stderr)
        return 2
    except Failure as e:
        print("A2-3616: FAIL: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
