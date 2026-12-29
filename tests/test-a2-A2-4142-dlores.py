#!/usr/bin/env python3
"""A2-4142: 65C02 guest proof + cycle counts for Double Lo-Res (80x40 + HUD).

Builds tests/guest/test-a2-A2-4142-dlores.c with sdk/maux/bin/mos-maux-clang
-Oz (NOT mos-apple2-clang) and runs it in a2emu65:
  * BANKS op renders cube into the 1600-B union shadow, writes Aux physical
    RAM via a pure-register RAMWRT=1 ($C005) copy of the 1024-B screen image
    (this a2emu65 models RAMWRT but NOT 80STORE/TXTPAGE1/TXTPAGE2) and Main
    through the real woz_lores_blit(); dumps both banks and verifies:
      - rows 0..19 in Main/Aux match the rendered Main/Aux shadows,
      - rows 20..23 untouched in both banks,
      - 0/64 screen holes preserved in BOTH banks.
    The real 80STORE/TXTPAGE enter/blit/HUD switch sequences are covered by
    woz_dlores_host_test bus/sequence assertions and the timed ops below
    execute the real functions.
  * Measures exact 65C02 cycles with repeats=1/2 (NOP delta subtracted) for
    begin, HUD4/set_hud, end (Aux+Main blit), and mesh drawing for
    cube/icosa/torus32/mesh64, and checks 0/64 Main screen holes on every op.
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
       ("CUBE", 4), ("ICOSA", 5), ("TORUS32", 6), ("MESH64", 7)]
MESH_EDGES = {"CUBE": 12, "ICOSA": 30, "TORUS32": 64, "MESH64": 128}
ROW_OFF = [0x000,0x080,0x100,0x180,0x200,0x280,0x300,0x380,
           0x028,0x0A8,0x128,0x1A8,0x228,0x2A8,0x328,0x3A8,
           0x050,0x0D0,0x150,0x1D0,0x250,0x2D0,0x350,0x3D0]
HOLE_OFFS = [0x78 + b * 0x80 + j for b in range(8) for j in range(8)]


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=240, **kw)
    if r.returncode != 0:
        sys.exit("A2-4142: command failed rc=%d: %s\n%s\n%s" %
                 (r.returncode, " ".join(str(c) for c in cmd),
                  r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def build_guest(td, nm):
    guest = td / "test-a2-A2-4142-dlores.bin"
    run([ROOT / "sdk/maux/bin/mos-maux-clang", "-Oz", "-Wall", "-Wextra",
         "-I", ROOT / "apps/maux",
         "-I", ROOT / "firmware/wpu-runtime/include",
         "-o", guest,
         ROOT / "tests/guest/test-a2-A2-4142-dlores.c"])
    syms = {}
    for line in run([nm, str(guest) + ".elf"]).splitlines():
        fields = line.split()
        if len(fields) == 3:
            syms[fields[2]] = int(fields[0], 16)
    bss_end = syms.get("__bss_end")
    if bss_end is None:
        sys.exit("A2-4142: no __bss_end symbol in guest ELF")
    if bss_end >= 0x4000:
        sys.exit("A2-4142: guest BSS $%04X overlaps param block $4000" % bss_end)
    for need in ("woz_dlores_blit_aux", "woz_dlores_hud_row",
                 "woz_lores_blit"):
        if need not in syms:
            sys.exit("A2-4142: guest ELF missing %s symbol" % need)
    return guest, bss_end, guest.stat().st_size


def parse_dumps(out):
    d = {}
    for line in out.splitlines():
        m = re.match(r"^(\w+):\$([0-9A-Fa-f]+):\s*((?:[0-9A-Fa-f]{2}\s*)+)$", line)
        if not m:
            continue
        d[(m.group(1).lower(), int(m.group(2), 16))] = bytes.fromhex(
            "".join(m.group(3).split()))
    return d


def emu_run(emu, guest, par_file, op, reps, dumps=()):
    par_file.write_bytes(bytes([op, reps]))
    cmd = [emu,
           "--load", "main:0x800:%s" % guest,
           "--load", "main:0x4000:%s" % par_file,
           "--pc", "0x800", "--halt-pc", "0x780",
           "--max-cycles", "200000000",
           "--dump", "main:0x4040:6"]
    for spec in dumps:
        cmd += ["--dump", spec]
    out = run(cmd)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
    if not m:
        sys.exit("A2-4142: a2emu65 did not halt\n%s" % out[-2000:])
    rb = re.search(r"main:\$4040: ((?:[0-9A-F]{2} ?)+)", out)
    result = bytes.fromhex(" ".join(rb.group(1).split())) if rb else b""
    return int(m.group(1)), result, parse_dumps(out)


def verify_banks(emu, guest, par_file):
    cyc, res, d = emu_run(
        emu, guest, par_file, 8, 1,
        ("main:0x400:0x400", "aux0:0x400:0x400",
         "main:0x5000:800", "main:0x5400:800"))
    if len(res) < 6 or res[0] != 8 or res[1] != 1 or res[2] != 0 or res[5] != 12:
        sys.exit("A2-4142: BANKS result mismatch %r" % res)
    main_pg = d.get(("main", 0x400))
    aux_pg = d.get(("aux0", 0x400))
    sa = d.get(("main", 0x5000))
    sm = d.get(("main", 0x5400))
    if not main_pg or not aux_pg or len(main_pg) != 1024 or \
            len(aux_pg) != 1024 or len(sa or b"") != 800 or len(sm or b"") != 800:
        sys.exit("A2-4142: BANKS dump sizes wrong")
    for bank, pg, sh in (("Main", main_pg, sm), ("Aux", aux_pg, sa)):
        for r in range(20):
            off = ROW_OFF[r]
            got = pg[off:off + 40]
            want = sh[r * 40:(r + 1) * 40]
            if got != want:
                sys.exit("A2-4142: BANKS %s row %d != shadow" % (bank, r))
        if len(set(sh)) < 2:
            sys.exit("A2-4142: BANKS %s shadow empty" % bank)
        if any(sh[i] == 0 for i in range(len(sh))):
            pass  # black pixels are legal; distinct colors checked below
        fill = 0xAA if bank == "Main" else 0x55
        for r in range(20, 24):
            off = ROW_OFF[r]
            if pg[off:off + 40] != bytes([fill]) * 40:
                sys.exit("A2-4142: BANKS %s touched HUD row %d" % (bank, r))
        for off in HOLE_OFFS:
            if pg[off] != 0x5A:
                sys.exit("A2-4142: BANKS %s modified screen hole $%03X" %
                         (bank, off))
    # Shadow banks must differ (Aux carries rotated nibbles/even cols).
    if sa == sm:
        sys.exit("A2-4142: BANKS Aux and Main shadows are identical")
    print("BANKS: Main+Aux rows 0..19 == shadows, rows 20..23 untouched, "
          "0/64 holes in both banks (cycles=%d)" % cyc)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=pathlib.Path)
    args = ap.parse_args()
    emu = shutil.which("a2emu65")
    if not emu:
        sys.exit("A2-4142: a2emu65 not on PATH")
    nm = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
    if not nm.is_file():
        nm = shutil.which("llvm-nm")
    if not nm:
        sys.exit("A2-4142: llvm-nm not found")
    with tempfile.TemporaryDirectory(prefix="a2-4142-") as tdname:
        td = pathlib.Path(tdname)
        guest, bss_end, guest_size = build_guest(td, nm)
        print("guest: %d B, __bss_end=$%04X (< $4000)" %
              (guest_size, bss_end))
        par = td / "par.bin"
        verify_banks(emu, guest, par)
        raw = {}
        for name, op in OPS:
            c1, r1, _ = emu_run(emu, guest, par, op, 1)
            c2, r2, _ = emu_run(emu, guest, par, op, 2)
            if len(r1) < 6 or len(r2) < 6:
                sys.exit("A2-4142: short result block for %s" % name)
            if r1[0] != op or r2[0] != op or r1[1] != 1 or r2[1] != 2:
                sys.exit("A2-4142: result op/reps mismatch for %s" % name)
            if r1[2] != 0 or r2[2] != 0:
                sys.exit("A2-4142: %s modified Main screen holes (%d/%d)" %
                         (name, r1[2], r2[2]))
            if name in MESH_EDGES and r1[5] != MESH_EDGES[name]:
                sys.exit("A2-4142: %s edges=%d want %d" %
                         (name, r1[5], MESH_EDGES[name]))
            if c2 <= c1:
                sys.exit("A2-4142: non-positive repeat delta for %s" % name)
            raw[name] = (c1, c2, c2 - c1, r1, r2)
        nop_delta = raw["NOP"][2]
        cycles = {name: raw[name][2] - nop_delta for name, _ in OPS}
        for name in ("BEGIN", "HUD4", "BLIT", "CUBE", "ICOSA", "TORUS32", "MESH64"):
            if cycles[name] <= 0:
                sys.exit("A2-4142: bad cycle count %s=%d" % (name, cycles[name]))
        c1b, _, _ = emu_run(emu, guest, par, 3, 1)
        c2b, _, _ = emu_run(emu, guest, par, 3, 2)
        if (c2b - c1b) != raw["BLIT"][2]:
            sys.exit("A2-4142: nondeterministic blit cycles")
        print("components: begin=%d hud4=%d blit=%d" %
              (cycles["BEGIN"], cycles["HUD4"], cycles["BLIT"]))
        rows = []
        for name in ("CUBE", "ICOSA", "TORUS32", "MESH64"):
            draw = cycles[name]
            raster = cycles["BEGIN"] + cycles["HUD4"] + cycles["BLIT"] + draw
            rows.append({"mesh": name, "edges": MESH_EDGES[name],
                         "draw_cycles": draw, "raster_cycles": raster})
            print("%-7s edges=%3d draw=%6d raster=%6d" %
                  (name, MESH_EDGES[name], draw, raster))
        print("screen holes modified: 0/64 Main (all ops) and 0/64 Main+Aux (BANKS)")
        doc = {
            "task": "A2-4142", "guest_bytes": guest_size,
            "guest_bss_end": bss_end,
            "components": {k: cycles[k] for k in ("BEGIN", "HUD4", "BLIT")},
            "rows": rows,
            "raw_cycle_runs": {k: {"c1": v[0], "c2": v[1], "delta": v[2]}
                               for k, v in raw.items()},
            "emulator": "a2emu65 (no 80STORE/TXTPAGE emulation; BANKS uses "
                        "RAMWRT=1 copy for Aux, real woz_lores_blit for Main; "
                        "HOST bus tests cover 80STORE/TXTPAGE sequences)",
            "screen_holes_modified": 0,
        }
        if args.json:
            args.json.write_text(json.dumps(doc, indent=1) + "\n")
        print("\nA2_4142_DLORES PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
