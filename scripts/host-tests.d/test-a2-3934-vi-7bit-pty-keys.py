#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3934: shipped 65C02 /bin/vi accepts 7-bit telnet PTY keys (gh#73).

Extracts the actual /bin/vi from the built direct-workstation card (via
a2minix), runs it on the standalone vrEmu6502 cmdsim harness
(os/maux/direct/test/cmdsim_a2_3188.c), and compares raw saved file bytes for
7-bit ASCII PTY streams and 8-bit Apple II high-ASCII streams.  Covers insert
+ ESC + :wq (and LF endings), :q!, ZZ, unframed ESC [ A/B/C/D arrows, CR/LF
-> CR, BS/DEL/NUL in insert and colon prompts, search, and ^C/^F/^B/^D/^U
control normalization.  With no staged card a tracked structural check runs
so fresh-checkout --host-only stays green; a staged card runs the full suite.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD_DEFAULT = ROOT / "build" / "disks" / "maux-direct-workstation.hdv"
HARNESS = ROOT / "os" / "maux" / "direct" / "test" / "cmdsim_a2_3188.c"
PATCH = ROOT / "third_party" / "patches" / "maux" / "0054-A2-3934-vi-7bit-pty-keys.patch"
VI_BUILD = ROOT / "third_party" / "src" / "maux-patched" / "build" / "vi.bin"
VR = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
CYCLE_LIMIT = 8_000_000


def hb(data: bytes) -> bytes:
    """Encode ASCII controls/text as maux Apple II high-ASCII bytes."""
    return bytes(0 if c == 0 else (c | 0x80) for c in data)


def fail(msg: str) -> None:
    print("A2-3934: FAIL: %s" % msg)
    raise SystemExit(1)


def run_cmd(argv, timeout=120, allow_fail=False, env=None, cwd=None):
    try:
        p = subprocess.run([str(a) for a in argv], capture_output=True,
                           timeout=timeout, env=env, cwd=cwd)
    except subprocess.TimeoutExpired:
        fail("command timed out: %s" % " ".join(map(str, argv)))
    if p.returncode != 0 and not allow_fail:
        fail("command failed rc=%d: %s\n%s" % (
            p.returncode, " ".join(map(str, argv)),
            p.stderr.decode("utf-8", "replace")[-1500:]))
    return p


def ensure_a2minix() -> Path:
    a2m = ROOT / "build" / "tools" / "a2minix"
    if a2m.is_file() and os.access(str(a2m), os.X_OK):
        return a2m
    go = shutil.which("go")
    if not go:
        fail("go toolchain not found to build a2minix")
    env = os.environ.copy()
    env["GOCACHE"] = str(ROOT / "build" / "gocache")
    env["GOPATH"] = str(ROOT / "build" / "gopath")
    env["GOFLAGS"] = "-buildvcs=false"
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    a2m.parent.mkdir(parents=True, exist_ok=True)
    run_cmd([go, "build", "-o", str(a2m), "./cmd/a2minix"], env=env,
            cwd=ROOT, timeout=300)
    return a2m


def compile_harness(work: Path) -> Path:
    gcc = shutil.which("gcc")
    if not gcc:
        fail("gcc not found")
    for p in (HARNESS, VR / "vrEmu6502.c"):
        if not p.is_file():
            fail("missing harness source %s" % p)
    sim = work / "cmdsim"
    p = run_cmd([
        gcc, "-std=gnu99", "-O2", "-Wall", "-Wextra", "-Werror",
        "-Wno-error=maybe-uninitialized", "-DVR_EMU_6502_STATIC",
        "-I", str(VR), "-o", str(sim), str(HARNESS), str(VR / "vrEmu6502.c"),
    ], allow_fail=True)
    if p.returncode != 0:
        fail("cmdsim compile failed:\n%s" %
             p.stderr.decode("utf-8", "replace")[-2500:])
    return sim


def insert_before_line(data: bytes, lineno: int, text: bytes = b"X") -> bytes:
    parts = data.split(b"\x8d")
    parts[lineno - 1] = hb(text) + parts[lineno - 1]
    return b"\x8d".join(parts)


def build_cases():
    base = hb(b"abc\r")
    ml = hb(b"abc\rdef\rghi\r")
    longf = hb(b"".join(("L%d\r" % i).encode() for i in range(1, 61)))
    cases = []

    def add(name, init, inp, want, rc=0):
        cases.append((name, init, inp, want, rc))

    # Basic editing / quit paths in both wire encodings.
    add("7bit_i_esc_wq", base, b"iX\x1b:wq\r", hb(b"Xabc\r"))
    add("8bit_i_esc_wq", base, hb(b"iX\x1b:wq\r"), hb(b"Xabc\r"))
    add("7bit_i_esc_wq_lf", base, b"iX\x1b:wq\n", hb(b"Xabc\r"))
    add("8bit_i_esc_wq_high_lf", base, hb(b"iX\x1b:wq\n"), hb(b"Xabc\r"))
    add("7bit_i_cr_split", base, b"iX\rY\x1b:wq\r", hb(b"X\rYabc\r"))
    add("7bit_i_lf_split", base, b"iX\nY\x1b:wq\r", hb(b"X\rYabc\r"))
    add("7bit_qbang_unchanged", base, b"iX\x1b:q!\r", base)
    add("8bit_qbang_unchanged", base, hb(b"iX\x1b:q!\r"), base)
    add("7bit_ZZ", base, b"iX\x1bZZ", hb(b"Xabc\r"))
    add("8bit_ZZ", base, hb(b"iX\x1bZZ"), hb(b"Xabc\r"))

    # Arrow keys: telnet unframed ESC [ A..D and hardware $9B $DB $C1..$C4.
    arrows = (
        ("down", b"\x1b[B", hb(b"abc\rXdef\rghi\r")),
        ("up", b"\x1b[B\x1b[A", hb(b"Xabc\rdef\rghi\r")),
        ("right", b"\x1b[C", hb(b"aXbc\rdef\rghi\r")),
        ("left", b"\x1b[C\x1b[D", hb(b"Xabc\rdef\rghi\r")),
    )
    for label, keys, want in arrows:
        add("7bit_arrow_%s" % label, ml, keys + b"iX\x1b:wq\r", want)
        add("8bit_arrow_%s" % label, ml,
            hb(keys) + hb(b"iX\x1b:wq\r"), want)
    # Non-3-byte-aligned offsets force cmdsim's SC_READ to split ESC [ final,
    # exercising the unframed CSI fallback instead of the framed-arrow path.
    split_arrows = (
        ("split_down", b"l\x1b[B", hb(b"abc\rdXef\rghi\r")),
        ("split_left", b"l\x1b[D", hb(b"Xabc\rdef\rghi\r")),
    )
    for label, keys, want in split_arrows:
        add("7bit_arrow_%s" % label, ml, keys + b"iX\x1b:wq\r", want)
        add("8bit_arrow_%s" % label, ml,
            hb(keys) + hb(b"iX\x1b:wq\r"), want)

    # Insert erase: 7-bit ^H/$7F and already-high-bit $88/$FF.
    for label, erase in (("bs7", b"\x08"), ("del7", b"\x7f")):
        add("7bit_insert_%s" % label, base,
            b"iXY" + erase + b"\x1b:wq\r", hb(b"Xabc\r"))
    add("8bit_insert_bs", base, hb(b"iXY\x08\x1b:wq\r"), hb(b"Xabc\r"))
    add("8bit_insert_del", base, hb(b"iXY\x7f\x1b:wq\r"), hb(b"Xabc\r"))

    # Colon prompt erase/NUL and search prompt (normalized through VI_RAWKEY).
    # Each case mutates the buffer before saving so saved-file bytes
    # unconditionally prove the colon command succeeded (A2-3954 EVID-02).
    add("7bit_colon_bs", base, b"iX\x1b:wqx\x08\r", hb(b"Xabc\r"))
    add("8bit_colon_bs", base, hb(b"iX\x1b:wqx\x08\r"), hb(b"Xabc\r"))
    add("7bit_colon_del", base, b"iX\x1b:wqx\x7f\r", hb(b"Xabc\r"))
    add("8bit_colon_del", base, hb(b"iX\x1b:wqx\x7f\r"), hb(b"Xabc\r"))
    add("7bit_colon_nul_dropped", base, b"iZ\x1b:\x00wq\r", hb(b"Zabc\r"))
    add("8bit_colon_nul_dropped", base, hb(b"iZ\x1b:\x00wq\r"), hb(b"Zabc\r"))
    add("7bit_search", hb(b"abc\rXdef\r"),
        b"/Xdef\r" + b"iQ\x1b:wq\r", hb(b"abc\rQXdef\r"))
    add("8bit_search", hb(b"abc\rXdef\r"),
        hb(b"/Xdef\r") + hb(b"iQ\x1b:wq\r"), hb(b"abc\rQXdef\r"))
    add("7bit_search_bs", hb(b"abc\rXdef\r"),
        b"/Xdefx\x08\r" + b"iQ\x1b:wq\r", hb(b"abc\rQXdef\r"))
    add("8bit_search_bs", hb(b"abc\rXdef\r"),
        hb(b"/Xdefx\x08\r") + hb(b"iQ\x1b:wq\r"), hb(b"abc\rQXdef\r"))
    add("7bit_search_del", hb(b"abc\rXdef\r"),
        b"/Xdefx\x7f\r" + b"iQ\x1b:wq\r", hb(b"abc\rQXdef\r"))
    add("8bit_search_del", hb(b"abc\rXdef\r"),
        hb(b"/Xdefx\x7f\r") + hb(b"iQ\x1b:wq\r"), hb(b"abc\rQXdef\r"))

    # Control bytes: ^C command-mode ignore and ^F/^B/^D/^U paging.
    add("7bit_ctrl_c_ignored", base, b"iX\x1b\x03:wq\r", hb(b"Xabc\r"))
    add("8bit_ctrl_c_ignored", base, hb(b"iX\x1b\x03:wq\r"), hb(b"Xabc\r"))
    controls = (
        ("ctrl_f", b"\x06", 22),
        ("ctrl_f_ctrl_b", b"\x06\x02", 1),
        ("ctrl_d", b"\x04", 12),
        ("ctrl_d_ctrl_u", b"\x04\x15", 1),
    )
    for label, keys, line in controls:
        want = insert_before_line(longf, line)
        add("7bit_%s" % label, longf, keys + b"iX\x1b:wq\r", want)
        add("8bit_%s" % label, longf, hb(keys) + hb(b"iX\x1b:wq\r"), want)
    return cases


def run_case(sim: Path, vi: Path, work: Path, name, init, inp, want, rc):
    d = work / name
    d.mkdir(parents=True, exist_ok=True)
    test = d / "TEST"
    test.write_bytes(init)
    infile = d / "in.bin"
    infile.write_bytes(inp)
    outp = d / "out.bin"
    errp = d / "err.bin"
    logp = d / "log.txt"
    p = subprocess.run([
        str(sim), str(vi), str(infile), str(outp), str(errp),
        str(CYCLE_LIMIT), "--arg", "VI", "--arg", "TEST",
        "--wfile", "TEST=%s" % test, "--log-io", "--log", str(logp),
    ], capture_output=True, timeout=120)
    if p.returncode != rc:
        fail("%s: guest rc=%d want %d stderr=%r" % (
            name, p.returncode, rc,
            p.stderr.decode("utf-8", "replace")[-800:]))
    serr = p.stderr.decode("utf-8", "replace")
    if "unimplemented syscall" in serr:
        fail("%s: %s" % (name, serr[-500:]))
    other = [ln for ln in serr.splitlines()
             if ln and not ln.startswith("cmdsim: cycles=")]
    if other:
        fail("%s: unexpected cmdsim stderr %r" % (name, other))
    got = test.read_bytes()
    if got != want:
        fail("%s: saved bytes mismatch\n got=%s\nwant=%s" % (
            name, got.hex(), want.hex()))
    err = errp.read_bytes() if errp.is_file() else b""
    if err:
        fail("%s: unexpected guest stderr %r" % (name, err[:300]))
    log = logp.read_text(errors="replace") if logp.is_file() else ""
    if "exit status=0" not in log:
        fail("%s: log lacks clean exit status=0" % name)
    if "ttygeo fd=1 cols=80 rows=24 result=ok" not in log:
        fail("%s: missing ttygeo(80x24) startup record" % name)
    return len(inp)


def cardless_check() -> int:
    problems = []
    if not PATCH.is_file():
        problems.append("missing maux patch %s" % PATCH)
    else:
        pt = PATCH.read_text(errors="replace")
        for marker in ("A2-3934", ":rk_norm", "ora   #$80",
                       "VI_RDBUF", "cmp   #$88"):
            if marker not in pt:
                problems.append("patch marker %r missing" % marker)
    if not HARNESS.is_file():
        problems.append("missing harness %s" % HARNESS)
    else:
        ht = HARNESS.read_text(errors="replace")
        for marker in ("case 5:", "SYS_BRK", "ERR_NOMEM", "ERR_INVAL"):
            if marker not in ht:
                problems.append("cmdsim SYS_BRK marker %r missing" % marker)
    src = Path(__file__).read_text(errors="replace")
    for marker in ("a2-host-only: yes", "maux-direct-workstation.hdv",
                   "a2minix", "ESC [ A"):
        if marker not in src:
            problems.append("suite marker %r missing" % marker)
    if problems:
        for x in problems:
            print("FAIL structure %s" % x)
        print("A2-3934: FAIL (%d cardless structural failures)" % len(problems))
        return 1
    print("A2-3934: PASS cardless structural check (0 guest runs; stage "
          "build/disks/maux-direct-workstation.hdv for the shipped /bin/vi "
          "suite)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--card", help="workstation HDV (default "
                    "build/disks/maux-direct-workstation.hdv)")
    ap.add_argument("--cardless", action="store_true",
                    help="force structural check only")
    args = ap.parse_args()
    if args.cardless:
        return cardless_check()
    card = None
    if args.card:
        card = Path(args.card)
        if not card.is_file() or card.stat().st_size == 0:
            fail("--card missing/empty: %s" % card)
    else:
        envp = os.environ.get("A2_3934_HDV")
        if envp:
            card = Path(envp)
            if not card.is_file() or card.stat().st_size == 0:
                fail("A2_3934_HDV missing/empty: %s" % card)
        elif CARD_DEFAULT.is_file() and CARD_DEFAULT.stat().st_size > 0:
            card = CARD_DEFAULT
    if card is None:
        return cardless_check()

    before_sha = hashlib.sha256(card.read_bytes()).hexdigest()
    print("A2-3934 card: %s size=%d sha256=%s" %
          (card, card.stat().st_size, before_sha))
    with tempfile.TemporaryDirectory(prefix="a2-3934-") as td:
        work = Path(td)
        a2m = ensure_a2minix()
        p = run_cmd([a2m, "cat", card, "/bin/vi"], timeout=120, allow_fail=True)
        if p.returncode != 0 or not p.stdout:
            fail("cannot extract /bin/vi from %s: %s" % (
                card, p.stderr.decode("utf-8", "replace")[:400]))
        vi = work / "vi"
        vi.write_bytes(p.stdout)
        sha = hashlib.sha256(p.stdout).hexdigest()
        print("shipped /bin/vi size=%d sha256=%s" % (len(p.stdout), sha))
        if VI_BUILD.is_file():
            local = VI_BUILD.read_bytes()
            if local != p.stdout:
                fail("card /bin/vi differs from %s" % VI_BUILD)
            print("provenance: card /bin/vi == %s" % VI_BUILD.relative_to(ROOT))

        sim = compile_harness(work)
        cases = build_cases()
        for name, init, inp, want, rc in cases:
            n = run_case(sim, vi, work, name, init, inp, want, rc)
            print("PASS %-32s %3d input bytes, %d saved bytes" %
                  (name, n, len(want)))
        after_sha = hashlib.sha256(card.read_bytes()).hexdigest()
        if after_sha != before_sha:
            fail("source card changed during suite")
        print("SUMMARY: %d shipped /bin/vi guest runs, 0 failed, "
              "0 MAME boots; card sha256 unchanged" % len(cases))
        print("A2-3934: PASS (7-bit PTY and 8-bit high-ASCII /bin/vi key "
              "handling identical)")
        return 0


if __name__ == "__main__":
    sys.exit(main())
