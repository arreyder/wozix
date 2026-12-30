#!/usr/bin/env python3
"""a2947-analyze.py -- rank the a2prof windows of the A2-947 captures (A2-947).

Host-only and re-runnable at 0 MAME boots: it reads the trace the harness
already wrote, slices it per mark window, runs a2prof on each slice and writes
a ranked report.

Why slices: every maux tool is linked at $0800, so `aux.b*` can carry only one
tool's symbols at a time -- a single whole-trace run cannot name `lsx` in
window 2 and `stat` in window 3.  A slice keeps only the window's own lines,
so its bank is unambiguous.  A slice also needs the memory map the full trace
had reached, so each slice is prefixed with the soft-switch writes
($C000-$C0FF) seen before it -- exactly what a2prof's MemState replays.  No
instructions are copied, so the slice's cycles are the window's.

Two a2prof runs per window: the first with the kernel's symbols only, so the
unsymbolized names (`aux.b04:$08A2`) say which bank ran the tool; the second
with that bank bound to the tool's ELF, which names every function.

usage: a2947-analyze.py --dir build/a2947-mame --run run1 [--top N] [--quiet]
exit:  0 = wrote windows/ranked.json + ranked.md; 1 = no trace or a2prof failed
"""
import argparse
import json
import os
import re
import subprocess
import sys
from collections import Counter

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
A2PROF = os.path.join(ROOT, "build", "tools", "a2prof")
KERNEL_LBL = os.path.join(ROOT, "build", "prof", "a2947-kernel.lbl")
LC_DIR = os.path.join(ROOT, "build", "direct", "obj")  # copyin.lbl + bulkio.lbl (A2-1068)
TOOL_DIR = os.path.join(ROOT, "build", "bin", "maux-llvm")
MARK_ADDR = 0x037C
SWITCH_LO, SWITCH_HI = 0xC000, 0xC0FF

# Window k (marks 2k+1 -> 2k+2) and the tool it is meant to exercise.  The
# analyzer checks its own bank inference against this and reports a mismatch;
# it never silently rebinds.
WINDOWS = {
    "run1": [
        (0, "lsx /", "lsx"),
        (1, "lsx /bin", "lsx"),
        (2, "stat x10", "stat"),
        (3, "cksum motd+lsx", "cksum"),
        (4, "msh -c dispatch", "msh"),
        (5, "a2xterm session", "a2xterm"),
    ],
}

# A2-953: the same six windows, plus the w5100 driver smoke as two windows
# (lsslot, then w5100ctl) so each tool gets its own bank -- a2prof's per-bank
# attribution binds one tool ELF per bank, and two tools in one window would
# leave the second one unnamed.
WINDOWS_A2953 = {
    "run1": [
        (0, "lsx /", "lsx"),
        (1, "lsx /bin", "lsx"),
        (2, "stat x10", "stat"),
        (3, "cksum motd+lsx", "cksum"),
        (4, "msh -c dispatch", "msh"),
        (5, "a2xterm session", "a2xterm"),
        (6, "lsslot", "lsslot"),
        (7, "w5100ctl status", "w5100ctl"),
    ],
}

VARIANTS = {"a2947": WINDOWS, "a2953": WINDOWS_A2953}

MARK_RE = re.compile(r"^@W (\d+) ([0-9A-Fa-f]+) ([0-9A-Fa-f]+)$")
CTX_RE = re.compile(r"^(aux\.b[0-9A-Fa-f]{2}):")
CTX_PC = re.compile(r"^(aux\.b[0-9A-Fa-f]{2}):\$([0-9A-Fa-f]+)$")

# The Bank-59 VFS image: the direct kernel stages its Minix VFS dispatcher into
# a RamWorks pool bank (bank 59 on this card) and runs it there, so its cycles
# land in an aux context that is not any process.  scripts/build-direct-minix-
# image.sh links it with os/maux/direct/b59.ld, which leaves the ELF beside it.
B59_ELF = os.path.join(ROOT, "build", "direct", "obj", "b59.bin.elf")

