#!/usr/bin/env python3
"""A2-1869 differential harness: the fixed-memory C99 predictor/validator
(`tools/wpu-predictor/`) against the A2-1864 Python reference.

Checks, all HOST-only (0 MAME boots, 0 `os/` bytes):

  1. build the C99 tool with the committed Makefile (plain, -O2, -Werror);
  2. run the Python reference parity matrix (`--parity`: 43 runs covering the
     held-out families, both input modes, concrete/role abstraction, the
     capacity/eviction sweep, top-K x fixed-point theta, the adversarial
     validation classes, the cancellation-cost model and the projected
     measured corpus) and compare the C tool's output **byte for byte**;
  3. repeat (2) with an ASan/UBSan build (`-fno-sanitize-recover=all`);
  4. run the C99 unit + deterministic fuzz suite twice plain and twice under
     ASan/UBSan; every run must report `0 failures`;
  5. smoke the footprint and sweep commands.

Run from anywhere::

  python3 -I -B scripts/test-a21869-parity.py
"""

import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOL = os.path.join(ROOT, "tools", "wpu-predictor")
WORK = os.path.join(ROOT, "build", "a21869-parity")
CFLAGS = ["-std=c99", "-O2", "-Wall", "-Wextra", "-Werror"]
ASAN = ["-std=c99", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]

checks = 0
failures = 0


def check(cond, name, detail=""):
    global checks, failures
    checks += 1
    if cond:
        print("  ok   %s" % name)
    else:
        failures += 1
        print("  FAIL %s %s" % (name, detail))


def run(cmd, env=None):
    return subprocess.run(cmd, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, universal_newlines=True,
                          env=env)


def build(out, flags):
    cmd = ["gcc"] + flags + ["-I", TOOL, "-o", out,
                             os.path.join(TOOL, "wpu_predictor.c"),
                             os.path.join(TOOL, "wpu_predictor_main.c"),
                             "-lm"]
    p = run(cmd)
    return p


def build_tests(out, flags):
    cmd = ["gcc"] + flags + ["-I", TOOL, "-o", out,
                             os.path.join(TOOL, "wpu_predictor.c"),
                             os.path.join(TOOL, "test_wpu_predictor.c"),
                             "-lm"]
    return run(cmd)


def parse_test_output(text):
    """Return (checks, failures) from the C suite summary line."""
    chk = fail = None
    for line in text.splitlines():
        if "A2-1869 C99 predictor tests:" in line:
            parts = line.replace(":", " ").split()
            # ... tests: N checks, M failures
            try:
                chk = int(parts[parts.index("checks,") - 1])
                fail = int(parts[parts.index("failures") - 1])
            except (ValueError, IndexError):
                pass
    return chk, fail


def main():
    global failures
    os.makedirs(WORK, exist_ok=True)
    parity_dir = os.path.join(WORK, "py")
    if os.path.isdir(parity_dir):
        shutil.rmtree(parity_dir)

    print("== A2-1869 build (plain + ASan/UBSan) ==")
    plain = os.path.join(WORK, "wpu_predictor")
    plain_test = os.path.join(WORK, "test_wpu_predictor")
    asan = os.path.join(WORK, "wpu_predictor_asan")
    asan_test = os.path.join(WORK, "test_wpu_predictor_asan")
    mk = run(["make", "-C", TOOL])
    check(mk.returncode == 0, "make (committed Makefile)", mk.stderr[-300:])
    p = build(plain, CFLAGS)
    check(p.returncode == 0, "plain gcc build", p.stderr[-300:])
    t = build_tests(plain_test, CFLAGS)
    check(t.returncode == 0, "plain gcc test build", t.stderr[-300:])
    a = build(asan, ASAN)
    check(a.returncode == 0, "ASan/UBSan build", a.stderr[-300:])
    at = build_tests(asan_test, ASAN)
    check(at.returncode == 0, "ASan/UBSan test build", at.stderr[-300:])

    print("== A2-1869 Python reference parity matrix ==")
    py = run([sys.executable, "-I", "-B",
              os.path.join(ROOT, "scripts",
                           "wpu-predictor-masked-replay.py"),
              "--parity", "--parity-out", parity_dir])
    check(py.returncode == 0, "reference --parity", py.stderr[-300:])
    py_lines = open(os.path.join(parity_dir, "parity-py.txt")).read()
    n_runs = len([l for l in py_lines.splitlines() if l.strip()])
    # A2-1876: 76 replay runs + 5 .a2tr decode summaries (2 fixtures +
    # 3 capture eval files).
    check(n_runs == 81, "parity matrix has 76 runs + 5 a2tr summaries",
          str(n_runs))
    ck = run(["make", "-C", TOOL, "crosscheck"])
    check(ck.returncode == 0, "cortex-m33 crosscheck (or SKIP)",
          (ck.stdout + ck.stderr)[-300:])

    print("== A2-1869 differential: byte-identical replay (x2 plain) ==")
    for i in (1, 2):
        if not os.path.exists(plain):
            check(False, "C parity run %d binary" % i, "build missing")
            continue
        c = run([plain, "--parity", parity_dir])
        check(c.returncode == 0, "C parity run %d rc" % i, c.stderr[-300:])
        check(c.stdout == py_lines, "C parity output byte-identical %d" % i)

    print("== A2-1869 differential: ASan/UBSan replay (x2) ==")
    for i in (1, 2):
        if not os.path.exists(asan):
            check(False, "ASan parity run %d binary" % i, "build missing")
            continue
        c = run([asan, "--parity", parity_dir])
        check(c.returncode == 0, "ASan parity run %d rc" % i,
              c.stderr[-300:])
        check("AddressSanitizer" not in c.stderr and
              "runtime error" not in c.stderr,
              "ASan parity run %d clean" % i, c.stderr[-300:])
        check(c.stdout == py_lines,
              "ASan parity output byte-identical %d" % i)

    print("== A2-1869 C99 unit + fuzz suite (plain x2, ASan/UBSan x2) ==")
    counts = []
    for label, binary in (("plain-1", plain_test), ("plain-2", plain_test),
                          ("asan-1", asan_test), ("asan-2", asan_test)):
        if not os.path.exists(binary):
            check(False, "C suite %s binary" % label, "build missing")
            counts.append(None)
            continue
        t = run([binary])
        chk, fail = parse_test_output(t.stdout + t.stderr)
        counts.append(chk)
        check(t.returncode == 0 and fail == 0 and chk and chk > 20000,
              "C suite %s (checks=%s failures=%s)" % (label, chk, fail),
              t.stdout[-300:] + t.stderr[-300:])
        check("runtime error" not in t.stderr and
              "AddressSanitizer" not in t.stderr,
              "C suite %s sanitizer-clean" % label, t.stderr[-300:])
    check(len(set(counts)) == 1, "identical check counts across runs",
          str(counts))

    print("== A2-1869 footprint + sweep smoke ==")
    if not os.path.exists(plain):
        check(False, "footprint binary", "build missing")
        print("A2-1869 differential parity: %d checks, %d failures" %
              (checks, failures))
        return 1
    f = run([plain, "--footprint"])
    check(f.returncode == 0 and "capacity=64" in f.stdout,
          "footprint command", f.stdout[-200:])
    s = run([plain, "--sweep", os.path.join(parity_dir, "traces")])
    check(s.returncode == 0 and s.stdout.count("\n") > 200,
          "sweep command", s.stderr[-200:])

    print("A2-1869 differential parity: %d checks, %d failures" %
          (checks, failures))
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
