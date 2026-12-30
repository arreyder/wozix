#!/usr/bin/env python3
"""Check emitted MOS binaries. See docs/integration/65c02-code-gate.md."""

import argparse
import collections
import dataclasses
import hashlib
import json
from pathlib import Path
import re
import struct
import sys


# WDC W65C02S datasheet table 5-2. Reject all reserved encodings.
# Modes: implied, immediate, zero page, absolute, relative, bit branch,
# direct indexed X/Y (upper case means absolute), and indirect.
MODES = """
i p - - z z z z i m i - a a a b
r p p - z x x z i Y i - a X X b
a p - - z z z z i m i - a a a b
r p p - x x x z i Y i - X X X b
i p - - - z z z i m i - a a a b
r p p - - x x z i Y i - - X X b
i p - - z z z z i m i - j a a b
r p p - x x x z i Y i - j X X b
r p - - z z z z i m i - a a a b
r p p - x x y z i Y i - a X X b
m p m - z z z z i m i - a a a b
r p p - x x y z i Y i - X X Y b
m p - - z z z z i m i i a a a b
r p p - - x x z i Y i i - X X b
m p - - z z z z i m i - a a a b
r p p - - x x z i Y i - - X X b
""".split()
WIDTH = dict.fromkeys("i", 1) | dict.fromkeys("mpzrxy", 2) | dict.fromkeys("abjXY", 3)
HELPERS = re.compile(
    r"tos[su]?(?:mul|div|mod)eax|(?:u?div|u?mod|u?mul)32(?:by\d+)?|"
    r"__(?:[su]?(?:mul|div|mod|divmod)(?:si|di)\d|"
    r"\w*(?:sf|df)(?:\d|si|di)\w*|float\w*|fix\w*)|"
    r"_?(?:vsnprintf|vsprintf|snprintf|sprintf|v?printf|v?fscanf|v?scanf|strtod|strtof|malloc|calloc)|"
    r"_start|crt0|__libc_start_main"
)


@dataclasses.dataclass(frozen=True)
class Symbol:
    name: str
    address: int
    size: int = 0
    kind: str = ""
    unreferenced: bool = False
    local_elf: bool = False


@dataclasses.dataclass(frozen=True)
class Instruction:
    region: str
    pc: int
    raw: bytes

    @property
    def opcode(self):
        return self.raw[0]

    @property
    def mode(self):
        return MODES[self.opcode]

    @property
    def operand(self):
        return int.from_bytes(self.raw[1:], "little")

    @property
    def next_pc(self):
        return (self.pc + len(self.raw)) & 0xffff

    @property
    def target(self):
        if self.opcode in (0x20, 0x4c):
            return self.operand
        if self.mode in ("r", "b"):
            return (self.next_pc + int.from_bytes(self.raw[-1:], "little", signed=True)) & 0xffff
        return None


class Image:
    def __init__(self, name):
        self.name = name
        self.instructions = {}
        self.symbols = []
        self.ranges = []
        self.data_references = set()
        self.files = []
        self.findings = []
        self.irq_indirect = set()
        self.irq_external = set()

    def report(self, category, message, advisory=False):
        self.findings.append(("WARN" if advisory else "FAIL", category, message))

    def load(self, region, path, origin=None):
        raw = path.read_bytes()
        if not raw:
            raise ValueError(f"empty binary {path}")
        self.files.append((path, len(raw), hashlib.sha256(raw).hexdigest()))
        if origin is not None:
            if origin < 0 or origin + len(raw) > 0x10000:
                raise ValueError(f"{region}: binary exceeds 16-bit address space")
            self.ranges.append((region, origin, origin + len(raw)))
        return raw

    def read_pointers(self, raw):
        # Allow unaligned pointer tables. A coincidental word suppresses
        # an advisory, which is safer than declaring a live symbol dead.
        self.data_references.update(lo | hi << 8 for lo, hi in zip(raw, raw[1:]))

    def decode(self, region, pc, raw, *, single=False):
        if not raw or not 0 <= pc < pc + len(raw) <= 0x10000:
            raise ValueError(f"{region}:{pc:04X}: empty or invalid instruction span")
        offset = 0
        while offset < len(raw):
            address = pc + offset
            opcode = raw[offset]
            length = WIDTH.get(MODES[opcode])
            where = f"{region}:{address:04X}"
            if length is None:
                self.report("opcode", f"{where} reserved W65C02S opcode {opcode:02X}")
                return
            if offset + length > len(raw) or (single and length != len(raw)):
                self.report("opcode", f"{where} opcode {opcode:02X} disagrees with instruction boundary")
                return
            key = region, address
            if key in self.instructions:
                raise ValueError(f"{where}: overlapping code metadata")
            self.instructions[key] = Instruction(region, address, raw[offset:offset + length])
            offset += length


