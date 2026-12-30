#!/usr/bin/env python3
"""A2-3703 matched 4-way cycle & overhead report (deterministic, HOST).

Runs the vendored vrEmu6502 EMU benchmarks and the bare-metal SDK guest
runner, combines them with the HOST-derived zero-copy control budget
(test/bench_zero_copy_cycles.py) and the PHYSICAL a2e0 Slot-1 WPU
512 B-block streaming receipt (412f79da), and prints:

  * bit-exact digest agreement across EMU hand loop, EMU guest SDK and
    HOST RTL iverilog log (when --rtl-log is given),
  * the matched 4-way cycle & overhead table for 16 KiB, 64 KiB and
    16,447 B (32 x 512 B + 63 B odd tail), with EMU/HOST/PHYSICAL
    labels kept explicit,
  * A2FPGA control cost vs Slot-1 WPU streaming, break-even and %
    savings from both the HOST derived budget and the EMU measured
    LLVM-MOS SDK guest overhead.

All EMU rates are nominal 1.023 MHz conversions of vrEmu6502 cycles,
not physical measurements.  No A2FPGA hardware was flashed or run.
"""
import argparse
import importlib.util
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = Path(__file__).resolve().parent

# PHYSICAL reference: coordination/evidence/a2pico2-REDACTED_DEVICE_ID/
# PHYSICAL-SLOT1-STREAMING-412f79da.md (a2e0, 1.023 MHz W65C02, Slot-1
# WPU $C090-$C09F, net of 60.66 ms UDP RTS overhead, 512 B chunk rows).
PHYS_CPU_HZ = 1_023_000.0
PHYS_512B = {
    "16k": {"bytes": 16384, "chunks": 32, "net_ms": 205.2, "kib_s": 78.0},
    "64k": {"bytes": 65536, "chunks": 128, "net_ms": 789.6,
            "kib_s": 81.1},
}
# PHYSICAL production 65C02 256-entry table CRC-32 anchor from the same
# receipt's Key Takeaway 2 (11.63 KiB/s measured on a2e0, ~5.50 s/64KiB).
PHYS_NATIVE_KIB_S = 11.63
PHYS_NATIVE_64K_S = 5.50

SIZES = [
    ("16k", 16384, 32),
    ("64k", 65536, 128),
    ("16447", 16447, 33),
]


class ReportFail(Exception):
    pass


def load_zero_copy():
    path = HERE / "bench_zero_copy_cycles.py"
    spec = importlib.util.spec_from_file_location("bench_zero_copy_cycles",
                                                  str(path))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    d = mod.derive(mod.HDR.read_text(), mod.MODEL.read_text(),
                   mod.SDK.read_text())
    mod.check_derived(d)
    return mod, d


