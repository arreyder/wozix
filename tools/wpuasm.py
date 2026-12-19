#!/usr/bin/env python3
"""wpuasm.py — host assembler/disassembler for wpu_mod_v1 modules (A2-1574).

Zero-dependency Python 3. Targets the exact firmware/wpu-runtime ISA and
header format (wpu_mod.h): 48-byte header, 8-byte import entries, then
bytecode. Assembling the wpuctl built-in `sum`/`xor` sources reproduces
the built-in images byte-for-byte (verified by scripts/test-wpuctl-host.sh
against images dumped from the C core).  The A2-1586 offload workloads
(firmware/wpu-runtime/workloads/*.wpuasm) are assembled with this tool
and exercised by the firmware host suites.

Usage:
  wpuasm.py asm <in.wpuasm> -o <out.wpu> [--module-id <hex|dec>]
  wpuasm.py dis <in.wpu> [-o <out.wpuasm>]
  wpuasm.py --self-test

Assembly syntax (one instruction per line; ';' and '#' start comments):
  .module_id 0xA250        (directives; CLI --module-id wins over .module_id)
  .mem_ceiling 256
  .stack_ceiling 8
  .fuel 1000
  .entry 0
  .caps reduce             (names: crc32 xor_fold mem_read mem_write reduce
                            input_len out_len;
                            '+' or '|' separated, or a number)
  .import REDUCE_SUM reduce
  loop:
      push 0
      push 256
      call_host REDUCE_SUM
      jmp loop
Numbers are decimal or 0x hex. Jump targets accept labels or numbers.
Disassembly emits numeric jump targets, so asm->dis->asm is byte-identical.
"""
import struct
import sys
import zlib

MAGIC = 0x31555057
VERSION = 1
HEADER_LEN = 48
IMPORT_LEN = 8
IMPORT_MAX = 8

CAPS_BITS = {
    "crc32": (1 << 0),
    "xor_fold": (1 << 1),
    "mem_read": (1 << 2),
    "mem_write": (1 << 3),
    "reduce": (1 << 4),
    "input_len": (1 << 5),
    "out_len": (1 << 6),
}
HOST_CALLS = {
    "CRC32": 1,
    "XOR_FOLD": 2,
    "MEM_READ": 3,
    "MEM_WRITE": 4,
    "REDUCE_SUM": 5,
    "INPUT_LEN": 6,
}
HOST_NAMES = {v: k for k, v in HOST_CALLS.items()}

# opcode name -> (byte, takes_imm32)
OPS = [
    ("nop", 0x00, False), ("push", 0x01, True), ("drop", 0x02, False),
    ("dup", 0x03, False), ("swap", 0x04, False), ("add", 0x05, False),
    ("sub", 0x06, False), ("mul", 0x07, False), ("xor", 0x08, False),
    ("and", 0x09, False), ("or", 0x0A, False), ("shl", 0x0B, False),
    ("shr", 0x0C, False), ("load8", 0x0D, False), ("store8", 0x0E, False),
    ("load32", 0x0F, False), ("store32", 0x10, False), ("jmp", 0x11, True),
    ("jz", 0x12, True), ("jnz", 0x13, True), ("call_host", 0x14, True),
    ("ret", 0x15, False), ("eq", 0x16, False), ("lt", 0x17, False),
    ("gt", 0x18, False), ("div", 0x19, False), ("mod", 0x1A, False),
    ("rot", 0x1B, False),
]
OP_BY_NAME = {n: (b, imm) for n, b, imm in OPS}
OP_BY_BYTE = {b: (n, imm) for n, b, imm in OPS}
JUMP_OPS = {"jmp", "jz", "jnz"}


class AsmError(Exception):
    pass


def parse_num(tok, ctx):
    try:
        return int(tok, 0)
    except ValueError:
        raise AsmError(f"{ctx}: bad number {tok!r}")


