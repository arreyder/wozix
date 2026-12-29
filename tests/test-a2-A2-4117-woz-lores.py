#!/usr/bin/env python3
"""A2-4117: 0-kernel-byte Mixed-Mode 16-color Lo-Res engine proof.

Runs:
  1. apps/maux/woz_lores_host_test.c plain + ASan/UBSan (-fno-sanitize-recover=all)
  2. tests/guest/test-a2-A2-4117-woz-lores.c compiled -Oz with
     sdk/maux/bin/mos-maux-clang (NOT mos-apple2-clang)
  3. a2emu65 full sequence: all 64 screen-hole bytes get sentinels, enter
     Lo-Res, clear + draw cube 12e / icosa 30e / torus32 64e / mesh64 128e
     + 4-line HUD, leave, then verify 0/64 hole bytes changed in real
     $0400-$07FF memory (guest result + independent --dump parse)
  4. exact 65C02 cycles for clear, HUD, and each mesh edge draw by running
     the guest driver with repeats=1/2 and subtracting the NOP repeat delta
  5. projected end-to-end 1.023 MHz FPS: measured Lo-Res raster + A2-4098
     65C02 geometry cycles vs RP2350 WPU geometry model cycles (A2_HZ
     1,020,484; A2-4098 assumptions noted: VM CSI=25, 150 MHz).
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
A2_HZ = 1_020_484  # Apple II NTSC CPU clock used by A2-4098
OPS = [("NOP", 0), ("CLEAR", 1), ("HUD", 2), ("CUBE", 3),
       ("ICOSA", 4), ("TORUS32", 5), ("MESH64", 6)]
MESH_EDGES = {"CUBE": 12, "ICOSA": 30, "TORUS32": 64, "MESH64": 128}

# A2-4098 measured/model geometry cycles (reports/agent-2/A2-4098.md).
# 40x40 Lo-Res uses the generic woz_project() path, so the 280x192 generic
# 65C02 column is the matching CPU cost; the 80x24 fast-path column is kept
# as a reference.  WPU-VM e2e is the A2-4098 bus + modeled VM compute column
# (Trusted/Model: VM CPI=25 @ 150 MHz), WPU native is bus-bound only.
GEOM = {
    "CUBE": {"cpu_generic": 87750, "cpu_fast80": 48495,
             "wpu_vm": 2143.2, "wpu_native_bus": 1544},
    "ICOSA": {"cpu_generic": 123455, "cpu_fast80": 68953,
              "wpu_vm": 2946.7, "wpu_native_bus": 2088},
    "TORUS32": {"cpu_generic": 326113, "cpu_fast80": 182258,
                "wpu_vm": 6970.5, "wpu_native_bus": 4808},
    "MESH64": {"cpu_generic": 649997, "cpu_fast80": 362800,
               "wpu_vm": 10596.1, "wpu_native_bus": 6348},
}

HUD_LINES = ["WOZGL LORES 40x40", "A2-4117 MIXED PAGE1",
             "EDGES 12/30/64/128", "0 KERNEL BYTES"]
HUD_ROW_OFF = [0x250, 0x2D0, 0x350, 0x3D0]
HOLE_STARTS = [0x078 + b * 0x80 for b in range(8)]


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True,
                       timeout=180, **kw)
    if r.returncode != 0:
        sys.exit("A2-4117: command failed rc=%d: %s\n%s\n%s" %
                 (r.returncode, " ".join(str(c) for c in cmd),
                  r.stdout[-2000:], r.stderr[-2000:]))
    return r.stdout


def host_suite(td):
    out = []
    for tag, flags in (
        ("plain", ["-O2"]),
        ("asan", ["-O1", "-g", "-fsanitize=address,undefined",
                  "-fno-sanitize-recover=all"]),
    ):
        exe = td / ("woz_lores_host_test_%s" % tag)
        run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror"] + flags +
            ["-I", ROOT / "apps/maux",
             ROOT / "apps/maux/woz_lores_host_test.c", "-o", exe])
        res = run([exe])
        if "WOZ_LORES_HOST PASS" not in res:
            sys.exit("A2-4117: host %s did not print PASS\n%s" % (tag, res))
        out.append(res.strip())
        print("host-%s: %s" % (tag, res.strip().splitlines()[-1]))
    return out


def build_guest(td, nm):
    guest = td / "test-a2-A2-4117-woz-lores.bin"
    run([ROOT / "sdk/maux/bin/mos-maux-clang", "-Oz", "-Wall", "-Wextra",
         "-I", ROOT / "apps/maux",
         "-I", ROOT / "firmware/wpu-runtime/include",
         "-o", guest, ROOT / "tests/guest/test-a2-A2-4117-woz-lores.c"])
    syms = {}
    for line in run([nm, str(guest) + ".elf"]).splitlines():
        fields = line.split()
        if len(fields) == 3:
            syms[fields[2]] = int(fields[0], 16)
    bss_end = syms.get("__bss_end")
    if bss_end is None:
        sys.exit("A2-4117: no __bss_end symbol in guest ELF")
    if bss_end >= 0x4000:
        sys.exit("A2-4117: guest BSS $%04X overlaps param block $4000" % bss_end)
    return guest, bss_end, guest.stat().st_size


def emu_run(emu, guest, par_file, td, op, reps, dumps=()):
    par_file.write_bytes(bytes([op, reps]))
    cmd = [emu,
           "--load", "main:0x800:%s" % guest,
           "--load", "main:0x4000:%s" % par_file,
           "--pc", "0x800", "--halt-pc", "0x780",
           "--max-cycles", "200000000"]
    for region, addr, length in dumps:
        cmd += ["--dump", "%s:0x%04X:%d" % (region, addr, length)]
    out = run(cmd)
    m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
    if not m:
        sys.exit("A2-4117: a2emu65 did not halt\n%s" % out[-2000:])
    rb = re.search(r"main:\$4040: ((?:[0-9A-F]{2} ?)+)", out)
    result = bytes.fromhex(rb.group(1)) if rb else b""
    dumped = {}
    for region, addr, length in dumps:
        rd = re.search(r"main:\$%04X: ((?:[0-9A-F]{2} ?)+)" % addr, out)
        if not rd:
            sys.exit("A2-4117: missing dump main:$%04X" % addr)
        dumped[(region, addr, length)] = bytes.fromhex(rd.group(1))
    return int(m.group(1)), result, dumped


def verify_full(emu, guest, par_file, td):
    cycles, result, dumped = emu_run(
        emu, guest, par_file, td, op=7, reps=1,
        dumps=[("main", 0x4040, 8), ("main", 0x0400, 1024)])
    if len(result) < 6:
        sys.exit("A2-4117: short result block %r" % result.hex())
    op, reps, bad, lo, hi, edges = result[:6]
    if op != 7 or reps != 1 or bad != 0 or edges != 234:
        sys.exit("A2-4117: full result op=%d reps=%d bad_holes=%d edges=%d" %
                 (op, reps, bad, edges))
    page = dumped[("main", 0x0400, 1024)]
    if len(page) != 1024:
        sys.exit("A2-4117: page dump length %d" % len(page))
    hole_bad = []
    for b in range(8):
        for j in range(8):
            off = HOLE_STARTS[b] + j
            want = 0xA5 ^ (off & 0xFF)
            if page[off] != want:
                hole_bad.append((off, page[off], want))
    if hole_bad:
        sys.exit("A2-4117: %d/64 screen-hole bytes changed: %r" %
                 (len(hole_bad), hole_bad[:8]))
    for r, text in enumerate(HUD_LINES):
        base = HUD_ROW_OFF[r]
        for x in range(40):
            want = (ord(text[x]) | 0x80) if x < len(text) else 0xA0
            if page[base + x] != want:
                sys.exit("A2-4117: HUD row %d col %d got %02X want %02X" %
                         (r, x, page[base + x], want))
    drawn = 0
    for r in range(20):
        base = ((r & 7) * 0x80) + ((r >> 3) * 0x28)
        for x in range(40):
            b = page[base + x]
            if (b & 0x0F) != 4 or (b >> 4) != 4:
                drawn += 1
    if drawn == 0:
        sys.exit("A2-4117: full sequence drew no visible Lo-Res pixels")
    print("emu-full: PASS cycles=%d bad_holes=0/64 edges=234 drawn_bytes=%d" %
          (cycles, drawn))
    return cycles


def measure_cycles(emu, guest, par_file, td):
    raw = {}
    for name, op in OPS:
        c1, r1, _ = emu_run(emu, guest, par_file, td, op, 1,
                            dumps=[("main", 0x4040, 8)])
        c2, r2, _ = emu_run(emu, guest, par_file, td, op, 2,
                            dumps=[("main", 0x4040, 8)])
        if len(r1) < 6 or len(r2) < 6:
            sys.exit("A2-4117: short result block for %s" % name)
        if r1[0] != op or r2[0] != op or r1[1] != 1 or r2[1] != 2:
            sys.exit("A2-4117: result op/reps mismatch for %s" % name)
        if name in MESH_EDGES and r1[5] != MESH_EDGES[name]:
            sys.exit("A2-4117: %s edges=%d want %d" %
                     (name, r1[5], MESH_EDGES[name]))
        if c2 <= c1:
            sys.exit("A2-4117: non-positive repeat delta for %s" % name)
        raw[name] = (c1, c2, c2 - c1, r1, r2)
    nop_delta = raw["NOP"][2]
    cycles = {}
    for name, _op in OPS:
        cycles[name] = raw[name][2] - nop_delta
    # NOP delta is the loop/switch dispatch overhead; after subtraction it
    # must be zero by construction, and every real operation must be > 0.
    for name in ("CLEAR", "HUD", "CUBE", "ICOSA", "TORUS32", "MESH64"):
        if cycles[name] <= 0:
            sys.exit("A2-4117: bad cycle count %s=%d" % (name, cycles[name]))
    # Determinism: repeat the clear pair; exact cycles must be identical.
    c1b, _, _ = emu_run(emu, guest, par_file, td, 1, 1,
                        dumps=[("main", 0x4040, 8)])
    c2b, _, _ = emu_run(emu, guest, par_file, td, 1, 2,
                        dumps=[("main", 0x4040, 8)])
    if (c2b - c1b) != raw["CLEAR"][2]:
        sys.exit("A2-4117: nondeterministic clear cycles")
    for name, _op in OPS:
        if name != "NOP":
            print("cycles: %-7s %d" % (name, cycles[name]))
    return cycles, raw


def project_fps(cycles):
    rows = []
    for name in ("CUBE", "ICOSA", "TORUS32", "MESH64"):
        raster = cycles["CLEAR"] + cycles[name] + cycles["HUD"]
        g = GEOM[name]
        cpu_generic = raster + g["cpu_generic"]
        cpu_fast80 = raster + g["cpu_fast80"]
        wpu_vm = raster + g["wpu_vm"]
        wpu_native = raster + g["wpu_native_bus"]
        rows.append({
            "mesh": name,
            "edges": MESH_EDGES[name],
            "raster_cycles": raster,
            "cpu_generic_total_cycles": cpu_generic,
            "cpu_generic_fps": A2_HZ / cpu_generic,
            "cpu_fast80_total_cycles": cpu_fast80,
            "cpu_fast80_fps": A2_HZ / cpu_fast80,
            "wpu_vm_total_cycles": round(wpu_vm, 1),
            "wpu_vm_fps": A2_HZ / wpu_vm,
            "wpu_native_bus_total_cycles": raster + g["wpu_native_bus"],
            "wpu_native_bus_fps": A2_HZ / (raster + g["wpu_native_bus"]),
        })
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=pathlib.Path)
    args = ap.parse_args()
    emu = shutil.which("a2emu65")
    if not emu:
        sys.exit("A2-4117: a2emu65 not on PATH")
    nm = ROOT / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"
    if not nm.is_file():
        nm = shutil.which("llvm-nm")
    if not nm:
        sys.exit("A2-4117: llvm-nm not found")
    with tempfile.TemporaryDirectory(prefix="a2-4117-") as tdname:
        td = pathlib.Path(tdname)
        host_outs = host_suite(td)
        guest, bss_end, guest_size = build_guest(td, nm)
        print("guest: %d B, __bss_end=$%04X (< $4000)" % (guest_size, bss_end))
        par = td / "par.bin"
        full_cycles = verify_full(emu, guest, par, td)
        cycles, raw = measure_cycles(emu, guest, par, td)
        rows = project_fps(cycles)
        print("\n## A2-4117 Lo-Res 65C02 cycle counts (EMU a2emu65, %d Hz)" % A2_HZ)
        print("clear=%d hud4=%d" % (cycles["CLEAR"], cycles["HUD"]))
        for r in rows:
            print("%-7s edges=%3d raster=%6d  CPU-generic=%7d (%5.2f fps)  "
                  "CPU-80x24=%7d (%5.2f fps)  WPU-VM=%8.1f (%5.2f fps)  "
                  "WPU-native-bus=%7d (%5.2f fps)" %
                  (r["mesh"], r["edges"], r["raster_cycles"],
                   r["cpu_generic_total_cycles"], r["cpu_generic_fps"],
                   r["cpu_fast80_total_cycles"], r["cpu_fast80_fps"],
                   r["wpu_vm_total_cycles"], r["wpu_vm_fps"],
                   r["wpu_native_bus_total_cycles"], r["wpu_native_bus_fps"]))
        doc = {
            "task": "A2-4117",
            "a2_hz": A2_HZ,
            "guest_bytes": guest_size,
            "guest_bss_end": bss_end,
            "host": host_outs,
            "full_sequence_cycles": full_cycles,
            "screen_holes_modified": 0,
            "cycles": cycles,
            "raw_cycle_runs": {k: {"c1": v[0], "c2": v[1], "delta": v[2]}
                               for k, v in raw.items()},
            "fps_projection": rows,
            "geometry_source": "A2-4098 (reports/agent-2/A2-4098.md)",
            "wpu_model_assumptions": {"vm_cpi": 25, "wpu_hz": 150000000},
        }
        if args.json:
            args.json.write_text(json.dumps(doc, indent=1) + "\n")
        print("\nA2_4117_LORES PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
