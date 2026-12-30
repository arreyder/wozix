#!/usr/bin/env python3
"""A2-4229 (gh#69/#70): simulated end-to-end CPU -> WPU -> CPU -> FPGA
frame benchmarks for cube / torus32 / mesh64 (EMU + MODEL).

Measured (EMU):
  * Stock 65C02 full frames: shipped wozcube.bin under cmdsim
    (vrEmu6502), --frames F=1..5 consecutive differences -> median
    cycles/frame at --backend ascii (--ascii plain), lores, dlores
    with --engine cpu.
  * 65C02 geometry-only + Slot-1 bus cycles: firmware/wpu-runtime
    bench_geom_3way (a2emu65), reused read-only.
  * Slot-4 FPGA MMIO submit: the real compiled woz_fpga.h client
    (probe / begin_frame / draw_line with 9-bit X / end_frame, RAM-bus
    callbacks with the Config 2 register/cap values) compiled -Oz
    with mos-maux-clang and run on a2emu65; F=2 minus F=1 per frame.

MODEL (explicit assumptions, Trusted until physical/RTL sim):
  * FPGA raster @ 54 MHz from a2fpga_raster.v (ac6a147d) header:
    CLEAR = FB_STRIDE*FB_H = 36*192 = 6,912 clk; DRAW_LINE = 2 clk per
    Bresenham pixel (S_LRD+S_LWR); pixels counted from the a2emu65
    projected points at pose (33,71,19), viewport 280x192: edges
    max(|dx|,|dy|)+1 each plus one pixel per vertex draw.
  * WPU compute = fuel * 25 CPI / 150 MHz converted to 65C02 cycles
    (4106 bench model); protocol overhead 0 (lower bound).
  * Status polling waits make CPU submit and FPGA raster effectively
    sequential; SWAP_ON_VBLANK display-frame latency is excluded.
  * lores/dlores WPU rows reuse the 80x24 geometry cost (no separate
    viewport bench exists); FPGA rows use the 280x192 geometry cost.
Usage: bench-a2-A2-4229-wozgl-fpga.py [--out DIR]
"""
import argparse
import os
import json
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RT = ROOT / "firmware/wpu-runtime"
MESHES = [("cube", 0, 8, 12), ("torus32", 2, 32, 64), ("mesh64", 3, 64, 128)]
A2_HZ = 1_023_000
FPGA_HZ = 54_000_000
FPGA_CLEAR_CLK = 36 * 192
WPU_HZ, VM_CPI = 150_000_000, 25