def parse_caps(tok, ctx):
    tok = tok.strip()
    if not tok:
        return 0
    try:
        return int(tok, 0) & 0xFFFFFFFF
    except ValueError:
        pass
    bits = 0
    for part in tok.replace("|", "+").split("+"):
        part = part.strip().lower()
        if part not in CAPS_BITS:
            raise AsmError(f"{ctx}: unknown capability {part!r}")
        bits |= CAPS_BITS[part]
    return bits


def caps_to_names(bits):
    names = [k for k, v in CAPS_BITS.items() if bits & v]
    return "+".join(names) if names else "0"


def assemble(text, module_id_override=None):
    """Assemble source text -> wpu_mod_v1 image bytes."""
    meta = {
        "module_id": 0, "mem_ceiling": 256, "stack_ceiling": 8,
        "fuel": 1000, "entry": 0, "caps": 0,
    }
    if module_id_override is not None:
        meta["module_id"] = module_id_override
    imports = []  # (host_id, required_cap)
    labels = {}
    instrs = []   # (mnemonic, operand_token_or_None, lineno)

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.split(";")[0].split("#")[0].strip()
        if not line:
            continue
        ctx = f"line {lineno}"
        if line.endswith(":"):
            name = line[:-1].strip()
            if not name or name in labels:
                raise AsmError(f"{ctx}: bad/duplicate label {name!r}")
            labels[name] = sum(5 if OP_BY_NAME[m][1] else 1
                               for m, _, _ in instrs)
            continue
        if line.startswith("."):
            parts = line.split(None, 1)
            directive = parts[0].lower()
            arg = parts[1].strip() if len(parts) > 1 else ""
            if directive == ".module_id":
                if module_id_override is None:
                    meta["module_id"] = parse_num(arg, ctx) & 0xFFFFFFFF
            elif directive == ".mem_ceiling":
                meta["mem_ceiling"] = parse_num(arg, ctx)
            elif directive == ".stack_ceiling":
                meta["stack_ceiling"] = parse_num(arg, ctx)
            elif directive == ".fuel":
                meta["fuel"] = parse_num(arg, ctx)
            elif directive == ".entry":
                meta["entry"] = parse_num(arg, ctx)
            elif directive == ".caps":
                meta["caps"] = parse_caps(arg, ctx)
            elif directive == ".import":
                fields = arg.split()
                if len(fields) != 2:
                    raise AsmError(f"{ctx}: .import takes <host-call> <cap>")
                host = fields[0].upper()
                if host not in HOST_CALLS:
                    raise AsmError(f"{ctx}: unknown host call {fields[0]!r}")
                imports.append((HOST_CALLS[host], parse_caps(fields[1], ctx)))
            else:
                raise AsmError(f"{ctx}: unknown directive {directive!r}")
            continue
        parts = line.split()
        mn = parts[0].lower()
        if mn not in OP_BY_NAME:
            raise AsmError(f"{ctx}: unknown opcode {parts[0]!r}")
        _, imm = OP_BY_NAME[mn]
        if imm and len(parts) != 2:
            raise AsmError(f"{ctx}: {mn} takes one operand")
        if not imm and len(parts) != 1:
            raise AsmError(f"{ctx}: {mn} takes no operand")
        instrs.append((mn, parts[1] if imm else None, lineno))

    if len(imports) > IMPORT_MAX:
        raise AsmError(f"too many imports ({len(imports)} > {IMPORT_MAX})")
    code = bytearray()
    for mn, operand, lineno in instrs:
        byte, imm = OP_BY_NAME[mn]
        code.append(byte)
        if imm:
            if mn in JUMP_OPS and operand in labels:
                value = labels[operand]
            elif mn == "call_host" and operand.upper() in HOST_CALLS:
                value = HOST_CALLS[operand.upper()]
            else:
                value = parse_num(operand, f"line {lineno}")
            code += struct.pack("<I", value & 0xFFFFFFFF)

    header = struct.pack(
        "<IHHIIIIIIII",
        MAGIC, VERSION, HEADER_LEN, meta["module_id"], len(code),
        meta["mem_ceiling"], meta["stack_ceiling"], meta["fuel"],
        meta["caps"], meta["entry"], zlib.crc32(bytes(code)) & 0xFFFFFFFF,
    )
    assert len(header) == 40
    header += struct.pack("<I", len(imports)) + b"\x00\x00\x00\x00"  # pad to 48
    out = bytearray(header)
    for host_id, cap in imports:
        out += struct.pack("<II", host_id, cap)
    out += code
    return bytes(out)


