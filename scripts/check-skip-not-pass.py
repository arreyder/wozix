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
    "scripts/run-host-dropins.sh",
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
    "scripts/test-ci-isolation-provenance.py",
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


_CORE_GUARD = re.compile(r"\bulimit\s+-c\s+0\b")
_CORE_READBACK = re.compile(r"\$\(\s*ulimit\s+-c\s*\)|`\s*ulimit\s+-c\s*`")
_CORE_ZERO_CMP = re.compile(r"(?:==|=|!=|-eq|-ne)\s*[\"']?0\b")
_CORE_RISK = re.compile(r"^\s*(?:run\b|cargo\s+(?:build|test|run)\b)")
_YAML_CORE_RISK = re.compile(r"\bcargo\s+(?:build|test|run)\b|\ba2-ephyra\b.*\bcampaign\b")


def _active_lines(text):
    return [(n, line) for n, line in enumerate(text.splitlines(), 1)
            if not line.lstrip().startswith("#")]


def _first_active_core_guard(text):
    for n, line in _active_lines(text):
        if _CORE_GUARD.search(line):
            return n, line
    return None, None


def _has_core_readback(text):
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.lstrip().startswith("#") or not _CORE_READBACK.search(line):
            continue
        if _CORE_ZERO_CMP.search(line) or _CORE_ZERO_CMP.search(
                "\n".join(lines[i + 1:i + 3])):
            return True
    return False


def _line_has_core_readback(line):
    return bool(_CORE_READBACK.search(line) and _CORE_ZERO_CMP.search(line))


def _core_guard_findings(rel, text):
    """Presence + position (before cargo/run) of RLIMIT_CORE=0."""
    findings = []
    gline, _ = _first_active_core_guard(text)
    if gline is None:
        return ["%s lost RLIMIT_CORE=0 (ulimit -c 0)" % rel]
    for n, line in _active_lines(text):
        if _CORE_RISK.search(line):
            if gline > n:
                findings.append(
                    "%s ulimit -c 0 (line %d) appears after core-capable "
                    "command (line %d)" % (rel, gline, n))
            break
    return findings


def _trunk_core_tmp_findings(trunk):
    findings = []
    gline, _ = _first_active_core_guard(trunk)
    if gline is None:
        findings.append("test-trunk-ci.sh lost RLIMIT_CORE=0 (ulimit -c 0)")
    else:
        for n, line in _active_lines(trunk):
            if _CORE_RISK.search(line):
                if gline > n:
                    findings.append(
                        "test-trunk-ci.sh ulimit -c 0 (line %d) appears after "
                        "core-capable command (line %d)" % (gline, n))
                break
    if not _has_core_readback(trunk):
        findings.append("test-trunk-ci.sh lost RLIMIT_CORE=0 readback "
                        "assertion (ulimit -c)")
    if "trap 'rm -rf -- \"$TMPDIR\"' EXIT" not in trunk:
        findings.append("test-trunk-ci.sh lost zero-leak TMPDIR cleanup trap")
    if "CARGO_TARGET_DIR must be outside /tmp" not in trunk:
        findings.append("test-trunk-ci.sh lost CARGO_TARGET_DIR /tmp guard")
    if "TMPDIR must be outside /tmp" not in trunk:
        findings.append("test-trunk-ci.sh lost TMPDIR /tmp guard (A2-2346 G3)")
    if not re.search(r"make_private_tmpdir\(\)\s*\{", trunk):
        findings.append("test-trunk-ci.sh lost private trapped TMPDIR helper")
    if len(re.findall(r"^\s*make_private_tmpdir\s*$", trunk, re.M)) < 2:
        findings.append("test-trunk-ci.sh host-only/full modes must both use "
                        "private trapped TMPDIR")
    if "run bash scripts/test-tmp-guards-host.sh" not in trunk:
        findings.append("test-trunk-ci.sh lost test-tmp-guards-host.sh "
                        "host-only gate (A2-2322)")
    return findings


def _command_entries(block):
    lines = block.splitlines()
    try:
        start = next(i for i, line in enumerate(lines)
                     if line.strip() == "commands:")
    except StopIteration:
        return []
    entries = []
    current = None
    for line in lines[start + 1:]:
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        indent = len(line) - len(line.lstrip())
        if indent <= 4 and current is not None:
            break
        if line.lstrip().startswith("- "):
            if current is not None:
                entries.append(current)
            current = line.lstrip()[2:].strip()
        elif current is not None:
            current += "\n" + line.strip()
    if current is not None:
        entries.append(current)
    return entries


