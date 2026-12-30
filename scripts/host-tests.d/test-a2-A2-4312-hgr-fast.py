#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4312 host parity suite for woz_hgr_fast.h (fast HGR line + bbox clear).

Runs the new woz_hgr_fast_host_test.c plain (-O2) and ASan/UBSan (-O1), then
drives the ASan/UBSan host hgrtest CLI to confirm:
  - --verify frame checksums are unchanged (torus32/cube pinned sums);
  - without --verify no HGRTEST_FRAME lines are emitted and DONE sum=00000000
    (the visible checksum is skipped);
  - 40-frame rotating torus32/cube double-buffered runs keep all 512 screen-
    hole sentinels (0xA5 ^ off_lo) intact in the --dump page image.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GCC = os.environ.get("CC", "gcc")
INCLUDES = [
    "-I", str(ROOT / "apps/maux"),
    "-I", str(ROOT / "sdk/maux/include"),
    "-I", str(ROOT / "firmware/wpu-runtime/include"),
]

TORUS_SUMS = {
    0: (1, "850518d3"),
    1: (2, "fe55faa7"),
    2: (1, "51ee925c"),
    3: (2, "7d3605c5"),
}
CUBE_SUMS = {
    0: (1, "0e965b54"),
    1: (2, "bbd8049f"),
    2: (1, "24fe2d3e"),
    3: (2, "16c4f9d8"),
}
FRAME_RE = re.compile(r"^HGRTEST_FRAME frame=(\d+) page=(\d+) sum=([0-9a-f]{8})$", re.M)
DONE_RE = re.compile(r"^HGRTEST_DONE mode=([a-z]+) frames=(\d+) page=(\d+) sum=([0-9a-f]{8})$", re.M)


def run(cmd, cwd=None, timeout=300):
    return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                          capture_output=True, timeout=timeout, text=True)


