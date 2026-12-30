#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4106 (gh#70/#98/#101): WozGL facade + live CPU/WPU wozcube host suite.

- wozgl_host_test (ASan/UBSan, real firmware/wpu-runtime wpu_rt_host running
  the exact 0xA2C3 module): independent double-precision oracle, fixed poses,
  lifecycle/stale handles, seeded property parity CPU == WPU == oracle.
- deliberate wrong-order negative control must be DETECTED.
- drift guard: apps/maux/wozgl_geom_img.h == freshly built verified module.
- wozcube host builds (no WPU / WOZCUBE_HOST_WPU=1): --engine/--mesh parsing,
  forced wpu fails cleanly (exit 3 + reason, never CPU), auto falls back with
  reason, CPU vs WPU frames identical for all 4 meshes.
- shipped-binary guest stage (A2-4122 EVID-01): builds cmdsim (vrEmu6502,
  os/maux/direct/test/cmdsim.c, same harness as bench-a2-A2-4106-wozcube.py)
  and runs the real 65C02 build/bin/maux-llvm/wozcube.bin --frames/--mesh/
  --engine cases (exit 2 bad args, exit 3 forced wpu with no card, auto
  fallback reason, ANSI-diff present) checked against host reference frames.
  FAILS (never skips) if wozcube.bin is missing and cannot be built.
- A2-4127 Lo-Res backend: wozcube_lores_host_test (CPU == WPU pixels,
  0/64 screen holes, 4 HUD rows), host CLI --backend lores stats, and
  shipped-binary cmdsim lores local-console run + non-console fail-closed
  exit 3 (temp-only cmdsim SYS_FDSTAT fd1=0x85 variant; os/ unchanged).
