#!/usr/bin/env python3
"""check_rtl_log.py — reject an RTL testbench log that contains a FAIL.

`vvp` exits 0 after `$stop`/`$finish`, so a testbench that prints `FAIL`
could still satisfy the `&&` chain in `make rtl-check` (A2-1887 finding:
`tb_a2fpga_regs` printed `FAIL LANE1_SEED write` while the gate passed).
This checker reads a captured log, rejects any line carrying a FAIL
token, and requires the expected PASS banner.

`--selftest` injects a FAIL line and asserts rejection (and that a clean
log is accepted and a missing banner is rejected); it needs no
simulator. The testbenches also call `$fatal` on their FAIL paths, so
either mechanism makes the gate honest.
"""

import re
import sys

FAIL_RE = re.compile(r"(?:^|\s)FAIL(?:\b|:)|\bFAIL:")


def scan(text, require):
    fails = [l for l in text.splitlines() if FAIL_RE.search(l)]
    missing = [p for p in require if p not in text]
    return fails, missing


def evaluate(text, require):
    fails, missing = scan(text, require)
    return (not fails and not missing), fails, missing


def selftest():
    cases = [
        ("clean log accepted", "ok x\nbanner: PASS\n", ["banner: PASS"], True),
        ("injected FAIL rejected",
         "ok x\nFAIL injected\nbanner: FAIL (1)\n", ["banner: PASS"], False),
        ("missing banner rejected", "ok x\n", ["banner: PASS"], False),
        ("mid-line FAIL rejected",
         "FAIL: drain byte got 00 want 01\nbanner: PASS\n",
         ["banner: PASS"], False),
    ]
    bad = 0
    for name, text, require, want_ok in cases:
        ok, _, _ = evaluate(text, require)
        if ok != want_ok:
            bad += 1
        print("selftest %-28s %s" % (name, "ok" if ok == want_ok else "BAD"))
    if bad:
        print("check_rtl_log: SELFTEST FAIL (%d)" % bad)
        return 1
    print("check_rtl_log: SELFTEST PASS (%d cases)" % len(cases))
    return 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    if not argv:
        print("usage: check_rtl_log.py <log> [--require PATTERN]... | --selftest",
              file=sys.stderr)
        return 2
    log = argv[0]
    require = []
    i = 1
    while i < len(argv):
        if argv[i] == "--require" and i + 1 < len(argv):
            require.append(argv[i + 1])
            i += 2
        else:
            print("check_rtl_log: unknown argument %s" % argv[i], file=sys.stderr)
            return 2
    try:
        text = open(log, "r", errors="replace").read()
    except OSError as exc:
        print("check_rtl_log: cannot read %s: %s" % (log, exc))
        return 1
    ok, fails, missing = evaluate(text, require)
    if not ok:
        for line in fails:
            print("check_rtl_log: FAIL line in %s: %s" % (log, line))
        for pattern in missing:
            print("check_rtl_log: missing banner %r in %s" % (pattern, log))
        print("check_rtl_log: REJECTED %s" % log)
        return 1
    print("check_rtl_log: PASS %s" % log)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
