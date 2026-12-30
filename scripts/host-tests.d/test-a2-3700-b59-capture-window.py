#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3700: Bank-59 capture window must start at $BCE0, never below it.

A2-3676 moved the fixed ABI page (including the live $BCD0-$BCDF mailbox) to
$BCB0-$BCDF, so the gated 800 B C stack window is $BCE0-$BFFF.  Every guest
`mem -b 59` stack dump must cover exactly that window (or more above it), and
the capture checkers must score the same window; the synthetic checker tests
pin both the live-mailbox ignore and the bottom guard-band fail-closed cases.
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "scripts"
STACK_BASE = 0xBCE0
STACK_LEN = 0xC000 - STACK_BASE  # 800 B
EXPECTED_DUMPS = {"soak-a2925-p4.msh", "a2940-tail.msh", "a2941-run.msh"}


def case_static_dump_window():
    hits = {}
    for path in sorted(SCRIPTS.rglob("*.msh")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for lineno, line in enumerate(text.splitlines(), 1):
            m = re.search(r"\bmem\s+-b\s+59\s+\$?([0-9A-Fa-f]+)\s+(\d+)\b", line)
            if not m:
                continue
            addr = int(m.group(1), 16)
            length = int(m.group(2), 10)
            assert addr >= STACK_BASE, (
                f"{path.relative_to(ROOT)}:{lineno}: bank-59 stack dump starts at "
                f"${addr:04X}, below the ${STACK_BASE:04X} gate floor"
            )
            assert addr == STACK_BASE and length >= STACK_LEN, (
                f"{path.relative_to(ROOT)}:{lineno}: bank-59 stack dump must start at "
                f"${STACK_BASE:04X} and cover the {STACK_LEN} B window, got "
                f"${addr:04X} len={length}"
            )
            hits[path.name] = (addr, length)
    assert EXPECTED_DUMPS <= set(hits), (
        f"missing bank-59 stack dump scripts: {sorted(EXPECTED_DUMPS - set(hits))}"
    )
    for name in sorted(EXPECTED_DUMPS):
        print(f"PASS {name} dumps ${hits[name][0]:04X} len={hits[name][1]} "
              f"(covers ${STACK_BASE:04X}-$BFFF)")


def case_checker_suites():
    for name in ("test_check_a2925_captures.py", "test_check_a2940_captures.py"):
        r = subprocess.run(
            [sys.executable, "-I", "-B", str(SCRIPTS / name)],
            capture_output=True, text=True, timeout=120,
        )
        stem = name[:-3]
        assert r.returncode == 0 and f"{stem}: PASS" in r.stdout, (
            f"{name} failed rc={r.returncode}\nSTDOUT:\n{r.stdout}\nSTDERR:\n{r.stderr}"
        )
        print(f"PASS {name} ({stem}: PASS)")


def main():
    case_static_dump_window()
    case_checker_suites()
    print("PASS: A2-3700 Bank-59 capture window $BCE0 (2/2)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
