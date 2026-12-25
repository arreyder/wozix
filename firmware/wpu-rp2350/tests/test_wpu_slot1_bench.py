#!/usr/bin/env python3
"""A2-3672: Slot-1 WPU offload bench + stock 65C02 fallback differential test.

HOST/EMU only (0 MAME boots, 0 flashes, 0 Wozix kernel/Bank-59 bytes):
  * builds firmware/wpu-rp2350/bench/wpu_slot1_bench.s with cc65 at $0800;
  * runs it in tests/wpu_slot1_sim.c (vrEmu6502 W65C02 + real portable
    wpu_a2pico2_slot1_fast.c Slot-1 state machine at $C090-$C09F) with the
    RP2350B latency constants anchored to the a2e0 @ cac87724 bring-up;
  * checks the full A2BENCH report with the card present and absent, including
    exact output length <= the 512-byte A2BENCH COUT limit;
  * measures exact guest cycles for software vs offloaded CRC32/SHA256 on
    64/256/1024/4096 B, enforcing total = feed + control + poll + drain,
    bit-exact outputs, net saved cycles, and exact integer break-even sizes;
  * cross-checks all 8 absent-card fallback runs against the in-tree a2emu65
    65C02 simulator (bit-exact results and identical cycle counts);
  * runs negative controls: ERR/BUSY/zero/short/high OUT_LEN fault reports
    assert ok=0 and pass=0 for both ops, direct fault runs leave poisoned OUT
    untouched, prestaged junk FIFO/OP/LEN+DONE resets cleanly, and COUT
    monitor-zero-page ($24/$25/$28/$29) scrambling leaves state intact.
"""
import argparse
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
FW = HERE.parent
ROOT = FW.parents[1]
CC65 = Path(os.environ.get("CC65_DIR",
                           ROOT / "toolchains/.install/cc65/bin"))
VENDOR = ROOT / "tools/vendor/vrEmu6502/src"
BENCH_SRC = FW / "bench/wpu_slot1_bench.s"
BENCH_CFG = FW / "bench/wpu_slot1_bench.cfg"
SIM_SRC = FW / "tests/wpu_slot1_sim.c"
FAST_SRC = FW / "src/wpu_a2pico2_slot1_fast.c"
A2EMU_SRC = ROOT / "tools/a2emu65.c"

SIZES = (64, 256, 1024, 4096)
OPS = ("crc32", "sha256")
OP_NUM = {"crc32": 1, "sha256": 2}
PATTERN_BASE = 0x11
PATTERN_STEP = 29
PAYLOAD_MAX = 4096
BUF_ADDR = 0x5000
OUT_ADDR = 0x7100
A2BENCH_OUTPUT_MAX = 512

SEGMENTS = (
    ("pre", "seg_ctrl1_start", "seg_ctrl1_end"),
    ("feed", "seg_feed_start", "seg_feed_end"),
    ("ctrl", "seg_ctrl_start", "seg_ctrl_end"),
    ("poll", "seg_poll_start", "seg_poll_end"),
    ("drain", "seg_drain_start", "seg_drain_end"),
)


def run(cmd, timeout=300, check=True):
    p = subprocess.run([str(c) for c in cmd], stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, timeout=timeout)
    if check and p.returncode != 0:
        raise RuntimeError("command failed (%d): %s\n%s" %
                           (p.returncode, " ".join(str(c) for c in cmd),
                            p.stdout[-4000:]))
    return p.stdout


def fixture_bytes(n):
    return bytes((PATTERN_BASE + PATTERN_STEP * i) & 0xFF for i in range(n))


PAYLOAD = fixture_bytes(PAYLOAD_MAX)


def oracle(op, n):
    data = PAYLOAD[:n]
    if op == "crc32":
        return struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF)
    return hashlib.sha256(data).digest()


def parse_lbl(text, name):
    m = re.search(r"al\s+([0-9A-Fa-f]+)\s+\.?" + re.escape(name) + r"\b",
                  text)
    if not m:
        raise RuntimeError("label %s missing from ld65 label file" % name)
    return int(m.group(1), 16)


