#!/usr/bin/env python3
"""A2-4249 (gh#118/#99/#110): 65C02 dirty-span apply microbench on a2emu65.

Assembles apps/maux/woz_hgr_span.s (ca65/ld65, 65C02) and measures exact
emulator cycles for:
  * per-span apply, k = 1,2,4,8,16,40 payload bytes, RAM-stream and
    FIFO-stream (page-aligned $B000 emulator stand-in with inx; hardware
    Slot-1 DATA-register cycles are reported separately as measured -
    2*(4*spans+payload)) -- vs the A2-4209 section 6.2 model;
  * end-to-end replay of A2-4243 demo frame span streams
    (wireframe-torus32, solid-torus32, solid-cube, maze, frame 4 of 8,
    diffed vs frame 3) with bit-exact HGR output checks, cycles/frame
    and effective FPS @ 1.023 MHz for RAM and FIFO paths (both measured
    stand-in and hardware-adjusted FIFO), plus measured full-frame copy,
    the 4-cycle dual-page flip, and A2-4209-modelled dirty rows
    (792 cyc/row, labelled MODEL);
  * page-select clamp checks (page $40 writes $4000 page, invalid $00/$60
    clamp safely to $2000 page).
Demo spans come from the real in-tree RP2350 gfx core
(firmware/wpu-gfx/src/wpu_gfx_core.c, landed with PR #211): its encoder
output is regrouped from flat diff order into (y, byte_off) HGR-row
spans. A2_4243_GFX may override the core directory for experiments; if
no core is found a seeded synthetic stream with the A2-4243 payload
totals is used and provenance says so (the host qualifier rejects it).
HOST/EMU evidence only; no hardware.
Usage: bench-dirty-spans-65c02.py [--json OUT.json] [--work DIR]
"""
import argparse
import json
import os
import random
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
A2_HZ = 1_023_000
KS = [1, 2, 4, 8, 16, 40]
MODEL_4209 = {1: 44, 2: 58, 4: 86, 8: 142, 16: 222, 40: 510}
SCENES = [  # name, mode(0 wire,1 solid,2 maze), mesh builtin id, A2-4243 avg payload B
    ("wireframe-torus32", 0, 2, 1353.7),
    ("solid-torus32", 1, 2, 1095.9),
    ("solid-cube", 1, 0, 1893.7),
    ("maze", 2, 0, 3865.5),
]
DUMP_C = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wpu_gfx_core.h"
static wpu_gfx_ctx_t ctx;
static uint8_t cur[8192];
int main(void) {
    uint32_t cube, torus; int f, scene;
    wpu_gfx_init(&ctx);
    if (wpu_gfx_builtin_mesh(&ctx, 7, 0, &cube) != 0) return 1;
    if (wpu_gfx_builtin_mesh(&ctx, 7, 2, &torus) != 0) return 1;
    for (scene = 0; scene < 4; scene++) {
        for (f = 0; f < 8; f++) {
            uint8_t ang = (uint8_t)(f * 8);
            wpu_gfx_clear(&ctx, 0);
            if (scene == 0) wpu_gfx_draw_wireframe(&ctx, 7, torus, ang, (uint8_t)(ang/2), 0, 15);
            else if (scene == 1) wpu_gfx_draw_solid(&ctx, 7, torus, ang, (uint8_t)(ang/2), (uint8_t)(ang/4), 15, 1);
            else if (scene == 2) wpu_gfx_draw_solid(&ctx, 7, cube, ang, (uint8_t)(ang/2), (uint8_t)(ang/4), 15, 1);
            else wpu_gfx_render_maze(&ctx, (uint8_t)f);
            wpu_gfx_encode_hgr(&ctx, cur);
            fwrite(cur, 1, sizeof cur, stdout);
        }
    }
    return 0;
}
"""

def hgr_off(xbyte, y):
    return (y & 7) * 1024 + ((y >> 3) & 1) * 128 + ((y >> 4) & 3) * 256 + (y >> 6) * 40 + xbyte

INV = {}
for _y in range(192):
    for _b in range(40):
        INV[hgr_off(_b, _y)] = (_y, _b)

def diff_to_spans(cur, prev):
    """Regroup flat HGR diff into (y, byte_off) runs; returns (stream, stats)."""
    runs = {}
    for off in range(8192):
        if cur[off] != prev[off] and off in INV:
            y, b = INV[off]
            runs.setdefault(y, []).append((b, cur[off]))
    stream = bytearray()
    payload = nspans = 0
    rows = set()
    for y in sorted(runs):
        items = sorted(runs[y])
        start = prev_b = None
        buf = bytearray()
        def flush():
            nonlocal payload, nspans
            if buf:
                stream.extend(bytes([y, 0, start, len(buf)])); stream.extend(buf)
                payload += len(buf); nspans += 1; rows.add(y)
        for b, v in items:
            if start is None or b != prev_b + 1:
                flush(); start = b; buf = bytearray()
            buf.append(v); prev_b = b
        flush()
    return bytes(stream), {"payload_bytes": payload, "spans": nspans,
                            "dirty_rows": len(rows), "stream_bytes": len(stream)}

def synthetic_stream(seed, target_payload):
    rng = random.Random(seed)
    stream = bytearray(); payload = 0
    page = bytearray(8192)
    while payload < target_payload:
        y = rng.randrange(192); off = rng.randrange(40)
        ln = min(rng.choice([1, 2, 3, 4, 6, 8, 12]), 40 - off, target_payload - payload)
        data = bytes(rng.randrange(256) for _ in range(ln))
        stream.extend(bytes([y, 0, off, ln])); stream.extend(data); payload += ln
        for k, v in enumerate(data):
            page[hgr_off(off + k, y)] = v
    return bytes(stream), bytes(page)

def find_tool(name, cands):
    for c in cands:
        if c and Path(c).exists():
            return str(c)
    w = shutil.which(name)
    if not w:
        sys.exit(f"bench-dirty-spans: missing {name} (set PATH or CA65_DIR/A2EMU65)")
    return w

class Emu:
    def __init__(self, work):
        self.work = Path(work)
        self.cc65 = Path(os.environ.get("CA65_DIR", ROOT / "toolchains/.install/cc65/bin"))
        ca65 = find_tool("ca65", [self.cc65 / "ca65", ROOT.parent / "wozix/toolchains/.install/cc65/bin/ca65"])
        ld65 = find_tool("ld65", [Path(ca65).with_name("ld65")])
        self.emu = find_tool("a2emu65", [os.environ.get("A2EMU65", ""), ROOT / "tools/a2emu65", ROOT.parent / "tools/a2emu65"])
        obj = self.work / "woz_hgr_span.o"; binary = self.work / "woz_hgr_span.bin"
        cfg = self.work / "woz_hgr_span.cfg"
        cfg.write_text("MEMORY { BIN: start = $0800, size = $3000, fill = $00; }\n"
                       "SEGMENTS { CODE: load = BIN, type = rw; }\n")
        for cmd in ([ca65, "--cpu", "65SC02", "-I", str(ROOT / "apps/common"), "-o", str(obj),
                     str(ROOT / "apps/maux/woz_hgr_span.s")],
                    [ld65, "-C", str(cfg), "-o", str(binary), str(obj)]):
            r = subprocess.run(cmd, capture_output=True, text=True)
            if r.returncode:
                sys.exit(f"bench-dirty-spans: build failed {cmd[0]}\n{r.stdout}{r.stderr}")
        self.binary = binary
        self._n = 0

    def run(self, mode, stream=b"", nspans=0, pagehi=0x20, preload=None, dump_page=None):
        self._n += 1
        tag = self.work / f"r{self._n}"
        par = tag.with_name(tag.name + ".par"); par.write_bytes(bytes([mode, nspans & 255, (nspans >> 8) & 255, pagehi]))
        sf = tag.with_name(tag.name + ".stream"); sf.write_bytes(stream if mode != 3 else stream)
        cmd = [self.emu, "--load", f"main:0x800:{self.binary}",
               "--load", f"main:0x7000:{par}",
               "--pc", "0x800", "--halt-pc", "0x780", "--max-cycles", "400000000"]
        if mode == 0:
            cmd += ["--load", f"main:0x9000:{sf}"]
        elif mode == 1:
            cmd += ["--load", f"main:0xB000:{sf}"]
        elif mode == 3:
            cmd += ["--load", f"main:0x9000:{sf}"]
        if preload is not None:
            pf = tag.with_name(tag.name + ".pre"); pf.write_bytes(preload)
            cmd += ["--load", f"main:{pagehi << 8:#x}:{pf}"]
        dump_hi = pagehi if dump_page is None else dump_page
        addr = dump_hi << 8
        cmd += ["--dump", f"main:0x{addr:04X}:8192"]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        m = re.search(r"HALT=HALT_PC cycles=(\d+)", r.stdout)
        if not m:
            sys.exit(f"bench-dirty-spans: a2emu65 no halt rc={r.returncode}\n{r.stdout[-1500:]}{r.stderr[-500:]}")
        dm = re.search(rf"main:\${addr:04X}: ([0-9a-fA-F ]+)", r.stdout)
        dump = bytes.fromhex(dm.group(1).replace(" ", ""))[:8192] if dm else b""
        return int(m.group(1)), dump

def page_checks(emu):
    """Verify $40 page-2 writes and $20 clamp for invalid $00/$60 pagehi."""
    payload = bytes([0x81, 0x42, 0xA5])
    stream = bytes([100, 0, 10, len(payload)]) + payload
    exp = bytearray(8192)
    for i, v in enumerate(payload):
        exp[hgr_off(10 + i, 100)] = v
    out = {}
    cases = (("page_20", 0x20, 0x20), ("page_40", 0x40, 0x40),
             ("invalid_00_clamps_20", 0x00, 0x20),
             ("invalid_60_clamps_20", 0x60, 0x20))
    for key, pagehi, dump_page in cases:
        _cyc, dump = emu.run(0, stream, 1, pagehi=pagehi, dump_page=dump_page)
        ok = dump == bytes(exp)
        out[key] = ok
        if not ok:
            sys.exit(f"FAIL page select {key} pagehi={pagehi:#x} dump_page={dump_page:#x}")
    return out

def demo_frames(work):
    """Returns (frames[scene] = list of 8 HGR images or None, provenance)."""
    gfx = None
    for cand in (os.environ.get("A2_4243_GFX", ""),
                 ROOT / "firmware/wpu-gfx"):
        if cand and (Path(cand) / "src/wpu_gfx_core.c").exists():
            gfx = Path(cand); break
    if gfx is None:
        return None, "synthetic-seeded (in-tree firmware/wpu-gfx absent; payload totals from A2-4243 report)"
    src = Path(work) / "dump4243.c"; src.write_text(DUMP_C)
    exe = Path(work) / "dump4243"
    cands = ["cc", "clang", "gcc"]
    cc = next((shutil.which(c) for c in cands if shutil.which(c)), None)
    if not cc:
        return None, "synthetic-seeded (no host C compiler for A2-4243 core)"
    flags = []
    test = subprocess.run([cc, "-fsanitize=address,undefined", "-xc", "/dev/null", "-o", str(Path(work) / "asantest")],
                          capture_output=True, text=True)
    if test.returncode == 0:
        flags = ["-fsanitize=address,undefined"]
    r = subprocess.run([cc, "-O2", "-std=c99", "-Wall", "-Wextra", *flags,
                        "-I", str(gfx / "include"), "-I", str(gfx.parent / "wpu-runtime/include"),
                        str(src), str(gfx / "src/wpu_gfx_core.c"),
                        "-o", str(exe)], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"bench-dirty-spans: A2-4243 harness build failed\n{r.stderr[-2000:]}")
    r = subprocess.run([str(exe)], capture_output=True, timeout=300)
    if r.returncode or len(r.stdout) != 4 * 8 * 8192:
        sys.exit(f"bench-dirty-spans: A2-4243 harness bad output rc={r.returncode} bytes={len(r.stdout)}")
    frames = [[r.stdout[(s * 8 + f) * 8192:(s * 8 + f + 1) * 8192] for f in range(8)] for s in range(4)]
    try:
        gfx_rel = (gfx / "src/wpu_gfx_core.c").resolve().relative_to(ROOT)
    except ValueError:
        gfx_rel = (gfx / "src/wpu_gfx_core.c").resolve()
    return frames, f"wpu-gfx core ({gfx_rel}) frames 0..7, span frame = 4 vs 3"

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", type=Path)
    ap.add_argument("--work", type=Path)
    args = ap.parse_args()
    work = args.work or Path(tempfile.mkdtemp(prefix="a24249-bench-"))
    work.mkdir(parents=True, exist_ok=True)
    emu = Emu(work)
    out = {"a2_hz": A2_HZ, "fifo_standin_base": "0xB000",
           "fifo_hw_adjust": "measured - 2*(4*spans + payload_bytes)",
           "per_span": {}, "demos": {}}

    base_ram, _ = emu.run(0, b"", 0)
    base_fifo, _ = emu.run(1, b"", 0)
    print(f"baseline (nspans=0) RAM={base_ram} FIFO={base_fifo} cycles")
    for mode, label, base in ((0, "ram", base_ram), (1, "fifo", base_fifo)):
        out["per_span"][label] = {}
        if label == "fifo":
            out["per_span"]["fifo_hw"] = {}
        print(f"\nper-span ({label}), cycles = total - baseline:")
        if label == "fifo":
            print(" k   measured  hw_adjusted  A2-4209-model  delta")
        else:
            print(" k   measured  A2-4209-model  delta")
        for k in KS:
            payload = bytes((0x80 + i) & 0xFF for i in range(k))
            stream = bytes([100, 0, 10, k]) + payload
            cyc, dump = emu.run(mode, stream, 1)
            exp = bytearray(8192)
            for i, v in enumerate(payload):
                exp[hgr_off(10 + i, 100)] = v
            if dump != bytes(exp):
                sys.exit(f"FAIL per-span bit-exact {label} k={k}")
            meas = cyc - base
            out["per_span"][label][str(k)] = meas
            if label == "fifo":
                hw = meas - 2 * (4 + k)
                out["per_span"]["fifo_hw"][str(k)] = hw
                print(f" {k:<3} {meas:>8} {hw:>12}  {MODEL_4209[k]:>13}  {meas - MODEL_4209[k]:>+6d}")
            else:
                print(f" {k:<3} {meas:>8}  {MODEL_4209[k]:>13}  {meas - MODEL_4209[k]:>+6d}")

    for label in ("ram", "fifo", "fifo_hw"):
        vals = out["per_span"][label]
        pb = (vals["40"] - vals["1"]) / 39
        ov = vals["1"] - pb
        for kk in KS:
            if abs(vals[str(kk)] - (ov + pb * kk)) > 0.5:
                sys.exit(f"FAIL per-span linearity {label} k={kk} (fit ov={ov} pb={pb})")
        out.setdefault("fit", {})[label] = {"overhead": ov, "per_byte": pb}

    out["page_checks"] = page_checks(emu)
    print("\npage select checks:", " ".join(f"{k}={'PASS' if v else 'FAIL'}" for k, v in out["page_checks"].items()))

    frames, prov = demo_frames(work)
    out["provenance"] = prov
    print(f"\ndemo provenance: {prov}")
    print("\nframe 4 vs 3 replay (bit-exact required):")
    print("scene               payload spans rows  RAMcyc   RAMfps   FIFOcyc  FIFOfps  FIFOhwCyc FIFOhwFps fullcyc flipfps rowcyc(MODEL) rowfps(MODEL)")
    base_full, _ = emu.run(3, bytes(8192), 0)
    empty_full, _ = emu.run(3, bytes(8192), 0)
    full_cyc = base_full  # mode 3 has no span loop; startup included, note in json
    for si, (name, _m, _mesh, avg) in enumerate(SCENES):
        if frames is not None:
            prev, cur = frames[si][3], frames[si][4]
            stream, stats = diff_to_spans(cur, prev)
        else:
            stream, cur = synthetic_stream(4249 + si, int(round(avg)))
            prev = bytes(8192)
            _s, stats = diff_to_spans(cur, prev)
            stream = _s
        cyc, dump = emu.run(0, stream, stats["spans"], preload=prev)
        ram_cyc = cyc - base_ram
        if dump != cur:
            sys.exit(f"FAIL demo RAM bit-exact {name}")
        # FIFO, chunked at span boundaries to <240 stream bytes per run
        chunks, pos, acc = [], 0, 0
        spans_list, i = [], 0
        while i < len(stream):
            ln = stream[i + 3]; total = 4 + ln; spans_list.append(stream[i:i + total]); i += total
        cur_stream, cur_n = bytearray(), 0
        for sp in spans_list:
            if len(cur_stream) + len(sp) > 240 and cur_n:
                chunks.append((bytes(cur_stream), cur_n)); cur_stream, cur_n = bytearray(), 0
            cur_stream += sp; cur_n += 1
        if cur_n:
            chunks.append((bytes(cur_stream), cur_n))
        page = prev; fifo_cyc = 0
        for cs, cn in chunks:
            c2, page = emu.run(1, cs, cn, preload=page)
            fifo_cyc += c2 - base_fifo
        if page != cur:
            sys.exit(f"FAIL demo FIFO bit-exact {name}")
        row_cyc_model = stats["dirty_rows"] * 792
        # Average-frame estimate from ALL 7 transitions (frames 1..7 vs prev),
        # using the measured per-span linear fit (residuals asserted == 0).
        avg_stats = None
        if frames is not None:
            acc = []
            for f in range(1, 8):
                _s, st = diff_to_spans(frames[si][f], frames[si][f - 1])
                acc.append(st)
            avg_stats = {k: sum(a[k] for a in acc) / len(acc) for k in acc[0]}
        fifo_hw_cyc = fifo_cyc - 2 * (4 * stats["spans"] + stats["payload_bytes"])
        if fifo_hw_cyc <= 0:
            sys.exit(f"FAIL demo FIFO hardware-adjusted cycles <= 0 {name}")
        row = {"stats": stats, "ram_cycles": ram_cyc, "ram_fps": A2_HZ / ram_cyc,
               "fifo_cycles": fifo_cyc, "fifo_fps": A2_HZ / fifo_cyc if fifo_cyc else 0,
               "fifo_hw_cycles": fifo_hw_cyc,
               "fifo_hw_fps": A2_HZ / fifo_hw_cyc,
               "full_frame_cycles_measured_mode3_incl_startup": full_cyc,
               "flip_cycles": 4, "flip_fps": A2_HZ / 4,
               "dirty_row_cycles_model_a2_4209": row_cyc_model,
               "dirty_row_fps_model": A2_HZ / row_cyc_model if row_cyc_model else 0,
               "bit_exact_ram": True, "bit_exact_fifo": True}
        if avg_stats is not None:
            for label in ("ram", "fifo", "fifo_hw"):
                fit_l = out["fit"][label]
                cyc_avg = fit_l["overhead"] * avg_stats["spans"] + fit_l["per_byte"] * avg_stats["payload_bytes"]
                row[f"avg_frame_{label}_cycles_fit"] = cyc_avg
                row[f"avg_frame_{label}_fps_fit"] = A2_HZ / cyc_avg
            row["avg_stats_frames1_7"] = avg_stats
        out["demos"][name] = row
        print(f"{name:<20} {stats['payload_bytes']:>7} {stats['spans']:>5} {stats['dirty_rows']:>4}  "
              f"{ram_cyc:>7} {row['ram_fps']:>8.1f} {fifo_cyc:>8} {row['fifo_fps']:>8.1f} "
              f"{fifo_hw_cyc:>9} {row['fifo_hw_fps']:>9.1f}  "
              f"{full_cyc:>7} {row['flip_fps']:>7.0f} {row_cyc_model:>8} {row['dirty_row_fps_model']:>8.1f}")
    out["full_frame_cycles_mode3"] = full_cyc
    print("\nRESULT PASS bit-exact RAM+FIFO per-span and demo frames")
    if args.json:
        args.json.write_text(json.dumps(out, indent=1))
        print(f"json: {args.json}")
    return 0

if __name__ == "__main__":
    sys.exit(main())
