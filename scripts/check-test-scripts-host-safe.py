#!/usr/bin/env python3
"""HOST-safe guard for scripts/test-*.sh (A2-1409).

The lab rule (A2-1407): a test script whose name does not contain
``mame``/``emu``/``bench`` must be HOST-only by default -- it may boot
MAME or a container only when the caller passes an explicit ``--emu``
flag.  This checker is the mechanical gate for that rule: it scans
``scripts/test-*.sh`` and fails when an emulator/container invocation is
reachable without the guard.

Recognised invocations (outside comments, ``say``/``echo``/``printf`` and
``mame_cmd=(`` array definitions):

  * ``scripts/emu-run.sh ...`` (or a bare ``emu-run.sh``)
  * ``docker run|create|start|exec``
  * ``"${mame_cmd[@]}"`` / ``"${mame_cc65[@]}"`` / ``"${mame_llvm[@]}"``

A script is compliant when it parses ``--emu``, defines ``EMU`` and gates
on it (``EMU=0`` + ``!EMU`` / ``((EMU))``); the gate is required to sit
before the first invocation.  Exempt names skip the check entirely.

  scripts/check-test-scripts-host-safe.py            # scan the repo
  scripts/check-test-scripts-host-safe.py --self-test
      Synthetic compliant + deliberately broken scripts in a temp dir.

Exit 0 iff every scanned script is compliant.  No MAME, no Docker, no I/O
outside the tree/temp dir.
"""
import argparse
import os
import re
import sys
import tempfile

EXEMPT = ("mame", "emu", "bench")
INVOKE = (
    ("emu-run", re.compile(r'(?<![\w-])(?:scripts/)?emu-run\.sh\b')),
    ("docker", re.compile(r'\bdocker\s+(?:run|create|start|exec)\b')),
    ("mame_cmd",
     re.compile(r'"\s*\$\{mame_(?:cmd|cc65|llvm)(?:\[@\])?\}"')),
)
SKIP_PREFIX = re.compile(r'^\s*(?:#|say\b|echo\b|printf\b)')
ARRAY_DEF = re.compile(r'^\s*[A-Za-z_][A-Za-z0-9_]*=\(')


def invocations(text):
    """Return [(lineno, kind, line)] for reachable boot invocations.

    ``emu-run.sh ... --preflight-only`` is not a boot: emu-run.sh exits right
    after the image-sha preflight (line ~85), before any container/MAME call.
    A HOST self-test may run that shape ungated (A2-1474)."""
    out = []
    for n, line in enumerate(text.splitlines(), 1):
        if SKIP_PREFIX.match(line) or ARRAY_DEF.match(line):
            continue
        for kind, rx in INVOKE:
            if not rx.search(line):
                continue
            if kind == "emu-run" and "--preflight-only" in line:
                break
            out.append((n, kind, line.strip()))
            break
    return out


def guard_state(text):
    """(has --emu flag, has EMU default, has a !EMU/EMU gate)."""
    has_flag = bool(re.search(r'--emu\)|--emu\b', text)) and \
        bool(re.search(r'\bEMU\b', text))
    has_default = bool(re.search(r'^\s*EMU=0\s*$', text, re.M))
    has_gate = bool(re.search(r'!\s*EMU|\(\s*EMU\s*\)|EMU\s*==\s*1|EMU\s*!=\s*0', text))
    return has_flag, has_default, has_gate


def check_file(path):
    """Return a list of human-readable violations for one script."""
    name = os.path.basename(path)
    if any(k in name for k in EXEMPT):
        return []
    text = open(path, encoding="utf-8", errors="replace").read()
    calls = invocations(text)
    if not calls:
        return []
    has_flag, has_default, has_gate = guard_state(text)
    if has_flag and has_default and has_gate:
        # The gate must come before the first invocation (a guard at EOF is
        # no guard); require a !EMU/EMU branch line before that line.
        first = calls[0][0]
        head = "\n".join(text.splitlines()[:first])
        if re.search(r'!\s*EMU|if\s+\(\(\s*EMU', head):
            return []
        return ["%s:%d: emulator call before the EMU gate" % (name, first)]
    missing = []
    if not has_flag:
        missing.append("no --emu flag")
    if not has_default:
        missing.append("no EMU=0 default")
    if not has_gate:
        missing.append("no !EMU/EMU gate")
    return ["%s: %s but invokes %s at line %d" %
            (name, ", ".join(missing), calls[0][1], calls[0][0])]


def check_tree(root):
    sdir = os.path.join(root, "scripts")
    if not os.path.isdir(sdir):
        return ["%s: no scripts/ directory" % root]
    files = sorted(f for f in os.listdir(sdir)
                   if f.startswith("test-") and f.endswith(".sh"))
    bad = []
    for f in files:
        bad.extend(check_file(os.path.join(sdir, f)))
    return bad


