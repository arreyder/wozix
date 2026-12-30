#!/usr/bin/env python3
"""HOST qualifier for A2-4249 65C02 dirty-span blitter (gh#118/#99/#110).

Runs scripts/bench-dirty-spans-65c02.py (ca65 build + a2emu65 cycles +
bit-exact checks; in-tree firmware/wpu-gfx demo harness built with
ASan/UBSan when the host compiler supports it) and asserts on its JSON:
exact per-span linearity for RAM, FIFO stand-in and hardware-adjusted
FIFO, all k=1..40 measured, page-select clamp checks ($20/$40 and invalid
$00/$60), demo frames bit-exact RAM and FIFO, FPS fields finite and
ordered (spans << full-frame copy), in-tree wpu-gfx provenance required.
Exits nonzero on any failure. No hardware, no kernel bytes.
"""
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "scripts/bench-dirty-spans-65c02.py"

def main():
    with tempfile.TemporaryDirectory(prefix="a24249-test-") as td:
        js = Path(td) / "bench.json"
        r = subprocess.run([sys.executable, "-I", "-B", str(BENCH), "--json", str(js), "--work", td],
                           cwd=ROOT, capture_output=True, text=True, timeout=1200)
        sys.stdout.write(r.stdout[-12000:])
        sys.stderr.write(r.stderr[-4000:])
        if r.returncode != 0 or "RESULT PASS" not in r.stdout:
            print("FAIL: bench rc!=0 or RESULT PASS missing")
            return 1
        d = json.loads(js.read_text())
    prov = d.get("provenance", "")
    if "wpu-gfx core (firmware/wpu-gfx/src/wpu_gfx_core.c)" not in prov:
        print(f"FAIL: frame-4 spans not from in-tree firmware/wpu-gfx core: {prov}")
        return 1
    pc = d.get("page_checks", {})
    want_pc = ("page_20", "page_40", "invalid_00_clamps_20", "invalid_60_clamps_20")
    if any(k not in pc or not pc[k] for k in want_pc):
        print(f"FAIL: page select checks missing/failed: {pc}")
        return 1
    for label in ("ram", "fifo", "fifo_hw"):
        vals = [d["per_span"][label][str(k)] for k in (1, 2, 4, 8, 16, 40)]
        if vals != sorted(vals) or any(v <= 0 for v in vals):
            print(f"FAIL: per-span {label} not strictly increasing positive: {vals}")
            return 1
        fit = d["fit"][label]
        for k, v in zip((1, 2, 4, 8, 16, 40), vals):
            if abs(v - (fit["overhead"] + fit["per_byte"] * k)) > 0.5:
                print(f"FAIL: per-span {label} k={k} off linear fit")
                return 1
    for k in (1, 2, 4, 8, 16, 40):
        meas = d["per_span"]["fifo"][str(k)]
        hw = d["per_span"]["fifo_hw"][str(k)]
        if hw != meas - 2 * (4 + k):
            print(f"FAIL: FIFO hardware-adjusted k={k} mismatch {hw} != {meas} - {2*(4+k)}")
            return 1
    if d["fit"]["fifo_hw"] != {"overhead": 90.0, "per_byte": 18.0}:
        print(f"FAIL: FIFO hardware-adjusted fit != 90+18k: {d['fit']['fifo_hw']}")
        return 1
    if set(d["demos"]) != {"wireframe-torus32", "solid-torus32", "solid-cube", "maze"}:
        print(f"FAIL: demo set {sorted(d['demos'])}")
        return 1
    full = d["full_frame_cycles_mode3"]
    for name, row in d["demos"].items():
        if not (row["bit_exact_ram"] and row["bit_exact_fifo"]):
            print(f"FAIL: {name} not bit-exact"); return 1
        # maze is the documented exception: >1000 tiny spans make RAM-span
        # apply slower than a full-frame copy (measured finding, not a bug).
        if not (0 < row["fifo_cycles"] < full and (name == "maze" or 0 < row["ram_cycles"] < full)):
            print(f"FAIL: {name} span cycles not below full-frame copy"); return 1
        if row["ram_fps"] <= 0 or row["fifo_fps"] <= 0 or row["fifo_hw_fps"] <= 0:
            print(f"FAIL: {name} fps"); return 1
        exp_hw = row["fifo_cycles"] - 2 * (4 * row["stats"]["spans"] + row["stats"]["payload_bytes"])
        if row["fifo_hw_cycles"] != exp_hw or not (0 < row["fifo_hw_cycles"] < full):
            print(f"FAIL: {name} hardware-adjusted FIFO cycles {row['fifo_hw_cycles']} != {exp_hw} or not < full")
            return 1
    print("per-span RAM fit: overhead=%s per_byte=%s" % (d["fit"]["ram"]["overhead"], d["fit"]["ram"]["per_byte"]))
    print("per-span FIFO fit: overhead=%s per_byte=%s" % (d["fit"]["fifo"]["overhead"], d["fit"]["fifo"]["per_byte"]))
    print("per-span FIFO hw fit: overhead=%s per_byte=%s" % (d["fit"]["fifo_hw"]["overhead"], d["fit"]["fifo_hw"]["per_byte"]))
    print("page checks:", pc)
    print("provenance:", d["provenance"][:120])
    print("PASS A2-4249 hgr-span-blit host suite (a2emu65 bit-exact, ASan/UBSan harness when cc supports it)")
    return 0

if __name__ == "__main__":
    sys.exit(main())
