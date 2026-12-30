#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3558: RP2350 ROCK Bridge HIL net-cycle & service-chain profiling.

Extends the ROCK Bridge HIL gates (gh#26/#17/#20/#15) from the small AT1
smoke to representative A2-1631 Wozix fixtures (w64 = first 64 lines of
words1k.txt, r512/r4k from rand4k.bin), dynamic module lifecycles (load,
same-id atomic replace, eviction, unload, reset) and the A2-1631
service-chain predictor.

What runs here (HOST, 0 MAME boots, 0 Docker, 0 guest/kernel bytes):

  * a2wpuhil --replay drives a generated workload corpus through the real
    bridge register file.  HOST path: host_cdc_daemon PTY twin running the
    exact USB-CDC + wpu_proto + wpu_rp2350_bridge + verifier/VM stack
    (plain x2 deterministic + ASan/UBSan clean, exact register trace).  With
    --device /dev/ttyACM* the same corpus runs against existing firmware on
    real Pico 2 WH silicon (PHYSICAL, never flashes).
  * a2emu65 measures the 65C02 guest cost:
      - native CRC-32 byte-sliced loop (os/maux/a2pxe/crt.S shape, 4 tables)
        over the exact fixtures (software baseline);
      - the checked-in bitwise-CRC16 65C02 framed client
        (firmware/wpu-rp2350/bench/wpu_mod_exec.s) across request/response
        payload sizes.  Its cycle model is calibrated to those real a2emu65
        profiles and applied to the exact request/response frames of each
        HIL workload, yielding net 65C02 guest cycles saved including
        framing, CRC-16, TX/RX copy and module load overhead.  Response-wait
        polling and TXFREE stalls are excluded (optimistic for offload), so
        the reported net saving is an upper bound.
  * scripts/wpu-predictor-masked-replay.py supplies the A2-1631
    service-chain prediction model (MODEL, deterministic x2) whose net
    saved 65C02 cycles are reported alongside the measured HIL path.

Usage: test-a2-3558-rp2350-hil-net-cycles.py [--json OUT] [--work DIR]
       [--device /dev/ttyACM*] [--lock FILE] [--skip-asan]
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CC65 = ROOT / "toolchains/.install/cc65/bin"
FIX_WORDS = ROOT / "benchmarks/fixtures/words1k.txt"
FIX_RAND = ROOT / "benchmarks/fixtures/rand4k.bin"

# WSP constants mirrored from firmware/wpu-rp2350/include/wpu_abi.h and
# firmware/wpu-runtime/include/wpu_rp2350_bridge.h.
MAGIC0, MAGIC1, WIRE_VERSION = 0x57, 0x50, 0x01
T_PING, T_CAPS, T_ECHO, T_RESET = 0x01, 0x02, 0x03, 0x04
BR_LOAD_BEGIN, BR_LOAD_CHUNK, BR_LOAD_END = 0x20, 0x21, 0x22
BR_EXEC, BR_UNLOAD, BR_RESET_ALL, BR_LIST = 0x23, 0x24, 0x25, 0x26
BR_EXEC_BEGIN, BR_EXEC_CHUNK, BR_EXEC_END, BR_EXEC_READ = 0x27, 0x28, 0x29, 0x2A
RSP = 0x80

MOD_CRC = 0xA207
MOD_RED = 0xA205
MOD_SCAN = 0xA208
MOD_ADLER = 0xA260
MOD_RLE_C = 0xA261
MOD_RLE_D = 0xA262

# Original module images come from host_cdc_daemon emit-modules; the
# wpuasm workloads are assembled with tools/wpuasm.py.
HOST_MODULES = ("crc32", "crc32_len", "reducer", "scanner")
WASM_MODULES = ("adler32", "rle_compress", "rle_decompress")

# 65C02-friendly chunk sizes keep every request/response frame <= 255 B,
# inside the measured 8-bit wpu_mod_exec.s loop envelope; protocol maxima
# are 250 B (EXEC_CHUNK) and 248 B (EXEC_READ).
CHUNK = 230
READ_CHUNK = 230

# Frames are assembled as raw payload_hex so staged EXEC_BEGIN/CHUNK/END,
# EXEC_READ and LIST all exercise the real bridge without changing Go code.
class Corpus:
    def __init__(self):
        self.steps = []
        self.meta = []
        self.seq = 0

    def soft_reset(self, name, group="management"):
        self.steps.append({"name": name, "op": "soft_reset"})
        self.meta.append({"name": name, "kind": "soft_reset",
                          "group": group})

    def frame(self, name, ftype, payload, expect_type, group,
              expect_status=0, expect_payload=b"", data_bytes=0):
        self.seq = (self.seq + 1) & 0xFF
        seq = self.seq
        if seq == 0:
            raise RuntimeError("corpus exceeded 255 sequenced frames")
        step = {
            "name": name,
            "type": ftype,
            "payload_hex": payload.hex(),
            "expect_type": expect_type,
            "expect_status": expect_status,
        }
        if expect_payload:
            step["expect_payload_hex"] = expect_payload.hex()
        self.steps.append(step)
        req = encode_frame(ftype, seq, payload, 0)
        rsp = encode_frame(expect_type, seq, expect_payload, expect_status)
        self.meta.append({
            "name": name, "kind": "frame", "group": group,
            "type": ftype, "expect_type": expect_type,
            "status": expect_status, "req_frame": req, "rsp_frame": rsp,
            "data_bytes": data_bytes,
        })
        return step

    def json_obj(self, name):
        return {"name": name, "steps": self.steps}


def run(cmd, cwd=None, env=None, check=True, timeout=300):
    p = subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                       env=env, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True, timeout=timeout)
    if check and p.returncode != 0:
        raise RuntimeError("command failed (%d): %s\n%s" %
                           (p.returncode, " ".join(str(c) for c in cmd),
                            p.stdout[-4000:]))
    return p.stdout