def _woodpecker_core_findings(wp):
    """G1 readback + position and G2 inline tier3 guards in .ci.yml."""
    findings = []
    for n, line in _active_lines(wp):
        if _CORE_GUARD.search(line) and not _line_has_core_readback(line):
            findings.append(".ci.yml line %d: ulimit -c 0 lacks "
                            "ulimit -c readback" % n)
    steps = re.split(r"^  - name: ", wp, flags=re.M)[1:]
    if not steps:
        findings.append(".ci.yml has no steps")
    for block in steps:
        name = block.splitlines()[0].strip()
        if "commands:" not in block:
            continue
        cmds = _command_entries(block)
        if not cmds:
            findings.append(".ci.yml step %s has no commands" % name)
            continue
        first = cmds[0]
        if not _CORE_GUARD.search(first) or not _line_has_core_readback(first):
            findings.append(
                ".ci.yml step %s first command lacks RLIMIT_CORE=0 "
                "guard/readback" % name)
        for n, line in _active_lines(block):
            risk = _YAML_CORE_RISK.search(line)
            if not risk:
                continue
            gm = _CORE_GUARD.search(line)
            if not gm or not _line_has_core_readback(line):
                findings.append(
                    ".ci.yml step %s core-capable command lacks "
                    "inline ulimit -c 0 + readback (line %d, A2-2346 G2)"
                    % (name, n))
                continue
            if gm.start() > risk.start():
                findings.append(
                    ".ci.yml step %s ulimit -c 0 after core-capable "
                    "command (line %d)" % (name, n))
            rm = _CORE_READBACK.search(line)
            if rm and rm.start() > risk.start():
                findings.append(
                    ".ci.yml step %s ulimit -c readback after "
                    "core-capable command (line %d)" % (name, n))
    return findings


def gate_paths(root):
    return GATES + [str(p.relative_to(root))
                    for p in sorted((root / "scripts/host-tests.d").glob("*"))
                    if p.suffix in (".py", ".sh")]


