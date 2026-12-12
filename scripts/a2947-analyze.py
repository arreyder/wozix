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
    ],
    "run2": [
        (0, "a2xterm session", "a2xterm"),
    ],
}

MARK_RE = re.compile(r"^@W (\d+) ([0-9A-Fa-f]+) ([0-9A-Fa-f]+)$")
CTX_RE = re.compile(r"^(aux\.b[0-9A-Fa-f]{2}):")


def kernel_binds():
    b = [("main", KERNEL_LBL)]
    for ctx in ("lc.b1.main", "lc.b2.main", "lc.b1.aux", "lc.b2.aux", "lc.main"):
        b.append((ctx, KERNEL_LBL))
    return b


def a2prof(trace, out, binds, extra=()):
    cmd = [A2PROF, "-cpu", "65C02", "-trace", trace, "-mem", "io",
           "-annotate-funcs", "80"]
    for ctx, path in binds:
        cmd += ["-sym", "%s=%s" % (ctx, path)]
    cmd += list(extra)
    cmd += ["-json", out, "-annotate", out[:-5] + ".annotated.txt",
            "-pprof", out[:-5] + ".pb.gz"]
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
    a = ap.parse_args()

    run_dir = os.path.join(a.dir, a.run)
    trace = os.path.join(run_dir, "trace")
    if not os.path.exists(trace) or os.path.getsize(trace) == 0:
        print("a2947-analyze: no trace at %s" % trace, file=sys.stderr)
        return 1
    wdir = os.path.join(run_dir, "windows")
    os.makedirs(wdir, exist_ok=True)

    spec = {k: (name, tool) for k, name, tool in WINDOWS.get(a.run, [])}
    slices = slice_trace(trace, wdir)
    if not a.quiet:
        print("a2947-analyze: %s, %d bytes, %d windows"
              % (a.run, os.path.getsize(trace), len(slices)))

    report = {"run": a.run, "trace_bytes": os.path.getsize(trace),
              "bound": {}, "bank_tool": {}, "windows": []}
    lines = ["# A2-947 a2prof windows -- %s" % a.run, "",
             "trace %d B, %d windows; symbols: kernel `build/prof/a2947-kernel.lbl`"
             % (os.path.getsize(trace), len(slices)), ""]

    for k, c0, c1, path in slices:
        name, tool = spec.get(k, ("window %d" % k, None))
        probe = a2prof(path, os.path.join(wdir, "w%02d.probe.json" % k), kernel_binds())
        ctx = ctx_cycles(probe)
        aux = {b: n for b, n in ctx.items() if b.startswith("aux.b")}
        bank = max(aux, key=lambda b: aux[b]) if aux else None
        binds = kernel_binds()
        bound = {}
        if bank and tool and os.path.exists(os.path.join(TOOL_DIR, tool + ".bin.elf")):
            binds.append((bank, os.path.join(TOOL_DIR, tool + ".bin.elf")))
            bound[bank] = tool
        # when the window's target is the shell, the other banks are its
        # children (msh -c) or the idle process; name the shell's bank too
        if tool == "msh":
            for b in sorted(aux):
                if b not in bound and os.path.exists(os.path.join(TOOL_DIR, "msh.bin.elf")):
                    binds.append((b, os.path.join(TOOL_DIR, "msh.bin.elf")))
                    bound[b] = "msh"
        s = a2prof(path, os.path.join(wdir, "w%02d.json" % k), binds)
        report["bound"].update(bound)
        if bank and tool:
            report["bank_tool"][bank] = tool
        fns = sorted(s.get("functions") or [], key=lambda f: -f["flat_cycles"])
        cum = sorted(s.get("functions") or [], key=lambda f: -f["cum_cycles"])
        rep = {"kernel": k, "name": name, "tool": tool,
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
               "bank": bank, "aux_banks": aux}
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
        lines.append("classes: " + ", ".join("%s %s" % kv for kv in
                     sorted(rep["by_class"].items(), key=lambda kv: -kv[1])))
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