def merlin_image(name, listing, binaries):
    image = Image(name)
    regions = {region: (origin, image.load(region, path, origin))
               for region, path, origin in binaries}
    rows = re.compile(r"^\s*\d+\s*\|[^|]*\|\s*(Code|Data|Empty)\s*\|[^|]*\|[^|]*"
                      r"\|\s*(\d+)\s*\|\s*00/([\da-f]{4})(?:\s*:\s*([^|]*))?\s*\|([^|]*)", re.I)
    scanned = collections.Counter()
    for line in listing.read_text().splitlines():
        match = rows.match(line)
        if not match:
            continue
        kind, size, address, object_bytes, source = match.groups()
        pc, size = int(address, 16), int(size)
        if kind == "Code":
            matches = [(region, pc - origin, binary) for region, (origin, binary) in regions.items()
                       if origin <= pc and pc + size <= origin + len(binary)]
            if len(matches) != 1:
                raise ValueError(f"{listing}: instruction at {pc:04X} has {len(matches)} binary ranges")
            region, offset, binary = matches[0]
            raw = binary[offset:offset + size]
            image.decode(region, pc, raw, single=True)
            if raw != bytes.fromhex(object_bytes):
                image.report("metadata", f"{region}:{pc:04X} differs from {listing.name}")
            scanned[region] += 1
        # Labels start in column one of the source field after the separator.
        symbol = re.match(r" ([A-Za-z_]\w*)\s", source)
        if symbol and not symbol[1].startswith(("ozunid_", "_")):
            image.symbols.append(Symbol(symbol[1], pc, size if kind == "Data" else 0,
                                        "object" if kind == "Data" else ""))
    if set(scanned) != set(regions):
        raise ValueError(f"{listing}: missing code for {set(regions) - set(scanned)}")
    return image


def dbg_records(path):
    records = collections.defaultdict(list)
    fields = re.compile(r'(\w+)=("[^"]*"|[^,]+)')
    for line in path.read_text().splitlines():
        kind, _, values = line.partition("\t")
        records[kind].append({key: value.strip('"') for key, value in fields.findall(values)})
    return records


def ld65_image(name, binary, debug, link_map, data_ranges):
    image = Image(name)
    raw = image.load(name, binary)
    records = dbg_records(debug)
    labels = collections.defaultdict(set)
    for row in records["sym"]:
        if row.get("type") == "lab" and "seg" in row:
            labels[row["name"]].add((row["seg"], int(row["val"], 0)))
    data_by_segment = collections.defaultdict(list)
    for first, end in data_ranges:
        if len(labels[first]) != 1 or len(labels[end]) != 1:
            raise ValueError(f"{debug}: missing or ambiguous data range {first}–{end}")
        (first_segment, left), = labels[first]
        (end_segment, right), = labels[end]
        if first_segment != end_segment or left >= right:
            raise ValueError(f"{debug}: invalid data range {first}–{end}")
        data_by_segment[first_segment].append((left, right))
    spans = collections.defaultdict(list)
    for span in records["span"]:
        spans[span["seg"]].append(span)
    modules = collections.defaultdict(list)
    if link_map:
        for section, start, length in re.findall(
                r"^ +(\w+) +Offs=([0-9A-F]+) +Size=([0-9A-F]+)",
                link_map.read_text(), re.M):
            modules[section].append((int(start, 16), int(length, 16)))
    for segment in records["seg"]:
        if segment["name"] not in {"CODE", "STARTUP", "LOWCODE", "ONCE"} or "ooffs" not in segment:
            continue
        pc, size = int(segment["start"], 0), int(segment["size"], 0)
        offset = int(segment["ooffs"], 0)
        if offset + size > len(raw):
            raise ValueError(f"{debug}: {segment['name']} exceeds the binary")
        # Untyped spans include instructions and containing scopes/macro
        # expansions. Typed spans take precedence, including inline tables.
        flags = bytearray(size)
        if link_map and not modules[segment["name"]]:
            raise ValueError(f"{link_map}: missing modules for {segment['name']}")
        for start, length in modules[segment["name"]]:
            if start + length > size:
                raise ValueError(f"{link_map}: module exceeds {segment['name']}")
            flags[start:start + length] = b"\x01" * length
        for typed in ((True,) if link_map else (False, True)):
            for span in spans[segment["id"]]:
                if ("type" in span) != typed:
                    continue
                start, length = int(span["start"]), int(span["size"])
                if not 0 <= start <= start + length <= size:
                    raise ValueError(f"{debug}: span exceeds {segment['name']}")
                flags[start:start + length] = bytes([not typed]) * length
        for left, right in data_by_segment[segment["id"]]:
            if not pc <= left < right <= pc + size:
                raise ValueError(f"{debug}: data range exceeds {segment['name']}")
            flags[left - pc:right - pc] = bytes(right - left)
            image.read_pointers(raw[offset + left - pc:offset + right - pc])
        for match in re.finditer(rb"\x01+", flags):
            image.decode(name, pc + match.start(), raw[offset + match.start():offset + match.end()])
    static = {row["sym"] for row in records["csym"] if row.get("sc") == "static" and "sym" in row}
    imported = {row.get("exp") for row in records["sym"] if "ref" in row}
    for row in records["sym"]:
        if row.get("type") != "lab" or "seg" not in row:
            continue
        pc, size = int(row["val"], 0), int(row.get("size", "0"))
        is_code = (name, pc) in image.instructions
        kind = "function" if is_code else "object"
        candidate = row["id"] in static or (name.endswith(".drv") and not is_code and size > 0)
        unused = candidate and "ref" not in row and row["id"] not in imported
        image.symbols.append(Symbol(row["name"], pc, size, kind, unused))
    return image


