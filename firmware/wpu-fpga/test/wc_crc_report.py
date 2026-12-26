#!/usr/bin/env python3
"""wc_crc_report.py -- A2-3786 deterministic production wc -l + CRC-32
passive-snoop cycle report (HOST EMU).

Runs the same production guest image (wc_crc_guest.c, direct-MMIO SDK +
FS snoop session) on vrEmu6502 for:
  * hw     : card present, passive FS snoop supplies CRC/NL/TOTAL
  * fill   : identical C fill routine only (calibrates shared fill)
  * native : hand-assembled 65C02 fill + 256-entry table CRC32 + inline
             raw $0A line counting (the strongest software baseline)
  * null   : hand-assembled fill only (same loop without CRC/NL work)

The fair same-fill net CPU cycle elimination is:
    software_compute = native_cycles - null_cycles
    snoop_overhead   = hw_cpu_cycles - fill_cycles
    net_cpu_saved    = software_compute - snoop_overhead
i.e. the whole passive path (ARM, per-window ARM_CONTINUE, observe no-op
call, guarded CRC/NL/TOTAL retrieval and DISARM) is charged to the
passive side before subtracting from the software CRC+NL work.  A
conservative wall accounting that also charges model engine-drain ticks
(`hw_cycles - fill_cycles`) is printed alongside.
"""
import argparse
import re
import subprocess
import sys

CASES = [
    ("4k", 8, 0),
    ("16k", 32, 0),
    ("64k", 128, 0),
    ("16447", 32, 63),
]

REGEX = re.compile(
    r"wc-crc-emu: mode=(\w+) blocks=(\d+) tail=(\d+) "
    r"cycles=(\d+) cpu=(\d+) engine=(\d+) crc=([0-9a-f]{8}) "
    r"lines=(\d+) bytes=(\d+) windows=(\d+) .*?"
    r"dirty0=([0-9a-f]{2}) .*? (PASS|FAIL)$")


class ReportFail(Exception):
    pass


def run_mode(emu, image, mode, blocks, tail):
    cmd = [emu, image, mode, str(blocks), str(tail)]
    p = subprocess.run(cmd, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True)
    if p.returncode != 0:
        raise ReportFail("command failed (%d): %s\n%s" %
                         (p.returncode, " ".join(cmd), p.stderr))
    line = p.stdout.strip().splitlines()[-1]
    m = REGEX.search(line)
    if not m:
        raise ReportFail("unparseable output: %r" % line)
    if m.group(12) != "PASS":
        raise ReportFail("case not PASS: %r" % line)
    return {
        "mode": m.group(1),
        "blocks": int(m.group(2)),
        "tail": int(m.group(3)),
        "cycles": int(m.group(4)),
        "cpu": int(m.group(5)),
        "engine": int(m.group(6)),
        "crc": m.group(7),
        "lines": int(m.group(8)),
        "bytes": int(m.group(9)),
        "windows": int(m.group(10)),
        "dirty0": m.group(11),
        "line": line,
    }


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", required=True)
    ap.add_argument("--image", required=True)
    args = ap.parse_args(argv)
    rows = []
    for name, blocks, tail in CASES:
        runs = {}
        for mode in ("hw", "fill", "native", "null"):
            runs[mode] = run_mode(args.emu, args.image, mode, blocks, tail)
        hw = runs["hw"]
        fill = runs["fill"]
        nat = runs["native"]
        null = runs["null"]
        if (hw["crc"] != nat["crc"] or hw["lines"] != nat["lines"] or
                hw["bytes"] != nat["bytes"] or
                hw["windows"] != nat["windows"] or
                hw["dirty0"] != nat["dirty0"]):
            raise ReportFail("%s hw/native result mismatch: %r vs %r" %
                             (name, hw, nat))
        if hw["bytes"] != blocks * 512 + tail:
            raise ReportFail("%s byte count mismatch" % name)
        if hw["cycles"] <= fill["cycles"]:
            raise ReportFail("%s no snoop overhead detected" % name)
        if nat["cycles"] <= null["cycles"]:
            raise ReportFail("%s no software compute detected" % name)
        sw_compute = nat["cycles"] - null["cycles"]
        overhead_cpu = hw["cpu"] - fill["cycles"]
        overhead_total = hw["cycles"] - fill["cycles"]
        net_cpu = sw_compute - overhead_cpu
        net_total = sw_compute - overhead_total
        raw_total = nat["cycles"] - hw["cycles"]
        if net_cpu <= 0 or net_total <= 0:
            raise ReportFail("%s net saving not positive (%d / %d)" %
                             (name, net_cpu, net_total))
        rows.append({
            "name": name, "bytes": hw["bytes"], "blocks": blocks,
            "tail": tail, "crc": hw["crc"], "lines": hw["lines"],
            "hw": hw, "fill": fill, "native": nat, "null": null,
            "sw_compute": sw_compute, "overhead_cpu": overhead_cpu,
            "overhead_total": overhead_total, "net_cpu": net_cpu,
            "net_total": net_total, "raw_total": raw_total,
        })

    print("A2-3786 production wc -l + CRC-32 passive snoop (vrEmu6502 EMU)")
    print("matched workload: 512 B FS buffer refilled block-by-block; "
          "deterministic pattern")
    print("%-6s %6s %4s %9s %9s %9s %9s %9s %9s %9s %9s %7s %7s" %
          ("case", "bytes", "blk", "hw_total", "hw_cpu", "fill_cpu",
           "native", "null", "sw_comp", "snop_ovh", "net_cpu",
           "net_c/B", "raw_tot"))
    for r in rows:
        print("%-6s %6d %4d %9d %9d %9d %9d %9d %9d %9d %9d %7.2f %9d" %
              (r["name"], r["bytes"], r["blocks"],
               r["hw"]["cycles"], r["hw"]["cpu"], r["fill"]["cycles"],
               r["native"]["cycles"], r["null"]["cycles"],
               r["sw_compute"], r["overhead_cpu"], r["net_cpu"],
               r["net_cpu"] / float(r["bytes"]), r["raw_total"]))
    print("columns: snop_ovh = hw_cpu - fill (includes ARM/ARM_CONTINUE/"
          "observe/guarded retrieval/DISARM, CPU-only);")
    print("         sw_comp = native - null (table CRC32 + raw $0A count); "
          "net_cpu = sw_comp - snop_ovh;")
    print("         raw_tot = native - hw total (note C fill vs hand fill "
          "codegen differ; same-fill net_cpu is the transaction metric)")
    print("conservative wall-check (also charges engine drain ticks):")
    for r in rows:
        print("  %-6s hw_total=%d fill=%d overhead_total=%d "
              "net_wall=%d crc=%s lines=%d windows=%d dirty0=%s" %
              (r["name"], r["hw"]["cycles"], r["fill"]["cycles"],
               r["overhead_total"], r["net_total"], r["crc"],
               r["lines"], r["hw"]["windows"], r["hw"]["dirty0"]))
    print("wc-crc-report: PASS (%d sizes, all hw/native oracles identical)" %
          len(rows))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except ReportFail as exc:
        print("wc-crc-report: FAIL: %s" % exc)
        sys.exit(1)
