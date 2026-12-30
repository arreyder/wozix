#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4229 (gh#69/#70): Slot-4 FPGA raster backend host oracle.

- wozcube_fpga_host_test (ASan/UBSan): mock Slot-4 Bank-2 Discovery v2
  device at the exact Config 2 contract (ac6a147d): 280x192 probe,
  synthetic 128x120 and 320x200 geometries (no hardcoded dims),
  fail-closed absent/bypass/bad-ID/bad-ABI/bad-sig/bad-flags/bad-stride
  with Bank-0 restore, WOZIX_NO_OFFLOAD zero bus accesses, backend
  CLEAR/DRAW_LINE 9-bit X/SWAP_ON_VBLANK stream parity for cube,
  torus32 and mesh64 through the real WozGL facade.
- WOZIX_OFFLOAD_TRACE=1 stderr diagnostics (slot4-2 ok, sw fallback).
- wozgl_host_test (extended A2-4229 display-caps checks) PASS.
- Host wozcube CLI: --backend fpga forced exits 3 FPGA_ABSENT (weak
  MMIO, no card); --backend auto falls back to raster=ascii.
- Shipped 65C02 wozcube.bin (LC overlay build) under cmdsim: forced
  fpga exits 3, auto falls back with WOZCUBE_STATS raster=ascii.
No MAME, no card, no hardware. Usage: test-a2-A2-4229-wozgl-fpga.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RT = ROOT / "firmware/wpu-runtime"
RT_SRC = [str(RT / "src" / f) for f in ("wpu_verify.c", "wpu_vm.c", "wpu_rt_host.c")]
SAN = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
INC = ["-I", str(ROOT / "apps/maux"), "-I", str(ROOT / "sdk/maux/include"),
       "-I", str(RT / "include")]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600, **kw)


def cc(out, srcs, extra=()):
    r = run(["gcc", "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1", *SAN,
             *INC, *extra, *srcs, "-lm", "-o", str(out)])
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit("FAIL compile %s" % out.name)


def main():
    fails = []
    with tempfile.TemporaryDirectory(prefix="wozfpga-") as td:
        td = Path(td)
        t = td / "wozcube_fpga_host_test"
        cc(t, [str(ROOT / "apps/maux/wozcube_fpga_host_test.c")],
           ["-Wno-unused-function"])
        r = run([str(t)])
        print(r.stdout.strip()[-300:])
        if r.returncode != 0 or "WOZCUBE_FPGA_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("wozcube_fpga_host_test")
        r = run([str(t)], env=dict(os.environ, WOZIX_OFFLOAD_TRACE="1"))
        if "woz_fpga: backend=slot4-2 reason=FPGA_OK" not in r.stderr or \
                "backend=sw reason=FPGA_ABSENT" not in r.stderr:
            fails.append("trace diagnostics")
        # Extended wozgl suite (display caps round-trip inside).
        w = td / "wozgl_host_test"
        cc(w, [str(ROOT / "apps/maux/wozgl_host_test.c"), *RT_SRC],
           ["-DWOZCUBE_HOST_WPU=1", "-Wno-unused-function"])
        r = run([str(w)])
        print(r.stdout.strip()[-300:])
        if r.returncode != 0 or "WOZGL_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("wozgl_host_test")
        # Host CLI: forced fpga fail-closed, auto falls back.
        p0 = td / "wozcube0"
        cc(p0, [str(ROOT / "apps/maux/wozcube.c")])
        r = run([str(p0), "--frames", "1", "--backend", "fpga"])
        if r.returncode != 3 or "FPGA_ABSENT" not in r.stderr or \
                "WOZCUBE_DONE" in r.stdout:
            fails.append("host forced fpga rc=%d" % r.returncode)
        r = run([str(p0), "--frames", "2", "--backend", "auto",
                 "--mesh", "cube", "--engine", "cpu"])
        if r.returncode != 0 or "WOZCUBE_DONE frames=2" not in r.stdout or \
                "raster=ascii" not in r.stdout:
            fails.append("host auto fallback rc=%d" % r.returncode)
        r = run([str(p0), "--backend", "bogus", "--frames", "1"])
        if r.returncode != 2 or "fpga, auto" not in (r.stdout + r.stderr):
            fails.append("unknown backend msg rc=%d" % r.returncode)
        print("wozfpga host CLI checked")
        # Shipped 65C02 binary under cmdsim (LC overlay build).
        binp = Path(os.environ.get(
            "WOZCUBE_BIN", str(ROOT / "build/bin/maux-llvm/wozcube.bin")))
        if not binp.exists():
            jobs = os.environ.get("A2_MAKE_JOBS", "4")
            env = dict(os.environ, A2_MAKE_JOBS=jobs)
            br = subprocess.run(["make", f"-j{jobs}", str(binp)], cwd=str(ROOT),
                                env=env, capture_output=True, text=True,
                                timeout=1200)
            if br.returncode != 0:
                print(br.stdout[-2000:], br.stderr[-2000:])
        if not binp.exists():
            fails.append("shipped wozcube.bin missing (guest stage must not skip)")
        else:
            vr = ROOT / "tools/vendor/vrEmu6502/src"
            sim = td / "cmdsim"
            cr = run(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                      "-Wno-error=maybe-uninitialized", "-I", str(vr),
                      "-o", str(sim), str(ROOT / "os/maux/direct/test/cmdsim.c"),
                      str(vr / "vrEmu6502.c")])
            if cr.returncode != 0:
                print(cr.stderr[-3000:])
                fails.append("cmdsim build")
            else:
                def guest(args):
                    with tempfile.TemporaryDirectory(prefix="wozfpga-guest-") as gd:
                        g = Path(gd)
                        (g / "i").write_bytes(b"")
                        cmd = [str(sim), str(binp), str(g / "i"), str(g / "o"),
                               str(g / "e"), "400000000"]
                        for x in ["wozcube"] + list(args):
                            cmd += ["--arg", x]
                        rr = subprocess.run(cmd, capture_output=True, text=True,
                                            timeout=300)
                        clean = lambda p: bytes(
                            c if c == 0x1B else c & 0x7F
                            for c in p.read_bytes()).decode("latin-1") \
                            if p.exists() else ""
                        return rr.returncode, clean(g / "o"), clean(g / "e")
                rc, gout, gerr = guest(["--frames", "1", "--backend", "fpga"])
                if rc != 3 or "FPGA_ABSENT" not in gerr or "WOZCUBE_DONE" in gout:
                    fails.append("guest forced fpga rc=%d err=%r" % (rc, gerr[:120]))
                rc, gout, gerr = guest(["--frames", "2", "--backend", "auto",
                                        "--mesh", "cube", "--engine", "cpu"])
                if rc != 0 or "WOZCUBE_DONE frames=2" not in gout or \
                        "raster=ascii" not in gout:
                    fails.append("guest auto fallback rc=%d" % rc)
                rc, gout, gerr = guest(["--frames", "2", "--ascii",
                                        "--mesh", "torus32", "--engine", "cpu"])
                if rc != 0 or "WOZCUBE_DONE frames=2" not in gout:
                    fails.append("guest ascii torus32 rc=%d" % rc)
                print("wozfpga shipped-binary cmdsim guest stage checked")
    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4229 wozgl-fpga host suite PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