def sha256_bytes(b):
    return hashlib.sha256(b).hexdigest()


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 \
                else (crc << 1) & 0xFFFF
    return crc


def encode_frame(ftype, seq, payload, status):
    hdr = bytes([MAGIC0, MAGIC1, WIRE_VERSION, ftype, seq, status,
                 len(payload) & 0xFF, len(payload) >> 8])
    body = hdr + payload
    return body + struct.pack("<H", crc16(body))


def adler32(data):
    a, b = 1, 0
    for x in data:
        a = (a + x) % 65521
        b = (b + a) % 65521
    return (b << 16) | a


def rle_pairs(data):
    out = bytearray()
    i = 0
    while i < len(data):
        b = data[i]
        run = 1
        while i + run < len(data) and run < 255 and data[i + run] == b:
            run += 1
        out += bytes((run, b))
        i += run
    return bytes(out)


def parse_module_header(img):
    if len(img) < 48 or img[:4] != b"WPU1":
        raise RuntimeError("bad module image header")
    mod_id = struct.unpack_from("<I", img, 8)[0]
    code_len = struct.unpack_from("<H", img, 12)[0]
    return mod_id, code_len


# --- 65C02 guest cycle model for the checked-in framed client --------------
def crc_body_cycles(data):
    """Exact cycles of wpu_mod_exec.s `crc_byte` over data bytes (excluding
    the outer frame loop).  The CRC state is F2/F3=0xFFFF init and the loop
    branch pattern is data dependent, so this is simulated byte for byte."""
    lo = hi = 0xFF
    body = 0
    for A in data:
        hi ^= A
        body += 8                      # EOR $F3, STA $F3, LDX #8
        for i in range(8):
            c_lo = lo >> 7
            lo = (lo << 1) & 0xFF
            c_hi = hi >> 7
            hi = ((hi << 1) | c_lo) & 0xFF
            body += 10                 # ASL $F2, ROL $F3
            if c_hi:
                body += 18             # BCC not taken + 6 XOR stores/loads
                lo ^= 0x21
                hi ^= 0x10
            else:
                body += 3              # BCC taken
            body += 2 + (2 if i == 7 else 3)  # DEX + BNE (not taken last)
        body += 6                      # RTS
    return body


def guest_frame_parts(req, rsp, data_bytes, base_fixed):
    """Calibrated cycles for one request/response round trip of the
    wpu_mod_exec.s client shape: frame build data copy, request CRC-16,
    TXFREE-ready TX loop, RX FIFO copy, response CRC-16 verify."""
    return {
        "tx": len(req) * 45 + 6,
        "req_crc": crc_body_cycles(req[:-2]) + len(req[:-2]) * 20 + 6 + 13,
        "rx": len(rsp) * 19 + 6,
        "rsp_crc": crc_body_cycles(rsp[:-2]) + len(rsp[:-2]) * 20 + 6 + 22,
        "copy": data_bytes * 21 + 6,
        "fixed": base_fixed,
    }


def guest_frame_cycles(req, rsp, data_bytes, base_fixed):
    return sum(guest_frame_parts(req, rsp, data_bytes,
                                 base_fixed).values())