def elf_image(name, binary, elf, origin, data_ranges, copied_code):
    image = Image(name)
    raw = image.load(name, binary)
    data = elf.read_bytes()
    if data[:7] != b"\x7fELF\x01\x01\x01":
        raise ValueError(f"{elf}: expected little-endian ELF32")
    kind, machine, _, _, phoff, shoff, _, _, phents, phnum, shents, shnum, shnames = struct.unpack_from(
        "<HHIIIIIHHHHHH", data, 16)
    if (kind, machine, phents, shents) != (2, 0x1966, 32, 40) or not phnum or not shnum:
        raise ValueError(f"{elf}: expected linked LLVM-MOS ELF32 executable")
    headers = [struct.unpack_from("<8I", data, phoff + i * phents) for i in range(phnum)]
    sections = [struct.unpack_from("<10I", data, shoff + i * shents) for i in range(shnum)]
    name_header = sections[shnames]
    names_offset, names_size = name_header[4:6]
    section_names = data[names_offset:names_offset + names_size]
    inline_data = collections.defaultdict(list)
    anchors = collections.defaultdict(set)
    for _, section_type, _, _, offset, size, link, _, _, entsize in sections:
        if section_type != 2:  # SHT_SYMTAB
            continue
        if entsize != 16 or size % entsize:
            raise ValueError(f"{elf}: invalid symbol table")
        _, _, _, _, strings, length, *_ = sections[link]
        names = data[strings:strings + length]
        for pos in range(offset, offset + size, entsize):
            index, pc, length, info, _, section = struct.unpack_from("<IIIBBH", data, pos)
            if not index or not (0 < section < len(sections) or section == 0xfff1):
                continue
            symbol_name = names[index:names.index(0, index)].decode()
            anchors[symbol_name].add((section, pc))
            if section == 0xfff1:  # SHN_ABS, e.g. the packed LC load address
                continue
            symbol_type = info & 15
            kind = {1: "object", 2: "function"}.get(symbol_type, "")
            local = info >> 4 == 0 and bool(kind) and length > 0
            image.symbols.append(Symbol(symbol_name, pc, length, kind, local_elf=local))
            if length and symbol_type == 1:
                inline_data[section].append((pc, pc + length))

    for left, right in [*data_ranges, ("__init_array_start", "__init_array_end"),
                        ("__fini_array_start", "__fini_array_end")]:
        if not anchors[left] and not anchors[right] and left.startswith(("__init_", "__fini_")):
            continue
        if len(anchors[left]) != 1 or len(anchors[right]) != 1:
            raise ValueError(f"{elf}: missing or ambiguous data range {left}–{right}")
        (section, start), = anchors[left]
        (_, end), = anchors[right]
        if start != end:
            inline_data[section].append((start, end))

    seen_copied = set()
    for index, (section_index, section_type, flags, address, offset, size, *_) in enumerate(sections):
        if section_type != 1 or not flags & 2 or not size:  # PROGBITS, ALLOC
            continue
        section_name = (section_names[section_index:section_names.index(0, section_index)].decode()
                        if section_names else "")
        run_address = int(copied_code.get(section_name, hex(address)), 0)
        if section_name in copied_code:
            seen_copied.add(section_name)
        elif not flags & 4:  # SHF_EXECINSTR
            image.read_pointers(data[offset:offset + size])
            continue
        loads = [p for p in headers if p[0] == 1 and p[1] <= offset
                 and offset + size <= p[1] + p[4] and p[2] + offset - p[1] == address]
        if len(loads) != 1:
            raise ValueError(f"{elf}: executable section at {address:04X} lacks a unique PT_LOAD")
        _, fileoff, _, load_address, *_ = loads[0]
        if section_name == ".lc" and anchors["__maux_lc_lma"]:
            # The maux link script appends TRIM(lc) to TRIM(ram) in the
            # raw BIN, while the ELF PT_LOAD keeps the LC run address.
            (_, load_address), = anchors["__maux_lc_lma"]
            (sig_section, sig_start), = anchors["__maux_lc_sig_lc"]
            if sig_section != index or sig_start != address:
                raise ValueError(f"{elf}: LC signature is outside its expected location")
            inline_data[index].append((sig_start, sig_start + 8))
            fileoff = offset
        start = load_address + offset - fileoff - origin
        if not 0 <= start <= start + size <= len(raw) or offset + size > len(data):
            raise ValueError(f"{elf}: executable section at {address:04X} exceeds the binary")
        if raw[start:start + size] != data[offset:offset + size]:
            image.report("metadata", f"{binary.name}: executable section at {address:04X} differs from ELF")
        code_start = address
        for left, right in sorted(inline_data[index]) + [(address + size, address + size)]:
            if not address <= left <= right <= address + size:
                raise ValueError(f"{elf}: object exceeds executable section")
            if left > code_start:
                image.decode(name, run_address + code_start - address,
                             raw[start + code_start - address:start + left - address])
            image.read_pointers(raw[start + left - address:start + right - address])
            code_start = max(code_start, right)
    if copied_code.keys() - seen_copied:
        raise ValueError(f"{elf}: missing copied code sections {copied_code.keys() - seen_copied}")
    return image


