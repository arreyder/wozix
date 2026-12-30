#!/usr/bin/env python3
"""HOST self-test for the lab dev tools staged under tools/ (A2-1435).

Runs entirely on the HOST: no MAME, no containers, no guest bytes, and no
writes outside fresh temp directories (plus tools/a2emu65, which `make test`
builds as a prerequisite).  Checks:

  1. a2emu65 builds twice in fresh temp copies of tools/ with the Makefile
     defaults and zero warnings, and both binaries are byte-identical.
  2. A deterministic 65C02 smoke program through a2emu65 exercises the
     register file, main/aux RAM via $C004/$C005, the Language Card bank-1
     write-enable via two $C089 reads, and the exact halt state.
  3. The same snippet through a2sim65.py agrees on HALT/registers/RAM.
  4. a2trace-sym.py --help plus symbol annotation on a synthetic LLD .map +
     trace fixture (resolved and unknown addresses).
  5. a2build-fast.sh / a2-seed-worktree / seed-worktree.sh pass `bash -n`;
     the seed wrappers' TARGET and A2_SEED_SCRIPT resolution runs against
     fake seed scripts and seed-worktree.sh's temp-dir --self-test runs, so
     no real worktree is touched.
  6. No compiled binaries, __pycache__/, *.pyc, *.o or *.orig-bak are
     eligible for `git ls-files tools/` (tracked + untracked-not-ignored).

Exit status 0 = all checks PASS.
"""

import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent

# Deterministic 65C02 smoke program, hand-assembled at $4000.  Layout:
#   $4000  LDA #$5A      ; A=5A
#   $4002  STA $C004     ; RAMWRT=main (switch responds to writes)
#   $4005  STA $0300     ; main RAM $0300 = 5A
#   $4008  LDA #$A5
#   $400A  STA $C005     ; RAMWRT=aux
#   $400D  STA $0300     ; aux0 RAM $0300 = A5
#   $4010  STA $C004     ; RAMWRT=main again
#   $4013  LDA #$EE
#   $4015  STA $C009     ; ALTZP=aux
#   $4018  STA $40       ; aux0 ZP $40 = EE
#   $401A  STA $C008     ; ALTZP=main
#   $401D  LDA #$11
#   $401F  STA $40       ; main ZP $40 = 11
#   $4021  LDA $C089     ; LC bank 1, odd read #1 (write pre-arm)
#   $4024  LDA $C089     ; odd read #2 -> write enabled
#   $4027  LDA #$33
#   $4029  STA $D000     ; main_lc_b1[0] = 33 (only because write enabled)
#   $402C  LDX #$07      ; final X
#   $402E  LDY #$03      ; final Y
#   $4030  LDA #$42      ; final A
#   $4032  STA $0300     ; main RAM $0300 = 42 (RAMWRT=main)
#   $4035  BRK           ; halt (never executed; a2emu65 stops on the opcode)
SMOKE = bytes([
    0xA9, 0x5A,             # LDA #$5A
    0x8D, 0x04, 0xC0,       # STA $C004
    0x8D, 0x00, 0x03,       # STA $0300
    0xA9, 0xA5,             # LDA #$A5
    0x8D, 0x05, 0xC0,       # STA $C005
    0x8D, 0x00, 0x03,       # STA $0300
    0x8D, 0x04, 0xC0,       # STA $C004
    0xA9, 0xEE,             # LDA #$EE
    0x8D, 0x09, 0xC0,       # STA $C009
    0x85, 0x40,             # STA $40
    0x8D, 0x08, 0xC0,       # STA $C008
    0xA9, 0x11,             # LDA #$11
    0x85, 0x40,             # STA $40
    0xAD, 0x89, 0xC0,       # LDA $C089
    0xAD, 0x89, 0xC0,       # LDA $C089
    0xA9, 0x33,             # LDA #$33
    0x8D, 0x00, 0xD0,       # STA $D000
    0xA2, 0x07,             # LDX #$07
    0xA0, 0x03,             # LDY #$03
    0xA9, 0x42,             # LDA #$42
    0x8D, 0x00, 0x03,       # STA $0300
    0x00,                   # BRK
])
assert len(SMOKE) == 0x36, len(SMOKE)          # BRK at $4035
SMOKE_BRK = 0x4000 + 0x35