def disassemble(data):
    """Parse a wpu_mod_v1 image -> assembly source text (re-assemblable)."""
    if len(data) < HEADER_LEN:
        raise AsmError("truncated: shorter than the 48-byte header")
    (magic, version, hdr_len, module_id, code_len, mem_ceiling,
     stack_ceiling, fuel, caps, entry, code_crc) = \
        struct.unpack_from("<IHHIIIIIIII", data, 0)
    import_count = struct.unpack_from("<I", data, 40)[0]
    if magic != MAGIC:
        raise AsmError(f"bad magic 0x{magic:08x} (want 0x{MAGIC:08x})")
    if version != VERSION:
        raise AsmError(f"bad version {version} (want {VERSION})")
    if hdr_len != HEADER_LEN:
        raise AsmError(f"bad header length {hdr_len} (want {HEADER_LEN})")
    if import_count > IMPORT_MAX:
        raise AsmError(f"bad import count {import_count}")
    code_off = HEADER_LEN + import_count * IMPORT_LEN
    if code_off + code_len > len(data):
        raise AsmError("truncated: code extends past end of image")
    code = data[code_off:code_off + code_len]
    if zlib.crc32(code) & 0xFFFFFFFF != code_crc:
        raise AsmError("CRC-32 mismatch over code bytes")
    lines = [
        f".module_id 0x{module_id:08x}",
        f".mem_ceiling {mem_ceiling}",
        f".stack_ceiling {stack_ceiling}",
        f".fuel {fuel}",
        f".entry {entry}",
        f".caps {caps_to_names(caps)}",
    ]
    for i in range(import_count):
        host_id, cap = struct.unpack_from("<II", data, HEADER_LEN + i * IMPORT_LEN)
        lines.append(f".import {HOST_NAMES.get(host_id, host_id)} "
                     f"{caps_to_names(cap)}")
    pc = 0
    while pc < len(code):
        byte = code[pc]
        if byte not in OP_BY_BYTE:
            raise AsmError(f"unknown opcode 0x{byte:02x} at code offset {pc}")
        mn, imm = OP_BY_BYTE[byte]
        if imm:
            if pc + 5 > len(code):
                raise AsmError(f"truncated operand for {mn} at offset {pc}")
            value = struct.unpack_from("<I", code, pc + 1)[0]
            if mn == "call_host" and value in HOST_NAMES:
                lines.append(f"    {mn} {HOST_NAMES[value]}")
            else:
                lines.append(f"    {mn} {value}")
            pc += 5
        else:
            lines.append(f"    {mn}")
            pc += 1
    return "\n".join(lines) + "\n"


SUM_SOURCE = """\
.module_id 0xA250
.mem_ceiling 256
.stack_ceiling 8
.fuel 1000
.caps reduce
.import REDUCE_SUM reduce
    push 0
    push 256
    call_host REDUCE_SUM
    ret
"""

XOR_SOURCE = """\
.module_id 0xA251
.mem_ceiling 256
.stack_ceiling 8
.fuel 1000
.caps xor_fold
.import XOR_FOLD xor_fold
    push 0
    push 256
    call_host XOR_FOLD
    ret
"""


def _check(cond, msg):
    if not cond:
        raise AsmError(f"self-test: {msg}")


