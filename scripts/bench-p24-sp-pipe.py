#!/usr/bin/env python3
"""P2.4 proof-first bench: SmartPort 512 B block leg + kernel pipe copies (A2-1231).

Production shapes on the unified build (ac4afe0):
  * SmartPort: spblk.s has no copy loop; the firmware fills the caller buffer
    (synchronous, IRQ-masked). The kernel leg after it is BankCopy chunked at
    BC_CHUNK=254 B (one K_CPY_LEN byte per call, 0 = empty), i.e. a 512 B block
    is COPYOUT_ENTRY calls of 254 + 254 + 4.
  * Pipe: BankCopy through a Main bounce buffer = one COPYIN_ENTRY leg
    (aux -> Main, COPYIN_LC in the LC at $E000) plus one COPYOUT_ENTRY leg
    (Main -> aux), ring-capped at 255 B live; 256/512 shown as chunk composites.

This measures the real assembled baseline bytes under a2emu65 (JSR to RTS,
driver subtracted exactly as scripts/bench-pipe-copy.py) at 64/128/254 B per
call and 256/512 B as BankCopy chunk composites, against assembled 8x-unroll
clones of both routines with the identical ABI (zp $F7-$FB, RAMRD/RAMWRT
bracket, patched abs,y operands, (zp),y tail). It also reports candidate byte
sizes against the LC $E000 page / $E0C0 socket-mailbox wall (copyin.s) and the
flat-reserve floor. Decision rule (P2.4): retain only a >=15% matched cycle
win within the >=512 B flat reserve and all ABI/bank/IRQ invariants.

Build first: scripts/build-direct-minix-image.sh --tmpfs (or plain).
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OBJ = ROOT / "build/direct/obj"
KERNEL = ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM"   # loads at $2000
WORK = ROOT / "build/p24-bench"
TC = ROOT / "toolchains/.install/cc65/bin"
PROC, MAIN = 0x4000, 0xB000
BC_CHUNK = 254          # bankcopy.s: K_CPY_LEN is one byte, 0 = empty
CAND_OUT = 0x3000       # scratch main-RAM load address for the COPYOUT clone


def symbol(name):
    for line in (OBJ / "direct.lbl").read_text().splitlines():
        _, addr, label = line.split()
        if label == "." + name:
            return int(addr, 16)
    sys.exit(f"{name} not in direct.lbl")


def chunks(n):
    out = []
    while n:
        take = min(n, BC_CHUNK)
        out.append(take)
        n -= take
    return out


# --- 8x candidate clones: baseline structure, eight lanes instead of four ---
def patch_stores(prefixes, zp):
    lines = [f"        lda {zp}"]
    lines += [f"        sta @{p}+1" for p in prefixes]
    lines.append(f"        lda {zp}+1")
    lines += [f"        sta @{p}+2" for p in prefixes]
    return lines


def lanes8(load_label, store_label):
    lines = []
    for i in range(1, 9):
        lines.append(f"@{load_label}{i}:    lda $0000,y")
        lines.append(f"@{store_label}{i}:    sta $0000,y")
        lines.append("        iny")
    return lines


COPYIN8 = """\
K_CPY_PROC  = $F7
K_CPY_MAIN  = $F9
K_CPY_LEN   = $FB
K_CPY_ERR   = $FC
RAMRDMAIN   = $C002
RAMRDAUX    = $C003
        .export copyin_lc
copyin_lc:
        lda K_CPY_PROC+1
        cmp #$C0
        bcc @inrange
        cmp #$D0
        bcc @io
        lda #2
        sta K_CPY_ERR
        rts
@io:    lda #1
        sta K_CPY_ERR
        rts
@inrange:
        lda K_CPY_LEN
        beq @empty
        cmp #32
        bcs @long
@short: ldy #0
        lsr
        tax
        sta RAMRDAUX
        bcc @pairs
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
@pairs: txa
        beq @done
@lp:    lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        dex
        bne @lp
@done:  sta RAMRDMAIN
@empty: stz K_CPY_ERR
        rts
@long:
{patch_src}
{patch_dst}
        lda K_CPY_LEN
        lsr
        lsr
        lsr
        tax
        ldy #0
        sta RAMRDAUX
{lanes}
        dex
        bne @l1
@tail:  cpy K_CPY_LEN
        beq @done2
        lda (K_CPY_PROC),y
        sta (K_CPY_MAIN),y
        iny
        bra @tail
@done2: jmp @done
"""

COPYOUT8 = """\
K_CPY_PROC  = $F7
K_CPY_MAIN  = $F9
K_CPY_LEN   = $FB
K_CPY_ERR   = $FC
RAMWRTMAIN  = $C002
RAMWRTAUX   = $C005
        .export copyout8
