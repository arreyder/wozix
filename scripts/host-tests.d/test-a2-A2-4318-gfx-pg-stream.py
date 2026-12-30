#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4318 HOST qualifier: frozen PG stream (RUN<=24 + PAIRS<=16).

Compiles and runs firmware/wpu-rp2350/tests/test_wpu_a2pico2_slot1_gfx_pg.c
against the real portable wpu-gfx core, real Slot-1 fast plane + GFX bridge,
and real apps/maux/woz_hgr.h woz_hgr_blit_pg_ram consumer, plain and
ASan/UBSan. Covers wireframe-torus32, solid-torus32, solid-cube and maze
(4 scenes x 64 frames, 32 per HGR page) with full 8,192-byte page compare
(512 hole sentinels 0xA5 ^ off_lo, x=0/6/7/255/256/279 markers), core PG
encode/apply API including the 8-dirty/1-clean worst-case short-run
fallback (<= 8,385 B), invalid wire_mode>=2 ERR_PARAM, and 5 fault families
(partial FIFO drain, busy CTRL.CANCEL, foreign CRC32 mid-drain, owner
teardown, malformed PG cmds/bit6/bit5/hole-write/truncation). Zero hardware,
zero MAME, zero kernel bytes. Always runs make clean in finally.
"""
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
        r = run(["make", "-j%d" % jobs, "slot1-gfx-pg-test"], env)
        if r.returncode != 0:
            print("FAIL: slot1-gfx-pg-test rc=%d" % r.returncode)
            return 1
        out = r.stdout
        if out.count("test_wpu_a2pico2_slot1_gfx_pg: ") != 2:
            print("FAIL: expected plain + ASan/UBSan summaries")
            return 1
        if out.count("test_wpu_a2pico2_slot1_gfx_pg: ") != out.count(" 0 failures"):
            print("FAIL: summary missing or nonzero failures")
            return 1
        for scene in ("wireframe-torus32", "solid-torus32", "solid-cube", "maze"):
            if ("PG_CLOSED_LOOP scene=%s " % scene) not in out:
                print("FAIL: PG scene %s marker missing" % scene)
                return 1
        for case in ("partial_fifo_drain", "busy_cancel",
                     "foreign_crc32_mid_drain", "owner_teardown",
                     "malformed_pg", "invalid_wire_mode"):
            if ("PG_FAULT case=%s " % case) not in out:
                print("FAIL: PG fault case %s marker missing" % case)
                return 1
        if "PG_CORE_API " not in out:
            print("FAIL: core PG API marker missing")
            return 1
        if "PG_CORE_API_WORST_CASE " not in out:
            print("FAIL: core PG worst-case short-run diff marker missing")
            return 1
        if "FAIL " in out:
            print("FAIL: a CHECK failed in test output")
            return 1
        print("PASS A2-4318 frozen PG stream host suite")
        return 0
    finally:
        c = run(["make", "-j%d" % jobs, "clean"], env)
        if c.returncode != 0:
            print("WARN: make clean rc=%d" % c.returncode)


if __name__ == "__main__":
    sys.exit(main())
