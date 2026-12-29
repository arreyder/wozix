#!/usr/bin/env python3
"""A2-4142: 65C02 guest proof + cycle counts for Double Lo-Res (80x40 + HUD).

Builds tests/guest/test-a2-A2-4142-dlores.c with sdk/maux/bin/mos-maux-clang
-Oz (NOT mos-apple2-clang) and runs it in a2emu65 as a RamWorks bank-3 user
process ($C073=3, ALTZP=1, RAMRD=RAMWRT=1, BANK_ID $FF2E=3):
  * The guest starts in main RAM and a page-1 trampoline at $0140 enters
    aux3; Main $0180-$01DF is seeded with sentinels and must be unchanged
    after the Main-page-1 bank-0 copy stub saves/restores $0180-$01D7.
  * BANKS renders the cube into the 1600-B shadow and calls the real shipped
    wozcube_color_end() (woz_dlores_blit_aux + woz_dlores_blit_main) and
    wozcube_color_set_hud() (woz_dlores_hud_row) with no test-only copies.
  * Physical main:$0400-$07FF and aux0:$0400-$07FF are pre-seeded with
    sentinels (0xAA Main, 0x55 Aux, 0x5A holes) and dumped after BANKS:
      - rows 0..19 in Main/Aux match the rendered Main/Aux shadows exactly,
      - rows 20..23 match the 80-column HUD interleave (high-bit, 0xA0 pad),
      - 0/64 screen holes preserved in BOTH banks,
      - Main page-1 $0180-$01DF sentinels preserved (0 bytes modified).
  * Measures exact 65C02 cycles with repeats=1/2 (NOP delta subtracted) for
    begin, HUD4/set_hud, end (Aux0+Main blit), and mesh drawing for
    cube/icosa/torus32/mesh64.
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
HUD_LINES = [
    "WOZCUBE DLORES SHADOW",
    "FPS:60.0 SPEEDUP:1.00x F:1",
    "WPU:OK IN:12 OUT:32",
    "80x40 AUX+MAIN 16-COLOR",
]


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=240, **kw)
    if r.returncode != 0:
        sys.exit("A2-4142: command failed rc=%d: %s\n%s\n%s" %
                 (r.returncode, " ".join(str(c) for c in cmd),
                  r.stdout[-3000:], r.stderr[-3000:]))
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
                 "woz_dlores_aux0_copy_row", "woz_dlores_aux0_row",
                 "woz_dlores_main_copy_row", "woz_dlores_main_copy_row_asm"):
        if need not in syms:
            sys.exit("A2-4142: guest ELF missing %s symbol" % need)
    return guest, bss_end, guest.stat().st_size


def make_assets(td):
    assets = td / "assets"
    assets.mkdir()
    # main:0x0800 jmp $0140 ; page1 runs from Main until ALTZP on, then the
    # identical aux3:0x0140 tail performs the jmp $0800 into the guest.
    # (main:$0180-$01DF is the Main page-1 sentinel range checked after
    # BANKS; main:0x0400-0x07FF is the seeded display page; $0140 avoids
    # a2emu65's $0101/$0102 and $01FE/$01FF RTS sentinels.)
    (assets / "enter.bin").write_bytes(bytes.fromhex("4C 40 01"))
    page1 = bytes.fromhex(
        "A9 03"          # lda #3
        "8D 73 C0"       # sta $C073 (RamWorks bank 3)
        "8D 03 C0"       # sta $C003 (RAMRD aux)
        "8D 05 C0"       # sta $C005 (RAMWRT aux)
        "8D 09 C0"       # sta $C009 (ALTZP on -> page1 now aux3)
        "4C 00 08")      # jmp $0800 (fetched from aux3 page1)
    (assets / "page1_main.bin").write_bytes(page1)
    (assets / "page1_aux3.bin").write_bytes(page1)
    sentinel = bytes((0x6B + i * 7) & 0xFF for i in range(0x60))
    (assets / "page1_sentinel.bin").write_bytes(sentinel)
    (assets / "bank3.bin").write_bytes(b"\x03")
    seed_main = bytearray([0xAA] * 1024)
    seed_aux = bytearray([0x55] * 1024)
    for off in HOLE_OFFS:
        seed_main[off] = 0x5A
        seed_aux[off] = 0x5A
    (assets / "seed_main.bin").write_bytes(seed_main)
    (assets / "seed_aux.bin").write_bytes(seed_aux)
    return assets


def parse_dumps(out):
    d = {}
    for line in out.splitlines():
        m = re.match(r"^(\w+):\$([0-9A-Fa-f]+):\s*((?:[0-9A-Fa-f]{2}\s*)+)$", line)
        if not m:
            continue
        d[(m.group(1).lower(), int(m.group(2), 16))] = bytes.fromhex(
            "".join(m.group(3).split()))
    return d


def emu_run(emu, guest, par_file, op, reps, assets, dumps=()):
    par_file.write_bytes(bytes([op, reps]))
    cmd = [emu,
           "--load", "main:0x0800:%s" % (assets / "enter.bin"),
           "--load", "main:0x0140:%s" % (assets / "page1_main.bin"),
           "--load", "aux3:0x0140:%s" % (assets / "page1_aux3.bin"),
           "--load", "main:0x0180:%s" % (assets / "page1_sentinel.bin"),
           "--load", "aux3:0x0800:%s" % guest,
           "--load", "aux3:0x4000:%s" % par_file,
           "--load", "rom:0xFF2E:%s" % (assets / "bank3.bin"),
           "--load", "main:0x0400:%s" % (assets / "seed_main.bin"),
           "--load", "aux0:0x0400:%s" % (assets / "seed_aux.bin"),
           "--pc", "0x0800", "--halt-pc", "0x0780",
           "--max-cycles", "200000000",
           "--dump", "aux3:0x4040:6"]
    for spec in dumps:
        cmd += ["--dump", spec]
    out = run(cmd)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
    if not m:
        sys.exit("A2-4142: a2emu65 did not halt\n%s" % out[-3000:])
    rb = re.search(r"aux3:\$4040: ((?:[0-9A-F]{2} ?)+)", out)
    result = bytes.fromhex(" ".join(rb.group(1).split())) if rb else b""
    return int(m.group(1)), result, parse_dumps(out)


def expected_hud_row(line):
    text = line.encode("ascii")[:80]
    aux = bytearray(40)
    main = bytearray(40)
    for i in range(40):
        j = 2 * i
        aux[i] = (text[j] | 0x80) if j < len(text) else 0xA0
        main[i] = (text[j + 1] | 0x80) if j + 1 < len(text) else 0xA0
    return bytes(aux), bytes(main)


def verify_banks(emu, guest, par_file, assets):
    cyc, res, d = emu_run(
        emu, guest, par_file, 8, 1, assets,
        ("main:0x400:0x400", "aux0:0x400:0x400",
         "main:0x180:0x60",
         "aux3:0x5000:800", "aux3:0x5400:800"))
    if len(res) < 6 or res[0] != 8 or res[1] != 1 or res[2] != 0 or res[5] != 12:
        sys.exit("A2-4142: BANKS result mismatch %r" % res)
    main_pg = d.get(("main", 0x400))
    aux_pg = d.get(("aux0", 0x400))
    sa = d.get(("aux3", 0x5000))
    sm = d.get(("aux3", 0x5400))
    if not main_pg or not aux_pg or len(main_pg) != 1024 or \
            len(aux_pg) != 1024 or len(sa or b"") != 800 or len(sm or b"") != 800:
        sys.exit("A2-4142: BANKS dump sizes wrong")
    for bank, pg, sh in (("Main", main_pg, sm), ("Aux0", aux_pg, sa)):
        for r in range(20):
            off = ROW_OFF[r]
            got = pg[off:off + 40]
            want = sh[r * 40:(r + 1) * 40]
            if got != want:
                sys.exit("A2-4142: BANKS %s row %d != shadow" % (bank, r))
        if len(set(sh)) < 2:
            sys.exit("A2-4142: BANKS %s shadow empty" % bank)
        for r, line in enumerate(HUD_LINES):
            off = ROW_OFF[20 + r]
            exp_aux, exp_main = expected_hud_row(line)
            want = exp_aux if bank == "Aux0" else exp_main
            if pg[off:off + 40] != want:
                sys.exit("A2-4142: BANKS %s HUD row %d mismatch" % (bank, r))
        for off in HOLE_OFFS:
            if pg[off] != 0x5A:
                sys.exit("A2-4142: BANKS %s modified screen hole $%03X" %
                         (bank, off))
    if sa == sm:
        sys.exit("A2-4142: BANKS Aux and Main shadows are identical")
    p1 = d.get(("main", 0x180))
    want_p1 = bytes((0x6B + i * 7) & 0xFF for i in range(0x60))
    if p1 != want_p1:
        bad = [i for i in range(0x60) if not p1 or p1[i] != want_p1[i]]
        sys.exit("A2-4142: BANKS modified Main page-1 $0180-$01DF "
                 "(%d bytes, first $%04X)" %
                 (len(bad), 0x180 + bad[0] if bad else 0x180))
    if cyc <= 0:
        sys.exit("A2-4142: BANKS non-positive cycles")
    print("BANKS: bank3 ($C073=3) shipped blit+HUD -> Main+Aux0 rows 0..19 == "
          "shadows, HUD rows 20..23 exact, 0/64 holes in both banks, "
          "Main page-1 $0180-$01DF preserved (cycles=%d)" % cyc)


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
        assets = make_assets(td)
        par = td / "par.bin"
        verify_banks(emu, guest, par, assets)
        raw = {}
        for name, op in OPS:
            c1, r1, _ = emu_run(emu, guest, par, op, 1, assets)
            c2, r2, _ = emu_run(emu, guest, par, op, 2, assets)
            if len(r1) < 6 or len(r2) < 6:
                sys.exit("A2-4142: short result block for %s" % name)
            if r1[0] != op or r2[0] != op or r1[1] != 1 or r2[1] != 2:
                sys.exit("A2-4142: result op/reps mismatch for %s" % name)
            if r1[2] != 0 or r2[2] != 0:
                sys.exit("A2-4142: %s result fields wrong (%d/%d)" %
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
        c1b, _, _ = emu_run(emu, guest, par, 3, 1, assets)
        c2b, _, _ = emu_run(emu, guest, par, 3, 2, assets)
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
        print("screen holes modified: 0/64 Main+Aux0 (BANKS shipped path)")
        doc = {
            "task": "A2-4142", "guest_bytes": guest_size,
            "guest_bss_end": bss_end,
            "guest_process_bank": 3,
            "components": {k: cycles[k] for k in ("BEGIN", "HUD4", "BLIT")},
            "rows": rows,
            "raw_cycle_runs": {k: {"c1": v[0], "c2": v[1], "delta": v[2]}
                               for k, v in raw.items()},
            "emulator": "a2emu65 bank-3 process ($C073=3, ALTZP=1, "
                        "RAMRD=RAMWRT=1, BANK_ID=$FF2E=3); shipped Aux0 "
                        "Main-page-1 helper + RAMWRT Main; physical "
                        "main/aux0 pages verified",
            "screen_holes_modified": 0,
        }
        if args.json:
            args.json.write_text(json.dumps(doc, indent=1) + "\n")
        print("\nA2_4142_DLORES PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