def main() -> int:
    fails = []
    td = Path(tempfile.mkdtemp(prefix="a2-4312-hgr-fast-"))

    def fail(msg):
        fails.append(msg)
        print("FAIL:", msg)

    try:
        test_src = ROOT / "apps/maux/woz_hgr_fast_host_test.c"
        builds = [
            ("plain", ["-O2"]),
            ("asan", ["-O1", "-fsanitize=address,undefined",
                      "-fno-sanitize-recover=all"]),
        ]
        for name, opt in builds:
            out_bin = td / ("woz_hgr_fast_host_test_%s" % name)
            cmd = [GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror"] + opt + \
                  INCLUDES + [test_src, "-lm", "-o", out_bin]
            cr = run(cmd, cwd=ROOT)
            if cr.returncode != 0:
                fail("host unit suite %s compile" % name)
                print(cr.stderr[-3000:])
                continue
            rr = run([out_bin], cwd=ROOT)
            if rr.returncode != 0 or "WOZ_HGR_FAST_HOST PASS" not in rr.stdout:
                fail("host unit suite %s run (rc=%d)" % (name, rr.returncode))
                print(rr.stdout[-1000:])
                print(rr.stderr[-2000:])
                continue
            m = re.search(r"(\d+) parity vectors, (\d+) bit7 vectors", rr.stdout)
            if not m or int(m.group(1)) < 8000 or int(m.group(2)) < 8000:
                fail("host unit suite %s vector count < 8000: %r" % (name, rr.stdout))
            else:
                print("host unit suite %s:" % name, rr.stdout.strip().splitlines()[-1])

        host_cli = td / "hgrtest_host"
        hc = run([GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                  "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
                 + INCLUDES + [ROOT / "apps/maux/hgrtest.c", "-lm",
                               "-o", host_cli], cwd=ROOT)
        if hc.returncode != 0:
            fail("host hgrtest CLI compile")
            print(hc.stderr[-3000:])
            host_cli = None

        def host_run(args):
            if host_cli is None:
                return None, ""
            rr = run([host_cli] + list(args), cwd=ROOT)
            return rr.returncode, rr.stdout.replace("\r", "\n")

        if host_cli is not None:
            for mode, want in (("torus", TORUS_SUMS), ("cube", CUBE_SUMS)):
                rc, out = host_run(["--buffer", "--mode", mode, "--frames", "4",
                                    "--verify"])
                if rc != 0:
                    fail("%s --verify rc=%r" % (mode, rc))
                    continue
                got = [(int(a), int(b), c) for a, b, c in FRAME_RE.findall(out)]
                exp = [(i, want[i][0], want[i][1]) for i in range(4)]
                if got != exp:
                    fail("%s --verify sums %r != %r" % (mode, got, exp))
                dm = DONE_RE.search(out)
                if not dm or dm.group(1) != mode or int(dm.group(2)) != 4 or \
                        dm.group(4) != want[3][1]:
                    fail("%s --verify DONE line wrong: %r" % (mode, dm.groups() if dm else None))
                print("host %s --verify frames=4 PASS: %r" % (mode, got))

                # No --verify: checksum gate must skip HGRTEST_FRAME output and
                # leave DONE sum at 00000000 while keeping page/geometry lines.
                rc, out2 = host_run(["--buffer", "--mode", mode, "--frames", "4"])
                if rc != 0:
                    fail("%s no-verify rc=%r" % (mode, rc))
                elif FRAME_RE.search(out2):
                    fail("%s no-verify emitted HGRTEST_FRAME lines" % mode)
                else:
                    dm2 = DONE_RE.search(out2)
                    if not dm2 or dm2.group(1) != mode or \
                            int(dm2.group(2)) != 4 or dm2.group(4) != "00000000":
                        fail("%s no-verify DONE line wrong: %r" %
                             (mode, dm2.groups() if dm2 else None))
                    else:
                        print("host %s no-verify frames=4 PASS: sum=00000000" % mode)

                # 40-frame rotating double-buffered run: page alternation +
                # dumped page keeps all 512 screen-hole sentinels intact.
                dump = td / ("%s40.dump" % mode)
                rc, out3 = host_run(["--buffer", "--mode", mode, "--frames", "40",
                                     "--verify", "--dump", dump])
                if rc != 0:
                    fail("%s frames=40 rc=%r" % (mode, rc))
                    continue
                frames = [(int(a), int(b), c) for a, b, c in FRAME_RE.findall(out3)]
                if len(frames) != 40:
                    fail("%s frames=40 emitted %d frame lines" % (mode, len(frames)))
                bad = [f for f in frames
                       if f[1] != (1 if f[0] % 2 == 0 else 2)]
                if bad:
                    fail("%s frames=40 page alternation wrong: %r" % (mode, bad[:4]))
                for i in range(4):
                    if frames[i] != (i, want[i][0], want[i][1]):
                        fail("%s frames=40 frame %d sum %r != %r" %
                             (mode, i, frames[i], (i, want[i][0], want[i][1])))
                if not dump.is_file() or dump.stat().st_size != 8192:
                    fail("%s --dump missing/wrong size" % mode)
                else:
                    page = dump.read_bytes()
                    holes_ok = True
                    for block in range(64):
                        for j in range(8):
                            off = block * 0x80 + 0x78 + j
                            if page[off] != (0xA5 ^ (off & 0xFF)):
                                holes_ok = False
                    if not holes_ok:
                        fail("%s --dump 512 screen-hole sentinels modified" % mode)
                    else:
                        print("host %s frames=40 PASS: alternating pages, "
                              "512 hole sentinels intact" % mode)

        home_re = re.compile(r"/home/[A-Za-z0-9_.-]+/")
        for rel in ("apps/maux/woz_hgr_fast.h",
                    "apps/maux/woz_hgr_fast_host_test.c",
                    "apps/maux/hgrtest.c",
                    "scripts/host-tests.d/test-a2-A2-4312-hgr-fast.py"):
            text = (ROOT / rel).read_text(errors="replace")
            if home_re.search(text):
                fail("hardcoded home path in %s" % rel)
    finally:
        shutil.rmtree(td, ignore_errors=True)

    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4312_HGR_FAST_HOST PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
