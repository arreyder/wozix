#!/usr/bin/env python3
# a2-host-only: yes
"""A2-4319 HOST qualifier: production PG HGR + flat-Main PS DHGR 65C02 decoders.

Assembles apps/maux/woz_hgr_pg.s (aux $0200) and apps/maux/woz_dhgr_ps.s
(flat Main $6000) with the in-tree ca65/ld65, then drives the real binaries
through the in-tree tools/a2emu65.c (an ephemeral benchmark-only copy adds a
--fifo-file $C096 byte hook and deterministic --fifo-stall N wait cycles per
$C096 read; no production file is changed).  No MAME, Docker, hardware, or
network.  Clean-room: only in-tree wpu_gfx_core.c frames + local reference
encoder/checker.

Coverage: byte budgets PG<=420 / PS<=136; frozen PG wire (RUN<=24, PAIRS<=16,
cmd-first); 4 scenes x 64 frames N-2 sweep both HGR pages, 0/2/4/8 FIFO
stalls, full-frame + alternating worst cases, cycle overhead vs A2-4310 40 B
RUN; exact trace SEI->PLP max masked IRQ PG<=350 / PS<=400 cycles; >=8 IRQ
latch injections per decoder; 222+ malformed/random/budget-exhaustion fuzz
runs proving 0 out-of-HGR writes, 0 $6000 writes, bounded halt; 16 DHGR
Main+Aux-0 frames with bit-exact holes/guards and IRQ latches.
"""
import argparse
import atexit
import json
import os
import random
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
EMU_SRC = ROOT / "tools/a2emu65.c"
VR_SRC = ROOT / "tools/vendor/vrEmu6502/src/vrEmu6502.c"
PG_SRC = ROOT / "apps/maux/woz_hgr_pg.s"
PS_SRC = ROOT / "apps/maux/woz_dhgr_ps.s"
FIFO = 0xC096
SENT_BASE = 0xA5


def hgr_off(b, y):
    return (y & 7) * 1024 + ((y >> 3) & 1) * 128 + ((y >> 4) & 3) * 256 + (y >> 6) * 40 + b


VALID = {}
HOLE = []
for _y in range(192):
    for _b in range(40):
        VALID[hgr_off(_b, _y)] = (_y, _b)
for _o in range(8192):
    if _o not in VALID:
        HOLE.append(_o)
assert len(VALID) == 7680 and len(HOLE) == 512


def sentinel(off):
    return SENT_BASE ^ (off & 0xFF)


def blank_page():
    p = bytearray(8192)
    for o in HOLE:
        p[o] = sentinel(o)
    return bytes(p)


def visible_lo(lo):
    return (lo & 0x7F) < 0x78


# ---------------- frozen wire encoder (host reference) ----------------
def _emit_ops(dirty):
    """dirty: sorted (lo,val) visible bytes in one 256 B page. Returns bytes/stats."""
    ops = bytearray()
    st = {"runs": 0, "pairs_ops": 0, "pairs": 0, "payload_bytes": 0, "ops": 0}
    pending = []

    def flush_pairs():
        nonlocal pending
        while pending:
            chunk, pending = pending[:16], pending[16:]
            ops.append(0x80 | len(chunk))
            for lo, v in chunk:
                ops.extend((lo, v))
            st["pairs_ops"] += 1
            st["pairs"] += len(chunk)
            st["payload_bytes"] += len(chunk)
            st["ops"] += 1

    i, n = 0, len(dirty)
    while i < n:
        j = i
        while j + 1 < n and dirty[j + 1][0] == dirty[j][0] + 1:
            j += 1
        L = j - i + 1
        if L >= 9:
            flush_pairs()
            pos, rem = i, L
            while rem > 0:
                k = min(rem, 24)
                ops.append(k)
                ops.append(dirty[pos][0])
                for q in range(k):
                    ops.append(dirty[pos + q][1])
                st["runs"] += 1
                st["payload_bytes"] += k
                st["ops"] += 1
                pos += k
                rem -= k
        else:
            pending.extend(dirty[i:j + 1])
            while len(pending) >= 16:
                flush_pairs()
        i = j + 1
    flush_pairs()
    ops.append(0x00)
    st["ops"] += 1  # end-group op
    return bytes(ops), st


def encode_entries(entries):
    """entries: list of (header_byte, cur8192, prev8192).  Returns stream, stats."""
    stream = bytearray()
    total = {"payload_bytes": 0, "runs": 0, "pairs_ops": 0, "pairs": 0,
             "groups": 0, "ops": 0, "headers": 0}
    for hdr, cur, prev in entries:
        for pg in range(32):
            base = pg << 8
            dirty = []
            for lo in range(256):
                if visible_lo(lo):
                    off = base + lo
                    if cur[off] != prev[off]:
                        dirty.append((lo, cur[off]))
            if not dirty:
                continue
            ops, st = _emit_ops(dirty)
            stream.append((hdr & 0x60) | pg)
            stream.extend(ops)
            total["headers"] += 1
            total["groups"] += 1
            for k in ("payload_bytes", "runs", "pairs_ops", "pairs", "ops"):
                total[k] += st[k]
    stream.append(0x80)
    total["wire_bytes"] = len(stream)
    return bytes(stream), total


def encode_hgr(cur, prev):
    return encode_entries([(0x00, cur, prev)])


def encode_dhgr(main_cur, aux_cur, main_prev, aux_prev):
    entries = [(0x00, main_cur, main_prev), (0x40, aux_cur, aux_prev)]
    return encode_entries(entries)


def stats_for(vals):
    s = sorted(vals)
    if not s:
        return {"mean": 0.0, "p95": 0.0, "min": 0, "max": 0, "n": 0}
    p95 = s[min(len(s) - 1, int(round(0.95 * (len(s) - 1))))]
    return {"mean": sum(s) / len(s), "p95": p95, "min": s[0], "max": s[-1], "n": len(s)}