def analyze(image, policy, strict_advisories=False):
    if not image.instructions:
        if not image.findings:
            image.report("metadata", "no instructions found")
        return

    names = collections.defaultdict(set)
    objects = collections.defaultdict(set)
    indexed_objects = set(policy.get("index_objects", []))
    referenced = image.data_references.copy()
    ending_at = {}
    for symbol in image.symbols:
        names[symbol.name].add(symbol.address)
        if symbol.kind == "object" and symbol.size and symbol.name in indexed_objects:
            objects[symbol.address].add((symbol.name, symbol.size))
    missing = indexed_objects - {name for matches in objects.values() for name, _ in matches}
    if missing:
        raise ValueError(f"{image.name}: indexed objects without sizes: {', '.join(sorted(missing))}")
    for ins in image.instructions.values():
        ending_at[ins.region, ins.next_pc] = ins
        if ins.target is not None:
            referenced.add(ins.target)
        if ins.mode in "azxXyYp":
            referenced.add(ins.operand)

    def address(name):
        values = names[name]
        if len(values) != 1:
            raise ValueError(f"{image.name}: policy symbol {name} has {len(values)} definitions")
        return next(iter(values))

    def advisory(category, message):
        image.report(category, message, advisory=not strict_advisories)

    hot = {address(symbol): symbol for symbol in policy.get("hot", [])}
    hot_ranges = [(address(first), address(end), first) for first, end in policy.get("hot_ranges", [])]
    if any(lo >= hi for lo, hi, _ in hot_ranges):
        raise ValueError(f"{image.name}: invalid hot range")
    for ins in image.instructions.values():
        if ins.mode == "r" and ins.target <= ins.pc and ins.next_pc >> 8 != ins.target >> 8:
            loop = hot.get(ins.target) or next(
                (label for lo, hi, label in hot_ranges if lo <= ins.target <= ins.pc < hi), None)
            if loop:
                advisory("page", f"{ins.region}:{ins.pc:04X} back edge to {loop} "
                         f"({ins.target:04X}) crosses a page from {ins.next_pc:04X}")
        if ins.mode not in "xXyY":
            continue
        prior = ending_at.get((ins.region, ins.pc))
        if not prior or prior.opcode != (0xa2 if ins.mode in "xX" else 0xa0):
            continue
        # Immediate load followed by a direct indexed access proves the
        # index on that fall-through edge. Dynamic indexes are left alone.
        base, index = ins.operand, prior.operand
        if ins.mode in "xy" and base + index > 0xff:
            image.report("index", f"{ins.region}:{ins.pc:04X} zero-page base {base:02X} + {index} wraps")
        if len(objects[base]) == 1:
            symbol, length = next(iter(objects[base]))
            if index >= length:
                image.report("index", f"{ins.region}:{ins.pc:04X} {symbol}[{index}] outside {length} bytes")

    expected = set(policy.get("expected_helpers", []))
    for helper in sorted(name for name in names if HELPERS.fullmatch(name) and name not in expected):
        advisory("helper", f"linked runtime helper {helper}")

    # LLVM-MOS can form the two bytes of a pointer across a short run of
    # arithmetic. Nearby immediate loads are evidence of a possible use.
    split_references = set()
    recent = collections.deque()
    region = None
    for ins in sorted(image.instructions.values(), key=lambda current: (current.region, current.pc)):
        if ins.region != region:
            recent.clear()
            region = ins.region
        while recent and ins.pc - recent[0].pc > 24:
            recent.popleft()
        if ins.opcode in (0xa0, 0xa2, 0xa9):  # LDY/LDX/LDA immediate
            for prior in recent:
                split_references.add(prior.operand | ins.operand << 8)
                split_references.add(ins.operand | prior.operand << 8)
            recent.append(ins)
        if ins.opcode in (0x00, 0x40, 0x4c, 0x60, 0x6c, 0x7c, 0x80, 0xdb):
            recent.clear()
    protected = set(policy.get("keep", []))
    watched = set(policy.get("dead_watch", []))
    for symbol in sorted(set(image.symbols), key=lambda s: (s.name, s.address, s.size)):
        if symbol.name in protected or not (
                symbol.unreferenced or symbol.local_elf or symbol.name in watched):
            continue
        # Linked code alone cannot prove absence of address-taken references.
        # ld65 can supply source references. For explicitly watched symbols
        # also check encoded direct and split-immediate references.
        machine_ref = symbol.address in split_references or any(
            pc in referenced for pc in range(symbol.address, symbol.address + max(1, symbol.size)))
        if not machine_ref:
            advisory("dead", f"{symbol.name} at {symbol.address:04X} has no recorded reference")

    check_irq(image, policy, address)


