#!/usr/bin/env python3
"""A2-4285 / A2-4288 native 280x192 HGR host + 65C02 cmdsim qualification.

Runs:
  1. GCC ASan/UBSan host unit suite apps/maux/woz_hgr_host_test.c
  2. 65C02 hgrtest.bin rebuild + check-tool-stack + check-65c02-code
  3. Real compiled hgrtest.bin under cmdsim:
     - fail-closed without --buffer -> rc 3 EOPNOTSUPP
     - --buffer --mode pattern --frames 2 --verify (exact sums, bounded cycles)
     - --buffer --mode torus --frames 4 --verify (exact sums, bounded cycles)
       plus frames 1..3 cycle ceiling ratchets and marginals for accounting.
All temporary artifacts live under one mkdtemp directory removed in finally.
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
GCC = os.environ.get("CC", "gcc")
MAKE = os.environ.get("MAKE", "make")
JOBS = os.environ.get("A2_MAKE_JOBS", "4")

PATTERN_FRAME_SUMS = {0: (1, "2b34714b"), 1: (2, "cac328e9")}
TORUS_FRAME_SUMS = {
    0: (1, "850518d3"),
    1: (2, "fe55faa7"),
    2: (1, "51ee925c"),
    3: (2, "7d3605c5"),
}
# Upper-bound 65C02 cmdsim cycle ceiling ratchets (speedups pass; regressions
# above the ceiling fail).  Cumulative totals include fixed startup/init/exit.
# Measured baselines on 2026-12-30 after 80STORE restore (pinned toolchain):
#   pattern: f1=4,868,860 f2=9,229,226
#   torus:   f1=2,539,293 f2=4,637,114 f3=6,733,495 f4=8,844,176
# Ceilings retain ~10% headroom so unrelated WozGL/SDK changes do not red CI.
PATTERN_MAX_CYCLES = {1: 5400000, 2: 10200000}
TORUS_MAX_CYCLES = {1: 2800000, 2: 5200000, 3: 7500000, 4: 9800000}

FRAME_RE = re.compile(r"^HGRTEST_FRAME frame=(\d+) page=(\d+) sum=([0-9a-f]{8})$", re.M)
DONE_RE = re.compile(r"^HGRTEST_DONE mode=([a-z]+) frames=(\d+) page=(\d+) sum=([0-9a-f]{8})$", re.M)
STATS_TORUS = (
    "HGRTEST_STATS mode=torus mesh=torus32 geom=cpu raster=hgr "
    "present=hgr-dual-page wpu=WPU_ABSENT draws=4 wpu_calls=0 "
    "bytes_in=0 bytes_out=0"
)
STATS_PATTERN = "HGRTEST_STATS mode=pattern engine=none raster=hgr present=hgr-dual-page"
CYCLE_RE = re.compile(rb"cycles=(\d+) syscalls=(\d+) status=(-?\d+) final_pc=([0-9A-Fa-f]+)")


def run(cmd, cwd=None, env=None, timeout=300, binary=False):
    return subprocess.run(
        [str(c) for c in cmd], cwd=str(cwd) if cwd else None, env=env,
        capture_output=True, timeout=timeout, text=not binary)


def clean_guest(data: bytes) -> str:
    return bytes(c if c == 0x1B else c & 0x7F for c in data).decode(
        "latin-1").replace("\r", "\n")


def main() -> int:
    fails = []
    td = tempfile.mkdtemp(prefix="a2-4285-native-hgr-")
    guest_seq = 0

    def fail(msg):
        fails.append(msg)
        print("FAIL:", msg)

    try:
        # 1. Host ASan/UBSan unit suite.
        host_test_bin = Path(td) / "woz_hgr_host_test"
        cmd = [GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
               "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
               "-I", ROOT / "apps/maux", "-I", ROOT / "sdk/maux/include",
               "-I", ROOT / "firmware/wpu-runtime/include",
               ROOT / "apps/maux/woz_hgr_host_test.c", "-lm", "-o", host_test_bin]
        cr = run(cmd, cwd=ROOT)
        if cr.returncode != 0:
            fail("host unit suite compile")
            print(cr.stderr[-3000:])
        else:
            rr = run([host_test_bin], cwd=ROOT)
            if rr.returncode != 0 or "WOZ_HGR_HOST PASS" not in rr.stdout:
                fail("host unit suite run (rc=%d)" % rr.returncode)
                print(rr.stdout[-1000:])
                print(rr.stderr[-2000:])
            else:
                print("host unit suite:", rr.stdout.strip().splitlines()[-1])

        # 2. Rebuild 65C02 binary and run static gates.
        make_target = ROOT / "build/bin/maux-llvm/hgrtest.bin"
        env = os.environ.copy()
        env["A2_MAKE_JOBS"] = JOBS
        mr = run([MAKE, "-j%s" % JOBS, make_target], cwd=ROOT, env=env, timeout=1200)
        if mr.returncode != 0:
            fail("make hgrtest.bin")
            print(mr.stderr[-3000:])
            print(mr.stdout[-3000:])
        binp = make_target
        elf = ROOT / "build/bin/maux-llvm/hgrtest.bin.elf"
        if not binp.is_file() or not elf.is_file():
            fail("hgrtest.bin/.elf missing after make")
        else:
            sr = run(["python3", "-I", "-B", ROOT / "scripts/check-tool-stack.py", elf], cwd=ROOT)
            if sr.returncode != 0 or "PASS" not in sr.stdout:
                fail("check-tool-stack.py")
                print(sr.stdout[-3000:])
                print(sr.stderr[-3000:])
            else:
                print("check-tool-stack:", sr.stdout.strip().splitlines()[-1])

            manifest = Path(td) / "hgrtest-manifest.json"
            manifest.write_text(
                '[{"name": "LLVM-MOS hgrtest", "format": "elf", "origin": "0x0800",'
                ' "binary": "%s", "elf": "%s"}]' % (binp, elf))
            qr = run(["python3", "-I", "-B", ROOT / "scripts/check-65c02-code.py",
                      manifest], cwd=ROOT)
            if qr.returncode != 0 or "65C02 code gate: PASS" not in qr.stdout:
                fail("check-65c02-code.py")
                print(qr.stdout[-3000:])
                print(qr.stderr[-3000:])
            else:
                print("check-65c02-code:", qr.stdout.strip().splitlines()[-1])

        # Host reference CLI for bit-for-bit checksum comparison.
        host_cli = Path(td) / "hgrtest_host"
        hc = run([GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                  "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                  "-I", ROOT / "apps/maux", "-I", ROOT / "sdk/maux/include",
                  "-I", ROOT / "firmware/wpu-runtime/include",
                  ROOT / "apps/maux/hgrtest.c", "-lm", "-o", host_cli], cwd=ROOT)
        if hc.returncode != 0:
            fail("host hgrtest CLI compile")
            print(hc.stderr[-3000:])
            host_cli = None
        else:
            print("host hgrtest CLI compiled")

        # cmdsim build.
        vr = ROOT / "tools/vendor/vrEmu6502/src"
        sim = Path(td) / "cmdsim"
        sc = run([GCC, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                  "-Wno-error=maybe-uninitialized", "-I", vr,
                  "-o", sim, ROOT / "os/maux/direct/test/cmdsim.c",
                  vr / "vrEmu6502.c"], cwd=ROOT)
        if sc.returncode != 0:
            fail("cmdsim compile")
            print(sc.stderr[-3000:])
            sim = None
        else:
            print("cmdsim compiled")

        def host_run(args):
            if host_cli is None:
                return None, None
            rr = run([host_cli] + list(args), cwd=ROOT)
            return rr.returncode, rr.stdout.replace("\r", "\n")

        def guest_run(args, maxcycles="100000000"):
            nonlocal guest_seq
            if sim is None or not binp.is_file():
                return None
            guest_seq += 1
            gd = Path(td) / ("guest-%d" % guest_seq)
            gd.mkdir()
            (gd / "i").write_bytes(b"")
            cmd = [sim, binp, gd / "i", gd / "o", gd / "e", maxcycles]
            for x in ["hgrtest"] + list(args):
                cmd += ["--arg", x]
            rr = subprocess.run([str(c) for c in cmd], capture_output=True, timeout=300)
            out = clean_guest((gd / "o").read_bytes()) if (gd / "o").exists() else ""
            err = clean_guest((gd / "e").read_bytes()) if (gd / "e").exists() else ""
            m = CYCLE_RE.search(rr.stderr)
            if not m:
                fail("cmdsim cycle/status line missing for %r: %r" % (args, rr.stderr[-300:]))
                return rr.returncode, None, out, err
            cycles = int(m.group(1))
            status = int(m.group(3))
            final_pc = m.group(4).decode()
            return rr.returncode, (cycles, status, final_pc), out, err

        # 3a. Fail-closed without --buffer.
        rc, meta, gout, gerr = guest_run(["--mode", "pattern", "--frames", "1", "--verify"])
        if rc != 3 or "EOPNOTSUPP" not in (gerr + gout) or "HGR capability unavailable" not in (gerr + gout):
            fail("guest fail-closed EOPNOTSUPP (rc=%r)" % (rc,))
        elif "HGRTEST_DONE" in gout or "HGRTEST_STATS" in gout or "HGRTEST_FRAME" in gout:
            fail("guest fail-closed emitted HGR output")
        else:
            print("guest fail-closed PASS: rc=3 EOPNOTSUPP, zero HGR output")

        # 3b. Pattern frames 1 and 2: checksums + exact cycles.
        pat_cycles = {}
        for frames in (1, 2):
            args = ["--buffer", "--mode", "pattern", "--frames", str(frames), "--verify"]
            hrc, hout = host_run(args)
            rc, meta, gout, gerr = guest_run(args)
            if hrc != 0 or rc != 0:
                fail("pattern frames=%d rc mismatch host=%r guest=%r" % (frames, hrc, rc))
                continue
            if meta is None:
                continue
            cycles, status, final_pc = meta
            if status != 0:
                fail("pattern frames=%d cmdsim status=%d" % (frames, status))
            if cycles <= 0:
                fail("pattern frames=%d cycles=%d must be > 0" % (frames, cycles))
            elif cycles > PATTERN_MAX_CYCLES[frames]:
                fail("pattern frames=%d cycles=%d exceeds ceiling %d" %
                     (frames, cycles, PATTERN_MAX_CYCLES[frames]))
            if gout != hout:
                fail("pattern frames=%d guest stdout != host stdout" % frames)
            frm = [(int(a), int(b), c) for a, b, c in FRAME_RE.findall(gout)]
            want = [(i, PATTERN_FRAME_SUMS[i][0], PATTERN_FRAME_SUMS[i][1]) for i in range(frames)]
            if frm != want:
                fail("pattern frames=%d frame sums %r != %r" % (frames, frm, want))
            dm = DONE_RE.search(gout)
            if not dm or dm.group(1) != "pattern" or int(dm.group(2)) != frames:
                fail("pattern frames=%d missing/wrong DONE line" % frames)
            if STATS_PATTERN not in gout:
                fail("pattern frames=%d missing stats line" % frames)
            pat_cycles[frames] = cycles
            print("guest pattern frames=%d PASS: cycles=%d sums=%s" % (frames, cycles, frm))
        if len(pat_cycles) == 2:
            if pat_cycles[2] <= pat_cycles[1]:
                fail("pattern cycles not monotonic: f1=%d f2=%d" %
                     (pat_cycles[1], pat_cycles[2]))
            delta = pat_cycles[2] - pat_cycles[1]
            print("guest pattern cycles bounded PASS: f1=%d f2=%d delta=%d ceilings=%d/%d" %
                  (pat_cycles[1], pat_cycles[2], delta,
                   PATTERN_MAX_CYCLES[1], PATTERN_MAX_CYCLES[2]))

        # 3c. Torus frames 1..4 (required frames=4) checksums + exact cycles.
        tor_cycles = {}
        for frames in (1, 2, 3, 4):
            args = ["--buffer", "--mode", "torus", "--frames", str(frames), "--verify"]
            hrc, hout = host_run(args)
            rc, meta, gout, gerr = guest_run(args)
            if hrc != 0 or rc != 0:
                fail("torus frames=%d rc mismatch host=%r guest=%r" % (frames, hrc, rc))
                continue
            if meta is None:
                continue
            cycles, status, final_pc = meta
            if status != 0:
                fail("torus frames=%d cmdsim status=%d" % (frames, status))
            if cycles <= 0:
                fail("torus frames=%d cycles=%d must be > 0" % (frames, cycles))
            elif cycles > TORUS_MAX_CYCLES[frames]:
                fail("torus frames=%d cycles=%d exceeds ceiling %d" %
                     (frames, cycles, TORUS_MAX_CYCLES[frames]))
            if gout != hout:
                fail("torus frames=%d guest stdout != host stdout" % frames)
            frm = [(int(a), int(b), c) for a, b, c in FRAME_RE.findall(gout)]
            want = [(i, TORUS_FRAME_SUMS[i][0], TORUS_FRAME_SUMS[i][1]) for i in range(frames)]
            if frm != want:
                fail("torus frames=%d sums %r != %r" % (frames, frm, want))
            dm = DONE_RE.search(gout)
            if not dm or dm.group(1) != "torus" or int(dm.group(2)) != frames:
                fail("torus frames=%d missing/wrong DONE line" % frames)
            if frames == 4 and STATS_TORUS not in gout:
                fail("torus frames=4 missing exact CPU-only stats line")
            tor_cycles[frames] = cycles
            print("guest torus frames=%d PASS: cycles=%d sums=%s" % (frames, cycles, frm))
        if len(tor_cycles) == 4:
            for f in (2, 3, 4):
                if tor_cycles[f] <= tor_cycles[f - 1]:
                    fail("torus cycles not monotonic at frames=%d: %d <= %d" %
                         (f, tor_cycles[f], tor_cycles[f - 1]))
            m1 = tor_cycles[2] - tor_cycles[1]
            m2 = tor_cycles[3] - tor_cycles[2]
            m3 = tor_cycles[4] - tor_cycles[3]
            print("guest torus cycles bounded PASS: frames4_total=%d avg=%.2f "
                  "marginals=[%d,%d,%d] ceilings=%r" %
                  (tor_cycles[4], tor_cycles[4] / 4.0, m1, m2, m3,
                   [TORUS_MAX_CYCLES[f] for f in (1, 2, 3, 4)]))

        # No hardcoded user home paths in our deliverables.
        home_re = re.compile(r"/home/[A-Za-z0-9_.-]+/")
        for rel in ("apps/maux/woz_hgr.h", "apps/maux/hgrtest.c",
                    "apps/maux/woz_hgr_host_test.c",
                    "scripts/host-tests.d/test-a2-A2-4285-native-hgr.py"):
            text = (ROOT / rel).read_text(errors="replace")
            if home_re.search(text):
                fail("hardcoded home path in %s" % rel)
    finally:
        shutil.rmtree(td, ignore_errors=True)

    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4285_NATIVE_HGR_HOST PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