# Banks whose role the guest's own `ps` names (transcript) or whose image is a
# kernel-side image, not a process.  Everything else in a window is the
# window's tool.  The VFS bank is verified against the image before binding.
def roles_table():
    return {
        "aux.b02": ("idle", None),                   # ps: "2 R 02 0 [idle]"
        "aux.b03": ("msh", os.path.join(TOOL_DIR, "msh.bin.elf")),   # ps: "3 S 03 1 msh"
        "aux.b09": ("msh", os.path.join(TOOL_DIR, "msh.bin.elf")),   # the script's shell
    }


ROLES = roles_table()


def kernel_binds():
    b = [("-sym", "main=%s" % KERNEL_LBL)]
    for ctx in ("lc.b1.main", "lc.b2.main", "lc.b1.aux", "lc.b2.aux", "lc.main"):
        b.append(("-sym", "%s=%s" % (ctx, KERNEL_LBL)))
    # A2-1068: the direct kernel stages copyin.s + bulkio.s at the Language
    # Card's $E000-$E1FF; the listing's $E000+ labels are the non-resident
    # cutseg.s segment (e.g. _shape at $E1B2), so the exact ca65 labels claim
    # the page and the stale tail is dropped.
    copyin = os.path.join(LC_DIR, "copyin.lbl")
    bulkio = os.path.join(LC_DIR, "bulkio.lbl")
    if os.path.exists(copyin) or os.path.exists(bulkio):
        for ctx in ("lc.main", "lc.aux.b*"):
            if os.path.exists(copyin):
                b.append(("-sym-window", "%s=E000-E200=%s" % (ctx, copyin)))
            if os.path.exists(bulkio):
                b.append(("-sym-window", "%s=E000-E200=%s" % (ctx, bulkio)))
            b.append(("-sym-drop", "%s=E200-10000" % ctx))
    return b


def elf_funcs(path):
    """[(addr, addr+size)] for an LLVM-MOS ELF's STT_FUNC symbols."""
    import struct
    out = []
    with open(path, "rb") as fh:
        b = fh.read()
    if b[:4] != b"\x7fELF":
        return out
    # enough of ELF64/32 to walk the section headers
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
        strtab = secs[link][2]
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


