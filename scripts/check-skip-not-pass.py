#!/usr/bin/env python3
"""SKIP != PASS gate (A2-2180).

Audits the mandatory HOST/CI gates for silent-pass-on-SKIP paths: a
required check that prints SKIP and exits 0, or a unittest that skips
when a dependency is missing, without an explicit A2_ALLOW_SKIP escape
hatch. Live mode scans the gate list below; --self-test proves the
scanner with known-good and known-bad fixtures (0 boots, HOST only).

Usage:
    python3 -I -B scripts/check-skip-not-pass.py [--self-test]
Exit 0 iff every scanned gate is guarded (or, in --self-test mode,
every fixture is classified correctly).
"""
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Mandatory gates whose SKIP behaviour this audit owns. Each must either
# contain no SKIP/exit-0 path, or guard it with A2_ALLOW_SKIP / the
# scripts/lib/skip-guard.sh helpers.
GATES = [
    "scripts/test-host-scripts.sh",
    "scripts/test-direct-workstation.sh",
    "scripts/test-direct-minix.sh",
    "scripts/test-noinit-dirty-mem.sh",
    "scripts/test-msh.sh",
    "scripts/test-a2boot.sh",
    "scripts/test-trunk-ci.sh",
    "scripts/test-os-dogfood.sh",
    "scripts/test-tmp-guards-host.sh",
    "scripts/test-65c02-code.sh",
    "scripts/lib/skip-guard.sh",
    "scripts/integration-gate.sh",
    "scripts/test_woodpecker_pipeline.py",
    "scripts/os-dogfood-score.py",
    "tests/ephyra/scripts/check-ci-pipeline.py",
    "tests/ephyra/scripts/check-campaign-manifest.py",
    "scripts/rock-doctor.py",
]

_SKIP_ECHO = re.compile(r"^\s*(echo|printf|print)\b.*\bSKIP\b", re.I)
_EXIT0 = re.compile(r"\b(exit\s+0|return\s+0|sys\.exit\(\s*0\s*\)|exit\(\s*0\s*\))(?![\d)])")
_SKIPTEST = re.compile(r"SkipTest")
# Lines after a SKIP report in which a pass-exit still belongs to the
# same conditional (comments/blanks/fi included). A2-2222: widened from
# 2 so `echo SKIP; ...; fi; exit 0` cannot evade the scan, and a guard
# only counts when it is proximal to that SKIP (a guard elsewhere in
# the file must not whitewash an unrelated bare SKIP).
_WINDOW = 6


def scan_text(text):
    """Return list of silent-pass findings in gate source text."""
    findings = []
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if _SKIPTEST.search(line):
            window = lines[max(0, i - 5):i + 1]
            if not any("A2_ALLOW_SKIP" in w for w in window):
                findings.append(
                    "line %d: unittest.SkipTest without proximal "
                    "A2_ALLOW_SKIP guard" % (i + 1))
            continue
        if not _SKIP_ECHO.match(line):
            continue
        # Summary lines that merely mention SKIP as a rejected fixture
        # (`... PASS (...; SKIP rejected)`) are success reports, not
        # skip reports.
        if "PASS" in line:
            continue
        if "skip_or_fail" in line or "note_skip" in line:
            continue
        # Same-line pass-exit: `echo "SKIP ..."; exit 0`.
        tail = line.split("SKIP", 1)[-1]
        m = re.search(r"[;|&]\s*(exit\s+0|return\s+0)\b", tail)
        if m:
            findings.append(
                "line %d: SKIP report followed by same-line bare '%s' "
                "with no proximal A2_ALLOW_SKIP guard" % (i + 1, m.group(1)))
            continue
        guarded = any("A2_ALLOW_SKIP" in w
                      for w in lines[max(0, i - 2):i + 1])
        for j in range(i + 1, min(i + 1 + _WINDOW, len(lines))):
            nxt = lines[j]
            if "A2_ALLOW_SKIP" in nxt:
                guarded = True
            if _EXIT0.search(nxt) and not guarded:
                findings.append(
                    "line %d: SKIP report followed within %d lines by "
                    "bare '%s' with no proximal A2_ALLOW_SKIP guard"
                    % (j + 1, _WINDOW, nxt.strip()))
                break
    return findings


def live_scan():
    bad = 0
    for rel in GATES:
        path = ROOT / rel
        if not path.is_file():
            print("check-skip-not-pass: FAIL missing gate %s" % rel)
            bad += 1
            continue
        findings = scan_text(path.read_text(encoding="utf-8", errors="replace"))
        if findings:
            bad += 1
            for f in findings:
                print("check-skip-not-pass: FAIL %s: %s" % (rel, f))
        else:
            print("check-skip-not-pass: ok %s" % rel)
    # Known-good strictness spot-checks (already-correct gates).
    score = (ROOT / "scripts/os-dogfood-score.py").read_text()
    if "args.strict and bad" not in score:
        print("check-skip-not-pass: FAIL os-dogfood-score.py lost --strict exit")
        bad += 1
    bad += _check_core_and_tmp()
    return 1 if bad else 0