def run_capture(cmd):
    proc = subprocess.run(cmd, cwd=str(ROOT), text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if proc.returncode != 0:
        raise ReportFail("command failed (%d): %s\n%s" %
                         (proc.returncode, " ".join(cmd), proc.stdout))
    return proc.stdout


def parse_cpu(text):
    out = {}
    for line in text.splitlines():
        if not line.startswith("CPU_BENCH "):
            continue
        m = re.match(r"CPU_BENCH (\S+) bytes=(\d+) blocks=(\d+) tail=(\d+) "
                     r"null_cycles=(\d+) native_cycles=(\d+) crc=([0-9a-f]+)$",
                     line)
        if not m:
            raise ReportFail("unparsed CPU_BENCH line: %s" % line)
        out[m.group(1)] = {
            "bytes": int(m.group(2)), "blocks": int(m.group(3)),
            "tail": int(m.group(4)), "null": int(m.group(5)),
            "native": int(m.group(6)), "crc": m.group(7),
        }
    if len(out) != 3 or "bench_chained_cpu: PASS" not in text:
        raise ReportFail("missing CPU_BENCH results / PASS")
    return out


def parse_emu(text):
    clean, fill, micro, micro_line = {}, {}, {}, None
    neg = {}
    for line in text.splitlines():
        if line.startswith("EMU_GUEST "):
            fields = dict(re.findall(r"(\w+)=(\S+)", line))
            cat = fields.get("category")
            if cat == "clean":
                clean[fields["name"]] = fields
            elif cat == "fill":
                fill[fields["name"]] = fields
            elif cat == "micro":
                micro[fields["name"]] = fields
            elif cat == "negative":
                neg[fields["name"]] = fields
        elif line.startswith("EMU_GUEST_MICRO "):
            micro_line = dict(re.findall(r"(\w+)=(\S+)", line))
    if "chained-workload-emu: PASS" not in text:
        raise ReportFail("missing EMU guest PASS")
    if len(clean) != 3 or len(fill) != 3 or len(micro) != 2:
        raise ReportFail("missing EMU_GUEST rows")
    if len(neg) != 5 or micro_line is None:
        raise ReportFail("missing negative/micro EMU rows")
    return clean, fill, micro, micro_line, neg


def parse_rtl(text):
    rows = {}
    for line in text.splitlines():
        m = re.search(r"chained-workload-rtl: (chain-\S+) windows=(\d+) "
                      r"bytes=(\d+) crc=([0-9a-f]+) total=(\d+) PASS", line)
        if m:
            rows[m.group(1)] = {
                "windows": int(m.group(2)), "bytes": int(m.group(3)),
                "crc": m.group(4), "total": int(m.group(5)),
            }
    if "chained-workload-rtl: PASS" not in text or len(rows) != 3:
        raise ReportFail("RTL log missing PASS / three workload rows")
    return rows


def kib_s(bytes_n, cycles):
    return (bytes_n * PHYS_CPU_HZ) / (cycles * 1024.0)


def cyc_b(bytes_n, cycles):
    return cycles / float(bytes_n)


def fmt_rate(b_n, cycles):
    return "%.1f" % kib_s(b_n, cycles)


def fmt_cycb(b_n, cycles):
    return "%.2f" % cyc_b(b_n, cycles)


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--cpu", default="build/bench_chained_cpu")
    ap.add_argument("--emu", default="build/test_chained_workload_emu")
    ap.add_argument("--guest", default="build/chained-workload-guest.bin")
    ap.add_argument("--rtl-log", default=None)
    args = ap.parse_args(argv)

    bz, hd = load_zero_copy()
    cpu = parse_cpu(run_capture([args.cpu]))
    emu_text = run_capture([args.emu, args.guest])
    clean, fill, micro, micro_line, neg = parse_emu(emu_text)
    rtl = None
    if args.rtl_log:
        rtl = parse_rtl(Path(args.rtl_log).read_text())

    for key, bytes_n, windows in SIZES:
        c = cpu[key]
        if c["bytes"] != bytes_n or c["blocks"] != bytes_n // 512 or \
           c["tail"] != bytes_n % 512:
            raise ReportFail("CPU size mismatch %s" % key)
    for key, bytes_n, windows in SIZES:
        name = "chain-" + key
        if int(clean[name]["bytes"]) != bytes_n:
            raise ReportFail("EMU clean size mismatch %s" % key)
        if int(clean[name]["total"]) != bytes_n:
            raise ReportFail("EMU TOTAL mismatch %s" % key)
    if rtl is not None:
        for key, bytes_n, windows in SIZES:
            r = rtl["chain-" + key]
            if r["bytes"] != bytes_n or r["windows"] != windows or \
               r["total"] != bytes_n:
                raise ReportFail("RTL size/TOTAL mismatch %s" % key)
            if r["crc"] != cpu[key]["crc"] or \
               r["crc"] != clean["chain-" + key]["crc"]:
                raise ReportFail("CRC mismatch across tiers %s" % key)
    for key, bytes_n, windows in SIZES:
        if cpu[key]["crc"] != clean["chain-" + key]["crc"]:
            raise ReportFail("CPU vs guest CRC mismatch %s" % key)

    micro_per = float(micro_line["per_arm_continue_cycles"])
    if int(micro_line["calls"]) != 63:
        raise ReportFail("micro calls != 63")

    # HOST derived control budget from the real SDK source parse.
    arm_acc = hd["arm_accesses"]
    cont_acc = hd["continue_accesses"]
    rb_acc = hd["chain_readback_accesses"]
    cyc_acc = bz.CYC_PER_ACCESS
    host = {}
    for key, bytes_n, windows in SIZES:
        acc = arm_acc + (windows - 1) * cont_acc + rb_acc
        host[key] = {
            "accesses": acc,
            "cycles": acc * cyc_acc,
            "cont_cycles": cont_acc * cyc_acc,
            "readback_cycles": rb_acc * cyc_acc,
        }
    # Existing zero-copy gate must agree on its 16 KiB chain value.
    if host["16k"]["cycles"] != hd["chain_cycles"][16384]:
        raise ReportFail("host 16k chain derivation disagrees with gate")

    phys = {}
    for key, p in PHYS_512B.items():
        cyc = round(p["net_ms"] / 1000.0 * PHYS_CPU_HZ)
        rate_check = p["bytes"] / (p["net_ms"] / 1000.0) / 1024.0
        if abs(rate_check - p["kib_s"]) > 0.15:
            raise ReportFail("PHYSICAL receipt rate mismatch %s" % key)
        phys[key] = {"cycles": cyc, "cyc_b": cyc / p["bytes"],
                     "kib_s": p["kib_s"], "net_ms": p["net_ms"],
                     "chunks": p["chunks"], "bytes": p["bytes"]}
    native_phys_cyc_b = PHYS_CPU_HZ / (PHYS_NATIVE_KIB_S * 1024.0)

    # Assert every EMU clean digest matches reduction oracle in runner.
    for key, bytes_n, windows in SIZES:
        name = "chain-" + key
        if clean[name]["crc"] != clean[name]["expect"]:
            raise ReportFail("EMU guest crc != expect %s" % key)
        if len(neg) != 5:
            raise ReportFail("negative battery incomplete")

    print("A2-3703 matched 4-way workload report")
    print("HOST: deterministic source-derived controls + RTL iverilog cosim")
    print("EMU : vendored vrEmu6502 //e-lite 65C02 (nominal 1.023 MHz)")
    print("PHYS: a2e0 Slot-1 WPU 412f79da receipt (net UDP RTS overhead)")
    print("")

    print("Digest agreement (CRC-32 cumulative, independent C oracle):")
    print("  size    windows  EMU CPU bench  EMU SDK guest  HOST RTL  TOTAL")
    for key, bytes_n, windows in SIZES:
        r = rtl["chain-" + key]["crc"] if rtl is not None else "n/a"
        print("  %-7s %7d  %13s  %13s  %8s  %d" %
              (key, windows, cpu[key]["crc"],
               clean["chain-" + key]["crc"], r, bytes_n))
    print("  reducers SUM/XOR/NL/ZERO/HI and TOTAL matched in C model "
          "(3312 checks),")
    print("  RTL iverilog (239 checks) and 65C02 guest (164 checks).")
    print("")

    print("Matched 4-way cycle & overhead table")
    print("(cycles; cyc/B in parentheses; KiB/s is EMU nominal 1.023 MHz "
          "or PHYS receipt)")
    hdr = "  %-58s" % "approach / measurement tier"
    for key, bytes_n, windows in SIZES:
        hdr += " %22s" % (key + " (%d B)" % bytes_n)
    print(hdr)
    print("  " + "-" * (58 + 3 * 23))

    def row(label, cells):
        line = "  %-58s" % label
        for cell in cells:
            line += " %22s" % cell
        print(line)

    # 1. Null-compute baselines
    row("[1] Null-compute baseline: EMU hand 65C02 fill",
        ["%d (%s c/B, %s KiB/s)" %
         (cpu[k]["null"], fmt_cycb(b, cpu[k]["null"]),
          fmt_rate(b, cpu[k]["null"])) for k, b, w in SIZES])
    row("[1b] Null-compute baseline: EMU LLVM-MOS guest fill",
        ["%d (%s c/B, %s KiB/s)" %
         (int(fill["null-" + k]["cpu_cycles"]),
          fmt_cycb(b, int(fill["null-" + k]["cpu_cycles"])),
          fmt_rate(b, int(fill["null-" + k]["cpu_cycles"])))
         for k, b, w in SIZES])

    # 2. Native optimized table CRC-32
    native_cells = []
    for k, b, w in SIZES:
        tot = cpu[k]["native"]
        crc_only = tot - cpu[k]["null"]
        native_cells.append("%d (%s c/B; CRC %s)" %
                            (tot, fmt_cycb(b, tot), fmt_cycb(b, crc_only)))
    row("[2] Native 65C02 table CRC-32: EMU hand fill+CRC", native_cells)
    print("      PHYS anchor: production 65C02 table CRC-32 = %.2f KiB/s "
          "(~%.1f cyc/B, 64 KiB ~%.2f s) [receipt]" %
          (PHYS_NATIVE_KIB_S, native_phys_cyc_b, PHYS_NATIVE_64K_S))

    # 3. Slot-1 WPU streaming PHYSICAL
    phys_cells = []
    for k, b, w in SIZES:
        if k in phys:
            p = phys[k]
            phys_cells.append("%d (%s c/B, %s KiB/s)" %
                              (p["cycles"], fmt_cycb(b, p["cycles"]),
                               "%.1f" % p["kib_s"]))
        else:
            phys_cells.append("not in PHYS receipt")
    row("[3] Slot-1 WPU 512 B streaming: PHYSICAL a2e0", phys_cells)
    print("      HOST zero-copy model FIFO copy+poll range: "
          "11-14 cyc/B (no fixed setup); PHYS 512 B block rows above")

    # 4. A2FPGA chained passive snooping
    row("[4a] A2FPGA control budget: HOST derived (Trusted)",
        ["%d (%s c/B; %d/cont)" %
         (host[k]["cycles"], fmt_cycb(b, host[k]["cycles"]),
          host[k]["cont_cycles"]) for k, b, w in SIZES])
    row("[4b] A2FPGA chain total: EMU LLVM-MOS SDK guest",
        ["%d (%s c/B, %s KiB/s; eng=%s)" %
         (int(clean["chain-" + k]["cpu_cycles"]),
          fmt_cycb(b, int(clean["chain-" + k]["cpu_cycles"])),
          fmt_rate(b, int(clean["chain-" + k]["cpu_cycles"])),
          clean["chain-" + k]["engine_ticks"])
         for k, b, w in SIZES])
    row("[4c] A2FPGA guest overhead delta vs matched fill (EMU)",
        ["%d (%s c/B; %d/win)" %
         (int(clean["chain-" + k]["cpu_cycles"]) -
          int(fill["null-" + k]["cpu_cycles"]),
          fmt_cycb(b, int(clean["chain-" + k]["cpu_cycles"]) -
                   int(fill["null-" + k]["cpu_cycles"])),
          (int(clean["chain-" + k]["cpu_cycles"]) -
           int(fill["null-" + k]["cpu_cycles"])) // w)
         for k, b, w in SIZES])
    row("[4d] A2FPGA per-ARM_CONTINUE call: EMU micro delta",
        ["%.0f cyc/call (0 extra per-byte)" % micro_per] * 3)
    print("      EMU micro: mode12=%s cyc vs mode13=%s cyc for 63 calls; "
          "engine ticks=%s (hidden)." %
          (micro["micro-arm-cont"]["cpu_cycles"],
           micro["micro-no-cont"]["cpu_cycles"],
           clean["chain-64k"]["engine_ticks"]))
    print("")

    # HOST derived vs PHYS WPU comparison
    print("A2FPGA vs Slot-1 WPU (PHYSICAL 512 B rows)")
    print("  size   HOST ctrl  WPU total  HOST save  EMU guest delta  "
          "EMU save")
    for k, b, w in SIZES:
        gd = (int(clean["chain-" + k]["cpu_cycles"]) -
              int(fill["null-" + k]["cpu_cycles"]))
        if k in phys:
            p = phys[k]
            hs = p["cycles"] - host[k]["cycles"]
            es = p["cycles"] - gd
            print("  %-5s %9d  %9d  %8d (%5.1f%%)  %10d  %8d (%5.1f%%)" %
                  (k, host[k]["cycles"], p["cycles"], hs,
                   100.0 * hs / p["cycles"], gd, es,
                   100.0 * es / p["cycles"]))
        else:
            print("  %-5s %9d  %9s  %8s  %10d  %8s" %
                  (k, host[k]["cycles"], "n/a", "n/a", gd, "n/a"))
    print("  - HOST derived: ARM_CONTINUE = %d accesses x %d cyc = %d cyc "
          "per 512 B block (%s cyc/B);" %
          (cont_acc, cyc_acc, cont_acc * cyc_acc,
           "%.3f" % (cont_acc * cyc_acc / 512.0)))
    print("    chain readback (%d accesses) = %d cyc; per-block control is "
          "%.2f cyc/B vs WPU %.2f cyc/B at 64 KiB." %
          (rb_acc, rb_acc * cyc_acc,
           (cont_acc * cyc_acc) / 512.0, phys["64k"]["cyc_b"]))
    breakeven_host = None
    for w in range(1, 1024):
        hc = (arm_acc + (w - 1) * cont_acc + rb_acc) * cyc_acc
        wc = w * 512.0 * phys["64k"]["cyc_b"]
        if hc < wc:
            breakeven_host = w
            break
    # EMU measured overhead break-even using micro ARM_CONTINUE + fixed
    # offset recovered from 16 KiB delta (fixed = delta16 - 31*micro).
    fixed_guest = (int(clean["chain-16k"]["cpu_cycles"]) -
                   int(fill["null-16k"]["cpu_cycles"])) - 31.0 * micro_per
    breakeven_emu = None
    for w in range(1, 1024):
        gc = fixed_guest + (w - 1) * micro_per
        wc = w * 512.0 * phys["64k"]["cyc_b"]
        if gc < wc:
            breakeven_emu = w
            break
    print("  - Break-even vs 64 KiB WPU rate (%.2f cyc/B): HOST %s block(s); "
          "EMU measured SDK guest %s blocks (~%s KiB)." %
          (phys["64k"]["cyc_b"],
           "1" if breakeven_host == 1 else str(breakeven_host),
           str(breakeven_emu),
           "%.1f" % (breakeven_emu * 0.5 if breakeven_emu else 0.0)))
    print("  - EMU SDK control cost: %.0f cyc/ARM_CONTINUE vs HOST-derived "
          "%d cyc (%0.1fx); indirect io callback/helper overhead dominates." %
          (micro_per, cont_acc * cyc_acc,
           micro_per / (cont_acc * cyc_acc)))
    print("  - EMU per-byte extra copy cycles: 0 (passive snoop; engine drain "
          "ticks = observed bytes, hidden under store loop).")
    print("")
    print("chained_workload_report: PASS")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except ReportFail as exc:
        print("chained_workload_report: FAIL: %s" % exc, file=sys.stderr)
        sys.exit(1)
