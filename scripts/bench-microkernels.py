#!/usr/bin/env python3
"""Benchmark P2.4 kernels with a2emu65. See the optimization playbook."""
import argparse
from binascii import crc_hqx
import hashlib
import importlib.util
import sys
import json
from pathlib import Path
import random
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
BASE = "dc9b943df0c2c0c35904a80a83570b054d7af8fe"
SPEC = importlib.util.spec_from_file_location("generator", ROOT / "scripts/gen-microkernels.py")
GEN = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = GEN
SPEC.loader.exec_module(GEN)
BANKED = {"copy", "clear", "pipe", "smartport"}


def git_source(path):
    return subprocess.check_output(["git", "show", f"{BASE}:{path}"], cwd=ROOT, text=True)


def build(work, name, source, tc, *, addr=0xE000, config=None, extra=()):
    asm = work / (name + ".s")
    obj = asm.with_suffix(".o")
    binary = asm.with_suffix(".bin")
    asm.write_text(source)
    subprocess.run([tc / "ca65", "--cpu", "65SC02", "-o", obj, asm], check=True)
    if config is None:
        config = asm.with_suffix(".cfg")
        config.write_text(f"""
MEMORY {{
    ZP: start=$20, size=$D0, type=rw, file="";
    RAM: start=${addr:X}, size=$1000, file=%O;
}}
SEGMENTS {{
    ZEROPAGE: load=ZP, type=zp, optional=yes;
    CODE: load=RAM, type=ro;
    RODATA: load=RAM, type=ro, optional=yes;
    DATA: load=RAM, type=rw, optional=yes;
    BSS: load=RAM, type=bss, optional=yes;
    TABLES: load=RAM, type=ro, align=$100, optional=yes;
}}
""")
    subprocess.run([tc / "ld65", "-C", config, "-m", asm.with_suffix(".map"),
                    "-o", binary, obj, *extra], check=True)
    return binary


def reference_crc(work, length, tc):
    source = git_source("sdk/maux/common/net.c")
    function = re.search(r"static unsigned crc16\(.*?\n}", source, re.S)[0]
    if length == 256:
        function = function.replace("unsigned char n", "unsigned n")
    cfile = work / "reference.c"
    cfile.write_text(f"{function}\nunsigned reference(void) {{\n"
                     f"    return crc16((const unsigned char *)0x4000, {length});\n}}\n")
    assembly = cfile.with_suffix(".s")
    subprocess.run([tc / "cc65", "-Oirs", "-t", "none", "--cpu", "65SC02",
                    "-o", assembly, cfile], check=True)
    obj = assembly.with_suffix(".o")
    subprocess.run([tc / "ca65", "-o", obj, assembly], check=True)
    stub = """
.import _reference
.importzp c_sp
lda #$00
sta c_sp
lda #$70
sta c_sp+1
jsr _reference
sta $10
stx $11
rts
"""
    return build(work, "before", GEN.HEADER + stub, tc,
                 extra=(obj, tc.parent / "share/cc65/lib/none.lib"))


def copy_call(source, target, length, inbound, entry):
    proc, main = (source, target) if inbound else (target, source)
    calls = []
    # K_CPY_LEN is eight bits and zero means an empty request.
    for offset in range(0, length, 255):
        amount = min(255, length - offset)
        cells = (proc + offset, (proc + offset) >> 8,
                 main + offset, (main + offset) >> 8, amount)
        calls.extend(f"lda #${value & 255:02X}\nsta ${0xF7 + i:02X}" for i, value in enumerate(cells))
        calls.append(f"jsr ${entry:04X}")
    return "\n".join(calls)


def baseline(kind, length, cout):
    src, dst, bounce = GEN.SRC, GEN.DST, GEN.BOUNCE
    if kind == "copy":
        return copy_call(src, dst, length, True, 0xE000)
    if kind == "smartport":
        return copy_call(src, dst, length, False, cout)
    if kind == "pipe":
        return "\n".join([copy_call(src, bounce, length, True, 0xE000),
                          "lda #4", "sta $C073", copy_call(bounce, dst, length, False, cout),
                          "lda #3", "sta $C073"])
    if kind == "clear":
        # BC_ZFILL body, with a shortened trip count for sub-page experiments.
        return "\n".join(["lda #0", "sta $F7", "lda #$50", "sta $F8", "sta $C005",
                          "lda #0", "ldy #0", "loop:",
                          "sta ($F7),y\niny\n" * 8,
                          *([] if length == 256 else [f"cpy #{length}"]),
                          "bne loop", "sta $C004", "rts"])
    # Four byte W5100 burst body, after ring seek and before pointer accounting.
    pair = ("lda $C0B7\nsta $5000,y" if kind == "w5100-rx"
            else "lda $4000,y\nsta $C0B7")
    return "\n".join([f"ldx #{length // 4}", "ldy #0", "loop:",
                      (pair + "\niny\n") * 4, "dex", "bne loop", "rts"])