def check_irq(image, policy, address):
    if not policy.get("irq"):
        return
    resident = set(policy["resident"])
    instructions = {}
    for (region, pc), ins in image.instructions.items():
        # Cutover artifacts can overlap live LC code at the same address.
        if region not in resident:
            continue
        if pc in instructions:
            raise ValueError(f"ambiguous resident IRQ address {pc:04X}")
        instructions[pc] = ins
    roots = [(address(name), name) for name in policy["irq"]]
    banked = [(int(left, 0), int(right, 0)) for left, right in policy.get("banked_ranges", [])]
    gateways = {(address(site), address(target))
                for site, target in policy.get("trampolines", {}).items()}
    external = {int(value, 0): reason for value, reason in policy.get("irq_external", {}).items()}
    for gateway, target in sorted(gateways):
        if gateway not in instructions or instructions[gateway].region not in resident:
            raise ValueError(f"{image.name}: trampoline at {gateway:04X} lacks resident code")
        if instructions[gateway].target != target:
            raise ValueError(f"{image.name}: trampoline at {gateway:04X} no longer targets {target:04X}")
    vectors = {address(name): {address(target) for target in targets}
               for name, targets in policy.get("vectors", {}).items()}
    for ins in instructions.values():
        # Resolve the kernel's adjacent immediate low/high vector stores
        # from machine code. Keep policy targets for runtime-installed or
        # initially populated vectors whose values this pattern cannot show.
        if ins.opcode != 0xa9:
            continue
        low_store = instructions.get(ins.next_pc)
        if not low_store or low_store.opcode != 0x8d or low_store.operand not in vectors:
            continue
        high = instructions.get(low_store.next_pc)
        high_store = instructions.get(high.next_pc) if high else None
        if (high and high.opcode == 0xa9 and high_store and high_store.opcode == 0x8d
                and high_store.operand == low_store.operand + 1):
            vectors[low_store.operand].add(ins.operand | high.operand << 8)
    for pc, name in roots:
        if pc not in instructions or instructions[pc].region not in resident:
            image.report("irq", f"root {name} ({pc:04X}) lacks resident code")
            continue
        pending = [pc]
        visited = set()
        while pending:
            current = pending.pop()
            if current in visited:
                continue
            visited.add(current)
            ins = instructions[current]
            target = ins.target
            targets = [] if target is None else [target]
            if ins.opcode in (0x6c, 0x7c):
                if ins.opcode == 0x6c and ins.operand in vectors:
                    targets.extend(sorted(vectors[ins.operand]))
                else:
                    image.irq_indirect.add((ins.pc, ins.operand))
            if ins.opcode not in (0x00, 0x40, 0x4c, 0x60, 0x6c, 0x7c, 0x80, 0xdb):
                targets.append(ins.next_pc)
            for destination in targets:
                if (ins.pc, destination) in gateways:
                    continue
                region = (instructions[destination].region if destination in instructions
                          else next((r for r, lo, hi in image.ranges if lo <= destination < hi), None))
                if ((region is not None and region not in resident)
                        or any(lo <= destination < hi for lo, hi in banked)):
                    image.report("irq", f"{name} reaches {ins.region}:{ins.pc:04X} -> "
                                 f"{destination:04X} ({region or 'banked range'})")
                elif destination in instructions:
                    pending.append(destination)
                elif destination != ins.next_pc or destination == ins.target:
                    if destination in external:
                        image.irq_external.add((ins.pc, destination, external[destination]))
                    else:
                        image.report("irq", f"{name} reaches {ins.region}:{ins.pc:04X} -> "
                                     f"{destination:04X} without resident code or an external contract")