def build_if_needed(args, work):
    bin_path = Path(args.bin) if args.bin else None
    lbl_path = Path(args.lbl) if args.lbl else None
    sim_path = Path(args.sim) if args.sim else None
    if not bin_path or not lbl_path:
        cc65 = CC65
        if not (cc65 / "ca65").exists():
            raise RuntimeError("cc65 ca65 not found at %s (set CC65_DIR)" % cc65)
        obj = work / "wpu_slot1_bench.o"
        bin_path = work / "wpu_slot1_bench.bin"
        lbl_path = work / "wpu_slot1_bench.lbl"
        run([cc65 / "ca65", "--cpu", "65C02", "-I", FW / "bench",
             "-o", obj, BENCH_SRC])
        run([cc65 / "ld65", "-C", BENCH_CFG,
             "-m", work / "wpu_slot1_bench.map",
             "-o", bin_path, "-Ln", lbl_path, obj])
    if not sim_path:
        sim_path = work / "wpu_slot1_sim"
        cc = os.environ.get("CC", "cc")
        vr_obj = work / "vrEmu6502.o"
        run([cc, "-O2", "-w", "-I", VENDOR, "-c",
             VENDOR / "vrEmu6502.c", "-o", vr_obj])
        run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
             "-I", FW / "include", "-I", VENDOR,
             SIM_SRC, FAST_SRC, vr_obj, "-o", sim_path])
    if not bin_path.exists() or not lbl_path.exists():
        raise RuntimeError("missing bench binary/labels")
    if not sim_path.exists():
        raise RuntimeError("missing slot1 simulator %s" % sim_path)
    return bin_path, lbl_path, sim_path


def build_a2emu65(work):
    if os.environ.get("A2EMU65"):
        p = Path(os.environ["A2EMU65"])
        if not p.exists():
            raise RuntimeError("A2EMU65 does not exist: %s" % p)
        return p
    out = work / "a2emu65"
    cc = os.environ.get("CC", "cc")
    run([cc, "-O2", "-g0", "-std=gnu99", "-Wall", "-Wextra",
         "-Wno-maybe-uninitialized", "-I", VENDOR,
         A2EMU_SRC, VENDOR / "vrEmu6502.c", "-lz", "-o", out])
    return out


class Bench:
    def __init__(self, bin_path, lbl_path, sim_path, work):
        self.bin = Path(bin_path)
        self.sim = Path(sim_path)
        self.work = Path(work)
        self.labels = {}
        lbl_text = Path(lbl_path).read_text()
        for name in ("start", "start_exit", "bench_entry", "bench_done"):
            self.labels[name] = parse_lbl(lbl_text, name)
        for _, a, b in SEGMENTS:
            self.labels[a] = parse_lbl(lbl_text, a)
            self.labels[b] = parse_lbl(lbl_text, b)
        self._check_image_shape()

    def _check_image_shape(self):
        if self.labels["start"] != 0x0800:
            raise RuntimeError("start is $%04X, expected $0800" %
                               self.labels["start"])
        size = self.bin.stat().st_size
        if 0x0800 + size > BUF_ADDR:
            raise RuntimeError("binary end $%04X overlaps payload at $%04X" %
                               (0x0800 + size, BUF_ADDR))

    def sim_run(self, present, op_num, mode, length, *, segments=False,
                extra=()):
        cmd = [self.sim, "--bin", self.bin,
               "--entry", hex(self.labels["bench_entry"]),
               "--halt", hex(self.labels["bench_done"]),
               "--present", str(present), "--op", str(op_num),
               "--mode", str(mode), "--len", str(length),
               "--fill-payload", "--max-cycles", "300000000"]
        if segments:
            for name, a, b in SEGMENTS:
                cmd += ["--seg", "%s:%d:%d" %
                        (name, self.labels[a], self.labels[b])]
        cmd += list(extra)
        j = json.loads(run(cmd))
        if j.get("halt") != "HALT_PC":
            raise RuntimeError("simulator did not halt at bench_done: %r" % j)
        return j

    def sim_full(self, present, extra=()):
        cmd = [self.sim, "--bin", self.bin,
               "--entry", hex(self.labels["start"]),
               "--halt", hex(self.labels["start_exit"]),
               "--present", str(present), "--max-cycles", "300000000"]
        cmd += list(extra)
        j = json.loads(run(cmd, timeout=300))
        if j.get("halt") != "HALT_PC":
            raise RuntimeError("full report did not halt at start_exit: %r" % j)
        return j