REQUIRED = [
    "tools/.gitignore",
    "tools/Makefile",
    "tools/README.md",
    "tools/test-local-tools.py",
    "tools/a2emu65.c",
    "tools/a2trace-sym.py",
    "tools/a2sim65.py",
    "tools/a2build-fast.sh",
    "tools/vendor/vrEmu6502/LICENSE",
    "tools/vendor/vrEmu6502/README.md",
    "tools/vendor/vrEmu6502/src/vrEmu6502.c",
    "tools/vendor/vrEmu6502/src/vrEmu6502.h",
    "tools/vendor/cp2/README.md",
    "tools/vendor/cp2/Manual-cp2.md",
    "tools/vendor/cp2/LegalStuff.txt",
    "tools/vendor/cp2/sample.cp2rc",
]

FORBIDDEN_RE = re.compile(
    r"(__pycache__|\.pyc$|\.orig-bak$|\.o$|/a2emu65$|\.so$|\.dll$|"
    r"\.deps\.json$|\.runtimeconfig\.json$|/cp2$|/createdump$)"
)

FAILS = []
PASSES = 0


def check(name, ok, detail=""):
    global PASSES
    tag = "PASS" if ok else "FAIL"
    line = f"{tag}  {name}"
    if detail:
        line += f"   [{detail}]"
    print(line, flush=True)
    if ok:
        PASSES += 1
    else:
        FAILS.append(name)
    return ok


def run(args, cwd=None, env=None):
    e = dict(os.environ)
    e["LC_ALL"] = "C"
    e["LANG"] = "C"
    if env:
        e.update(env)
    return subprocess.run([str(a) for a in args], cwd=cwd, env=e,
                          text=True, capture_output=True)


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def build_twice(tmp):
    """Build a2emu65 in two fresh temp copies of tools/; assert identical."""
    hashes = []
    for tag in ("build1", "build2"):
        dst = tmp / tag
        shutil.copytree(TOOLS, dst, ignore=shutil.ignore_patterns(
            "a2emu65", "*.o", "__pycache__", "*.pyc"))
        r = run(["make", "-C", dst, "a2emu65"])
        out = r.stdout + r.stderr
        tail = out.strip().splitlines()[-1] if out.strip() else ""
        check(f"{tag}: make exit 0", r.returncode == 0, tail)
        check(f"{tag}: compiles with zero warnings", "warning:" not in out.lower(),
              tail)
        binary = dst / "a2emu65"
        check(f"{tag}: binary produced", binary.is_file())
        hashes.append(sha256(binary) if binary.is_file() else "")
    check("reproducible: two builds byte-identical",
          bool(hashes[0]) and hashes[0] == hashes[1], hashes[0][:16])
    return tmp / "build1" / "a2emu65"


def smoke_emu65(exe, tmp):
    """Run the smoke program; verify registers, softswitch RAM and LC state."""
    prog = tmp / "smoke.bin"
    prog.write_bytes(SMOKE)
    r = run([exe, "--load", f"main:0x4000:{prog}", "--pc", "0x4000",
             "--max-cycles", "1000",
             "--dump", "main:0x0300:1", "--dump", "aux0:0x0300:1",
             "--dump", "main:0x0040:1", "--dump", "aux0:0x0040:1",
             "--dump", "lcb1:0xD000:1"])
    out = r.stdout
    check("a2emu65 smoke: exit 0", r.returncode == 0, r.stderr.strip())
    m = re.search(
        r"HALT=(\S+) cycles=(\d+) PC=\$([0-9A-F]{4}) A=\$([0-9A-F]{2}) "
        r"X=\$([0-9A-F]{2}) Y=\$([0-9A-F]{2}) SP=\$([0-9A-F]{2}) "
        r"P=\$([0-9A-F]{2}) R=(\S) W=(\S) ZP=(\S) LC=(\S+) B=\$([0-9A-F]{2})",
        out)
    check("a2emu65 smoke: HALT=BRK", bool(m) and m.group(1) == "BRK",
          out.splitlines()[0] if out else "")
    check("a2emu65 smoke: PC=$4035 (halt on the BRK opcode)",
          bool(m) and m.group(3) == "4035",
          m.group(3) if m else "")
    check("a2emu65 smoke: A/X/Y=$42/$07/$03",
          bool(m) and (m.group(4), m.group(5), m.group(6)) == ("42", "07", "03"),
          f'{m.group(4)}/{m.group(5)}/{m.group(6)}' if m else "")
    # A2-4027: vrEmu6502 reset leaves SP=$FD deterministically; the smoke
    # program performs no stack operations, so SP must still be $FD here.
    check("a2emu65 smoke: SP=$FD (deterministic reset state)",
          bool(m) and m.group(7) == "FD", m.group(7) if m else "")
    check("a2emu65 smoke: cycles=66", bool(m) and m.group(2) == "66",
          m.group(2) if m else "")
    check("a2emu65 smoke: LC write-enabled at halt (LC=ROW)",
          bool(m) and m.group(12) == "ROW", m.group(12) if m else "")
    check("a2emu65 smoke: switches back to main (R=M W=M ZP=M)",
          bool(m) and (m.group(9), m.group(10), m.group(11)) == ("M", "M", "M"),
          f'{m.group(9)}/{m.group(10)}/{m.group(11)}' if m else "")
    check("a2emu65 smoke: main $0300 = 42 (RAMWRT main)", "main:$0300: 42" in out,
          [l for l in out.splitlines() if l.startswith("main:")][:2])
    check("a2emu65 smoke: aux0 $0300 = A5 (RAMWRT aux write)", "aux0:$0300: A5" in out,
          [l for l in out.splitlines() if l.startswith("aux0:")][:2])
    check("a2emu65 smoke: main ZP $40 = 11 (ALTZP main)", "main:$0040: 11" in out,
          [l for l in out.splitlines() if l.startswith("main:")][:2])
    check("a2emu65 smoke: aux0 ZP $40 = EE (ALTZP aux write)", "aux0:$0040: EE" in out,
          [l for l in out.splitlines() if l.startswith("aux0:")][:2])
    check("a2emu65 smoke: LC bank1 $D000 = 33 (write-enable worked)",
          "lcb1:$D000: 33" in out,
          [l for l in out.splitlines() if l.startswith("lcb1:")][:1])


