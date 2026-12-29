#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4083: wozcube host suite. Compiles wozcube.c + core host-side under
ASan/UBSan, checks --frames determinism/--ascii/bad-arg/help, and (cardless)
structural pins. No MAME, no card needed for the host stage.
Usage: test-a2-A2-4083-wozcube.py [--cardless]
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=120, **kw)
    return r

def main():
    fails = []
    with tempfile.TemporaryDirectory(prefix="wozcube-") as td:
        td = Path(td)
        # Core host test under sanitizers.
        exe = td / "wozcube_host_test"
        r = run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-I", str(ROOT / "apps/maux"),
                 str(ROOT / "apps/maux/wozcube_host_test.c"), "-o", str(exe)])
        if r.returncode != 0:
            print(r.stdout[-3000:], r.stderr[-3000:]); print("FAIL compile core test"); return 1
        r = run([str(exe)])
        print(r.stdout.strip()[-500:])
        if r.returncode != 0 or "WOZCUBE_HOST PASS" not in r.stdout:
            fails.append("core host test")
        # Full program host build.
        prog = td / "wozcube"
        r = run(["gcc", "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-I", str(ROOT / "apps/maux"),
                 "-I", str(ROOT / "sdk/maux/include"),
                 str(ROOT / "apps/maux/wozcube.c"), "-o", str(prog)])
        if r.returncode != 0:
            print(r.stdout[-3000:], r.stderr[-3000:]); print("FAIL compile wozcube"); return 1
        r = run([str(prog), "--frames", "3", "--ascii"])
        lines = r.stdout.splitlines()
        nz = [l for l in lines if l.strip()]
        print("frames3 lines=%d last=%r" % (len(lines), lines[-1] if lines else ""))
        if r.returncode != 0 or not any(l.startswith("WOZCUBE_DONE frames=3") for l in lines):
            fails.append("--frames 3 DONE line")
        if "@" not in r.stdout or "WOZCUBE frame=" not in r.stdout:
            fails.append("ascii cube/HUD present")
        # Determinism of first frames (fps field may vary: compare frames 1 block sans HUD fps).
        r2 = run([str(prog), "--frames", "3", "--ascii"])
        def strip_fps(txt):
            txt = re.sub(r"ticks=\d+", "ticks=T", txt)
            txt = re.sub(r"fps=\d+\.\d+", "fps=X.X", txt)
            return [" ".join(l.split()) for l in txt.splitlines()]
        if strip_fps(r.stdout) != strip_fps(r2.stdout):
            fails.append("determinism (fps-normalized)")
        for args, want in [(["--help"], 0), (["-h"], 0), (["--bogus"], 2), (["--backend", "bogus"], 2), (["--backend"], 2),
                           (["--frames"], 2), (["--frames", "-1"], 2), (["--frames", "x"], 2),
                           (["--backend", "lores", "--ascii", "--frames", "1"], 2),
                           (["--ascii", "--backend", "lores", "--frames", "1"], 2),
                           (["--backend", "lores", "--frames", "1"], 0)]:
            rr = run([str(prog)] + args)
            if rr.returncode != want:
                fails.append("exit %r want %d got %d" % (args, want, rr.returncode))
        rr = run([str(prog), "--backend", "bogus", "--frames", "1"])
        if rr.returncode != 2 or "supported backends: ascii, lores" not in (rr.stdout + rr.stderr):
            fails.append("unknown backend msg+exit2")
        rr = run([str(prog), "--backend", "lores", "--frames", "1"])
        if rr.returncode != 0 or "WOZCUBE_DONE frames=1" not in rr.stdout or \
                "raster=lores present=direct-page1" not in rr.stdout or \
                "WOZCUBE frame=" in rr.stdout:
            fails.append("lores host frames/stats")
        rr = run([str(prog), "--backend", "ascii", "--frames", "2", "--ascii"])
        if rr.returncode != 0 or "WOZCUBE_DONE frames=2" not in rr.stdout:
            fails.append("--backend ascii frames")
        # No-tty interactive path exits cleanly with one frame.
        rr = run([str(prog)], stdin=subprocess.DEVNULL)
        if rr.returncode != 0:
            fails.append("non-tty run rc=%d" % rr.returncode)
    # Structural pins.
    mk = (ROOT / "Makefile").read_text(errors="replace")
    if "wozcube.bin" not in mk:
        fails.append("Makefile wozcube rule")
    if "fopen(" in (ROOT / "apps/maux/wozcube.c").read_text():
        fails.append("guest fopen forbidden")
    print("WOZCUBE_SUITE " + ("FAIL " + "; ".join(fails) if fails else "PASS"))
    return 1 if fails else 0

if __name__ == "__main__":
    sys.exit(main())
