#!/usr/bin/env python3
"""A2-4132: shadow-buffered 8-bit Bresenham Lo-Res backend cycle proof.

Compiles tests/guest/test-a2-A2-4132-lores-shadow.c with
sdk/maux/bin/mos-maux-clang -Oz (NOT mos-apple2-clang), runs it in a2emu65
with repeats=1/2 and subtracts the NOP repeat delta to measure exact 65C02
cycles for:
  begin  = memset(shadow, 0, 800)            (IRQs enabled)
  hud4   = woz_lores_hud_row x4              (4 x 40-byte HUD rows)
  sethud = wozcube_lores_set_hud(4 lines)    (backend string splitter)
  blit   = wozcube_lores_end()               (20-row woz_lores_blit)
  cube / icosa / torus32 / mesh64            (8-bit Bresenham into shadow)
and verifies every op leaves 0/64 screen-hole bytes modified.

New raster total = begin + hud4 + blit + draw_mesh (same workload basis as
f06f8776's A2-4117 raster = CLEAR + HUD + mesh edges).  The old reference
values below are the exact f06f8776 A2-4117 raster cycles (114213, 175164,
186515, 320933; rounded 114k/175k/186k/321k in the A2-4132 assignment).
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
OPS = [("NOP", 0), ("BEGIN", 1), ("HUD4", 2), ("BLIT", 3),
       ("CUBE", 4), ("ICOSA", 5), ("TORUS32", 6), ("MESH64", 7),
       ("SETHUD", 8)]
MESH_EDGES = {"CUBE": 12, "ICOSA": 30, "TORUS32": 64, "MESH64": 128}
# Exact f06f8776 A2-4117 raster cycles (CLEAR + HUD4 + mesh edges).
OLD_RASTER = {"CUBE": 114213, "ICOSA": 175164,
              "TORUS32": 186515, "MESH64": 320933}


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=180, **kw)
    if r.returncode != 0:
        sys.exit("A2-4132: command failed rc=%d: %s\n%s\n%s" %
                 (r.returncode, " ".join(str(c) for c in cmd),
                  r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def build_guest(td, nm):
    guest = td / "test-a2-A2-4132-lores-shadow.bin"
    run([ROOT / "sdk/maux/bin/mos-maux-clang", "-Oz", "-Wall", "-Wextra",
         "-I", ROOT / "apps/maux",
         "-I", ROOT / "firmware/wpu-runtime/include",
         "-o", guest,
         ROOT / "tests/guest/test-a2-A2-4132-lores-shadow.c"])
    syms = {}
    for line in run([nm, str(guest) + ".elf"]).splitlines():
        fields = line.split()
        if len(fields) == 3:
            syms[fields[2]] = int(fields[0], 16)
    bss_end = syms.get("__bss_end")
    if bss_end is None:
        sys.exit("A2-4132: no __bss_end symbol in guest ELF")
    if bss_end >= 0x4000:
        sys.exit("A2-4132: guest BSS $%04X overlaps param block $4000" % bss_end)
    if "woz_lores_blit" not in syms:
        sys.exit("A2-4132: guest ELF missing woz_lores_blit symbol")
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
        sys.exit("A2-4132: a2emu65 did not halt\n%s" % out[-2000:])
    rb = re.search(r"main:\$4040: ((?:[0-9A-F]{2} ?)+)", out)
    result = bytes.fromhex(rb.group(1)) if rb else b""
    return int(m.group(1)), result


def measure_cycles(emu, guest, par_file, td):
    raw = {}
    for name, op in OPS:
        c1, r1 = emu_run(emu, guest, par_file, op, 1)
        c2, r2 = emu_run(emu, guest, par_file, op, 2)
        if len(r1) < 6 or len(r2) < 6:
            sys.exit("A2-4132: short result block for %s" % name)
        if r1[0] != op or r2[0] != op or r1[1] != 1 or r2[1] != 2:
            sys.exit("A2-4132: result op/reps mismatch for %s" % name)
        if r1[2] != 0 or r2[2] != 0:
            sys.exit("A2-4132: %s modified screen holes (%d/%d)" %
                     (name, r1[2], r2[2]))
        if name in MESH_EDGES and r1[5] != MESH_EDGES[name]:
            sys.exit("A2-4132: %s edges=%d want %d" %
                     (name, r1[5], MESH_EDGES[name]))
        if c2 <= c1:
            sys.exit("A2-4132: non-positive repeat delta for %s" % name)
        raw[name] = (c1, c2, c2 - c1, r1, r2)
    nop_delta = raw["NOP"][2]
    cycles = {}
    for name, _op in OPS:
        cycles[name] = raw[name][2] - nop_delta
    for name in ("BEGIN", "HUD4", "SETHUD", "BLIT", "CUBE", "ICOSA",
                 "TORUS32", "MESH64"):
        if cycles[name] <= 0:
            sys.exit("A2-4132: bad cycle count %s=%d" % (name, cycles[name]))
    c1b, _ = emu_run(emu, guest, par_file, 3, 1)
    c2b, _ = emu_run(emu, guest, par_file, 3, 2)
    if (c2b - c1b) != raw["BLIT"][2]:
        sys.exit("A2-4132: nondeterministic blit cycles")
    return cycles, raw


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=pathlib.Path)
    args = ap.parse_args()
    emu = shutil.which("a2emu65")
    if not emu:
        sys.exit("A2-4132: a2emu65 not on PATH")
    nm = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
    if not nm.is_file():
        nm = shutil.which("llvm-nm")
    if not nm:
        sys.exit("A2-4132: llvm-nm not found")
    with tempfile.TemporaryDirectory(prefix="a2-4132-") as tdname:
        td = pathlib.Path(tdname)
        guest, bss_end, guest_size = build_guest(td, nm)
        print("guest: %d B, __bss_end=$%04X (< $4000)" %
              (guest_size, bss_end))
        par = td / "par.bin"
        cycles, raw = measure_cycles(emu, guest, par, td)
        print("components: begin=%d hud4=%d sethud=%d blit=%d" %
              (cycles["BEGIN"], cycles["HUD4"], cycles["SETHUD"],
               cycles["BLIT"]))
        rows = []
        for name in ("CUBE", "ICOSA", "TORUS32", "MESH64"):
            draw = cycles[name]
            raster = cycles["BEGIN"] + cycles["HUD4"] + cycles["BLIT"] + draw
            old = OLD_RASTER[name]
            pct = 100.0 * (raster - old) / old
            rows.append({
                "mesh": name,
                "edges": MESH_EDGES[name],
                "draw_cycles": draw,
                "raster_cycles": raster,
                "old_f06f_raster_cycles": old,
                "delta_pct": round(pct, 2),
                "speedup_x": round(old / raster, 3),
            })
            print("%-7s edges=%3d draw=%6d  new-raster=%6d  old-f06f=%6d  "
                  "%+6.2f%%  %.2fx" %
                  (name, MESH_EDGES[name], draw, raster, old, pct, old / raster))
        print("shadow screen holes modified: 0/64")
        doc = {
            "task": "A2-4132",
            "guest_bytes": guest_size,
            "guest_bss_end": bss_end,
            "components": {k: cycles[k] for k in
                           ("BEGIN", "HUD4", "SETHUD", "BLIT")},
            "mesh_draw_cycles": {n: cycles[n] for n in MESH_EDGES},
            "rows": rows,
            "raw_cycle_runs": {k: {"c1": v[0], "c2": v[1], "delta": v[2]}
                               for k, v in raw.items()},
            "screen_holes_modified": 0,
            "old_reference": "f06f8776 A2-4117 raster (CLEAR+HUD4+mesh edges)",
        }
        if args.json:
            args.json.write_text(json.dumps(doc, indent=1) + "\n")
        print("\nA2_4132_SHADOW PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