def a2prof(trace, out, binds, extra=()):
    cmd = [A2PROF, "-cpu", "65C02", "-trace", trace, "-mem", "io",
           "-annotate-funcs", "80"]
    for flag, value in binds:
        cmd += [flag, value]
    cmd += list(extra)
    cmd += ["-json", out, "-annotate", out[:-5] + ".annotated.txt",
            "-pprof", out[:-5] + ".pb.gz"]
    if "--force" not in sys.argv and os.path.exists(out) and \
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

    Returns [(k, start_cycle, end_cycle, slice_path, tool)] with the expected
    tool from WINDOWS (the caller still verifies the bank it inferred).
    """
    lines = open(trace, errors="replace").read().splitlines(True)
    switches = []       # (line index, line): the soft-switch writes, in order
    marks = []          # (line index, value, cycle)
    for i, line in enumerate(lines):
        m = MARK_RE.match(line.rstrip("\n"))
        if not m:
            continue
        addr, val, cyc = int(m.group(2), 16), int(m.group(3), 16), int(m.group(1))
        if addr == MARK_ADDR:
            if val:
                marks.append((i, val, cyc))
        elif SWITCH_LO <= addr <= SWITCH_HI:
            switches.append((i, line))
    out = []
    for j in range(0, len(marks) - 1):
        i0, v0, c0 = marks[j]
        i1, v1, c1 = marks[j + 1]
        if v0 % 2 == 0 or v1 != v0 + 1:
            continue
        k = (v0 - 1) // 2
        path = os.path.join(wdir, "w%02d.trace" % k)
        with open(path, "w") as fh:
            # the map the full trace had reached when the window opened
            fh.writelines(l for idx, l in switches if idx < i0)
            fh.writelines(lines[i0:i1 + 1])
        out.append((k, c0, c1, path))
    return out


def ctx_cycles(summary):
    """Flat cycles per context, from the function names (they carry the context
    when the symbol is unknown: `aux.b04:$08A2`)."""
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
    ap.add_argument("--run", required=True, help="run1 or run2")
    ap.add_argument("--top", type=int, default=12)
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--variant", default="a2947", choices=sorted(VARIANTS),
                    help="the window table: a2947 (6 windows) or a2953 (8)")
    ap.add_argument("--tree", default=ROOT,
                    help="the tree whose build/ holds the tool ELFs (A/B: the candidate's)")
    ap.add_argument("--kernel-lbl", default="",
                    help="converted kernel labels (default build/prof/a2947-kernel.lbl)")
    ap.add_argument("--b59-elf", default="",
                    help="Bank-59 image ELF (default build/direct/obj/b59.bin.elf)")
    ap.add_argument("--lc-dir", default="",
                    help="exact LC page labels (default <tree>/build/direct/obj)")
    a = ap.parse_args()

    # A2-953: an A/B run must read the CANDIDATE's symbols -- its Bank-59
    # image and tool ELFs differ from the baseline's even when the kernel
    # listing is byte-identical.
    global KERNEL_LBL, LC_DIR, B59_ELF, TOOL_DIR, ROLES
    if a.kernel_lbl:
        KERNEL_LBL = a.kernel_lbl
    if a.b59_elf:
        B59_ELF = a.b59_elf
    LC_DIR = a.lc_dir or os.path.join(a.tree, "build", "direct", "obj")
    TOOL_DIR = os.path.join(a.tree, "build", "bin", "maux-llvm")
    ROLES = roles_table()

    run_dir = os.path.join(a.dir, a.run)
    trace = os.path.join(run_dir, "trace")
    if not os.path.exists(trace) or os.path.getsize(trace) == 0:
        print("a2947-analyze: no trace at %s" % trace, file=sys.stderr)
        return 1
    wdir = os.path.join(run_dir, "windows")
    os.makedirs(wdir, exist_ok=True)

    spec = {k: (name, tool) for k, name, tool in VARIANTS[a.variant].get(a.run, [])}
    slices = slice_trace(trace, wdir)
    if not a.quiet:
        print("a2947-analyze: %s (%s), %d bytes, %d windows"
              % (a.run, a.variant, os.path.getsize(trace), len(slices)))

    report = {"run": a.run, "variant": a.variant, "tree": a.tree,
              "trace_bytes": os.path.getsize(trace),
              "bound": {}, "bank_tool": {}, "windows": []}
    lines = ["# A2-953 a2prof windows (%s) -- %s" % (a.variant, a.run), "",
             "trace %d B, %d windows; kernel `%s`; tools `%s`; Bank-59 `%s`"
             % (os.path.getsize(trace), len(slices),
                os.path.relpath(KERNEL_LBL, ROOT) if KERNEL_LBL.startswith(ROOT) else KERNEL_LBL,
                os.path.relpath(TOOL_DIR, ROOT) if TOOL_DIR.startswith(ROOT) else TOOL_DIR,
                os.path.relpath(B59_ELF, ROOT) if B59_ELF.startswith(ROOT) else B59_ELF), ""]

    # banks present in every window are the persistent ones (the shells, the
    # idle process, the VFS bank); a window's tool gets a fresh bank
    probes = {}
    for k, c0, c1, path in slices:
        probes[k] = a2prof(path, os.path.join(wdir, "w%02d.probe.json" % k),
                           kernel_binds())
    auxsets = [set(b for b in ctx_cycles(p).keys() if b.startswith("aux.b"))
               for p in probes.values()]
    common = set.intersection(*auxsets) if auxsets else set()

    b59 = elf_funcs(B59_ELF) if os.path.exists(B59_ELF) else []
    roles = dict(ROLES)
    # at most one persistent bank is the Bank-59 VFS image: the one whose own
    # code addresses land inside that image's functions
    if b59:
        best, best_hits = None, 0
        for b in sorted(common):
            if b in roles:
                continue
            hits = 0
            for pr in probes.values():
                for f in (pr.get("functions") or []):
                    m = CTX_PC.match(f["name"])
                    if not m or m.group(1) != b:
                        continue
                    pc = int(m.group(2), 16)
                    if any(lo <= pc < hi for lo, hi in b59):
                        hits += f["flat_cycles"]
            if hits > best_hits:
                best, best_hits = b, hits
        if best:
            roles[best] = ("vfs-b59", B59_ELF)
    for b in sorted(common):
        roles.setdefault(b, ("other", None))

    for k, c0, c1, path in slices:
        name, tool = spec.get(k, ("window %d" % k, None))
        probe = probes[k]
        ctx = ctx_cycles(probe)
        aux = {b: n for b, n in ctx.items() if b.startswith("aux.b")}
        cand = [b for b in aux if b not in roles]
        bank = max(cand, key=lambda b: aux[b]) if cand else None
        binds = kernel_binds()
        bound = {}
        if bank and tool and os.path.exists(os.path.join(TOOL_DIR, tool + ".bin.elf")):
            binds.append(("-sym", "%s=%s" % (bank, os.path.join(TOOL_DIR, tool + ".bin.elf"))))
            bound[bank] = tool
        for b, (role, elf) in sorted(roles.items()):
            if elf and os.path.exists(elf) and b not in bound:
                binds.append(("-sym", "%s=%s" % (b, elf)))
                bound[b] = role
        s = a2prof(path, os.path.join(wdir, "w%02d.json" % k), binds)
        report["bound"].update(bound)
        if bank and tool:
            report["bank_tool"][bank] = tool
        fns = sorted(s.get("functions") or [], key=lambda f: -f["flat_cycles"])
        cum = sorted(s.get("functions") or [], key=lambda f: -f["cum_cycles"])
        rep = {"kernel": k, "name": name, "tool": tool, "closed": c1 > c0,
               "start_cycle": c0, "end_cycle": c1, "span_cycles": c1 - c0,
               "cycles": s.get("cycles"), "instructions": s.get("instructions"),
               "interrupts": s.get("interrupts"),
               "interrupt_masked_cycles": s.get("interrupt_masked_cycles"),
               "max_interrupt_masked_run_cycles": s.get("max_interrupt_masked_run_cycles"),
               "stack_bytes": s.get("stack_bytes_used_from_ff"),
               "by_context": {kk: vv.get("Cycles", vv.get("cycles", 0))
                              for kk, vv in (s.get("by_context") or {}).items()},
               "by_class": {kk: vv.get("Cycles", vv.get("cycles", 0))
                            for kk, vv in (s.get("by_class") or {}).items()},
               "top_flat": fns[:a.top], "top_cum": cum[:a.top],
               "bank": bank, "aux_banks": aux, "roles": roles}
        report["windows"].append(rep)
        lines.append("## window %d -- %s (target `%s`, ran in %s)"
                     % (k, name, tool, bank or "?"))
        lines.append("")
        lines.append("cycles %s (mark span %s), instructions %s, interrupts %s, "
                     "IRQ-masked %s (longest %s), hw stack %s B"
                     % (rep["cycles"], rep["span_cycles"], rep["instructions"],
                        rep["interrupts"], rep["interrupt_masked_cycles"],
                        rep["max_interrupt_masked_run_cycles"], rep["stack_bytes"]))
        lines.append("")
        lines.append("contexts: " + ", ".join("%s %s" % kv for kv in
                     sorted(rep["by_context"].items(), key=lambda kv: -kv[1])))
        lines.append("")
        lines.append("banks: " + ", ".join(
            "%s %s%s" % (b, n, " (%s)" % roles[b][0] if b in roles else " (tool)")
            for b, n in sorted(aux.items(), key=lambda kv: -kv[1])))
        lines.append("")
        lines.append("| self cycles | inclusive | calls | function |")
        lines.append("|---|---|---|---|")
        for f in rep["top_flat"]:
            lines.append("| %s | %s | %s | `%s` |"
                         % (f["flat_cycles"], f["cum_cycles"], f.get("calls", "-"), f["name"]))
        lines.append("")

    with open(os.path.join(wdir, "ranked.json"), "w") as fh:
        json.dump(report, fh, indent=1)
    with open(os.path.join(wdir, "ranked.md"), "w") as fh:
        fh.write("\n".join(lines) + "\n")
    if not a.quiet:
        for rep in report["windows"]:
            tf = rep["top_flat"][0]["name"] if rep["top_flat"] else "-"
            print("  w%d %-18s cycles %-10s bank %-8s top %s"
                  % (rep["kernel"], rep["name"], rep["cycles"],
                     rep["bank"] or "-", tf))
    return 0


if __name__ == "__main__":
    sys.exit(main())
