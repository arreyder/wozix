#!/usr/bin/env python3
"""A2-3978/A2-3982 KERN-01: a2emu65 IRQ-injection proof for _pthread_switch_asm.

Runs build/bin/maux-llvm/pthreadirqtest.bin under a2emu65 with an IRQ
injected at every cycle across the full context-switch window, from
the switch entry (located via --trace against the _pthread_switch_asm
address from the .map) through the _irq_verify_stub entry + 16 cycles,
with next->hw_sp ($40) < cur->hw_sp ($F0). Each run must leave the pass
marker $A5 at $0400 (restored slice, rc20..31 spill, and soft SP all
verified by the in-binary asm stub) AND the IRQ-fired counter at $0401
>= 1; the no-IRQ baseline must leave $0401 == 0. Runs with --lc-ram so
the test's write to the $FFFE/$FFFF IRQ vector lands in writable RAM. Usage:

  python3 tests/guest/run_pthread_irq_test.py [--bin PATH] [--keep-going]
"""
import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PASS_BYTE = 0xA5
PASS_ADDR = 0x0400
IRQ_COUNT_ADDR = 0x0401
TRACE_RE = re.compile(r"^\s*(\d+)\s+\$([0-9A-Fa-f]{4})\b")


def run_a2emu65(emu, binpath, irq_at=None, trace=False, max_cycles=150000):
    # --lc-ram makes $FFFE/$FFFF writable main RAM for the test's IRQ vector.
    cmd = [emu, "--lc-ram", "--load", f"main:0x800:{binpath}", "--pc", "0x800",
           "--max-cycles", str(max_cycles),
           "--dump", "main:0x400:0x10",
           "--dump", "main:0x401:0x01"]
    if irq_at is not None:
        cmd += ["--irq-at", str(irq_at)]
    if trace:
        cmd += ["--trace"]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
    return r.stdout + r.stderr


def dump_byte(out, addr=PASS_ADDR):
    """Read one byte from the strict a2emu65 --dump line, no fallback."""
    m = re.search(rf"^main:\${addr:04X}:\s+([0-9a-fA-F]{{2}})\b", out, re.M)
    if not m:
        return None
    return int(m.group(1), 16)


def symbol_addr(map_path, name):
    # lld -Map rows: "<addr> <addr> <size> <align> <symbol>"
    for line in Path(map_path).read_text(errors="replace").splitlines():
        toks = line.split()
        if toks and toks[-1] == name:
            try:
                return int(toks[0], 16)
            except ValueError:
                continue
    raise SystemExit(f"{name} not found in {map_path}")


def entry_cycle(out, addr):
    """First trace cycle whose PC equals addr (exact PC column)."""
    for line in out.splitlines():
        m = TRACE_RE.match(line)
        if m and int(m.group(2), 16) == addr:
            return int(m.group(1))
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", default=str(ROOT / "build/bin/maux-llvm/pthreadirqtest.bin"))
    ap.add_argument("--keep-going", action="store_true")
    args = ap.parse_args()
    emu = shutil.which("a2emu65") or str(Path.home() / "tools/a2emu65")
    binpath = Path(args.bin)
    if not binpath.exists():
        print(f"FAIL: {binpath} missing (build pthreadirqtest.bin first)")
        return 2
    map_path = binpath.with_suffix(".map")
    addr = symbol_addr(map_path, "_pthread_switch_asm")
    verify_addr = symbol_addr(map_path, "_irq_verify_stub")

    base = run_a2emu65(emu, binpath)
    base_pass = dump_byte(base, PASS_ADDR)
    base_irq = dump_byte(base, IRQ_COUNT_ADDR)
    if base_pass != PASS_BYTE or base_irq != 0:
        print(f"FAIL: no-IRQ baseline (pass={base_pass!r} want ${PASS_BYTE:02X}, "
              f"irq_count={base_irq!r} want 0)")
        print(base[:2000])
        return 1
    traced = run_a2emu65(emu, binpath, trace=True)
    c0 = entry_cycle(traced, addr)
    if c0 is None:
        print(f"FAIL: could not locate switch entry (addr ${addr:04X}) in trace")
        print(traced[:3000])
        return 1
    c1 = entry_cycle(traced, verify_addr)
    if c1 is None:
        print(f"FAIL: could not locate verify stub (addr ${verify_addr:04X}) in trace")
        print(traced[:3000])
        return 1
    if c1 <= c0 + 3000:
        print(f"FAIL: verify stub entry cycle {c1} is not > switch entry "
              f"{c0} + 3000 (switch span {c1 - c0})")
        return 1
    # Sweep the whole switch from 16 cycles before entry through the verify
    # stub entry + 16: covers .Lsv, .Lout, TXS, start and upper-stack tail
    # of .Lin, .Lrs, and RTS.
    lo, hi = max(0, c0 - 16), c1 + 16
    fails = []
    n = 0
    irq_min = None
    irq_max = None
    for cyc in range(lo, hi + 1):
        out = run_a2emu65(emu, binpath, irq_at=cyc)
        n += 1
        pass_byte = dump_byte(out, PASS_ADDR)
        irq_count = dump_byte(out, IRQ_COUNT_ADDR)
        if irq_count is not None:
            irq_min = irq_count if irq_min is None else min(irq_min, irq_count)
            irq_max = irq_count if irq_max is None else max(irq_max, irq_count)
        if pass_byte != PASS_BYTE or irq_count is None or irq_count < 1:
            fails.append((cyc, pass_byte, irq_count))
            if not args.keep_going:
                break
    print(f"pthread IRQ-injection: switch@${addr:04X} verify@${verify_addr:04X} "
          f"entry_cycle={c0} verify_cycle={c1} switch_span={c1 - c0} "
          f"swept={n} window=[{lo},{hi}] irq_count_min={irq_min} "
          f"irq_count_max={irq_max} fails={fails[:10]}")
    if fails:
        print("FAIL: IRQ during switch corrupted restored state or was not delivered")
        return 1
    print("PASS: _pthread_switch_asm survives IRQ at every cycle in window")
    return 0


if __name__ == "__main__":
    sys.exit(main())