# --- build helpers ---------------------------------------------------------
def build_daemon(work):
    rp = ROOT / "firmware/wpu-rp2350"
    rt = ROOT / "firmware/wpu-runtime"
    srcs = [rp / "tests/host_cdc_daemon.c",
            rp / "src/wpu_crc.c", rp / "src/wpu_ring.c",
            rp / "src/wpu_proto.c", rp / "src/wpu_board_a2pico2.c",
            rp / "src/wpu_board_cogs.c", rp / "src/wpu_board_cogs_open.c",
            rp / "src/wpu_usb_cdc.c",
            rt / "src/wpu_verify.c", rt / "src/wpu_vm.c",
            rt / "src/wpu_rp2350_bridge.c"]
    cc = os.environ.get("CC", "cc")
    base = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", rp / "include", "-I", rt / "include"]
    plain = work / "host_cdc_daemon"
    asan = work / "host_cdc_daemon_asan"
    run(base + ["-O2", "-o", plain] + srcs)
    run(base + ["-O1", "-g", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-o", asan] + srcs)
    return plain, asan


def build_modules(work, daemon):
    mods = work / "modules"
    mods.mkdir(parents=True, exist_ok=True)
    out = run([daemon, "emit-modules", mods])
    images = {}
    for line in out.splitlines():
        if line.startswith("MODULE "):
            _, name, mid, size = line.split()
            images[name] = (mods / (name + ".wpu")).read_bytes()
    if sorted(images) != sorted(HOST_MODULES):
        raise RuntimeError("emit-modules did not produce the host set: %s" %
                           sorted(images))
    wasm = ROOT / "tools/wpuasm.py"
    for name in WASM_MODULES:
        src = ROOT / ("firmware/wpu-runtime/workloads/%s.wpuasm" % name)
        dst = mods / (name + ".wpu")
        run([sys.executable, "-I", "-B", wasm, "asm", src, "-o", dst])
        images[name] = dst.read_bytes()
    expected_ids = {
        "crc32": MOD_CRC, "crc32_len": MOD_CRC, "reducer": MOD_RED,
        "scanner": MOD_SCAN, "adler32": MOD_ADLER,
        "rle_compress": MOD_RLE_C, "rle_decompress": MOD_RLE_D,
    }
    info = {}
    for name, img in sorted(images.items()):
        mid, code_len = parse_module_header(img)
        if mid != expected_ids[name]:
            raise RuntimeError("%s id %08x != %08x" %
                               (name, mid, expected_ids[name]))
        info[name] = {"id": "0x%08x" % mid, "size": len(img),
                      "code_len": code_len,
                      "sha256": sha256_bytes(img)}
    return images, info


def build_a2wpuhil(work):
    go = work / "go"
    for d in ("gocache", "gopath", "tmp"):
        (go / d).mkdir(parents=True, exist_ok=True)
    env = {**os.environ,
           "GOFLAGS": "-buildvcs=false",
           "GOCACHE": str(go / "gocache"),
           "GOPATH": str(go / "gopath"),
           "GOTMPDIR": str(go / "tmp"),
           "TMPDIR": str(go / "tmp"),
           "CCACHE_DISABLE": "1"}
    out = work / "a2wpuhil"
    run(["go", "build", "-buildvcs=false", "-o", out, "./cmd/a2wpuhil"],
        cwd=ROOT, env=env)
    return out


def find_a2emu():
    if os.environ.get("A2EMU65"):
        p = Path(os.environ["A2EMU65"])
        if p.is_file():
            return str(p)
    p = shutil.which("a2emu65")
    if p:
        return p
    for cand in (ROOT.parent.parent / "tools/a2emu65",
                 Path("~/wozix/tools/a2emu65")):
        if cand.is_file():
            return str(cand)
    raise RuntimeError("a2emu65 not found")


# --- 65C02 native CRC-32 baseline (os/maux/a2pxe/crt.S crc32_run shape) ----
def crc32_tables():
    t0 = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
        t0.append(c)
    lines = []
    for k in range(4):
        lines.append("        .byte " + ",".join(
            "$%02X" % ((c >> (8 * k)) & 0xFF) for c in t0))
    return "\n".join(lines) + "\n"


def build_crc32_sw_driver(work):
    w = work / "sw-crc32"
    w.mkdir(parents=True, exist_ok=True)
    asm = r'''
        .setcpu "65C02"
        .segment "TABLES"
%s
        .segment "CODE"
        .export start, done
ptr     = $12
cnt_hi  = $14
cnt_tail= $15
c32     = $16
        .segment "CODE"
start:
        LDA #$00
        STA ptr
        LDA #$20
        STA ptr+1
        LDA $10
        STA cnt_tail
        LDA $11
        STA cnt_hi
        LDA #$FF
        STA c32
        STA c32+1
        STA c32+2
        STA c32+3
        LDY #$00
        LDA cnt_hi
        BEQ tail
page:
        LDA (ptr),Y
        EOR c32
        TAX
        LDA c32+1
        EOR $0800,X
        STA c32
        LDA c32+2
        EOR $0900,X
        STA c32+1
        LDA c32+3
        EOR $0A00,X
        STA c32+2
        LDA $0B00,X
        STA c32+3
        INY
        BNE page
        INC ptr+1
        DEC cnt_hi
        BNE page
tail:
        LDA cnt_tail
        BEQ crc_done
rest:
        LDA (ptr),Y
        EOR c32
        TAX
        LDA c32+1
        EOR $0800,X
        STA c32
        LDA c32+2
        EOR $0900,X
        STA c32+1
        LDA c32+3
        EOR $0A00,X
        STA c32+2
        LDA $0B00,X
        STA c32+3
        INY
        CPY cnt_tail
        BNE rest
crc_done:
        LDA c32
        EOR #$FF
        STA $20
        LDA c32+1
        EOR #$FF
        STA $21
        LDA c32+2
        EOR #$FF
        STA $22
        LDA c32+3
        EOR #$FF
        STA $23
done:   JMP done
''' % crc32_tables()
    (w / "crc32sw.s").write_text(asm)
    cfg = r'''
MEMORY {
    T: start = $0800, size = $0400, fill = yes, fillval = $00;
    C: start = $0C00, size = $1300, fill = yes, fillval = $00;
}
SEGMENTS {
    TABLES: load = T, type = ro;
    CODE:   load = C, type = ro;
}
'''
    (w / "crc32sw.cfg").write_text(cfg)
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "crc32sw.o",
         w / "crc32sw.s"])
    run([CC65 / "ld65", "-C", w / "crc32sw.cfg", "-o",
         w / "crc32sw.bin", "-Ln", w / "crc32sw.lbl", w / "crc32sw.o"])
    lbl = (w / "crc32sw.lbl").read_text()
    start = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.start\b",
                          lbl).group(1), 16)
    done = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.done\b",
                         lbl).group(1), 16)
    return w / "crc32sw.bin", start, done


def measure_crc32_sw(a2emu, driver, start, done, work, name, data):
    w = work / ("sw-%s" % name)
    w.mkdir(parents=True, exist_ok=True)
    inp = w / "in.bin"
    par = w / "par.bin"
    inp.write_bytes(data)
    par.write_bytes(struct.pack("<HH", len(data) & 0xFFFF,
                                (len(data) >> 16) & 0xFFFF))
    cmd = [a2emu,
           "--load", "main:0x800:%s" % driver,
           "--load", "main:0x10:%s" % par,
           "--load", "main:0x2000:%s" % inp,
           "--pc", "0x%x" % start,
           "--halt-pc", "0x%x" % done,
           "--max-cycles", "200000000",
           "--dump", "main:0x20:4"]
    plain = run(cmd)
    m = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", plain, re.M)
    if not m:
        raise RuntimeError("no CRC dump for " + name)
    got = bytes(int(x, 16) for x in m.group(1).split())
    want = struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF)
    if got != want:
        raise RuntimeError("%s sw CRC %s != %s" %
                           (name, got.hex(), want.hex()))
    cycles = []
    for rep in (1, 2):
        prof = w / ("p%d.json" % rep)
        out = run(cmd + ["--profile", str(prof)])
        if out != plain:
            raise RuntimeError(name + " profile run changed output")
        cycles.append(sum(s["cycles"] for s in
                          json.loads(prof.read_text())["samples"]))
    if cycles[0] != cycles[1]:
        raise RuntimeError(name + " nondeterministic software cycles")
    return cycles[0], want.hex()


