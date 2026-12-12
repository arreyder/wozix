#!/usr/bin/env python3
"""a2947-labels.py -- Merlin32 listing -> a2prof -sym labels file (A2-947).

`a2prof -sym ctx=path` reads ld65 -Ln files ("al 002000 .name", symbols.go
LoadLabels).  The direct Minix kernel that boots the workstation card is built
by Merlin32, whose only symbol record is the assembler's own listing
(MAUXPLAY.SYSTEM_Output.txt), so this converts it:

  Line | # File Line | Line Type | MX | Reloc | Size | Address Object Code | Source

A label is a line whose Source field starts in column 1 (the listing prints
the field with one leading space, so the source's column 1 is text[1]) with an
identifier; the opcode may follow on the same line (`ozunid_720  lda ...`).
Equivalence lines (`X equ $...`) are dropped -- the listing gives them the
current PC, not their value, and they are not code addresses.  A mnemonic in
column 1 (Merlin32 allows a label-less line to start at column 1) is dropped
by name.  Duplicate addresses keep the first label, which is the outer symbol.

usage: a2947-labels.py <listing> <out.lbl> [--quiet]
exit:  0 = wrote >= 100 labels; 1 = too few (the listing is not the kernel)
"""
import re
import sys

# 65C02 mnemonics + the Merlin32 pseudo-ops that can sit in column 1.
MNEMONICS = set("""adc and asl bcc bcs beq bit bmi bne bpl bra brk bvc bvs clc
cld cli clv cmp cpx cpy dec dex dey eor inc inx iny jmp jsr lda ldx ldy lsr
nop ora pha php phx phy pla plp plx ply rol ror rti rts sbc sec sed sei sta
stp stx sty stz tax tay trb tsb txa tsx txs tya wai
dfb da dw db ds dfc ddb dci dcp ddp do echk else end fin hex if lst mac mnote
org page pmc rel sav skp sub tit ttl typ usr xc
""".split())

ADDR = re.compile(r"^([0-9A-Fa-f]{2})/([0-9A-Fa-f]{4})(?=[\s+]|$)")
LABEL = re.compile(r"^([A-Za-z_@][A-Za-z0-9_]*)")


def convert(listing):
    labels = {}
    total = 0
    for line in open(listing, errors="replace"):
        f = line.rstrip("\n").split("|")
        if len(f) < 8:
            continue
        if f[2].strip() not in ("Code", "Data", "Empty"):
            continue
        m = ADDR.match(f[6].strip())
        if not m:
            continue
        src = f[7][1:] if f[7][:1] == " " else f[7]
        m2 = LABEL.match(src)
        if not m2:
            continue
        name = m2.group(1)
        if name.lower() in MNEMONICS:
            continue
        total += 1
        labels.setdefault(int(m.group(2), 16), name)
    return labels, total


def main(argv):
    if len(argv) < 3:
        print("usage: a2947-labels.py <listing> <out.lbl> [--quiet]", file=sys.stderr)
        return 2
    labels, total = convert(argv[1])
    with open(argv[2], "w") as fh:
        for addr in sorted(labels):
            fh.write("al %04X .%s\n" % (addr, labels[addr]))
    if "--quiet" not in argv:
        print("a2947-labels: %d label lines -> %d labels -> %s"
              % (total, len(labels), argv[2]))
    return 0 if len(labels) >= 100 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
