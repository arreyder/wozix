#!/usr/bin/env python3
"""A2-4331: host + 65C02 native DHGR reference renderer qualification.

Runs (host only, 0 MAME/Docker/hardware):
  1. GCC ASan/UBSan host oracle apps/maux/woz_dhgr_host_test.c:
     - 560x192 mono mapping at every boundary + OOB rejection
     - 140x192 16-colour mapping for all 16 colours x all 4 x%4 phases
     - exact 192-row bar Main/Aux-0 bytes vs dhgr.s/dhgrcolour.go canonical order
     - zero writes to 512 Main + 512 Aux-0 holes across all modes and
       32-frame cube + torus32 rotations
     - fail-closed EOPNOTSUPP / zero hardware switch writes without kernel cap
  2. Canonical 16-colour table check against cmd/a2test/dhgrcolour.go.
  3. Host dhgrdemo CLI: fail-closed rc=3 EOPNOTSUPP without --sim-buf;
     --sim-buf --verify for mono-pattern, color16-bars, cube 32, torus32 32.
  4. 65C02 build (mos-maux-clang -Oz), check-tool-stack headroom, and
     check-65c02-code.py --strict-advisories 0 failures / 0 warnings.
  5. Real 65C02 a2emu65 --video-mmu harness: writes the exact 560x192 mono
     alternating pattern into Main + Aux-0 page 1 via the canonical switches;
     dumps both 8192-byte banks and compares bit-for-bit with the host C oracle
     (also asserts all 512+512 holes stay zero and the post-halt restored
     switch state TEXT=1, HIRES=0, MIX=0, PAGE2=0, 80STORE=0, AN3HIGH=1).
  6. Follow-up before promoting /bin/dhgrdemo into the workstation image or
     /etc/bin-manifest.txt: execute the compiled 65C02 dhgrdemo.bin
     (`--sim-buf --verify` and fail-closed capability probe) under a Wozix
     65C02 simulator. This unshipped PR1 reference layer intentionally stays
     HOST + a2emu65 only.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
GCC = os.environ.get("CC", "gcc")
MAKE = os.environ.get("MAKE", "make")
JOBS = os.environ.get("A2_MAKE_JOBS", "4")


def run(cmd, cwd=None, env=None, timeout=600, text=True):
    return subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                          env=env, capture_output=True, text=text, timeout=timeout)


class Asm:
    def __init__(self, origin):
        self.origin = origin
        self.code = bytearray()
        self.labels = {}
        self.fixups = []

    def here(self):
        return self.origin + len(self.code)

    def label(self, name):
        if name in self.labels:
            raise ValueError("dup label " + name)
        self.labels[name] = self.here()

    def emit(self, *vals):
        for v in vals:
            self.code.append(v & 0xFF)

    def b(self, op, target):
        self.fixups.append((len(self.code), op, target))
        self.emit(op, 0)

    def sei(self): self.emit(0x78)
    def clc(self): self.emit(0x18)
    def iny(self): self.emit(0xC8)
    def lda_imm(self, v): self.emit(0xA9, v)
    def ldy_imm(self, v): self.emit(0xA0, v)
    def cpy_imm(self, v): self.emit(0xC0, v)
    def and_imm(self, v): self.emit(0x29, v)
    def eor_imm(self, v): self.emit(0x49, v)
    def adc_imm(self, v): self.emit(0x69, v)
    def cmp_imm(self, v): self.emit(0xC9, v)
    def lda_abs(self, a): self.emit(0xAD, a & 0xFF, a >> 8)
    def ldx_abs(self, a): self.emit(0xAE, a & 0xFF, a >> 8)
    def sta_abs(self, a): self.emit(0x8D, a & 0xFF, a >> 8)
    def inc_abs(self, a): self.emit(0xEE, a & 0xFF, a >> 8)
    def lda_abs_x(self, a): self.emit(0xBD, a & 0xFF, a >> 8)
    def sta_ind_y(self, zp): self.emit(0x91, zp)
    def jmp(self, a): self.emit(0x4C, a & 0xFF, a >> 8)
    def bne(self, t): self.b(0xD0, t)
    def beq(self, t): self.b(0xF0, t)
    def bra(self, t): self.b(0x80, t)

    def assemble(self):
        for pos, op, target in self.fixups:
            if target not in self.labels:
                raise ValueError("undefined " + target)
            delta = self.labels[target] - (self.origin + pos + 2)
            if not -128 <= delta <= 127:
                raise ValueError("branch range " + target)
            self.code[pos + 1] = delta & 0xFF
        return bytes(self.code)


def row_off(y):
    return ((y & 7) << 10) | (((y >> 3) & 7) << 7) | ((y >> 6) * 40)


def build_harness():
    a = Asm(0x4000)
    clr80, set80 = 0xC000, 0xC001
    col80 = 0xC00D
    txtclr = 0xC050
    txtset = 0xC051
    mixclr = 0xC052
    p2off, p2on = 0xC054, 0xC055
    hireson, hiresoff = 0xC057, 0xC056
    an3dhgr, an3hgr = 0xC05E, 0xC05F
    banksel = 0xC073
    ptr_lo, ptr_hi, row, val, col = 0x10, 0x11, 0x12, 0x13, 0x14
    rows_lo, rows_hi = 0x5000, 0x50C0
    a.label("start")
    a.sei()
    a.lda_imm(0); a.sta_abs(banksel)
    a.sta_abs(p2off); a.sta_abs(clr80)
    a.sta_abs(hireson); a.sta_abs(col80); a.sta_abs(an3dhgr)
    a.sta_abs(txtclr); a.sta_abs(mixclr)
    # Aux-0 page 1 writes: $C073=0, 80STORE=1, PAGE2=1 (HIRES=1)
    a.lda_imm(0); a.sta_abs(banksel)
    a.lda_imm(1); a.sta_abs(set80); a.sta_abs(p2on)
    a.lda_imm(0); a.sta_abs(row)
    a.label("aux_row")
    a.ldx_abs(row)
    a.lda_abs_x(rows_lo); a.sta_abs(ptr_lo)
    a.lda_abs_x(rows_hi); a.clc(); a.adc_imm(0x20); a.sta_abs(ptr_hi)
    a.lda_abs(row); a.and_imm(1); a.beq("aux_even")
    a.lda_imm(0x2A); a.bra("aux_val")
    a.label("aux_even"); a.lda_imm(0x55)
    a.label("aux_val"); a.sta_abs(val)
    a.ldy_imm(0)
    a.label("aux_col")
    a.lda_abs(val); a.sta_ind_y(ptr_lo)
    a.eor_imm(0x7F); a.sta_abs(val)
    a.iny(); a.cpy_imm(40); a.bne("aux_col")
    a.inc_abs(row); a.lda_abs(row); a.cmp_imm(192); a.bne("aux_row")
    # Main page 1 writes: PAGE2OFF first, then CLR80STORE
    a.lda_imm(0); a.sta_abs(p2off); a.sta_abs(clr80); a.sta_abs(row)
    a.label("main_row")
    a.ldx_abs(row)
    a.lda_abs_x(rows_lo); a.sta_abs(ptr_lo)
    a.lda_abs_x(rows_hi); a.clc(); a.adc_imm(0x20); a.sta_abs(ptr_hi)
    a.lda_abs(row); a.and_imm(1); a.beq("main_even")
    a.lda_imm(0x55); a.bra("main_val")
    a.label("main_even"); a.lda_imm(0x2A)
    a.label("main_val"); a.sta_abs(val)
    a.ldy_imm(0)
    a.label("main_col")
    a.lda_abs(val); a.sta_ind_y(ptr_lo)
    a.eor_imm(0x7F); a.sta_abs(val)
    a.iny(); a.cpy_imm(40); a.bne("main_col")
    a.inc_abs(row); a.lda_abs(row); a.cmp_imm(192); a.bne("main_row")
    # canonical text restore
    a.lda_imm(0); a.sta_abs(p2off); a.sta_abs(clr80); a.sta_abs(an3hgr)
    a.sta_abs(hiresoff); a.lda_imm(1); a.sta_abs(txtset); a.sta_abs(mixclr)
    a.lda_imm(7); a.sta_abs(banksel)
    a.label("halt"); a.jmp(a.here())
    code = a.assemble()
    rows = bytes([row_off(y) & 0xFF for y in range(192)]) + \
           bytes([row_off(y) >> 8 for y in range(192)])
    return code, rows, a.labels["halt"]


def parse_dumps(out):
    dumps = {}
    sw = {}
    halt = None
    for line in out.splitlines():
        m = re.match(r"^HALT=(\S+) cycles=(\d+) PC=\$([0-9A-Fa-f]{4})", line)
        if m:
            halt = (m.group(1), int(m.group(2)), m.group(3))
            continue
        if line.startswith("VIDEO_MMU="):
            for tok in line.split():
                k, v = tok.split("=", 1)
                sw[k] = int(v[1:], 16) if v.startswith("$") else int(v)
            continue
        m = re.match(r"^([a-z0-9]+):\$([0-9A-Fa-f]{4}):((?: [0-9A-Fa-f]{2})+)", line)
        if m:
            dumps[(m.group(1), int(m.group(2), 16))] = bytes.fromhex(m.group(3))
    return halt, sw, dumps


def main():
    fails = []
    td = Path(tempfile.mkdtemp(prefix="a2-4331-native-dhgr-"))

    def fail(msg):
        fails.append(msg)
        print("FAIL:", msg)

    try:
        # 1. Host ASan/UBSan oracle
        host_test = td / "woz_dhgr_host_test"
        c = run([GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-I", ROOT / "apps/maux", ROOT / "apps/maux/woz_dhgr_host_test.c",
                 "-lm", "-o", host_test], cwd=ROOT)
        if c.returncode != 0:
            fail("host oracle compile\n" + c.stderr[-3000:])
        else:
            r = run([host_test], cwd=ROOT)
            if r.returncode != 0 or "WOZ_DHGR_HOST PASS" not in r.stdout:
                fail("host oracle run rc=%d\n%s\n%s" % (r.returncode, r.stdout[-2000:], r.stderr[-2000:]))
            else:
                print("host oracle:", r.stdout.strip().splitlines()[-1])

        # 2. Colour table vs cmd/a2test/dhgrcolour.go
        go = (ROOT / "cmd/a2test/dhgrcolour.go").read_text()
        names = re.findall(r'\{"([a-z0-9 ]+)",\s*\d+,\s*\d+,\s*\d+\}', go)
        want_names = ["black", "magenta", "brown", "orange", "dark green", "grey",
                      "green", "yellow", "dark blue", "violet", "grey", "pink",
                      "med blue", "light blue", "aqua", "white"]
        if names != want_names:
            fail("dhgrcolour.go canonical order mismatch: %r" % (names,))
        else:
            print("dhgrcolour.go table: 16 canonical colours matched")

        # 3. Host dhgrdemo CLI
        host_cli = td / "dhgrdemo_host"
        c = run([GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                 "-I", ROOT / "apps/maux", ROOT / "apps/maux/dhgrdemo.c",
                 "-lm", "-o", host_cli], cwd=ROOT)
        if c.returncode != 0:
            fail("host dhgrdemo compile\n" + c.stderr[-3000:])
            host_cli = None
        else:
            env = os.environ.copy(); env.pop("WOZ_DHGR_PROFILE1", None)
            r = run([host_cli, "--mode", "mono-pattern", "--verify"], cwd=ROOT, env=env)
            if r.returncode != 3 or "EOPNOTSUPP" not in (r.stdout + r.stderr):
                fail("host fail-closed rc=%d out=%r" % (r.returncode, r.stdout + r.stderr))
            else:
                print("host fail-closed PASS: rc=3 EOPNOTSUPP")
            host_outputs = {}
            for args in (["mono-pattern", "1"], ["color16-bars", "1"],
                         ["cube", "32"], ["torus32", "32"]):
                cmd = [host_cli, "--sim-buf", "--verify", "--mode", args[0],
                       "--frames", args[1]]
                r = run(cmd, cwd=ROOT)
                if r.returncode != 0:
                    fail("host %s rc=%d\n%s" % (args, r.returncode, r.stdout[-1000:] + r.stderr[-1000:]))
                    continue
                if ("DHGRDEMO_VERIFY mode=%s frames=%s" % (args[0], args[1])) not in r.stdout:
                    fail("host %s missing verify line" % (args,))
                if "holes=ok" not in r.stdout:
                    fail("host %s holes not ok" % (args,))
                host_outputs[args[0]] = r.stdout
                print("host %s frames=%s PASS (%d frame lines)" %
                      (args[0], args[1], len(re.findall(r"^DHGRDEMO_FRAME", r.stdout, re.M))))

        # 4. 65C02 build + static gates
        target = ROOT / "build/bin/maux-llvm/dhgrdemo.bin"
        env = os.environ.copy(); env["A2_MAKE_JOBS"] = JOBS
        m = run([MAKE, "-j" + str(JOBS), str(target)], cwd=ROOT, env=env, timeout=1200)
        if m.returncode != 0:
            fail("make dhgrdemo.bin\n" + m.stderr[-2000:] + m.stdout[-2000:])
        binp = target
        elf = target.with_suffix(target.suffix + ".elf")
        if not binp.is_file() or not elf.is_file():
            fail("dhgrdemo.bin/.elf missing")
        else:
            print("65C02 binary: %s bytes, ELF %s bytes" % (binp.stat().st_size, elf.stat().st_size))
            s = run(["python3", "-I", "-B", ROOT / "scripts/check-tool-stack.py", elf], cwd=ROOT)
            if s.returncode != 0 or "PASS" not in s.stdout:
                fail("check-tool-stack\n" + s.stdout[-2000:] + s.stderr[-2000:])
            else:
                last = s.stdout.strip().splitlines()
                print("check-tool-stack:", " | ".join(last[-2:]))
                mroom = re.search(r"in room (\d+),\s*(\d+) to spare", s.stdout)
                if mroom:
                    print("stack room=%s spare=%s (BE00 ceiling room)" % (mroom.group(1), mroom.group(2)))
            manifest = td / "dhgrdemo-manifest.json"
            manifest.write_text(json.dumps([{
                "name": "LLVM-MOS dhgrdemo", "format": "elf", "origin": "0x0800",
                "binary": str(binp), "elf": str(elf),
                "expected_helpers": ["_start", "__divsi3", "__mulsi3", "__udivsi3"]}]))
            q = run(["python3", "-I", "-B", ROOT / "scripts/check-65c02-code.py",
                     manifest, "--strict-advisories"], cwd=ROOT)
            if q.returncode != 0 or "65C02 code gate: PASS (0 failures, 0 warnings)" not in q.stdout:
                fail("check-65c02-code\n" + q.stdout[-2500:] + q.stderr[-1000:])
            else:
                ins = re.search(r"(\d+) instructions, (\d+) code bytes", q.stdout)
                print("check-65c02-code: PASS (0 failures, 0 warnings) %s" %
                      (ins.group(0) if ins else ""))

        # 5. Host oracle byte dump + 65C02 a2emu65 video-mmu plane comparison
        oracle_c = td / "oracle_dump.c"
        oracle_c.write_text(r'''#include <stdio.h>
#include "woz_dhgr.h"
static uint8_t m[WOZ_DHGR_BYTES], a[WOZ_DHGR_BYTES];
int main(int argc, char **argv) {
    woz_dhgr_t d = { m, a };
    FILE *fm, *fa;
    if (argc != 3) return 2;
    if (woz_dhgr_pattern_mono_alt(&d) != 0) return 3;
    fm = fopen(argv[1], "wb"); fa = fopen(argv[2], "wb");
    if (!fm || !fa) return 4;
    fwrite(m, 1, sizeof(m), fm); fwrite(a, 1, sizeof(a), fa);
    fclose(fm); fclose(fa);
    return 0;
}
''')
        oracle_bin = td / "oracle_dump"
        c = run([GCC, "-std=gnu99", "-Wall", "-Wextra", "-Werror", "-O1",
                 "-I", ROOT / "apps/maux", oracle_c, "-lm", "-o", oracle_bin], cwd=ROOT)
        if c.returncode != 0:
            fail("oracle_dump compile\n" + c.stderr[-2000:])
        else:
            hm, ha = td / "oracle_main.bin", td / "oracle_aux.bin"
            r = run([oracle_bin, hm, ha], cwd=ROOT)
            if r.returncode != 0:
                fail("oracle_dump run rc=%d" % r.returncode)
            else:
                hm_b, ha_b = hm.read_bytes(), ha.read_bytes()
                if len(hm_b) != 8192 or len(ha_b) != 8192:
                    fail("oracle dump size %d/%d" % (len(hm_b), len(ha_b)))
                else:
                    # holes zero in oracle (512 per bank at 0x78..0x7F of each 128 B block)
                    for blk in range(64):
                        off = blk * 0x80 + 0x78
                        if hm_b[off:off + 8] != b"\0" * 8 or ha_b[off:off + 8] != b"\0" * 8:
                            fail("oracle hole nonzero block=%d" % blk)
                    # build a2emu65 / run harness
                    emu_ws = ROOT / "tools/a2emu65"
                    if not emu_ws.is_file():
                        mr = run([MAKE, "-C", "tools", "-j" + str(JOBS), "a2emu65"],
                                 cwd=ROOT, env=env, timeout=1200)
                        if mr.returncode != 0:
                            fail("make a2emu65\n" + mr.stderr[-2000:] + mr.stdout[-2000:])
                    emu = emu_ws if emu_ws.is_file() else None
                    if emu is None:
                        fail("a2emu65 missing")
                    else:
                        code, rows, halt = build_harness()
                        cf, rf = td / "harness_code.bin", td / "harness_rows.bin"
                        cf.write_bytes(code); rf.write_bytes(rows)
                        out = run([emu, "--video-mmu", "--load", "main:0x4000:" + str(cf),
                                   "--load", "main:0x5000:" + str(rf),
                                   "--pc", "0x4000", "--halt-pc", "0x%04X" % halt,
                                   "--max-cycles", "2000000", "--dump-switch-state",
                                   "--dump", "main:0x2000:0x2000",
                                   "--dump", "aux0:0x2000:0x2000"], cwd=ROOT, timeout=120)
                        if out.returncode != 0:
                            fail("a2emu65 harness rc=%d\n%s" % (out.returncode, out.stderr[-2000:]))
                        else:
                            halt_info, sw, dumps = parse_dumps(out.stdout)
                            if halt_info is None:
                                fail("a2emu65 harness no HALT line")
                            expected_sw = {
                                "TEXT": 1, "HIRES": 0, "MIX": 0,
                                "PAGE2": 0, "80STORE": 0, "AN3HIGH": 1,
                            }
                            sw_bad = {k: sw.get(k) for k, want in expected_sw.items()
                                      if sw.get(k) != want}
                            if sw_bad:
                                fail("a2emu65 post-halt switch state mismatch: got %r expected %r" %
                                     (sw_bad, expected_sw))
                            cm = dumps.get(("main", 0x2000))
                            ca = dumps.get(("aux0", 0x2000))
                            if cm != hm_b or ca != ha_b:
                                fail("a2emu65 plane dump mismatch main=%s aux=%s" %
                                     (cm == hm_b, ca == ha_b))
                            else:
                                # holes zero in guest too
                                holes_ok = True
                                for blk in range(64):
                                    off = blk * 0x80 + 0x78
                                    if cm[off:off + 8] != b"\0" * 8 or ca[off:off + 8] != b"\0" * 8:
                                        holes_ok = False
                                if not holes_ok:
                                    fail("a2emu65 guest hole bytes mutated")
                                else:
                                    print("65C02 a2emu65 --video-mmu plane compare PASS: "
                                          "Main+Aux0 8192+8192 bytes bit-exact; "
                                          "holes 512+512 zero; cycles=%s" %
                                          (halt_info[1] if halt_info else "?"))
    finally:
        shutil.rmtree(td, ignore_errors=True)

    if fails:
        print("FAIL:", "; ".join(fails))
        return 1
    print("A2-4331_NATIVE_DHGR_HOST PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