def bytes_from_out(j, op):
    raw = bytes.fromhex(j["out_hex"])
    return raw[:4] if op == "crc32" else raw[:32]


def check_full_report(j, present):
    text = j["text"]
    if len(text.encode("ascii")) > A2BENCH_OUTPUT_MAX:
        raise RuntimeError("full report exceeds A2BENCH 512-byte COUT limit: %d" %
                           len(text.encode("ascii")))
    lines = text.splitlines()
    if len(lines) != 1 + 2 * len(SIZES) + 1:
        raise RuntimeError("unexpected full report line count %d:\n%s" %
                           (len(lines), text))
    want_hdr = "wpu_slot1_bench probe=%d caps=%02X" % (
        1 if present else 0, 0x0F if present else 0x00)
    if lines[0] != want_hdr:
        raise RuntimeError("bad report header: %r != %r" % (lines[0], want_hdr))
    idx = 1
    re_crc = re.compile(r"^crc32 (\d+) sw=([0-9A-F]{8}) out=([0-9A-F]{8}) "
                        r"ok=([01]) src=([WS])$")
    re_sha = re.compile(r"^sha256 (\d+) sw=([0-9A-F]{8}) out=([0-9A-F]{8}) "
                        r"ok=([01]) src=([WS])$")
    want_src = "W" if present else "S"
    for n in SIZES:
        m = re_crc.match(lines[idx]); idx += 1
        if not m:
            raise RuntimeError("bad crc32 report line: %r" % lines[idx - 1])
        got_n, sw, out, ok, src = int(m.group(1)), m.group(2), m.group(3), m.group(4), m.group(5)
        exp = oracle("crc32", n).hex().upper()
        if (got_n, sw, out, ok, src) != (n, exp, exp, "1", want_src):
            raise RuntimeError("crc32 report mismatch for %d: %r (want %s %s)" %
                               (n, lines[idx - 1], exp, want_src))
        m = re_sha.match(lines[idx]); idx += 1
        if not m:
            raise RuntimeError("bad sha256 report line: %r" % lines[idx - 1])
        got_n, sw, out, ok, src = int(m.group(1)), m.group(2), m.group(3), m.group(4), m.group(5)
        exp = oracle("sha256", n)[:4].hex().upper()
        if (got_n, sw, out, ok, src) != (n, exp, exp, "1", want_src):
            raise RuntimeError("sha256 report mismatch for %d: %r (want %s %s)" %
                               (n, lines[idx - 1], exp, want_src))
    if lines[idx] != "pass=1":
        raise RuntimeError("report did not end pass=1: %r" % lines[idx])
    return len(text.encode("ascii"))


def complement_hex8(sw):
    return "%08X" % ((int(sw, 16) ^ 0xFFFFFFFF) & 0xFFFFFFFF)


def check_full_report_fault(j):
    text = j["text"]
    if len(text.encode("ascii")) > A2BENCH_OUTPUT_MAX:
        raise RuntimeError("fault report exceeds A2BENCH 512-byte COUT limit")
    lines = text.splitlines()
    if len(lines) != 1 + 2 * len(SIZES) + 1:
        raise RuntimeError("unexpected fault report line count %d:\n%s" %
                           (len(lines), text))
    if lines[0] != "wpu_slot1_bench probe=1 caps=0F":
        raise RuntimeError("bad fault report header: %r" % lines[0])
    idx = 1
    re_crc = re.compile(r"^crc32 (\d+) sw=([0-9A-F]{8}) out=([0-9A-F]{8}) "
                        r"ok=([01]) src=([WS])$")
    re_sha = re.compile(r"^sha256 (\d+) sw=([0-9A-F]{8}) out=([0-9A-F]{8}) "
                        r"ok=([01]) src=([WS])$")
    for n in SIZES:
        for op, rx in (("crc32", re_crc), ("sha256", re_sha)):
            m = rx.match(lines[idx]); idx += 1
            if not m:
                raise RuntimeError("bad %s fault line: %r" % (op, lines[idx - 1]))
            got_n, sw, out, ok, src = int(m.group(1)), m.group(2), m.group(3), m.group(4), m.group(5)
            exp = oracle(op, n).hex().upper()
            if op == "sha256":
                exp = exp[:8]
            if got_n != n or sw != exp or out != complement_hex8(exp) or \
                    ok != "0" or src != "W":
                raise RuntimeError("fault %s %d line wrong: %r (sw %s, out %s/poison %s)" %
                                   (op, n, lines[idx - 1], exp,
                                    complement_hex8(exp), out))
    if lines[idx] != "pass=0":
        raise RuntimeError("fault report did not end pass=0: %r" % lines[idx])
    return len(text.encode("ascii"))