def run(exe, work, label, loads, target, length, expected, tx=None, irq=False):
    profile = work / (label + ".json")
    command = [exe, "--lc-ram", "--pc", "0x800", "--halt-pc", "0x900",
               "--max-cycles", "200000", "--profile", profile, "--dump",
               f"{target[0]}:{target[1]:#x}:{length}"]
    for region, address, binary in loads:
        command += ["--load", f"{region}:{address:#x}:{binary}"]
    if irq:
        # A handler that changes memory but preserves A/X/Y and restores P.
        handler = work / "irq.bin"
        vector = work / "irq-vector.bin"
        handler.write_bytes(bytes.fromhex("e6 12 40"))  # inc $12; rti
        vector.write_bytes(bytes.fromhex("00 ff"))
        command += ["--load", f"lchi:0xff00:{handler}", "--load", f"lchi:0xfffe:{vector}",
                    "--irq-at", "100", "--dump", "main:0x12:1"]
    if tx is not None:
        command.append("--trace")
    stdout = subprocess.check_output(command, text=True)
    (work / (label + ".log")).write_text(stdout)
    lines = stdout.splitlines()
    if irq and lines.pop() != "main:$0012: 01":
        raise ValueError(f"{work.name}/{label}: expected one IRQ")
    status, memory = lines[-2:]
    histogram = json.loads(profile.read_text())
    cycles = histogram["cycles"]
    if sum(sample["cycles"] for sample in histogram["samples"]) != cycles:
        raise ValueError(f"{work.name}/{label}: incomplete CPU profile")
    if (f"HALT=HALT_PC cycles={cycles} " not in status or
            "SP=$FD" not in status or "R=M W=M ZP=M LC=B2W B=$03" not in status):
        raise ValueError(status)
    if bytes.fromhex(memory.split(":")[-1]) != expected:
        raise ValueError(f"{work.name}/{label}: output differs from oracle")
    if tx is not None:
        if irq:
            # Trace shows the interrupted PC once before the IRQ is taken.
            irq_entry = next(i for i, line in enumerate(lines) if re.match(r"\s*\d+\s+\$FF00 ", line))
            del lines[irq_entry - 1]
        writes = re.findall(r"\bSTA\s+\$C0B7\s+A=([0-9A-F]{2})", "\n".join(lines), flags=re.I)
        if bytes.fromhex(" ".join(writes)) != tx:
            raise ValueError(f"{work.name}/{label}: TX byte sequence differs")


def pin(path):
    blob = path.read_bytes()
    return {"bytes": len(blob), "sha256": hashlib.sha256(blob).hexdigest()}


