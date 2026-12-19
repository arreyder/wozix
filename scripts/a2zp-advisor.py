#!/usr/bin/env python3
"""Read-only Zero-Page promotion advisor for maux 65C02 artifacts (A2-1007).

Ranks non-ZP data symbols as candidates for promotion into zero page by
static bytes saved and, when a cycle profile is supplied, dynamic cycles
saved, each per ZP byte spent. It never modifies code or artifacts.

Inputs (any mix, auto-detected by suffix):
  *.elf           LLVM-MOS ELF: symbols+sizes via llvm-nm, references via
                  llvm-objdump -d (both from toolchains/.install, override
                  with --llvm-dir).
  *.map           LLD map: symbol addresses.
  *.lbl           ca65 label file (`al` lines).
  *_Output.txt    Merlin32 listing (symbol table + asm text).
  *.lst           listing text (ca65/Merlin style asm lines).
  *.json          a2emu65 --profile JSON ({"cycles":N,"samples":[...]})
                  or a2prof ranked JSON ({"functions":[{name,flat_cycles,
                  flat_insns}]}, A2-1442: attributed per-instruction from
                  the enclosing code symbol) or folded text `region:$PC`.
  *.txt           folded profile text lines carrying `region:$ADDR` and a
                  cycle count (also auto-read when given with --profile).

Cycle-profile region labels (folded text is `region:$PC cycles`): the
label is only a tag -- cycles are keyed by PC, so feed the slice whose
PC space matches the artifact. The lab's `watched-sim` writer picks the
label from the live softswitches (`prof[altzp ? 2 : ramrd && bank == 59
? 1 : 0]`):
  k   main zero page, non-ALTZP -- the flat kernel (and any aux bank
      other than 59 while ALTZP is off, which can collide with an
      app's link range)
  v   bank 59 -- the VFS bank
  u   ALTZP -- the userland process's own aux zero page; the Bank-58
      tmpfs backend runs there too
Produce the audit tables with `k` for the kernel, `v` for Bank 59 and
`u` for userland/Bank 58: a mismatched slice can silently attribute
cycles to colliding addresses.

Safety filters (a candidate with any hit is reported blocked, with reasons):
  address_taken   symbol used as an immediate/address operand (`#<sym`,
                  `#>sym`, `#sym`) -- its address escapes to code that a
                  ZP move would break.
  indexed         symbol referenced with ,X/,Y -- array/struct or
                  page-aligned indexed layout a ZP move must rework.
  code_or_smc     symbol is code (nm type T/t/W) or a known code label --
                  self-modifying-code targets and every other code symbol
                  stay absolute.
  reserved_zp     symbol already lives in a reserved ZP range and is not
                  ours to move, or the candidate's size fits no free hole
                  in the allocatable ZP region (see ZP_MAP below).
  no_allocatable_hole  size exceeds the largest contiguous free hole.

ZP ownership (docs/architecture/reentrant-codegen-abi.md,
docs/architecture/minix-v2-phase4-cutover-abi.md, kernel skill):
  llvm target (default): $00-$1F imaginary registers rc0..rc31 (compiler,
    reserved); $60-$FE linker ZP region (.zp.data/.zp.bss) allocatable;
    $20-$5F outside the linker region (not granted); $FF kernel's.
  cc65 target: $80-$BF granted by maux.cfg, $80-$99 runtime (reserved);
    $9A-$BF allocatable; $FF kernel's.
  kernel target: $00-$1F shared rc file, $20-$4F and $60-$9F SmartPort
    clobber zones, $FF kernel LC-bank shadow -- all reserved; the rest of
    $00-$FE minus existing ZP symbols is the allocatable pool a kernel
    change would have to negotiate explicitly (still reported, flagged).
    The kernel table carries a `caveat` field: `check-banked-kernel-abi.py`
    holds the kernel ZP band $D0-$FF at a 3 B floor (holes $F2/$FD/$FE),
    so the negotiated pool is not a budget.

Deny list (reported `blocked(deny_list)` with a `deny_reason`, whatever
the reference analysis says): the fixed Bank-59 ABI page (`bank59_zp_save`,
`bank59_mbox`; the linker's `.bank59_zpsave`/`.bank59_mbox` section names
are dot-prefixed and already excluded) and runtime-owned `_errno`.

Static saving model (65C02): an absolute (3-byte) load/store/compare
operand becomes zero-page (2 bytes): 1 static byte per absolute reference
(`$1234` or `$1234,x/y`), including when the operand is written `$4fb3`
in objdump or a bare symbol in a listing. ZP references (`$12`) save 0.
Dynamic saving: cycles(profile at the referencing PC/instruction) x 1
for the same addressing classes (abs 4c -> zp 3c; abs,X 5c -> zp,X 4c
absent page crossing); immediate/relative/indirect references save 0.

Output: a human table by default plus deterministic JSON with --json
(sorted keys, stable candidate order: dynamic-per-byte desc, then
static-per-byte desc, then name -- byte-identical across runs).
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LLVM = ROOT / "toolchains/.install/llvm-mos-repaired/bin"

# (allocatable ranges, reserved ranges with reasons); ranges are half-open.
ZP_MAP = {
    "llvm": {
        "allocatable": [(0x60, 0xFF)],
        "reserved": [(0x00, 0x20, "imaginary registers rc0..rc31 (compiler)"),
                     (0xFF, 0x100, "kernel $FF (K_LCBANK shadow)")],
        "ungranted": [(0x20, 0x60, "outside linker ZP region $60-$FE")],
    },
    "cc65": {
        "allocatable": [(0x9A, 0xC0)],
        "reserved": [(0x80, 0x9A, "cc65 runtime zeropage $80-$99"),
                     (0xFF, 0x100, "kernel $FF (K_LCBANK shadow)")],
        "ungranted": [(0x00, 0x80, "not granted by maux.cfg ($80-$BF)"),
                      (0xC0, 0xFF, "not granted by maux.cfg ($80-$BF)")],
    },
    "kernel": {
        "allocatable": [(0x00, 0xFF)],
        "reserved": [(0x00, 0x20, "shared rc0..rc31 file"),
                     (0x20, 0x50, "SmartPort clobber $20-$4F"),
                     (0x60, 0xA0, "SmartPort clobber $60-$9F"),
                     (0xFF, 0x100, "kernel $FF (K_LCBANK shadow)")],
        "ungranted": [],
    },
}

MERLIN_RE = re.compile(
    r"^\s*\d+\s*\|\s*\d+\s+(\S+)\s+(\d+)\s*\|\s*(Code|Data)\s*\|[^|]*\|[^|]*\|[^|]*\|\s*([0-9A-Fa-f]{2})/([0-9A-Fa-f]{4})\s*(?::[^|]*)?\|\s?(.*)$")
LBL_RE = re.compile(r"^al\s+[0-9A-Fa-f]{2}([0-9A-Fa-f]{4})\s+\.?\s*(\S+)")
LLD_SYM_RE = re.compile(r"^\s*([0-9A-Fa-f]{4,})\s+[0-9A-Fa-f]{4,}\s+[0-9A-Fa-f]+\s+\d+\s{12,}([A-Za-z_.$][A-Za-z0-9_.$]*)\s*$")
OBJDUMP_RE = re.compile(r"^\s*([0-9a-f]+):\s+(\S+)(?:\s+(.*?))?\s*$")
SYM_TOKEN = re.compile(r"^[A-Za-z_.$][A-Za-z0-9_.$]*$")
PROFILE_LOC_RE = re.compile(r"([A-Za-z0-9_.-]+):\$([0-9A-Fa-f]{1,4})\b")
INT_RE = re.compile(r"\d+")

DATA_TYPES = set("bBdDsSaAgG")
CODE_TYPES = set("tTwW")

# ABI-fixed blocks and runtime-owned symbols: never promotable into a ZP
# pool, whatever the reference analysis says. `_errno` belongs to the
# SDK/libc runtime, not the application; the Bank-59 pair is the fixed
# $BBD0 page (zero-page save + mailbox). The dotted section aliases are
# listed for completeness (leading-dot symbols are skipped anyway).
DENY_LIST = {
    "bank59_zp_save": "Bank-59 ABI zero-page save page ($BBD0) -- fixed address",
    "bank59_mbox": "Bank-59 ABI mailbox ($BBF0) -- fixed address",
    ".bank59_zpsave": "Bank-59 ABI zero-page save page (section alias)",
    ".bank59_mbox": "Bank-59 ABI mailbox (section alias)",
    "_errno": "runtime-owned errno (SDK/libc) -- not the app's to move",
}

KERNEL_ZP_CAVEAT = (
    "kernel target: the reported pool is the negotiated pool, not a budget. "
    "check-banked-kernel-abi.py holds the kernel ZP band $D0-$FF at a 3 B "
    "floor (holes $F2/$FD/$FE), so any promotion there needs a deliberate "
    "floor revision plus IRQ/bank-shadow review."
)


class Symbol:
    __slots__ = ("name", "addr", "size", "kind")

    def __init__(self, name, addr, size=None, kind="data"):
        self.name = name
        self.addr = addr
        self.size = size
        self.kind = kind  # "data" | "code"


class Ref:
    __slots__ = ("addr", "indexed", "immediate_addr", "absolute")

    def __init__(self, addr, indexed=False, immediate_addr=False, absolute=True):
        self.addr = addr
        self.indexed = indexed
        self.immediate_addr = immediate_addr
        self.absolute = absolute


def merge_symbol(symbols, sym):
    old = symbols.get(sym.name)
    if old is None:
        symbols[sym.name] = sym
        return
    if old.size is None:
        old.size = sym.size
    if sym.kind == "code":
        old.kind = "code"


def parse_lbl(path, symbols):
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = LBL_RE.match(line.strip())
        if m:
            merge_symbol(symbols, Symbol(m.group(2), int(m.group(1), 16)))


def parse_map(path, symbols):
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = LLD_SYM_RE.match(line)
        if m:
            addr = int(m.group(1), 16)
            if addr <= 0xFFFF:
                merge_symbol(symbols, Symbol(m.group(2), addr))


def parse_merlin(path, symbols):
    """Returns asm texts (for reference scanning) from a Merlin listing."""
    texts = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        m = MERLIN_RE.match(line)
        if not m:
            continue
        _src, _lineno, kind, _b, addr_hex, rest = m.groups()
        addr = int(addr_hex, 16)
        texts.append((addr, rest))
        if rest and rest[0] not in (" ", "\t", "*", ";"):
            tok = rest.split(None, 1)[0]
            if tok and not tok.startswith(";"):
                merge_symbol(symbols, Symbol(tok, addr,
                                             kind="code" if kind == "Code" else "data"))
    return texts


def llvm_tool(llvm_dir, name):
    p = Path(llvm_dir) / name
    if not p.is_file():
        raise ValueError(f"{name} not found under {llvm_dir} "
                         "(pass --llvm-dir or link toolchains/.install)")
    return str(p)


def parse_elf(path, symbols, refs, llvm_dir):
    nm = subprocess.run([llvm_tool(llvm_dir, "llvm-nm"), "-S", str(path)],
                        capture_output=True, text=True)
    if nm.returncode != 0:
        raise ValueError(f"llvm-nm failed on {path}: {nm.stderr.strip()[:200]}")
    nm_re = re.compile(r"^([0-9a-fA-F]+)\s+(?:([0-9a-fA-F]+)\s+)?([A-Za-z])\s+(.+?)\s*$")
    for line in nm.stdout.splitlines():
        m = nm_re.match(line.strip())
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(2), 16) if m.group(2) else None
        typ = m.group(3)
        name = m.group(4)
        if typ in CODE_TYPES:
            kind = "code"
        elif typ in DATA_TYPES:
            kind = "data"
        else:
            continue
        merge_symbol(symbols, Symbol(name, addr, size, kind))
    dis = subprocess.run([llvm_tool(llvm_dir, "llvm-objdump"), "-d",
                          "--no-show-raw-insn", str(path)],
                         capture_output=True, text=True)
    if dis.returncode != 0:
        raise ValueError(f"llvm-objdump failed on {path}: {dis.stderr.strip()[:200]}")
    return [dis.stdout]


def parse_objdump_text(text, symbols, refs):
    for line in text.splitlines():
        m = OBJDUMP_RE.match(line)
        if not m:
            continue
        pc = int(m.group(1), 16)
        operand = m.group(3) or ""
        scan_operand(pc, operand, symbols, refs)


def scan_operand(pc, operand, symbols, refs):
    """Record references to known symbols in one operand string.

    Handles objdump (`$4fb3 <cur>`, `$4fb3 <cur+0x1>`, `#$8`, `label,x`)
    and listing style (`cur`, `#<cur`, `#>cur`, `cur,x`)."""
    indexed = bool(re.search(r",\s*[xyXY]\s*(?:<|$)", operand))
    names = re.findall(r"<([A-Za-z_.$][A-Za-z0-9_.$]*)", operand)
    for name in names:
        sym = symbols.get(name)
        if sym is None:
            continue
        imm = bool(re.search(r"#\s*\$?[0-9A-Fa-f]*\s*<%s\b" % re.escape(name), operand)) \
            or bool(re.search(r"#_?\s*<%s\b" % re.escape(name), operand))
        absolute = sym.addr >= 0x100
        refs.setdefault(name, []).append(
            Ref(pc, indexed=indexed, immediate_addr=imm, absolute=absolute))
    # Listing style: bare symbol tokens (objdump operands use <sym>, so
    # this only fires on listing text where tokens are unannotated).
    if "<" in operand and "$" in operand:
        return
    body = operand.split(";", 1)[0]
    for tok in re.findall(r"[#<>]?[A-Za-z_.$][A-Za-z0-9_.$]*", body):
        imm = tok.startswith("#")
        name = tok.lstrip("#<>")
        if name not in symbols or name in names:
            continue
        sym = symbols[name]
        idx = bool(re.search(r"%s\s*,\s*[xyXY]\b" % re.escape(name), body))
        refs.setdefault(name, []).append(
            Ref(pc, indexed=idx, immediate_addr=imm, absolute=sym.addr >= 0x100))


def scan_listing(texts, symbols, refs):
    for pc, line in texts:
        if not line or line[0] in ("*", ";"):
            continue
        parts = line.split(None, 1)
        if len(parts) < 2:
            continue
        scan_operand(pc, parts[1], symbols, refs)


def parse_profile(path):
    """Returns {pc: cycles} from a2emu65 JSON or folded text."""
    cycles_by_pc, _funcs = parse_profile_full(path)
    return cycles_by_pc


def parse_profile_full(path):
    """Returns ({pc: cycles}, {function: (flat_cycles, flat_insns)}).

    Accepts a2emu65 JSON ({"samples":[{location,cycles}]}), folded
    `region:$PC cycles` text, and a2prof ranked JSON (the -json Summary:
    functions[{name,flat_cycles,flat_insns}] sorted hottest-first).
    a2prof carries no per-PC cycles, so its per-function flat averages
    are returned separately for attribution in analyze() (A2-1442)."""
    text = path.read_text(encoding="utf-8", errors="replace")
    cycles_by_pc = {}
    funcs = {}
    stripped = text.lstrip()
    if stripped.startswith("{"):
        data = json.loads(text)
        for sample in data.get("samples", []):
            m = PROFILE_LOC_RE.search(str(sample.get("location", "")))
            if m:
                pc = int(m.group(2), 16)
                cycles_by_pc[pc] = cycles_by_pc.get(pc, 0) + int(sample.get("cycles", 0))
        for fn in data.get("functions", []) or []:
            name = fn.get("name")
            if not name or "flat_cycles" not in fn:
                continue
            flat, insns = int(fn.get("flat_cycles", 0)), int(fn.get("flat_insns", 0))
            old = funcs.get(name, (0, 0))
            funcs[name] = (old[0] + flat, old[1] + insns)
        return cycles_by_pc, funcs
    for line in text.splitlines():
        m = PROFILE_LOC_RE.search(line)
        if not m:
            continue
        ints = INT_RE.findall(line)
        if not ints:
            continue
        pc = int(m.group(2), 16)
        cycles_by_pc[pc] = cycles_by_pc.get(pc, 0) + int(ints[-1])
    return cycles_by_pc, funcs


def enclosing_function(pc, code_index):
    """code_index: sorted [(addr, name)] of code symbols; the function
    owning pc is the nearest code symbol at or below it."""
    import bisect
    addrs = [a for a, _ in code_index]
    i = bisect.bisect_right(addrs, pc) - 1
    return code_index[i][1] if i >= 0 else None


def subtract(ranges, lo, hi):
    out = []
    for a, b in ranges:
        if hi <= a or lo >= b:
            out.append((a, b))
            continue
        if a < lo:
            out.append((a, lo))
        if hi < b:
            out.append((hi, b))
    return out


def zp_layout(symbols, target):
    cfg = ZP_MAP[target]
    allocatable = list(cfg["allocatable"])
    reserved = list(cfg["reserved"])
    occupied = []
    for sym in symbols.values():
        if sym.addr < 0x100:
            size = sym.size or 1
            occupied.append((sym.addr, min(0x100, sym.addr + size)))
    holes = list(allocatable)
    for lo, hi, _why in reserved:
        holes = subtract(holes, lo, hi)
    for lo, hi in sorted(occupied):
        holes = subtract(holes, lo, hi)
    total = sum(b - a for a, b in holes)
    largest = max((b - a for a, b in holes), default=0)
    return holes, total, largest


def infer_sizes(symbols):
    """Size = distance to the next symbol in the same region class
    (ZP vs RAM); an isolated symbol gets the minimal size 1. Exact
    sizes come from ELF symbols when available."""
    addrs = sorted({s.addr for s in symbols.values()})
    for sym in symbols.values():
        if sym.size is not None:
            continue
        same = [a for a in addrs if a > sym.addr
                and (a < 0x100) == (sym.addr < 0x100)]
        sym.size = (same[0] - sym.addr) if same else 1


def in_ranges(addr, ranges):
    return any(lo <= addr < hi for lo, hi, *_ in ranges)


def analyze(symbols, refs, cycles_by_pc, target, func_cycles=None):
    # A2-1442: a2prof ranked JSON has no per-PC cycles; attribute a ref
    # with no PC sample the enclosing function's flat per-instruction
    # average (flat_cycles/flat_insns), so hot-function refs rank dynamic
    # instead of reading 0. Per-PC samples always win when present.
    code_index = sorted((s.addr, s.name) for s in symbols.values()
                        if s.kind == "code")
    func_cycles = func_cycles or {}

    def ref_cycles(pc):
        c = cycles_by_pc.get(pc, 0)
        if c:
            return c
        if func_cycles and code_index:
            fn = enclosing_function(pc, code_index)
            flat, insns = func_cycles.get(fn or "", (0, 0))
            if insns:
                return flat // insns
        return 0
    infer_sizes(symbols)
    holes, total_free, largest_hole = zp_layout(symbols, target)
    cfg = ZP_MAP[target]
    cands = []
    for name in sorted(symbols):
        sym = symbols[name]
        if sym.kind == "code":
            continue
        if name.startswith("__") or name.startswith("."):
            continue
        if sym.addr < 0x100:
            # Already in zero page: fine in the allocatable region, but a
            # resident of a reserved range is flagged, not promoted.
            if in_ranges(sym.addr, cfg["reserved"]) and refs.get(name):
                cands.append({
                    "name": name, "address": f"${sym.addr:04X}",
                    "zp_bytes": max(1, sym.size or 1),
                    "references": len(refs[name]),
                    "static_bytes_saved": 0, "dynamic_cycles_saved": 0,
                    "static_per_zp_byte": 0.0, "dynamic_per_zp_byte": 0.0,
                    "status": "blocked", "reasons": ["reserved_zp"],
                })
            continue
        if 0x100 <= sym.addr < 0x200 or sym.addr >= 0xC000:
            continue
        if not sym.size:
            continue
        srefs = refs.get(name, [])
        abs_refs = [r for r in srefs if r.absolute]
        if not abs_refs:
            continue
        reasons = []
        deny_reason = DENY_LIST.get(name)
        if deny_reason:
            reasons.append("deny_list")
        if any(r.immediate_addr for r in srefs):
            reasons.append("address_taken")
        if any(r.indexed for r in srefs if r.absolute):
            reasons.append("indexed")
        if sym.size > largest_hole:
            reasons.append("no_allocatable_hole")
        if in_ranges(sym.addr, cfg["reserved"]):
            reasons.append("reserved_zp")
        static_saved = len(abs_refs)
        dynamic_saved = sum(ref_cycles(r.addr) for r in abs_refs)
        zp_bytes = max(1, sym.size)
        candidate = {
            "name": name,
            "address": f"${sym.addr:04X}",
            "zp_bytes": zp_bytes,
            "references": len(abs_refs),
            "static_bytes_saved": static_saved,
            "dynamic_cycles_saved": dynamic_saved,
            "static_per_zp_byte": round(static_saved / zp_bytes, 4),
            "dynamic_per_zp_byte": round(dynamic_saved / zp_bytes, 4),
            "status": "blocked" if reasons else "safe",
            "reasons": sorted(set(reasons)),
        }
        if deny_reason:
            candidate["deny_reason"] = deny_reason
        cands.append(candidate)
    cands.sort(key=lambda c: (-c["dynamic_per_zp_byte"],
                              -c["static_per_zp_byte"], c["name"]))
    return {
        "target": target,
        "caveat": KERNEL_ZP_CAVEAT if target == "kernel" else None,
        "zp_headroom_bytes": total_free,
        "zp_largest_hole_bytes": largest_hole,
        "zp_holes": [[f"${a:02X}", f"${b - 1:02X}"] for a, b in holes],
        "profile_pcs": len(cycles_by_pc),
        "profile_cycles": sum(cycles_by_pc.values()),
        "candidates": cands,
    }


def render_table(result, top):
    lines = [
        "ZP advisor (target=%s): %d B free, largest hole %d B, profile %d PCs / %d cycles"
        % (result["target"], result["zp_headroom_bytes"],
           result["zp_largest_hole_bytes"], result["profile_pcs"],
           result["profile_cycles"]),
        "%-28s %6s %5s %7s %8s  %s" % ("symbol", "addr", "zpB", "static", "dynamic", "status"),
    ]
    if result.get("caveat"):
        lines.append("caveat: " + result["caveat"])
    for c in result["candidates"][:top]:
        status = c["status"]
        if c["reasons"]:
            status += "(" + ",".join(c["reasons"]) + ")"
        lines.append("%-28s %6s %5d %7d %8d  %s" % (
            c["name"], c["address"], c["zp_bytes"], c["static_bytes_saved"],
            c["dynamic_cycles_saved"], status))
    return "\n".join(lines) + "\n"


def load_artifacts(paths, llvm_dir):
    symbols = {}
    refs = {}
    cycles_by_pc = {}
    func_cycles = {}
    listings = []
    objdump_texts = []
    for path in paths:
        name = path.name
        suffix = path.suffix.lower()
        if suffix == ".elf":
            objdump_texts.extend(parse_elf(path, symbols, refs, llvm_dir))
        elif suffix == ".map":
            parse_map(path, symbols)
        elif suffix == ".lbl":
            parse_lbl(path, symbols)
        elif suffix == ".json":
            pcs, funcs = parse_profile_full(path)
            cycles_by_pc.update(pcs)
            for n, (f, i) in funcs.items():
                old = func_cycles.get(n, (0, 0))
                func_cycles[n] = (old[0] + f, old[1] + i)
        elif name.endswith("_Output.txt") or suffix == ".lst":
            listings.extend(parse_merlin(path, symbols))
            raw = path.read_text(encoding="utf-8", errors="replace")
            if "_Output" not in name:
                # Plain listing: keep lines for the generic scanner.
                for line in raw.splitlines():
                    listings.append((0, line))
        elif suffix == ".txt":
            text = path.read_text(encoding="utf-8", errors="replace")
            if any(OBJDUMP_RE.match(ln) and "<" in ln
                   for ln in text.splitlines()[:200]):
                objdump_texts.append(text)
            else:
                cycles_by_pc.update(parse_profile(path))
        else:
            raise ValueError(f"unsupported artifact: {path}")
    for text in objdump_texts:
        parse_objdump_text(text, symbols, refs)
    scan_listing(listings, symbols, refs)
    return symbols, refs, cycles_by_pc, func_cycles


def self_test():
    """Synthetic controls (A2-1442): an a2prof ranked-JSON fixture must
    attribute non-zero dynamic cycles to a data symbol referenced from
    the known-hot function, per-PC a2emu65/folded inputs must keep
    working and win over the function average when both are present."""
    import tempfile
    ok = True
    def check(label, cond):
        nonlocal ok
        print("  self-test %s: %s" % (label, "PASS" if cond else "FAIL"))
        ok = ok and cond
    symbols = {"hot_loop": Symbol("hot_loop", 0x4000, 16, "code"),
               "cur": Symbol("cur", 0x4500, 2, "data")}
    refs = {"cur": [Ref(0x4002, absolute=True)]}
    with tempfile.TemporaryDirectory(prefix="a2zp-selftest-") as td:
        td = Path(td)
        (td / "ranked.json").write_text(json.dumps({
            "cpu_model": "65C02", "cycles": 10000, "instructions": 1000,
            "functions": [
                {"name": "hot_loop", "flat_cycles": 10000,
                 "cum_cycles": 10000, "flat_insns": 1000, "calls": 3},
                {"name": "cold_fn", "flat_cycles": 50,
                 "cum_cycles": 50, "flat_insns": 50, "calls": 1}]}))
        pcs, funcs = parse_profile_full(td / "ranked.json")
        check("a2prof ranked JSON parsed (no PCs, funcs present)",
              pcs == {} and funcs.get("hot_loop") == (10000, 1000))
        res = analyze(symbols, refs, pcs, "llvm", func_cycles=funcs)
        cand = {c["name"]: c for c in res["candidates"]}
        check("a2prof dynamic attribution non-zero (hot_loop ref -> 10)",
              cand.get("cur", {}).get("dynamic_cycles_saved") == 10)
        (td / "emu.json").write_text(json.dumps(
            {"cycles": 77, "samples": [
                {"location": "main:$4002", "cycles": 77}]}))
        pcs2, _ = parse_profile_full(td / "emu.json")
        res2 = analyze(symbols, refs, pcs2, "llvm", func_cycles=funcs)
        cand2 = {c["name"]: c for c in res2["candidates"]}
        check("a2emu65 per-PC cycles still win over function average",
              pcs2.get(0x4002) == 77
              and cand2.get("cur", {}).get("dynamic_cycles_saved") == 77)
        (td / "folded.txt").write_text("k:$4002 55\n")
        pcs3 = parse_profile(td / "folded.txt")
        check("folded region:$PC input unchanged", pcs3.get(0x4002) == 55)
    print("a2zp-advisor: SELF-TEST %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("artifacts", nargs="*", type=Path,
                    help=".elf/.map/.lbl/*_Output.txt/.lst artifacts, profile .json/.txt")
    ap.add_argument("--self-test", action="store_true",
                    help="run the synthetic a2prof-bridge controls and exit")
    ap.add_argument("--profile", type=Path,
                    help="cycle profile (a2emu65 .json, a2prof ranked .json, "
                         "or folded 'region:$PC cycles' text; "
                         "watched-sim labels: k=main-ZP/non-ALTZP, v=bank 59, "
                         "u=ALTZP userland/Bank-58)")
    ap.add_argument("--target", choices=sorted(ZP_MAP), default="llvm")
    ap.add_argument("--top", type=int, default=20)
    ap.add_argument("--json", action="store_true", help="emit JSON only")
    ap.add_argument("--json-out", type=Path, help="also write JSON to this file")
    ap.add_argument("--llvm-dir", type=Path, default=DEFAULT_LLVM)
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    if not args.artifacts:
        ap.error("at least one artifact is required (or --self-test)")
    try:
        symbols, refs, cycles_by_pc, func_cycles = load_artifacts(
            args.artifacts, args.llvm_dir)
        if args.profile:
            pcs, funcs = parse_profile_full(args.profile)
            for pc, c in pcs.items():
                cycles_by_pc[pc] = cycles_by_pc.get(pc, 0) + c
            for n, (f, i) in funcs.items():
                old = func_cycles.get(n, (0, 0))
                func_cycles[n] = (old[0] + f, old[1] + i)
        result = analyze(symbols, refs, cycles_by_pc, args.target,
                         func_cycles=func_cycles)
    except (OSError, ValueError, KeyError, json.JSONDecodeError) as exc:
        ap.exit(1, f"a2zp-advisor: {exc}\n")
    payload = json.dumps(result, sort_keys=True, indent=1) + "\n"
    if args.json_out:
        args.json_out.write_text(payload, encoding="utf-8")
    if args.json:
        sys.stdout.write(payload)
    else:
        sys.stdout.write(render_table(result, args.top))
    return 0


if __name__ == "__main__":
    sys.exit(main())