# --- a2emu65 anchors for the framed-client model --------------------------
def build_mod_exec_anchor(a2emu, work):
    rp = ROOT / "firmware/wpu-rp2350"
    rt = ROOT / "firmware/wpu-runtime"
    w = work / "anchors"
    w.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "cc")
    run([cc, "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-I", rt / "include", "-I", rp / "include",
         "-o", w / "oracle", rp / "bench/mod_exec_oracle.c",
         rt / "src/wpu_verify.c", rt / "src/wpu_vm.c",
         rt / "src/wpu_rp2350_bridge.c", rp / "src/wpu_crc.c",
         rp / "src/wpu_ring.c", rp / "src/wpu_proto.c",
         rp / "src/wpu_board_a2pico2.c", rp / "src/wpu_board_cogs.c",
         rp / "src/wpu_board_cogs_open.c"])
    out = run([w / "oracle"])
    req = bytes.fromhex(re.search(r"^REQ=([0-9a-f]+)$", out, re.M).group(1))
    rsp = bytes.fromhex(re.search(r"^RSP=([0-9a-f]+)$", out, re.M).group(1))
    result = int(re.search(r"^RESULT=0x([0-9a-f]+)$", out, re.M).group(1), 16)
    if result != 0xCBF43926:
        raise RuntimeError("anchor oracle result mismatch")
    mod_id = struct.unpack_from("<I", req, 8)[0]
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "smoke.o",
         rp / "bench/wpu_mod_exec.s"])
    run([CC65 / "ld65", "-C", rp / "bench/wpu_mod_exec.cfg",
         "-o", w / "smoke.bin", "-Ln", w / "smoke.lbl", w / "smoke.o"])
    lbl = (w / "smoke.lbl").read_text()
    start = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.start\b",
                          lbl).group(1), 16)
    done = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.done\b",
                         lbl).group(1), 16)

    def synth(n, rpayload):
        pl = (struct.pack("<IHH", mod_id, n, 0) +
              bytes((i * 7 + 1) & 0xFF for i in range(n)))
        h = bytes([0x57, 0x50, 1, 0x23, 1, 0,
                   len(pl) & 255, len(pl) >> 8]) + pl
        reqf = h + struct.pack("<H", crc16(h))
        rpl = (struct.pack("<I", result) + bytes(rpayload - 4)
               if rpayload >= 4 else b"")
        rh = bytes([0x57, 0x50, 1, 0xA3, 1, 0,
                    len(rpl) & 255, len(rpl) >> 8]) + rpl
        rspf = rh + struct.pack("<H", crc16(rh))
        return reqf, rspf

    def measure(n, rpayload):
        reqf, rspf = synth(n, rpayload)
        if len(rspf) > 33:
            raise RuntimeError("anchor response exceeds RXCNT cap")
        par = bytearray(16)
        par[0] = 0x71
        struct.pack_into("<I", par, 1, mod_id)
        struct.pack_into("<H", par, 5, n)
        par[7] = 1
        win = bytearray(16)
        win[0:4] = b"WP\x01\x00"
        win[8] = len(rspf)
        win[9] = 1
        tag = "n%d-r%d" % (n, rpayload)
        (w / (tag + "-par.bin")).write_bytes(par)
        (w / (tag + "-in.bin")).write_bytes(
            bytes((i * 7 + 1) & 0xFF for i in range(n)))
        (w / (tag + "-win.bin")).write_bytes(win)
        (w / (tag + "-fifo.bin")).write_bytes(rspf)
        cmd = [a2emu,
               "--load", "main:0x%x:%s" % (start, w / "smoke.bin"),
               "--load", "main:0x10:%s" % (w / (tag + "-par.bin")),
               "--load", "main:0x2000:%s" % (w / (tag + "-in.bin")),
               "--load", "main:0xc0d0:%s" % (w / (tag + "-win.bin")),
               "--load", "main:0xc500:%s" % (w / (tag + "-fifo.bin")),
               "--pc", "0x%x" % start,
               "--halt-pc", "0x%x" % done,
               "--max-cycles", "200000000",
               "--dump", "main:0x20:16"]
        plain = run(cmd)
        m = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", plain, re.M)
        if not m:
            raise RuntimeError("anchor %s: no result dump" % tag)
        res = bytes(int(x, 16) for x in m.group(1).split())
        if res[0] != 0 or struct.unpack_from("<I", res, 4)[0] != result:
            raise RuntimeError("anchor %s failed: %s" % (tag, res.hex()))
        cycles = []
        for rep in (1, 2):
            prof = w / (tag + "-p%d.json" % rep)
            out = run(cmd + ["--profile", str(prof)])
            if out != plain:
                raise RuntimeError("anchor %s profile changed output" % tag)
            cycles.append(sum(s["cycles"] for s in
                              json.loads(prof.read_text())["samples"]))
        if cycles[0] != cycles[1]:
            raise RuntimeError("anchor %s nondeterministic" % tag)
        return cycles[0], reqf, rspf

    return measure, synth


# --- workload corpus -------------------------------------------------------
def build_workload(corpus, work_name, mod_id, data, max_out, result,
                   output=None):
    """Append one staged EXEC and optional staged EXEC_READ drain."""
    group = work_name
    p = struct.pack("<IHH", mod_id, len(data), max_out)
    corpus.frame(work_name + "-begin", BR_EXEC_BEGIN, p,
                 BR_EXEC_BEGIN | RSP, group)
    off = 0
    idx = 0
    while off < len(data):
        part = data[off:off + CHUNK]
        corpus.frame("%s-chunk%02d" % (work_name, idx), BR_EXEC_CHUNK,
                     struct.pack("<H", off) + part,
                     BR_EXEC_CHUNK | RSP, group, data_bytes=len(part))
        off += len(part)
        idx += 1
    if max_out > 252:
        actual = len(output) if output is not None else 0
        exp = struct.pack("<IH", result & 0xFFFFFFFF, actual & 0xFFFF)
    else:
        exp = struct.pack("<I", result & 0xFFFFFFFF)
        if output:
            exp += output[:max_out]
    corpus.frame(work_name + "-end", BR_EXEC_END, b"",
                 BR_EXEC_END | RSP, group, expect_payload=exp)
    if max_out > 252:
        out = output or b""
        off = 0
        ridx = 0
        while off < len(out):
            n = min(READ_CHUNK, len(out) - off)
            corpus.frame("%s-read%02d" % (work_name, ridx), BR_EXEC_READ,
                         struct.pack("<HH", off, n),
                         BR_EXEC_READ | RSP, group,
                         expect_payload=struct.pack("<H", off) +
                         out[off:off + n])
            off += n
            ridx += 1
    return group