def smoke_sim65(tmp):
    """The same snippet through the pure-Python simulator agrees on state."""
    prog = tmp / "smoke.bin"
    r = run([sys.executable, TOOLS / "a2sim65.py", "--load", f"0x4000:{prog}",
             "--pc", "0x4000", "--max-steps", "1000", "--dump", "0x0300:1"])
    out = r.stdout
    check("a2sim65 smoke: exit 0", r.returncode == 0, r.stderr.strip())
    check("a2sim65 smoke: HALT=BRK", "HALT=BRK" in out,
          out.splitlines()[0] if out else "")
    check("a2sim65 smoke: A/X/Y=$42/$07/$03",
          "A=$42 X=$07 Y=$03" in out,
          out.splitlines()[0] if out else "")
    check("a2sim65 smoke: $0300 = 42", "$0300: 42" in out,
          [l for l in out.splitlines() if l.startswith("$0300")][:1])


def trace_sym(tmp):
    """--help plus symbol annotation on a synthetic LLD map + trace."""
    fixt = tmp / "fixt"
    mdir = fixt / "build" / "bin" / "maux-llvm"
    mdir.mkdir(parents=True)
    (mdir / "msh.map").write_text(
        f"0000000000004000 000000000000{len(SMOKE):04X} 0000000000000000 0"
        "            _start\n"
        f"000000000000{SMOKE_BRK:04X} 0000000000000001 0000000000000036 0"
        "            smoke_brk\n")
    trace = fixt / "trace.log"
    trace.write_text(f"pc=$4000 A=00\npc=${SMOKE_BRK:04X} A=42\npc=$9999 A=FF\n")

    r = run([sys.executable, TOOLS / "a2trace-sym.py", "--help"])
    check("a2trace-sym --help: exit 0", r.returncode == 0, r.stderr.strip())

    r = run([sys.executable, TOOLS / "a2trace-sym.py", "--root", fixt,
             "--bin", "msh", "--file", trace])
    check("a2trace-sym annotation: exit 0", r.returncode == 0, r.stderr.strip())
    check("a2trace-sym annotation: $4000 -> _start", "_start" in r.stdout,
          [l for l in r.stdout.splitlines() if "4000" in l][:1])
    check(f"a2trace-sym annotation: ${SMOKE_BRK:04X} -> smoke_brk",
          "smoke_brk" in r.stdout,
          [l for l in r.stdout.splitlines() if f"{SMOKE_BRK:04X}" in l][:1])
    check("a2trace-sym annotation: $9999 -> unknown", "$9999=unknown" in r.stdout,
          [l for l in r.stdout.splitlines() if "9999" in l][:1])

    r = run([sys.executable, TOOLS / "a2trace-sym.py", "--root", fixt,
             "--bin", "msh", "4000", "9999"])
    check("a2trace-sym positional args: exit 0", r.returncode == 0)
    check("a2trace-sym positional: known + unknown",
          "_start" in r.stdout and "unknown" in r.stdout, r.stdout.strip())