def read_image(spec, root):
    name = spec["name"]
    form = spec["format"]
    if form == "merlin":
        binaries = [(segment, root / path, int(origin, 0))
                    for segment, path, origin in spec["binaries"]]
        image = merlin_image(name, root / spec["listing"], binaries)
        for extension in spec.get("ld65_extensions", []):
            extra = read_image(extension, root)
            image.instructions.update(extra.instructions)
            image.symbols.extend(extra.symbols)
            image.files.extend(extra.files)
            image.findings.extend(extra.findings)
            image.data_references.update(extra.data_references)
        return image
    if form == "ld65":
        link_map = root / spec["map"] if "map" in spec else None
        return ld65_image(name, root / spec["binary"], root / spec["debug"], link_map,
                          spec.get("data_ranges", []))
    if form == "elf":
        return elf_image(name, root / spec["binary"], root / spec["elf"],
                         int(spec["origin"], 0), spec.get("data_ranges", []),
                         spec.get("copied_code", {}))
    raise ValueError(f"{name}: unknown metadata format {form}")


# ---- 16-bit poll() timeout narrowing guard (A2-1553) ---------------------
# On the guest sizeof(int) == 2, so `(int)(wide * 50UL ...)` fed to poll()
# wraps negative for production timeouts (300 s -> 300000 ms -> -27680)
# and poll() then blocks forever.  Flag an `(int)(...UL...)` cast that
# reaches poll()'s timeout argument, directly or through a variable;
# the sanctioned pattern is an explicit int16_t clamp such as
# ci_poll_ms() in apps/maux/crtidle_core.h.  Non-poll UL casts (e.g. a
# millisecond return value) are not timeouts and stay out of scope.

def _blank_comments(text):
    def blank(match):
        return "".join("\n" if ch == "\n" else " " for ch in match.group(0))
    text = re.sub(r"/\*.*?\*/", blank, text, flags=re.S)
    return re.sub(r"//[^\n]*", blank, text)


def _split_args(text, open_paren):
    """Split the call at text[open_paren] == '(' on top-level commas."""
    depth, args, start = 0, [], open_paren + 1
    for pos in range(open_paren, len(text)):
        if text[pos] == "(":
            depth += 1
        elif text[pos] == ")":
            depth -= 1
            if depth == 0:
                args.append(text[start:pos])
                return args
        elif text[pos] == "," and depth == 1:
            args.append(text[start:pos])
            start = pos + 1
    return args


def find_poll_narrowing(text):
    """Return [(line, message)] for UL casts reaching poll() timeouts."""
    stripped = _blank_comments(text)
    findings = []
    bad_vars = {}
    for stmt in re.finditer(r"[^;]*;", stripped, flags=re.S):
        body = stmt.group(0)
        cast = re.search(r"\(int\)\s*\(.*?\dUL\b", body, flags=re.S)
        if cast:
            assigns = list(re.finditer(r"([A-Za-z_]\w*)\s*=(?!=)", body[:cast.start()]))
            if assigns:
                line = stripped.count("\n", 0, stmt.start() + cast.start()) + 1
                bad_vars[assigns[-1].group(1)] = line
    for call in re.finditer(r"\bpoll\s*\(", stripped):
        args = _split_args(stripped, call.end() - 1)
        if len(args) < 3:
            continue
        timeout = args[2].strip()
        line = stripped.count("\n", 0, call.start()) + 1
        if re.search(r"\(int\)\s*\(.*?\dUL\b", timeout, flags=re.S):
            findings.append((line, "unguarded (int)(...UL...) poll() timeout cast; "
                                   "use an int16_t clamp such as ci_poll_ms()"))
        elif re.fullmatch(r"[A-Za-z_]\w*", timeout) and timeout in bad_vars:
            findings.append((bad_vars[timeout],
                             f"unguarded (int)(...UL...) timeout variable '{timeout}' "
                             f"reaches poll() at line {line}; use an int16_t clamp "
                             "such as ci_poll_ms()"))
    return findings