def load_image(corpus, group, image, chunk=CHUNK):
    mod_id, _ = parse_module_header(image)
    corpus.frame(group + "-begin", BR_LOAD_BEGIN,
                 struct.pack("<IH", mod_id, len(image)),
                 BR_LOAD_BEGIN | RSP, group)
    off = 0
    idx = 0
    while off < len(image):
        part = image[off:off + chunk]
        corpus.frame("%s-chunk%02d" % (group, idx), BR_LOAD_CHUNK,
                     struct.pack("<H", off) + part,
                     BR_LOAD_CHUNK | RSP, group, data_bytes=len(part))
        off += len(part)
        idx += 1
    corpus.frame(group + "-end", BR_LOAD_END, b"",
                 BR_LOAD_END | RSP, group)


def unload_module(corpus, group, mod_id):
    corpus.frame(group, BR_UNLOAD, struct.pack("<I", mod_id),
                 BR_UNLOAD | RSP, group)


def build_corpus(images, fixtures):
    w64, r512, r4k = fixtures["w64"], fixtures["r512"], fixtures["r4k"]
    crc_w64 = zlib.crc32(w64) & 0xFFFFFFFF
    crc_r512 = zlib.crc32(r512) & 0xFFFFFFFF
    crc_r4k = zlib.crc32(r4k) & 0xFFFFFFFF
    c = Corpus()
    c.soft_reset("startup-reset")
    # T_RESET only resets the wire link; RESET_ALL clears published slots
    # and the round-robin evict cursor.  Required on the persistent Pico so
    # repeated HIL sessions start (and end) slot-order deterministic.
    c.frame("startup-reset-all", BR_RESET_ALL, b"", BR_RESET_ALL | RSP,
            "management")
    # Real Wozix workloads: cksum over the A2-1631 w64/r512/r4k fixtures.
    load_image(c, "load-crc32", images["crc32"])
    build_workload(c, "cksum-w64", MOD_CRC, w64, 0, crc_w64)
    build_workload(c, "cksum-r512", MOD_CRC, r512, 0, crc_r512)
    build_workload(c, "cksum-r4k", MOD_CRC, r4k, 0, crc_r4k)
    # Dynamic module set + LIST before further eviction.
    load_image(c, "load-reducer", images["reducer"])
    load_image(c, "load-scanner", images["scanner"])
    entries = bytearray([3, 3])
    for slot, (name, mid, img, ex) in enumerate((
            ("crc32", MOD_CRC, images["crc32"], 3),
            ("reducer", MOD_RED, images["reducer"], 0),
            ("scanner", MOD_SCAN, images["scanner"], 0))):
        _, code_len = parse_module_header(img)
        entries += struct.pack("<IHHBB", mid, code_len, ex, 1, slot)
    c.frame("list-three-modules", BR_LIST, b"", BR_LIST | RSP,
            "management", expect_payload=bytes(entries))
    build_workload(c, "sum-r4k", MOD_RED, r4k, 0, sum(r4k) & 0xFFFFFFFF)
    build_workload(c, "scan-r4k", MOD_SCAN, r4k, 0,
                   sum(1 for b in r4k if b))
    # Atomic same-id replacement: image now returns staged input length.
    load_image(c, "replace-crc32-len", images["crc32_len"])
    build_workload(c, "replace-check-w64", MOD_CRC, w64, 0, len(w64))
    # Free a slot, load Adler-32 workload (length-prefixed payload).
    unload_module(c, "unload-reducer", MOD_RED)
    load_image(c, "load-adler32", images["adler32"])
    adler_in = struct.pack("<I", len(r512)) + r512
    build_workload(c, "adler32-r512", MOD_ADLER, adler_in, 0, adler32(r512))
    # Evict and run the RLE round-trip chain with streamed output/input.
    load_image(c, "load-rle-compress", images["rle_compress"])
    comp = rle_pairs(w64)
    rle_in = struct.pack("<I", len(w64)) + w64
    build_workload(c, "rle-compress-w64", MOD_RLE_C, rle_in, 4096,
                   len(comp), output=comp)
    load_image(c, "load-rle-decompress", images["rle_decompress"])
    rle_din = struct.pack("<I", len(comp)) + comp
    build_workload(c, "rle-decompress-w64", MOD_RLE_D, rle_din, 4096,
                   len(w64), output=w64)
    # Cleanup: unload the resident set and soft reset.
    unload_module(c, "unload-rle-compress", MOD_RLE_C)
    unload_module(c, "unload-rle-decompress", MOD_RLE_D)
    unload_module(c, "unload-adler32", MOD_ADLER)
    c.soft_reset("final-reset")
    c.frame("final-reset-all", BR_RESET_ALL, b"", BR_RESET_ALL | RSP,
            "management")
    return c