copyout8:
        lda K_CPY_PROC+1
        cmp #$C0
        bcc @inrange
        cmp #$D0
        bcc @io
        lda #2
        sta K_CPY_ERR
        rts
@io:    lda #1
        sta K_CPY_ERR
        rts
@inrange:
        lda K_CPY_LEN
        beq @emptyT
        cmp #32
        bcs @long
@short: ldy #0
        lsr
        tax
        sta RAMWRTAUX
        bcc @pairs
        lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
@pairs: txa
        beq @doneS
@lp:    lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
        lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
        dex
        bne @lp
        jmp @doneT
@emptyT: jmp @empty
@doneS: jmp @done
@long:
{patch_main}
{patch_proc}
        lda K_CPY_LEN
        lsr
        lsr
        lsr
        tax
        ldy #0
        sta RAMWRTAUX
{lanes}
        dex
        bne @l1
@tail:  cpy K_CPY_LEN
        beq @doneT
        lda (K_CPY_MAIN),y
        sta (K_CPY_PROC),y
        iny
        bra @tail
@doneT: jmp @done
@done:  sta RAMWRTMAIN
@empty: stz K_CPY_ERR
        rts
"""


def assemble_candidates():
    (WORK / "copyin8.s").write_text(COPYIN8.format(
        patch_src="\n".join(patch_stores([f"l{i}" for i in range(1, 9)], "K_CPY_PROC")),
        patch_dst="\n".join(patch_stores([f"s{i}" for i in range(1, 9)], "K_CPY_MAIN")),
        lanes="\n".join(lanes8("l", "s"))))
    (WORK / "copyout8.s").write_text(COPYOUT8.format(
        patch_main="\n".join(patch_stores([f"l{i}" for i in range(1, 9)], "K_CPY_MAIN")),
        patch_proc="\n".join(patch_stores([f"s{i}" for i in range(1, 9)], "K_CPY_PROC")),
        lanes="\n".join(lanes8("l", "s"))))
    ca65, ld65 = str(TC / "ca65"), str(TC / "ld65")
    subprocess.check_call([ca65, "--cpu", "65C02", "-o", str(WORK / "copyin8.o"),
                           str(WORK / "copyin8.s")])
    # Link the candidate in a full 256 B page (production cfg is $00C0):
    # the bench reports the size so the 192 B window / $E0C0 wall breach is
    # measured, not hidden by a linker refusal.
    (WORK / "copyin8.cfg").write_text(
        'MEMORY { LC: start = $E000, size = $0100, file = "%O"; }\n'
        'SEGMENTS { CODE: load = LC, type = ro; }\n')
    subprocess.check_call([ld65, "-C", str(WORK / "copyin8.cfg"),
                           "-o", str(WORK / "copyin8.lc"), str(WORK / "copyin8.o")])
    (WORK / "copyout8.cfg").write_text(
        'MEMORY { RAM: start = $%04X, size = $0800, type = rw; }\n'
        'SEGMENTS { CODE: load = RAM, type = rw; }\n' % CAND_OUT)
    subprocess.check_call([ca65, "--cpu", "65C02", "-o", str(WORK / "copyout8.o"),
                           str(WORK / "copyout8.s")])
    subprocess.check_call([ld65, "-C", str(WORK / "copyout8.cfg"),
                           "-o", str(WORK / "copyout8.bin"), str(WORK / "copyout8.o")])


def run(target, length, proc_addr, main_addr, data_region, dest_region, dest_addr,
        copyin_img, extra_loads):
    """Cycles for one call, driver included.

    Pointer cells are the routines' own ABI: $F7/$F8 = K_CPY_PROC (aux),
    $F9/$FA = K_CPY_MAIN (main), $FB = K_CPY_LEN. COPYIN reads PROC -> MAIN;
    COPYOUT reads MAIN -> PROC. The 512 B pattern is loaded at the source.
    """
    drv = bytearray([0x78, 0xA2, 0xFF, 0x9A, 0x2C, 0x8B, 0xC0, 0x2C, 0x8B, 0xC0])
    for zp, value in ((0xF7, proc_addr & 255), (0xF8, proc_addr >> 8),
                      (0xF9, main_addr & 255), (0xFA, main_addr >> 8),
                      (0xFB, length)):
        drv += bytes([0xA9, value, 0x85, zp])
    drv += bytes([0x20, target & 255, target >> 8, 0x4C, 0x00, 0x09])
    (WORK / "drv.bin").write_bytes(drv)
    data = bytes((i * 73 + 37) & 255 for i in range(512))
    (WORK / "data.bin").write_bytes(data)
    (WORK / "rts.bin").write_bytes(b"\x60")
    # Load the full 512 B pattern at the base source address; chunk offsets
    # walk into it exactly as BankCopy advances its source pointer.
    src_addr = PROC if data_region == "aux0" else MAIN
    loads = ["a2emu65", "--lc-ram",
             "--load", f"main:0x2000:{KERNEL}",
             "--load", f"lchi:0xE000:{copyin_img}",
             "--load", f"main:0x0F00:{WORK / 'rts.bin'}",
             "--load", f"main:0x300:{WORK / 'drv.bin'}",
             "--load", f"{data_region}:{src_addr:#x}:{WORK / 'data.bin'}"]
    for extra in extra_loads:
        loads += ["--load", extra]
    out = subprocess.check_output(
        loads + ["--pc", "0x300", "--halt-pc", "0x900", "--max-cycles", "1000000",
                 "--profile", str(WORK / "prof.json"),
                 "--dump", f"{dest_region}:{dest_addr:#x}:{max(length, 1)}"], text=True)
    cycles = json.loads((WORK / "prof.json").read_text())["cycles"]
    line = [x for x in out.splitlines() if x.lower().startswith(f"{dest_region}:$")]
    got = bytes.fromhex("".join(x.split(":", 2)[2] for x in line).replace(" ", ""))
    return cycles, got, data


def measure(target, total, data_region, dest_region, copyin_img, extra_loads,
            driver_empty):
    """Total cycles for `total` bytes in BC_CHUNK calls; verifies every byte."""
    cycles = 0
    offset = 0
    for take in chunks(total):
        cyc, got, data = run(target, take, PROC + offset, MAIN + offset,
                             data_region, dest_region,
                             (MAIN if dest_region == "main" else PROC) + offset,
                             copyin_img, extra_loads)
        assert got[:take] == data[offset:offset + take], (hex(target), total, offset)
        cycles += cyc - driver_empty + 6
        offset += take
    return cycles


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    assemble_candidates()
    base_in = OBJ / "copyin.lc"
    cand_in = WORK / "copyin8.lc"
    base_out_img = []
    cand_out_img = [f"main:{CAND_OUT:#x}:{WORK / 'copyout8.bin'}"]
    base_out = symbol("COPYOUT_ENTRY")

    # Driver-only overhead: one RTS call with len 0, same driver shape.
    def empty_cycles(copyin_img):
        cyc, _, _ = run(0x0F00, 0, PROC, MAIN, "aux0", "main", MAIN, copyin_img, [])
        return cyc

    legs = [
        ("COPYIN aux->Main (pipe/SP-in leg)", 0xE000, "aux0", "main"),
        ("COPYOUT Main->aux (SP bounce/pipe-out leg)", base_out, "main", "aux0"),
    ]
    cand_targets = [0xE000, CAND_OUT]
    cand_imgs = [(cand_in, []), (base_in, cand_out_img)]

    print(f"candidate sizes: copyin8.lc {cand_in.stat().st_size} B "
          f"(baseline copyin.lc {base_in.stat().st_size} B; LC page $E000-$E0FF, "
          f"socket-mailbox wall $E0C0 in copyin.s)")
    print(f"candidate sizes: copyout8.bin {Path(WORK / 'copyout8.bin').stat().st_size} B "
          f"(baseline COPYOUT_ENTRY in flat image at ${base_out:04X})")
    print()
    print("| Leg | B | Baseline cycles | 8x candidate cycles | Delta % |")
    print("|---|---:|---:|---:|---:|")
    results = {}
    for (name, target, data_region, dest_region), cand_target, (cand_img, cand_extra) in zip(legs, cand_targets, cand_imgs):
        empty_base = empty_cycles(base_in)
        empty_cand = empty_cycles(cand_img)
        for n in (64, 128, 254, 256, 512):
            base = measure(target, n, data_region, dest_region, base_in, base_out_img, empty_base)
            cand = measure(cand_target, n, data_region, dest_region, cand_img, cand_extra, empty_cand)
            results[(name, n)] = (base, cand)
            print(f"| {name} | {n} | {base} | {cand} | {100.0 * (base - cand) / base:+.2f} |")
    print()
    print("| Composite transfer | B | Baseline cycles | 8x candidate cycles | Delta % |")
    print("|---|---:|---:|---:|---:|")
    for n in (64, 128, 254, 256, 512):
        pair_base = results[(legs[0][0], n)][0] + results[(legs[1][0], n)][0]
        pair_cand = results[(legs[0][0], n)][1] + results[(legs[1][0], n)][1]
        print(f"| Pipe pair COPYIN+COPYOUT | {n} | {pair_base} | {pair_cand} "
              f"| {100.0 * (pair_base - pair_cand) / pair_base:+.2f} |")


if __name__ == "__main__":
    main()