SOURCE_SCAN_DIRS = ("apps/maux", "sdk/maux")

# A2-1601: a feature-test macro must precede every system header; the A2-1546
# help-sweep inserted `#include "cli_help.h"` (which includes <string.h>) above
# `_GNU_SOURCE`/`_POSIX_C_SOURCE` in five tools and broke their host builds.
FEATURE_MACROS = ("_GNU_SOURCE", "_POSIX_C_SOURCE", "_DEFAULT_SOURCE", "_XOPEN_SOURCE")
INCLUDE_ORDER_DIR = "apps/maux"


def find_include_order(text):
    """Return [(line, message)] for feature-test macros defined after an include."""
    stripped = _blank_comments(text)
    first_include = None
    findings = []
    for n, line in enumerate(stripped.splitlines(), 1):
        if first_include is None and re.match(r"\s*#\s*include\b", line):
            first_include = n
        m = re.match(r"\s*#\s*define\s+(\w+)", line)
        if m and m.group(1) in FEATURE_MACROS and first_include is not None:
            findings.append((n, "#define %s after the first #include (line %d); the "
                               "feature-test macro must precede every system header"
                               % (m.group(1), first_include)))
    return findings


def scan_include_order(root):
    """Live scan of apps/maux/*.c; returns [(path, line, message)]."""
    findings = []
    directory = Path(root) / INCLUDE_ORDER_DIR
    if not directory.is_dir():
        return findings
    for path in sorted(directory.glob("*.c")):
        for line, message in find_include_order(path.read_text(errors="replace")):
            findings.append((path, line, message))
    return findings


def include_order_self_test(root):
    bad = ('#include "cli_help.h"\n'
           '#if !defined(__MOS__)\n#define _GNU_SOURCE\n#endif\n')
    good = ('#if !defined(__MOS__)\n#define _GNU_SOURCE\n#endif\n'
            '#include "cli_help.h"\n')
    late_posix = '#include <errno.h>\n#define _POSIX_C_SOURCE 200809L\n'
    comment_only = '/* #include <x.h> */\n#define _GNU_SOURCE\n'
    cases = [("feature macro after an include is detected", bad, True),
             ("feature macro before the includes passes", good, False),
             ("late _POSIX_C_SOURCE is detected", late_posix, True),
             ("an include inside a comment is not an include", comment_only, False)]
    failures = 0
    for name, source, want in cases:
        got = find_include_order(source)
        ok = bool(got) == want
        failures += not ok
        print(f"{'ok' if ok else 'FAIL'}  self-test: {name}"
              + (f" ({got[0][0]}: {got[0][1]})" if got else ""))
    live = scan_include_order(root)
    for path, line, message in live:
        print(f"FAIL  include-order live scan: {path}:{line}: {message}")
    failures += bool(live)
    print(f"include-order self-test: {'FAIL' if failures else 'PASS'} "
          f"({failures} failures, {len(live)} live findings)")
    return failures


def scan_poll_narrowing(root):
    """Live-tree scan; returns [(path, line, message)]."""
    findings = []
    for rel in SOURCE_SCAN_DIRS:
        directory = Path(root) / rel
        if not directory.is_dir():
            continue
        for path in sorted(directory.rglob("*")):
            if path.suffix not in {".c", ".h"}:
                continue
            for line, message in find_poll_narrowing(path.read_text(errors="replace")):
                findings.append((path, line, message))
    return findings