# --- HIL runner ------------------------------------------------------------
def run_pty_replay(a2wpuhil, daemon, corpus_path, trace_path,
                   work, asan=False):
    env = {**os.environ}
    if asan:
        env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
        env["UBSAN_OPTIONS"] = "halt_on_error=1"
    proc = subprocess.Popen([str(daemon), "pty", "--seconds", "120"],
                            stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, text=True, env=env)
    lines = []
    pty_path = None
    try:
        deadline = time.time() + 30
        while time.time() < deadline:
            ln = proc.stdout.readline()
            if not ln:
                break
            lines.append(ln.strip())
            if ln.startswith("PTY "):
                pty_path = ln.split()[1]
            if ln.strip() == "READY":
                break
        if pty_path is None:
            raise RuntimeError("daemon did not print PTY path")
        cmd = [a2wpuhil, "-device", pty_path, "-allow-pty",
               "-timeout", "2s", "-replay", corpus_path]
        if trace_path:
            cmd += ["-trace", trace_path]
        out = run(cmd, env=env, timeout=180)
        if "RESULT PASS" not in out:
            raise RuntimeError("a2wpuhil PTY replay failed:\n" + out[-4000:])
    finally:
        proc.send_signal(signal.SIGTERM)
        try:
            rest, err = proc.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            proc.kill()
            rest, err = proc.communicate()
        lines.extend(rest.splitlines())
    for ln in err.splitlines():
        if ("AddressSanitizer" in ln or "runtime error:" in ln or
                "LeakSanitizer" in ln):
            raise RuntimeError("sanitizer finding: " + ln)
    stats = {}
    for ln in lines:
        if ln.startswith("STATS "):
            stats = dict(kv.split("=") for kv in ln.split()[1:])
    if not asan and int(stats.get("rx_overflow", "0")) != 0:
        raise RuntimeError("PTY loopback dropped bytes: %s" % stats)
    ident = ""
    replay = ""
    steps = []
    for ln in out.splitlines():
        if ln.startswith("IDENT "):
            ident = ln
        elif ln.startswith("REPLAY "):
            replay = ln
        elif ln.startswith("STEP "):
            steps.append(ln)
    return {"ident": ident, "replay": replay, "steps": steps,
            "stats": stats, "normalized": normalize_replay(out),
            "trace_sha256": sha256_bytes(Path(trace_path).read_bytes())
            if trace_path else None}


def run_device_replay(a2wpuhil, device, lock, corpus_path, trace_path):
    cmd = [a2wpuhil, "-device", device, "-timeout", "2s",
           "-replay", corpus_path]
    if lock:
        cmd += ["-lock", lock]
    if trace_path:
        cmd += ["-trace", trace_path]
    out = run(cmd, timeout=240)
    if "RESULT PASS" not in out:
        raise RuntimeError("a2wpuhil physical replay failed:\n" +
                           out[-4000:])
    ident = ""
    replay = ""
    steps = []
    for ln in out.splitlines():
        if ln.startswith("IDENT "):
            ident = ln
        elif ln.startswith("REPLAY "):
            replay = ln
        elif ln.startswith("STEP "):
            steps.append(ln)
    return {"ident": ident, "replay": replay, "steps": steps,
            "normalized": normalize_replay(out),
            "trace_sha256": sha256_bytes(Path(trace_path).read_bytes())
            if trace_path else None}


def normalize_replay(out):
    return re.sub(r"elapsed_ms=\d+", "elapsed_ms=X", out).strip()


