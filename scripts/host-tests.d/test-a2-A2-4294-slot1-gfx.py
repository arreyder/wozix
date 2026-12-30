#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4294 HOST qualifier: Slot-1 A2Pico2 wpu-gfx HAL bridge.

Compiles and runs firmware/wpu-rp2350/tests/test_wpu_a2pico2_slot1_gfx.c
against the real Slot-1 fast-plane command/FIFO state machine + portable
wpu-gfx core, plain and ASan/UBSan. Exercises GFX_INFO discovery, mesh
lifecycle, alternating HGR Page-1/Page-2 dirty-span streaming and bit-exact
reconstruction, all span modes, invalidation/reset/abort recovery,
BUSY/malformed/opcode negative controls, legacy CRC-32 preservation and
the generic wpu_gfx_hal_t binding. 0 hardware, 0 MAME, 0 kernel bytes.
Always runs make clean in a finally block. Respects A2_MAKE_JOBS (capped
at 4)."""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RP = os.path.join(ROOT, "firmware/wpu-rp2350")


def run(cmd, env):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=RP, env=env, capture_output=True,
                       text=True, timeout=600)
    sys.stdout.write(r.stdout[-12000:])
    sys.stderr.write(r.stderr[-4000:])
    return r


def main():
    jobs = max(1, min(4, int(os.environ.get("A2_MAKE_JOBS", "4"))))
    env = dict(os.environ, A2_MAKE_JOBS=str(jobs), CCACHE_DISABLE="1")
    try:
        r = run(["make", "-j%d" % jobs, "slot1-gfx-test"], env)
        if r.returncode != 0:
            print("FAIL: slot1-gfx-test rc=%d" % r.returncode)
            return 1
        out = r.stdout
        if "test_wpu_a2pico2_slot1_gfx: " not in out or " 0 failures" not in out:
            print("FAIL: gfx host suite summary missing or nonzero")
            return 1
        if out.count("test_wpu_a2pico2_slot1_gfx: ") < 2:
            print("FAIL: expected plain + ASan/UBSan runs")
            return 1
        for mode in range(7):
            if "GFX_SPAN_MODE gap=%d whole=0 bytes=" % mode not in out:
                print("FAIL: span mode gap=%d marker missing" % mode)
                return 1
        if "GFX_SPAN_MODE gap=4 whole=1 bytes=" not in out:
            print("FAIL: whole_row span mode marker missing")
            return 1
        if "FAIL " in out:
            print("FAIL: a CHECK failed in test output")
            return 1
        print("PASS A2-4294 Slot-1 wpu-gfx HAL bridge host suite")
        return 0
    finally:
        c = run(["make", "-j%d" % jobs, "clean"], env)
        if c.returncode != 0:
            print("WARN: make clean rc=%d" % c.returncode)


if __name__ == "__main__":
    sys.exit(main())