def live_scan():
    bad = 0
    for rel in gate_paths(ROOT):
        path = ROOT / rel
        if not path.is_file():
            if rel in ("scripts/test-trunk-ci.sh", "scripts/test_woodpecker_pipeline.py", "scripts/test-ci-isolation-provenance.py"):
                continue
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
        "scripts/run-host-dropins.sh",
        "scripts/integration-gate.sh",
        "scripts/test-direct-workstation.sh",
        "scripts/test-direct-minix.sh",
        "scripts/test-noinit-dirty-mem.sh",
        "scripts/test-msh.sh",
        "scripts/test-a2boot.sh",
        "scripts/test-65c02-code.sh",
        "scripts/test-tmp-guards-host.sh",
    ):
        path = ROOT / rel
        if not path.is_file():
            if rel in ("scripts/test-trunk-ci.sh", "scripts/test_woodpecker_pipeline.py", "scripts/test-ci-isolation-provenance.py"):
                continue
            fail("missing gate %s" % rel)
            continue
        text = path.read_text(encoding="utf-8", errors="replace")
        for msg in _core_guard_findings(rel, text):
            fail(msg)
    trunk_path = ROOT / "scripts/test-trunk-ci.sh"
    if trunk_path.is_file():
        trunk = trunk_path.read_text()
        for msg in _trunk_core_tmp_findings(trunk):
            fail(msg)
    wp_dir = ROOT / ".ci"
    if wp_dir.is_dir():
        wp = "\n".join(f.read_text() for f in sorted(wp_dir.glob("*.yaml")))
    elif (ROOT / ".ci.yml").is_file():
        wp = (ROOT / ".ci.yml").read_text()
    else:
        wp = None
    if wp is not None:
        if "/tmp" in wp:
            fail(".ci.yml still uses /tmp (zero-leak /tmp guard)")
        for msg in _woodpecker_core_findings(wp):
            fail(msg)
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
        p = Path(td) / "scripts/host-tests.d/bad.sh"
        p.parent.mkdir(parents=True)
        p.write_text('echo "SKIP"\nexit 0\n')
        if str(p.relative_to(td)) not in gate_paths(Path(td)) or not scan_text(p.read_text()):
            bad += 1
            print("check-skip-not-pass: FAIL self-test on-disk bad fixture")

    # A2-2358: RLIMIT_CORE=0 position/readback + host-only TMPDIR guard fixtures.
    core_shell_good = (
        "ulimit -c 0\n"
        "run bash scripts/test-tmp-guards-host.sh\n")
    core_shell_bad = (
        "run bash scripts/test-tmp-guards-host.sh\n"
        "ulimit -c 0\n")
    trunk_good = (
        "ulimit -c 0\n"
        "if [[ \"$(ulimit -c)\" != 0 ]]; then echo bad; exit 1; fi\n"
        "if [[ -n ${TMPDIR:-} ]]; then\n"
        "    case \"$(realpath -m \"$TMPDIR\")\" in\n"
        "        /tmp|/tmp/*) echo \"trunk CI: TMPDIR must be outside /tmp\" >&2; exit 1 ;;\n"
        "    esac\n"
        "fi\n"
        "if [[ -n ${CARGO_TARGET_DIR:-} ]]; then\n"
        "    case \"$(realpath -m \"$CARGO_TARGET_DIR\")\" in\n"
        "        /tmp|/tmp/*) echo \"trunk CI: CARGO_TARGET_DIR must be outside /tmp\" >&2; exit 1 ;;\n"
        "    esac\n"
        "fi\n"
        "make_private_tmpdir() {\n"
        "    export TMPDIR\n"
        "    TMPDIR=$(mktemp -d \"$out/tmp.XXXXXXXX\")\n"
        "    trap 'rm -rf -- \"$TMPDIR\"' EXIT\n"
        "}\n"
        "if [[ $mode == --host-only ]]; then\n"
        "    make_private_tmpdir\n"
        "    run bash scripts/test-tmp-guards-host.sh\n"
        "    exit 0\n"
        "fi\n"
        "make_private_tmpdir\n"
        "run bash x\n")
    trunk_bad_readback = trunk_good.replace(
        "if [[ \"$(ulimit -c)\" != 0 ]]; then echo bad; exit 1; fi\n", "")
    trunk_bad_tmpdir_guard = trunk_good.replace(
        "TMPDIR must be outside /tmp", "TMPDIR guard removed")
    trunk_bad_hostonly_tmp = trunk_good.replace(
        "    make_private_tmpdir\n    run bash scripts/test-tmp-guards-host.sh\n",
        "    run bash scripts/test-tmp-guards-host.sh\n")
    wp_good = (
        "steps:\n"
        "  - name: trunk-ci\n"
        "    commands:\n"
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ]'\n"
        "      - bash scripts/test-trunk-ci.sh --full\n"
        "  - name: tier3-nightly-rock-campaign\n"
        "    commands:\n"
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ]'\n"
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ] && cargo build --offline'\n"
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ] && "
        "\"$${CARGO_TARGET_DIR:-tests/ephyra/target}/debug/a2-ephyra\" "
        "campaign --cases 300'\n")
    wp_bad_tier3_inline = wp_good.replace(
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ] && cargo build --offline'\n",
        "      - 'cargo build --offline'\n")
    wp_bad_first_readback = wp_good.replace(
        "      - 'ulimit -c 0 && [ \"$(ulimit -c)\" = 0 ]'\n",
        "      - 'ulimit -c 0'\n", 1)
    guard_cases = [
        ("good: shell core guard before run",
         _core_guard_findings("good.sh", core_shell_good), False),
        ("bad: shell core guard after run",
         _core_guard_findings("bad.sh", core_shell_bad), True),
        ("good: trunk core readback + host/full TMPDIR",
         _trunk_core_tmp_findings(trunk_good), False),
        ("bad: trunk core readback missing",
         _trunk_core_tmp_findings(trunk_bad_readback), True),
        ("bad: trunk TMPDIR /tmp guard missing",
         _trunk_core_tmp_findings(trunk_bad_tmpdir_guard), True),
        ("bad: trunk host-only TMPDIR setup missing",
         _trunk_core_tmp_findings(trunk_bad_hostonly_tmp), True),
        ("good: ci step + tier3 inline core guards",
         _woodpecker_core_findings(wp_good), False),
        ("bad: ci tier3 command lacks inline guard",
         _woodpecker_core_findings(wp_bad_tier3_inline), True),
        ("bad: ci step guard lacks readback",
         _woodpecker_core_findings(wp_bad_first_readback), True),
    ]
    for name, findings, expect in guard_cases:
        got = bool(findings)
        if got != expect:
            bad += 1
            print("check-skip-not-pass: FAIL self-test %s: findings=%s want bad=%s"
                  % (name, findings, expect))
        else:
            print("check-skip-not-pass: ok self-test %s" % name)
    if bad:
        print("check-skip-not-pass: SELF-TEST FAIL (%d)" % bad)
        return 1
    print("check-skip-not-pass: SELF-TEST PASS (%d fixtures)"
          % (len(cases) + len(guard_cases)))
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
