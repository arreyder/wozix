#!/usr/bin/env python3
"""Compare independently scored calls with both values of the pre-call seed."""
import argparse
import itertools
import json
import os
from pathlib import Path
import subprocess
import tempfile

INPUTS = [0, 1, 2, 42, 0x7F, 0x80, 0xFF, 0x100, 0x101, 0x102,
          0x12A, 0x7FFF, 0x8000, 0xFF00, 0xFFFF]
PREDICATES = [
    ("i8-zero", "(unsigned char)value == 0", lambda v: v & 0xFF == 0),
    ("i8-nonzero", "(unsigned char)value != 0", lambda v: v & 0xFF != 0),
    ("i8-equal", "(unsigned char)value == 42", lambda v: v & 0xFF == 42),
    ("i8-sign", "(signed char)value < 0", lambda v: bool(v & 0x80)),
    ("i16-zero", "value == 0", lambda v: v == 0),
    ("i16-nonzero", "value != 0", lambda v: v != 0),
    ("i16-equal", "value == 258", lambda v: v == 258),
    ("i16-sign", "value < 0", lambda v: bool(v & 0x8000)),
    ("i16-unsigned", "(unsigned)value < 256", lambda v: v < 256),
]


def run(toolchain, report):
    here = Path(__file__).resolve().parent
    clang = toolchain / "mos-sim-clang"
    simulator = toolchain / "mos-sim"
    base = [str(clang), "-mcpu=mos65c02"]
    driver = report / "driver.o"
    seed = report / "seed.o"
    image = report / "comparison.sim"
    commands = []
    runs = []

    def invoke(argv, **kwargs):
        argv = list(map(str, argv))
        commands.append(argv)
        return subprocess.run(argv, check=True, timeout=30, **kwargs)

    invoke([*base, "-O2", "-fno-lto", "-c", here / "driver.c", "-o", driver])
    invoke([*base, "-fno-lto", "-c", here.parent / "mos-cmpzero/seed.s", "-o", seed])
    for (name, expr, predicate), (opt, lto) in itertools.product(
        PREDICATES, [("-O2", False), ("-Os", False), ("-Oz", False),
                     ("-Os", True), ("-Oz", True)],
    ):
        invoke([*base, opt, "-flto" if lto else "-fno-lto", f"-DPREDICATE={expr}",
                here / "check.c", driver, seed, "-o", image])
        raw = invoke([simulator, "--cmos", image], stdout=subprocess.PIPE).stdout
        cases = list(itertools.product(INPUTS, (0, 3)))
        if len(raw) != 4 * len(cases):
            raise ValueError(f"{name} {opt} {lto} returned {len(raw)} bytes")
        errors = []
        for offset, (value, old_rc21) in enumerate(cases):
            lo, hi, failed, calls = raw[offset * 4:offset * 4 + 4]
            actual = [lo | hi << 8, failed, calls]
            expected = [value, int(predicate(value)), int(predicate(value))]
            if actual != expected:
                errors.append({"argument": value, "rc21_seed": old_rc21,
                               "actual": actual, "expected": expected})
        runs.append({"predicate": name, "opt": opt, "lto": lto,
                     "calls": len(cases), "errors": errors})
    (report / "commands.json").write_text(json.dumps(commands, indent=2) + "\n")
    (report / "matrix.json").write_text(json.dumps(runs, indent=2) + "\n")
    failures = sum(len(result["errors"]) for result in runs)
    print(f"{report} {failures} mismatches in {sum(r['calls'] for r in runs)} calls")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--llvm", type=Path,
                        default=Path(os.environ.get("LLVM_MOS", "toolchains/.install/llvm-mos/bin")))
    parser.add_argument("--require-correct", action="store_true")
    args = parser.parse_args()
    reports = Path("build/reports")
    reports.mkdir(parents=True, exist_ok=True)
    dest = Path(tempfile.mkdtemp(prefix="mos-comparisons.", dir=reports))
    bad = run(args.llvm.resolve(), dest)
    return int(bool(bad) and args.require_correct)


if __name__ == "__main__":
    raise SystemExit(main())
