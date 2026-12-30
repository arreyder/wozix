#!/usr/bin/env python3
"""A2-2025 lint: stores inside an N8 aux WRITE window must be the glass.

`N8_AUX_ON`/`N8_AUX_OFF` (src/kernel/tty5.s) open the aux bank-0 write
window with RAMWRT=aux (A2-2006).  Any store to main RAM inside such a
window lands in AUX BANK 0 instead, and the later main-RAM read returns
stale bytes -- exactly the A2-2024 rejection (N8_LOAD's `sta N8_BYTE`,
VCS_N8GATH's `sta VCS_ROWBUF,x`, TT9_RRN8's `sta TT9_RBUF,x`).  Only
the `(P_PTR2),y` glass stores into $0400-$07FF are allowed; softswitch
stores ($C0xx) are harmless.  Windows that need main-RAM stores use
`N8_AUXR_ON`/`N8_AUXR_OFF` (read window, no RAMWRT).

The scan follows a `jsr` inside a window when the target label is in the
same file (TTY_FLFOLD), so register-only helpers pass.  It fails on:
  * an absolute/indirect store inside a write window that is not
    `(P_PTR2),y` and does not resolve to $C000-$C0FF;
  * an unbalanced ON/OFF pair or a nested window;
  * finding no windows at all (a vacuous pass would hide a broken path).

Usage:
    scripts/check-n8-window-stores.py [--src DIR] [--listing FILE]
    scripts/check-n8-window-stores.py --self-test
"""

import argparse
import os
import re
import sys

SRC_DEFAULT = "third_party/src/maux-patched/src/kernel"
LISTING_DEFAULT = "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"

STORE_OPS = ("sta", "stx", "sty", "stz")
GLOBAL_LABEL = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*):")
INSN = re.compile(r"^(?::[A-Za-z0-9_]+)?\s+([a-z]{3})\s+(.*)$")
SYM_EQU = re.compile(r"^\s+([A-Za-z_][A-Za-z0-9_]*)\s+=\s+\$([0-9A-Fa-f]+)\s*$")


def strip_comment(line):
    if line.lstrip().startswith(("*", ";")):
        return ""
    return line.split(";", 1)[0].rstrip()


def load_symbols(path):
    syms = {}
    with open(path, errors="replace") as fh:
        for line in fh:
            m = SYM_EQU.match(line)
            if m:
                syms[m.group(1)] = int(m.group(2), 16)
    return syms


def operand_is_allowed(operand, syms):
    op = operand.strip().lower()
    if re.fullmatch(r"\(p_ptr2\)\s*,\s*y", op):
        return True
    m = re.fullmatch(r"\$([0-9a-f]{4})", op)
    if m:
        return 0xC000 <= int(m.group(1), 16) <= 0xC0FF
    m = re.fullmatch(r"([a-z_][a-z0-9_]*)", op)
    if m and m.group(1) in syms:
        return 0xC000 <= syms[m.group(1)] <= 0xC0FF
    return False


def scan_text(text, syms, name="<text>"):
    """Return (violations, windows, stores)."""
    lines = text.splitlines()
    labels = {}
    for i, raw in enumerate(lines):
        m = GLOBAL_LABEL.match(raw)
        if m:
            labels[m.group(1)] = i

    def body_end(start):
        nxt = len(lines)
        for i in range(start + 1, len(lines)):
            if GLOBAL_LABEL.match(lines[i]):
                nxt = i
                break
        return nxt

    def scan_range(lo, hi, depth, visited):
        """Stores and nested windows in lines [lo, hi)."""
        viol, stores = [], 0
        for i in range(lo, hi):
            code = strip_comment(lines[i])
            m = INSN.match(code)
            if not m:
                continue
            op, operand = m.group(1), m.group(2)
            if op == "jsr":
                target = operand.split()[0]
                if target in ("N8_AUX_ON", "N8_AUX_OFF"):
                    viol.append("%s:%d nested window jsr %s"
                                % (name, i + 1, target))
                elif target in labels and target not in visited and depth < 3:
                    v, s = scan_range(labels[target] + 1,
                                      body_end(labels[target]),
                                      depth + 1, visited | {target})
                    viol += v
                    stores += s
            elif op in STORE_OPS:
                if operand_is_allowed(operand, syms):
                    stores += 1
                else:
                    viol.append("%s:%d %s %s" % (name, i + 1, op, operand))
        return viol, stores

    violations = []
    windows = 0
    stores = 0
    on_at = None
    for i, raw in enumerate(lines):
        code = strip_comment(raw)
        m = INSN.match(code)
        if not m or m.group(1) != "jsr":
            continue
        target = m.group(2).split()[0]
        if target == "N8_AUX_ON":
            if on_at is not None:
                violations.append("%s:%d nested N8_AUX_ON" % (name, i + 1))
            on_at = i
        elif target == "N8_AUX_OFF":
            if on_at is None:
                violations.append("%s:%d N8_AUX_OFF without ON"
                                  % (name, i + 1))
            else:
                v, s = scan_range(on_at + 1, i, 0, set())
                violations += v
                stores += s
                windows += 1
                on_at = None
    if on_at is not None:
        violations.append("%s:%d N8_AUX_ON without OFF" % (name, on_at + 1))
    return violations, windows, stores


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default=SRC_DEFAULT)
    ap.add_argument("--listing", default=LISTING_DEFAULT)
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()

    if a.self_test:
        syms = {"N8_BYTE": 0x621D, "RAMWRTAUX": 0xC005, "PAGE2ON": 0xC055}
        good = """
N8_AUX_ON
            sta   SET80STORE
            sta   PAGE2ON
            sta   RAMWRTAUX
            rts
N8_AUX_OFF
            sta   RAMWRTMAIN
            sta   PAGE2OFF
            jmp   PRC_SEL_CRBNK
W
            jsr   N8_AUX_ON
            sta   (P_PTR2),y
            jsr   N8_AUX_OFF
            rts
"""
        bad = good.replace("            sta   (P_PTR2),y",
                           "            sta   N8_BYTE")
        gv, gw, gs = scan_text(good, syms, "good")
        bv, bw, bs = scan_text(bad, syms, "bad")
        ok = (not gv and gw == 1 and gs == 1 and
              any("N8_BYTE" in v for v in bv))
        print("check-n8-window-stores self-test: %s" % ("PASS" if ok else "FAIL"))
        if not ok:
            print("  good:", gv, gw, gs)
            print("  bad:", bv, bw, bs)
        return 0 if ok else 1

    if not os.path.isdir(a.src):
        print("check-n8-window-stores: FAIL (no source dir %s)" % a.src)
        return 1
    if not os.path.isfile(a.listing):
        print("check-n8-window-stores: FAIL (no listing %s)" % a.listing)
        return 1
    syms = load_symbols(a.listing)
    files = sorted(f for f in os.listdir(a.src) if f.endswith(".s"))
    violations = []
    windows = 0
    stores = 0
    for f in files:
        text = open(os.path.join(a.src, f), errors="replace").read()
        v, w, s = scan_text(text, syms, f)
        violations += v
        windows += w
        stores += s
    if not windows:
        violations.append("no N8_AUX_ON/N8_AUX_OFF write windows found in %s"
                          % a.src)
    if violations:
        print("check-n8-window-stores: FAIL (%d)" % len(violations))
        for v in violations:
            print("  !", v)
        return 1
    print("check-n8-window-stores: PASS (%d write windows, %d glass/softswitch "
          "stores)" % (windows, stores))
    return 0


if __name__ == "__main__":
    sys.exit(main())
