#!/usr/bin/env python3
"""Comprehensive static memory ledger and budget verifier for native maux.

Inspects:
  1. Patched maux kernel (optional --kernel-dir): flat image, PT_HOLD margin,
     KSEG ($D400), LSEG ($1300), KBSS ($0A00..$0FF0), ProDOS MLI buffers.
  2. Built maux userland executables (LLVM-MOS, cc65, ports, netd):
     - File size (.bin), $BE00 cold-load margin
     - Section breakdown: .text, .rodata, .data, .bss, .lc overlay, .maux_datasave, .noinit
     - Zero-page usage (plus LLVM-MOS 32 B __rc0..__rc31 imaginary registers)
     - Static usable heap + software stack headroom up to $BF00
     - Optional exact ZX02 & 4 KiB streaming-block transfer sizes (via a2zx02size)
  3. Optional regression budget comparison (--check-budget FILE) with warning
     and failure thresholds.

Usage:
  scripts/mem-ledger.py [--root DIR] [--kernel-dir DIR] [--zx02]
                        [--json OUT.json] [--markdown OUT.md]
                        [--check-budget tests/memory/budget-baseline.json]
                        [--record-inputs PROVENANCE.json]
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys
from typing import Any

STACK_TOP = 0xBF00
COLD_LOAD_LIMIT = 0xBE00  # leaves $BE00-$BEFF for BC_ZPAGE on LC binaries
LOAD_BASE = 0x0800
DEFAULT_STACK_RESERVE = 0x0800  # 2,048 B software stack reserve


def find_llvm_bin(root: pathlib.Path) -> pathlib.Path:
    for cand in (
        root / "toolchains/.install/llvm-mos-repaired/bin",
        root / "toolchains/.install/llvm-mos/bin",
    ):
        if (cand / "llvm-objdump").exists():
            return cand
    raise RuntimeError("llvm-objdump not found in toolchains/.install")


def parse_kernel(kernel_dir: pathlib.Path) -> dict[str, Any] | None:
    img = kernel_dir / "build/MAUXPLAY.SYSTEM"
    lst = kernel_dir / "build/MAUXPLAY.SYSTEM_Output.txt"
    if not img.exists() or not lst.exists():
        return None
    text = lst.read_text(errors="replace")
    tail = (
        text[text.rfind("Alphabetical symbol table") :]
        if "Alphabetical symbol table" in text
        else text[-160000:]
    )

    def sym(name: str) -> int | None:
        m = re.findall(rf"^\s*{name}\s*=\s*\$([0-9A-Fa-f]+)", tail, re.M)
        if m:
            return int(m[-1], 16)
        m = re.search(rf"\|\s*{name}\s+equ\s+\$([0-9A-Fa-f]+)", text)
        return int(m[1], 16) if m else None

    flat_size = img.stat().st_size
    flat_end = 0x2000 + flat_size
    pt_hold = sym("PT_HOLD") or 0xA7E8
    kseg_org = sym("KSEG_ORG") or 0xD400
    kseg_end = sym("KSEG_END") or kseg_org
    lseg_org = sym("LSEG_ORG") or 0x1300
    lseg_end = sym("LSEG_END") or lseg_org
    kbss_org = sym("KBSS") or 0x0A00
    # Compute exact KBSS_END from inc/mm.kbss.equ if symbolic expression wasn't dumped
    kbss_end = sym("KBSS_END")
    if kbss_end is None:
        kbss_eq = kernel_dir / "inc/mm.kbss.equ"
        if kbss_eq.exists():
            cur = kbss_org
            for line in kbss_eq.read_text(errors="replace").splitlines():
                m = re.match(r"^[A-Z0-9_]+\s+equ\s+[A-Z0-9_]+\+(\d+)", line)
                if m:
                    cur += int(m[1])
            kbss_end = cur

    return {
        "flat_org": 0x2000,
        "flat_size": flat_size,
        "flat_end": flat_end,
        "pt_hold": pt_hold,
        "flat_free": pt_hold - flat_end,
        "kseg_org": kseg_org,
        "kseg_size": kseg_end - kseg_org,
        "kseg_cap": 3072,
        "kseg_free": 3072 - (kseg_end - kseg_org),
        "lseg_org": lseg_org,
        "lseg_size": lseg_end - lseg_org,
        "lseg_cap": 2048,
        "lseg_free": 2048 - (lseg_end - lseg_org),
        "kbss_org": kbss_org,
        "kbss_size": (kbss_end - kbss_org) if kbss_end else None,
        "kbss_limit": 0x0FF0,
        "kbss_free": (0x0FF0 - kbss_end) if kbss_end else None,
        "mli_iobuf_base": sym("PMLI_IBF_BASE") or 0xA800,
        "mli_iobuf_count": 4,
        "mli_iobuf_bytes": 4096,
        "pmli_xfer_base": sym("PMLI_XFER_BUF") or 0xB800,
        "pmli_xfer_bytes": 512,
        "oft_slot_base": sym("OFT_SLOT_BASE") or 0xBA00,
        "oft_slot_bytes": 16 * 68,
    }


def parse_llvm_bin(bin_path: pathlib.Path, llvm_bin: pathlib.Path, group: str) -> dict[str, Any]:
    elf = pathlib.Path(str(bin_path) + ".elf")
    raw_size = bin_path.stat().st_size
    sec: dict[str, tuple[int, int]] = {}
    if elf.exists():
        out = subprocess.check_output(
            [str(llvm_bin / "llvm-objdump"), "-h", str(elf)], text=True
        )
        for line in out.splitlines():
            m = re.match(r"^\s*\d+\s+(\S+)\s+([0-9a-fA-F]+)\s+([0-9a-fA-F]+)\s+", line)
            if m:
                sec[m[1]] = (int(m[2], 16), int(m[3], 16))

    text_sz = sec.get(".maux_entry", (0, 0))[0] + sec.get(".text", (0, 0))[0]
    rodata_sz = sec.get(".rodata", (0, 0))[0]
    data_sz = sec.get(".data", (0, 0))[0]
    bss_sz = sec.get(".bss", (0, 0))[0]
    datasave_sz = sec.get(".maux_datasave", (0, 0))[0]
    noinit_sz = sec.get(".noinit", (0, 0))[0]
    lc_sz = sec.get(".lc", (0, 0))[0]
    zp_sz = sec.get(".zp.data", (0, 0))[0] + sec.get(".zp.bss", (0, 0))[0] + 32  # +32 B __rc0..__rc31

    # Exact __heap_start from symbol table if present
    heap_start = None
    if elf.exists():
        nm = subprocess.check_output(
            [str(llvm_bin / "llvm-nm"), str(elf)], text=True
        )
        m = re.search(r"^([0-9a-fA-F]+)\s+\S\s+__heap_start$", nm, re.M)
        if m:
            heap_start = int(m[1], 16)
    if heap_start is None:
        if ".noinit" in sec:
            heap_start = sec[".noinit"][1] + sec[".noinit"][0]
        elif ".maux_datasave" in sec:
            heap_start = sec[".maux_datasave"][1] + sec[".maux_datasave"][0]
        else:
            heap_start = LOAD_BASE + raw_size + bss_sz

    heap_plus_stack = STACK_TOP - heap_start
    usable_heap = max(0, heap_plus_stack - DEFAULT_STACK_RESERVE)
    be00_margin = COLD_LOAD_LIMIT - (LOAD_BASE + raw_size)
    return {
        "name": bin_path.stem,
        "group": group,
        "toolchain": "llvm-mos",
        "path": str(bin_path),
        "bin_bytes": raw_size,
        "be00_margin": be00_margin,
        "uses_lc": lc_sz > 0,
        "lc_bytes": lc_sz,
        "text_bytes": text_sz,
        "rodata_bytes": rodata_sz,
        "data_bytes": data_sz,
        "bss_bytes": bss_sz,
        "datasave_bytes": datasave_sz,
        "noinit_bytes": noinit_sz,
        "zp_bytes": zp_sz,
        "heap_start": heap_start,
        "heap_plus_stack": heap_plus_stack,
        "usable_heap_2k_stack": usable_heap,
    }


def parse_cc65_bin(bin_path: pathlib.Path, group: str) -> dict[str, Any]:
    map_path = bin_path.with_suffix(".map")
    raw_size = bin_path.stat().st_size
    segs: dict[str, tuple[int, int, int]] = {}
    if map_path.exists():
        in_seg = False
        for line in map_path.read_text(errors="replace").splitlines():
            if line.startswith("Segment list:"):
                in_seg = True
                continue
            if in_seg:
                if line.startswith("Exports list"):
                    break
                m = re.match(
                    r"^([A-Z0-9_]+)\s+([0-9A-Fa-f]+)\s+([0-9A-Fa-f]+)\s+([0-9A-Fa-f]+)",
                    line,
                )
                if m:
                    segs[m[1]] = (int(m[2], 16), int(m[3], 16), int(m[4], 16))

    text_sz = (
        segs.get("STARTUP", (0, 0, 0))[2]
        + segs.get("LOWCODE", (0, 0, 0))[2]
        + segs.get("ONCE", (0, 0, 0))[2]
        + segs.get("CODE", (0, 0, 0))[2]
    )
    rodata_sz = segs.get("RODATA", (0, 0, 0))[2]
    data_sz = segs.get("DATA", (0, 0, 0))[2]
    bss_sz = segs.get("BSS", (0, 0, 0))[2]
    zp_sz = segs.get("ZEROPAGE", (0, 0, 0))[2]
    if "BSS" in segs:
        heap_start = segs["BSS"][0] + segs["BSS"][2]
    else:
        heap_start = LOAD_BASE + raw_size + bss_sz

    heap_plus_stack = STACK_TOP - heap_start
    usable_heap = max(0, heap_plus_stack - DEFAULT_STACK_RESERVE)
    be00_margin = COLD_LOAD_LIMIT - (LOAD_BASE + raw_size)
    return {
        "name": bin_path.stem,
        "group": group,
        "toolchain": "cc65",
        "path": str(bin_path),
        "bin_bytes": raw_size,
        "be00_margin": be00_margin,
        "uses_lc": False,
        "lc_bytes": 0,
        "text_bytes": text_sz,
        "rodata_bytes": rodata_sz,
        "data_bytes": data_sz,
        "bss_bytes": bss_sz,
        "datasave_bytes": 0,
        "noinit_bytes": 0,
        "zp_bytes": zp_sz,
        "heap_start": heap_start,
        "heap_plus_stack": heap_plus_stack,
        "usable_heap_2k_stack": usable_heap,
    }


def attach_zx02(root: pathlib.Path, records: list[dict[str, Any]]) -> None:
    if not records:
        return
    tool = root / "build/tools/a2zx02size"
    if not tool.exists():
        subprocess.check_call(
            ["go", "build", "-buildvcs=false", "-o", str(tool), "./cmd/a2zx02size"], cwd=str(root)
        )
    paths = [r["path"] for r in records]
    out = subprocess.check_output([str(tool), *paths], text=True)
    by_path = {e["path"]: e for e in json.loads(out)}
    for r in records:
        e = by_path.get(r["path"])
        if e:
            r["zx02_bytes"] = e["zx02_bytes"]
            r["zx02_stream_bytes"] = e["stream_bytes"]


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.new("sha256")
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def git_head(root: pathlib.Path) -> tuple[str | None, str | None]:
    """Return (HEAD sha, reason). Reason is None on success."""
    try:
        out = subprocess.check_output(
            ["git", "-C", str(root), "rev-parse", "--verify", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=30,
            env={**os.environ, "GIT_OPTIONAL_LOCKS": "0"},
        )
    except (FileNotFoundError, subprocess.CalledProcessError, subprocess.TimeoutExpired):
        return None, "git HEAD unavailable (not a checkout or git missing)"
    return out.strip(), None


def git_dirty(root: pathlib.Path) -> tuple[bool | None, str | None]:
    """Return (dirty flag, reason). Untracked files count as dirty."""
    try:
        out = subprocess.check_output(
            ["git", "-C", str(root), "status", "--porcelain"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=30,
            env={**os.environ, "GIT_OPTIONAL_LOCKS": "0"},
        )
    except (FileNotFoundError, subprocess.CalledProcessError, subprocess.TimeoutExpired):
        return None, "git status unavailable (not a checkout or git missing)"
    return bool(out.strip()), None


def tool_version(binary: pathlib.Path) -> tuple[str | None, str | None]:
    """Return (first --version line, reason). Reason is None on success."""
    if not binary.is_file():
        return None, f"binary missing: {binary.name} not installed here"
    try:
        out = subprocess.check_output(
            [str(binary), "--version"], text=True, stderr=subprocess.STDOUT, timeout=30
        )
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
        return None, f"--version failed: {type(exc).__name__}"
    line = out.strip().splitlines()
    if not line:
        return None, "--version printed nothing"
    return line[0].strip(), None


def find_cc65_bin(root: pathlib.Path) -> pathlib.Path | None:
    for cand in (
        root / "toolchains/.install/cc65/bin/cc65",
        root / "toolchains/.install/cc65/bin/cl65",
    ):
        if cand.is_file():
            return cand
    return None


def find_llvm_cc(root: pathlib.Path) -> pathlib.Path | None:
    for cand in (
        root / "toolchains/.install/llvm-mos-repaired/bin/mos-common-clang",
        root / "toolchains/.install/llvm-mos/bin/mos-common-clang",
    ):
        if cand.is_file():
            return cand
    return None


def collect_inputs(
    root: pathlib.Path,
    ledger_path: pathlib.Path | None,
    ledger_written: bool,
    zx02: bool,
) -> dict[str, Any]:
    """Opt-in build-provenance sidecar. Never raises: gaps record explicit reasons.

    An observed checkout does NOT prove older binaries were built from it;
    compare binary mtimes and inputs.sha256 manifests where available.
    """
    script = pathlib.Path(__file__).resolve()
    try:
        script_rel = str(script.relative_to(root.resolve()))
    except ValueError:
        script_rel = str(script)

    head, head_reason = git_head(root)
    dirty, dirty_reason = git_dirty(root) if head is not None else (None, "no HEAD to compare")
    checkout: dict[str, Any] = {"head": head, "dirty": dirty}
    if head_reason is not None:
        checkout["reason"] = head_reason
    elif dirty_reason is not None:
        checkout["reason"] = dirty_reason

    toolchains: dict[str, Any] = {}
    for label, finder in (("cc65", find_cc65_bin), ("llvm-mos", find_llvm_cc)):
        binary = finder(root)
        if binary is None:
            toolchains[label] = {
                "path": None,
                "version": None,
                "reason": "toolchain binary not installed under toolchains/.install",
            }
            continue
        try:
            rel = str(binary.relative_to(root.resolve()))
        except ValueError:
            rel = str(binary)
        version, reason = tool_version(binary)
        entry: dict[str, Any] = {"path": rel, "version": version}
        if reason is not None:
            entry["reason"] = reason
        toolchains[label] = entry

    cpoll: dict[str, Any] = {}
    for label, rel in (
        ("cc65", "build/bin/maux/cpoll.bin"),
        ("llvm-mos", "build/bin/maux-llvm/cpoll.bin"),
    ):
        p = root / rel
        if p.is_file():
            cpoll[label] = {"path": rel, "sha256": sha256_file(p)}
        else:
            cpoll[label] = {
                "path": rel,
                "sha256": None,
                "reason": "binary missing; build it first (e.g. make maux-poll-images)",
            }

    if ledger_written and ledger_path is not None:
        ledger = {"path": str(ledger_path), "sha256": sha256_file(ledger_path)}
    else:
        ledger = {
            "path": str(ledger_path) if ledger_path is not None else None,
            "sha256": None,
            "reason": "ledger not written to a file; pass --json to bind it",
        }

    return {
        "schema": "mem-ledger-inputs/1",
        "ledger": ledger,
        "tool": {"path": script_rel, "sha256": sha256_file(script)},
        "checkout": checkout,
        "toolchains": toolchains,
        "cpoll": cpoll,
        "options": {"zx02": zx02},
        "note": (
            "An observed checkout does not prove older binaries were built from it; "
            "compare binary mtimes and inputs.sha256 manifests where available."
        ),
    }


def reject_colliding_outputs(
    parser: argparse.ArgumentParser, labeled: list[tuple[str, pathlib.Path | None]]
) -> None:
    """Refuse overlapping measurement outputs before anything is written.

    Call only when the opt-in provenance sidecar is requested; without it
    the legacy outputs keep their historical behavior byte for byte.

    Compares resolved absolute paths (catches `./` and symlinked aliases) and,
    where both files already exist, device+inode identity (catches hardlinks).
    The explicit `--check-budget` input is included so a measurement can never
    overwrite its own budget baseline.
    """
    given = [(label, path) for label, path in labeled if path is not None]
    resolved = [(label, os.path.realpath(os.path.abspath(path))) for label, path in given]
    seen: dict[str, str] = {}
    for label, real in resolved:
        if real in seen:
            parser.error(
                f"{label} and {seen[real]} resolve to the same file: {real} "
                "(refusing to overwrite a measurement output)"
            )
        seen[real] = label
    for i in range(len(given)):
        for j in range(i + 1, len(given)):
            if resolved[i][1] == resolved[j][1]:
                continue  # already reported above
            try:
                same = os.path.samefile(given[i][1], given[j][1])
            except OSError:
                continue  # at least one side does not exist yet
            if same:
                parser.error(
                    f"{given[i][0]} and {given[j][0]} are the same existing file "
                    "(refusing to overwrite a measurement output)"
                )


def reject_measured_aliases(
    parser: argparse.ArgumentParser,
    labeled: list[tuple[str, pathlib.Path | None]],
    measured_dirs: list[pathlib.Path],
) -> None:
    """Refuse outputs that would land on the measured inputs (A2-033 F1).

    Call only when the opt-in provenance sidecar is requested, before any
    write. An output is refused if its resolved path lies inside a measured
    directory (the app scan directories and the kernel build directory), or
    if it is an existing file sharing device+inode with any file there
    (hardlink). Otherwise a sidecar could hash a ledger that had just
    overwritten the binary it claims to describe.
    """
    dirs = [pathlib.Path(os.path.realpath(d)) for d in measured_dirs if d.exists()]
    inodes: set[tuple[int, int]] = set()
    for d in dirs:
        for f in d.rglob("*"):
            try:
                st = f.stat()
            except OSError:
                continue
            if f.is_file():
                inodes.add((st.st_dev, st.st_ino))
    for label, path in labeled:
        if path is None:
            continue
        real = pathlib.Path(os.path.realpath(os.path.abspath(path)))
        for d in dirs:
            if real == d or d in real.parents:
                parser.error(
                    f"{label} resolves inside measured input directory {d}: {real} "
                    "(refusing to overwrite a measured input)"
                )
        try:
            st = real.stat()
        except OSError:
            continue
        if (st.st_dev, st.st_ino) in inodes:
            parser.error(
                f"{label} is the same file as a measured input (hardlink): {real} "
                "(refusing to overwrite a measured input)"
            )


def format_markdown(kernel: dict[str, Any] | None, records: list[dict[str, Any]]) -> str:
    lines: list[str] = []
    if kernel:
        lines.append("## Kernel Static Memory Boundaries")
        lines.append("")
        lines.append("| Region | Origin | Used (B) | Limit / Cap | Free (B) |")
        lines.append("|---|---:|---:|---:|---:|")
        lines.append(
            f"| Flat resident (`MAUXPLAY.SYSTEM`) | `${kernel['flat_org']:04X}` | {kernel['flat_size']:,} | `PT_HOLD` `${kernel['pt_hold']:04X}` | {kernel['flat_free']:,} |"
        )
        lines.append(
            f"| `KSEG` (Main LC Bank 2) | `${kernel['kseg_org']:04X}` | {kernel['kseg_size']:,} | {kernel['kseg_cap']:,} B | {kernel['kseg_free']:,} |"
        )
        lines.append(
            f"| `LSEG` (Main low play seg) | `${kernel['lseg_org']:04X}` | {kernel['lseg_size']:,} | {kernel['lseg_cap']:,} B | {kernel['lseg_free']:,} |"
        )
        if kernel["kbss_size"] is not None:
            lines.append(
                f"| `KBSS` (Main low scratch/state) | `${kernel['kbss_org']:04X}` | {kernel['kbss_size']:,} | `${kernel['kbss_limit']:04X}` | {kernel['kbss_free']:,} |"
            )
        lines.append(
            f"| ProDOS MLI I/O buffers (4x1 KiB) | `${kernel['mli_iobuf_base']:04X}` | {kernel['mli_iobuf_bytes']:,} | `$B800` | 0 |"
        )
        lines.append(
            f"| `PMLI_XFER_BUF` / `KST_OUT` | `${kernel['pmli_xfer_base']:04X}` | {kernel['pmli_xfer_bytes']:,} | `$BA00` | 0 |"
        )
        lines.append(
            f"| `OFT_SLOT_BASE` (16x68 B) | `${kernel['oft_slot_base']:04X}` | {kernel['oft_slot_bytes']:,} | `$BF00` | {0xBF00 - (kernel['oft_slot_base'] + kernel['oft_slot_bytes']):,} |"
        )
        lines.append("")

    has_zx = any("zx02_bytes" in r for r in records)
    lines.append("## Userland Binary Memory Ledger")
    lines.append("")
    hdr = "| Group | App | TC | Bin (B) | `$BE00` Margin | `.text` | `.rodata` | `.data` | `.bss` | `.lc` | ZP | Heap+Stack (B) | Usable Heap (-2K) |"
    sep = "|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|"
    if has_zx:
        hdr += " ZX02 (B) | Stream (B) |"
        sep += "---:|---:|"
    lines.append(hdr)
    lines.append(sep)
    for r in sorted(records, key=lambda x: (-x["bin_bytes"], x["group"], x["name"])):
        row = (
            f"| {r['group']} | `{r['name']}` | {r['toolchain']} | {r['bin_bytes']:,} | "
            f"{r['be00_margin']:,} | {r['text_bytes']:,} | {r['rodata_bytes']:,} | "
            f"{r['data_bytes']:,} | {r['bss_bytes']:,} | {r['lc_bytes']:,} | "
            f"{r['zp_bytes']} | {r['heap_plus_stack']:,} | {r['usable_heap_2k_stack']:,} |"
        )
        if has_zx:
            row += f" {r.get('zx02_bytes', 0):,} | {r.get('zx02_stream_bytes', 0):,} |"
        lines.append(row)
    lines.append("")
    return "\n".join(lines)


def check_budget(
    budget_path: pathlib.Path,
    kernel: dict[str, Any] | None,
    records: list[dict[str, Any]],
) -> int:
    cfg = json.loads(budget_path.read_text())
    warns: list[str] = []
    fails: list[str] = []

    if kernel and "kernel" in cfg:
        kc = cfg["kernel"]
        for key, label in (
            ("flat_free", "kernel flat free"),
            ("kseg_free", "kernel KSEG free"),
            ("lseg_free", "kernel LSEG free"),
            ("kbss_free", "kernel KBSS free"),
        ):
            if key in kc and kernel.get(key) is not None:
                val = kernel[key]
                if val < kc[key]["fail_min"]:
                    fails.append(f"{label}: {val} B < fail_min {kc[key]['fail_min']} B")
                elif val < kc[key]["warn_min"]:
                    warns.append(f"{label}: {val} B < warn_min {kc[key]['warn_min']} B")

    by_id = {f"{r['group']}/{r['name']}": r for r in records}
    for app_id, lim in cfg.get("apps", {}).items():
        r = by_id.get(app_id)
        if not r:
            warns.append(f"{app_id}: binary not built (skipped)")
            continue
        if "bin_fail_max" in lim and r["bin_bytes"] > lim["bin_fail_max"]:
            fails.append(f"{app_id}: bin {r['bin_bytes']} B > fail_max {lim['bin_fail_max']} B")
        elif "bin_warn_max" in lim and r["bin_bytes"] > lim["bin_warn_max"]:
            warns.append(f"{app_id}: bin {r['bin_bytes']} B > warn_max {lim['bin_warn_max']} B")
        if "heap_fail_min" in lim and r["usable_heap_2k_stack"] < lim["heap_fail_min"]:
            fails.append(
                f"{app_id}: usable_heap {r['usable_heap_2k_stack']} B < fail_min {lim['heap_fail_min']} B"
            )
        elif "heap_warn_min" in lim and r["usable_heap_2k_stack"] < lim["heap_warn_min"]:
            warns.append(
                f"{app_id}: usable_heap {r['usable_heap_2k_stack']} B < warn_min {lim['heap_warn_min']} B"
            )
        if (
            "zx02_fail_max" in lim
            and "zx02_stream_bytes" in r
            and r["zx02_stream_bytes"] > lim["zx02_fail_max"]
        ):
            fails.append(
                f"{app_id}: zx02_stream {r['zx02_stream_bytes']} B > fail_max {lim['zx02_fail_max']} B"
            )

    for w in warns:
        print(f"WARN: {w}")
    for f in fails:
        print(f"FAIL: {f}", file=sys.stderr)
    if fails:
        print(f"mem-budget: FAIL ({len(fails)} failure(s), {len(warns)} warning(s))", file=sys.stderr)
        return 1
    print(f"mem-budget: PASS ({len(warns)} warning(s), {len(cfg.get('apps', {}))} budgeted apps)")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="maux static memory ledger & budget checker")
    ap.add_argument("--root", type=pathlib.Path, default=pathlib.Path(__file__).resolve().parent.parent)
    ap.add_argument("--kernel-dir", type=pathlib.Path, default=None)
    ap.add_argument("--zx02", action="store_true", help="Compute exact ZX02 + 4K streaming transfer sizes")
    ap.add_argument("--json", type=pathlib.Path, default=None)
    ap.add_argument("--markdown", type=pathlib.Path, default=None)
    ap.add_argument("--check-budget", type=pathlib.Path, default=None)
    ap.add_argument(
        "--record-inputs",
        type=pathlib.Path,
        default=None,
        help="Write an opt-in build-provenance sidecar (checkout SHA/dirty state, "
        "tool and toolchain versions, cpoll hashes). Default reports are unchanged.",
    )
    args = ap.parse_args()

    # Only when the opt-in sidecar is requested: without --record-inputs the
    # legacy outputs keep their historical behavior byte for byte.
    if args.record_inputs is not None:
        reject_colliding_outputs(
            ap,
            [
                ("--json", args.json),
                ("--markdown", args.markdown),
                ("--record-inputs", args.record_inputs),
                ("--check-budget", args.check_budget),
            ],
        )

    root = args.root.resolve()
    llvm_bin = find_llvm_bin(root)

    kdir = args.kernel_dir
    if kdir is None and (root / "third_party/src/maux-patched/build/MAUXPLAY.SYSTEM").exists():
        kdir = root / "third_party/src/maux-patched"
    scan_dirs = [
        ("maux-llvm", root / "build/bin/maux-llvm", "llvm"),
        ("ports", root / "build/bin/ports", "llvm"),
        ("maux-cc65", root / "build/bin/maux", "cc65"),
        ("netd", root / "build/netd", "cc65"),
    ]
    if args.record_inputs is not None:
        reject_measured_aliases(
            ap,
            [
                ("--json", args.json),
                ("--markdown", args.markdown),
                ("--record-inputs", args.record_inputs),
            ],
            [d for _, d, _ in scan_dirs] + ([kdir / "build"] if kdir else []),
        )
    kernel = parse_kernel(kdir) if kdir else None

    records: list[dict[str, Any]] = []
    for group, d, kind in scan_dirs:
        if not d.exists():
            continue
        for b in sorted(d.glob("*.bin")):
            if kind == "llvm":
                records.append(parse_llvm_bin(b, llvm_bin, group))
            else:
                records.append(parse_cc65_bin(b, group))

    if args.zx02:
        attach_zx02(root, records)

    md = format_markdown(kernel, records)
    if args.markdown:
        args.markdown.parent.mkdir(parents=True, exist_ok=True)
        args.markdown.write_text(md)
    elif not args.check_budget:
        print(md)

    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        payload = {"kernel": kernel, "apps": records}
        args.json.write_text(json.dumps(payload, indent=2) + "\n")

    if args.record_inputs:
        args.record_inputs.parent.mkdir(parents=True, exist_ok=True)
        provenance = collect_inputs(root, args.json, args.json is not None, args.zx02)
        args.record_inputs.write_text(json.dumps(provenance, indent=2) + "\n")

    if args.check_budget:
        return check_budget(args.check_budget, kernel, records)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
