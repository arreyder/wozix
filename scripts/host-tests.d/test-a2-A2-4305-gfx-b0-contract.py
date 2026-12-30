#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4305/A2-4308 HOST qualifier: GFX B0 closed-loop replay & faults.

Compiles and runs firmware/wpu-rp2350/tests/test_wpu_a2pico2_slot1_gfx_b0.c
against the real portable wpu-gfx core, real Slot-1 fast plane + GFX bridge,
and real apps/maux/woz_hgr.h consumer, plain and ASan/UBSan. Exercises
wireframe-torus32, solid-torus32, solid-cube and maze (64 frames each, 32
per HGR page) with full 8,192-byte page comparison (512 hole sentinels 0xA5 ^ off_lo,
x=0/6/7/255/256/279 markers), plus partial FIFO drain, busy CTRL.CANCEL,
foreign CRC32 START mid-drain, owner teardown, and malformed-header faults.
Always runs make clean in a finally block. Respects A2_MAKE_JOBS (max 4).
0 hardware, 0 MAME, 0 kernel bytes."""
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RP = os.path.join(ROOT, "firmware/wpu-rp2350")


def run(cmd, env):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=RP, env=env, capture_output=True,
                       text=True, timeout=600)
    sys.stdout.write(r.stdout[-16000:])
    sys.stderr.write(r.stderr[-4000:])
    return r


def main():
    jobs = max(1, min(4, int(os.environ.get("A2_MAKE_JOBS", "4"))))
    env = dict(os.environ, A2_MAKE_JOBS=str(jobs), CCACHE_DISABLE="1")
    try:
        r = run(["make", "-j%d" % jobs, "slot1-gfx-b0-test"], env)
        if r.returncode != 0:
            print("FAIL: slot1-gfx-b0-test rc=%d" % r.returncode)
            return 1
        out = r.stdout
        if out.count("test_wpu_a2pico2_slot1_gfx_b0: ") < 2:
            print("FAIL: expected plain + ASan/UBSan runs")
            return 1
        if out.count("test_wpu_a2pico2_slot1_gfx_b0: ") != out.count(" 0 failures"):
            print("FAIL: summary missing or nonzero failures")
            return 1
        for scene in ("wireframe-torus32", "solid-torus32", "solid-cube", "maze"):
            if ("B0_CLOSED_LOOP scene=%s " % scene) not in out:
                print("FAIL: closed-loop scene %s marker missing" % scene)
                return 1
        for case in ("partial_fifo_drain", "busy_cancel",
                     "foreign_crc32_mid_drain", "owner_teardown",
                     "malformed_headers"):
            if ("B0_FAULT case=%s " % case) not in out:
                print("FAIL: fault case %s marker missing" % case)
                return 1
        if "FAIL " in out:
            print("FAIL: a CHECK failed in test output")
            return 1
        print("PASS A2-4305/A2-4308 Slot-1 GFX B0 closed-loop/fault host suite")
        return 0
    finally:
        c = run(["make", "-j%d" % jobs, "clean"], env)
        if c.returncode != 0:
            print("WARN: make clean rc=%d" % c.returncode)


if __name__ == "__main__":
    sys.exit(main())
