#!/usr/bin/env python3
"""analyze-a2-2217-profile.py -- attribute a sim --profile to direct-kernel code.

The sim profile file has "context pc cycles" rows; the sim's PC sample is
the current opcode address while an instruction is in flight, so addresses
are mapped through the instruction byte ranges of the Merlin listing
(build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt).

Direct-boot additions that the hosted listing does not describe are
overlaid explicitly:
  $E000-$E0FF  build/direct/obj/copyin.lbl   (COPYIN_LC, copied to LC)
  $E100-$E1FF  build/direct/obj/bulkio.lbl   (BULK_IRQ / bulk copy page)
  $D000-$D8FF  build/direct/obj/bank1.lbl    (LC bank 1 island)

usage: analyze-a2-2217-profile.py --profile IDLE.PROF [--log RUN.LOG]
        [--json OUT.JSON] [--listing LISTING] [--obj-dir OBJ]
"""
import argparse
import bisect
import collections
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TICKS_PER_S = 60.0

MNEMONICS = set("""
adc and asl bcc bcs beq bit bmi bne bpl bra brk bvc bvs clc cld cli clv
cmp cpx cpy dec dex dey eor inc inx iny jmp jsr lda ldx ldy lsr nop ora
pha php phx phy pla plp plx ply rol ror rti rts sbc sec sed sei sta stx sty
stz tax tay trb tsb txa tsx tya tyx txs tas wai wdm da ds dfb asc equ org
put use tr on off lst page seg xc typ dsk
""".split())


def parse_lbl(path, file, prefix=""):
    """ca65 .lbl -> rows (start, end, file, local, global)."""
    syms = []
    for line in open(path, errors="replace"):
        m = re.match(r"al\s+([0-9A-Fa-f]{6})\s+(\S+)", line)
        if m:
            syms.append((int(m.group(1), 16), m.group(2)))
    syms.sort()
    glob = prefix
    rows = []
    for i, (addr, name) in enumerate(syms):
        end = syms[i + 1][0] if i + 1 < len(syms) else addr + 1
        if end <= addr:
            end = addr + 1
        base = name.lstrip(".")
        if not base.startswith("@"):
            glob = base
        rows.append((addr, end, file, base, glob))
    return rows


