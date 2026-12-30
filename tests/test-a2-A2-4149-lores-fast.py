#!/usr/bin/env python3
"""A2-4149: matched 65C02 cycle comparison for --backend lores after the
unified woz_lores_fast_backend switch (wozcube_dlores.h, g_lores == 1).

Compiles tests/guest/test-a2-A2-4149-lores-fast.c with
sdk/maux/bin/mos-maux-clang -Oz, runs it in a2emu65 with repeats=1/2 and
subtracts the NOP repeat delta.  Compares exact old A2-4132 Lo-Res cycles
(the pre-PR wozcube_lores.h backend on the same pose/viewport) and enforces
the <= +10% raster gate on both workload bases:
  HUD4 basis   = begin + 4 direct HUD rows + blit + mesh edges (A2-4132)
  SETHUD basis = begin + backend 4-line set_hud + blit + mesh edges
Also verifies 0/64 screen-hole bytes modified on every op and deterministic
blit repeat cycles.
"""
import argparse
import json
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
OPS = [("NOP", 0), ("BEGIN", 1), ("HUD4", 2), ("SETHUD", 3), ("BLIT", 4),
       ("CUBE", 5), ("ICOSA", 6), ("TORUS32", 7), ("MESH64", 8)]
MESH_EDGES = {"CUBE": 12, "ICOSA": 30, "TORUS32": 64, "MESH64": 128}
OLD_COMPONENTS = {"BEGIN": 11157, "HUD4": 6489, "SETHUD": 17136,
                  "BLIT": 16492}
OLD_DRAW = {"CUBE": 34555, "ICOSA": 57030, "TORUS32": 61674,
            "MESH64": 112315}
OLD_RASTER_HUD4 = {"CUBE": 68693, "ICOSA": 91168, "TORUS32": 95812,
                   "MESH64": 146453}
OLD_RASTER_SETHUD = {n: (OLD_COMPONENTS["BEGIN"] + OLD_COMPONENTS["SETHUD"] +
                         OLD_COMPONENTS["BLIT"] + OLD_DRAW[n])
                     for n in MESH_EDGES}
