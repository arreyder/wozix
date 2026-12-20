#!/usr/bin/env python3
"""A2-2010: a2emu65 gate for the crtblank modifier-key wake logic.

Compiles the exact shipped core (apps/maux/crtblank_core.h) for 65C02
with cc65, runs it in a2emu65, and asserts the result bytes at $0200:

  [0]=decode(rest)=0  [1]=decode(all pressed)=7  [2]=resting wake=0
  [3..5]=Shift/Open/Closed press wakes on the 2nd (debounced) poll
  [6]=held-at-entry baseline wake=0  [7]=release wake=0
  [8]=re-press 1st poll=0  [9]=re-press 2nd poll=1  [10]=0xA5 sentinel

Usage: scripts/check-crtblank-modemu.py   (SKIP exit 0 without cc65/a2emu65)
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CL65 = os.path.join(ROOT, "toolchains/.install/cc65/bin/cl65")
EMU = os.environ.get('A2EMU65', '~/wozix/tools/a2emu65')
if not os.path.exists(EMU):
    EMU = shutil.which("a2emu65") or EMU

EXPECTED = [0x00, 0x07, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0xA5]

GUEST_C = r"""
#include "crtblank_core.h"
static volatile unsigned char *RES = (volatile unsigned char *)0x0200;
int main(void)
{
    struct cb_modwatch w;
    int i, k, woke, a, b, c;
    unsigned char idx;
    static const unsigned char mods[3] = { CB_MOD_SHIFT, CB_MOD_OPEN, CB_MOD_CLOSED };
    idx = 0;
    RES[idx++] = cb_mod_pressed(0, 0, 0x80);
    RES[idx++] = cb_mod_pressed(0x80, 0x80, 0x00);
    w.seeded = 0; w.armed = 0; w.cand = 0; w.count = 0;
    woke = 0;
    for (i = 0; i < 20; ++i)
        woke |= cb_modwatch_update(&w, 0);
    RES[idx++] = (unsigned char)woke;
    for (k = 0; k < 3; ++k) {
        w.seeded = 0;
        a = cb_modwatch_update(&w, 0);
        b = cb_modwatch_update(&w, mods[k]);
        c = cb_modwatch_update(&w, mods[k]);
        RES[idx++] = (a == 0 && b == 0 && c == 1) ? 1 : 0;
    }
    w.seeded = 0;
    woke = 0;
    for (i = 0; i < 5; ++i)
        woke |= cb_modwatch_update(&w, CB_MOD_ALL);
    RES[idx++] = (unsigned char)woke;
    RES[idx++] = cb_modwatch_update(&w, 0);
    a = cb_modwatch_update(&w, CB_MOD_OPEN);
    b = cb_modwatch_update(&w, CB_MOD_OPEN);
    RES[idx++] = (unsigned char)a;
    RES[idx++] = (unsigned char)b;
    RES[idx++] = 0xA5;
    return 0;
}
"""


def main():
    if not (os.path.exists(CL65) and os.path.exists(EMU)):
        print("check-crtblank-modemu: SKIP (cc65 or a2emu65 not found)")
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        src = os.path.join(tmp, "guest.c")
        binf = os.path.join(tmp, "guest.bin")
        open(src, "w").write(GUEST_C)
        r = subprocess.run(
            [CL65, "-t", "none", "--cpu", "65C02", "-Oirs",
             "-I", os.path.join(ROOT, "apps/maux"),
             "--start-addr", "0x0800", "-o", binf, src],
            capture_output=True, text=True, timeout=120)
        if r.returncode or not os.path.exists(binf):
            print("check-crtblank-modemu: FAIL cc65 build\n" + r.stderr[-2000:])
            return 1
        r = subprocess.run(
            [EMU, "--load", f"main:0x0800:{binf}", "--pc", "0x0800",
             "--max-cycles", "2000000", "--dump", "main:0x0200:16"],
            capture_output=True, text=True, timeout=60)
        m = re.search(r"(?m)^main:\$0200:((?: [0-9A-F]{2})+)", r.stdout)
        if not m:
            print("check-crtblank-modemu: FAIL no dump\n" + (r.stdout + r.stderr)[-2000:])
            return 1
        got = [int(x, 16) for x in m.group(1).split()]
        print(f"check-crtblank-modemu: result bytes {got}")
        if got[:len(EXPECTED)] != EXPECTED:
            print(f"check-crtblank-modemu: FAIL expected {EXPECTED}")
            return 1
    print("check-crtblank-modemu: PASS (resting asleep, each modifier wakes, "
          "held-at-entry baseline safe)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
