#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4142 (gh#93/#70/#98): Double Lo-Res (80x40+HUD) host + shipped cmdsim.

- woz_dlores_host_test: plain C11 + ASan/UBSan; 16 Aux nibble rotations,
  even-x Aux / odd-x Main only, 0/64 holes BOTH banks, C01A..C01F masked
  save/restore, $C05E/$C05F AN3, 80-col HUD byte interleave, local-console
  fd-kind guard.
- wozcube_dlores_host_test: CPU==WPU 80x40 pixel parity all 4 meshes,
  HUD 4x80 columns in both banks, holes both banks, 8-bit Bresenham
  reference parity, shutdown 0xA0 clear, SIGINT/TERM/HUP flag, 0-extra-BSS
  union aliasing.
- Host CLI --backend dlores CPU/WPU stats/determinism, conflict/bad backend.
- Shipped 65C02 wozcube.bin under cmdsim: dlores local-console run, forced WPU
  cleanup, and temp-only SYS_FDSTAT fd1=0x85 non-local fail-closed exit 3.
No MAME, no card.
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
MESHES = ["cube", "icosa", "torus32", "mesh64"]
NVS = {"cube": 8, "icosa": 12, "torus32": 32, "mesh64": 64}


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=300, **kw)


def cc(out, srcs, std="gnu99", extra=(), opt="-O1", san=True):
    flags = ["gcc", "-std=" + std, "-Wall", "-Wextra", "-Werror", opt]
    if san:
        flags += SAN
    r = run([*flags, *INC, *extra, *srcs, "-lm", "-o", str(out)])
    if r.returncode != 0:
        print(r.stdout[-3000:], r.stderr[-3000:])
        sys.exit("FAIL compile %s" % out.name)