def self_test():
    # built-in parity shapes: sum/xor assemble, disassemble, reassemble
    for src, want_len in ((SUM_SOURCE, 72), (XOR_SOURCE, 72)):
        img = assemble(src)
        _check(len(img) == want_len, f"builtin length {len(img)} != {want_len}")
        again = assemble(disassemble(img))
        _check(again == img, "asm->dis->asm not byte-identical")
    # cli --module-id override beats the directive
    img = assemble(SUM_SOURCE, module_id_override=0x1234)
    _check(struct.unpack_from("<I", img, 8)[0] == 0x1234, "module-id override")
    # labels and jumps round-trip
    loop_src = (
        ".module_id 0x42\n"
        "start:\n"
        "    push 1\n"
        "    jnz start\n"
        "    jmp done\n"
        "    nop\n"
        "done:\n"
        "    ret\n"
    )
    img = assemble(loop_src)
    _check(assemble(disassemble(img)) == img, "label round-trip")
    _check(struct.unpack_from("<I", img, 48 + 6)[0] == 0, "label target 0")
    # error paths
    for bad, why in (
        ("frob 1\n", "unknown opcode accepted"),
        ("push\n", "missing operand accepted"),
        ("push 0xZZ\n", "bad number accepted"),
        (".bogus 1\n", "unknown directive accepted"),
    ):
        try:
            assemble(bad)
        except AsmError:
            pass
        else:
            _check(False, why)
    try:
        disassemble(b"\x00" * 10)
        _check(False, "truncated image accepted")
    except AsmError:
        pass
    print("wpuasm self-test: PASS")
    return 0


def main(argv):
    if "--self-test" in argv or "--selftest" in argv:
        return self_test()
    if len(argv) < 2 or argv[1] not in ("asm", "dis"):
        print(__doc__.splitlines()[8].strip(), file=sys.stderr)
        print("usage: wpuasm.py asm <in.wpuasm> -o <out.wpu> [--module-id HEX]",
              file=sys.stderr)
        print("       wpuasm.py dis <in.wpu> [-o <out.wpuasm>]", file=sys.stderr)
        print("       wpuasm.py --self-test", file=sys.stderr)
        return 2
    cmd = argv[1]
    args = argv[2:]
    src = None
    out_path = None
    module_id = None
    i = 0
    while i < len(args):
        a = args[i]
        if a == "-o" and i + 1 < len(args):
            out_path = args[i + 1]
            i += 2
        elif a == "--module-id" and i + 1 < len(args):
            try:
                module_id = int(args[i + 1], 0) & 0xFFFFFFFF
            except ValueError:
                print(f"wpuasm: bad --module-id {args[i + 1]!r}", file=sys.stderr)
                return 2
            i += 2
        elif src is None and not a.startswith("-"):
            src = a
            i += 1
        else:
            print(f"wpuasm: bad argument {a!r}", file=sys.stderr)
            return 2
    if src is None or (cmd == "asm" and out_path is None):
        print(f"wpuasm: {cmd} needs <input>" +
              (" and -o <output>" if cmd == "asm" else ""), file=sys.stderr)
        return 2
    try:
        with open(src, "rb") as f:
            data = f.read()
    except OSError as e:
        print(f"wpuasm: cannot read {src}: {e.strerror}", file=sys.stderr)
        return 1
    try:
        if cmd == "asm":
            result = assemble(data.decode("utf-8"), module_id)
        else:
            result = disassemble(data).encode("utf-8")
    except (AsmError, UnicodeDecodeError) as e:
        print(f"wpuasm: {e}", file=sys.stderr)
        return 1
    if out_path:
        try:
            with open(out_path, "wb") as f:
                f.write(result)
        except OSError as e:
            print(f"wpuasm: cannot write {out_path}: {e.strerror}",
                  file=sys.stderr)
            return 1
    else:
        sys.stdout.buffer.write(result)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