def experiment(args, kind, length, copyin, cout, cout_bytes):
    work = args.output / f"{kind}-{length}"
    work.mkdir(exist_ok=True)
    data = random.Random(1011 + length).randbytes(length)
    guard = b"\xA5"
    (work / "data.bin").write_bytes(data)
    (work / "guard.bin").write_bytes(guard * (length + 2))
    (work / "port.bin").write_bytes(b"\x67")
    common = [("aux3" if kind in ("copy", "pipe") else "main", GEN.SRC, work / "data.bin"),
              ("main", GEN.PORT, work / "port.bin")]
    target_bank = {"pipe": "aux4", "smartport": "aux3", "clear": "aux3"}.get(kind, "main")
    target = (target_bank, GEN.DST - 1)
    expected = guard + data + guard
    if kind == "clear":
        expected = guard + bytes(length) + guard
    elif kind == "w5100-rx":
        expected = guard + b"\x67" * length + guard
    elif kind == "w5100-tx":
        target = ("main", GEN.PORT)
        expected = data[-1:]
    elif kind in {"crc", "crc-nibble"}:
        target = ("main", 0x10)
        expected = crc_hqx(data, 0xFFFF).to_bytes(2, "little")
    common += [(target_bank, GEN.DST - 1, work / "guard.bin")]

    start = GEN.HEADER + ("sei\n" if kind in BANKED else "cli\n")
    start += "ldx #$FD\ntxs\nlda #3\nsta $C073\n"
    stop = "jmp $0900\n"
    driver = build(work, "caller", start + "jsr $E000\n" + stop, args.tc, addr=0x800)
    candidate = build(work, "after", GEN.generate(kind, length), args.tc)
    after = common + [("main", 0x800, driver), ("lchi", 0xE000, candidate)]
    if kind in {"copy", "smartport", "pipe"}:
        ref = build(work, "before", start + baseline(kind, length, cout) + "\n" + stop,
                    args.tc, addr=0x800)
        before = [("main", 0x2000, args.kernel)] + common + [("main", 0x800, ref),
                           ("lchi", 0xE000, copyin)]
        before_size = ref.stat().st_size
        if kind != "smartport":
            before_size += copyin.stat().st_size
        if kind != "copy":
            before_size += cout_bytes
        after_size = candidate.stat().st_size + driver.stat().st_size
    else:
        if kind in {"crc", "crc-nibble"}:
            ref = reference_crc(work, length, args.tc)
        else:
            source = (GEN.generate("crc-copy-serial", length) if kind == "crc-copy"
                      else GEN.HEADER + baseline(kind, length, cout) + "\n")
            ref = build(work, "before", source, args.tc)
        before = common + [("main", 0x800, driver), ("lchi", 0xE000, ref)]
        before_size, after_size = ref.stat().st_size, candidate.stat().st_size

    results = []
    for label, loads in (("before", before), ("after", after)):
        tx = data if kind == "w5100-tx" else None
        run(args.emu, work, label, loads, target, len(expected), expected, tx)
        if kind == "crc-copy":
            check = crc_hqx(data, 0xFFFF).to_bytes(2, "little")
            run(args.emu, work, label + "-crc", loads, ("main", 0x10), len(check), check)
        if kind.startswith("w5100"):
            run(args.emu, work, label + "-irq", loads, target, len(expected), expected, tx, irq=True)
        results.append(json.loads((work / f"{label}.json").read_text())["cycles"])
    return {"kind": kind, "length": length, "before_cycles": results[0],
            "after_cycles": results[1], "before_bytes": before_size, "after_bytes": after_size,
            "baseline_binary": pin(ref), "candidate_binary": pin(candidate)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--tc", type=Path, default=ROOT / "toolchains/.install/cc65/bin")
    parser.add_argument("--emu", type=Path, default=ROOT.parent / "tools/a2emu65")
    parser.add_argument("--kernel", type=Path, default=ROOT / "build/direct/maux/build/MAUXPLAY.SYSTEM")
    parser.add_argument("--kbind", type=Path, default=ROOT / "build/direct/obj/kbind.inc")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    cout = int(re.search(r"K_COPYOUT_ENTRY\s*=\s*\$([0-9A-Fa-f]+)", args.kbind.read_text())[1], 16)
    listing = args.kernel.with_name(args.kernel.name + "_Output.txt").read_text()
    cout_end = int(re.search(r"00/([0-9A-F]+)\s+\| \* -- \(no size tripwire: COPYOUT_ENTRY", listing)[1], 16)
    cfg = args.output / "copyin.cfg"
    cfg.write_text(git_source("os/maux/direct/copyin.cfg"))
    copyin = build(args.output, "copyin", git_source("os/maux/direct/copyin.s"), args.tc, config=cfg)
    results = [experiment(args, kind, length, copyin, cout, cout_end - cout)
               for kind in GEN.KINDS if kind != "crc-copy-serial" for length in GEN.SIZES]
    evidence = {"base": BASE, "kernel": pin(args.kernel), "copyin": pin(copyin),
                "emulator": pin(args.emu), "results": results}
    (args.output / "results.json").write_text(json.dumps(evidence, indent=2) + "\n")
    print("| Kernel | B | Cycles before → after | B/cycle before → after | Reduction | Linked B before → after (Δ) |")
    print("|---|---:|---:|---:|---:|---:|")
    for row in results:
        kind, n = row["kind"], row["length"]
        before, after = row["before_cycles"], row["after_cycles"]
        old, new = row["before_bytes"], row["after_bytes"]
        print(f"| {kind} | {n} | {before} → {after} | {n/before:.5f} → {n/after:.5f} | "
              f"{1-after/before:.2%} | {old} → {new} ({new-old:+}) |")


if __name__ == "__main__":
    main()