def poll_narrowing_self_test(root):
    bad_old_mshwrap = (
        "void f(void) {\n"
        "  int ms = left >= tot ? 0 : (int)(((tot - left) * 50UL + 2UL) / 3UL);\n"
        "  poll(pfd, 2, ms);\n"
        "}\n")
    bad_direct = "void f(void) { poll(pfd, 2, (int)(ticks * 1000UL / 60UL)); }\n"
    good_clamped = (
        "void f(void) {\n"
        "  int ms = ci_poll_ms(timeout_s, last_key, now);\n"
        "  poll(pfd, 2, ms);\n"
        "}\n")
    good_non_poll = "int elapsed(void) { return (int)((now - t0) * 1000UL / 60UL); }\n"
    cases = [("old mshwrap pattern detected", bad_old_mshwrap, True),
             ("direct poll() cast detected", bad_direct, True),
             ("clamped ci_poll_ms() pattern passes", good_clamped, False),
             ("non-poll UL cast passes", good_non_poll, False)]
    failures = 0
    for name, source, want in cases:
        got = find_poll_narrowing(source)
        ok = bool(got) == want
        failures += not ok
        print(f"{'ok' if ok else 'FAIL'}  self-test: {name}"
              + (f" ({got[0][0]}: {got[0][1]})" if got else ""))
    live = scan_poll_narrowing(root)
    for path, line, message in live:
        print(f"FAIL  live scan: {path}:{line}: {message}")
    failures += bool(live)
    print(f"poll-narrowing self-test: {'FAIL' if failures else 'PASS'} "
          f"({failures} failures, {len(live)} live findings)")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, nargs="?", default=None)
    parser.add_argument("--root", type=Path, default=Path.cwd())
    parser.add_argument("--strict-advisories", action="store_true")
    parser.add_argument("--driver-dir", type=Path,
                        help="require a manifest entry for every built .drv in this directory")
    parser.add_argument("--self-test", action="store_true",
                        help="run the poll-narrowing guard self-test plus the live source scan")
    parser.add_argument("--source-scan", action="store_true",
                        help="only run the live poll-narrowing source scan under --root")
    args = parser.parse_args()
    if args.self_test:
        return bool(poll_narrowing_self_test(args.root) +
                    include_order_self_test(args.root))
    if args.source_scan:
        live = scan_poll_narrowing(args.root)
        for path, line, message in live:
            print(f"FAIL  {path}:{line}: {message}")
        print(f"poll-narrowing source scan: {'FAIL' if live else 'PASS'} ({len(live)} findings)")
        live_order = scan_include_order(args.root)
        for path, line, message in live_order:
            print(f"FAIL  {path}:{line}: {message}")
        print(f"include-order source scan: {'FAIL' if live_order else 'PASS'} "
              f"({len(live_order)} findings)")
        return bool(live + live_order)
    if args.manifest is None:
        parser.error("manifest is required unless --self-test or --source-scan is given")
    try:
        specs = json.loads(args.manifest.read_text())
        if not isinstance(specs, list) or not specs:
            raise ValueError("manifest must contain at least one artifact")
        if args.driver_dir is not None:
            directory = (args.root / args.driver_dir).resolve()
            emitted = {path.resolve() for path in directory.glob("*.drv")}
            declared = {(args.root / spec["binary"]).resolve() for spec in specs
                        if spec.get("binary", "").endswith(".drv")}
            if not emitted or emitted != declared:
                missing = ", ".join(sorted(path.name for path in emitted - declared))
                extra = ", ".join(sorted(path.name for path in declared - emitted))
                raise ValueError(f"driver roster differs (undeclared: {missing or 'none'}, "
                                 f"missing: {extra or 'none'})")
        failures = warnings = 0
        for spec in specs:
            image = read_image(spec, args.root)
            analyze(image, spec, args.strict_advisories)
            for path, size, digest in image.files:
                print(f"{size:6d} B  {digest}  {path}")
            for level, category, message in dict.fromkeys(image.findings):
                print(f"{level} {image.name} [{category}] {message}")
                failures += level == "FAIL"
                warnings += level == "WARN"
            for pc, operand in sorted(image.irq_indirect):
                print(f"INFO {image.name} [irq] unresolved indirect jump at {pc:04X} via {operand:04X}")
            for pc, target, reason in sorted(image.irq_external):
                print(f"INFO {image.name} [irq] external target at {pc:04X} -> {target:04X} ({reason})")
            count = sum(len(ins.raw) for ins in image.instructions.values())
            print(f"{image.name}: {len(image.instructions)} instructions, {count} code bytes, "
                  f"{len(image.irq_indirect)} unresolved IRQ indirect sites")
        print(f"65C02 code gate: {'FAIL' if failures else 'PASS'} ({failures} failures, {warnings} warnings)")
        return bool(failures)
    except (OSError, ValueError, KeyError, IndexError, struct.error, TypeError) as error:
        print(f"65C02 code gate: FAIL [metadata] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
