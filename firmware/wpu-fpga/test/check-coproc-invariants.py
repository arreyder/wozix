#!/usr/bin/env python3
"""check-coproc-invariants.py -- red-first gate for the five integrated
single-slot RTL invariants of rtl/a2fpga_coproc_top.v (A2-1913).

The clean testbench must PASS, and every listed source mutant must make
it FAIL with the invariant tag that mutant is supposed to break:

  INV1 exclusive responder ownership      (tap_rd ignores the bank)
  INV2 default / absent behavior         (pro_active decodes unmapped offsets)
  INV3 both guest SDK operations         (bank write never selects bank 1)
  INV4 no bus drive outside read window  (tap_rd ignores the write strobe)
  INV5 reset / overflow isolation        (tap overflow kills the pro page)

Usage:
  python3 -I -B test/check-coproc-invariants.py [--iverilog PATH] [--keep]
  python3 -I -B test/check-coproc-invariants.py --selftest

Exit 0 = clean PASS + every mutant caught; 1 = a check failed; 2 = usage.
NON-DEPLOYABLE-PROBE context: this exercises the RTL cosim only, never a
bitstream and never hardware.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RTL = ROOT / 'rtl'
TB = RTL / 'tb_a2fpga_coproc_top.v'
SOURCES = [
    RTL / 'a2fpga_passive_tap.v',
    RTL / 'a2fpga_tap_mmio.v',
    RTL / 'a2fpga_proactive.v',
    RTL / 'a2fpga_raster.v',
    RTL / 'a2fpga_coproc_top.v',
    TB,
]
TOP = 'a2fpga_coproc_top.v'

# (name, invariant tag, old text, new text).  The old text must occur
# exactly once in the top so a silently-rotted pin cannot pass the gate.
MUTANTS = [
    ('ownership', 'INV1',
     'wire        tap_rd = tap_sel && !we;',
     'wire tap_rd = sel && !we;'),
    ('absent', 'INV2',
     "wire pro_sel = sel && (bank == 2'd1) &&\n                   (off >= 4'hC) && (off <= 4'hE);",
     "wire pro_sel = sel && (bank == 2'd1);"),
    ('sdk-ops', 'INV3',
     "            if (wdata == 8'h01) begin\n                bank <= 2'd1;",
     "            if (wdata == 8'h01) begin\n                bank <= 2'd0;"),
    ('bus-drive', 'INV4',
     'wire        tap_rd = tap_sel && !we;',
     'wire        tap_rd = tap_sel;'),
    ('isolation', 'INV5',
     "wire pro_sel = sel && (bank == 2'd1) &&\n                   (off >= 4'hC) && (off <= 4'hE);",
     "wire pro_sel = sel && (bank == 2'd1) &&\n                   (off >= 4'hC) && (off <= 4'hE) &&\n                   (tap_overflow_sticky == 1'b0);"),
]

CLEAN_PASS = 'coproc-top: PASS'
FAIL_MARK = 'coproc-top: FAIL'


def run_tb(work, iverilog, keep):
    """Compile + run the bench in `work`; return (ok, output)."""
    vvp = work / 'coproc.vvp'
    srcs = [str(work / p.name) for p in SOURCES]
    cp = subprocess.run([iverilog, '-g2005', '-o', str(vvp)] + srcs,
                        cwd=str(work), capture_output=True, text=True)
    if cp.returncode != 0:
        return False, cp.stdout + cp.stderr
    cp = subprocess.run(['vvp', str(vvp)], cwd=str(work),
                        capture_output=True, text=True)
    return cp.returncode == 0, cp.stdout + cp.stderr


def stage(work, top_text=None):
    for p in SOURCES:
        shutil.copy2(p, work / p.name)
    if top_text is not None:
        (work / TOP).write_text(top_text)


def check_clean(iverilog, keep):
    work = Path(tempfile.mkdtemp(prefix='a2-1913-coproc-'))
    try:
        stage(work)
        ok, out = run_tb(work, iverilog, keep)
        if not ok or CLEAN_PASS not in out:
            print('check-coproc-invariants: clean bench FAILED')
            print(out[-4000:])
            return False
        print('check-coproc-invariants: clean bench PASS')
        return True
    finally:
        if keep:
            print('kept:', work)
        else:
            shutil.rmtree(work, ignore_errors=True)


def check_mutants(iverilog, keep):
    top_src = (RTL / TOP).read_text()
    good = True
    for name, inv, old, new in MUTANTS:
        n = top_src.count(old)
        if n != 1:
            print(f'check-coproc-invariants: mutant {name}: pin text occurs {n}x '
                  f'(must be exactly 1) -- the RTL or the gate rotted')
            good = False
            continue
        work = Path(tempfile.mkdtemp(prefix='a2-1913-coproc-mut-'))
        try:
            stage(work, top_src.replace(old, new, 1))
            ok, out = run_tb(work, iverilog, keep)
            caught = (FAIL_MARK in out) and (f'FAIL: {inv}:' in out)
            if not caught:
                print(f'check-coproc-invariants: mutant {name} NOT CAUGHT '
                      f'(expected FAIL: {inv})')
                print(out[-2000:])
                good = False
            else:
                first = next((ln for ln in out.splitlines()
                              if f'FAIL: {inv}:' in ln), '')
                print(f'check-coproc-invariants: mutant {name} caught by {inv}')
                print('  ', first.strip())
        finally:
            if keep:
                print('kept:', work)
            else:
                shutil.rmtree(work, ignore_errors=True)
    return good


def selftest():
    """Prove the runner detects both a clean pass and a caught mutant on
    a tiny fixture (no RTL tree needed)."""
    work = Path(tempfile.mkdtemp(prefix='a2-1913-inv-selftest-'))
    try:
        (work / 'fixture.v').write_text(
            'module fixture(input wire clk, input wire a, output reg q);\n'
            '  always @(posedge clk) q <= a;  // BUG: should be ~a\n'
            'endmodule\n'
            'module fixture_tb;\n'
            '  reg clk = 0, a = 0; wire q;\n'
            '  fixture dut(.clk(clk), .a(a), .q(q));\n'
            '  always #5 clk = ~clk;\n'
            '  initial begin\n'
            '    @(negedge clk); a = 1;\n'
            '    @(posedge clk); #1;\n'
            '    if (q !== 1\'b0) $display("FAIL: INVX: inverted follow");\n'
            '    else $display("fixture: PASS");\n'
            '    $finish;\n'
            '  end\n'
            'endmodule\n')
        cp = subprocess.run(['iverilog', '-g2005', '-o', str(work / 'f.vvp'),
                             str(work / 'fixture.v')],
                            capture_output=True, text=True)
        if cp.returncode != 0:
            print('check-coproc-invariants: selftest compile failed')
            return False
        cp = subprocess.run(['vvp', str(work / 'f.vvp')],
                            capture_output=True, text=True)
        out = cp.stdout + cp.stderr
        if 'FAIL: INVX:' not in out or 'fixture: PASS' in out:
            print('check-coproc-invariants: selftest failed to catch the fixture bug')
            return False
        print('check-coproc-invariants: selftest PASS (the fixture bug is caught)')
        return True
    finally:
        shutil.rmtree(work, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--iverilog', default='iverilog')
    ap.add_argument('--keep', action='store_true')
    ap.add_argument('--selftest', action='store_true')
    args = ap.parse_args()
    if not shutil.which(args.iverilog):
        print(f'check-coproc-invariants: {args.iverilog} not installed -- SKIP')
        return 0
    if args.selftest:
        return 0 if selftest() else 1
    ok = check_clean(args.iverilog, args.keep)
    ok = check_mutants(args.iverilog, args.keep) and ok
    if ok:
        print('check-coproc-invariants: PASS (clean + 5/5 mutants caught)')
        return 0
    print('check-coproc-invariants: FAIL')
    return 1


if __name__ == '__main__':
    sys.exit(main())