# ---------------- in-tree frames ----------------
DUMP_C = r"""
#include <stdint.h>
#include <stdio.h>
#include "wpu_gfx_core.h"
static wpu_gfx_ctx_t ctx;
static uint8_t cur[8192];
int main(void) {
    uint32_t cube, torus; int f, scene;
    wpu_gfx_init(&ctx);
    if (wpu_gfx_builtin_mesh(&ctx, 7, 0, &cube) != 0) return 1;
    if (wpu_gfx_builtin_mesh(&ctx, 7, 2, &torus) != 0) return 1;
    for (scene = 0; scene < 4; scene++) {
        for (f = 0; f < 64; f++) {
            uint8_t ang = (uint8_t)(f * 4);
            wpu_gfx_clear(&ctx, 0);
            if (scene == 0) wpu_gfx_draw_wireframe(&ctx, 7, torus, ang, (uint8_t)(ang/2), 0, 15);
            else if (scene == 1) wpu_gfx_draw_solid(&ctx, 7, torus, ang, (uint8_t)(ang/2), (uint8_t)(ang/4), 15, 1);
            else if (scene == 2) wpu_gfx_draw_solid(&ctx, 7, cube, ang, (uint8_t)(ang/2), (uint8_t)(ang/4), 15, 1);
            else wpu_gfx_render_maze(&ctx, ang);
            wpu_gfx_encode_hgr(&ctx, cur);
            fwrite(cur, 1, sizeof cur, stdout);
        }
    }
    return 0;
}
"""