def _check_core_and_tmp():
    """RLIMIT_CORE=0 + zero-leak /tmp guards on the mandatory gates."""
    bad = 0

    def fail(msg):
        nonlocal bad
        bad += 1
        print("check-skip-not-pass: FAIL %s" % msg)

    for rel in (
        "scripts/test-trunk-ci.sh",
        "scripts/test-os-dogfood.sh",
        "scripts/test-host-scripts.sh",
        "scripts/integration-gate.sh",
        "scripts/test-direct-workstation.sh",
        "scripts/test-direct-minix.sh",
        "scripts/test-noinit-dirty-mem.sh",
        "scripts/test-msh.sh",
        "scripts/test-a2boot.sh",
        "scripts/test-65c02-code.sh",
        "scripts/test-tmp-guards-host.sh",
    ):
        text = (ROOT / rel).read_text(encoding="utf-8", errors="replace")
        if "ulimit -c 0" not in text:
            fail("%s lost RLIMIT_CORE=0 (ulimit -c 0)" % rel)
    trunk = (ROOT / "scripts/test-trunk-ci.sh").read_text()
    if "trap 'rm -rf -- \"$TMPDIR\"' EXIT" not in trunk:
        fail("test-trunk-ci.sh lost zero-leak TMPDIR cleanup trap")
    if "CARGO_TARGET_DIR must be outside /tmp" not in trunk:
        fail("test-trunk-ci.sh lost CARGO_TARGET_DIR /tmp guard")
    if "run bash scripts/test-tmp-guards-host.sh" not in trunk:
        fail("test-trunk-ci.sh lost test-tmp-guards-host.sh host-only gate (A2-2322)")
    wp = (ROOT / ".ci.yml").read_text()
    if "/tmp" in wp:
        fail(".ci.yml still uses /tmp (zero-leak /tmp guard)")
    steps = re.split(r"^  - name: ", wp, flags=re.M)[1:]
    for block in steps:
        name = block.splitlines()[0].strip()
        if "commands:" in block and "ulimit -c 0" not in block:
            fail(".ci.yml step %s lost ulimit -c 0" % name)
    return bad


def self_test():
    cases = [
        # (name, text, expect_findings)
        ("bad: SKIP then bare exit 0",
         'if [ ! -f x ]; then\n    echo "foo: SKIP (missing)"\n    exit 0\nfi\n', True),
        ("good: skip_or_fail guard",
         '. "$ROOT/scripts/lib/skip-guard.sh"\nskip_or_fail "needs x"\n', False),
        ("good: A2_ALLOW_SKIP guard",
         'echo "foo: SKIP (missing)"\n[ "${A2_ALLOW_SKIP:-0}" = "1" ] && exit 0\n', False),
        ("bad: unguarded SkipTest",
         'raise unittest.SkipTest("PyYAML not installed")\n', True),
        ("good: guarded SkipTest",
         'if os.environ.get("A2_ALLOW_SKIP") == "1":\n'
         '    raise unittest.SkipTest("PyYAML not installed")\n', False),
        ("good: no SKIP at all",
         'echo PASS\nexit 0\n', False),
        ("bad: SKIP echo, exit 0 two lines later",
         'echo "SKIP: no vrEmu6502"\n# comment\n    exit 0\n', True),
        ("bad: same-line SKIP; exit 0",
         'echo "SKIP: missing tool"; exit 0\n', True),
        ("bad: SKIP then return 0 (function)",
         'echo "SKIP: no core"\n    return 0\n', True),
        ("bad: python print SKIP then sys.exit(0)",
         'print("SKIP: no PyYAML")\nsys.exit(0)\n', True),
        ("bad: SKIP, exit 0 five lines later (past fi)",
         'echo "SKIP: not built"\n# a\n# b\n# c\nfi\nexit 0\n', True),
        ("bad: distant guard does not whitewash bare SKIP",
         'skip_or_fail "needs x"\necho "unrelated: SKIP missing"\nexit 0\n', True),
        ("good: proximal guard before exit 0",
         'echo "SKIP: missing"\nif [ "${A2_ALLOW_SKIP:-0}" = "1" ]; then\n    exit 0\nfi\n', False),
        ("good: SKIP then exit 1 (required failure)",
         'echo "SKIP: missing"\nexit 1\n', False),
    ]
    bad = 0
    for name, text, expect in cases:
        got = bool(scan_text(text))
        if got != expect:
            bad += 1
            print("check-skip-not-pass: FAIL self-test %s: findings=%s want %s"
                  % (name, got, expect))
        else:
            print("check-skip-not-pass: ok self-test %s" % name)
    # Fixture files on disk, as the live scan would see them.
    with tempfile.TemporaryDirectory(prefix="a2-skip-not-pass-") as td:
        p = Path(td) / "bad.sh"
        p.write_text('echo "SKIP"\nexit 0\n')
        if not scan_text(p.read_text()):
            bad += 1
            print("check-skip-not-pass: FAIL self-test on-disk bad fixture")
    if bad:
        print("check-skip-not-pass: SELF-TEST FAIL (%d)" % bad)
        return 1
    print("check-skip-not-pass: SELF-TEST PASS (%d fixtures)" % len(cases))
    return 0


def main(argv):
    if "--self-test" in argv:
        return self_test()
    if argv:
        print("usage: %s [--self-test]" % sys.argv[0], file=sys.stderr)
        return 2
    return live_scan()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
