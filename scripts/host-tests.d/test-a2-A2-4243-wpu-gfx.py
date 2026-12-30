#!/usr/bin/env python3
"""HOST qualifier for A2-4243 portable RP2350 gfx core (firmware/wpu-gfx/).

Runs the C99 ASan+UBSan suite (handle lifecycle, sin256 parity, wireframe
determinism, Z-buffer occlusion/order negative controls, HAL BUSY/ERR
integrity, span bounds, HGR interleave, 32-frame dirty-span bit-for-bit
round-trips, dual-card modeled FPS table) and the Cortex-M33 compile/size
check when arm-none-eabi-gcc is present. Exits nonzero on any failure.
Always runs make clean in a finally block so verification leaves no
untracked build artifacts. No hardware, no flashing, no kernel bytes.
"""
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
GFX = os.path.join(ROOT, "firmware/wpu-gfx")


def run(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=GFX, capture_output=True, text=True, timeout=600, **kw)
    sys.stdout.write(r.stdout[-8000:])
    sys.stderr.write(r.stderr[-4000:])
    return r


def main():
    env = dict(os.environ, A2_MAKE_JOBS="4", CCACHE_DISABLE="1")
    try:
        r = run(["make", "-j4", "test"], env=env)
        if r.returncode != 0:
            print("FAIL: make test rc=%d" % r.returncode)
            return 1
        if "RESULT PASS" not in r.stdout:
            print("FAIL: RESULT PASS missing")
            return 1
        for scene in ("wireframe-torus32", "solid-torus32", "solid-cube", "maze"):
            if "BENCH %s" % scene not in r.stdout:
                print("FAIL: BENCH %s missing" % scene)
                return 1
        if "MODELED wireframe-torus32" not in r.stdout:
            print("FAIL: modeled FPS table missing")
            return 1
        for marker in ("EDGE x=255,256,279 PASS", "OCCLUSION frames=", "STALE_TRAILS frames=",
                       "SPAN_DEFAULT gap=4 whole_row=0", "SWEEP_BEST metric=fifo mode=gap=4"):
            if marker not in r.stdout:
                print("FAIL: A2-4279 marker missing: %s" % marker)
                return 1
        if r.stdout.count("DUAL_PAGE scene=") < 4:
            print("FAIL: four DUAL_PAGE scene markers missing")
            return 1
        m = re.search(r"CTX_BYTES (\d+)", r.stdout)
        if not m or int(m.group(1)) > 220000:
            print("FAIL: compact ctx arena budget >220000 (%s)" % (m.group(1) if m else "?"))
            return 1
        print("CTX_BYTES %s <= 220000 (compact arena; RP2350 520 KiB SRAM)" % m.group(1))
        r2 = run(["make", "-j4", "arm-check"], env=env)
        if r2.returncode != 0:
            print("FAIL: arm-check rc=%d" % r2.returncode)
            return 1
        if "SKIPPED" in r2.stdout:
            print("WARN: arm-none-eabi-gcc unavailable, ARM check skipped")
        if "CTX_FIELD slots" not in r2.stdout or "CTX_BYTES " not in r2.stdout:
            print("FAIL: field-by-field ctx layout output missing from arm-check")
            return 1
        print("PASS A2-4243 wpu-gfx host suite")
        return 0
    finally:
        clean = run(["make", "-j4", "clean"], env=env)
        if clean.returncode != 0:
            print("WARN: make clean rc=%d" % clean.returncode)


if __name__ == "__main__":
    sys.exit(main())
