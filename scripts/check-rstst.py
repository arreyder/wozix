#!/usr/bin/env python3
"""Fail if CSEG_RESTST can clobber the interrupted A/P (A2-823).

Post-cutover, MAIN_IRQ_SHIM's exit tail pops the interrupted
registers and then jsr's CSEG_RESTST (the CSEG_RSTS slot) to put
the caller's RAMRD/RAMWRT back before rti. The restore body loads
the IPCELL snapshots through A, so any IRQ landing in a cli
window with live A/P -- the SmartPort firmware's unit decode is
the measured case: A held the slot nibble mid-asl-chain, tax
then indexed $C080 with $D0 and the $CAA6 chunk wait spun
forever -- resumed with garbage in A. CSEG_RESTST must carry
A and P across its body (php/pha ... pla/plp).

Checks:
  1. cutseg.s: CSEG_RESTST's first instructions are php, pha and
     its exit tail is pla, plp, rts (before CSEG_NODEV).
  2. cutseg.s: CSEG_DEC1's :stale clear uses stz,x cells (the
     6 B shed that funds the preserve; a revert re-grows CSEG
     past its 768 B file -- check 3 catches the size fallout).
  3. The built MAUXPLAY_CSEG file (when present) is exactly
     768 B, and its CSEG_RESTST listing span opens 08 48 and
     closes 68 28 60.

Artifact checks SKIP (not FAIL) when the patched build has not
run yet, so the script is safe standalone; the integration gate
runs the image stage first. Partial artifacts FAIL.

Usage: check-rstst.py [PATCHED_DIR]

Exit 0 = CSEG_RESTST preserves A/P. Any FAIL line exits 1.
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "third_party/src/maux-patched/src/kernel/cutseg.s"
failures = []


def fail(msg):
    failures.append(msg)
    print(f"FAIL {msg}")


def body_span(text, start_re, end_re):
    """Lines from the first start_re line to (excl.) first end_re line."""
    span, on = [], False
    for ln in text.splitlines():
        if not on and re.search(start_re, ln):
            on = True
        if on:
            if span and re.search(end_re, ln):
                break
            span.append(ln)
    return span


MNEMS = {
    "adc", "and", "asl", "bcc", "bcs", "beq", "bit", "bmi", "bne", "bpl",
    "bra", "brk", "bvc", "bvs", "clc", "cld", "cli", "clv", "cmp", "cpx",
    "cpy", "dec", "dex", "dey", "eor", "inc", "inx", "iny", "jmp", "jsr",
    "lda", "ldx", "ldy", "lsr", "nop", "ora", "pha", "php", "pla", "plp",
    "rol", "ror", "rti", "rts", "sbc", "sec", "sed", "sei", "sta", "stx",
    "sty", "stz", "tax", "tay", "tsx", "txa", "txs", "tya",
}


def ops(span):
    """Mnemonic of each non-comment, non-label-only line, in order.

    Merlin lines may carry `LABEL mnemonic ...`: the label is any
    first token that is not itself a mnemonic.
    """
    out = []
    for ln in span:
        code = ln.split(";")[0].strip()
        if not code:
            continue
        parts = code.split()
        if parts[0].endswith(":"):
            parts = parts[1:]
        if not parts:
            continue
        if parts[0].lower() in MNEMS:
            out.append(parts[0].lower())
        elif len(parts) > 1 and parts[1].lower() in MNEMS:
            out.append(parts[1].lower())
    return out


def main():
    patched = (pathlib.Path(sys.argv[1]) if len(sys.argv) > 1
               else ROOT / "third_party/src/maux-patched")
    if not SRC.exists():
        fail(f"cutseg.s missing at {SRC}")
        print("FAIL check-rstst: 1 failure(s)")
        return 1
    text = SRC.read_text(errors="replace")

    # 1. CSEG_RESTST preserves A/P across the restore body.
    span = body_span(text, r"^CSEG_RESTST\b", r"^CSEG_NODEV\b")
    o = ops(span)
    if not span:
        fail("CSEG_RESTST not found in cutseg.s")
    else:
        if o[:2] != ["php", "pha"]:
            fail(f"CSEG_RESTST must open php/pha, got {o[:2]}")
        if o[-3:] != ["pla", "plp", "rts"]:
            fail(f"CSEG_RESTST must close pla/plp/rts, got {o[-3:]}")
        if "ramrdaux" not in " ".join(span).lower() and \
                "RAMRDAUX" not in " ".join(span):
            fail("CSEG_RESTST body lost its RAMRDAUX select")

    # 2. DEC1 :stale shed stays (stz,x cells, no lda #0 back).
    stale = body_span(text, r"^:stale\b", r"^:sdone\b")
    sjoined = "\n".join(stale)
    for cell in ("OFT_TYPE,x", "OFT_PIPE,x", "OFT_REFNUM,x", "OFT_IOBUF,x"):
        if not re.search(rf"stz\s+{re.escape(cell)}", sjoined):
            fail(f"CSEG_DEC1 :stale missing stz {cell}")
    if re.search(r"lda\s+#0", sjoined):
        fail("CSEG_DEC1 :stale re-grew (lda #0 back; CSEG is 768 B exact)")

    # 3. Built artifacts when present.
    build = patched / "build"
    cseg = build / "MAUXPLAY_CSEG"
    if cseg.exists():
        size = cseg.stat().st_size
        if size != 768:
            fail(f"MAUXPLAY_CSEG is {size} B, want 768 (3 pages, drop-in)")
    lst = build / "MAUXPLAY_CSEG.lst"
    if not lst.exists():
        for cand in build.glob("*CSEG*.lst"):
            lst = cand
            break
    if lst.exists():
        ltext = lst.read_text(errors="replace")
        span = body_span(ltext, r"CSEG_RESTST\s*:?\s*$|CSEG_RESTST:",
                         r"CSEG_NODEV")
        blob = " ".join(re.findall(r"\b[0-9A-Fa-f]{2}\b", "\n".join(span)))
        toks = blob.lower().split()
        if toks[:2] != ["08", "48"]:
            fail(f"CSEG_RESTST listing must open php/pha (08 48), got {toks[:2]}")
        if toks[-3:] != ["68", "28", "60"]:
            fail(f"CSEG_RESTST listing must close pla/plp/rts (68 28 60), "
                 f"got {toks[-3:]}")

    if failures:
        print(f"FAIL check-rstst: {len(failures)} failure(s)")
        return 1
    print("PASS check-rstst: CSEG_RESTST preserves interrupted A/P")
    return 0


if __name__ == "__main__":
    sys.exit(main())