def self_test():
    checks = fails = 0

    def check(cond, what):
        nonlocal checks, fails
        checks += 1
        if not cond:
            fails += 1
            print("FAIL: " + what)

    with tempfile.TemporaryDirectory() as tmp:
        sd = os.path.join(tmp, "scripts")
        os.makedirs(sd)

        def write(name, body):
            open(os.path.join(sd, name), "w").write(body)

        write("test-good.sh", """#!/usr/bin/env bash
EMU=0
for arg in "$@"; do case "$arg" in --emu) EMU=1 ;; esac; done
if ((!EMU)); then echo HOST-only PASS; exit 0; fi
scripts/emu-run.sh -i x -o y
""")
        write("test-bad.sh", """#!/usr/bin/env bash
scripts/emu-run.sh -i x -o y
""")
        write("test-docker-bad.sh", """#!/usr/bin/env bash
docker run --rm apple2-lab:dev true
""")
        write("test-array-bad.sh", """#!/usr/bin/env bash
mame_cmd=( scripts/emu-run.sh -i x -o y )
"${mame_cmd[@]}"
""")
        write("test-none.sh", """#!/usr/bin/env bash
echo only host checks
""")
        write("test-foo-mame.sh", """#!/usr/bin/env bash
scripts/emu-run.sh -i x -o y
""")
        write("test-guard-after.sh", """#!/usr/bin/env bash
EMU=0
scripts/emu-run.sh -i x -o y
for arg in "$@"; do case "$arg" in --emu) EMU=1 ;; esac; done
if ((!EMU)); then exit 0; fi
""")
        write("test-commented.sh", """#!/usr/bin/env bash
# scripts/emu-run.sh is documented here only
echo 'scripts/emu-run.sh is printed, not run'
""")
        write("test-preflight.sh", """#!/usr/bin/env bash
out=$(scripts/emu-run.sh -i x -o y --preflight-only 2>&1); rc=$?
[ $rc -ne 0 ] || exit 1
""")
        bad = check_tree(tmp)
        joined = "\n".join(bad)
        check(any("test-bad.sh" in b for b in bad), "unconditional emu-run is flagged")
        check(any("test-docker-bad.sh" in b for b in bad), "unconditional docker is flagged")
        check(any("test-array-bad.sh" in b for b in bad), "mame_cmd expansion is flagged")
        check(any("test-guard-after.sh" in b for b in bad), "a gate after the call is flagged")
        check("test-good.sh" not in joined, "the gated script passes")
        check("test-none.sh" not in joined, "a host-only script passes")
        check("test-foo-mame.sh" not in joined, "an exempt name is skipped")
        check("test-commented.sh" not in joined, "comments/echo are not invocations")
        check("test-preflight.sh" not in joined, "--preflight-only is not a boot")
        check(len(bad) == 4, "exactly the four broken scripts are reported")

        # The gate must be recognised in the two real shapes (STAGE_ONLY || !EMU
        # and tar-safety's CHECK_ONLY || !EMU).
        write("test-good2.sh", """#!/usr/bin/env bash
STAGE_ONLY=0
EMU=0
for arg in "$@"; do case "$arg" in --stage-only) STAGE_ONLY=1 ;; --emu) EMU=1 ;; esac; done
if ((STAGE_ONLY || !EMU)); then echo HOST-only PASS; exit 0; fi
scripts/emu-run.sh -i x -o y
""")
        write("test-good3.sh", """#!/usr/bin/env bash
CHECK_ONLY=0
EMU=0
for arg in "$@"; do case "$arg" in --check-only) CHECK_ONLY=1 ;; --emu) EMU=1 ;; esac; done
if ((CHECK_ONLY || !EMU)); then exit 0; fi
docker run --rm x true
""")
        bad2 = [b for b in check_tree(tmp)
                if "test-good2.sh" in b or "test-good3.sh" in b]
        check(not bad2, "both real gate shapes pass")

    print("check-test-scripts-host-safe: SELF-TEST %s (%d checks, %d failed)" %
          ("PASS" if not fails else "FAIL", checks, fails))
    return 0 if not fails else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--root", default=os.path.dirname(
        os.path.dirname(os.path.abspath(__file__))),
        help="repo root (default: parent of scripts/)")
    ap.add_argument("--verbose", action="store_true")
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    sdir = os.path.join(a.root, "scripts")
    files = sorted(f for f in os.listdir(sdir)
                   if f.startswith("test-") and f.endswith(".sh"))
    scanned = [f for f in files if not any(k in f for k in EXEMPT)]
    bad = check_tree(a.root)
    if a.verbose:
        print("scanned %d test scripts (%d exempt by name)" %
              (len(scanned), len(files) - len(scanned)))
        for f in scanned:
            print("  " + f)
    if bad:
        for b in bad:
            print("FAIL: " + b)
        print("check-test-scripts-host-safe: FAIL (%d violation(s))" % len(bad))
        return 1
    print("check-test-scripts-host-safe: PASS (%d host-safe scripts; %d exempt)" %
          (len(scanned), len(files) - len(scanned)))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
