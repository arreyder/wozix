#!/usr/bin/env python3
"""A2-4106 (gh#98) wozcube 4-mesh end-to-end breakdown (EMU + MODEL).

Measured (EMU):
  * shipped build/bin/maux-llvm/wozcube.bin under cmdsim (vrEmu6502 +
    $FF00 syscall shim): cumulative cycles for --frames F, F = 1..9, per
    mesh, --engine cpu, present plain-rows (--ascii) and ansi-diff. Per-frame
    cycles are consecutive differences (startup excluded) -> median / p95.
  * 65C02 geometry-only cycles/frame: firmware/wpu-runtime/test/
    bench_geom_65c02.c (same wpu_geom_ref_project the CPU provider runs) on
    a2emu65, F=2 minus F=1.
  * Slot-1 FIFO byte loop cycles ($C096, 12 B in + N*4 out) on a2emu65.
Derived:
  * raster+present (local) = cpu frame - geometry.
MODEL (explicit assumptions, Trusted until RP2350 PHYSICAL):
  * WPU compute = fuel * 25 M33 CPI / 150 MHz, converted to 1.0205 MHz
    65C02 cycles (fuel measured on the host wpu_rt_host model).
  * wpu_rt protocol overhead (OP/LEN/CTRL writes, STATUS polling, RESULT
    read) is NOT measured: reported as a parameter, default 0 (lower bound).
WPU frame = cpu frame - geometry + bus + protocol + max(0, compute) (the
65C02 waits synchronously for the one-shot result).
Usage: bench-a2-A2-4106-wozcube.py [--out DIR] [--protocol-cycles N]
       bench-a2-A2-4106-wozcube.py --baseline-bin MAIN_WOZCUBE_BIN
           [--baseline-frames N] [--out DIR]
Bar 3 gate (A2-4122 PERF-01): with --baseline-bin, runs this head's binary
and the replaced main binary under the same cmdsim harness with the same
--frames N in --ascii (plain) and ANSI-diff modes (default cube, CPU path;
no --engine/--mesh flags, which the replaced binary does not accept),
reports per-frame cube cycles for each, and exits 1 if the head regresses
by more than +10% in either mode. Writes bar3-baseline.json under --out.
"""
import argparse
import json
import re
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RT = ROOT / "firmware/wpu-runtime"
MESHES = [("cube", 8, 12), ("icosa", 12, 30), ("torus32", 32, 64), ("mesh64", 64, 128)]
A2_HZ = 1_020_484
WPU_HZ, VM_CPI = 150_000_000, 25
FMAX = 9


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    return r