def parse_listing(path):
    rows = []
    curlabel = None
    curglob = None
    for line in open(path, errors="replace"):
        if "|" not in line:
            continue
        parts = line.split("|")
        if len(parts) < 8:
            continue
        m = re.search(r"\.\./kernel/([A-Za-z0-9_.-]+)", parts[1])
        if not m:
            continue
        file = os.path.basename(m.group(1))
        am = re.search(r"\b00/([0-9A-F]{4})\b", parts[6])
        if not am:
            continue
        addr = int(am.group(1), 16)
        # direct-kernel main RAM image is $2000-$BFFF; LC data overlaid below
        if not (0x2000 <= addr < 0xC000):
            continue
        # skip rows belonging to cutseg/CSEG region (hosted-only segment)
        if file == "cutseg.s" or file == "cutstage.s":
            continue
        kind = parts[2].strip()
        instr = parts[7].strip()
        if instr:
            tok = instr.split()[0]
            if tok.lower() not in MNEMONICS and re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", tok):
                curlabel = tok
                if not tok.startswith("_") and not tok.startswith("ozunid_"):
                    curglob = tok
        if kind == "Code":
            hm = re.search(r":\s*([0-9A-F ]+)$", parts[6])
            ln = len(hm.group(1).split()) if hm else 1
            rows.append((addr, addr + max(1, ln), file, curlabel, curglob))
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--profile", required=True)
    ap.add_argument("--log", default=None)
    ap.add_argument("--listing", default=os.path.join(
        ROOT, "build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt"))
    ap.add_argument("--obj-dir", default=os.path.join(ROOT, "build/direct/obj"))
    ap.add_argument("--json", default=None)
    args = ap.parse_args()

    # Resolve IDLE_PROC from the listing (A2-2370): kernel layout changes
    # such as A2-2218's +5-byte MAIN_IRQ_SHIM fix shift the idle loop.
    text = open(args.listing, errors="replace").read()
    sym = {}
    for m in re.finditer(
            r"(?m)^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*\$([0-9A-Fa-f]{4})\s*$",
            text):
        sym.setdefault(m.group(1), int(m.group(2), 16))
    if "IDLE_PROC" not in sym:
        sys.exit("analyze-a2-2217-profile: IDLE_PROC not in listing")
    m = re.search(
        r"(?m)^\s*IDLE_PROC_LEN\s*=\s*([A-Za-z_]\w*)\s*-\s*(IDLE_PROC)\s*$",
        text)
    if not m or m.group(1) not in sym:
        sys.exit("analyze-a2-2217-profile: IDLE_PROC_LEN bounds not in listing")
    idle_lo, idle_hi = sym["IDLE_PROC"], sym[m.group(1)]
    if not (idle_lo < idle_hi <= idle_lo + 64):
        sys.exit("analyze-a2-2217-profile: bad IDLE_PROC range $%04X-$%04X"
                 % (idle_lo, idle_hi))

    rows = parse_listing(args.listing)
    rows += parse_lbl(os.path.join(args.obj_dir, "copyin.lbl"), "copyin.s", "COPYIN_LC")
    rows += parse_lbl(os.path.join(args.obj_dir, "bulkio.lbl"), "bulkio.s", "BULK_IO")
    rows += parse_lbl(os.path.join(args.obj_dir, "bank1.lbl"), "bank1.s", "BANK1")
    # Prefer narrower/overlay rows over the listing where ranges overlap:
    # sort by start, then keep the last definition? Build per-address search
    # choosing the row with the largest start <= pc and pc < end.
    rows.sort(key=lambda r: (r[0], r[1]))
    starts = [r[0] for r in rows]

    def attr(pc):
        i = bisect.bisect_right(starts, pc) - 1
        best = None
        while i >= 0 and pc - starts[i] <= 0x1000:
            a, b, f, l, g = rows[i]
            if a <= pc < b:
                # overlay files take precedence when overlapped
                if f in ("copyin.s", "bulkio.s", "bank1.s"):
                    return f, l, g
                if best is None:
                    best = (f, l, g)
            i -= 1
        return best

    byfile = collections.Counter()
    byfunc = collections.Counter()
    bylabel = collections.Counter()
    residual = collections.Counter()
    idle = 0
    tot = collections.Counter()
    pc_sum = collections.Counter()
    for line in open(args.profile, errors="replace"):
        f = line.split()
        if len(f) != 3:
            continue
        ctx, pc, n = f[0], int(f[1], 16), int(f[2])
        tot[ctx] += n
        if ctx == "u" and idle_lo <= pc < idle_hi:
            idle += n
        if ctx == "k":
            r = attr(pc)
            if r:
                file, label, glob = r
                byfile[file] += n
                byfunc[glob or label or "?"] += n
                bylabel[label or "?"] += n
            else:
                if pc < 0x200:
                    key = "low-page/stack"
                elif 0xE000 <= pc < 0xF000:
                    key = "LC-other(E2+)"
                else:
                    key = f"unmapped-{pc:04X}"
                residual[key] += n

    total = sum(tot.values())
    ktot = tot["k"]
    mapped_k = sum(byfile.values())
    res_k = sum(residual.values())
    guest_s = None
    mb = None
    poll = None
    if args.log and os.path.exists(args.log):
        text = open(args.log, errors="replace").read()
        m = re.search(r"(?m)^COUNT mb (\d+)$", text)
        if m:
            mb = int(m.group(1))
            guest_s = mb / TICKS_PER_S
        m = re.search(r"(?m)^COUNT poll (\d+)$", text)
        if m:
            poll = int(m.group(1))

    def ms(fr):
        return {"cycles": fr, "fraction_total": round(fr / total, 5),
                "fraction_kernel": round(fr / ktot, 5) if ktot else 0}

    out = {
        "profile": os.path.abspath(args.profile),
        "log": os.path.abspath(args.log) if args.log else None,
        "total_cycles": total,
        "contexts": dict(tot),
        "idle_cycles": idle,
        "idle_fraction": round(idle / total, 5),
        "kernel_fraction": round(ktot / total, 5),
        "user_active_fraction": round((tot["u"] - idle) / total, 5),
        "vfs_fraction": round(tot["v"] / total, 5),
        "kernel_cycles_mapped": mapped_k,
        "kernel_cycles_residual": res_k,
        "guest_seconds": guest_s,
        "mb_ticks": mb,
        "poll_entries": poll,
        "kernel_cycles_per_tick": round(ktot / mb, 1) if mb else None,
        "kernel_by_file": {k: ms(v) for k, v in byfile.most_common()},
        "kernel_by_function": {k: ms(v) for k, v in byfunc.most_common(40)},
        "kernel_residual": {k: ms(v) for k, v in residual.most_common()},
        "top_labels": {k: v for k, v in bylabel.most_common(30)},
    }
    if args.json:
        with open(args.json, "w") as f:
            json.dump(out, f, indent=2, sort_keys=True)
            f.write("\n")
    print(f"profile {args.profile}: total {total} cycles, idle {100*idle/total:.2f}%, "
          f"kernel {100*ktot/total:.2f}% ({ktot} cycles, {out['kernel_cycles_per_tick']}/tick), "
          f"user-act {100*(tot['u']-idle)/total:.2f}%, mapped-k {100*mapped_k/ktot:.1f}%")
    print("top kernel functions:")
    for k, v in byfunc.most_common(20):
        d = out["kernel_by_function"][k]
        print(f"  {k:18s} {v:9d}  {100*d['fraction_kernel']:5.1f}% kernel  "
              f"{100*d['fraction_total']:5.2f}% all")
    print("top kernel files:")
    for k, v in byfile.most_common(15):
        d = out["kernel_by_file"][k]
        print(f"  {k:18s} {v:9d}  {100*d['fraction_kernel']:5.1f}% kernel  "
              f"{100*d['fraction_total']:5.2f}% all")
    if residual:
        print("residual:", {k: v for k, v in residual.most_common(8)})
    return 0


if __name__ == "__main__":
    sys.exit(main())
