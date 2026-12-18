#!/usr/bin/env python3
"""Cross-binary symbol/size/cycle hotspot map (HOST-only, deterministic).

Parses LLVM-MOS/LLD .map files, cc65/ld65 .map+.lbl files and retained
a2prof profile summaries across all built /bin/* artifacts, aggregates
shared symbols by category, and emits benchmarks/bin-hotspot-map.{json,md}.
Output contains no timestamps or absolute paths, so repeated runs over the
same artifacts are byte-identical.

Artifact discovery (first existing roots win, de-duplicated by binary name):
  --root DIR (repeatable) > $A2_HOTSPOT_BUILD_ROOT > <repo>/build/bin
  > ../a2-1382/build/bin (sibling of this worktree, the MAME-qualified base)
Missing artifact roots or profiles are recorded, never fatal.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

# Ordered classification rules: first match wins. Patterns are matched
# case-insensitively against the symbol with leading underscores stripped.
CATEGORY_RULES = [
    ("crypto-sha256", r"^(sha256|sha1|md5|hmac|aes|crypto)|sha256|sha1|md5"),
    ("crc32-checksum", r"crc32|crc16|crc_|checksum|adler|fnv"),
    ("compression", r"zx02|inflate|deflate|gzip|compress|unlz|lz4|xz_|zstd|packbits|uncompress"),
    ("math32-div-mul", r"(__)?(udiv|div|mul|mod)(si|di|sf|df)|__l?(div|mul|mod)|long.*(div|mul)|__shiftsi|__ashlsi|__lshrsi"),
    ("regex", r"regex|regcomp|regexec|regmatch|fnmatch"),
    ("json", r"json|jsmn|cjson"),
    ("dns-network", r"dns|resolve|gethostbyname|getaddrinfo|socket|sock_|chip_|rc_dns|maux_resolve|ifconfig|httpget|telnet|_tcp|_udp"),
    ("sort", r"qsort|bsort|heapsort|mergesort|sort"),
    ("string-memory", r"^(memcpy|memmove|memset|memcmp|memchr|strcpy|strncpy|strcat|strncat|strcmp|strncmp|strlen|strchr|strrchr|strstr|strtok|strdup|memcpy_|__memcpy)"),
    ("syscalls", r"^maux_|^SYS_|__syscall|syscall|_kstat|kstat|_spawn|_fork"),
]
COMPILED_RULES = [(name, re.compile(pat, re.I)) for name, pat in CATEGORY_RULES]
CATEGORIES = [n for n, _ in COMPILED_RULES] + ["other"]
OFFLOAD_CATEGORIES = {"crypto-sha256", "crc32-checksum", "compression",
                      "math32-div-mul", "dns-network", "json", "regex"}
LIBMAUX_CATEGORIES = {"syscalls", "string-memory", "math32-div-mul",
                      "crc32-checksum", "sort"}


def classify(symbol):
    s = symbol.lstrip("_")
    for name, rx in COMPILED_RULES:
        if rx.search(s):
            return name
    return "other"


def _hex(s):
    try:
        return int(s, 16)
    except (TypeError, ValueError):
        return 0


# ---- LLVM-MOS / LLD .map -------------------------------------------------
LLD_LINE = re.compile(r"^\s*([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+(\d+)\s+(.*\S)\s*$")
SECTION_SYM = re.compile(r"\(\.(?:text|data|bss|rodata)(?:\.([A-Za-z_.$][\w.$]*))?\)\s*$")
SYMBOL_ONLY = re.compile(r"^[A-Za-z_.$][\w.$]*$")


def parse_map_text(text):
    """Return [{symbol,size,addr}] from an LLD map.

    An input-section line ``path.o:(.text.foo)`` carries the size; the
    following bare symbol line names the symbol (size 0). Sections whose
    name already embeds the symbol use it directly. Assignment lines
    (``sym = ...``) and PROVIDE lines are skipped.
    """
    out = []
    pending = None  # (size, addr, section_symbol)
    seen = set()

    def emit(sym, size, addr):
        if not sym or "=" in sym or "(" in sym or sym.startswith("."):
            return
        key = (sym, addr)
        if key in seen:
            return
        seen.add(key)
        out.append({"symbol": sym, "size": size, "addr": addr})

    for line in text.splitlines():
        m = LLD_LINE.match(line)
        if not m:
            pending = None
            continue
        size = _hex(m.group(3))
        rest = m.group(5).strip()
        if rest.startswith("<internal>"):
            pending = None
            continue
        if ":(" in rest and (".o:" in rest or ".a(" in rest or rest.endswith(")")):
            sm = SECTION_SYM.search(rest)
            pending = (size, m.group(1), sm.group(1) if sm and sm.group(1) else None)
            if pending[2]:
                emit(pending[2], size, pending[1])
                pending = ("skip", pending[2])
            continue
        if SYMBOL_ONLY.match(rest):
            if pending is not None and pending[0] == "skip":
                if rest != pending[1]:
                    emit(rest, 0, m.group(1))
                pending = None
            elif pending is not None:
                emit(rest, pending[0], pending[1])
                pending = None
            else:
                emit(rest, 0, m.group(1))
            continue
        pending = None
    return out


# ---- cc65 / ld65 .map ----------------------------------------------------
CC65_MOD = re.compile(r"^(.+):\s*$")
CC65_SEC = re.compile(r"^\s+(\S+)\s+Offs=([0-9A-Fa-f]+)\s+Size=([0-9A-Fa-f]+)")


def parse_cc65_map_text(text):
    """Return [{symbol,size,addr}] from a ca65/ld65 map (module:section)."""
    out = []
    module = None
    for line in text.splitlines():
        mm = CC65_MOD.match(line)
        if mm and not line.startswith((" ", "\t")) and "Offs=" not in line:
            module = Path(mm.group(1)).name
            # strip archive member: lib.a(_foo.o) -> _foo.o -> _foo
            module = re.sub(r".*?\((.*?)\)$", r"\1", module)
            module = re.sub(r"\.(o|c|s|obj)$", "", module)
            continue
        sm = CC65_SEC.match(line)
        if sm and module:
            sym = module
            out.append({"symbol": sym, "size": _hex(sm.group(3)),
                        "addr": sm.group(2), "section": sm.group(1)})
    return out


# ---- ca65 .lbl ------------------------------------------------------------
LBL_LINE = re.compile(r"^\s*al\s+([0-9A-Fa-f]+)\s+(\S+)\s*$")


def parse_lbl_text(text):
    """Return [{symbol,size:0,addr}] from a ca65 .lbl file."""
    out, seen = [], set()
    for line in text.splitlines():
        m = LBL_LINE.match(line)
        if m and (m.group(2), m.group(1)) not in seen:
            seen.add((m.group(2), m.group(1)))
            out.append({"symbol": m.group(2), "size": 0, "addr": m.group(1)})
    return out


# ---- llvm-nm fallback -----------------------------------------------------
def parse_nm_text(text):
    """Parse ``llvm-nm -S`` output: addr size type name."""
    out = []
    for line in text.splitlines():
        parts = line.split()
        if len(parts) == 4 and re.fullmatch(r"[0-9a-fA-F]+", parts[0]) \
                and re.fullmatch(r"[0-9a-fA-F]+", parts[1]):
            if parts[2] in "TtDdBbRr" and not parts[3].startswith("."):
                out.append({"symbol": parts[3], "size": _hex(parts[1]),
                            "addr": parts[0]})
    return out


def run_llvm_nm(path, nm):
    try:
        r = subprocess.run([str(nm), "-S", str(path)], capture_output=True,
                           text=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return []
    return parse_nm_text(r.stdout) if r.returncode == 0 else []


def find_llvm_nm(roots):
    cands = [os.environ.get("LLVM_NM", ""), str(REPO / "toolchains/.install/llvm-mos-repaired/bin/llvm-nm"),
             str(REPO / "toolchains/.install/llvm-mos/bin/llvm-nm"),
             str(REPO.parent / "a2-1382/toolchains/.install/llvm-mos-repaired/bin/llvm-nm")]
    for c in cands:
        if c and Path(c).is_file():
            return Path(c)
    return None


# ---- a2prof profile summaries --------------------------------------------
HOTSPOT_KEYS = {"hotspots", "hotspot", "symbols", "profile", "a2prof", "entries"}
CYCLE_KEYS = ("cycles", "cycle_count", "count", "flat_cycles")
AUX_CTX = re.compile(r"^aux\.b[0-9A-Fa-f]{2}:")


def profile_symbol(name):
    """Normalize an a2prof function name for cross-binary matching.

    a2prof qualifies a function with its memory context when the symbol is
    unknown or bank-scoped (``aux.b11:expand_into``); a maux tool executes in
    an aux bank, so the tool's own functions arrive with that prefix and must
    be stripped to match the linked-binary symbol.  Kernel/flat names
    (``lc.main:copy``, ``main:$1000``) keep their context: they are not
    /bin/* symbols and must not mis-attach to a same-named tool symbol.
    """
    return AUX_CTX.sub("", name)


def _num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def extract_profile_hotspots(obj):
    """Collect [{symbol,cycles}] from a parsed a2prof-ish JSON value.

    A real a2prof summary is read from its own keys first, flat cycles only:

      functions[]      {name, flat_cycles, cum_cycles, ...}  (whole capture)
      mark_windows[]   {top_functions: [{name, cycles}...]}  (per-window top)

    When a summary carries `functions`, the `mark_windows` top lists are the
    same cycles in another view and must NOT be counted again, so the
    recognized dict returns after one of them.  Other JSON the lab has
    retained (older hotspot-shaped exports) keeps going through the generic
    walker, whose cycle keys now include `flat_cycles`; only entries under
    hotspot-shaped keys (hotspots/symbols/profile/a2prof/entries) count, so
    unrelated benchmark JSONs with incidental name/count fields are not
    mistaken for profiles.
    """
    found = []

    def add(sym, cyc):
        if isinstance(sym, str) and _num(cyc):
            found.append({"symbol": profile_symbol(sym), "cycles": cyc})

    def walk(v, hot=False):
        if isinstance(v, dict):
            fns = v.get("functions")
            if isinstance(fns, list) and any(
                    isinstance(e, dict) and ("flat_cycles" in e or "cum_cycles" in e)
                    for e in fns):
                for e in fns:
                    if isinstance(e, dict) and "name" in e:
                        add(e["name"], e.get("flat_cycles"))
                return
            wins = v.get("mark_windows")
            if isinstance(wins, list):
                for w in wins:
                    if not isinstance(w, dict):
                        continue
                    for e in w.get("top_functions") or []:
                        if isinstance(e, dict):
                            add(e.get("name"), e.get("cycles"))
                if any("top_functions" in w for w in wins if isinstance(w, dict)):
                    return
            sym = v.get("symbol") or v.get("name") or v.get("func") or v.get("function")
            cyc = next((v[k] for k in CYCLE_KEYS if k in v), None)
            if hot and isinstance(sym, str) and _num(cyc):
                found.append({"symbol": profile_symbol(sym), "cycles": cyc})
                return
            for k, x in v.items():
                walk(x, hot or str(k).lower() in HOTSPOT_KEYS)
        elif isinstance(v, list):
            for x in v:
                walk(x, hot)

    walk(obj)
    return found


def load_profiles(search_roots):
    sources, cycles = [], defaultdict(float)
    for root in search_roots:
        if not Path(root).is_dir():
            continue
        for p in sorted(Path(root).rglob("*.json")):
            if "node_modules" in p.parts or p.name == "bin-hotspot-map.json":
                continue
            try:
                data = json.loads(p.read_text(errors="ignore"))
            except (ValueError, OSError):
                continue
            hits = extract_profile_hotspots(data)
            if hits:
                sources.append(str(p.relative_to(REPO)) if p.is_relative_to(REPO) else p.name)
                for h in hits:
                    cycles[h["symbol"].lstrip("_")] += h["cycles"]
    return sources, dict(sorted(cycles.items()))


# ---- discovery -------------------------------------------------------------
def bin_name(path):
    n = path.name
    for suf in (".bin.elf", ".elf", ".bin", ".map", ".lbl", ".dbg"):
        if n.endswith(suf):
            n = n[: -len(suf)]
            break
    return n


def default_roots(explicit):
    roots = []
    if explicit:
        roots += explicit
    env = os.environ.get("A2_HOTSPOT_BUILD_ROOT")
    if env:
        roots.append(env)
    roots += [str(REPO / "build/bin"), str(REPO.parent / "a2-1382/build/bin")]
    out, seen = [], set()
    for r in roots:
        p = Path(r)
        if p.is_dir() and str(p.resolve()) not in seen:
            seen.add(str(p.resolve()))
            out.append(p)
    return out


def collect_binaries(roots):
    """Map binary name -> {kind, symbols:[{symbol,size,addr}]}.

    Preference per binary: LLD .map > cc65 .map > llvm-nm on .elf.
    ca65 .lbl files are collected separately (kernel objects, size 0).
    """
    nm = find_llvm_nm(roots)
    found = {}   # name -> (priority, kind, entries)
    elfs = {}

    def offer(name, prio, kind, entries):
        if name not in found or prio < found[name][0]:
            found[name] = (prio, kind, entries)

    for root in roots:
        for sub in sorted(p for p in root.iterdir() if p.is_dir()):
            for p in sorted(sub.glob("*.map")):
                text = p.read_text(errors="ignore")
                entries = parse_map_text(text)
                if entries:
                    offer(bin_name(p), 1, "lld-map", entries)
                else:
                    entries = parse_cc65_map_text(text)
                    if entries:
                        offer(bin_name(p), 2, "cc65-map", entries)
            for p in sorted(sub.glob("*.elf")):
                elfs.setdefault(bin_name(p), p)
            for p in sorted(sub.glob("*.bin")):
                elfs.setdefault(bin_name(p), p)
        for p in sorted(root.glob("*.map")):
            entries = parse_map_text(p.read_text(errors="ignore"))
            if entries:
                offer(bin_name(p), 1, "lld-map", entries)
    for name, p in sorted(elfs.items()):
        if name not in found and nm and p.suffix == ".elf":
            entries = run_llvm_nm(p, nm)
            if entries:
                offer(name, 3, "llvm-nm", entries)
    lbl = {}
    for root in roots:
        objroot = root.parent / "direct/obj"
        for base in {root, objroot}:
            if base.is_dir():
                for p in sorted(base.rglob("*.lbl")):
                    lbl.setdefault(bin_name(p), parse_lbl_text(p.read_text(errors="ignore")))
    binaries = {n: {"kind": v[1],
                    "symbols": sorted(v[2], key=lambda e: (e["symbol"], e["addr"]))}
                for n, v in sorted(found.items())}
    return binaries, {k: sorted(v, key=lambda e: (e["symbol"], e["addr"]))
                      for k, v in sorted(lbl.items())}


def aggregate(binaries, profile_cycles, total_cycles=0):
    by_symbol = {}
    per_category = {c: {"total_bytes": 0, "symbols": 0, "callers": set(),
                        "cycles": 0}
                    for c in CATEGORIES}
    for bname in sorted(binaries):
        for e in binaries[bname]["symbols"]:
            sym = e["symbol"]
            cat = classify(sym)
            rec = by_symbol.setdefault(sym, {
                "symbol": sym, "category": cat, "total_bytes": 0,
                "callers": {}, "cycles": profile_cycles.get(sym.lstrip("_"), 0)})
            rec["total_bytes"] += e["size"]
            rec["callers"][bname] = rec["callers"].get(bname, 0) + e["size"]
            per_category[cat]["total_bytes"] += e["size"]
            per_category[cat]["callers"].add(bname)
    syms = list(by_symbol.values())
    for r in syms:
        r["caller_count"] = len(r["callers"])
        r["callers"] = dict(sorted(r["callers"].items()))
        r["cycles_pct"] = (round(100.0 * r["cycles"] / total_cycles, 2)
                            if total_cycles else 0.0)
    for c, v in per_category.items():
        v["symbols"] = sum(1 for r in syms if r["category"] == c)
        v["cycles"] = sum(r["cycles"] for r in syms if r["category"] == c)
        v["cycles_pct"] = (round(100.0 * v["cycles"] / total_cycles, 2)
                            if total_cycles else 0.0)
        v["caller_binaries"] = sorted(v.pop("callers"))
    syms.sort(key=lambda r: (-r["total_bytes"], -r["caller_count"], r["symbol"]))
    return syms, per_category


def rank(symbols, categories, top=5, cycles_first=False):
    cand = [r for r in symbols if r["category"] in categories]
    if cycles_first:
        # A2-1618: with a real profile the offload list ranks measured 65C02
        # cycles first, then linked-size breadth as the tie-break.
        cand.sort(key=lambda r: (-r.get("cycles", 0),
                                 -(r["total_bytes"] * (1 + r["caller_count"])),
                                 r["symbol"]))
    else:
        cand.sort(key=lambda r: (-(r["total_bytes"] * (1 + r["caller_count"])),
                                 -r.get("cycles", 0), r["symbol"]))
    return cand[:top]


def _rec(r):
    return {"symbol": r["symbol"], "category": r["category"],
            "total_bytes": r["total_bytes"], "caller_count": r["caller_count"],
            "cycles": r["cycles"], "cycles_pct": r["cycles_pct"],
            "callers": sorted(r["callers"])}


def build_report(binaries, lbl, profile_sources, profile_cycles, total_cycles=0):
    symbols, per_category = aggregate(binaries, profile_cycles, total_cycles)
    offload = rank(symbols, OFFLOAD_CATEGORIES, cycles_first=bool(total_cycles))
    libmaux = rank(symbols, LIBMAUX_CATEGORIES)
    cycle_weighted = sorted(
        [r for r in symbols if r["cycles"]],
        key=lambda r: (-r["cycles"], -r["total_bytes"], r["symbol"]))[:15]
    return {
        "schema": 1,
        "binaries": {n: {"/bin/" + n: v}["/bin/" + n] for n, v in binaries.items()},
        "binary_count": len(binaries),
        "categories": per_category,
        "symbols": symbols,
        "ca65_lbl_objects": {k: len(v) for k, v in lbl.items()},
        "profile_sources": sorted(profile_sources),
        "profile_cycles": profile_cycles,
        "profile_total_cycles": total_cycles,
        "cycle_weighted_top15": [_rec(r) for r in cycle_weighted],
        "recommendations": {
            "a2cogs_rp2350_offload_top5": [_rec(r) for r in offload],
            "libmaux_optimization_top5": [_rec(r) for r in libmaux],
        },
    }


def render_md(report):
    total = report.get("profile_total_cycles", 0)
    L = ["# Cross-Binary Hotspot Map (A2-1392, HOST-only)", "",
         f"Binaries scanned: {report['binary_count']} · "
         f"Symbols: {len(report['symbols'])} · "
         f"Profiles: {len(report['profile_sources'])} source(s)"
         + (f", {total} profiled cycles" if report['profile_sources']
            else " (none retained; cycle column is 0)"),
         "", "## Category totals", "",
         "| Category | Total linked bytes | Cycles | % cycles | Symbols | Caller binaries |",
         "|---|---:|---:|---:|---:|---:|"]
    for c in CATEGORIES:
        v = report["categories"][c]
        L.append(f"| {c} | {v['total_bytes']} | {v['cycles']} | {v['cycles_pct']:.2f}% "
                 f"| {v['symbols']} | {len(v['caller_binaries'])} |")
    for title, key in (("A2CoGS/RP2350 offload candidates (top 5)",
                       "a2cogs_rp2350_offload_top5"),
                      ("libmaux size/cycle optimization candidates (top 5)",
                       "libmaux_optimization_top5")):
        L += ["", f"## {title}", "",
              "| # | Symbol | Category | Total bytes | Callers | Cycles | % cycles |",
              "|---:|---|---|---:|---:|---:|---:|"]
        for i, r in enumerate(report["recommendations"][key], 1):
            L.append(f"| {i} | {r['symbol']} | {r['category']} | {r['total_bytes']} "
                     f"| {r['caller_count']} | {r['cycles']} | {r['cycles_pct']:.2f}% |")
    L += ["", "## Top symbols by measured cycles (top 15)", "",
          "| Symbol | Category | Cycles | % cycles | Total bytes | Callers |",
          "|---|---|---:|---:|---:|---:|"]
    for r in report["cycle_weighted_top15"]:
        L.append(f"| {r['symbol']} | {r['category']} | {r['cycles']} "
                 f"| {r['cycles_pct']:.2f}% | {r['total_bytes']} | {r['caller_count']} |")
    L += ["", "## Top symbols by total linked bytes", "",
          "| Symbol | Category | Total bytes | Callers | Cycles | % cycles |",
          "|---|---|---:|---:|---:|---:|"]
    for r in report["symbols"][:25]:
        L.append(f"| {r['symbol']} | {r['category']} | {r['total_bytes']} "
                 f"| {r['caller_count']} | {r['cycles']} | {r['cycles_pct']:.2f}% |")
    L += ["", "## Per-binary caller index (top symbols)", ""]
    for name in sorted(report["binaries"]):
        top = sorted(report["binaries"][name]["symbols"],
                     key=lambda e: (-e["size"], e["symbol"]))[:3]
        joined = ", ".join(f"{e['symbol']} ({e['size']} B)" for e in top)
        L.append(f"- `/bin/{name}` ({report['binaries'][name]['kind']}): {joined}")
    L.append("")
    return "\n".join(L)


# ---- self-test ------------------------------------------------------------

SELF_LLD = """     VMA      LMA     Size Align Out     In      Symbol
       0        0        0     1 PROVIDE(__rc0 = 0x00)
     800      800        3     1 .maux_entry
     8b0      8b0       10     1         /x/crt0.o:(.text.maux_syscall_a)
     8bf      8bf       0d     1         /x/libmaux.a(crc16.o):(.text.maux__crc16)
     900      900       40     1         /x/httpget.bin.lto.o:(.text.chip_dns)
     940      940       0     1                 chip_dns
     960      960       18     1         /x/libc.a(sha256.o):(.text)
     960      960        0     1                 sha256_init
"""

SELF_CC65 = """
somewhere:
    CODE Offs=000800 Size=0010
"""

SELF_LBL = "al 00E149 .tmpfs_bulk_bank\nal ZZ nothex\n"
SELF_NM = "00000800 00000010 T maux_syscall\n00000810 00000020 t helper_local\n00000830 00000040 U undefined_sym\n"
SELF_A2PROF = {
    "cpu_model": "65C02", "cycles": 400,
    "functions": [
        {"name": "aux.b04:crc16", "flat_cycles": 100, "cum_cycles": 120, "calls": 7},
        {"name": "aux.b04:memcpy", "flat_cycles": 300, "cum_cycles": 300},
    ],
    "mark_windows": [
        {"kernel": 0, "top_functions": [{"name": "crc16", "cycles": 100}]},
        {"kernel": 1, "top_functions": [{"name": "crc16", "cycles": 100}]},
    ],
}
SELF_WINDOWS_ONLY = {
    "mark_windows": [
        {"kernel": 0, "top_functions": [{"name": "__mulsi3", "cycles": 40},
                                          {"name": "__udivsi3", "cycles": 10}]},
        {"kernel": 1, "top_functions": [{"name": "__mulsi3", "cycles": 60}]},
    ]
}
SELF_LEGACY = {"hotspots": [{"symbol": "__mulsi3", "cycles": 5},
                            {"name": "qsort", "count": 9}]}


def self_test():
    checks = []

    def check(label, cond):
        checks.append((label, bool(cond)))

    m = {e["symbol"]: e for e in parse_map_text(SELF_LLD)}
    check("lld: section-embedded symbol sized", m.get("maux_syscall_a", {}).get("size") == 0x10)
    check("lld: bare symbol inherits input-section size", m.get("maux__crc16", {}).get("size") == 0x0D)
    check("lld: section symbol direct", m.get("chip_dns", {}).get("size") == 0x40)
    check("lld: generic .text + bare symbol", m.get("sha256_init", {}).get("size") == 0x18)
    check("lld: PROVIDE skipped", not any(e["symbol"].startswith("__rc") for e in parse_map_text(SELF_LLD)))
    check("lld: empty map -> []", parse_map_text("") == [])
    check("cc65: Offs/Size parsed", parse_cc65_map_text(SELF_CC65)[0]["size"] == 0x10)
    check("lbl: label + addr", parse_lbl_text(SELF_LBL)[0] == {"symbol": ".tmpfs_bulk_bank", "size": 0, "addr": "00E149"})

    nm = parse_nm_text(SELF_NM)
    check("nm: T/t kept, U dropped", [e["symbol"] for e in nm] == ["maux_syscall", "helper_local"])

    hots = extract_profile_hotspots(SELF_A2PROF)
    check("a2prof: functions flat_cycles read", {h["symbol"]: h["cycles"] for h in hots} ==
          {"crc16": 100, "memcpy": 300})
    check("a2prof: aux context prefix stripped, kernel kept",
          profile_symbol("aux.b11:expand_into") == "expand_into"
          and profile_symbol("lc.main:copy") == "lc.main:copy")
    check("a2prof: mark_windows not double counted", len(hots) == 2)
    wins = extract_profile_hotspots(SELF_WINDOWS_ONLY)
    check("a2prof: windows fallback sums by symbol",
          {(h["symbol"], h["cycles"]) for h in wins} == {
              ("__mulsi3", 40), ("__mulsi3", 60), ("__udivsi3", 10)})
    legacy = {(h["symbol"], h["cycles"]) for h in extract_profile_hotspots(SELF_LEGACY)}
    check("legacy hotspot shape kept", legacy == {("__mulsi3", 5), ("qsort", 9)})
    check("classify: div/mul family", classify("__udivmodsi4") == "math32-div-mul")
    check("classify: crc family", classify("_maux__crc16") == "crc32-checksum")

    binaries = {
        "alpha": {"kind": "lld-map", "symbols": [
            {"symbol": "__mulsi3", "size": 100, "addr": "800"},
            {"symbol": "crc16", "size": 50, "addr": "900"},
            {"symbol": "memcpy", "size": 40, "addr": "A00"},
        ]},
        "beta": {"kind": "lld-map", "symbols": [
            {"symbol": "__mulsi3", "size": 100, "addr": "800"},
        ]},
    }
    # profile keys are stored with leading underscores stripped (see
    # load_profiles), which is the lookup aggregate uses
    pc = {"mulsi3": 140, "crc16": 60}
    syms, cats = aggregate(binaries, pc, total_cycles=200)
    by = {r["symbol"]: r for r in syms}
    check("aggregate: bytes summed across callers", by["__mulsi3"]["total_bytes"] == 200)
    check("aggregate: caller count", by["__mulsi3"]["caller_count"] == 2)
    check("aggregate: cycles pct", by["__mulsi3"]["cycles_pct"] == 70.0 and by["crc16"]["cycles_pct"] == 30.0)
    check("aggregate: category cycles", cats["math32-div-mul"]["cycles"] == 140)
    check("aggregate: size-only pct zero",
          {r["cycles_pct"] for r in aggregate(binaries, {})[0]} == {0.0})
    check("rank: size-first without cycles",
          [r["symbol"] for r in rank(syms, {"math32-div-mul", "crc32-checksum"})][0] == "__mulsi3")
    check("rank: cycles-first with cycles",
          [r["symbol"] for r in rank(syms, {"math32-div-mul", "crc32-checksum"}, cycles_first=True)][0] == "__mulsi3")

    rep = build_report(binaries, {}, ["w00.json"], pc, total_cycles=200)
    check("report: legacy keys kept", set(rep["recommendations"]) == {
        "a2cogs_rp2350_offload_top5", "libmaux_optimization_top5"})
    check("report: total cycles field", rep["profile_total_cycles"] == 200)
    check("report: cycle-weighted table", rep["cycle_weighted_top15"][0]["symbol"] == "__mulsi3")
    md1 = render_md(rep)
    check("md: % cycles column present", "% cycles" in md1 and "70.00%" in md1)
    check("md: deterministic", md1 == render_md(build_report(binaries, {}, ["w00.json"], pc, total_cycles=200)))
    rep0 = build_report(binaries, {}, [], {})
    check("report: size-only mode still works", rep0["profile_total_cycles"] == 0
          and rep0["cycle_weighted_top15"] == [])

    bad = [label for label, ok in checks if not ok]
    for label, ok in checks:
        if not ok:
            print("FAIL: %s" % label)
    print("gen-bin-hotspot-map --self-test: %s (%d checks)" %
          ("PASS" if not bad else "FAIL", len(checks)))
    return 1 if bad else 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--root", action="append", default=[],
                    help="build/bin root (repeatable); default: discovered roots")
    ap.add_argument("--profile-root", action="append", default=[],
                    help="root scanned for retained a2prof JSON summaries")
    ap.add_argument("--out-dir", default=str(REPO / "benchmarks"))
    ap.add_argument("--self-test", action="store_true",
                    help="run the deterministic in-process unit checks and exit")
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    roots = default_roots(args.root)
    binaries, lbl = collect_binaries(roots)
    proots = args.profile_root or [str(REPO / "benchmarks"),
                                   str(REPO.parent / "a2-1382/benchmarks")]
    sources, cycles = load_profiles(proots)
    total_cycles = sum(cycles.values())
    if isinstance(total_cycles, float) and total_cycles.is_integer():
        total_cycles = int(total_cycles)
    report = build_report(binaries, lbl, sources, cycles, total_cycles)
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    (out / "bin-hotspot-map.json").write_text(
        json.dumps(report, sort_keys=True, indent=2) + "\n")
    (out / "bin-hotspot-map.md").write_text(render_md(report))
    print(f"binaries={report['binary_count']} symbols={len(report['symbols'])} "
          f"profiles={len(sources)} cycles={total_cycles}")
    for key in ("a2cogs_rp2350_offload_top5", "libmaux_optimization_top5"):
        for r in report["recommendations"][key]:
            print(f"{key}: {r['symbol']} [{r['category']}] "
                  f"bytes={r['total_bytes']} callers={r['caller_count']} "
                  f"cycles={r['cycles']} ({r['cycles_pct']:.2f}%)")
    for r in report["cycle_weighted_top15"][:5]:
        print(f"cycle-weighted: {r['symbol']} [{r['category']}] "
              f"cycles={r['cycles']} ({r['cycles_pct']:.2f}%)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