def p95(xs):
    s = sorted(xs)
    return s[min(len(s) - 1, int(round(0.95 * (len(s) - 1))))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=ROOT / "build/bench-wozcube")
    ap.add_argument("--protocol-cycles", type=int, default=0)
    ap.add_argument("--baseline-bin", type=Path, default=None,
                    help="replaced main wozcube.bin for the Bar 3 <=+10%% gate")
    ap.add_argument("--baseline-frames", type=int, default=5)
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    binp = ROOT / "build/bin/maux-llvm/wozcube.bin"
    if not binp.exists():
        sys.exit("build wozcube.bin first (make -j4 $PWD/build/bin/maux-llvm/wozcube.bin)")
    sim = a.out / "cmdsim"
    vr = ROOT / "tools/vendor/vrEmu6502/src"
    r = run(["gcc", "-std=gnu99", "-O2", "-I", str(vr), "-o", str(sim),
             str(ROOT / "os/maux/direct/test/cmdsim.c"), str(vr / "vrEmu6502.c")])
    if r.returncode:
        sys.exit("cmdsim build failed\n" + r.stderr)

    def cmdsim(args, binary=None):
        with tempfile.TemporaryDirectory(prefix="a2-4106-sim") as td:
            o, e, i = Path(td) / "o", Path(td) / "e", Path(td) / "i"
            i.write_bytes(b"")
            cmd = [str(sim), str(binary or binp), str(i), str(o), str(e), "400000000"]
            for x in ["wozcube"] + list(args):
                cmd += ["--arg", x]
            rr = run(cmd)
            err = e.read_text(errors="replace") + rr.stderr
            out = bytes(b & 0x7F for b in o.read_bytes()).decode("latin-1").replace("\r", "\n")
            m = re.search(r"cycles=(\d+)", err)
            if rr.returncode != 0 or not m:
                sys.exit("cmdsim failed %r rc=%d\n%s" % (args, rr.returncode, err[-2000:]))
            return int(m.group(1)), out

    if a.baseline_bin is not None:
        # Bar 3 (A2-4122 PERF-01): same harness, same --frames N, both modes.
        if not a.baseline_bin.exists():
            sys.exit("baseline binary missing (must not skip): %s" % a.baseline_bin)
        def per_frame(binary, flag):
            cum = []
            for f in range(1, a.baseline_frames + 1):
                cyc, out = cmdsim(["--frames", str(f), *flag], binary=binary)
                if "WOZCUBE_DONE frames=%d" % f not in out:
                    sys.exit("missing DONE %s f=%d" % (binary, f))
                cum.append(cyc)
            per = [cum[i] - cum[i - 1] for i in range(1, len(cum))]
            return {"cumulative": cum, "per_frame": per,
                    "median": statistics.median(per)}
        rows = {"head": str(binp), "baseline": str(a.baseline_bin),
                "frames": a.baseline_frames, "modes": {}}
        bad = False
        for mode, flag in (("plain-ascii", ["--ascii"]), ("ansi-diff", [])):
            h = per_frame(binp, flag)
            b = per_frame(a.baseline_bin, flag)
            reg = (h["median"] - b["median"]) / b["median"] * 100.0
            rows["modes"][mode] = {"head": h, "baseline": b,
                                   "regression_pct": round(reg, 3)}
            print("%s: head median/frame=%s baseline median/frame=%s regression=%+.3f%%"
                  % (mode, h["median"], b["median"], reg))
            if reg > 10.0:
                bad = True
        (a.out / "bar3-baseline.json").write_text(json.dumps(rows, indent=1))
        print("json:", a.out / "bar3-baseline.json")
        if bad:
            sys.exit("Bar 3 FAIL: head regresses > +10% vs replaced main binary")
        print("Bar 3 PASS: regression <= +10% in both modes")
        return 0

    # Geometry-only + bus loop on a2emu65 via the A2-4098 bench (read-only use).
    r = run([sys.executable, "-I", "-B", str(RT / "test/bench_geom_3way.py")], cwd=ROOT)
    gj = RT / "build/bench-geom/bench_geom.json"
    if r.returncode or not gj.exists():
        sys.exit("bench_geom_3way failed\n" + r.stdout[-2000:] + r.stderr[-2000:])
    geo = {row["mesh"]: row for row in json.loads(gj.read_text())["results"]["80x24"]}

    rows = []
    for name, nv, ne in MESHES:
        res = {"mesh": name, "nv": nv, "ne": ne}
        for present, flag in (("plain", ["--ascii"]), ("diff", [])):
            cum = []
            for f in range(1, FMAX + 1):
                cyc, out = cmdsim(["--frames", str(f), "--mesh", name, "--engine", "cpu", *flag])
                if "WOZCUBE_DONE frames=%d" % f not in out:
                    sys.exit("missing DONE %s %s f=%d" % (name, present, f))
                cum.append(cyc)
                if f == FMAX:
                    (a.out / ("cmdsim-%s-%s-f%d.txt" % (name, present, f))).write_text(out)
            per = [cum[i] - cum[i - 1] for i in range(1, len(cum))]
            res[present] = {"per_frame": per, "median": statistics.median(per),
                            "p95": p95(per), "startup_plus_f1": cum[0]}
        g = geo[name]
        geom = g["cpu65_cycles_frame"]
        bus = g["bus65_cycles_frame"]
        fuel = g["fuel_frame_mean"]
        comp = fuel * VM_CPI / WPU_HZ * A2_HZ
        for present in ("plain", "diff"):
            cpu = res[present]["median"]
            local = cpu - geom
            wpu = local + bus + a.protocol_cycles + comp
            res[present].update({
                "raster_present_cycles": local,
                "wpu_frame_cycles_model": round(wpu),
                "cpu_fps": round(A2_HZ / cpu, 3),
                "wpu_fps_model": round(A2_HZ / wpu, 3),
                "speedup_model": round(cpu / wpu, 2),
                "local_share_of_wpu_frame": round(local / wpu, 3),
            })
        res.update({"geom_cycles": geom, "bus_cycles": bus, "bytes_in": 12,
                    "bytes_out": 4 * nv, "inline_bytes_in": 12 + 3 * nv,
                    "fuel": fuel, "wpu_compute_cycles_model": round(comp),
                    "cold_upload_bytes": 4001,
                    "cold_upload_cycles_model": round(4001 * bus / (12 + 4 * nv))})
        rows.append(res)
    doc = {"assumptions": {"a2_hz": A2_HZ, "wpu_hz": WPU_HZ, "vm_cpi": VM_CPI,
                           "protocol_cycles": a.protocol_cycles},
           "binary": str(binp), "rows": rows}
    (a.out / "bench-wozcube.json").write_text(json.dumps(doc, indent=1))
    print("| mesh | v/e | geom cyc (EMU) | raster+present plain / diff (EMU) | CPU frame plain / diff median (p95) | "
          "bus B in+out | bus cyc (EMU) | WPU compute (MODEL) | WPU frame plain / diff (MODEL) | "
          "FPS CPU→WPU plain | FPS CPU→WPU diff | speedup plain / diff |")
    print("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|")
    for x in rows:
        P, D = x["plain"], x["diff"]
        print("| %s | %d/%d | %d | %d / %d | %d (%d) / %d (%d) | 12+%d | %d | %d | %d / %d | %.2f→%.2f | %.2f→%.2f | %.2fx / %.2fx |" % (
            x["mesh"], x["nv"], x["ne"], x["geom_cycles"], P["raster_present_cycles"],
            D["raster_present_cycles"], P["median"], P["p95"], D["median"], D["p95"],
            x["bytes_out"], x["bus_cycles"], x["wpu_compute_cycles_model"],
            P["wpu_frame_cycles_model"], D["wpu_frame_cycles_model"],
            P["cpu_fps"], P["wpu_fps_model"], D["cpu_fps"], D["wpu_fps_model"],
            P["speedup_model"], D["speedup_model"]))
    print("json:", a.out / "bench-wozcube.json")
    return 0


if __name__ == "__main__":
    sys.exit(main())
