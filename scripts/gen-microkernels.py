#!/usr/bin/env python3
"""Emit ca65 sources for fixed-size 65SC02 microkernel experiments.

Fixture ABI: disjoint source $4000 and destination $5000, optional bounce
at $6000, W5100 data port $C0B7, CRC result $10:$11 (little endian).
Enter with decimal clear, Main RAMRD/RAMWRT/ALTZP and bank 3 selected.
Bank-dependent code is fetched from the Language Card's common half.
The pipe writes bank 4 and restores bank 3. A/X/Y and flags are scratch.
"""
import argparse
from pathlib import Path

SIZES = (64, 128, 256)
KINDS = ("copy", "clear", "crc", "crc-nibble", "w5100-rx", "w5100-tx", "smartport", "pipe",
         "crc-copy", "crc-copy-serial")
SRC, DST, BOUNCE, PORT = 0x4000, 0x5000, 0x6000, 0xC0B7
LO, HI = "$10", "$11"
HEADER = '.setcpu "65SC02"\n.segment "CODE"\n'


def loop(length, inputs, output):
    """Use ascending addresses, including when one operand is a device port."""
    if PORT not in (inputs, output):
        # Independent disjoint RAM lanes. Each indexed access stays in its page.
        lanes = 4 if inputs is None else 8
        span = length // lanes
        lines = [f"ldy #{span - 1}"]
        if inputs is None:
            lines.append("lda #0")
        lines.append("loop:")
        for offset in range(0, length, span):
            if inputs is not None:
                lines.append(f"lda ${inputs + offset:04X},y")
            lines.append(f"sta ${output + offset:04X},y")
        lines += ["dey", "bpl loop", "loop_end:",
                  '.assert >loop = >loop_end, lderror, "taken branch crosses page"']
        return lines

    step = 16
    lines = ["ldy #0"]
    lines += ["loop:"]
    for offset in range(step):
        for opcode, address in (("lda", inputs), ("sta", output)):
            if address is not None:
                operand = f"${address:04X}" if address == PORT else f"${address + offset:04X},y"
                lines.append(f"{opcode} {operand}")
    # X counts groups independently of Y, which wraps at size 256.
    lines += ["tya", "clc", f"adc #{step}", "tay"]
    lines += ["dex", "bne loop", "loop_end:",
              '.assert >loop = >loop_end, lderror, "taken branch crosses page"']
    return [f"ldx #{length // step}"] + lines


def crc_word(value):
    for _ in range(8):
        value = (value << 1) ^ (0x1021 if value & 0x8000 else 0)
        value &= 0xFFFF
    return value


def crc(length, fill, base=SRC):
    limit = [] if length == 256 else [f"cpy #{length}"]
    return ["lda #$FF", f"sta {LO}", f"sta {HI}", "ldy #0", "crc_loop:",
            f"lda ${base:04X},y", *([f"sta ${DST:04X},y"] if fill else []),
            f"eor {HI}", "tax", f"lda {LO}", "eor table_hi,x", f"sta {HI}",
            "lda table_lo,x", f"sta {LO}", "iny", *limit, "bne crc_loop",
            "crc_end:",
            '.assert >crc_loop = >crc_end, lderror, "taken branch crosses page"']


def crc_nibble(length):
    limit = [] if length == 256 else [f"cpy #{length}"]
    lines = ["lda #$FF", f"sta {LO}", f"sta {HI}", "ldy #0", "crc_loop:",
             f"lda ${SRC:04X},y", f"eor {HI}", f"sta {HI}",
             "jsr nibble", "jsr nibble", "iny", *limit, "bne crc_loop",
             "crc_end:", "rts", "nibble:", f"lda {HI}", *["lsr"] * 4, "tax"]
    lines += [f"asl {LO}", f"rol {HI}"] * 4
    lines += [f"lda {LO}", "eor table_lo,x", f"sta {LO}",
              f"lda {HI}", "eor table_hi,x", f"sta {HI}", "rts"]
    values = [crc_word(index << 8) for index in range(16)]
    for label, shift in (("table_lo", 0), ("table_hi", 8)):
        lines += [f"{label}:",
                  ".byte " + ", ".join(f"${(value >> shift) & 255:02X}" for value in values),
                  f'.assert >{label} = >({label}+15), lderror, "table crosses page"']
    lines.append('.assert >crc_loop = >crc_end, lderror, "taken branch crosses page"')
    return lines


def generate(kind, length):
    if kind not in KINDS or length not in SIZES:
        raise ValueError("unsupported kernel or size")
    tables = []
    if kind == "crc-nibble":
        return HEADER + "\n".join([*crc_nibble(length), ""])
    if kind.startswith("crc"):
        lines = (loop(length, SRC, DST) + crc(length, False, DST)
                 if kind == "crc-copy-serial" else crc(length, kind == "crc-copy"))
        words = [crc_word(value << 8) for value in range(256)]
        tables.append('.segment "TABLES"')
        for label, shift in (("table_lo", 0), ("table_hi", 8)):
            tables += [".align 256", f"{label}:"]
            for start in range(0, 256, 16):
                chunk = words[start:start + 16]
                tables.append(".byte " + ", ".join(f"${(word >> shift) & 255:02X}" for word in chunk))
    elif kind == "copy":
        lines = ["sta $C003", *loop(length, SRC, DST), "sta $C002"]
    elif kind in ("clear", "smartport"):
        lines = ["sta $C005", *loop(length, None if kind == "clear" else SRC, DST), "sta $C004"]
    elif kind == "pipe":
        lines = ["lda #3", "sta $C073", "sta $C003", *loop(length, SRC, BOUNCE),
                 "sta $C002", "lda #4", "sta $C073", "sta $C005",
                 *[line.replace("loop", "write_loop") for line in loop(length, BOUNCE, DST)],
                 "sta $C004", "lda #3", "sta $C073"]
    else:
        ports = (PORT, DST) if kind == "w5100-rx" else (SRC, PORT)
        lines = loop(length, *ports)
    return HEADER + "\n".join([*lines, "rts", *tables, ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=KINDS)
    parser.add_argument("size", type=int, choices=SIZES)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.write_text(generate(args.kind, args.size))


if __name__ == "__main__":
    main()
