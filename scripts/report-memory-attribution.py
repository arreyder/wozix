#!/usr/bin/env python3
"""Report linked byte use for a built direct maux image and its tools."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re
import runpy

ROOT = Path(__file__).resolve().parents[1]
LLD = re.compile(r"^\s*([a-fA-F0-9]+)\s+[a-fA-F0-9]+\s+([a-fA-F0-9]+)\s+(\d+)( +)(\S.*)$")
CA65 = re.compile(r"^(\w+) +([0-9A-F]{6}) +[0-9A-F]{6} +([0-9A-F]{6}) +[0-9A-F]{5}$", re.M)


def summarize(name, bounds, spans, banked=False):
    """Spans are (address, size, category). Bounds are half-open."""
    totals = dict.fromkeys(("code", "static_ram", "zp", "alignment"), 0)
    cursor = bounds[0] if bounds else 0
    free = 0
    for addr, size, kind in sorted(spans):
        if addr < cursor or (bounds and addr + size > bounds[1]):
            raise ValueError(f"{name}: overlapping or out-of-range span at ${addr:04X}")
        free = max(free, addr - cursor)
        totals[kind] += size
        cursor = addr + size
    return dict(subsystem=name, **totals,
                banked_ram=sum(totals.values()) - totals["alignment"] if banked else 0,
                largest_free=max(free, bounds[1] - cursor) if bounds else None)


def merlin(direct):
    kernel = direct / "maux"
    build = kernel / "build"
    ledger = runpy.run_path(str(kernel / "scripts/kledger.py"))
    listing = build / "MAUXPLAY.SYSTEM_Output.txt"
    try:
        rows, sym = ledger["read_listing"](listing)
    except ledger["LedgerError"] as exc:
        raise ValueError(f"{listing}: {exc}") from exc
    regions = [
        ("flat", 0x2000, sym["KSEG_LOW"], sym["PT_HOLD"], "MAUXPLAY.SYSTEM"),
        ("LSEG", sym["LSEG_ORG"], sym["LSEG_END"], 0x1B00, "MAUXPLAY_LSEG"),
        ("LSEG2", sym["LSEG2_ORG"], sym["LSEG2_END"], sym["KSEG_ORG"], "MAUXPLAY_LSEG2"),
        ("KSEG", sym["KSEG_ORG"], sym["KSEG_END"], 0xE000, "MAUXPLAY_KSEG"),
        ("CSEG (build artifact)", sym["CSEG_ORG"], sym["CSEG_END"], sym["CSEG_END"], "MAUXPLAY_CSEG"),
    ]
    result = []
    modules = defaultdict(lambda: defaultdict(int))
    for name, start, end, limit, binary in regions:
        image = (build / binary).read_bytes()
        spans = []
        for row in rows:
            if row.ltype == "Dum" or not row.size or row.addr is None or not start <= row.addr < end:
                continue
            kind = ledger["classify"](row)
            off = row.addr - start
            if not kind or row.obj != image[off:off + row.size]:
                raise ValueError(f"{binary}: listing mismatch at ${row.addr:04X}")
            category = {"code": "code", "pad": "alignment"}.get(kind, "static_ram")
            spans.append((row.addr, row.size, category))
            modules[(name, Path(row.path).name)][category] += row.size
        if sum(size for _, size, _ in spans) != end - start or any(image[end - start:]):
            raise ValueError(f"{binary}: listing and image extents differ")
        result.append(summarize(name, (start, limit), spans, banked=name not in ("flat", "LSEG")))

    # Merlin prints the low kernel scratch chain as literal additions.
    expr = re.search(r"^\s*KBSS_END = (.+)$", listing.read_text(), re.M)[1]
    terms = expr.translate(str.maketrans("", "", "{} ")).split("+")
    if int(terms[0][1:], 16) != sym["KBSS"]:
        raise ValueError("KBSS expression has an unexpected base")
    size = sum(int(term) for term in terms[1:])
    result.append(summarize("kernel low scratch", None, [(sym["KBSS"], size, "static_ram")]))
    zp_start, zp_end = sym["P_PTR1"], sym["K_LCBANK"] + 1
    result.append(summarize("kernel high ZP reserve", (zp_start, zp_end),
                            [(zp_start, zp_end - zp_start, "zp")]))
    detail = [dict(region=region, module=module, **counts)
              for (region, module), counts in sorted(modules.items())]
    return result, detail


def ca65_map(path):
    text = path.read_text()
    segments = {name: (int(addr, 16), int(size, 16))
                for name, addr, size in CA65.findall(text)}
    if not segments:
        raise ValueError(f"{path}: no ld65 segments")
    fills = defaultdict(int)
    for section, size in re.findall(
        r"^\s+(\w+) +Offs=\w+ +Size=\w+ +Align=\w+ +Fill=([0-9A-F]+)",
        text, re.M,
    ):
        fills[section] += int(size, 16)
    return segments, fills


def charge_alignment(row, fills, section, kind):
    padding = fills[section]
    row[kind] -= padding
    row["alignment"] += padding


def cc65_tool(path):
    segments, fills = ca65_map(path)
    spans = []
    kinds = {}
    for name, (addr, size) in segments.items():
        if not size or name == "ZEROPAGE":
            continue
        kind = "code" if name in ("STARTUP", "LOWCODE", "ONCE", "CODE") else "static_ram"
        spans.append((addr, size, kind))
        kinds[name] = kind
    # sdk/maux/cc65/maux.cfg, with its default 2 KiB stack reserve.
    name = f"{path.stem} (cc65)"
    ram = summarize(f"{name} / ram", (0x0800, 0xB700), spans, banked=True)
    for section, kind in kinds.items():
        charge_alignment(ram, fills, section, kind)
        ram["banked_ram"] -= fills[section]
    addr, size = segments.get("ZEROPAGE", (0x80, 0))
    zp = summarize(f"{name} / zp", (0x80, 0xC0), [(addr, size, "zp")])
    charge_alignment(zp, fills, "ZEROPAGE", "zp")
    return [zp, ram]


def direct_glue(direct):
    obj = direct / "obj"
    segments, fills = ca65_map(obj / "direct.map")
    labels = {name: int(value, 16) for value, name in
              re.findall(r"^al ([0-9A-F]{6}) \.(\S+)$", (obj / "direct.lbl").read_text(), re.M)}
    if segments["IBSS"] != (labels["__IBSS_RUN__"], labels["__IBSS_SIZE__"]):
        raise ValueError("direct.map and direct.lbl disagree about IBSS")
    cfg = (ROOT / "os/maux/direct/direct.cfg").read_text()
    bounds = {name: (int(start, 16), int(start, 16) + int(size, 16))
              for name, start, size in re.findall(
                  r"(\w+):\s+start = \$([0-9A-F]+), size = \$([0-9A-F]+)", cfg)}
    code = {"CODE", "ICODE", "VFSBOOT", "SPBOOT"}
    groups = [
        ("VRES", "VRES", ("VHDR", "CODE", "DATA")),
        ("__init", "INIT", ("IHDR", "ICODE", "VFSBOOT", "IDATA")),
        ("__init BSS", "IBSSM", ("IBSS",)),
        ("__init buffers", "IBUFM", ("IBUF",)),
        ("SmartPort boot template", "UNUSED", ("SPBOOT",)),
    ]
    result = []
    for name, region, sections in groups:
        spans = [(addr, size, "code" if section in code else "static_ram")
                 for section in sections if section in segments
                 for addr, size in [segments[section]]]
        if not spans:
            continue
        row = summarize(name, bounds[region], spans)
        for section in sections:
            charge_alignment(row, fills, section, "code" if section in code else "static_ram")
        result.append(row)
    copyin = (obj / "copyin.lc").stat().st_size
    cfg = (ROOT / "os/maux/direct/copyin.cfg").read_text()
    start, size = (int(value, 16) for value in re.search(
        r"start = \$([0-9A-F]+), size = \$([0-9A-F]+)", cfg).groups())
    abi = start + size
    # The second staged page contains bulk I/O, outside the socket ABI.
    cfg = (ROOT / "os/maux/direct/bulkio.cfg").read_text()
    bulk_start, bulk_size = (int(value, 16) for value in re.search(
        r"start = \$([0-9A-Fa-f]+), size = \$([0-9A-Fa-f]+)", cfg).groups())
    bulk_end = bulk_start + bulk_size
    stage = (obj / "copyin.page").read_bytes()
    result.append(summarize("COPYIN LC", (start, abi), [(start, copyin, "code")], banked=True))
    # The rest of the first page is the socket ABI (os/maux/direct/drv/sock-abi.md).
    result.append(summarize("LC socket ABI reserve", (abi, bulk_start),
                            [(abi, bulk_start - abi, "static_ram")], banked=True))
    if len(stage) == bulk_start - start and not (obj / "bulkio.lc").exists():
        return result  # Legacy direct image with only the COPYIN page.
    bulk = (obj / "bulkio.lc").read_bytes()
    if len(stage) != bulk_end - start or stage[bulk_start - start:] != bulk.ljust(bulk_size, b"\0"):
        raise ValueError("staged bulk I/O page differs from the linked binary")
    # Old bulkio kept its count scratch as a .byte after the code (.pages);
    # current bulkio holds it in ZP (BULK_PAGES), so the whole page is code.
    pages = re.search(r"^al ([0-9A-F]{6}) \.pages$", (obj / "bulkio.lbl").read_text(), re.M)
    scratch = int(pages[1], 16) if pages else bulk_start + len(bulk)
    result.append(summarize("LC bulk I/O", (bulk_start, bulk_end),
                            [(bulk_start, scratch - bulk_start, "code"),
                             (scratch, bulk_start + len(bulk) - scratch, "static_ram")], banked=True))
    return result


def lld_regions(path, configs):
    """Read output sections and retain padding confirmed by input alignment."""
    regions = defaultdict(list)
    section = None
    previous = 0
    for line in path.read_text().splitlines():
        match = LLD.match(line)
        if not match:
            continue
        vma, raw_size, align, indent, name = match.groups()
        addr, size, align = int(vma, 16), int(raw_size, 16), int(align)
        if len(indent) == 1:
            section = None
            if "=" in name or not name.startswith("."):
                continue
            for region, (start, end) in configs.items():
                if start <= addr < end and size:
                    kind = "zp" if region == "zp" else "code" if name in (
                        ".text", ".lc", ".maux_entry", ".bank59_entry", ".bank59_p1tpl",
                    ) else "static_ram"
                    section = (region, addr, size, kind)
                    prior = regions[region]
                    end_of_prior = prior[-1][0] + prior[-1][1] if prior else start
                    if align > 1 and end_of_prior < addr == (end_of_prior + align - 1) // align * align:
                        prior.append([end_of_prior, addr - end_of_prior, "alignment", 0])
                    prior.append([addr, size, kind, 0])
                    previous = addr
                    break
        elif section and len(indent) == 9 and size and ":(" in name:
            region, start, extent, _ = section
            if align > 1 and previous < addr and addr == (previous + align - 1) // align * align:
                if addr + size <= start + extent:
                    regions[region][-1][3] += addr - previous
            previous = addr + size
    if not regions["ram"]:
        raise ValueError(f"{path}: no LLD output sections in the RAM window")
    return regions


def linker_bounds(cfg):
    return {name: (int(start, 16), int(start, 16) + int(size, 16))
            for name, start, size in re.findall(
                r"(\w+)\s*(?:\([^)]*\))?\s*:\s*ORIGIN = (0x\w+),\s*LENGTH = (0x\w+)",
                cfg.read_text())}


def linked(path, cfg, name):
    bounds = linker_bounds(cfg)
    regions = lld_regions(path, bounds)
    result = []
    for region, limits in bounds.items():
        spans = regions[region]
        row = summarize(f"{name} / {region}", limits,
                        [(addr, size, kind) for addr, size, kind, _ in spans],
                        banked=region != "zp")
        for _, _, kind, padding in spans:
            row[kind] -= padding
            row["alignment"] += padding
            if region != "zp":
                row["banked_ram"] -= padding
        result.append(row)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--json", action="store_true")
    parser.add_argument("--kernel-only", action="store_true")
    args = parser.parse_args()
    direct = args.build / "direct"
    try:
        rows, detail = merlin(direct)
        rows.extend(direct_glue(direct))
        rows.extend(linked(direct / "obj/b59.map", ROOT / "os/maux/direct/b59.ld", "Bank 59 VFS"))
        if not args.kernel_only:
            for directory in ("bin/maux", "netd"):
                for path in sorted((args.build / directory).glob("*.map")):
                    rows.extend(cc65_tool(path))
            for path in sorted((args.build / "bin/maux-llvm").glob("*.map")):
                lc = re.search(r"\s\.lc\s*$", path.read_text(), re.M)
                cfg = ROOT / "sdk/maux/llvm-mos" / ("link-lc.ld" if lc else "link.ld")
                rows.extend(linked(path, cfg, path.stem))
    except (OSError, ValueError, TypeError, KeyError) as exc:
        parser.exit(1, f"memory attribution: {exc}\n")
    if args.json:
        print(json.dumps(dict(subsystems=rows, kernel_modules=detail), indent=2))
    else:
        print(f"{'Subsystem':36} {'Code':>7} {'Static RAM':>10} {'ZP':>5} "
              f"{'Banked RAM':>10} {'Alignment':>9} {'Largest free':>12}")
        for row in rows:
            free = row["largest_free"] if row["largest_free"] is not None else "n/a"
            print(f"{row['subsystem']:36} {row['code']:7} {row['static_ram']:10} "
                  f"{row['zp']:5} {row['banked_ram']:10} {row['alignment']:9} {free:>12}")


if __name__ == "__main__":
    main()