HARNESS = r"""
#include <stdint.h>
#include "woz_fpga.h"
#include "wpu_geom_ref.h"
static uint8_t ram[16];
static uint8_t capsel;
static uint8_t rd(uint16_t a, void *c)
{
    uint8_t o;
    (void)c;
    o = (uint8_t)(a - 0xC0C0u);
    if (o == WZFPGA_REG_STATUS) return 0u;
    if (o == WZFPGA_REG_ID) return 0x52u;
    if (o == WZFPGA_REG_CAP_ABI) return 2u;
    if (o == WZFPGA_REG_TARGET) return 1u;
    if (o == WZFPGA_REG_RING_AW) return 10u;
    if (o == WZFPGA_REG_FB_FORMAT) return 1u;
    if (o == WZFPGA_REG_CAP_DATA) {
        static const uint8_t caps[18] = {2,1,24,1,192,0,1,1,10,1,0,
                                         'W','P',0x0F,36,0,1,0};
        return caps[capsel];
    }
    return ram[o];
}
static void wr(uint16_t a, uint8_t v, void *c)
{
    uint8_t o;
    (void)c;
    o = (uint8_t)(a - 0xC0C0u);
    if (o == WZFPGA_REG_CAP_SEL) capsel = v;
    else if (o < 0x0Fu) ram[o] = v;
}
static woz_fpga_bus_t bus = { rd, wr, 0 };
static woz_fpga_t dev;
volatile uint8_t g_out[256];
int main(void)
{
    const volatile uint8_t *par = (const volatile uint8_t *)0x4000u;
    uint8_t mode = par[0], mesh = par[1], frames = par[2], f, k;
    const wpu_geom_mesh_t *m = &wpu_geom_meshes[mesh];
    if (mode == 1) {
        for (f = 0; f < frames; f++) {
            woz_fpga_caps_t caps;
            (void)woz_fpga_probe(&bus, &caps);
        }
    } else {
        wpu_geom_ref_project(m->v, m->nv, 33u, 71u, 19u, 280, 192, 1, 1,
                             (uint8_t *)g_out);
        memset(&dev, 0, sizeof dev);
        dev.bus = &bus;
        dev.color = 0xFFu;
        (void)woz_fpga_probe(&bus, &dev.caps);
        dev.attached = 1;
        for (f = 0; f < frames; f++) {
            (void)woz_fpga_begin_frame(&dev);
            for (k = 0; k < m->ne; k++) {
                const uint8_t *a = g_out + 4u * m->e[k][0];
                const uint8_t *b = g_out + 4u * m->e[k][1];
                (void)woz_fpga_draw_line(&dev,
                    a[0] | ((a[3] & 3u) << 8), a[1],
                    b[0] | ((b[3] & 3u) << 8), b[1], 0x0Fu);
            }
            for (k = 0; k < m->nv; k++) {
                const uint8_t *a = g_out + 4u * k;
                int x = a[0] | ((a[3] & 3u) << 8);
                (void)woz_fpga_draw_line(&dev, x, a[1], x, a[1], 0x0Fu);
            }
            (void)woz_fpga_end_frame(&dev);
        }
    }
    __asm__ volatile("jmp $0780");
    return 0;
}
"""


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=900, **kw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=ROOT / "build/bench-wozfpga")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    binp = ROOT / "build/bin/maux-llvm/wozcube.bin"
    if not binp.exists():
        sys.exit("build wozcube.bin first")
    with tempfile.TemporaryDirectory(prefix="a2-4229-bench-") as td:
        td = Path(td)
        sim = td / "cmdsim"
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        r = run(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                 "-Wno-error=maybe-uninitialized", "-I", str(vr), "-o", str(sim),
                 str(ROOT / "os/maux/direct/test/cmdsim.c"),
                 str(vr / "vrEmu6502.c")])
        if r.returncode:
            sys.exit("cmdsim build failed\n" + r.stderr)

        def cmdsim(args):
            with tempfile.TemporaryDirectory(prefix="a2-4229-sim-") as gd:
                gd = Path(gd)
                o, e, i = gd / "o", gd / "e", gd / "i"
                i.write_bytes(b"")
                cmd = [str(sim), str(binp), str(i), str(o), str(e), "400000000"]
                for x in ["wozcube"] + list(args):
                    cmd += ["--arg", x]
                rr = run(cmd)
                err = e.read_text(errors="replace") + rr.stderr
                m = re.search(r"cycles=(\d+)", err)
                if rr.returncode != 0 or not m:
                    sys.exit("cmdsim failed %r rc=%d\n%s" % (args, rr.returncode, err[-1500:]))
                return int(m.group(1))

        def per_frame(mesh, extra):
            cum = [cmdsim(["--frames", str(f), "--mesh", mesh,
                           "--engine", "cpu"] + extra) for f in range(1, 6)]
            per = [cum[i] - cum[i - 1] for i in range(1, len(cum))]
            return {"cumulative": cum, "per_frame": per,
                    "median": statistics.median(per)}

        # Geometry/bus/fuel via the A2-4098 3-way bench (read-only reuse).
        r = run([sys.executable, "-I", "-B", str(RT / "test/bench_geom_3way.py")],
                cwd=str(ROOT), env=dict(os.environ, CCACHE_DISABLE="1"))
        gj = RT / "build/bench-geom/bench_geom.json"
        if r.returncode or not gj.exists():
            sys.exit("bench_geom_3way failed\n" + (r.stdout + r.stderr)[-2000:])
        geo3 = json.loads(gj.read_text())["results"]
        geo80 = {row["mesh"]: row for row in geo3["80x24"]}
        geo280 = {row["mesh"]: row for row in geo3["280x192"]}

        # FPGA submit harness on a2emu65.
        emu = shutil.which("a2emu65") or str(ROOT / "tools/a2emu65")
        clang = str(ROOT / "sdk/maux/bin/mos-maux-clang")
        src = td / "fpga_submit_bench.c"
        src.write_text(HARNESS)
        guest = td / "fpga_submit_bench.bin"
        r = run([clang, "-Oz", "-I", str(ROOT / "apps/maux"),
                 "-I", str(RT / "include"), "-o", str(guest), str(src)])
        if r.returncode:
            sys.exit("fpga harness build failed\n" + (r.stdout + r.stderr)[-2000:])
        nm = shutil.which("llvm-nm") or str(
            ROOT / "toolchains/.install/llvm-mos/bin/llvm-nm")
        syms = {}
        for ln in run([nm, str(guest) + ".elf"]).stdout.splitlines():
            f = ln.split()
            if len(f) == 3:
                syms[f[2]] = int(f[0], 16)
        g_out_addr = syms["g_out"]

        def emu_run(mode, mesh_id, frames, dump_len=0):
            par = td / "par.bin"
            par.write_bytes(bytes([mode, mesh_id, frames]))
            cmd = [emu, "--load", f"main:0x800:{guest}",
                   "--load", f"main:0x4000:{par}",
                   "--pc", "0x800", "--halt-pc", "0x780",
                   "--max-cycles", "200000000"]
            if dump_len:
                cmd += ["--dump", f"main:0x{g_out_addr:04X}:{dump_len}"]
            out = run(cmd).stdout
            m = re.search(r"HALT=HALT_PC cycles=(\d+)", out)
            if not m:
                sys.exit("a2emu65 no halt\n" + out[-1500:])
            dump = None
            if dump_len:
                d = re.search(rf"main:\${g_out_addr:04X}: ([0-9a-fA-F ]+)", out)
                dump = bytes.fromhex(d.group(1).replace(" ", ""))[:dump_len]
            return int(m.group(1)), dump

        probe1, _ = emu_run(1, 0, 1)
        probe9, _ = emu_run(1, 0, 9)
        probe_cyc = (probe9 - probe1) / 8.0

        rows = []
        for name, mid, nv, ne in MESHES:
            row = {"mesh": name, "nv": nv, "ne": ne}
            row["cpu_ascii"] = per_frame(name, ["--ascii"])
            row["cpu_lores"] = per_frame(name, ["--backend", "lores"])
            row["cpu_dlores"] = per_frame(name, ["--backend", "dlores"])
            g80, g280 = geo80[name], geo280[name]
            fuel = g80["fuel_frame_mean"]
            comp = fuel * VM_CPI / WPU_HZ * A2_HZ
            row["geom80_cycles"] = g80["cpu65_cycles_frame"]
            row["geom280_cycles"] = g280["cpu65_cycles_frame"]
            row["bus_cycles"] = g80["bus65_cycles_frame"]
            row["wpu_compute_cycles"] = round(comp, 1)
            row["fuel280"] = g280["fuel_frame_mean"]
            row["wpu_compute280_cycles"] = round(
                g280["fuel_frame_mean"] * VM_CPI / WPU_HZ * A2_HZ, 1)
            c1, dump = emu_run(0, mid, 1, dump_len=4 * nv)
            c2, _ = emu_run(0, mid, 2)
            submit = c2 - c1
            row["fpga_submit_cycles_frame"] = submit
            row["fpga_submit_cycles_per_draw"] = round(submit / (ne + nv), 1)
            pts = []
            for k in range(nv):
                sx = dump[4 * k] | ((dump[4 * k + 3] & 3) << 8)
                pts.append((sx, dump[4 * k + 1]))
            edges = {"cube": [(0,1),(1,3),(3,2),(2,0),(4,5),(5,7),(7,6),(6,4),
                              (0,4),(1,5),(2,6),(3,7)],
                     "torus32": None, "mesh64": None}[name]
            pixels = nv
            hdr = (RT / "include/wpu_geom_ref.h").read_text()
            em = re.search(r"wpu_geom_%s_e\[\d+\]\[2\] = \{([\s\S]*?)\};" % name, hdr)
            if not em:
                sys.exit("edge list not found for " + name)
            for u, v in re.findall(r"\{(\d+),(\d+)\}", em.group(1)):
                u, v = int(u), int(v)
                pixels += max(abs(pts[u][0] - pts[v][0]),
                              abs(pts[u][1] - pts[v][1])) + 1
            row["fpga_pixels_frame"] = pixels
            row["fpga_raster_clk"] = FPGA_CLEAR_CLK + 2 * pixels
            rows.append(row)

        for x in rows:
            def fps(cyc):
                return round(A2_HZ / cyc, 2) if cyc > 0 else 0.0
            x["fps_cpu_ascii"] = fps(x["cpu_ascii"]["median"])
            x["fps_cpu_lores"] = fps(x["cpu_lores"]["median"])
            x["fps_cpu_dlores"] = fps(x["cpu_dlores"]["median"])
            for mode, key in (("ascii", "cpu_ascii"), ("lores", "cpu_lores"),
                              ("dlores", "cpu_dlores")):
                wpu_frame = (x[key]["median"] - x["geom80_cycles"]
                             + x["bus_cycles"] + x["wpu_compute_cycles"])
                x["wpu_" + mode + "_frame_cycles"] = round(wpu_frame, 1)
                x["fps_wpu_" + mode] = fps(wpu_frame)
            raster_s = x["fpga_raster_clk"] / FPGA_HZ
            t_cpu = (x["geom280_cycles"]
                     + x["fpga_submit_cycles_frame"]) / A2_HZ + raster_s
            t_wpu = (x["bus_cycles"] + x["wpu_compute280_cycles"]
                     + x["fpga_submit_cycles_frame"]) / A2_HZ + raster_s
            x["fpga_cpu_frame_s"] = round(t_cpu, 6)
            x["fps_cpu_fpga"] = round(1.0 / t_cpu, 2)
            x["fpga_wpu_frame_s"] = round(t_wpu, 6)
            x["fps_wpu_fpga"] = round(1.0 / t_wpu, 2)
        doc = {"assumptions": {"a2_hz": A2_HZ, "fpga_hz": FPGA_HZ,
                               "fpga_clear_clk": FPGA_CLEAR_CLK,
                               "fpga_draw_clk_per_pixel": 2,
                               "wpu_hz": WPU_HZ, "vm_cpi": VM_CPI,
                               "probe_cycles_emu": probe_cyc},
               "binary": str(binp), "rows": rows}
        (a.out / "bench-wozfpga.json").write_text(json.dumps(doc, indent=1))
        print("probe cycles (EMU):", probe_cyc)
        for x in rows:
            print("%s submit/frame=%d per-draw=%s pixels=%d raster_clk=%d" %
                  (x["mesh"], x["fpga_submit_cycles_frame"],
                   x["fpga_submit_cycles_per_draw"], x["fpga_pixels_frame"],
                   x["fpga_raster_clk"]))
        print("| mesh | CPU ascii FPS | CPU lores FPS | CPU dlores FPS | "
              "WPU ascii FPS | WPU lores FPS | WPU dlores FPS | "
              "CPU+FPGA FPS | WPU+FPGA FPS | FPGA pixels |")
        for x in rows:
            print("| %s | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %.2f | %d |" %
                  (x["mesh"], x["fps_cpu_ascii"], x["fps_cpu_lores"],
                   x["fps_cpu_dlores"], x["fps_wpu_ascii"], x["fps_wpu_lores"],
                   x["fps_wpu_dlores"], x["fps_cpu_fpga"], x["fps_wpu_fpga"],
                   x["fpga_pixels_frame"]))
        print("json:", a.out / "bench-wozfpga.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