MAX_PCT = 10.0


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=180, **kw)
    if r.returncode != 0:
        sys.exit("A2-4149: command failed rc=%d: %s\n%s\n%s" %
                 (r.returncode, " ".join(str(c) for c in cmd),
                  r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def build_guest(td, nm):
    guest = td / "test-a2-A2-4149-lores-fast.bin"
    run([ROOT / "sdk/maux/bin/mos-maux-clang", "-Oz", "-Wall", "-Wextra",
         "-I", ROOT / "apps/maux",
         "-I", ROOT / "firmware/wpu-runtime/include",
         "-o", guest,
         ROOT / "tests/guest/test-a2-A2-4149-lores-fast.c"])
    syms = {}
    for line in run([nm, str(guest) + ".elf"]).splitlines():
        fields = line.split()
        if len(fields) == 3:
            syms[fields[2]] = int(fields[0], 16)
    bss_end = syms.get("__bss_end")
    if bss_end is None:
        sys.exit("A2-4149: no __bss_end symbol in guest ELF")
    if bss_end >= 0x4000:
        sys.exit("A2-4149: guest BSS $%04X overlaps param block $4000" % bss_end)
    if "woz_lores_blit" not in syms:
        sys.exit("A2-4149: guest ELF missing woz_lores_blit symbol")
    return guest, bss_end, guest.stat().st_size


def emu_run(emu, guest, par_file, op, reps):
    par_file.write_bytes(bytes([op, reps]))
    cmd = [emu,
           "--load", "main:0x800:%s" % guest,
           "--load", "main:0x4000:%s" % par_file,
           "--pc", "0x800", "--halt-pc", "0x780",
           "--max-cycles", "200000000",
           "--dump", "main:0x4040:6"]
    out = run(cmd)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
    if not m:
        sys.exit("A2-4149: a2emu65 did not halt\n%s" % out[-2000:])
    rb = re.search(r"main:\$4040: ((?:[0-9A-F]{2} ?)+)", out)
    result = bytes.fromhex(rb.group(1)) if rb else b""
    return int(m.group(1)), result


def measure_cycles(emu, guest, par_file):
    raw = {}
    for name, op in OPS:
        c1, r1 = emu_run(emu, guest, par_file, op, 1)
        c2, r2 = emu_run(emu, guest, par_file, op, 2)
        if len(r1) < 6 or len(r2) < 6:
            sys.exit("A2-4149: short result block for %s" % name)
        if r1[0] != op or r2[0] != op or r1[1] != 1 or r2[1] != 2:
            sys.exit("A2-4149: result op/reps mismatch for %s" % name)
        if r1[2] != 0 or r2[2] != 0:
            sys.exit("A2-4149: %s modified screen holes (%d/%d)" %
                     (name, r1[2], r2[2]))
        if name in MESH_EDGES and r1[5] != MESH_EDGES[name]:
            sys.exit("A2-4149: %s edges=%d want %d" %
                     (name, r1[5], MESH_EDGES[name]))
        if c2 <= c1:
            sys.exit("A2-4149: non-positive repeat delta for %s" % name)
        raw[name] = (c1, c2, c2 - c1, r1, r2)
    nop_delta = raw["NOP"][2]
    cycles = {name: raw[name][2] - nop_delta for name, _op in OPS}
    for name in ("BEGIN", "HUD4", "SETHUD", "BLIT", "CUBE", "ICOSA",
                 "TORUS32", "MESH64"):
        if cycles[name] <= 0:
            sys.exit("A2-4149: bad cycle count %s=%d" % (name, cycles[name]))
    c1b, _ = emu_run(emu, guest, par_file, 4, 1)
    c2b, _ = emu_run(emu, guest, par_file, 4, 2)
    if (c2b - c1b) != raw["BLIT"][2]:
        sys.exit("A2-4149: nondeterministic blit cycles")
    return cycles, raw


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=pathlib.Path)
    args = ap.parse_args()
    emu = shutil.which("a2emu65")
    if not emu:
        sys.exit("A2-4149: a2emu65 not on PATH")
    nm = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
    if not nm.is_file():
        nm = shutil.which("llvm-nm")
    if not nm:
        sys.exit("A2-4149: llvm-nm not found")
    with tempfile.TemporaryDirectory(prefix="a2-4149-") as tdname:
        td = pathlib.Path(tdname)
        guest, bss_end, guest_size = build_guest(td, nm)
        print("guest: %d B, __bss_end=$%04X (< $4000)" %
              (guest_size, bss_end))
        par = td / "par.bin"
        cycles, raw = measure_cycles(emu, guest, par)
        print("components: begin=%d hud4=%d sethud=%d blit=%d" %
              (cycles["BEGIN"], cycles["HUD4"], cycles["SETHUD"],
               cycles["BLIT"]))
        for name in ("BEGIN", "HUD4", "SETHUD", "BLIT"):
            old = OLD_COMPONENTS[name]
            pct = 100.0 * (cycles[name] - old) / old
            print("%-7s new=%6d  old=%6d  %+6.2f%%" %
                  (name, cycles[name], old, pct))
        rows = []
        ok = True
        for name in ("CUBE", "ICOSA", "TORUS32", "MESH64"):
            draw = cycles[name]
            raster_hud = (cycles["BEGIN"] + cycles["HUD4"] +
                          cycles["BLIT"] + draw)
            raster_sethud = (cycles["BEGIN"] + cycles["SETHUD"] +
                             cycles["BLIT"] + draw)
            old_hud = OLD_RASTER_HUD4[name]
            old_sethud = OLD_RASTER_SETHUD[name]
            pct_hud = 100.0 * (raster_hud - old_hud) / old_hud
            pct_sethud = 100.0 * (raster_sethud - old_sethud) / old_sethud
            if pct_hud > MAX_PCT or pct_sethud > MAX_PCT:
                ok = False
            rows.append({
                "mesh": name,
                "edges": MESH_EDGES[name],
                "draw_cycles": draw,
                "raster_hud4_cycles": raster_hud,
                "old_a2_4132_raster_hud4_cycles": old_hud,
                "delta_hud4_pct": round(pct_hud, 2),
                "raster_sethud_cycles": raster_sethud,
                "old_a2_4132_raster_sethud_cycles": old_sethud,
                "delta_sethud_pct": round(pct_sethud, 2),
                "speedup_vs_old_hud4": round(old_hud / raster_hud, 3),
            })
            print("%-7s edges=%3d draw=%6d  HUD4=%6d old=%6d %+6.2f%%  "
                  "SETHUD=%6d old=%6d %+6.2f%%" %
                  (name, MESH_EDGES[name], draw, raster_hud, old_hud,
                   pct_hud, raster_sethud, old_sethud, pct_sethud))
        print("gate: raster <= +%.1f%% on both HUD4/SETHUD bases: %s" %
              (MAX_PCT, "PASS" if ok else "FAIL"))
        print("lores screen holes modified: 0/64")
        doc = {
            "task": "A2-4149",
            "guest_bytes": guest_size,
            "guest_bss_end": bss_end,
            "components": {k: cycles[k] for k in
                           ("BEGIN", "HUD4", "SETHUD", "BLIT")},
            "old_components": OLD_COMPONENTS,
            "mesh_draw_cycles": {n: cycles[n] for n in MESH_EDGES},
            "rows": rows,
            "max_pct_allowed": MAX_PCT,
            "gate_pass": ok,
            "raw_cycle_runs": {k: {"c1": v[0], "c2": v[1], "delta": v[2]}
                               for k, v in raw.items()},
            "screen_holes_modified": 0,
            "old_reference": "A2-4132 wozcube_lores.h backend (same pose 37,91,13 40x40)",
        }
        if args.json:
            args.json.write_text(json.dumps(doc, indent=1) + "\n")
        if not ok:
            print("A2_4149_LORES_FAST FAIL")
            return 1
        print("A2_4149_LORES_FAST PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
