#!/usr/bin/env python3
"""A2-2080: static /tmp leak + core-dump guard lint for host shell scripts.

Rules (per file):
  TMP-NOTRAP  a command substitution `$(mktemp ...)` that lands in the default
              temp dir (no build/, $ROOT, $WORK or -p/--tmpdir path argument)
              in a script with no `trap ... EXIT` cleanup.
  TMP-INLINE  `$(mktemp ...)` used inline as an argument (not captured in a
              variable): nobody can ever remove it, unless the script rebinds
              TMPDIR to a trapped scratch root.
  CORE-NOLIM  a script that drives cargo test/run/build (ROCK/ephyra harnesses
              spawn crash-testing mutants) without `ulimit -c 0` before cargo.
Usage: check-tmp-guards.py FILE...   (exit 1 and one line per finding)
"""
import re
import sys

SUB = re.compile(r"\$\(\s*mktemp\b([^)]*)\)")
ASSIGN = re.compile(r"\b[A-Za-z_][A-Za-z0-9_]*=\"?\$\(\s*mktemp\b")
TRAP_EXIT = re.compile(r"(^|;)\s*trap\s+.*\b(EXIT|0)\b", re.M)
SAFE_ARG = re.compile(r"build/|\$ROOT|\$\{ROOT|\$WORK|\$\{WORK|\s-p\b|--tmpdir|\$TMPDIR_ROOT")
CARGO = re.compile(r"^\s*[^#]*\bcargo\s+(?:test|run|build)\b", re.M)
ULIMIT = re.compile(r"^\s*ulimit\s+(-S\s+|-H\s+)?-c\s+0\b", re.M)
REBIND = re.compile(r"^\s*TMPDIR=\$[A-Za-z_]", re.M)


def check(path):
    try:
        text = open(path, encoding="utf-8", errors="replace").read()
    except OSError as e:
        return [f"{path}:0:IO:{e}"]
    out = []
    has_trap = bool(TRAP_EXIT.search(text))
    rebound = has_trap and bool(REBIND.search(text))
    for n, line in enumerate(text.splitlines(), 1):
        if line.lstrip().startswith("#"):
            continue
        for m in SUB.finditer(line):
            default_tmp = not SAFE_ARG.search(m.group(1))
            if default_tmp and not has_trap:
                out.append(f"{path}:{n}:TMP-NOTRAP")
            if default_tmp and not rebound and not ASSIGN.search(line[: m.end()]):
                out.append(f"{path}:{n}:TMP-INLINE")
    cargo = CARGO.search(text)
    if cargo and (not ULIMIT.search(text) or
                  ULIMIT.search(text).start() > cargo.start()):
        out.append(f"{path}:0:CORE-NOLIM")
    return out


def main(argv):
    findings = [f for p in argv for f in check(p)]
    for f in findings:
        print(f)
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