def shell_checks(tmp):
    """bash -n plus no-op seed-wrapper resolution against fake scripts."""
    for name in ("a2build-fast.sh", "a2-seed-worktree", "seed-worktree.sh"):
        if not (TOOLS / name).is_file():
            print(f"SKIP  bash -n {name} (not shipped in public tree)")
            continue
        r = run(["bash", "-n", TOOLS / name])
        check(f"bash -n {name}", r.returncode == 0, r.stderr.strip())

    if not ((TOOLS / "a2-seed-worktree").is_file() and (TOOLS / "seed-worktree.sh").is_file()):
        print("SKIP  seed-wrapper checks (private lab seed helpers not shipped)")
        return

    # TARGET/scripts/seed-worktree.sh resolution (fake script, no mutation)
    target = tmp / "fake-target"
    (target / "scripts").mkdir(parents=True)
    fake = target / "scripts" / "seed-worktree.sh"
    fake.write_text("#!/bin/sh\necho FAKE-SEED \"$@\"\n")
    fake.chmod(0o755)
    r = run(["sh", TOOLS / "a2-seed-worktree", target], cwd=tmp)
    check("a2-seed-worktree resolves TARGET script",
          r.returncode == 0 and "FAKE-SEED" in r.stdout,
          (r.stdout + r.stderr).strip())

    # A2_SEED_SCRIPT override wins over TARGET discovery
    other = tmp / "override-seed.sh"
    other.write_text("#!/bin/sh\necho OVERRIDE-SEED \"$@\"\n")
    other.chmod(0o755)
    r = run(["sh", TOOLS / "a2-seed-worktree", target], cwd=tmp,
            env={"A2_SEED_SCRIPT": str(other)})
    check("a2-seed-worktree A2_SEED_SCRIPT override",
          r.returncode == 0 and "OVERRIDE-SEED" in r.stdout,
          (r.stdout + r.stderr).strip())

    # No seed script anywhere: refuse with a clear error, no side effects
    empty = tmp / "empty-cwd"
    empty.mkdir()
    r = run(["env", "A2_SEED_SCRIPT=", f"A2_SEED_MAIN={tmp / 'no-such-main'}",
             "sh", TOOLS / "a2-seed-worktree",
             str(tmp / "no-such-target")], cwd=empty)
    ok = (r.returncode != 0 and "no scripts/seed-worktree.sh found" in (
        r.stdout + r.stderr) and not (tmp / "no-such-target").exists())
    check("a2-seed-worktree refuses when unresolved", ok,
          (r.stdout + r.stderr).strip()[:80])

    # A2-1438: tools/seed-worktree.sh temp-dir self-test (--check writes
    # nothing, seeding idempotent, existing files kept, canonical passes).
    r = run(["bash", TOOLS / "seed-worktree.sh", "--self-test"])
    check("seed-worktree.sh --self-test (temp-dir)",
          r.returncode == 0 and "SELF-TEST PASS" in r.stdout,
          (r.stdout + r.stderr).strip()[:100])


def git_checks():
    """Nothing compiled, cached or backed up is tracked in tools/."""
    cand = run(["git", "-C", ROOT, "ls-files", "--cached", "--others",
                "--exclude-standard", "tools"])
    files = [l for l in cand.stdout.splitlines() if l.strip()]
    check("git: tools/ candidate files present", bool(files), f"{len(files)} files")
    bad = [p for p in files if FORBIDDEN_RE.search(p)]
    check("git: no compiled/cache/backup files eligible", not bad,
          ", ".join(bad[:4]))
    tracked = run(["git", "-C", ROOT, "ls-files", "tools"])
    tfiles = [l for l in tracked.stdout.splitlines() if l.strip()]
    tbad = [p for p in tfiles if FORBIDDEN_RE.search(p)]
    check("git ls-files tools/: clean", not tbad and bool(tfiles),
          f"{len(tfiles)} tracked; " + ", ".join(tbad[:4]) if tbad else
          f"{len(tfiles)} tracked")
    missing = [p for p in REQUIRED if p not in set(files)]
    check("git: required staged files present", not missing,
          ", ".join(missing[:4]))


def main():
    print(f"tools self-test -- {TOOLS}")
    with tempfile.TemporaryDirectory(prefix="a2-tools-selftest-") as td:
        tmp = Path(td)
        exe = build_twice(tmp)
        if exe.is_file():
            smoke_emu65(exe, tmp)
            smoke_sim65(tmp)
        else:
            check("a2emu65 smoke skipped (no binary)", False)
        trace_sym(tmp)
        shell_checks(tmp)
    git_checks()
    total = PASSES + len(FAILS)
    if FAILS:
        print(f"\nRESULT: FAIL ({len(FAILS)}/{total} checks failed)")
        for f in FAILS:
            print(f"  - {f}")
        return 1
    print(f"\nRESULT: PASS ({total} checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