def main():
    fails = []
    with tempfile.TemporaryDirectory(prefix="a2-4142-host-") as td:
        td = Path(td)
        # 1. Hardware contract host test: plain C11 pedantic + ASan/UBSan.
        t1 = td / "woz_dlores_host_test"
        cc(t1, [str(ROOT / "apps/maux/woz_dlores_host_test.c")],
           std="c11", opt="-O2", san=False)
        r = run([str(t1)])
        print(r.stdout.strip())
        if r.returncode != 0 or "WOZ_DLORES_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("woz_dlores_host_test plain C11")
        t1s = td / "woz_dlores_host_test_san"
        cc(t1s, [str(ROOT / "apps/maux/woz_dlores_host_test.c")],
           std="c11", opt="-O1", san=True)
        r = run([str(t1s)])
        if r.returncode != 0 or "WOZ_DLORES_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("woz_dlores_host_test ASan/UBSan")

        # 2. Full wozcube dlores pipeline host test with WPU model.
        t2 = td / "wozcube_dlores_host_test"
        cc(t2, [str(ROOT / "apps/maux/wozcube_dlores_host_test.c"), *RT_SRC],
           extra=["-DWOZCUBE_HOST_WPU=1"])
        r = run([str(t2)])
        print(r.stdout.strip())
        if r.returncode != 0 or "WOZCUBE_DLORES_HOST PASS" not in r.stdout:
            print(r.stderr[-3000:])
            fails.append("wozcube_dlores_host_test")

        # 3. Host CLI builds (no WPU / host WPU model).
        p0, p1 = td / "wozcube0", td / "wozcube1"
        cc(p0, [str(ROOT / "apps/maux/wozcube.c")])
        cc(p1, [str(ROOT / "apps/maux/wozcube.c"), *RT_SRC],
           extra=["-DWOZCUBE_HOST_WPU=1"])
        for m in MESHES:
            rr = run([str(p0), "--frames", "2", "--backend", "dlores",
                      "--mesh", m, "--engine", "cpu"])
            want = ("WOZCUBE_STATS mesh=%s geom=cpu raster=dlores "
                    "present=direct-page1 wpu=WPU_ABSENT bytes_in=0 bytes_out=0" % m)
            if rr.returncode != 0 or want not in rr.stdout or \
                    "WOZCUBE_DONE frames=2" not in rr.stdout or \
                    "WOZCUBE frame=" in rr.stdout or "\x1b[" in rr.stdout:
                fails.append("host dlores CPU %s" % m)
            rw = run([str(p1), "--frames", "2", "--backend", "dlores",
                      "--mesh", m, "--engine", "wpu"])
            want = ("WOZCUBE_STATS mesh=%s geom=wpu-vm raster=dlores "
                    "present=direct-page1 wpu=OK bytes_in=24 bytes_out=%d"
                    % (m, 2 * 4 * NVS[m]))
            if rw.returncode != 0 or want not in rw.stdout or \
                    "WOZCUBE_DONE frames=2" not in rw.stdout:
                fails.append("host dlores WPU %s" % m)
        rr = run([str(p0), "--frames", "1", "--backend", "dlores", "--ascii"])
        if rr.returncode != 2 or "conflicts with --ascii" not in rr.stderr:
            fails.append("host dlores --ascii conflict exit 2")
        rr = run([str(p0), "--frames", "1", "--backend", "bogus"])
        if rr.returncode != 2 or "supported backends: ascii, lores, dlores" not in \
                (rr.stdout + rr.stderr):
            fails.append("host bad backend lists dlores")
        rr = run([str(p0), "--help"])
        if rr.returncode != 0 or "dlores" not in rr.stdout:
            fails.append("host help mentions dlores")
        print("host CLI dlores checked")

        # 4. Shipped 65C02 binary cmdsim stage.
        explicit_bin = os.environ.get("WOZCUBE_BIN")
        binp = Path(explicit_bin or str(ROOT / "build/bin/maux-llvm/wozcube.bin"))
        make_failed = False
        if not explicit_bin:
            env = dict(os.environ, A2_MAKE_JOBS="4")
            br = subprocess.run(["make", "-j4", str(binp)], cwd=str(ROOT),
                                env=env, capture_output=True, text=True, timeout=1200)
            if br.returncode != 0:
                print(br.stdout[-2000:], br.stderr[-2000:])
                fails.append("make wozcube.bin failed")
                make_failed = True
        if make_failed:
            print("skipped cmdsim stage (make wozcube.bin failed)")
        elif not binp.exists():
            fails.append("shipped wozcube.bin missing")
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
                    with tempfile.TemporaryDirectory(prefix="a2-4142-guest-") as gd:
                        g = Path(gd)
                        (g / "i").write_bytes(b"")
                        cmd = [str(use_sim or sim), str(binp), str(g / "i"),
                               str(g / "o"), str(g / "e"), "400000000"]
                        for x in ["wozcube"] + list(args):
                            cmd += ["--arg", x]
                        rr = subprocess.run(cmd, capture_output=True, timeout=300)
                        out = (g / "o").read_bytes() if (g / "o").exists() else b""
                        err = (g / "e").read_bytes() if (g / "e").exists() else b""
                        clean = lambda b: bytes(
                            c if c == 0x1B else c & 0x7F for c in b).decode(
                            "latin-1").replace("\r", "\n")
                        return rr.returncode, clean(out), clean(err)

                sim_bad = None
                csrc = (ROOT / "os/maux/direct/test/cmdsim.c").read_text()
                old_fd = 'ret_a = (fd == 0 && getenv("CMDSIM_STDIN_PIPE")) ? 1 : (fd < 3) ? 0x80 : 3;'
                new_fd = 'ret_a = (fd == 1) ? 0x85 : (fd == 0 && getenv("CMDSIM_STDIN_PIPE")) ? 1 : (fd < 3) ? 0x80 : 3;'
                if old_fd not in csrc:
                    fails.append("cmdsim non-console anchor missing")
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
                        fails.append("cmdsim non-console build")
                        sim_bad = None
                rc, gout, gerr = guest(["--frames", "2", "--backend", "dlores",
                                        "--mesh", "cube", "--engine", "cpu"])
                want = ("WOZCUBE_STATS mesh=cube geom=cpu raster=dlores "
                        "present=direct-page1 wpu=WPU_ABSENT bytes_in=0 bytes_out=0")
                if rc != 0 or "WOZCUBE_DONE frames=2" not in gout or want not in gout \
                        or "WOZCUBE frame=" in gout or "\x1b[" in gout:
                    fails.append("guest dlores local-console frames/stats (rc=%d)" % rc)
                rc, gout, gerr = guest(["--frames", "1", "--backend", "dlores",
                                        "--engine", "wpu"])
                if rc != 3 or "WPU_ABSENT" not in gerr or "WOZCUBE_DONE" in gout:
                    fails.append("guest dlores forced wpu cleanup exit 3 (rc=%d)" % rc)
                if sim_bad is not None:
                    rc, gout, gerr = guest(["--frames", "1", "--backend", "dlores",
                                            "--engine", "cpu"], use_sim=sim_bad)
                    if rc != 3 or "local console" not in gerr or "fd 1" not in gerr \
                            or "WOZCUBE_DONE" in gout or "WOZCUBE_STATS" in gout \
                            or "\x1b[" in gout:
                        fails.append("guest dlores non-console fail-closed exit 3 (rc=%d)" % rc)
                    rc, gout, gerr = guest(["--backend", "dlores", "--frames", "1",
                                            "--engine", "wpu"], use_sim=sim_bad)
                    if rc != 3 or "local console" not in gerr or "WPU_ABSENT" in gerr:
                        fails.append("guest dlores non-console guard before WPU (rc=%d)" % rc)
                print("shipped cmdsim dlores stage checked")
    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4142_DLORES_HOST PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