def measure_predictor():
    script = ROOT / "scripts/wpu-predictor-masked-replay.py"
    replay1 = json.loads(run([sys.executable, "-I", "-B", script,
                              "--replay", "--json"]))
    replay2 = json.loads(run([sys.executable, "-I", "-B", script,
                              "--replay", "--json"]))
    if replay1 != replay2:
        raise RuntimeError("predictor replay nondeterministic")
    held = json.loads(run([sys.executable, "-I", "-B", script,
                           "--held-out", "--json"]))
    strategies = []
    pred_row = None
    for r in replay1["results"]:
        row = {
            "strategy": r["strategy"],
            "baseline": r["baseline"],
            "guest": r["guest"],
            "net_saved": round(r["baseline"] - r["guest"], 3),
            "net_saved_pct": round(100.0 * (r["baseline"] - r["guest"]) /
                                   r["baseline"], 3),
            "hits": r.get("hits"),
            "misses": r.get("misses"),
            "ready": r.get("ready"),
        }
        strategies.append(row)
        if r["strategy"] == "predictor":
            pred_row = r
    if pred_row is None:
        raise RuntimeError("no predictor strategy row")
    workloads = []
    for w in pred_row.get("per_workload", []):
        workloads.append({
            "tool": w["tool"],
            "measured": w["measured"],
            "guest": w["guest"],
            "saved": w["saved"],
            "hits": w["hits"],
            "misses": w["misses"],
        })
    heldout = []
    for family in ("http-get", "vfs-walk"):
        rows = [r for r in held["heldout"]
                if r["family"] == family and r["abstraction"] == "role"
                and r["mode"] == "hints" and r["adversary"] is None]
        if not rows:
            raise RuntimeError("missing held-out row for " + family)
        r = rows[0]
        heldout.append({
            "family": family,
            "net_saved": round(r["net_saved"], 3),
            "net_saved_pct": round(r["net_saved_pct"], 3),
            "accepted": r["accepted"],
            "hits": r["hits"],
        })
    if not (strategies and any(s["strategy"] == "predictor" and
                               s["net_saved"] > 0 for s in strategies)):
        raise RuntimeError("predictor strategy did not save cycles")
    return {
        "tag": "MODEL",
        "corpus_total": replay1["corpus_total"],
        "a2_1631_seven_window_total":
            replay1.get("a2_1631_seven_window_total"),
        "strategies": strategies,
        "predictor_workloads": workloads,
        "heldout": heldout,
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--work", type=Path)
    ap.add_argument("--device", default="")
    ap.add_argument("--lock", default="")
    ap.add_argument("--skip-asan", action="store_true")
    args = ap.parse_args()

    if shutil.which("go") is None:
        raise RuntimeError("go toolchain missing")
    global CC65
    if not (CC65 / "ca65").is_file():
        which_ca = shutil.which("ca65")
        if which_ca:
            CC65 = Path(which_ca).resolve().parent
        else:
            raise RuntimeError("cc65 toolchain missing at %s" % CC65)
    a2emu = find_a2emu()
    work = args.work or (ROOT / "build/a23558-hil-net-cycles")
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    fixtures_file = {
        "w64": b"".join(FIX_WORDS.read_bytes().splitlines(
            keepends=True)[:64]),
        "r512": FIX_RAND.read_bytes()[:512],
        "r4k": FIX_RAND.read_bytes(),
    }
    if len(fixtures_file["w64"]) != 1528 or \
            len(fixtures_file["r512"]) != 512 or \
            len(fixtures_file["r4k"]) != 4096:
        raise RuntimeError("unexpected fixture sizes")

    daemon, daemon_asan = build_daemon(work)
    a2wpuhil = build_a2wpuhil(work)
    images, module_info = build_modules(work, daemon)

    corpus = build_corpus(images, fixtures_file)
    corpus_path = work / "workload-corpus.json"
    corpus_path.write_text(json.dumps(corpus.json_obj("a2-3558-workloads"),
                                      indent=1) + "\n")

    # HOST PTY twin: plain x2 + ASan/UBSan x1, normalized outputs/traces.
    pty1 = run_pty_replay(a2wpuhil, daemon, corpus_path,
                          work / "trace-pty1.txt", work)
    pty2 = run_pty_replay(a2wpuhil, daemon, corpus_path,
                          work / "trace-pty2.txt", work)
    if pty1["normalized"] != pty2["normalized"]:
        raise RuntimeError("PTY replay not byte-deterministic")
    if pty1["trace_sha256"] != pty2["trace_sha256"]:
        raise RuntimeError("PTY register trace not deterministic")
    if not args.skip_asan:
        asan = run_pty_replay(a2wpuhil, daemon_asan, corpus_path,
                              work / "trace-pty-asan.txt", work, asan=True)
        if asan["normalized"] != pty1["normalized"]:
            raise RuntimeError("ASan replay differs from plain")
        if asan["trace_sha256"] != pty1["trace_sha256"]:
            raise RuntimeError("ASan register trace differs")
    else:
        asan = None

    # Physical existing-firmware HIL (optional, explicit --device only).
    physical = None
    if args.device:
        physical = run_device_replay(a2wpuhil, args.device, args.lock,
                                     corpus_path, work / "trace-device.txt")
        if physical["normalized"] != pty1["normalized"]:
            raise RuntimeError("device replay differs from PTY twin")
        if physical["trace_sha256"] != pty1["trace_sha256"]:
            raise RuntimeError("device register trace differs from PTY")

    # Native 65C02 CRC-32 baseline over the exact fixtures.
    sw_driver, sw_start, sw_done = build_crc32_sw_driver(work)
    sw = {}
    for name in ("w64", "r512", "r4k"):
        cyc, crc_hex = measure_crc32_sw(a2emu, sw_driver, sw_start, sw_done,
                                        work, name, fixtures_file[name])
        sw[name] = {"bytes": len(fixtures_file[name]), "cycles": cyc,
                    "crc32": crc_hex,
                    "cycles_per_byte": round(cyc /
                                             len(fixtures_file[name]), 3)}

    # Anchor the framed-client model against real a2emu65 profiles.
    anchor_measure, anchor_synth = build_mod_exec_anchor(a2emu, work)
    anchors = []
    base_fixed = None
    max_model_err = 0
    for n, rpayload in ((0, 4), (9, 4), (9, 12), (64, 4), (200, 4)):
        meas, reqf, rspf = anchor_measure(n, rpayload)
        var = guest_frame_cycles(reqf, rspf, n, 0)
        if base_fixed is None:
            base_fixed = meas - var
        pred = guest_frame_cycles(reqf, rspf, n, base_fixed)
        err = pred - meas
        max_model_err = max(max_model_err, abs(err))
        anchors.append({"n": n, "rsp_payload": rpayload,
                        "measured_cycles": meas,
                        "model_cycles": pred, "error": err})
    if max_model_err > 2:
        raise RuntimeError("guest frame model anchor error %d" %
                           max_model_err)

    # Guest cycles for every corpus group.
    groups = {}
    for m in corpus.meta:
        if m["kind"] != "frame":
            continue
        g = groups.setdefault(m["group"], {
            "cycles": 0, "req_frames": 0, "rsp_frames": 0,
            "req_bytes": 0, "rsp_bytes": 0, "steps": 0,
            "parts": {},
        })
        parts = guest_frame_parts(m["req_frame"], m["rsp_frame"],
                                  m["data_bytes"], base_fixed)
        g["cycles"] += sum(parts.values())
        for k, v in parts.items():
            g["parts"][k] = g["parts"].get(k, 0) + v
        g["req_frames"] += 1
        g["rsp_frames"] += 1
        g["req_bytes"] += len(m["req_frame"])
        g["rsp_bytes"] += len(m["rsp_frame"])
        g["steps"] += 1

    workload_defs = [
        ("cksum-w64", "cksum (CRC-32) w64", "crc32", "w64"),
        ("cksum-r512", "cksum (CRC-32) r512", "crc32", "r512"),
        ("cksum-r4k", "cksum (CRC-32) r4k", "crc32", "r4k"),
        ("sum-r4k", "reducer sum r4k", "reducer", "r4k"),
        ("scan-r4k", "byte-scanner r4k", "scanner", "r4k"),
        ("replace-check-w64", "same-id replace check w64", "crc32_len",
         "w64"),
        ("adler32-r512", "Adler-32 r512", "adler32", "r512"),
        ("rle-compress-w64", "RLE compress w64", "rle_compress", "w64"),
        ("rle-decompress-w64", "RLE decompress w64", "rle_decompress",
         "w64"),
    ]
    load_group_for = {
        "crc32": "load-crc32", "reducer": "load-reducer",
        "scanner": "load-scanner", "crc32_len": "replace-crc32-len",
        "adler32": "load-adler32", "rle_compress": "load-rle-compress",
        "rle_decompress": "load-rle-decompress",
    }
    workloads = []
    for gname, label, modname, fix in workload_defs:
        g = groups[gname]
        lg = groups.get(load_group_for[modname])
        load_cycles = lg["cycles"] if lg else 0
        first_use = g["cycles"] + load_cycles
        row = {
            "name": gname, "label": label, "module": modname,
            "fixture": fix, "bytes": len(fixtures_file[fix]),
            "offload_guest_cycles": g["cycles"],
            "load_guest_cycles": load_cycles,
            "first_use_guest_cycles": first_use,
            "req_frames": g["req_frames"],
            "wire_req_bytes": g["req_bytes"],
            "wire_rsp_bytes": g["rsp_bytes"],
            "offload_cycles_per_byte": round(
                g["cycles"] / len(fixtures_file[fix]), 3),
            "cost_breakdown": g["parts"],
            "non_crc_guest_cycles": g["cycles"] -
            g["parts"].get("req_crc", 0) - g["parts"].get("rsp_crc", 0),
            "software_cycles": None,
            "net_saved": None,
            "net_saved_pct": None,
            "first_use_net_saved": None,
            "zero_crc_floor_net_saved": None,
        }
        if gname.startswith("cksum-"):
            swrow = sw[fix]
            row["software_cycles"] = swrow["cycles"]
            row["software_cycles_per_byte"] = swrow["cycles_per_byte"]
            row["net_saved"] = swrow["cycles"] - g["cycles"]
            row["net_saved_pct"] = round(
                100.0 * row["net_saved"] / swrow["cycles"], 3)
            row["first_use_net_saved"] = swrow["cycles"] - first_use
            row["zero_crc_floor_net_saved"] = (
                swrow["cycles"] - row["non_crc_guest_cycles"])
        workloads.append(row)

    # Service-chain predictor (MODEL) on the full A2-1631 corpus.
    predictor = measure_predictor()

    # Management/lifecycle totals for the report.
    management_cycles = sum(
        g["cycles"] for name, g in groups.items()
        if name == "management" or name.startswith("unload-"))
    total_guest = sum(g["cycles"] for g in groups.values())
    report = {
        "task": "A2-3558",
        "kind": "HOST" + (" + PHYSICAL" if physical else ""),
        "fixtures": {k: {"bytes": len(v),
                         "sha256": sha256_bytes(v)}
                     for k, v in fixtures_file.items()},
        "modules": module_info,
        "corpus": {
            "name": "a2-3558-workloads",
            "steps": len(corpus.steps),
            "sha256": sha256_bytes(corpus_path.read_bytes()),
        },
        "host_pty": {
            "ident": pty1["ident"], "replay": pty1["replay"],
            "steps": len(pty1["steps"]),
            "deterministic_plain_x2": True,
            "asan_clean": bool(asan),
            "trace_sha256": pty1["trace_sha256"],
            "stats": pty1["stats"],
        },
        "physical": physical,
        "software_crc32": sw,
        "guest_model": {
            "base_fixed_cycles": base_fixed,
            "anchors": anchors,
            "max_anchor_error_cycles": max_model_err,
            "note": ("bitwise-CRC16 wpu_mod_exec.s frame model; "
                     "response-wait polling and TXFREE stalls excluded"),
        },
        "workloads": workloads,
        "lifecycle": {
            "management_cycles": management_cycles,
            "all_corpus_guest_cycles": total_guest,
        },
        "predictor": predictor,
    }
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=1) + "\n")

    print("A2-3558 ROCK Bridge HIL net-cycle & service-chain profiling")
    print("HOST PTY: %s | %s | steps=%d | ASan=%s" %
          (pty1["ident"], pty1["replay"], len(pty1["steps"]),
           "clean" if asan else "skipped"))
    if physical:
        print("PHYSICAL: %s | %s | steps=%d (parity with PTY exact)" %
              (physical["ident"], physical["replay"],
               len(physical["steps"])))
    print("GUEST model anchors: base_fixed=%d max_error=%d cycles" %
          (base_fixed, max_model_err))
    print("%-24s %7s %11s %11s %11s %10s" %
          ("workload", "bytes", "sw_cycles", "offload", "net_saved",
           "net_pct"))
    for w in workloads:
        if w["software_cycles"] is None:
            print("%-24s %7d %11s %11d %11s %10s" %
                  (w["name"], w["bytes"], "-",
                   w["offload_guest_cycles"], "-", "-"))
        else:
            print("%-24s %7d %11d %11d %11d %9.1f%%" %
                  (w["name"], w["bytes"], w["software_cycles"],
                   w["offload_guest_cycles"], w["net_saved"],
                   w["net_saved_pct"]))
    for w in workloads:
        if w["zero_crc_floor_net_saved"] is not None:
            print("FRAMING floor %-20s non_crc=%d zero_crc_net_saved=%d" %
                  (w["name"], w["non_crc_guest_cycles"],
                   w["zero_crc_floor_net_saved"]))
    pred = next(s for s in predictor["strategies"]
                if s["strategy"] == "predictor")
    print("MODEL predictor: corpus=%d predictor_net_saved=%.1f (%.2f%%) "
          "reactive_net_saved=%.1f" %
          (predictor["corpus_total"], pred["net_saved"],
           pred["net_saved_pct"],
           next(s for s in predictor["strategies"]
                if s["strategy"] == "reactive")["net_saved"]))
    for h in predictor["heldout"]:
        print("MODEL held-out %-8s net_saved=%.1f (%.2f%%) hits=%d" %
              (h["family"], h["net_saved"], h["net_saved_pct"],
               h["hits"]))
    print("PASS test-a2-3558-rp2350-hil-net-cycles")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as e:
        print("FAIL test-a2-3558-rp2350-hil-net-cycles: %s" % e,
              file=sys.stderr)
        sys.exit(1)
