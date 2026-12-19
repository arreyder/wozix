#!/usr/bin/env python3
"""gh19_digest.py -- A2-1897 three-way held-out-trace digest.

Reads the three GH19 Phase-6 leg logs and reduces them to one canonical
tuple, mirroring the GH18 Phase-5 "host model == guest == RTL" digest
approach:

  HOST     test/test_proactive_trace_parity.c   (C model via the SDK
           port decode path)
  EMU      test/test_proactive_sdk_emu.c trace  (real 65C02 SDK object
           code on vrEmu6502 with the model card)
  RTL-sim  rtl/tb_a2fpga_proactive_tput.v        (the real RTL on the
           same held-out tape)

Only the fields every tier really produces take part in the three-way
comparison: the stream CRC and the drop count.  The per-tier extras
(hits/moved/fifo/status/magic for HOST+EMU, req/adv/eq for RTL) are
printed as labels, not folded into the digest.

usage: gh19_digest.py --host LOG --emu LOG --rtl LOG
       [--a2emu65 DUMPLOG --model-absent LOG]
exit: 0 three-way MATCH, 1 mismatch, 2 unreadable input.
"""
import argparse
import hashlib
import re
import sys

PAIR_RE = re.compile(r"([a-z_]+)=([0-9a-fA-F]+)/([0-9a-fA-F]+)")
SOLO_RE = re.compile(r"([a-z_]+)=([0-9a-fA-F]+)(?=\s|,|$)")
CRC_RE = re.compile(r"crc=([0-9a-fA-F]{8})")
DROPS_RE = re.compile(r"drops=(\d+)")
REQ_RE = re.compile(r"\breq=(\d+)")
ADV_RE = re.compile(r"\badv=(\d+)")
EQ_RE = re.compile(r"\beq=(\d)")


def read(path):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return f.read()


def fields(text):
    """Every name=value that appears either as name=a/b or as name=a."""
    out = {}
    for name, a, _b in PAIR_RE.findall(text):
        out.setdefault(name, a)
    for name, a in SOLO_RE.findall(text):
        out.setdefault(name, a)
    return out


def digest(common):
    canon = "gh19-heldout|" + "|".join("%s=%s" % kv for kv in common)
    return hashlib.sha256(canon.encode("ascii")).hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", required=True)
    ap.add_argument("--emu", required=True)
    ap.add_argument("--rtl", required=True)
    ap.add_argument("--a2emu65", default=None)
    ap.add_argument("--model-absent", default=None)
    args = ap.parse_args()

    try:
        host = fields(read(args.host))
        emu = fields(read(args.emu))
        rtl_text = read(args.rtl)
    except OSError as exc:
        print("gh19-digest: ERROR %s" % exc, file=sys.stderr)
        return 2

    rtl = {}
    m = CRC_RE.search(rtl_text)
    if m:
        rtl["crc"] = m.group(1).lower()
    m = DROPS_RE.search(rtl_text)
    if m:
        rtl["drops"] = m.group(1)
    for key, rx in (("req", REQ_RE), ("adv", ADV_RE), ("eq", EQ_RE)):
        m = rx.search(rtl_text)
        if m:
            rtl[key] = m.group(1)

    def show(label, f, extra):
        parts = []
        if "crc" in f:
            parts.append("crc=%s" % f["crc"].lower())
        if "drops" in f:
            parts.append("drops=%s" % f["drops"])
        for name in extra:
            if name in f:
                parts.append("%s=%s" % (name, f[name]))
        print("gh19-digest: %-4s %s" % (label, " ".join(parts)))

    show("HOST", host, ("moved", "hits", "fifo", "status"))
    show("EMU", emu, ("moved", "hits", "fifo", "status", "magic"))
    show("RTL", rtl, ("req", "adv", "eq"))

    missing = [n for n in ("crc", "drops") if n not in host or
               n not in emu or n not in rtl]
    if missing:
        print("gh19-digest: FAIL (fields missing from a tier: %s)"
              % ", ".join(missing))
        return 1

    common = (("crc", host["crc"].lower()), ("drops", host["drops"]))
    agree = (host["crc"].lower() == emu["crc"].lower() == rtl["crc"].lower()
             and host["drops"] == emu["drops"] == rtl["drops"])
    print("gh19-digest: COMMON crc=%s drops=%s digest=%s three-way=%s"
          % (common[0][1], common[1][1], digest(common),
             "MATCH" if agree else "MISMATCH"))

    if args.a2emu65 and args.model_absent:
        try:
            dump = read(args.a2emu65)
            model = read(args.model_absent)
        except OSError as exc:
            print("gh19-digest: a2emu65 leg ERROR %s" % exc, file=sys.stderr)
            return 2
        m = re.search(r"main:\$0300:\s+([0-9a-fA-F ]+)", dump)
        mcrc = None
        mmagic = None
        if m:
            bb = [int(x, 16) for x in m.group(1).split()]
            if len(bb) >= 0x10:
                mcrc = "%02x%02x%02x%02x" % (bb[3], bb[2], bb[1], bb[0])
                mmagic = bb[0x0F]
        m = CRC_RE.search(model)
        ecrc = m.group(1).lower() if m else None
        emagic = re.search(r"magic=([0-9a-fA-F]{2})", model)
        emagic = emagic.group(1).lower() if emagic else None
        agree65 = (mcrc is not None and mcrc == ecrc and
                   mmagic is not None and emagic is not None and
                   "%02x" % mmagic == emagic)
        print("gh19-digest: EMU-a2emu65 crc=%s magic=%s (model absent "
              "crc=%s magic=%s) fallback=%s"
              % (mcrc, "%02x" % mmagic if mmagic is not None else "??",
                 ecrc, emagic, "MATCH" if agree65 else "MISMATCH"))
    return 0 if agree else 1


if __name__ == "__main__":
    sys.exit(main())
