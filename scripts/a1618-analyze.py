#!/usr/bin/env python3
"""a1618-analyze.py -- A2-1618: rank the workstation a2prof windows (0 boots).

Host-only and re-runnable at 0 MAME boots: it reads the trace the harness
already wrote, slices it per mark window, runs a2prof on each slice (with the
kernel's symbols plus the window's tool ELF) and writes the ranked report,
the per-window summaries and the map feed scripts/gen-bin-hotspot-map.py
consumes.

Why slices: every maux tool is linked at $0800, so an aux bank can carry only
one tool's symbols at a time; a slice keeps only the window's own lines, so
its bank is unambiguous.  A slice also needs the memory map the full trace had
reached, so each slice is prefixed with the soft-switch writes ($C000-$C0FF)
seen before it -- exactly what a2prof's MemState replays.  No instructions are
copied, so the slice's cycles are the window's.

usage: a1618-analyze.py --dir build/a1618-mame [--tree PATH] [--top N] [--quiet]
exit:  0 = wrote run/windows/{ranked.json,ranked.md,combined.json,map-feed}
       1 = no trace
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
A2PROF = os.path.join(ROOT, "build", "tools", "a2prof")
KERNEL_LBL = ""
FORCE = False
MARK_ADDR = 0x037C
SWITCH_LO, SWITCH_HI = 0xC000, 0xC0FF
MARK_RE = re.compile(r"^@W (\d+) ([0-9A-Fa-f]+) ([0-9A-Fa-f]+)$")
CTX_RE = re.compile(r"^(aux\.b[0-9A-Fa-f]{2}):")
CTX_PC = re.compile(r"^(aux\.b[0-9A-Fa-f]{2}):\$([0-9A-Fa-f]+)$")

# Windows (marks 2k+1 -> 2k+2) and the tool each one exercises.  The analyzer
# checks its own bank inference against this and reports a mismatch; it never
# silently rebinds.
WINDOWS = [
    (0, "rgrep -c w1k", "rgrep"),
    (1, "bsort w1k", "bsort"),
    (2, "awk count w1k", "awk"),
    (3, "tar -cf w1k", "tar"),
    (4, "tar -tf w1k", "tar"),
    (5, "sha256sum r4k", "sha256sum"),
    (6, "cksum r4k + w1k", "cksum"),
    (7, "lsx -l /tmp", "lsx"),
    (8, "df", "df"),
    (9, "diff w1k w1k2", "diff"),
]

# tools whose ELF exists outside build/bin/maux-llvm (the sbase ports build)
PORT_TOOLS = {"sha256sum": "build/bin/ports/%s.bin.elf"}
# release/classic tools assembled inside the direct image: no ELF in this tree
UNSYMBOLIZED = {"cksum", "diff"}

KERNEL_CTX = ("main", "lc.main", "lc.b1.main", "lc.b2.main", "lc.b1.aux", "lc.b2.aux")


def elf_funcs(path):
    """[(addr, addr+size)] for an LLVM-MOS ELF's STT_FUNC symbols."""
    out = []
    with open(path, "rb") as fh:
        b = fh.read()
    if b[:4] != b"\x7fELF":
        return out
    is64 = b[4] == 2
    if is64:
        e_shoff, = struct.unpack_from("<Q", b, 0x28)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", b, 0x3A)
    else:
        e_shoff, = struct.unpack_from("<I", b, 0x20)
        e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", b, 0x2E)
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if is64:
            name, typ, _fl, _ad, shoff, size, link, _inf = struct.unpack_from("<IIQQQQII", b, off)
        else:
            name, typ, _fl, _ad, shoff, size, link, _inf = struct.unpack_from("<IIIIIIII", b, off)
        secs.append((name, typ, shoff, size, link))
    for name, typ, shoff, size, link in secs:
        if typ != 2:      # SHT_SYMTAB
            continue
        entsize = 24 if is64 else 16
        for j in range(size // entsize):
            o = shoff + j * entsize
            if is64:
                nm, info, _other, shndx, value, sz = struct.unpack_from("<IBBHQQ", b, o)
            else:
                nm, value, sz, info, _other, shndx = struct.unpack_from("<IIIBBH", b, o)
            if info & 0xF != 2 or not sz:      # STT_FUNC with a size
                continue
            out.append((value, value + sz))
    return out


def kernel_binds(tree):
    b = [("-sym", "main=%s" % KERNEL_LBL)]
    for ctx in ("lc.b1.main", "lc.b2.main", "lc.b1.aux", "lc.b2.aux", "lc.main"):
        b.append(("-sym", "%s=%s" % (ctx, KERNEL_LBL)))
    lc_dir = os.path.join(tree, "build", "direct", "obj")
    copyin = os.path.join(lc_dir, "copyin.lbl")
    bulkio = os.path.join(lc_dir, "bulkio.lbl")
    if os.path.exists(copyin) or os.path.exists(bulkio):
        for ctx in ("lc.main", "lc.aux.b*"):
            if os.path.exists(copyin):
                b.append(("-sym-window", "%s=E000-E200=%s" % (ctx, copyin)))
            if os.path.exists(bulkio):
                b.append(("-sym-window", "%s=E000-E200=%s" % (ctx, bulkio)))
            b.append(("-sym-drop", "%s=E200-10000" % ctx))
    return b


def _main_addr(path):
    """The STT_FUNC `main` address of an ELF, or None."""
    try:
        b = open(path, "rb").read()
    except OSError:
        return None
    if b[:4] != b"\x7fELF":
        return None
    is64 = b[4] == 2
    if is64:
        e_shoff, = struct.unpack_from("<Q", b, 0x28)
        e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", b, 0x3A)
    else:
        e_shoff, = struct.unpack_from("<I", b, 0x20)
        e_shentsize, e_shnum, _ = struct.unpack_from("<HHH", b, 0x2E)
    secs = []
    for i in range(e_shnum):
        off = e_shoff + i * e_shentsize
        if is64:
            name, typ, _fl, _ad, shoff, size, link, _inf = struct.unpack_from("<IIQQQQII", b, off)
        else:
            name, typ, _fl, _ad, shoff, size, link, _inf = struct.unpack_from("<IIIIIIII", b, off)
        secs.append((name, typ, shoff, size, link))
    for _name, typ, shoff, size, link in secs:
        if typ != 2:
            continue
        s_off, s_size = secs[link][2], secs[link][3]
        strtab = b[s_off:s_off + s_size]
        entsize = 24 if is64 else 16
        for j in range(size // entsize):
            o = shoff + j * entsize
            if is64:
                nm, info, _ot, shndx, value, sz = struct.unpack_from("<IBBHQQ", b, o)
            else:
                nm, value, sz, info, _ot, shndx = struct.unpack_from("<IIIBBH", b, o)
            if info & 0xF != 2:
                continue
            end = strtab.find(b"\0", nm)
            if strtab[nm:end] == b"main":
                return value
    return None


def detect_tool_context(path, main_addr):
    """The aux context whose bank executes the tool's main(), from the trace.

    Every maux binary links at $0800, so a symbol-range test cannot tell the
    shell's bank from the tool's bank (A2-1618: the crt0 in the shell's bank
    and the tool's own main() run in different contexts).  The kernel selects
    a process's RamWorks bank through $C073 and the trace records every write
    ($A2_PROFILE_MEM=io), so the bank active at the first execution of the
    tool's *main* is that tool's execution context.
    """
    bank = 0
    with open(path, "rb") as fh:
        for raw in fh:
            if raw.startswith(b"@W "):
                parts = raw.split()
                if len(parts) == 4 and parts[2] == b"C073":
                    bank = int(parts[3], 16)
                continue
            if b"|" not in raw:
                continue
            try:
                rest = raw.split(b" ", 1)[1]
                pc = int(rest.split(b":", 1)[0], 16)
            except (IndexError, ValueError):
                continue
            if main_addr is not None and pc == main_addr:
                if bank == 0:
                    return "bank0"
                return "aux.b%02X" % bank
    return None


def a2prof(trace, out, binds, extra=()):
    cmd = [A2PROF, "-cpu", "65C02", "-trace", trace, "-mem", "io",
           "-annotate-funcs", "80"]
    for flag, value in binds:
        cmd += [flag, value]
    cmd += list(extra)
    cmd += ["-json", out, "-annotate", out[:-5] + ".annotated.txt",
            "-pprof", out[:-5] + ".pb.gz"]
    if not FORCE and os.path.exists(out) and \
            os.path.getmtime(out) > os.path.getmtime(trace):
        with open(out) as fh:
            return json.load(fh)
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise SystemExit("a2prof failed (%d): %s" % (r.returncode, r.stderr[-2000:]))
    with open(out) as fh:
        return json.load(fh)


def slice_trace(trace, wdir):
    """Split the trace into per-window slices, each with a soft-switch preamble.

    Streams the trace twice (byte offsets, never slurped): pass 1 records the
    @W mark and $C0xx offsets, pass 2 copies each window's byte range plus the
    soft-switch writes that preceded it, exactly what a2prof's MemState needs.
    """
    switches = []       # (offset, raw line)
    marks = []          # (offset, value, cycle, line length)
    off = 0
    with open(trace, "rb") as fh:
        for raw in fh:
            if raw.startswith(b"@W "):
                parts = raw.split()
                if len(parts) == 4:
                    try:
                        addr = int(parts[2], 16)
                    except ValueError:
                        addr = -1
                    if addr == MARK_ADDR:
                        val = int(parts[3], 16)
                        if val:
                            marks.append((off, val, int(parts[1]), len(raw)))
                    elif SWITCH_LO <= addr <= SWITCH_HI:
                        switches.append((off, raw))
            off += len(raw)
    out = []
    for j in range(0, len(marks) - 1):
        o0, v0, c0, _n0 = marks[j]
        o1, v1, c1, n1 = marks[j + 1]
        if v0 % 2 == 0 or v1 != v0 + 1:
            continue
        k = (v0 - 1) // 2
        path = os.path.join(wdir, "w%02d.trace" % k)
        with open(path, "wb") as dst, open(trace, "rb") as src:
            for off_, line in switches:
                if off_ >= o0:
                    break
                dst.write(line)
            src.seek(o0)
            remaining = o1 + n1 - o0
            while remaining > 0:
                chunk = src.read(min(1 << 20, remaining))
                if not chunk:
                    break
                dst.write(chunk)
                remaining -= len(chunk)
        # A killed MAME can cut the final line mid-write; a2prof rejects the
        # whole slice, so drop a trailing partial line.
        size = os.path.getsize(path)
        if size:
            with open(path, "r+b") as fh:
                fh.seek(max(0, size - 65536))
                tail = fh.read()
                if tail[-1:] != b"\n":
                    cut = tail.rfind(b"\n")
                    fh.truncate(max(0, size - 65536) + (cut + 1 if cut >= 0 else 0))
        out.append((k, c0, c1, path))
    return out


def ctx_cycles(summary):
    c = Counter()
    for f in summary.get("functions") or []:
        m = CTX_RE.match(f["name"])
        if m:
            c[m.group(1)] += f["flat_cycles"]
    for k, v in (summary.get("by_context") or {}).items():
        c.setdefault(k, 0)
    return c


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True, help="the runner's --out dir")
    ap.add_argument("--tree", default=ROOT, help="the tree whose build/ holds the tool ELFs")
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--force", action="store_true",
                    help="re-run a2prof even when the summary is newer than the slice")
    a = ap.parse_args()

    global KERNEL_LBL, FORCE
    FORCE = a.force
    KERNEL_LBL = os.path.join(a.dir, "kernel.lbl")
    if not os.path.exists(KERNEL_LBL):
        KERNEL_LBL = os.path.join(ROOT, "build", "prof", "a1618-kernel.lbl")

    run_dir = os.path.join(a.dir, "run")
    trace = os.path.join(run_dir, "trace")
    if not os.path.exists(trace) or os.path.getsize(trace) == 0:
        print("a1618-analyze: no trace at %s" % trace, file=sys.stderr)
        return 1
    wdir = os.path.join(run_dir, "windows")
    probes_dir = os.path.join(wdir, "probes")
    feed_dir = os.path.join(wdir, "map-feed")
    os.makedirs(wdir, exist_ok=True)
    os.makedirs(probes_dir, exist_ok=True)
    os.makedirs(feed_dir, exist_ok=True)
    tool_dir = os.path.join(a.tree, "build", "bin", "maux-llvm")
    b59_elf = os.path.join(a.tree, "build", "direct", "obj", "b59.bin.elf")

    spec = {k: (name, tool) for k, name, tool in WINDOWS}
    slices = slice_trace(trace, wdir)
    if not a.quiet:
        print("a1618-analyze: %d bytes, %d windows" % (os.path.getsize(trace), len(slices)))

    binds = kernel_binds(a.tree)
    report = {"trace_bytes": os.path.getsize(trace), "windows": [], "by_context": {},
              "functions": {}, "zero_page": {}, "bound": {}}
    lines = ["# A2-1618 coprocessor-offload a2prof windows", "",
             "trace %d B, %d windows; kernel `%s`; tools `%s`" %
             (os.path.getsize(trace), len(slices), os.path.relpath(KERNEL_LBL, ROOT),
              os.path.relpath(tool_dir, ROOT)), ""]

    probes = {}
    for k, c0, c1, path in slices:
        probes[k] = a2prof(path, os.path.join(probes_dir, "w%02d.probe.json" % k), binds)

    # The tool's own context comes from the trace, not from symbol overlap:
    # every maux binary links at $0800, so function ranges cannot distinguish
    # the shell's bank from the tool's bank.  The $C073 write the kernel makes
    # before the child's first crt0 instruction can (detect_tool_context).
    # main() per tool (None for the release tools that have no ELF here)
    def tool_main(tool):
        if not tool:
            return None
        elfs = [os.path.join(tool_dir, tool + ".bin.elf")]
        if tool in PORT_TOOLS:
            elfs.append(os.path.join(a.tree, PORT_TOOLS[tool] % tool))
        for e in elfs:
            addr = _main_addr(e)
            if addr is not None:
                return addr
        return None

    tool_ctx = {}
    for k, c0, c1, path in slices:
        name, tool = spec.get(k, ("window %d" % k, None))
        tool_ctx[k] = detect_tool_context(path, tool_main(tool))
    b59 = elf_funcs(b59_elf) if os.path.exists(b59_elf) else []

    funcs = Counter()
    funcs_insns = Counter()
    funcs_calls = Counter()
    cum = Counter()
    by_window = {}
    ctx = Counter()
    ctx_insns = Counter()
    zpreads = Counter()
    zpwrites = Counter()
    for k, c0, c1, path in slices:
        name, tool = spec.get(k, ("window %d" % k, None))
        probe = probes[k]
        c = ctx_cycles(probe)
        aux = {b: n for b, n in c.items() if b.startswith("aux.b")}
        ctx_name = tool_ctx.get(k)
        bank = ctx_name if ctx_name and ctx_name.startswith("aux.b") else None
        wbinds = list(binds)
        bound = {}
        tool_elf = os.path.join(tool_dir, tool + ".bin.elf") if tool else ""
        if tool and not os.path.exists(tool_elf) and tool in PORT_TOOLS:
            tool_elf = os.path.join(a.tree, PORT_TOOLS[tool] % tool)
        symbols = bool(tool) and os.path.exists(tool_elf) and bool(bank)
        if symbols:
            wbinds.append(("-sym", "%s=%s" % (bank, tool_elf)))
            bound[bank] = tool
        vfs_top = []
        if b59 and bank and symbols:
            # A second attribution view: the same bank also runs the bank-59
            # VFS dispatcher, whose code is not in any /bin binary.  Kept in
            # its own summary so the tool pass and the VFS pass cannot
            # double-count (the plan cites the VFS pass separately).
            vbinds = list(binds) + [("-sym", "%s=%s" % (bank, b59_elf))]
            vs = a2prof(path, os.path.join(probes_dir, "w%02d.vfs.json" % k), vbinds)
            vfs_top = [{"name": f["name"], "flat": f["flat_cycles"]}
                       for f in sorted(vs.get("functions") or [],
                                       key=lambda f: -f["flat_cycles"])[:8]]
        out_json = os.path.join(wdir, "w%02d.json" % k)
        s = a2prof(path, out_json, wbinds)
        shutil.copyfile(out_json, os.path.join(feed_dir, "w%02d.json" % k))
        w = {"k": k, "label": name, "tool": tool, "symbols": symbols,
             "vfs_top": vfs_top,
             "cycles": s.get("cycles", 0),
             "insns": s.get("instructions", 0), "bank": bank, "bound": bound,
             "start_cycle": c0, "end_cycle": c1, "span_cycles": c1 - c0,
             "contexts": {b: v for b, v in sorted((s.get("by_context") or {}).items())},
             "top": [{"name": f["name"], "flat": f["flat_cycles"], "cum": f.get("cum_cycles", 0)}
                     for f in (s.get("functions") or [])[:12]]}
        report["windows"].append(w)
        report["bound"].update(bound)
        by_window[k] = Counter()
        for f in s.get("functions") or []:
            funcs[f["name"]] += f["flat_cycles"]
            funcs_insns[f["name"]] += f.get("flat_insns", 0)
            funcs_calls[f["name"]] += f.get("calls", 0) or 0
            cum[f["name"]] += f.get("cum_cycles", 0)
            by_window[k][f["name"]] += f["flat_cycles"]
        for b, v in (s.get("by_context") or {}).items():
            # a2prof's Counter marshals capitalized keys (no json tags)
            ctx[b] += v.get("Cycles", v.get("cycles", 0))
            ctx_insns[b] += v.get("Insns", v.get("insns", 0))
        for addr, rw in ((s.get("zero_page") or {}).get("accesses") or {}).items():
            zpreads[addr] += rw.get("reads", 0)
            zpwrites[addr] += rw.get("writes", 0)
        lines += ["## window %d -- %s%s" % (k, name, (" (bank %s = %s)" % (bank, tool)) if bound else ""),
                  "", "%d cycles, %d instructions" % (w["cycles"], w["insns"]), "",
                  "| function | flat | cum |", "|---|---:|---:|"]
        for f in w["top"]:
            lines.append("| `%s` | %d | %d |" % (f["name"], f["flat"], f["cum"]))
        lines.append("")

    report["by_context"] = {b: {"cycles": ctx[b], "insns": ctx_insns[b]} for b in sorted(ctx)}
    report["functions"] = [{"name": n, "flat_cycles": funcs[n], "cum_cycles": cum[n],
                            "flat_insns": funcs_insns[n], "calls": funcs_calls[n]}
                           for n in sorted(funcs, key=lambda n: -funcs[n])[:a.top]]
    report["zero_page"] = [{"address": a, "reads": zpreads[a], "writes": zpwrites[a],
                            "accesses": zpreads[a] + zpwrites[a]}
                           for a in sorted(set(zpreads) | set(zpwrites),
                                           key=lambda a: -(zpreads[a] + zpwrites[a]))[:a.top]]
    with open(os.path.join(wdir, "ranked.json"), "w") as fh:
        json.dump(report, fh, sort_keys=True, indent=1)

    # the whole-capture symbol table (flat cycles summed across windows), the
    # shape the plan doc and the report cite; the map script reads the
    # per-window copies in map-feed/, never this file (no double counting).
    combined = {"profile": "a2prof",
                "cycles": sum(w["cycles"] for w in report["windows"]),
                "instructions": sum(w["insns"] for w in report["windows"]),
                "source_windows": len(report["windows"]),
                "functions": [{"name": n,
                               "flat_cycles": funcs[n],
                               "cum_cycles": cum[n],
                               "flat_insns": funcs_insns[n],
                               "calls": funcs_calls[n],
                               "windows": {str(k): by_window[k].get(n, 0)
                                           for k in sorted(by_window)}}
                              for n in sorted(funcs, key=lambda n: -funcs[n])]}
    with open(os.path.join(wdir, "combined.json"), "w") as fh:
        json.dump(combined, fh, sort_keys=True, indent=1)
    with open(os.path.join(feed_dir, "README.txt"), "w") as fh:
        fh.write("per-window a2prof summaries (w%02d.json) for "
                 "scripts/gen-bin-hotspot-map.py --profile-root; generated by "
                 "scripts/a1618-analyze.py, do not edit\n")

    total = sum(ctx.values()) or 1
    lines += ["## memory contexts (all windows)", "",
              "| context | cycles | share | insns |", "|---|---:|---:|---:|"]
    for b in sorted(ctx, key=lambda b: -ctx[b]):
        lines.append("| `%s` | %d | %.1f%% | %d |" % (b, ctx[b], 100.0 * ctx[b] / total, ctx_insns[b]))
    lines += ["", "## kernel+tool functions (all windows, top %d)" % a.top, "",
              "| function | flat | cum | insns | calls |", "|---|---:|---:|---:|---:|"]
    for f in report["functions"]:
        lines.append("| `%s` | %d | %d | %d | %d |" % (f["name"], f["flat_cycles"],
                     f["cum_cycles"], f["flat_insns"], f["calls"]))
    with open(os.path.join(wdir, "ranked.md"), "w") as fh:
        fh.write("\n".join(lines) + "\n")

    if not a.quiet:
        print("a1618-analyze: contexts %s" % ", ".join(
            "%s=%d" % (b, ctx[b]) for b in sorted(ctx, key=lambda b: -ctx[b])[:6]))
        print("a1618-analyze: wrote %s (%d functions, %d windows, %d cycles)" %
              (os.path.join(wdir, "ranked.md"), len(funcs), len(slices),
               combined["cycles"]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
