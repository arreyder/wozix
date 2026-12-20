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
    "scripts/integration-gate.sh",
    "scripts/test_woodpecker_pipeline.py",
    "scripts/os-dogfood-score.py",
    "tests/ephyra/scripts/check-ci-pipeline.py",
    "tests/ephyra/scripts/check-campaign-manifest.py",
    "scripts/rock-doctor.py",
]

_SKIP_ECHO = re.compile(r"^\s*(echo|printf)\b.*\bSKIP\b", re.I)
_EXIT0 = re.compile(r"^\s*exit\s+0\b")
_SKIPTEST = re.compile(r"SkipTest")


def scan_text(text):
    """Return list of silent-pass findings in gate source text."""
    findings = []
    lines = text.splitlines()
    guarded = ("A2_ALLOW_SKIP" in text or "skip_or_fail" in text
               or "note_skip" in text or "fail_if_skipped" in text)
    for i, line in enumerate(lines):
        if _SKIP_ECHO.match(line):
            # A SKIP echo followed within 2 lines by a bare `exit 0`
            # (and no A2_ALLOW_SKIP guard anywhere in the file) is a
            # silent pass. Guarded files use skip_or_fail/note_skip.
            for j in range(i + 1, min(i + 3, len(lines))):
                if _EXIT0.match(lines[j]) and not guarded:
                    findings.append(
                        "line %d: SKIP echo followed by bare 'exit 0' "
                        "with no A2_ALLOW_SKIP/skip-guard guard" % (j + 1))
                    break
        if _SKIPTEST.search(line) and "A2_ALLOW_SKIP" not in text:
            findings.append(
                "line %d: unittest.SkipTest without A2_ALLOW_SKIP guard"
                % (i + 1))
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
    return 1 if bad else 0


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