def check_segments(j, op_num, n):
    keys = {name for name, _, _ in SEGMENTS}
    got_keys = set(j["segments"].keys())
    if got_keys != keys:
        raise RuntimeError("segment keys %r != %r" % (got_keys, keys))
    comp = {
        "feed": j["segments"]["feed"],
        "control": j["segments"]["pre"] + j["segments"]["ctrl"],
        "poll": j["segments"]["poll"],
        "drain": j["segments"]["drain"],
    }
    if sum(comp.values()) != j["cycles"]:
        raise RuntimeError("component sum %d != total %d for op=%d len=%d" %
                           (sum(comp.values()), j["cycles"], op_num, n))
    if j["unattributed"] != 0:
        raise RuntimeError("unattributed cycles=%d for op=%d len=%d" %
                           (j["unattributed"], op_num, n))
    if min(comp.values()) < 0:
        raise RuntimeError("negative component cycles")
    return comp


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--bin", help="prebuilt wpu_slot1_bench.bin")
    ap.add_argument("--lbl", help="prebuilt ld65 label file")
    ap.add_argument("--sim", help="prebuilt wpu_slot1_sim binary")
    ap.add_argument("--work", help="scratch directory (default: temp)")
    ap.add_argument("--json", help="write measurement report JSON")
    ap.add_argument("--a2emu65", help="prebuilt a2emu65 (else build from source)")
    args = ap.parse_args(argv)

    if args.work:
        work = Path(args.work)
        work.mkdir(parents=True, exist_ok=True)
    else:
        work = Path(tempfile.mkdtemp(prefix="a2-3672-bench-"))
    bin_path, lbl_path, sim_path = build_if_needed(args, work)
    bench = Bench(bin_path, lbl_path, sim_path, work)
    if args.a2emu65:
        a2emu65 = Path(args.a2emu65)
    else:
        a2emu65 = build_a2emu65(work)

    report = {
        "task": "A2-3672",
        "binary_bytes": bench.bin.stat().st_size,
        "entry": "0x%04X" % bench.labels["start"],
        "anchor": {
            "physical_target": "a2e0 slot 1 A2Pico2 REDACTED_DEVICE_ID",
            "base_sha": "cac87724f1f959bc8f9e8ad43accc8ce0cdecd03",
            "poll_loop_cycles": 27,
            "crc32_worst_polls": 27,
            "sha256_polls": {"1024": 21, "4096": 72},
            "source": "evidence/a2pico2-REDACTED_DEVICE_ID/PHYSICAL-SLOT1-BRINGUP-cac87724.md",
        },
        "sizes": {},
        "reports": {},
        "a2emu65": [],
    }

    # --- standalone A2BENCH report, present + absent + signature mismatch ---
    full_present = bench.sim_full(1)
    n_present = check_full_report(full_present, True)
    full_absent = bench.sim_full(0)
    n_absent = check_full_report(full_absent, False)
    if full_present["flags"] != 3 or full_present["status"] != 0x80 or \
            full_present["error"] != 0:
        raise RuntimeError("present full report final state wrong: %r" %
                           {k: full_present[k] for k in ("flags", "status", "error")})
    if full_present["out_hex"] != oracle("sha256", 4096).hex():
        raise RuntimeError("present full report final digest mismatch")
    if full_absent["flags"] != 0 or full_absent["status"] != 0 or \
            full_absent["error"] != 0:
        raise RuntimeError("absent full report final state wrong: %r" %
                           {k: full_absent[k] for k in ("flags", "status", "error")})
    if full_absent["out_hex"] != oracle("sha256", 4096).hex():
        raise RuntimeError("absent full report final digest mismatch")
    report["reports"] = {
        "present": {"text": full_present["text"], "bytes": n_present,
                    "cycles": full_present["cycles"]},
        "absent": {"text": full_absent["text"], "bytes": n_absent,
                   "cycles": full_absent["cycles"]},
    }
    print("slot1 bench: full A2BENCH report present/absent PASS "
          "(%d/%d bytes <= %d)" %
          (n_present, n_absent, A2BENCH_OUTPUT_MAX))

    # ZP-01 negative control: A2BENCH COUT hook may clobber monitor $24/$25/$28/$29.
    full_scramble = bench.sim_full(1, extra=("--cout-scramble",))
    if full_scramble["text"] != full_present["text"] or \
            full_scramble["out_hex"] != full_present["out_hex"] or \
            full_scramble["flags"] != 3 or full_scramble["status"] != 0x80 or \
            full_scramble["error"] != 0:
        raise RuntimeError("COUT monitor-ZP scramble changed report/state: %r" %
                           {k: full_scramble[k] for k in
                            ("flags", "status", "error")})
    report["reports"]["scramble_monitor_zp"] = {
        "bytes": n_present, "cycles": full_scramble["cycles"],
        "text_identical": True}
    print("slot1 bench: COUT monitor-ZP scramble ($24/$25/$28/$29) PASS")

    # EVID-01 negative controls: failed WPU runs must print ok=0 and pass=0.
    fault_reports = {}
    fault_expect = {
        "err": (1, 0x22),
        "busy": (2, 0x40),
        "outlen-zero": (3, 0x80),
        "outlen-short": (3, 0x80),
        "outlen-high": (3, 0x80),
    }
    for fault, (want_err, want_status) in fault_expect.items():
        jf = bench.sim_full(1, extra=("--fault", fault))
        nf = check_full_report_fault(jf)
        if jf["flags"] != 7 or jf["error"] != want_err or \
                jf["status"] != want_status:
            raise RuntimeError("fault %s full report final state wrong: %r" %
                               (fault, {k: jf[k] for k in
                                        ("flags", "status", "error")}))
        fault_reports[fault] = {
            "bytes": nf, "cycles": jf["cycles"], "flags": jf["flags"],
            "status": jf["status"], "error": jf["error"]}
        print("slot1 bench: fault %-12s report PASS (both ops ok=0 pass=0, %d B)" %
              (fault, nf))
    report["fault_reports"] = fault_reports

    # Direct mode-1 fault runs leave prefilled OUT untouched and set error/status.
    poison_out = "a5" * 32
    poison_pokes = []
    for i in range(32):
        poison_pokes += ["--poke", "0x%04X:0xA5" % (OUT_ADDR + i)]
    direct_faults = 0
    for fault, (want_err, want_status) in fault_expect.items():
        for op in OPS:
            j = bench.sim_run(1, OP_NUM[op], 1, 64,
                              extra=["--fault", fault] + poison_pokes)
            if (j["flags"] & 0x04) == 0 or j["error"] != want_err or \
                    j["status"] != want_status or j["out_hex"] != poison_out:
                raise RuntimeError("direct fault %s %s control wrong: %r" %
                                   (fault, op,
                                    {k: j[k] for k in
                                     ("flags", "status", "error", "out_hex")}))
            direct_faults += 1
    report["direct_fault_controls"] = direct_faults
    print("slot1 bench: direct fault controls PASS (%d/10; OUT stays poisoned)" %
          direct_faults)

    # Exact signature probe: each of the four identity bytes has veto power.
    sig = {0xC090: 0x57, 0xC091: 0x50, 0xC092: 0x01, 0xC093: 0x0F}
    for bad_addr, bad_val in ((0xC090, 0x56), (0xC091, 0x51),
                              (0xC092, 0x02), (0xC093, 0x0E)):
        extra = []
        for addr, val in sig.items():
            extra += ["--poke", "0x%04X:0x%02X" %
                      (addr, bad_val if addr == bad_addr else val)]
        j = bench.sim_run(0, 1, 1, 64, extra=extra)
        if j["flags"] != 0 or j["error"] != 0:
            raise RuntimeError("signature mismatch at $%04X was accepted: %r" %
                               (bad_addr, j))
        if bytes_from_out(j, "crc32") != oracle("crc32", 64):
            raise RuntimeError("fallback result wrong after signature mismatch")

    # --- exact guest cycle matrix ---
    for op in OPS:
        op_num = OP_NUM[op]
        for n in SIZES:
            wpu = bench.sim_run(1, op_num, 1, n, segments=True)
            if wpu["flags"] != 3 or wpu["error"] != 0 or \
                    (wpu["status"] & 0xA0) != 0x80:
                raise RuntimeError("WPU offload flags/status wrong: %r" %
                                   {k: wpu[k] for k in
                                    ("flags", "status", "error")})
            if bytes_from_out(wpu, op) != oracle(op, n):
                raise RuntimeError("WPU %s %d output mismatch" % (op, n))
            comp = check_segments(wpu, op_num, n)

            sw = bench.sim_run(0, op_num, 0, n)
            if sw["flags"] != 0 or sw["error"] != 0:
                raise RuntimeError("software absent flags/error wrong: %r" % sw)
            if bytes_from_out(sw, op) != oracle(op, n):
                raise RuntimeError("software %s %d output mismatch" % (op, n))

            fb = bench.sim_run(0, op_num, 1, n)
            if fb["flags"] != 0 or fb["error"] != 0:
                raise RuntimeError("absent auto-fallback flags wrong: %r" % fb)
            if bytes_from_out(fb, op) != oracle(op, n):
                raise RuntimeError("absent auto-fallback %s %d output mismatch" %
                                   (op, n))
            if fb["cycles"] < sw["cycles"]:
                raise RuntimeError("fallback path somehow faster than forced sw")

            swp = bench.sim_run(1, op_num, 0, n)
            if (swp["flags"] & 0x03) != 0x01 or swp["error"] != 0:
                raise RuntimeError("forced software on present card flags wrong")
            if bytes_from_out(swp, op) != oracle(op, n):
                raise RuntimeError("forced software output mismatch")

            net = sw["cycles"] - wpu["cycles"]
            if net <= 0:
                raise RuntimeError("WPU %s %d did not save cycles: %d" %
                                   (op, n, net))
            row = {
                "op": op, "len": n,
                "software_cycles": sw["cycles"],
                "wpu_cycles": wpu["cycles"],
                "net_saved_cycles": net,
                "components": comp,
                "wpu_flags": wpu["flags"],
                "wpu_status": wpu["status"],
                "fallback_absent_cycles": fb["cycles"],
            }
            report["sizes"]["%s_%d" % (op, n)] = row
            print("slot1 bench: %-6s %4d total=%6d [feed=%5d ctrl=%4d "
                  "poll=%4d drain=%3d] sw=%8d net=%+9d" %
                  (op, n, wpu["cycles"], comp["feed"], comp["control"],
                   comp["poll"], comp["drain"], sw["cycles"], net))

    # ABI-01 negative control: pre-staged junk FIFO/OP/LEN+DONE must be reset.
    dirty = 0
    for op in OPS:
        op_num = OP_NUM[op]
        for n in SIZES:
            jd = bench.sim_run(1, op_num, 1, n,
                               extra=("--prestage-junk", "7"))
            if jd["flags"] != 3 or jd["error"] != 0 or \
                    (jd["status"] & 0xA0) != 0x80:
                raise RuntimeError("dirty-device %s %d flags/status wrong: %r" %
                                   (op, n, {k: jd[k] for k in
                                            ("flags", "status", "error")}))
            if bytes_from_out(jd, op) != oracle(op, n):
                raise RuntimeError("dirty-device %s %d output mismatch" % (op, n))
            want_cycles = report["sizes"]["%s_%d" % (op, n)]["wpu_cycles"]
            if jd["cycles"] != want_cycles:
                raise RuntimeError("dirty-device %s %d cycles %d != clean %d" %
                                   (op, n, jd["cycles"], want_cycles))
            dirty += 1
    report["dirty_device_controls"] = dirty
    print("slot1 bench: prestaged junk FIFO/OP/LEN+DONE reset PASS "
          "(%d/8 bit-exact)" % dirty)

    # --- exact integer break-even payload sizes ---
    for op in OPS:
        op_num = OP_NUM[op]
        found = None
        prior = None
        limit = 128 if op == "crc32" else 16
        for n in range(0, limit + 1):
            sw = bench.sim_run(0, op_num, 0, n)["cycles"]
            wp = bench.sim_run(1, op_num, 1, n)["cycles"]
            if wp <= sw and found is None:
                found = {"len": n, "software_cycles": sw, "wpu_cycles": wp,
                         "net_saved_cycles": sw - wp}
                if prior is not None:
                    found["previous"] = prior
            if found is not None:
                break
            prior = {"len": n, "software_cycles": sw, "wpu_cycles": wp}
        if found is None:
            raise RuntimeError("no break-even found for %s <= %d B" %
                               (op, limit))
        if op == "crc32" and not (1 <= found["len"] <= 64):
            raise RuntimeError("unexpected CRC32 break-even %d" % found["len"])
        if op == "sha256" and found["len"] > 1:
            raise RuntimeError("unexpected SHA256 break-even %d" % found["len"])
        report["break_even"] = report.get("break_even", {})
        report["break_even"][op] = found
        print("slot1 bench: break-even %-6s = %d B (sw=%d wpu=%d)" %
              (op, found["len"], found["software_cycles"],
               found["wpu_cycles"]))

    # --- a2emu65 absent-card fallback differential ---
    payload_path = work / "payload-4096.bin"
    payload_path.write_bytes(PAYLOAD)
    for op in OPS:
        op_num = OP_NUM[op]
        for n in SIZES:
            params = work / ("params-%s-%d.bin" % (op, n))
            params.write_bytes(bytes((op_num, 1, n & 0xFF, (n >> 8) & 0xFF)))
            out = run([
                a2emu65,
                "--load", "main:0x0000:%s" % params,
                "--load", "main:0x0800:%s" % bench.bin,
                "--load", "main:0x5000:%s" % payload_path,
                "--pc", hex(bench.labels["bench_entry"]),
                "--halt-pc", hex(bench.labels["bench_done"]),
                "--max-cycles", "300000000",
                "--dump", "main:0x7100:32",
                "--dump", "main:0x0070:8",
            ], timeout=300)
            mh = re.search(r"HALT=(\S+) cycles=(\d+) PC=\$([0-9A-Fa-f]+)", out)
            if not mh or mh.group(1) != "HALT_PC":
                raise RuntimeError("a2emu65 did not halt: %s" % out[-1000:])
            cyc = int(mh.group(2))
            if int(mh.group(3), 16) != bench.labels["bench_done"]:
                raise RuntimeError("a2emu65 halted at wrong PC")
            dumps = {}
            for md in re.finditer(r"main:\$([0-9A-Fa-f]{4}):([0-9A-F ]*)",
                                  out):
                dumps[int(md.group(1), 16)] = bytes(
                    int(x, 16) for x in md.group(2).split())
            outb = dumps[OUT_ADDR]
            zp = dumps[0x70]
            if zp[0] != 0 or zp[2] != 0:
                raise RuntimeError("a2emu65 fallback flags/error nonzero: %r" % zp)
            if bytes_from_out({"out_hex": outb.hex()}, op) != oracle(op, n):
                raise RuntimeError("a2emu65 %s %d result mismatch" % (op, n))
            fb_sim = report["sizes"]["%s_%d" % (op, n)]["fallback_absent_cycles"]
            if cyc != fb_sim:
                raise RuntimeError("a2emu65 %s %d cycles %d != sim fallback %d" %
                                   (op, n, cyc, fb_sim))
            report["a2emu65"].append({
                "op": op, "len": n, "cycles": cyc,
                "flags": zp[0], "status": zp[1], "error": zp[2],
                "bit_exact": True, "cycle_match_sim": True,
            })
    print("slot1 bench: a2emu65 absent-card fallback 8/8 bit-exact, cycles match")

    report["verdict"] = "PASS"
    if args.json:
        Path(args.json).write_text(json.dumps(report, indent=2) + "\n")
    print("slot1 bench: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