No MAME, no card. Usage: test-a2-A2-4106-wozgl.py [WOZCUBE_BIN=path]
"""
import os
import re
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
MESHES = ["cube", "icosa", "torus32", "mesh64"]


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=300, **kw)


def cc(out, srcs, extra=()):
    r = run(["gcc", "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1", *SAN,
             *INC, *extra, *srcs, "-lm", "-o", str(out)])
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit("FAIL compile %s" % out.name)


def frames(prog, *args):
    r = run([str(prog), *args])
    body = [l for l in r.stdout.splitlines() if not l.startswith("WOZCUBE")]
    return r, body


def main():
    fails = []
    with tempfile.TemporaryDirectory(prefix="wozgl-") as td:
        td = Path(td)
        t = td / "wozgl_host_test"
        cc(t, [str(ROOT / "apps/maux/wozgl_host_test.c"), *RT_SRC],
           ["-DWOZCUBE_HOST_WPU=1", "-Wno-unused-function"])
        r = run([str(t)])
        print(r.stdout.strip()[-300:])
        if r.returncode != 0 or "WOZGL_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("wozgl_host_test")
        r = run([str(t), "--negative"])
        if r.returncode != 0 or "WOZGL_NEG DETECTED" not in r.stdout:
            fails.append("negative control not detected")
        # Drift guard for the embedded guest module image.
        g = td / "genimg"
        r = run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(RT / "include"),
                 str(ROOT / "scripts/gen-wozgl-geom-img.c"), *RT_SRC[:2], "-o", str(g)])
        if r.returncode != 0:
            fails.append("genimg compile")
        else:
            fresh = run([str(g)]).stdout
            if fresh != (ROOT / "apps/maux/wozgl_geom_img.h").read_text():
                fails.append("wozgl_geom_img.h drift (rerun scripts/gen-wozgl-geom-img.c)")
        # wozcube program: no WPU, and host WPU model.
        p0, p1 = td / "wozcube0", td / "wozcube1"
        cc(p0, [str(ROOT / "apps/maux/wozcube.c")])
        cc(p1, [str(ROOT / "apps/maux/wozcube.c"), *RT_SRC], ["-DWOZCUBE_HOST_WPU=1"])
        # A2-4127: full wozcube -> wozgl -> wozcube_lores -> woz_lores host suite.
        wl = td / "wozcube_lores_host_test"
        cc(wl, [str(ROOT / "apps/maux/wozcube_lores_host_test.c"), *RT_SRC],
           ["-DWOZCUBE_HOST_WPU=1"])
        rl = run([str(wl)])
        print(rl.stdout.strip()[-300:])
        if rl.returncode != 0 or "WOZCUBE_LORES_HOST PASS" not in rl.stdout:
            print(rl.stderr[-3000:])
            fails.append("wozcube_lores_host_test")
        r = run([str(p0), "--frames", "1", "--engine", "wpu"])
        if r.returncode != 3 or "WPU_ABSENT" not in r.stderr or "WOZCUBE_DONE" in r.stdout:
            fails.append("forced wpu without WPU must exit 3 with reason (rc=%d)" % r.returncode)
        r = run([str(p0), "--frames", "2", "--ascii", "--engine", "auto", "--mesh", "torus32"])
        if r.returncode != 0 or "geom=cpu" not in r.stdout or "wpu=WPU_ABSENT" not in r.stdout \
                or "ENG:CPU(WPU_ABSENT)" not in r.stdout:
            fails.append("auto fallback reason")
        for args, want in [(["--engine"], 2), (["--engine", "gpu"], 2), (["--mesh"], 2),
                           (["--mesh", "teapot"], 2), (["--engine", "cpu", "--frames", "1"], 0)]:
            rr = run([str(p0), *args])
            if rr.returncode != want:
                fails.append("exit %r want %d got %d" % (args, want, rr.returncode))
        for m in MESHES:
            rc, bc = frames(p1, "--frames", "24", "--ascii", "--mesh", m, "--engine", "cpu")
            rw, bw = frames(p1, "--frames", "24", "--ascii", "--mesh", m, "--engine", "wpu")
            if rc.returncode or rw.returncode or "geom=wpu-vm" not in rw.stdout:
                fails.append("%s host wpu run" % m)
            # HUD row differs only by ENG:CPU/ENG:WPU.
            norm = lambda b: [re.sub(r"ENG:\w+", "ENG:X", re.sub(r"fps=\d+\.\d", "fps=X", l))
                              for l in b]
            if norm(bc) != norm(bw):
                fails.append("%s CPU vs WPU frames differ" % m)
            n = {"cube": 8, "icosa": 12, "torus32": 32, "mesh64": 64}[m]
            if "bytes_in=%d bytes_out=%d" % (24 * 12, 24 * 4 * n) not in rw.stdout:
                fails.append("%s byte accounting" % m)
        print("wozcube engines/meshes checked")
        # A2-4127: host CLI --backend lores (CPU/WPU) determinism/stats, no ASCII output.
        nvs = {"cube": 8, "icosa": 12, "torus32": 32, "mesh64": 64}
        for m in MESHES:
            rr = run([str(p0), "--frames", "2", "--backend", "lores",
                      "--mesh", m, "--engine", "cpu"])
            want_cpu = ("WOZCUBE_STATS mesh=%s geom=cpu raster=lores "
                        "present=direct-page1 wpu=WPU_ABSENT bytes_in=0 bytes_out=0" % m)
            if rr.returncode != 0 or "WOZCUBE_DONE frames=2" not in rr.stdout \
                    or want_cpu not in rr.stdout or "WOZCUBE frame=" in rr.stdout \
                    or "@" in rr.stdout or "\x1b[" in rr.stdout:
                fails.append("host lores CPU %s frames/stats" % m)
            rw = run([str(p1), "--frames", "2", "--backend", "lores",
                      "--mesh", m, "--engine", "wpu"])
            want_wpu = ("WOZCUBE_STATS mesh=%s geom=wpu-vm raster=lores "
                        "present=direct-page1 wpu=OK bytes_in=24 bytes_out=%d"
                        % (m, 2 * 4 * nvs[m]))
            if rw.returncode != 0 or "WOZCUBE_DONE frames=2" not in rw.stdout \
                    or want_wpu not in rw.stdout or "WOZCUBE frame=" in rw.stdout:
                fails.append("host lores WPU %s frames/stats" % m)
        rr = run([str(p0), "--frames", "1", "--backend", "lores",
                  "--mesh", "torus32", "--engine", "auto"])
        if rr.returncode != 0 or "geom=cpu raster=lores present=direct-page1 " \
                "wpu=WPU_ABSENT" not in rr.stdout:
            fails.append("host lores auto fallback stats")
        print("wozcube lores host CLI checked")
        # --- Shipped 65C02 binary under cmdsim (A2-4122 EVID-01) ---
        # Host builds cannot see __mos__ linkage / 16-bit-int geometry bugs,
        # so this stage executes the real wozcube.bin. Missing binary is a
        # FAIL, never a skip: try to build it first, then re-check.
        binp = Path(os.environ.get("WOZCUBE_BIN",
                                   str(ROOT / "build/bin/maux-llvm/wozcube.bin")))
        if not binp.exists():
            env = dict(os.environ, A2_MAKE_JOBS="4")
            br = subprocess.run(
                ["make", "-j4", str(binp)], cwd=str(ROOT), env=env,
                capture_output=True, text=True, timeout=1200)
            if br.returncode != 0:
                print(br.stdout[-2000:], br.stderr[-2000:])
        if not binp.exists():
            fails.append("shipped wozcube.bin missing at %s (guest stage must not skip)" % binp)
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
                def guest(args, use_sim=None):
                    with tempfile.TemporaryDirectory(prefix="wozgl-guest-") as gd:
                        g = Path(gd)
                        (g / "i").write_bytes(b"")
                        cmd = [str(use_sim or sim), str(binp), str(g / "i"), str(g / "o"),
                               str(g / "e"), "400000000"]
                        for x in ["wozcube"] + list(args):
                            cmd += ["--arg", x]
                        rr = subprocess.run(cmd, capture_output=True, text=True,
                                            timeout=300)
                        out = (g / "o").read_bytes() if (g / "o").exists() else b""
                        err = (g / "e").read_bytes() if (g / "e").exists() else b""
                        clean = lambda b: bytes(
                            c if c == 0x1B else c & 0x7F for c in b).decode("latin-1").replace("\r", "\n")
                        return rr.returncode, clean(out), clean(err)
                # A2-4127: temp-only cmdsim variant where SYS_FDSTAT fd 1
                # reports a PTY (0x85) instead of local console (0x80), so
                # the shipped binary's fail-closed Lo-Res guard is exercised.
                sim_bad = None
                csrc = (ROOT / "os/maux/direct/test/cmdsim.c").read_text()
                old_fd = 'ret_a = (fd == 0 && getenv("CMDSIM_STDIN_PIPE")) ? 1 : (fd < 3) ? 0x80 : 3;'
                new_fd = 'ret_a = (fd == 1) ? 0x85 : (fd == 0 && getenv("CMDSIM_STDIN_PIPE")) ? 1 : (fd < 3) ? 0x80 : 3;'
                if old_fd not in csrc:
                    fails.append("cmdsim non-console shim anchor missing")
                else:
                    badsrc = td / "cmdsim_nonconsole.c"
                    badsrc.write_text(csrc.replace(old_fd, new_fd, 1))
                    sim_bad = td / "cmdsim_nonconsole"
                    cr2 = run(["gcc", "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                               "-Wno-error=maybe-uninitialized", "-I", str(vr),
                               "-o", str(sim_bad), str(badsrc),
                               str(vr / "vrEmu6502.c")])
                    if cr2.returncode != 0:
                        print(cr2.stderr[-3000:])
                        fails.append("cmdsim non-console variant build")
                        sim_bad = None
                def norm_lines(txt):
                    body = [l.rstrip() for l in txt.splitlines()
                            if not l.startswith("WOZCUBE")]
                    return [re.sub(r"fps=\d+\.\d", "fps=X", l) for l in body]
                for m in MESHES:
                    rc, gout, gerr = guest(["--frames", "2", "--ascii",
                                            "--mesh", m, "--engine", "cpu"])
                    hr, hbody = frames(p1, "--frames", "2", "--ascii",
                                       "--mesh", m, "--engine", "cpu")
                    if rc != 0 or "WOZCUBE_DONE frames=2" not in gout \
                            or ("WOZCUBE frame=" not in gout) or norm_lines(gout) != norm_lines(hr.stdout):
                        fails.append("guest %s frames != host reference (rc=%d)" % (m, rc))
                    if "@" not in gout and "*" not in gout:
                        fails.append("guest %s has no drawn pixels" % m)
                for args in (["--engine"], ["--engine", "gpu", "--frames", "1"],
                             ["--mesh", "teapot", "--frames", "1"],
                             ["--mesh"], ["--bogus"]):
                    rc, gout, gerr = guest(args)
                    if rc != 2 or "WOZCUBE_DONE" in gout:
                        fails.append("guest bad-arg %r want exit 2 got %d" % (args, rc))
                rc, gout, gerr = guest(["--frames", "1", "--ascii", "--engine", "wpu"])
                if rc != 3 or "WPU_ABSENT" not in gerr or "WOZCUBE_DONE" in gout:
                    fails.append("guest forced wpu without card must exit 3 with reason (rc=%d)" % rc)
                rc, gout, gerr = guest(["--frames", "2", "--ascii", "--engine", "auto",
                                        "--mesh", "cube"])
                if rc != 0 or "ENG:CPU(WPU_ABSENT)" not in gout \
                        or "geom=cpu" not in gout or "wpu=WPU_ABSENT" not in gout:
                    fails.append("guest auto fallback reason")
                rc, gout, gerr = guest(["--frames", "2", "--mesh", "cube"])
                if rc != 0 or "WOZCUBE_DONE frames=2" not in gout or "\x1b[" not in gout:
                    fails.append("guest ANSI-diff present mode")
                # A2-4127: shipped 65C02 wozcube.bin Lo-Res hardware guard.
                rc, gout, gerr = guest(["--frames", "2", "--backend", "lores",
                                        "--mesh", "cube", "--engine", "cpu"])
                if rc != 0 or "WOZCUBE_DONE frames=2" not in gout \
                        or "WOZCUBE_STATS mesh=cube geom=cpu raster=lores present=direct-page1 wpu=WPU_ABSENT bytes_in=0 bytes_out=0" not in gout \
                        or "WOZCUBE frame=" in gout or "\x1b[" in gout:
                    fails.append("guest lores local-console frames/stats")
                rc, gout, gerr = guest(["--frames", "1", "--backend", "lores",
                                        "--engine", "wpu"])
                if rc != 3 or "WPU_ABSENT" not in gerr or "WOZCUBE_DONE" in gout:
                    fails.append("guest lores forced wpu cleanup exit 3")
                if sim_bad is not None:
                    rc, gout, gerr = guest(["--frames", "1", "--backend", "lores",
                                            "--engine", "cpu"], use_sim=sim_bad)
                    if rc != 3 or "local console" not in gerr or "fd 1" not in gerr \
                            or "WOZCUBE_DONE" in gout or "WOZCUBE_STATS" in gout \
                            or "\x1b[" in gout:
                        fails.append("guest lores non-console fail-closed exit 3 (rc=%d)" % rc)
                    rc, gout, gerr = guest(["--backend", "lores", "--frames", "1",
                                            "--engine", "wpu"], use_sim=sim_bad)
                    if rc != 3 or "local console" not in gerr or "WPU_ABSENT" in gerr:
                        fails.append("guest lores non-console guard before WPU exit 3")
                print("wozcube shipped-binary cmdsim guest stage checked (incl. lores guard)")
    src = (ROOT / "apps/maux/wozcube.c").read_text()
    if "fopen(" in src:
        fails.append("guest fopen forbidden")
    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4106 wozgl host suite PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