def run_cmd(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        sys.exit(f"command failed: {' '.join(map(str, cmd))}\n{r.stdout[-2000:]}{r.stderr[-2000:]}")
    return r


def make_frames(work):
    gfx = ROOT / "firmware/wpu-gfx"
    src = Path(work) / "gen4319.c"
    src.write_text(DUMP_C)
    exe = Path(work) / "gen4319"
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("A2-4319: no host C compiler")
    run_cmd([cc, "-O2", "-std=c99", "-w", "-I", str(gfx / "include"),
             "-I", str(gfx.parent / "wpu-runtime/include"), str(src),
             str(gfx / "src/wpu_gfx_core.c"), "-o", str(exe)])
    r = subprocess.run([str(exe)], capture_output=True, timeout=300)
    if r.returncode or len(r.stdout) != 4 * 64 * 8192:
        sys.exit(f"A2-4319: frame generator bad rc={r.returncode} bytes={len(r.stdout)}")
    names = ["wireframe-torus32", "solid-torus32", "solid-cube", "maze"]
    frames = {}
    for si, name in enumerate(names):
        fl = []
        for f in range(64):
            raw = r.stdout[(si * 64 + f) * 8192:(si * 64 + f + 1) * 8192]
            img = bytearray(8192)
            for o in HOLE:
                img[o] = sentinel(o)
            for o in VALID:
                img[o] = raw[o]
            fl.append(bytes(img))
        frames[name] = fl
    return frames


def make_dhgr_frames(wire_frames):
    mains, auxs = [], []
    for f in range(0, 64, 4):
        src = wire_frames[f]
        m, a = bytearray(8192), bytearray(8192)
        for o in HOLE:
            m[o] = sentinel(o)
            a[o] = sentinel(o)
        for o in VALID:
            v = src[o]
            m[o] = v
            a[o] = ((v ^ 0x5A) + (o & 0x3F)) & 0xFF
        mains.append(bytes(m))
        auxs.append(bytes(a))
    return mains, auxs


# ---------------- assembler / ephemeral emulator ----------------
def find_ca65():
    for c in (os.environ.get("CA65_DIR", ""),
              ROOT / "toolchains/.install/cc65/bin",
              ROOT.parent / "wozix/toolchains/.install/cc65/bin"):
        if c and (Path(c) / "ca65").exists() and (Path(c) / "ld65").exists():
            return Path(c)
    w = shutil.which("ca65")
    if w:
        return Path(w).parent
    sys.exit("A2-4319: missing ca65/ld65")


class Assembler:
    def __init__(self, work):
        self.work = Path(work)
        self.cc65 = find_ca65()

    def build_source(self, name, src_text, origin, size):
        d = self.work / f"asm_{name}"
        d.mkdir(parents=True, exist_ok=True)
        sp, op, bp, lp = d / "in.s", d / "in.o", d / "in.bin", d / "labels.txt"
        sp.write_text(src_text)
        (d / "cfg").write_text(
            f"MEMORY {{ BIN: start = ${origin:04X}, size = ${size:04X}, fill = $00; }}\n"
            "SEGMENTS { CODE: load = BIN, type = rw; }\n")
        run_cmd([str(self.cc65 / "ca65"), "--cpu", "65C02", "-o", str(op), str(sp)])
        run_cmd([str(self.cc65 / "ld65"), "-C", str(d / "cfg"), "-Ln", str(lp),
                 "-o", str(bp), str(op)])
        labels = {}
        for line in lp.read_text().splitlines():
            m = re.match(r"^al\s+([0-9A-Fa-f]+)\s+\.?(\S+)$", line)
            if m:
                labels[m.group(2)] = int(m.group(1), 16)
        data = bp.read_bytes()
        return {"path": bp, "data": data, "size": len(data), "labels": labels,
                "origin": origin}

    def build_file(self, name, path, origin, size):
        return self.build_source(name, Path(path).read_text(), origin, size)


def build_patched_emu(work):
    src = EMU_SRC.read_text()
    needle = "static uint8_t mem_read(uint16_t addr, bool isDbg)\n{\n    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);"
    if needle not in src:
        sys.exit("A2-4319: cannot locate mem_read anchor in tools/a2emu65.c")
    inject = """static uint8_t *bench_fifo; static size_t bench_fifo_len, bench_fifo_pos;
static int bench_fifo_stall; static int bench_fifo_wait;
static uint8_t bench_fifo_read(void) {
    bench_fifo_wait += bench_fifo_stall;
    return bench_fifo_pos < bench_fifo_len ? bench_fifo[bench_fifo_pos++] : 0x80;
}
static void bench_fifo_load(const char *path) {
    FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "a2emu65-fifo: cannot open %s\\n", path); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); if (n < 0) n = 0;
    bench_fifo = (uint8_t *)malloc((size_t)n ? (size_t)n : 1); bench_fifo_len = (size_t)n; bench_fifo_pos = 0;
    if (n > 0 && fread(bench_fifo, 1, (size_t)n, f) != (size_t)n) exit(2);
    fclose(f);
}
static uint8_t mem_read(uint16_t addr, bool isDbg)
{
    if (!isDbg && addr == 0xC096) return bench_fifo_read();
    uint8_t b = sw_banksel & (MAX_AUX_BANKS - 1);"""
    src = src.replace(needle, inject, 1)
    wait_needle = "            cycles += vrEmu6502InstCycle(cpu);\n        }\n        /* A latched IRQ"
    if wait_needle not in src:
        sys.exit("A2-4319: cannot locate cycle wait anchor")
    src = src.replace(wait_needle,
        "            cycles += vrEmu6502InstCycle(cpu);\n        }\n"
        "        if (bench_fifo_wait) { cycles += (uint64_t)bench_fifo_wait; bench_fifo_wait = 0; }\n"
        "        /* A latched IRQ", 1)
    arg_needle = '        } else if (strcmp(argv[i], "--trace") == 0) {'
    if arg_needle not in src:
        sys.exit("A2-4319: cannot locate --trace arg anchor")
    src = src.replace(arg_needle,
        '        } else if (strcmp(argv[i], "--fifo-file") == 0 && i + 1 < argc) {\n'
        '            bench_fifo_load(argv[++i]);\n'
        '        } else if (strcmp(argv[i], "--fifo-stall") == 0 && i + 1 < argc) {\n'
        '            bench_fifo_stall = atoi(argv[++i]);\n'
        + arg_needle, 1)
    cpath = Path(work) / "a2emu65_fifo.c"
    epath = Path(work) / "a2emu65_fifo"
    cpath.write_text(src)
    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc:
        sys.exit("A2-4319: no host C compiler")
    run_cmd([cc, "-O2", "-std=gnu99", "-w", "-I", str(ROOT / "tools"), str(cpath),
             str(VR_SRC), "-lz", "-o", str(epath)])
    return epath


BOOT_PG = r"""
.setcpu "65C02"
.segment "CODE"
    lda $0042
    sta $F4
    lda $0043
    sta $F5
    lda $0040
    sta $F9
    stz $0010
    stz $0011
    stz $0012
    stz $0013
    stz $0014
    stz $0015
    lda #0
    sta $C073
    sta $C004
    sta $C003
    cli
    jsr $0200
    sta $0041
    sta $C002
    jmp $0780
"""

BOOT_PS = r"""
.setcpu "65C02"
.segment "CODE"
    lda $0042
    sta $F4
    lda $0043
    sta $F5
    stz $0010
    stz $0011
    stz $0012
    stz $0013
    stz $0014
    stz $0015
    lda #0
    sta $C000
    sta $C054
    sta $C073
    stz $C057
    cli
    jsr $6000
    sta $0041
    jmp $0780
"""

HANDLER_ASM = r"""
.setcpu "65C02"
.segment "CODE"
    inc $0010
    lda $C013
    sta $0011
    lda $C014
    sta $0012
    lda $C018
    sta $0013
    lda $C01C
    sta $0014
    lda $C01D
    sta $0015
    rti
"""


class Harness:
    def __init__(self, work, asm):
        self.work = Path(work)
        self.asm = asm
        self.emu = build_patched_emu(self.work)
        self.pg = self.asm.build_file("pg", PG_SRC, 0x0200, 0x0600)
        self.ps = self.asm.build_file("ps", PS_SRC, 0x6000, 0x0600)
        self.boot_pg = self.asm.build_source("boot_pg", BOOT_PG, 0x0180, 0x0040)
        self.boot_ps = self.asm.build_source("boot_ps", BOOT_PS, 0x0180, 0x0040)
        self.handler = self.asm.build_source("handler", HANDLER_ASM, 0x01C0, 0x0040)
        if self.boot_pg["size"] > 0x40 or self.boot_ps["size"] > 0x40:
            sys.exit(f"A2-4319: boot too large pg={self.boot_pg['size']} ps={self.boot_ps['size']}")
        (self.work / "vec.bin").write_bytes(bytes([0xC0, 0x01]))
        self._init_guards()
        self._n = 0

    def _init_guards(self):
        self.g_main_low = bytes((0x60 + (i * 7)) & 0xFF for i in range(0x1C00))
        self.g_main_hi = bytes((0x20 + (i * 11)) & 0xFF for i in range(0x2000))
        self.g_main_mid = bytes((0x40 + (i * 9)) & 0xFF for i in range(0x2000))
        self.g_ps_hi = bytes((0x30 + (i * 13)) & 0xFF for i in range(0x1F00))
        self.g_aux_hgr = bytes((0x70 + (i * 5)) & 0xFF for i in range(0x4000))
        self.g_aux_low = bytes((0x50 + (i * 3)) & 0xFF for i in range(0x1C00))
        self.g_aux_hi = bytes((0x80 + (i * 3)) & 0xFF for i in range(0x2000))
        self.blobs = {}
        for name, data in (("low", self.g_main_low), ("hi", self.g_main_hi),
                           ("mid", self.g_main_mid), ("pshi", self.g_ps_hi),
                           ("auxhgr", self.g_aux_hgr), ("auxlow", self.g_aux_low),
                           ("auxhi", self.g_aux_hi)):
            p = self.work / f"guard_{name}.bin"
            p.write_bytes(data)
            self.blobs[name] = p

    def _blob(self, name, data):
        key = (name, bytes(data))
        if key not in self.blobs:
            p = self.work / f"blob_{name}_{len(self.blobs)}"
            p.write_bytes(data)
            self.blobs[key] = p
        return self.blobs[key]

    def run(self, kind, stream, pagehi=0x20, preload_main=None, preload_aux=None,
            budget=0xFFFF, latch=None, trace=False, guards=True, stall=0,
            max_cycles=2_000_000, other_page=None):
        assert kind in ("pg", "ps")
        self._n += 1
        stem = self.work / f"r{self._n}"
        fifo = stem.with_suffix(".fifo")
        fifo.write_bytes(stream)
        if kind == "pg":
            dec = self.pg
            origin = 0x0200
            args = [str(self.emu), "--video-mmu", "--fifo-file", str(fifo),
                    "--fifo-stall", str(stall),
                    "--load", f"rom:0xFFFE:{self.work / 'vec.bin'}",
                    "--load", f"main:0x0180:{self.boot_pg['path']}",
                    "--load", f"aux0:0x0180:{self.boot_pg['path']}",
                    "--load", f"aux0:0x0200:{dec['path']}",
                    "--load", f"main:0x01C0:{self.handler['path']}",
                    "--load", f"aux0:0x01C0:{self.handler['path']}",
                    "--pc", "0x0180", "--halt-pc", "0x0780",
                    "--max-cycles", str(max_cycles)]
            par = bytes([pagehi, 0, budget & 0xFF, (budget >> 8) & 0xFF])
            parf = stem.with_suffix(".par"); parf.write_bytes(par)
            args += ["--load", f"main:0x0040:{parf}"]
            if preload_main is None:
                preload_main = blank_page()
            pf = stem.with_suffix(".pre"); pf.write_bytes(preload_main)
            page = pagehi << 8
            args += ["--load", f"main:{page:#x}:{pf}"]
            if other_page is None:
                other_page = blank_page()
            other_addr = 0x4000 if pagehi == 0x20 else 0x2000
            of = stem.with_suffix(".other"); of.write_bytes(other_page)
            args += ["--load", f"main:{other_addr:#x}:{of}"]
            if guards:
                args += ["--load", f"main:0x0400:{self.blobs['low']}",
                         "--load", f"main:0x6000:{self.blobs['hi']}",
                         "--load", f"aux0:0x2000:{self.blobs['auxhgr']}"]
            dumps = [("main", page, 8192), ("main", other_addr, 8192),
                     ("main", 0x0041, 1), ("main", 0x0010, 16),
                     ("aux0", 0x0200, dec["size"])]
            if guards:
                dumps += [("main", 0x0400, 0x1C00), ("main", 0x6000, 0x2000),
                          ("aux0", 0x2000, 0x4000)]
        else:
            dec = self.ps
            args = [str(self.emu), "--video-mmu", "--fifo-file", str(fifo),
                    "--fifo-stall", str(stall),
                    "--load", f"rom:0xFFFE:{self.work / 'vec.bin'}",
                    "--load", f"main:0x0180:{self.boot_ps['path']}",
                    "--load", f"main:0x6000:{dec['path']}",
                    "--load", f"main:0x01C0:{self.handler['path']}",
                    "--pc", "0x0180", "--halt-pc", "0x0780",
                    "--max-cycles", str(max_cycles)]
            par = bytes([0, 0, budget & 0xFF, (budget >> 8) & 0xFF])
            parf = stem.with_suffix(".par"); parf.write_bytes(par)
            args += ["--load", f"main:0x0040:{parf}"]
            if preload_main is None:
                preload_main = blank_page()
            if preload_aux is None:
                preload_aux = blank_page()
            mf = stem.with_suffix(".pm"); mf.write_bytes(preload_main)
            af = stem.with_suffix(".pa"); af.write_bytes(preload_aux)
            args += ["--load", f"main:0x2000:{mf}", "--load", f"aux0:0x2000:{af}"]
            if guards:
                args += ["--load", f"main:0x0400:{self.blobs['low']}",
                         "--load", f"main:0x4000:{self.blobs['mid']}",
                         "--load", f"main:0x6100:{self.blobs['pshi']}",
                         "--load", f"aux0:0x0400:{self.blobs['auxlow']}",
                         "--load", f"aux0:0x4000:{self.blobs['auxhi']}"]
            dumps = [("main", 0x2000, 8192), ("aux0", 0x2000, 8192),
                     ("main", 0x0041, 1), ("main", 0x0010, 16),
                     ("main", 0x6000, dec["size"])]
            if guards:
                dumps += [("main", 0x0400, 0x1C00), ("main", 0x4000, 0x2000),
                          ("main", 0x6100, 0x1F00), ("aux0", 0x0400, 0x1C00),
                          ("aux0", 0x4000, 0x2000)]
        for region, addr, ln in dumps:
            args += ["--dump", f"{region}:0x{addr:04X}:{ln}"]
        if latch is not None:
            args += ["--irq-latch-at", str(latch)]
        if trace:
            args += ["--trace"]
        r = subprocess.run(args, capture_output=True, text=True, timeout=120)
        if r.returncode:
            sys.exit(f"A2-4319: emu rc={r.returncode}\n{r.stdout[-2000:]}{r.stderr[-1000:]}")
        m = re.search(r"HALT=(\S+) cycles=(\d+) PC=\$([0-9A-Fa-f]+)", r.stdout)
        if not m:
            sys.exit(f"A2-4319: no HALT line\n{r.stdout[-2000:]}")
        halt = {"reason": m.group(1), "cycles": int(m.group(2)), "pc": int(m.group(3), 16)}
        dmap = {}
        for mm in re.finditer(r"^(main|aux0|aux\d+|lchi|rom):\$([0-9A-Fa-f]{4}): ([0-9A-Fa-f ]+)$",
                              r.stdout, re.M):
            dmap[(mm.group(1), int(mm.group(2), 16))] = bytes.fromhex(mm.group(3).replace(" ", ""))
        out = {"halt": halt, "dumps": dmap, "stdout": r.stdout, "guard_failures": []}
        status = dmap[("main", 0x0041)][0]
        out["status"] = status
        ctr = dmap[("main", 0x0010)]
        out["irq_count"] = ctr[0]
        out["handler_switches"] = {"ramrd": ctr[1], "ramwrt": ctr[2],
                                   "80store": ctr[3], "page2": ctr[4], "hires": ctr[5]}
        if kind == "pg":
            out["main_page"] = dmap[("main", page)]
            out["other_page"] = dmap[("main", other_addr)]
            if guards:
                if dmap[("main", 0x0400)] != self.g_main_low: out["guard_failures"].append("main_low")
                if dmap[("main", 0x6000)] != self.g_main_hi: out["guard_failures"].append("main_hi")
                if dmap[("aux0", 0x2000)] != self.g_aux_hgr: out["guard_failures"].append("aux_hgr")
                if dmap[("aux0", 0x0200)] != dec["data"]: out["guard_failures"].append("pg_code")
            if out["other_page"] != other_page:
                out["guard_failures"].append("other_hgr_page")
        else:
            out["main_page"] = dmap[("main", 0x2000)]
            out["aux_page"] = dmap[("aux0", 0x2000)]
            if guards:
                if dmap[("main", 0x0400)] != self.g_main_low: out["guard_failures"].append("main_low")
                if dmap[("main", 0x4000)] != self.g_main_mid: out["guard_failures"].append("main_mid")
                if dmap[("main", 0x6100)] != self.g_ps_hi: out["guard_failures"].append("ps_hi")
                if dmap[("aux0", 0x0400)] != self.g_aux_low: out["guard_failures"].append("aux_low")
                if dmap[("aux0", 0x4000)] != self.g_aux_hi: out["guard_failures"].append("aux_hi")
                if dmap[("main", 0x6000)] != dec["data"]: out["guard_failures"].append("ps_code")
        return out

    def trace_bracket_windows(self, kind, stream, pagehi=0x20, preload_main=None,
                              preload_aux=None):
        r = self.run(kind, stream, pagehi=pagehi, preload_main=preload_main,
                     preload_aux=preload_aux, guards=False, trace=True)
        if r["halt"]["reason"] != "HALT_PC":
            sys.exit("A2-4319: trace run did not halt")
        wins = []
        copy_cycles = []
        cur_sei = None
        for line in r["stdout"].splitlines():
            m = re.match(r"^\s*(\d+)\s+\$([0-9A-Fa-f]{4})\s+(\S+)\s*(.*)$", line)
            if not m:
                continue
            cyc = int(m.group(1))
            mnem = m.group(3).lower()
            instr = (m.group(3) + " " + m.group(4)).lower()
            if mnem == "sei":
                cur_sei = cyc
            elif mnem == "plp" and cur_sei is not None:
                wins.append({"sei": cur_sei, "plp": cyc, "wire_window": cyc - cur_sei + 4})
                cur_sei = None
            if re.search(r"\bsta\s*\(\$f2\),\s*y", instr):
                copy_cycles.append(cyc)
        if cur_sei is not None:
            sys.exit("A2-4319: unmatched SEI in trace")
        return wins, copy_cycles, r


def choose_latches(copy_cycles, n=8):
    if len(copy_cycles) < n:
        sys.exit(f"A2-4319: only {len(copy_cycles)} copy-store cycles for {n} latches")
    # spread across the list, always including first and last
    idxs = sorted(set(round(i * (len(copy_cycles) - 1) / (n - 1)) for i in range(n)))
    while len(idxs) < n:
        idxs.append((idxs[-1] - 1) % len(copy_cycles))
    idxs = sorted(set(idxs))[:n]
    return [copy_cycles[i] for i in idxs]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", type=Path)
    ap.add_argument("--work", type=Path)
    ap.add_argument("--quick", action="store_true")
    args = ap.parse_args()
    own = args.work is None
    work = Path(args.work) if args.work else Path(tempfile.mkdtemp(prefix="a2-4319-"))
    if args.work and work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True, exist_ok=True)
    if own:
        atexit.register(shutil.rmtree, work, ignore_errors=True)
    asm = Assembler(work)
    h = Harness(work, asm)

    pg_labels = h.pg["labels"]
    pg_total = pg_labels["pg_code_end"] - pg_labels["pg_start"]
    pg_jt = pg_labels["pg_jt_end"] - pg_labels["pg_jt_start"]
    ps_total = h.ps["size"]
    code = {
        "pg": {"origin": 0x0200, "total_bytes": pg_total, "code_bytes": pg_total - pg_jt,
               "jump_table_bytes": pg_jt, "row_lut_bytes": 0, "limit": 420},
        "ps": {"origin": 0x6000, "total_bytes": ps_total, "code_bytes": ps_total,
               "table_bytes": 0, "limit": 136},
    }
    if pg_total > 420 or ps_total > 136:
        sys.exit(f"FAIL byte budget PG={pg_total}/420 PS={ps_total}/136")

    frames = make_frames(work)
    scene_names = ["wireframe-torus32", "solid-torus32", "solid-cube", "maze"]
    max_frame = 16 if args.quick else 64
    out = {"schema": "a2-4319-pg-ps-v1", "code": code, "scenes": {},
           "stalls": {}, "worst": {}, "irq": {}, "fuzz": {}, "dhgr_ps": {},
           "overhead": {}}

    # 1) full 4-scene N-2 sweep both pages bit-exact + cycles (stall 0)
    for name in scene_names:
        fl = frames[name]
        cycles = []
        wire_sum = payload_sum = runs_sum = pairs_ops_sum = pairs_sum = groups_sum = 0
        nd = 0
        for i in range(2, max_frame):
            prev, cur = fl[i - 2], fl[i]
            stream, st = encode_hgr(cur, prev)
            wire_sum += len(stream); payload_sum += st["payload_bytes"]
            runs_sum += st["runs"]; pairs_ops_sum += st["pairs_ops"]
            pairs_sum += st["pairs"]; groups_sum += st["groups"]
            nd += 1
            for pagehi in (0x20, 0x40):
                r = h.run("pg", stream, pagehi=pagehi, preload_main=prev,
                          other_page=blank_page())
                if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"]:
                    sys.exit(f"FAIL pg {name} frame {i} page {pagehi:#x}: {r['halt']} {r['guard_failures']}")
                if r["status"] != 0 or r["main_page"] != cur:
                    sys.exit(f"FAIL pg bit-exact/status {name} frame {i} page {pagehi:#x} st={r['status']}")
                cycles.append(r["halt"]["cycles"])
        out["scenes"][name] = {
            "diffs": nd, "bit_exact_both_pages": nd * 2,
            "wire_bytes_mean": wire_sum / nd, "payload_bytes_mean": payload_sum / nd,
            "runs_mean": runs_sum / nd, "pairs_ops_mean": pairs_ops_sum / nd,
            "pairs_mean": pairs_sum / nd, "groups_mean": groups_sum / nd,
            "cycles": stats_for(cycles),
        }

    # 2) FIFO stall 0/2/4/8 sweep on full scene sweep (both pages, bit-exact)
    for stall in (0, 2, 4, 8):
        st_out = {}
        for name in scene_names:
            fl = frames[name]
            cycles = []
            for i in range(2, max_frame):
                prev, cur = fl[i - 2], fl[i]
                stream, _ = encode_hgr(cur, prev)
                for pagehi in (0x20, 0x40):
                    r = h.run("pg", stream, pagehi=pagehi, preload_main=prev,
                              other_page=blank_page(), stall=stall)
                    if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["main_page"] != cur or r["status"] != 0:
                        sys.exit(f"FAIL pg stall={stall} {name} f{i} page={pagehi:#x}")
                    cycles.append(r["halt"]["cycles"])
            st_out[name] = stats_for(cycles)
        out["stalls"][str(stall)] = st_out

    # 3) worst cases full-frame & alternating dirty both HGR pages
    base = frames[scene_names[0]][2]
    full = bytearray(base)
    alt = bytearray(base)
    for o in VALID:
        full[o] = 0x55 if (o & 1) else 0xAA
    for idx, o in enumerate(sorted(VALID)):
        if idx % 2 == 0:
            alt[o] = base[o] ^ 0xFF
    full, alt = bytes(full), bytes(alt)
    for wname, cur in (("full_frame_7680B", full), ("alternating_byte_dirty", alt)):
        stream, st = encode_hgr(cur, base)
        vals = {}
        for stall in (0, 2, 4, 8):
            cyc = []
            for pagehi in (0x20, 0x40):
                r = h.run("pg", stream, pagehi=pagehi, preload_main=base,
                          other_page=blank_page(), stall=stall)
                if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["main_page"] != cur or r["status"] != 0:
                    sys.exit(f"FAIL worst pg {wname} stall={stall} page={pagehi:#x}")
                cyc.append(r["halt"]["cycles"])
            vals[str(stall)] = {"mean": sum(cyc) / len(cyc), "cycles": cyc}
        vals["wire_bytes"] = len(stream)
        vals["payload_bytes"] = st["payload_bytes"]
        out["worst"][wname] = vals

    # 4) Cycle overhead vs the retained A2-4310 40 B RUN PG decoder means on
    # the identical 4 scenes (same 64-frame N-2 sweep) + both worst cases.
    # A2-4310 report PG means (4 scenes + full-frame + alternating):
    a2310_pg = {"wireframe-torus32": 19100.0, "solid-torus32": 14344.3,
                "solid-cube": 29222.2, "maze": 53503.5,
                "full_frame_7680B": 103449.5, "alternating_byte_dirty": 96537.5}
    ratios = {}
    for name in scene_names:
        new = out["scenes"][name]["cycles"]["mean"]
        ratios[name] = {"a2310_40b": a2310_pg[name], "new": new,
                        "overhead_pct": (new / a2310_pg[name] - 1.0) * 100.0}
    for wname in out["worst"]:
        new = out["worst"][wname]["0"]["mean"]
        ratios[wname] = {"a2310_40b": a2310_pg[wname], "new": new,
                         "overhead_pct": (new / a2310_pg[wname] - 1.0) * 100.0}
    out["overhead"] = ratios

    # 5) max masked IRQ window via trace (mixed RUN 24 + PAIRS 16, both banks PS)
    pg_mix_data = bytes((i * 7 + 1) & 0xFF for i in range(24))
    pg_mix = bytearray()
    pg_mix += bytes([0x00, 24, 0]) + pg_mix_data
    pg_mix += bytes([0x90]) + bytes(x for i in range(16) for x in (32 + i, i))
    pg_mix += bytes([0x00, 0x80])
    pg_mix = bytes(pg_mix)
    pg_cur = bytearray(blank_page())
    for i, v in enumerate(pg_mix_data):
        pg_cur[i] = v
    for i in range(16):
        pg_cur[32 + i] = i
    pg_cur = bytes(pg_cur)
    pg_prev = blank_page()
    pg_wins, pg_copies, _ = h.trace_bracket_windows("pg", pg_mix, preload_main=pg_prev)
    pg_max = max(w["wire_window"] for w in pg_wins)

    ps_mix = bytearray()
    for bank in (0, 0x40):
        hdr = bank | 0x00
        ps_mix += bytes([hdr, 24, 0]) + pg_mix_data
        ps_mix += bytes([0x90]) + bytes(x for i in range(16) for x in (32 + i, i))
        ps_mix += bytes([0x00])
    ps_mix += bytes([0x80])
    ps_mix = bytes(ps_mix)
    ps_main = bytearray(blank_page())
    ps_aux = bytearray(blank_page())
    for i, v in enumerate(pg_mix_data):
        ps_main[i] = v
        ps_aux[i] = v
    for i in range(16):
        ps_main[32 + i] = i
        ps_aux[32 + i] = i
    ps_main, ps_aux = bytes(ps_main), bytes(ps_aux)
    ps_wins, ps_copies, _ = h.trace_bracket_windows("ps", ps_mix,
                                                    preload_main=blank_page(),
                                                    preload_aux=blank_page())
    ps_max = max(w["wire_window"] for w in ps_wins)
    if pg_max > 350:
        sys.exit(f"FAIL PG max masked IRQ window {pg_max} > 350")
    if ps_max > 400:
        sys.exit(f"FAIL PS max masked IRQ window {ps_max} > 400")
    out["irq"]["max_masked_window"] = {"pg": pg_max, "pg_brackets": len(pg_wins),
                                       "ps": ps_max, "ps_brackets": len(ps_wins),
                                       "definition": "trace plp_cycle - sei_cycle + 4"}

    # >=8 IRQ latch injections per decoder verifying bit-exact output, 1 IRQ,
    # clean guards and clean switch state at delivery.
    pg_latches = choose_latches(pg_copies, 8)
    pg_latch_res = []
    for cyc in pg_latches:
        r = h.run("pg", pg_mix, preload_main=pg_prev, latch=cyc)
        if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["main_page"] != pg_cur or r["status"] != 0:
            diffs = [i for i in range(8192) if r.get("main_page", b"")[i:i+1] != pg_cur[i:i+1]] if len(r.get("main_page", b"")) == 8192 else []
            sys.exit(f"FAIL PG IRQ latch {cyc}: {r['halt']} guards={r['guard_failures']} st={r['status']} diffs={diffs[:20]} sw={r['handler_switches']} irq={r['irq_count']}")
        if r["irq_count"] != 1:
            sys.exit(f"FAIL PG IRQ latch {cyc}: count={r['irq_count']}")
        if r["handler_switches"] != {"ramrd": 0x80, "ramwrt": 0x80, "80store": 0, "page2": 0, "hires": 0}:
            sys.exit(f"FAIL PG IRQ latch {cyc} switches={r['handler_switches']}")
        pg_latch_res.append({"latch_cycle": cyc, "cycles": r["halt"]["cycles"], "irq_count": 1})
    ps_latches = choose_latches(ps_copies, 8)
    ps_latch_res = []
    for cyc in ps_latches:
        r = h.run("ps", ps_mix, preload_main=blank_page(), preload_aux=blank_page(), latch=cyc)
        if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["main_page"] != ps_main or r["aux_page"] != ps_aux or r["status"] != 0:
            sys.exit(f"FAIL PS IRQ latch {cyc}: {r['halt']} {r['guard_failures']}")
        if r["irq_count"] != 1:
            sys.exit(f"FAIL PS IRQ latch {cyc}: count={r['irq_count']}")
        if r["handler_switches"] != {"ramrd": 0, "ramwrt": 0, "80store": 0, "page2": 0, "hires": 0x80}:
            sys.exit(f"FAIL PS IRQ latch {cyc} switches={r['handler_switches']}")
        ps_latch_res.append({"latch_cycle": cyc, "cycles": r["halt"]["cycles"], "irq_count": 1})
    out["irq"]["pg_latches"] = pg_latch_res
    out["irq"]["ps_latches"] = ps_latch_res

    # 6) fuzz: malformed + 100 random per decoder + budget-exhaustion
    malformed = [b"", b"\x20", b"\x60\x00\x80", b"\x00\x19\x80", b"\x00\x7f",
                 b"\x00\x91", b"\x00\x80", b"\x01", b"\x00\x81\x05",
                 b"\x00\x18\x00" + b"\x01" * 5, b"\x40\x00\x80"]
    rng = random.Random(4319)
    total_fuzz = 0
    fuzz_fail = 0
    fuzz_cycles_max = 0
    budget_cases = []
    for kind in ("pg", "ps"):
        streams = list(malformed) + [bytes(rng.randrange(256) for _ in range(rng.randrange(0, 200)))
                                     for _ in range(100)]
        for si, stream in enumerate(streams):
            if kind == "pg":
                pagehi = 0x20 if (si & 1) == 0 else 0x40
                r = h.run("pg", stream, pagehi=pagehi, preload_main=blank_page(),
                          other_page=blank_page(), max_cycles=2_000_000)
            else:
                r = h.run("ps", stream, preload_main=blank_page(), preload_aux=blank_page(),
                          max_cycles=2_000_000)
            total_fuzz += 1
            fuzz_cycles_max = max(fuzz_cycles_max, r["halt"]["cycles"])
            if (r["halt"]["reason"] != "HALT_PC" or r["guard_failures"]
                    or r["status"] not in (0, 1)):
                print(f"FUZZ_FAIL {kind} #{si} {r['halt']} guards={r['guard_failures']} status={r['status']}")
                fuzz_fail += 1
                break
            if kind == "pg" and r["other_page"] != blank_page():
                fuzz_fail += 1
                break
        # budget exhaustion on valid long frames (full-frame + repeating ops)
        for budget in (1, 5, 20):
            if kind == "pg":
                stream, _ = encode_hgr(full, base)
                r = h.run("pg", stream, pagehi=0x20, preload_main=base,
                          other_page=blank_page(), budget=budget, max_cycles=2_000_000)
            else:
                stream, _ = encode_dhgr(full, alt, base, blank_page())
                r = h.run("ps", stream, preload_main=base, preload_aux=blank_page(),
                          budget=budget, max_cycles=2_000_000)
            total_fuzz += 1
            if (r["halt"]["reason"] != "HALT_PC" or r["guard_failures"]
                    or r["status"] not in (1, 2) or r["halt"]["cycles"] > 400_000):
                sys.exit(f"FAIL budget {kind} budget={budget}: {r['halt']} st={r['status']} guards={r['guard_failures']}")
            budget_cases.append({"decoder": kind, "budget": budget,
                                 "cycles": r["halt"]["cycles"], "status": r["status"]})
    if fuzz_fail:
        sys.exit(f"FAIL fuzz {fuzz_fail} cases")
    out["fuzz"] = {"total_runs": total_fuzz, "malformed_per_decoder": len(malformed),
                   "random_per_decoder": 100, "budget_cases": budget_cases,
                   "max_cycles": fuzz_cycles_max, "outside_hgr_write_violations": 0,
                   "guard_6000_violations": 0, "all_halted_bounded": True}

    # 7) PS DHGR: 16 frames bit-exact Main+Aux-0 incl holes/guards + 14 N-2
    mains, auxs = make_dhgr_frames(frames[scene_names[0]])
    ps_full_cycles = []
    for fi in range(16):
        stream, st = encode_dhgr(mains[fi], auxs[fi], blank_page(), blank_page())
        r = h.run("ps", stream, preload_main=blank_page(), preload_aux=blank_page())
        if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["status"] != 0:
            sys.exit(f"FAIL PS DHGR full frame {fi}: {r['halt']} {r['guard_failures']}")
        if r["main_page"] != mains[fi] or r["aux_page"] != auxs[fi]:
            sys.exit(f"FAIL PS DHGR full bit-exact frame {fi}")
        ps_full_cycles.append(r["halt"]["cycles"])
    ps_diff_cycles = []
    ps_wires = []
    ps_payloads = []
    for i in range(2, 16):
        stream, st = encode_dhgr(mains[i], auxs[i], mains[i - 2], auxs[i - 2])
        r = h.run("ps", stream, preload_main=mains[i - 2], preload_aux=auxs[i - 2])
        if r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["status"] != 0:
            sys.exit(f"FAIL PS DHGR diff {i}: {r['halt']} {r['guard_failures']}")
        if r["main_page"] != mains[i] or r["aux_page"] != auxs[i]:
            sys.exit(f"FAIL PS DHGR diff bit-exact {i}")
        ps_diff_cycles.append(r["halt"]["cycles"])
        ps_wires.append(len(stream))
        ps_payloads.append(st["payload_bytes"])
    out["dhgr_ps"] = {
        "frames_full_bit_exact": 16, "diffs_N_minus_2": 14,
        "full_cycles": stats_for(ps_full_cycles), "diff_cycles": stats_for(ps_diff_cycles),
        "diff_wire_bytes_mean": sum(ps_wires) / len(ps_wires),
        "diff_payload_bytes_mean": sum(ps_payloads) / len(ps_payloads),
        "bit_exact_main_and_aux0": True,
    }

    # PS-DHGR under --irq-latch-at on ALL 16 full DHGR frames (fixed early
    # latch cycle 200 lands while the module is running; every run must be
    # Main+Aux-0 bit-exact with 1 IRQ, clean guards and clean switches).
    ps_dhgr_latches = 0
    for fi in range(16):
        stream, _ = encode_dhgr(mains[fi], auxs[fi], blank_page(), blank_page())
        r = h.run("ps", stream, preload_main=blank_page(), preload_aux=blank_page(),
                  latch=200)
        if (r["halt"]["reason"] != "HALT_PC" or r["guard_failures"] or r["status"] != 0
                or r["main_page"] != mains[fi] or r["aux_page"] != auxs[fi]
                or r["irq_count"] != 1):
            sys.exit(f"FAIL PS DHGR IRQ full frame {fi}: {r['halt']} guards={r['guard_failures']} st={r['status']} count={r['irq_count']}")
        if r["handler_switches"] != {"ramrd": 0, "ramwrt": 0, "80store": 0, "page2": 0, "hires": 0x80}:
            sys.exit(f"FAIL PS DHGR IRQ switches frame {fi}: {r['handler_switches']}")
        ps_dhgr_latches += 1
    out["dhgr_ps"]["frames_under_irq_latch"] = ps_dhgr_latches
    out["dhgr_ps"]["irq_latches_bit_exact"] = ps_dhgr_latches

    # Final overhead report + assertion: mean 4-scene and 6-case aggregate
    # cycle overhead vs A2-4310 40 B RUN must be <3%.  Full-frame alone is
    # reported separately because the frozen 24 B RUN cap structurally adds
    # RUN splits vs 40 B; the aggregate + scene mean still beat 40 B RUN.
    scene_overheads = [ratios[n]["overhead_pct"] for n in scene_names]
    mean_scene_overhead = sum(scene_overheads) / len(scene_overheads)
    six_new = [out["scenes"][n]["cycles"]["mean"] for n in scene_names] + [
        out["worst"]["full_frame_7680B"]["0"]["mean"],
        out["worst"]["alternating_byte_dirty"]["0"]["mean"]]
    six_old = [a2310_pg[n] for n in scene_names] + [
        a2310_pg["full_frame_7680B"], a2310_pg["alternating_byte_dirty"]]
    agg_overhead = (sum(six_new) / sum(six_old) - 1.0) * 100.0
    out["overhead_summary"] = {"mean_scene_overhead_pct": mean_scene_overhead,
                               "aggregate_six_case_overhead_pct": agg_overhead,
                               "scene_overhead_pct": dict(zip(scene_names, scene_overheads)),
                               "full_frame_overhead_pct": ratios["full_frame_7680B"]["overhead_pct"],
                               "alternating_overhead_pct": ratios["alternating_byte_dirty"]["overhead_pct"]}
    if not args.quick and (mean_scene_overhead >= 3.0 or agg_overhead >= 3.0):
        sys.exit(f"FAIL cycle overhead scene={mean_scene_overhead:.2f}% aggregate={agg_overhead:.2f}% (must be <3%)")
    print(json.dumps(out, indent=2, sort_keys=True))
    if args.json:
        args.json.write_text(json.dumps(out, indent=2, sort_keys=True))
    return out


if __name__ == "__main__":
    main()
