#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4027: deterministic vrEmu6502/a2emu65 startup regression (HOST).

Builds this checkout's tools/a2emu65 (or uses --emu PATH for a negative
control), then runs under --lc-ram and normal ROM mode with a full
$0100-$01FF sentinel page loaded before CPU start.  Checks that:

  * no byte of the loaded page 1 is clobbered before entry, including the
    proc helper range $01C0-$01CF;
  * A/X/Y/SP/P start at the deterministic reset state A=X=Y=0, SP=$FD,
    P=$34 across MALLOC_PERTURB_ values (0, 202, 53, 85, 170, 255);
  * a first instruction with a side effect executes exactly once (no
    pre-SetPC stray instruction at the reset vector).
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
STATUS_RE = re.compile(
    r"^HALT=BRK cycles=(\d+) PC=\$([0-9A-F]{4}) A=\$([0-9A-F]{2}) "
    r"X=\$([0-9A-F]{2}) Y=\$([0-9A-F]{2}) SP=\$([0-9A-F]{2}) "
    r"P=\$([0-9A-F]{2})\b", re.M)
DUMP_RE = re.compile(r"^main:\$0100:((?: [0-9A-F]{2})+)$", re.M)
# glibc fills freed chunks with the raw value and new allocations with
# value ^ 0xff: 202 (0xCA) exercises freed-buffer reuse, 53 (0x35 ^ 0xff =
# 0xCA) forces a pre-fix sp0=$CA and the exact $01C8-$01CA clobber; 85/170/
# 255 cover 0x55/0xAA/0xFF allocation fills.
PERTURBS = (0, 202, 53, 85, 170, 255)
EXPECTED_REGS = ("00", "00", "00", "FD", "34")


def build_emu(tmp):
    out = tmp / "a2emu65"
    cmd = [
        os.environ.get("CC", "cc"), "-O2", "-g0", "-std=gnu99",
        "-Wall", "-Wextra", "-frandom-seed=a2emu65", "-Werror",
        str(ROOT / "tools/a2emu65.c"),
        str(ROOT / "tools/vendor/vrEmu6502/src/vrEmu6502.c"),
        "-lz", "-o", str(out),
    ]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("A2-4027: a2emu65 build failed:\n" + r.stderr[-2000:])
    return out


def run_emu(emu, args, perturb):
    env = dict(os.environ)
    env["MALLOC_PERTURB_"] = str(perturb)
    env["LC_ALL"] = "C"
    return subprocess.run([str(emu)] + args, env=env, capture_output=True,
                          text=True, timeout=30)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emu", help="prebuilt/negative-control a2emu65 binary")
    args = ap.parse_args()
    fails = []
    checks = 0

    def check(ok, name, detail=""):
        nonlocal checks
        checks += 1
        if ok:
            print(f"PASS  {name}")
        else:
            msg = f"FAIL  {name}" + (f"   [{detail}]" if detail else "")
            print(msg)
            fails.append(msg)

    with tempfile.TemporaryDirectory(prefix="a2-4027-") as td:
        tmp = Path(td)
        emu = Path(args.emu).resolve() if args.emu else build_emu(tmp)
        check(emu.is_file() and os.access(emu, os.X_OK),
              "a2emu65 binary available", str(emu))

        sentinel = bytes((0x5A + i) & 0xFF for i in range(256))
        page1 = tmp / "page1.bin"
        page1.write_bytes(sentinel)
        entry = tmp / "entry-brk.bin"
        entry.write_bytes(b"\x00")
        inc = tmp / "inc-brk.bin"
        inc.write_bytes(bytes.fromhex("ee 00 03 00"))  # INC $0300; BRK

        for mode, extra in (("lc-ram", ["--lc-ram"]), ("rom", [])):
            for mp in PERTURBS:
                cmd = extra + [
                    "--load", f"main:0x0100:{page1}",
                    "--load", f"main:0x4000:{entry}",
                    "--pc", "0x4000", "--max-cycles", "1",
                    "--dump", "main:0x0100:256",
                ]
                r = run_emu(emu, cmd, mp)
                out = r.stdout
                m = STATUS_RE.search(out)
                d = DUMP_RE.search(out)
                tag = f"{mode} MALLOC_PERTURB_={mp}"
                check(r.returncode == 0 and bool(m) and bool(d),
                      f"{tag}: status and page-1 dump present",
                      r.stderr.strip() or out[:200])
                if not (m and d):
                    continue
                cycles, pc, a, x, y, sp, p = m.groups()
                check(cycles == "0" and pc == "4000",
                      f"{tag}: entry halted before executing BRK",
                      f"cycles={cycles} PC=${pc}")
                check((a, x, y, sp, p) == EXPECTED_REGS,
                      f"{tag}: deterministic reset registers",
                      f"A=${a} X=${x} Y=${y} SP=${sp} P=${p}")
                got = bytes.fromhex(d.group(1))
                changed = [0x0100 + i for i in range(256)
                           if i >= len(got) or got[i] != sentinel[i]]
                check(not changed,
                      f"{tag}: loaded page 1 untouched before entry",
                      "clobbered " + ",".join(f"${a:04X}" for a in changed[:8]))
                helper_ok = got[0xC0:0xD0] == sentinel[0xC0:0xD0]
                check(helper_ok, f"{tag}: $01C0-$01CF sentinel bytes intact")

        # A real first instruction must run exactly once, not once pre-SetPC
        # and again after SetPC.  Check both default ROM and --lc-ram entry.
        for mode, extra in (("lc-ram", ["--lc-ram"]), ("rom", [])):
            cmd = extra + [
                "--load", f"main:0x4000:{inc}",
                "--pc", "0x4000", "--max-cycles", "100",
                "--dump", "main:0x0300:1",
            ]
            r = run_emu(emu, cmd, 202)
            m = STATUS_RE.search(r.stdout)
            dump = re.search(r"^main:\$0300: ([0-9A-F]{2})$", r.stdout, re.M)
            ok = (r.returncode == 0 and m and dump and
                  m.group(1) == "6" and m.group(2) == "4003" and
                  dump.group(1) == "01")
            check(ok, f"{mode}: first instruction executes once",
                  (r.stdout + r.stderr).strip()[:240])

    if fails:
        print(f"A2-4027 startup regression: FAIL ({len(fails)} of {checks})")
        return 1
    print(f"A2-4027 startup regression: PASS ({checks} checks)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
