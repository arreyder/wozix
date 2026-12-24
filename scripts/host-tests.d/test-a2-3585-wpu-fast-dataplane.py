#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3585: lightweight WPU register-mailbox + burst-FIFO data plane and
65C02 break-even model (HOST/EMU, optional existing-firmware HIL).

What runs here (HOST + a2emu65 EMU, 0 MAME boots, 0 Docker, 0 guest/kernel/
firmware bytes changed, 0 card flashes):

  * Protocol/register-level prototype: a2wpuhil gains a fast data plane that
    keeps the reliable framed module-management control plane (LOAD/UNLOAD/
    RESET_ALL/EXEC_* over the WP wire) and adds an unframed 16-byte mailbox
    plus a 256-byte burst-FIFO window.  The host translates submitted jobs to
    the existing ROCK Bridge framed EXEC path, so installed Pico 2 firmware is
    unchanged.  A deterministic replay drives load + crc32/adler32/rle jobs
    through the host_cdc_daemon PTY twin (plain x2 deterministic + ASan/UBSan)
    and through a2wpuhil -mock for the SHA-256 mock module.  Optional explicit
    --device /dev/ttyACM* + --lock runs the same corpus against existing
    firmware on real silicon (never flashes, never touches /dev/ttyUSB*).
  * 65C02 client + native baselines: a minimal a2emu65-verified mailbox+FIFO
    client and native 65C02 crc32/adler32/rle/sha256 routines over the exact
    six payload sizes (64 B, 256 B, 512 B, 1 KiB, 4 KiB, 16 KiB) provide
    cycle-exact guest costs.  The old bitwise-CRC16 framed client model from
    A2-3558 is anchored to real a2emu65 profiles and applied to the exact
    request/response frame sequences.
  * Five-component break-even model: native baseline, payload transfer
    (mailbox+FIFO vs framed request/CRC/data copy), completion polling,
    result retrieval, and amortized module residency (cold load vs resident
    reuse over N=1,4,16 calls).  Exact integer byte break-even crossovers are
    found by deterministic a2emu65 measurements at the boundary byte.

Usage: test-a2-3585-wpu-fast-dataplane.py [--json OUT] [--work DIR]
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

# WSP constants mirrored from firmware/wpu-rp2350/include/wpu_abi.h and
# firmware/wpu-runtime/include/wpu_rp2350_bridge.h.
MAGIC0, MAGIC1, WIRE_VERSION = 0x57, 0x50, 0x01
T_PING, T_CAPS, T_ECHO, T_RESET = 0x01, 0x02, 0x03, 0x04
BR_LOAD_BEGIN, BR_LOAD_CHUNK, BR_LOAD_END = 0x20, 0x21, 0x22
BR_EXEC, BR_UNLOAD, BR_RESET_ALL, BR_LIST = 0x23, 0x24, 0x25, 0x26
BR_EXEC_BEGIN, BR_EXEC_CHUNK, BR_EXEC_END, BR_EXEC_READ = 0x27, 0x28, 0x29, 0x2A
RSP = 0x80

MOD_CRC = 0xA207
MOD_ADLER = 0xA260
MOD_RLE_C = 0xA261
MOD_RLE_D = 0xA262
MOD_SHA = 0x53
MOD_SHA_MOCK = 0x53

HOST_MODULES = ("crc32", "crc32_len", "reducer", "scanner")
WASM_MODULES = ("adler32", "rle_compress", "rle_decompress")

CHUNK = 230
READ_CHUNK = 230
SIZES = (64, 256, 512, 1024, 4096, 16384)
WORKLOADS = ("crc32", "adler32", "rle", "sha256")
MAX_BREAKEVEN = 16384
FAST_MAX_INPUT = 4096  # existing ROCK Bridge staged-EXEC ceiling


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


def fixture_data(n):
    """Deterministic A2-3585 payload: byte runs of length 8, advancing by 37.

    Runs of 8 make RLE compression genuine and its output size exactly
    2*ceil(n/8) for every n (no adjacent run has the same byte because
    gcd(37,256)=1).  The same payload is used for every workload and size so
    break-even comparisons differ only in algorithm and transport.
    """
    return bytes((((i // 8) * 37 + 11) & 0xFF) for i in range(n))


FIXTURE_MAX = fixture_data(16384)


def workload_ref(workload, data):
    if workload == "crc32":
        return zlib.crc32(data) & 0xFFFFFFFF, 0
    if workload == "adler32":
        return adler32(data), 0
    if workload == "rle":
        pairs = rle_pairs(data)
        return len(pairs), len(pairs)
    if workload == "sha256":
        dig = hashlib.sha256(data).digest()
        return struct.unpack_from("<I", dig, 0)[0], 32
    raise RuntimeError("unknown workload " + workload)


# --- 65C02 guest cycle model for the old framed client (A2-3558) -----------
def crc_body_cycles(data):
    """Exact cycles of wpu_mod_exec.s `crc_byte` over data bytes (excluding
    the outer frame loop).  CRC state starts F2/F3=0xFFFF and the loop branch
    pattern is data dependent, so simulate byte for byte."""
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
    return {
        "tx": len(req) * 45 + 6,
        "req_crc": crc_body_cycles(req[:-2]) + len(req[:-2]) * 20 + 6 + 13,
        "rx": len(rsp) * 19 + 6,
        "rsp_crc": crc_body_cycles(rsp[:-2]) + len(rsp[:-2]) * 20 + 6 + 22,
        "copy": data_bytes * 21 + 6,
        "fixed": base_fixed,
    }


def guest_frame_cycles(req, rsp, data_bytes, base_fixed):
    return sum(guest_frame_parts(req, rsp, data_bytes, base_fixed).values())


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
        "crc32": MOD_CRC, "crc32_len": MOD_CRC, "reducer": 0xA205,
        "scanner": 0xA208, "adler32": MOD_ADLER,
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
    cand = ROOT.parent.parent / "tools/a2emu65"
    if cand.is_file():
        return str(cand)
    raise RuntimeError("a2emu65 not found")


def parse_lbl(text, name):
    m = re.search(r"al\s+([0-9A-Fa-f]+)\s+\.?" + re.escape(name) + r"\b", text)
    if not m:
        raise RuntimeError("label %s missing from ld65 label file" % name)
    return int(m.group(1), 16)


# --- minimal fast-plane 65C02 client (a2emu65 verified) --------------------
FAST_CLIENT_RANGES = (
    ("mailbox", "seg_mail_start", "seg_mail_end"),
    ("fifo_in", "seg_fifo_start", "seg_fifo_end"),
    ("polling", "seg_poll_start", "seg_poll_end"),
    ("result_regs", "seg_resreg_start", "seg_resreg_end"),
    ("result_fifo", "seg_resfifo_start", "seg_resfifo_end"),
)


def build_fast_client(work):
    w = work / "fast-client"
    w.mkdir(parents=True, exist_ok=True)
    src = ROOT / "firmware/wpu-rp2350/bench/wpu_fast_client.s"
    cfg = ROOT / "firmware/wpu-rp2350/bench/wpu_fast_client.cfg"
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "fast_client.o", src])
    run([CC65 / "ld65", "-C", cfg, "-o", w / "fast_client.bin",
         "-Ln", w / "fast_client.lbl", w / "fast_client.o"])
    lbl = (w / "fast_client.lbl").read_text()
    labels = {name: parse_lbl(lbl, name)
              for name in ("start", "done", "seg_mail_start", "seg_mail_end",
                           "seg_fifo_start", "seg_fifo_end", "seg_poll_start",
                           "seg_poll_end", "seg_resreg_start",
                           "seg_resreg_end", "seg_resfifo_start",
                           "seg_resfifo_end")}
    return w / "fast_client.bin", labels


FAST_FIFO_SEED = bytes((i * 13 + 5) & 0xFF for i in range(256))


def fast_client_measure(a2emu, binary, labels, work, tag, mod_id, data,
                        result_len, result_seed, profile=True):
    w = work / ("fast-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    n = len(data)
    if n > 16384 or result_len > 4096:
        raise RuntimeError("fast client payload/result too large")
    par = bytearray(0x1A)
    struct.pack_into("<I", par, 0, mod_id)
    par[0x10] = n & 0xFF
    par[0x11] = (n >> 8) & 0xFF
    par[0x18] = result_len & 0xFF
    par[0x19] = (result_len >> 8) & 0xFF
    win = bytearray(16)
    win[4] = 0x80  # STATUS.DONE seeded: synchronous host bridge completes
    struct.pack_into("<I", win, 12, result_seed & 0xFFFFFFFF)
    (w / "par.bin").write_bytes(par)
    (w / "win.bin").write_bytes(win)
    (w / "in.bin").write_bytes(data)
    (w / "fifo.bin").write_bytes(FAST_FIFO_SEED)
    prof = w / "profile.json"
    cmd = [a2emu,
           "--load", "main:0xc00:%s" % binary,
           "--load", "main:0x0:%s" % (w / "par.bin"),
           "--load", "main:0x2000:%s" % (w / "in.bin"),
           "--load", "main:0xc0d0:%s" % (w / "win.bin"),
           "--load", "main:0xc500:%s" % (w / "fifo.bin"),
           "--pc", "0x%x" % labels["start"],
           "--halt-pc", "0x%x" % labels["done"],
           "--max-cycles", "200000000",
           "--dump", "main:0x20:4",
           "--dump", "main:0x6000:16"]
    if profile:
        cmd += ["--profile", str(prof)]
    out = run(cmd)
    if "HALT=HALT_PC" not in out and "HALT=BRK" not in out:
        raise RuntimeError("fast client %s did not halt:\n%s" % (tag, out[-2000:]))
    mres = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", out, re.M)
    if not mres:
        raise RuntimeError("fast client %s: no result regs dump" % tag)
    got_res = bytes(int(x, 16) for x in mres.group(1).split())
    want_res = struct.pack("<I", result_seed & 0xFFFFFFFF)
    if got_res != want_res:
        raise RuntimeError("fast client %s result regs %s != %s" %
                           (tag, got_res.hex(), want_res.hex()))
    mout = re.search(r"^main:\$6000:((?: [0-9A-F]{2})+)$", out, re.M)
    if not mout:
        raise RuntimeError("fast client %s: no result FIFO dump" % tag)
    got_out = bytes(int(x, 16) for x in mout.group(1).split())
    if result_len > 0:
        page = bytearray(FAST_FIFO_SEED)
        for i, b in enumerate(data):
            page[i & 0xFF] = b
        k = min(result_len, 16)
        if got_out[:k] != bytes(page[:k]):
            raise RuntimeError("fast client %s FIFO read mismatch" % tag)
    if not profile:
        return {"total": None, "result": got_res.hex()}
    p = json.loads(prof.read_text())
    total = int(p["cycles"])
    samples = p["samples"]
    if sum(int(s["cycles"]) for s in samples) != total:
        raise RuntimeError("fast client %s profile sum mismatch" % tag)
    sums = {name: 0 for name, _, _ in FAST_CLIENT_RANGES}
    other = 0
    for s in samples:
        loc = s["location"]
        if not loc.startswith("main:$"):
            raise RuntimeError("fast client %s unexpected region %s" % (tag, loc))
        pc = int(loc.split("$", 1)[1], 16)
        placed = False
        for name, a, b in FAST_CLIENT_RANGES:
            if labels[a] <= pc < labels[b]:
                sums[name] += int(s["cycles"])
                placed = True
                break
        if not placed:
            other += int(s["cycles"])
    if other != 0:
        raise RuntimeError("fast client %s: %d cycles outside segments" %
                           (tag, other))
    if sum(sums.values()) != total:
        raise RuntimeError("fast client %s component sum mismatch" % tag)
    return {
        "total": total,
        "cycles_per_byte": round(total / n, 3) if n else None,
        "components": sums,
        "payload_transfer": sums["mailbox"] + sums["fifo_in"],
        "completion_polling": sums["polling"],
        "result_retrieval": sums["result_regs"] + sums["result_fifo"],
        "result": got_res.hex(),
        "result_len": result_len,
    }

# --- native 65C02 baselines (verified byte-exact in a2emu65) ----------------
def build_crc32_native(work):
    w = work / "native-crc32"
    w.mkdir(parents=True, exist_ok=True)
    t0 = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
        t0.append(c)
    tables = []
    for k in range(4):
        tables.append("        .byte " + ",".join(
            "$%02X" % ((c >> (8 * k)) & 0xFF) for c in t0))
    asm = r"""
        .setcpu "65C02"
        .segment "TABLES"
%s
        .segment "CODE"
        .export start, done
ptr     = $12
cnt_hi  = $14
cnt_tail= $15
c32     = $16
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
""" % "\n".join(tables)
    (w / "crc32.s").write_text(asm)
    (w / "crc32.cfg").write_text(
        "MEMORY {\n"
        "    T: start = $0800, size = $0400, fill = yes, fillval = $00;\n"
        "    C: start = $0C00, size = $1300, fill = yes, fillval = $00;\n"
        "}\n"
        "SEGMENTS {\n"
        "    TABLES: load = T, type = ro;\n"
        "    CODE:   load = C, type = ro;\n"
        "}\n")
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "crc32.o",
         w / "crc32.s"])
    run([CC65 / "ld65", "-C", w / "crc32.cfg", "-o", w / "crc32.bin",
         "-Ln", w / "crc32.lbl", w / "crc32.o"])
    lbl = (w / "crc32.lbl").read_text()
    return (w / "crc32.bin", parse_lbl(lbl, "start"),
            parse_lbl(lbl, "done"))


def build_adler32_native(work):
    w = work / "native-adler32"
    w.mkdir(parents=True, exist_ok=True)
    asm = r"""
        .setcpu "65C02"
        .segment "CODE"
ptr = $12
a0  = $30
a1  = $31
b0  = $32
b1  = $33
        .export start, done
start:
        LDA #$00
        STA ptr
        LDA #$20
        STA ptr+1
        LDA #$01
        STA a0
        STZ a1
        STZ b0
        STZ b1
        LDA $10
        ORA $11
        BEQ finish
        LDY #$00
loop:
        LDA (ptr),Y
        CLC
        ADC a0
        STA a0
        LDA a1
        ADC #$00
        STA a1
        BCC a_check
        CLC
        LDA a0
        ADC #15
        STA a0
        LDA a1
        ADC #$00
        STA a1
        JMP a_done
a_check:
        LDA a0
        SEC
        SBC #$F1
        TAX
        LDA a1
        SBC #$FF
        BCC a_done
        STX a0
        STA a1
a_done:
        CLC
        LDA b0
        ADC a0
        STA b0
        LDA b1
        ADC a1
        STA b1
        BCC b_check
        CLC
        LDA b0
        ADC #15
        STA b0
        LDA b1
        ADC #$00
        STA b1
        JMP b_done
b_check:
        LDA b0
        SEC
        SBC #$F1
        TAX
        LDA b1
        SBC #$FF
        BCC b_done
        STX b0
        STA b1
b_done:
        LDA $10
        BNE dec_lo
        DEC $11
dec_lo:
        DEC $10
        LDA $10
        ORA $11
        BEQ finish
        INY
        BNE loop
        INC ptr+1
        JMP loop
finish:
        LDA a0
        STA $20
        LDA a1
        STA $21
        LDA b0
        STA $22
        LDA b1
        STA $23
done:   JMP done
"""
    (w / "adler32.s").write_text(asm)
    (w / "adler32.cfg").write_text(
        "MEMORY { C: start = $0C00, size = $1300, fill = yes, fillval = $00; }\n"
        "SEGMENTS { CODE: load = C, type = ro; }\n")
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "adler32.o",
         w / "adler32.s"])
    run([CC65 / "ld65", "-C", w / "adler32.cfg", "-o", w / "adler32.bin",
         "-Ln", w / "adler32.lbl", w / "adler32.o"])
    lbl = (w / "adler32.lbl").read_text()
    return (w / "adler32.bin", parse_lbl(lbl, "start"),
            parse_lbl(lbl, "done"))


def build_rle_native(work):
    w = work / "native-rle"
    w.mkdir(parents=True, exist_ok=True)
    asm = r"""
        .setcpu "65C02"
        .segment "CODE"
src = $12
dst = $14
end = $16
cur = $30
runlen = $31
tmp = $32
        .export start, done
start:
        LDA #$00
        STA src
        LDA #$20
        STA src+1
        LDA #$00
        STA dst
        LDA #$60
        STA dst+1
        LDA $10
        STA end
        LDA $11
        CLC
        ADC #$20
        STA end+1
        LDA $10
        ORA $11
        BEQ finish
next_run:
        LDY #$00
        LDA (src),Y
        STA cur
        LDA #$01
        STA runlen
run_check:
        LDA runlen
        CMP #255
        BCS run_done
        LDA src
        CLC
        ADC runlen
        STA tmp
        LDA src+1
        ADC #$00
        STA tmp+1
        LDA tmp
        CMP end
        LDA tmp+1
        SBC end+1
        BCS run_done
        LDY runlen
        LDA (src),Y
        CMP cur
        BNE run_done
        INC runlen
        JMP run_check
run_done:
        LDY #$00
        LDA runlen
        STA (dst),Y
        INY
        LDA cur
        STA (dst),Y
        LDA dst
        CLC
        ADC #$02
        STA dst
        LDA dst+1
        ADC #$00
        STA dst+1
        LDA src
        CLC
        ADC runlen
        STA src
        LDA src+1
        ADC #$00
        STA src+1
        LDA src
        CMP end
        LDA src+1
        SBC end+1
        BCC next_run
finish:
        LDA dst
        SEC
        SBC #$00
        STA $20
        LDA dst+1
        SBC #$60
        STA $21
        STZ $22
        STZ $23
done:   JMP done
"""
    (w / "rle.s").write_text(asm)
    (w / "rle.cfg").write_text(
        "MEMORY { C: start = $0C00, size = $1300, fill = yes, fillval = $00; }\n"
        "SEGMENTS { CODE: load = C, type = ro; }\n")
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "rle.o", w / "rle.s"])
    run([CC65 / "ld65", "-C", w / "rle.cfg", "-o", w / "rle.bin",
         "-Ln", w / "rle.lbl", w / "rle.o"])
    lbl = (w / "rle.lbl").read_text()
    return (w / "rle.bin", parse_lbl(lbl, "start"),
            parse_lbl(lbl, "done"))


# Embedded A2-2759 SHA-256 generator (unrolled 65C02 compression routine).
PTR, NBLK, V, T1, T2, RA, RB, RC, S, H = 0x00, 0x02, 0x10, 0x30, 0x34, 0x38, 0x3C, 0x40, 0x44, 0x50
WB, KB = 0x5000, 0x5100

out = []


def e(s):
    out.append('        ' + s)


def zp(a):
    return [f'${a + i:02X}' for i in range(4)]


def plane(base, off):
    return [f'${base + 64 * i + off:04X},x' for i in range(4)]


def vreg(i):
    return V + 4 * (i % 8)


def rot_into(dst, src, n, shift=False):
    """dst(zp) = ROTR(src, n) or SHR(src, n)."""
    q, r = divmod(n, 8)
    left = not shift and r > 4
    if left:
        q, r = q + 1, 8 - r
    for i in range(4):
        k = i + q
        if shift and k >= 4:
            e('stz ' + zp(dst)[i])
        else:
            e(f'lda {src[k % 4]}')
            e('sta ' + zp(dst)[i])
    d = zp(dst)
    for _ in range(r):
        if shift:
            e(f'lsr {d[3]}'); e(f'ror {d[2]}'); e(f'ror {d[1]}'); e(f'ror {d[0]}')
        elif left:
            e(f'lda {d[3]}'); e('asl a'); e(f'rol {d[0]}'); e(f'rol {d[1]}'); e(f'rol {d[2]}'); e(f'rol {d[3]}')
        else:
            e(f'lda {d[0]}'); e('lsr a'); e(f'ror {d[3]}'); e(f'ror {d[2]}'); e(f'ror {d[1]}'); e(f'ror {d[0]}')


def sigma(dst, src, terms):
    """dst = XOR of terms over src; each term ('r'|'s', n). Pure byte
    rotations are folded straight into the XOR as permuted operands."""
    ops = []
    for t, (kind, n) in zip((RA, RB, RC), terms):
        if kind == 'r' and n % 8 == 0:
            q = n // 8
            ops.append([src[(i + q) % 4] for i in range(4)])
        else:
            rot_into(t, src, n, shift=(kind == 's'))
            ops.append(zp(t))
    for i in range(4):
        e(f'lda {ops[0][i]}')
        for o in ops[1:]:
            e(f'eor {o[i]}')
        e(f'sta {zp(dst)[i]}')


def add_into(dst, src):
    e('clc')
    for i in range(4):
        e(f'lda {zp(dst)[i]}'); e(f'adc {src[i]}'); e(f'sta {zp(dst)[i]}')


def schedule_body():
    # S = sigma0(W[t-15]); T2 = sigma1(W[t-2]); W[t] = S + W[t-7] + T2 + W[t-16]
    w15 = plane(WB, -15)
    for i in range(4):
        e(f'lda {w15[i]}'); e(f'sta {zp(S)[i]}')
    sigma(T1, zp(S), [('r', 7), ('r', 18), ('s', 3)])
    w2 = plane(WB, -2)
    for i in range(4):
        e(f'lda {w2[i]}'); e(f'sta {zp(S)[i]}')
    sigma(T2, zp(S), [('r', 17), ('r', 19), ('s', 10)])
    w7, w16, w0 = plane(WB, -7), plane(WB, -16), plane(WB, 0)
    e('clc')
    for i in range(4):
        e(f'lda {zp(T1)[i]}'); e(f'adc {zp(T2)[i]}'); e(f'sta {zp(T1)[i]}')
    e('clc')
    for i in range(4):
        e(f'lda {zp(T1)[i]}'); e(f'adc {w7[i]}'); e(f'sta {zp(T1)[i]}')
    e('clc')
    for i in range(4):
        e(f'lda {zp(T1)[i]}'); e(f'adc {w16[i]}'); e(f'sta {w0[i]}')


def round_body(j):
    a, b, c, d, ee, f, g, h = (vreg(k - j) for k in range(8))
    # T1 = h + S1(e) + Ch(e,f,g) + K[t] + W[t]
    sigma(T1, zp(ee), [('r', 6), ('r', 11), ('r', 25)])
    for i in range(4):  # ch = g ^ (e & (f ^ g)) into S
        e(f'lda {zp(f)[i]}'); e(f'eor {zp(g)[i]}'); e(f'and {zp(ee)[i]}'); e(f'eor {zp(g)[i]}')
        e(f'sta {zp(S)[i]}')
    add_into(T1, zp(S))
    add_into(T1, zp(h))
    add_into(T1, plane(KB, j))
    add_into(T1, plane(WB, j))
    # T2 = S0(a) + Maj(a,b,c)
    sigma(T2, zp(a), [('r', 2), ('r', 13), ('r', 22)])
    for i in range(4):  # maj = (a & b) | (c & (a | b)) into S
        e(f'lda {zp(a)[i]}'); e(f'ora {zp(b)[i]}'); e(f'and {zp(c)[i]}'); e(f'sta {zp(S)[i]}')
        e(f'lda {zp(a)[i]}'); e(f'and {zp(b)[i]}'); e(f'ora {zp(S)[i]}'); e(f'sta {zp(S)[i]}')
    add_into(T2, zp(S))
    # new e lives in d's slot, new a in h's slot
    add_into(d, zp(T1))
    e('clc')
    for i in range(4):
        e(f'lda {zp(T1)[i]}'); e(f'adc {zp(T2)[i]}'); e(f'sta {zp(h)[i]}')


def sha256_asm():
    out.clear()
    p = out.append
    p('; GENERATED by bench/wpu-app/gen_sha256.py (A2-2759) -- do not edit.')
    p('; 65C02 SHA-256 compression over NBLK pre-padded 64-byte blocks.')
    p('        .setcpu "65C02"')
    p('        .segment "CODE"')
    p(f'NBLKL = ${NBLK:02X}')
    p(f'NBLKH = ${NBLK + 1:02X}')
    p('start:  lda NBLKL')
    p('        ora NBLKH')
    p('        bne block')
    p('        brk')
    p('block:')
    for i in range(32):
        e(f'lda ${H + i:02X}'); e(f'sta ${V + i:02X}')
    for t in range(16):  # big-endian message words -> LE planes
        for i in range(4):
            e(f'ldy #{4 * t + 3 - i}'); e(f'lda (${PTR:02X}),y'); e(f'sta ${WB + 64 * i + t:04X}')
    e('ldx #16')
    p('sched:')
    schedule_body()
    e('inx'); e('cpx #64'); e('beq rounds0'); e('jmp sched')
    p('rounds0:')
    e('ldx #0')
    p('rounds:')
    for j in range(8):
        round_body(j)
    e('txa'); e('clc'); e('adc #8'); e('tax'); e('cpx #64'); e('beq final'); e('jmp rounds')
    p('final:')
    for w in range(8):
        add_into(H + 4 * w, zp(V + 4 * w))
    e('clc'); e(f'lda ${PTR:02X}'); e('adc #64'); e(f'sta ${PTR:02X}')
    e('bcc :+'); e(f'inc ${PTR + 1:02X}')
    p(':       lda NBLKL')
    e('bne :+'); e('dec NBLKH')
    p(':       dec NBLKL')
    e('lda NBLKL'); e('ora NBLKH'); e('beq done'); e('jmp block')
    p('done:   brk')
    return '\n'.join(out) + '\n'


SHA_K = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2]
SHA_IV = [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19]


def build_sha256_native(work):
    w = work / "native-sha256"
    w.mkdir(parents=True, exist_ok=True)
    src = w / "sha256_native.s"
    src.write_text(sha256_asm())
    cfg = w / "sha256.cfg"
    cfg.write_text("MEMORY { RAM: start = $1000, size = $4000, "
                   "file = %O; }\n"
                   "SEGMENTS { CODE: load = RAM, type = ro; }\n")
    run([CC65 / "ca65", "--cpu", "65C02", "-o", w / "sha256.o", src])
    run([CC65 / "ld65", "-C", cfg, "-o", w / "sha256.bin",
         "-Ln", w / "sha256.lbl", w / "sha256.o"])
    kplanes = bytearray()
    for i in range(4):
        for k in SHA_K:
            kplanes.append((k >> (8 * i)) & 0xFF)
    (w / "kplanes.bin").write_bytes(kplanes)
    return w / "sha256.bin", w / "kplanes.bin"


def sha256_pad(data):
    out = bytearray(data)
    out.append(0x80)
    out += b"\x00" * ((56 - (len(out) % 64)) % 64)
    out += struct.pack(">Q", len(data) * 8)
    return bytes(out)


def emu_profile(a2emu, work, tag, cmd):
    w = work / ("emu-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    prof = w / "profile.json"
    out = run([a2emu] + cmd + ["--profile", str(prof)], timeout=300)
    p = json.loads(prof.read_text())
    total = int(p["cycles"])
    if sum(int(s["cycles"]) for s in p["samples"]) != total:
        raise RuntimeError("profile %s sum mismatch" % tag)
    return total, out


def measure_native_crc32(a2emu, driver, start, done, work, tag, data):
    w = work / ("nat-crc-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    (w / "in.bin").write_bytes(data)
    (w / "par.bin").write_bytes(bytes((len(data) & 0xFF, (len(data) >> 8) & 0xFF)))
    cmd = [
           "--load", "main:0x800:%s" % driver,
           "--load", "main:0x10:%s" % (w / "par.bin"),
           "--load", "main:0x2000:%s" % (w / "in.bin"),
           "--pc", "0x%x" % start,
           "--halt-pc", "0x%x" % done,
           "--max-cycles", "200000000",
           "--dump", "main:0x20:4"]
    total, out = emu_profile(a2emu, work, "crc-" + tag, cmd)
    m = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", out, re.M)
    if not m:
        raise RuntimeError("crc native %s no result dump" % tag)
    got = bytes(int(x, 16) for x in m.group(1).split())
    want = struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF)
    if got != want:
        raise RuntimeError("crc native %s result %s != %s" %
                           (tag, got.hex(), want.hex()))
    return total


def measure_native_adler32(a2emu, driver, start, done, work, tag, data):
    w = work / ("nat-adler-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    (w / "in.bin").write_bytes(data)
    (w / "par.bin").write_bytes(bytes((len(data) & 0xFF, (len(data) >> 8) & 0xFF)))
    cmd = [
           "--load", "main:0xc00:%s" % driver,
           "--load", "main:0x10:%s" % (w / "par.bin"),
           "--load", "main:0x2000:%s" % (w / "in.bin"),
           "--pc", "0x%x" % start,
           "--halt-pc", "0x%x" % done,
           "--max-cycles", "200000000",
           "--dump", "main:0x20:4"]
    total, out = emu_profile(a2emu, work, "adler-" + tag, cmd)
    m = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", out, re.M)
    if not m:
        raise RuntimeError("adler native %s no result dump" % tag)
    got = bytes(int(x, 16) for x in m.group(1).split())
    want = struct.pack("<I", zlib.adler32(data) & 0xFFFFFFFF)
    if got != want:
        raise RuntimeError("adler native %s result %s != %s" %
                           (tag, got.hex(), want.hex()))
    return total


def measure_native_rle(a2emu, driver, start, done, work, tag, data,
                       verify_output=True):
    w = work / ("nat-rle-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    pairs = rle_pairs(data)
    (w / "in.bin").write_bytes(data)
    (w / "par.bin").write_bytes(bytes((len(data) & 0xFF, (len(data) >> 8) & 0xFF)))
    cmd = [
           "--load", "main:0xc00:%s" % driver,
           "--load", "main:0x10:%s" % (w / "par.bin"),
           "--load", "main:0x2000:%s" % (w / "in.bin"),
           "--pc", "0x%x" % start,
           "--halt-pc", "0x%x" % done,
           "--max-cycles", "200000000",
           "--dump", "main:0x20:4"]
    if verify_output and len(pairs) > 0:
        cmd += ["--dump", "main:0x6000:%d" % len(pairs)]
    total, out = emu_profile(a2emu, work, "rle-" + tag, cmd)
    m = re.search(r"^main:\$0020:((?: [0-9A-F]{2})+)$", out, re.M)
    if not m:
        raise RuntimeError("rle native %s no result dump" % tag)
    got = bytes(int(x, 16) for x in m.group(1).split())
    want = struct.pack("<I", len(pairs))
    if got != want:
        raise RuntimeError("rle native %s length %s != %s" %
                           (tag, got.hex(), want.hex()))
    if verify_output and len(pairs) > 0:
        mo = re.search(r"^main:\$6000:((?: [0-9A-F]{2})+)$", out, re.M)
        if not mo:
            raise RuntimeError("rle native %s no output dump" % tag)
        gotout = bytes(int(x, 16) for x in mo.group(1).split())
        if gotout != pairs:
            raise RuntimeError("rle native %s output mismatch" % tag)
    return total


def measure_native_sha256(a2emu, binary, kplanes, work, tag, data,
                          verify=True):
    w = work / ("nat-sha-" + tag)
    w.mkdir(parents=True, exist_ok=True)
    padded = sha256_pad(data)
    nblk = len(padded) // 64
    if 0x6000 + len(padded) > 0xC000:
        raise RuntimeError("sha256 padded payload exceeds main-RAM window")
    (w / "msg.bin").write_bytes(padded)
    zp = bytearray(0x50)
    struct.pack_into("<HH", zp, 0, 0x6000, nblk)
    zp += b"".join(struct.pack("<I", h) for h in SHA_IV)
    (w / "zp.bin").write_bytes(zp)
    cmd = [
           "--load", "main:0x1000:%s" % binary,
           "--load", "main:0x5100:%s" % kplanes,
           "--load", "main:0x6000:%s" % (w / "msg.bin"),
           "--load", "main:0x0000:%s" % (w / "zp.bin"),
           "--pc", "0x1000",
           "--max-cycles", "400000000",
           "--dump", "main:0x50:32"]
    total, out = emu_profile(a2emu, work, "sha-" + tag, cmd)
    if "HALT=BRK" not in out:
        raise RuntimeError("sha native %s did not halt on BRK" % tag)
    m = re.search(r"^main:\$0050:((?: [0-9A-F]{2})+)$", out, re.M)
    if not m:
        raise RuntimeError("sha native %s no digest dump" % tag)
    raw = bytes(int(x, 16) for x in m.group(1).split())
    got = b"".join(struct.pack(">I", struct.unpack_from("<I", raw, i)[0])
                   for i in range(0, 32, 4))
    want = hashlib.sha256(data).digest()
    if verify and got != want:
        raise RuntimeError("sha native %s digest %s != %s" %
                           (tag, got.hex(), want.hex()))
    return total, nblk

# --- old framed client model: exact load/exec frame sequences --------------
class SeqCounter:
    def __init__(self):
        self.seq = 0

    def next(self):
        self.seq = (self.seq + 1) & 0xFF
        if self.seq == 0:
            self.seq = 1
        return self.seq


def frame_pair(ftype, payload, rsp_payload, seq, data_bytes):
    req = encode_frame(ftype, seq, payload, 0)
    rsp = encode_frame(ftype | RSP, seq, rsp_payload, 0)
    return (req, rsp, data_bytes)


def load_frames(image):
    mod_id, _ = parse_module_header(image)
    seq = SeqCounter()
    fr = [frame_pair(BR_LOAD_BEGIN,
                     struct.pack("<IH", mod_id, len(image)), b"",
                     seq.next(), 0)]
    off = 0
    idx = 0
    while off < len(image):
        part = image[off:off + CHUNK]
        fr.append(frame_pair(BR_LOAD_CHUNK,
                             struct.pack("<H", off) + part, b"",
                             seq.next(), len(part)))
        off += len(part)
        idx += 1
    fr.append(frame_pair(BR_LOAD_END, b"", b"", seq.next(), 0))
    return fr


def exec_frames(workload, data):
    """Exact old framed-client request/response frame sequence for one job.

    crc32/adler32 request raw (prefix for adler32); rle runs the staged
    out_len path with EXEC_READ drain; sha256 models the A2-2759 mock module
    (0x53) returning a 32-byte digest inline in EXEC_END.
    """
    seq = SeqCounter()
    if workload == "crc32":
        mod_id, payload, max_out = MOD_CRC, data, 0
        pairbytes = None
        endrsp = struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF)
    elif workload == "adler32":
        mod_id, max_out = MOD_ADLER, 0
        payload = struct.pack("<I", len(data)) + data
        pairbytes = None
        endrsp = struct.pack("<I", adler32(data) & 0xFFFFFFFF)
    elif workload == "rle":
        mod_id, max_out = MOD_RLE_C, 4096
        payload = struct.pack("<I", len(data)) + data
        pairbytes = rle_pairs(data)
        endrsp = struct.pack("<IH", len(pairbytes) & 0xFFFFFFFF,
                             len(pairbytes) & 0xFFFF)
    elif workload == "sha256":
        mod_id, payload, max_out = MOD_SHA, data, 0
        pairbytes = None
        endrsp = hashlib.sha256(data).digest()
    else:
        raise RuntimeError("unknown workload " + workload)
    fr = [frame_pair(BR_EXEC_BEGIN,
                     struct.pack("<IHH", mod_id, len(payload), max_out), b"",
                     seq.next(), 0)]
    off = 0
    idx = 0
    while off < len(payload):
        part = payload[off:off + CHUNK]
        fr.append(frame_pair(BR_EXEC_CHUNK,
                             struct.pack("<H", off) + part, b"",
                             seq.next(), len(part)))
        off += len(part)
        idx += 1
    fr.append(frame_pair(BR_EXEC_END, b"", endrsp, seq.next(), 0))
    if workload == "rle":
        off = 0
        ridx = 0
        while off < len(pairbytes):
            n = min(READ_CHUNK, len(pairbytes) - off)
            req_pl = struct.pack("<HH", off, n)
            rsp_pl = struct.pack("<H", off) + pairbytes[off:off + n]
            fr.append(frame_pair(BR_EXEC_READ, req_pl, rsp_pl,
                                 seq.next(), 0))
            off += n
            ridx += 1
    return fr


def frame_breakdown(frames, base_fixed):
    """Aggregate the five-component transport view for a frame sequence."""
    raw = {"tx": 0, "req_crc": 0, "rx": 0, "rsp_crc": 0,
           "copy": 0, "fixed": 0}
    total = 0
    req_bytes = 0
    rsp_bytes = 0
    for req, rsp, db in frames:
        p = guest_frame_parts(req, rsp, db, base_fixed)
        for k in raw:
            raw[k] += p[k]
        total += sum(p.values())
        req_bytes += len(req)
        rsp_bytes += len(rsp)
    payload_transfer = raw["tx"] + raw["req_crc"] + raw["copy"] + raw["fixed"]
    completion_polling = 0  # A2-3558 model excludes wait/TXFREE (optimistic)
    result_retrieval = raw["rx"] + raw["rsp_crc"]
    if payload_transfer + completion_polling + result_retrieval != total:
        raise RuntimeError("old framed component accounting mismatch")
    return {
        "total": total,
        "frames": len(frames),
        "req_wire_bytes": req_bytes,
        "rsp_wire_bytes": rsp_bytes,
        "payload_transfer": payload_transfer,
        "completion_polling": completion_polling,
        "result_retrieval": result_retrieval,
        "raw_frame_parts": raw,
        "completion_polling_note": (
            "old framed model excludes response-wait polling/TXFREE stalls "
            "(optimistic for old path, per A2-3558)"),
    }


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


# --- fast data-plane replay corpora (PTY twin + mock SHA-256) --------------
def fast_sha_mock_image():
    """A2-2759 512-byte mock SHA-256 module image (module id 0x53)."""
    code_len = 512 - 48
    code = bytes((i * 29 + 7) & 0xFF for i in range(code_len))
    hdr = bytearray(48)
    hdr[0:4] = b"WPU1"
    struct.pack_into("<HH", hdr, 4, 1, 48)
    struct.pack_into("<I", hdr, 8, MOD_SHA)
    struct.pack_into("<H", hdr, 12, code_len)
    struct.pack_into("<I", hdr, 16, 4096)   # mem_ceiling
    struct.pack_into("<I", hdr, 20, 8)      # stack_ceiling
    struct.pack_into("<I", hdr, 24, 100000) # fuel
    struct.pack_into("<I", hdr, 28, 0)      # caps
    struct.pack_into("<I", hdr, 32, 0)      # entry
    struct.pack_into("<I", hdr, 36, zlib.crc32(code) & 0xFFFFFFFF)
    struct.pack_into("<I", hdr, 40, 0)      # imports
    return bytes(hdr) + code


class FastCorpusBuilder:
    def __init__(self, name):
        self.name = name
        self.steps = []
        self.names = set()

    def add(self, name, op, **kw):
        if name in self.names:
            raise RuntimeError("duplicate fast step " + name)
        self.names.add(name)
        self.steps.append({"name": name, "op": op, **kw})

    def reg(self, name, off, val):
        self.add(name, "write_reg", offset=off, value=val)

    def expect_reg(self, name, off, val):
        self.add(name, "read_reg", offset=off, expect_value=val)

    def load(self, name, mod_id, image):
        self.add(name, "load", module_id=mod_id, image_hex=image.hex())

    def unload(self, name, mod_id):
        self.add(name, "unload", module_id=mod_id)

    def reset(self, name):
        self.add(name, "reset")

    def reset_all(self, name):
        self.add(name, "reset_all")

    def mailbox(self, prefix, mod_id, n):
        for i in range(4):
            self.reg("%s-mod%d" % (prefix, i), 8 + i,
                     (mod_id >> (8 * i)) & 0xFF)
        for i in range(2):
            self.reg("%s-len%d" % (prefix, i), 6 + i, (n >> (8 * i)) & 0xFF)

    def job(self, prefix, mod_id, data, result_seed, result_out=b""):
        self.mailbox(prefix, mod_id, len(data))
        self.add(prefix + "-fifo-in", "fifo_write",
                 data_hex=data.hex())
        self.reg(prefix + "-start", 5, 0x80)
        self.expect_reg(prefix + "-status", 4, 0x80)
        res = struct.pack("<I", result_seed & 0xFFFFFFFF)
        for i, b in enumerate(res):
            self.expect_reg("%s-res%d" % (prefix, i), 12 + i, b)
        if result_out:
            self.add(prefix + "-fifo-out", "fifo_read",
                     length=len(result_out), expect_hex=result_out.hex())

    def json_obj(self):
        return {"name": self.name, "steps": self.steps}


def build_pty_fast_corpus(images):
    b = FastCorpusBuilder("a2-3585-fast-pty")
    b.reset("start-reset")
    b.reset_all("start-reset-all")
    b.expect_reg("id0", 0, 0x57)
    b.expect_reg("id1", 1, 0x46)
    b.expect_reg("abilo", 2, 0x01)
    b.expect_reg("abihi", 3, 0x00)
    # Error path: START without a loaded module -> ERR|NO_MODULE (0x21).
    b.mailbox("nomod", MOD_CRC, 0)
    b.reg("nomod-start", 5, 0x80)
    b.expect_reg("nomod-status", 4, 0x21)
    b.reset("nomod-reset")

    # CRC-32 over representative sizes (module + bridge allow up to 4096 B).
    b.load("load-crc", MOD_CRC, images["crc32"])
    # Length mismatch -> ERR|LENGTH (0x22), FIFO consumed/cleared by reset.
    b.add("crc-badlen-in", "fifo_write", data_hex="aa")
    b.mailbox("crc-badlen", MOD_CRC, 2)
    b.reg("crc-badlen-start", 5, 0x80)
    b.expect_reg("crc-badlen-status", 4, 0x22)
    b.reset("crc-badlen-reset")
    for n in (64, 256, 512, 1024, 4096):
        data = fixture_data(n)[:n]
        res, _ = workload_ref("crc32", data)
        b.job("crc%d" % n, MOD_CRC, data, res)
    # Unloaded module -> ERR|NO_MODULE.
    b.unload("unload-crc", MOD_CRC)
    b.mailbox("gone", MOD_CRC, 0)
    b.reg("gone-start", 5, 0x80)
    b.expect_reg("gone-status", 4, 0x21)
    b.reset("gone-reset")

    # Adler-32: adler32.wpuasm checks len<=1024 but its three u32 scratch
    # slots start at mem[1024], so the 4-byte length prefix makes 1024-byte
    # payloads overlap scratch.  Existing firmware is unchanged (never
    # flashed); keep the HIL replay inside the scratch-safe <=1020 B range.
    b.load("load-adler", MOD_ADLER, images["adler32"])
    for n in (64, 256, 512, 1000):
        data = fixture_data(n)[:n]
        res, _ = workload_ref("adler32", data)
        b.job("adler%d" % n, MOD_ADLER, data, res)
    b.unload("unload-adler", MOD_ADLER)

    # RLE compress (module limit <= 4092 B payload).
    b.load("load-rle-c", MOD_RLE_C, images["rle_compress"])
    for n in (64, 256, 512, 1024, 4000):
        data = fixture_data(n)[:n]
        pairs = rle_pairs(data)
        res, _ = workload_ref("rle", data)
        b.job("rlec%d" % n, MOD_RLE_C, data, res, pairs)
    # RLE decompress round-trip of the same pairs.
    b.load("load-rle-d", MOD_RLE_D, images["rle_decompress"])
    for n in (64, 512, 1024, 4000):
        data = fixture_data(n)[:n]
        pairs = rle_pairs(data)
        b.job("rled%d" % n, MOD_RLE_D, pairs, len(data), data)
    b.unload("unload-rle-d", MOD_RLE_D)
    b.unload("unload-rle-c", MOD_RLE_C)
    b.reset("end-reset")
    b.reset_all("end-reset-all")
    return b


def build_mock_sha_corpus():
    img = fast_sha_mock_image()
    b = FastCorpusBuilder("a2-3585-fast-mock-sha")
    b.reset("start-reset")
    b.reset_all("start-reset-all")
    b.expect_reg("id0", 0, 0x57)
    b.expect_reg("id1", 1, 0x46)
    b.load("load-sha", MOD_SHA, img)
    for n in (64, 256, 512, 1024, 4096):
        data = fixture_data(n)[:n]
        dig = hashlib.sha256(data).digest()
        res = struct.unpack_from("<I", dig, 0)[0]
        b.job("sha%d" % n, MOD_SHA, data, res, dig)
    b.unload("unload-sha", MOD_SHA)
    b.reset("end-reset")
    b.reset_all("end-reset-all")
    return b


def normalize_fast_replay(out):
    return re.sub(r"elapsed_ms=\d+", "elapsed_ms=X", out).strip()


def parse_fast_replay(out):
    replay = ""
    steps = []
    for ln in out.splitlines():
        if ln.startswith("FASTREPLAY "):
            replay = ln
        elif ln.startswith("FASTSTEP "):
            steps.append(ln)
    return replay, steps


def run_fast_replay_pty(a2wpuhil, daemon, corpus_path, trace_path,
                        asan=False):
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
               "-timeout", "2s", "-fast-replay", corpus_path]
        if trace_path:
            cmd += ["-trace", trace_path]
        out = run(cmd, env=env, timeout=240)
        if "RESULT PASS" not in out:
            raise RuntimeError("a2wpuhil fast PTY replay failed:\n" +
                               out[-4000:])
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
    replay, steps = parse_fast_replay(out)
    return {
        "replay": replay,
        "steps": len(steps),
        "stats": stats,
        "normalized": normalize_fast_replay(out),
        "trace_sha256": sha256_bytes(Path(trace_path).read_bytes())
        if trace_path else None,
    }


def run_fast_replay_mock(a2wpuhil, corpus_path, trace_path=None):
    cmd = [a2wpuhil, "-mock", "-fast-replay", corpus_path]
    if trace_path:
        cmd += ["-trace", trace_path]
    out = run(cmd, timeout=180)
    if "RESULT PASS" not in out:
        raise RuntimeError("a2wpuhil fast mock replay failed:\n" +
                           out[-4000:])
    replay, steps = parse_fast_replay(out)
    return {
        "replay": replay,
        "steps": len(steps),
        "normalized": normalize_fast_replay(out),
        "trace_sha256": sha256_bytes(Path(trace_path).read_bytes())
        if trace_path else None,
    }


def run_fast_replay_device(a2wpuhil, device, lock, corpus_path,
                           trace_path=None):
    cmd = [a2wpuhil, "-device", device, "-timeout", "2s",
           "-fast-replay", corpus_path]
    if lock:
        cmd += ["-lock", lock]
    if trace_path:
        cmd += ["-trace", trace_path]
    out = run(cmd, timeout=300)
    if "RESULT PASS" not in out:
        raise RuntimeError("a2wpuhil fast physical replay failed:\n" +
                           out[-4000:])
    replay, steps = parse_fast_replay(out)
    return {
        "replay": replay,
        "steps": len(steps),
        "normalized": normalize_fast_replay(out),
        "trace_sha256": sha256_bytes(Path(trace_path).read_bytes())
        if trace_path else None,
    }

# --- deterministic break-even search over integer byte payload sizes --------
class CostModel:
    """On-demand a2emu65 measurement cache for native/fast costs plus the
    deterministic old framed frame model."""

    def __init__(self, a2emu, work, fastbin, fastlabels, drivers,
                 base_fixed, native_cache, fast_cache, old_cache):
        self.a2emu = a2emu
        self.work = work
        self.fastbin = fastbin
        self.fastlabels = fastlabels
        self.drivers = drivers
        self.base_fixed = base_fixed
        self.native_cache = dict(native_cache)
        self.fast_cache = dict(fast_cache)
        self.old_cache = dict(old_cache)
        self.old_meta = {}
        self.native_queries = 0
        self.fast_queries = 0
        self.old_queries = 0

    def native(self, wl, n):
        key = (wl, n)
        if key in self.native_cache:
            return self.native_cache[key]
        data = fixture_data(n)
        tag = "search-%s-%d" % (wl, n)
        if wl == "crc32":
            c = measure_native_crc32(self.a2emu, *self.drivers["crc32"],
                                     self.work, tag, data)
        elif wl == "adler32":
            c = measure_native_adler32(self.a2emu, *self.drivers["adler32"],
                                       self.work, tag, data)
        elif wl == "rle":
            c = measure_native_rle(self.a2emu, *self.drivers["rle"],
                                   self.work, tag, data,
                                   verify_output=False)
        elif wl == "sha256":
            c, _ = measure_native_sha256(
                self.a2emu, self.drivers["sha256"][0],
                self.drivers["sha256"][1], self.work, tag, data,
                verify=True)
        else:
            raise RuntimeError("unknown workload " + wl)
        self.native_queries += 1
        self.native_cache[key] = c
        return c

    def fast(self, wl, n):
        data = fixture_data(n)
        seed, r = workload_ref(wl, data)
        mod = {"crc32": MOD_CRC, "adler32": MOD_ADLER,
               "rle": MOD_RLE_C, "sha256": MOD_SHA}[wl]
        key = (n, r)
        if key not in self.fast_cache:
            m = fast_client_measure(
                self.a2emu, self.fastbin, self.fastlabels, self.work,
                "search-%s-%d" % (wl, n), mod, data, r, seed)
            self.fast_queries += 1
            self.fast_cache[key] = m["total"]
        return self.fast_cache[key]

    def old(self, wl, n):
        key = (wl, n)
        if key not in self.old_cache:
            data = fixture_data(n)
            fr = exec_frames(wl, data)
            b = frame_breakdown(fr, self.base_fixed)
            self.old_queries += 1
            self.old_cache[key] = b["total"]
            self.old_meta[key] = b
        return self.old_cache[key]


def find_first_true(pred, maxn):
    """Exponential then binary search for the first integer n in [1,maxn]
    with pred(n), assuming predicate monotonic false -> true."""
    if not pred(maxn):
        return None
    if pred(1):
        return 1
    lo, hi = 1, 2
    while hi < maxn and not pred(hi):
        lo = hi
        hi = min(hi * 2, maxn)
    if hi == maxn:
        # pred(maxn) already established true
        if lo == maxn:
            return maxn
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        if pred(mid):
            hi = mid
        else:
            lo = mid
    return hi


def search_breakeven(wl, load_cycles, model, kind):
    """Exact integer byte crossovers for one workload/offload path.

    kind is 'fast' or 'old'.  Returns resident + cold N=1,4,16 entries.
    """
    def offcost(n):
        return model.fast(wl, n) if kind == "fast" else model.old(wl, n)

    conditions = {}
    for N in (1, 4, 16):
        conditions["cold_N%d" % N] = (N, True)
    conditions["resident"] = (1, False)

    out = {}
    for label, (N, cold) in conditions.items():
        if cold:
            def pred(n, N=N):
                return N * model.native(wl, n) >= N * offcost(n) + load_cycles
        else:
            def pred(n):
                return model.native(wl, n) >= offcost(n)
        # Check monotonic behavior on the six required measured sizes.
        vals = [pred(n) for n in SIZES]
        for i in range(len(vals) - 1):
            if vals[i] and not vals[i + 1]:
                raise RuntimeError("%s %s %s non-monotonic at %d/%d" %
                                   (wl, kind, label, SIZES[i], SIZES[i + 1]))
        n = find_first_true(pred, MAX_BREAKEVEN)
        entry = {"calls": N, "cold_load_included": cold}
        if n is None:
            nat = model.native(wl, MAX_BREAKEVEN)
            off = offcost(MAX_BREAKEVEN)
            total_off = N * off + (load_cycles if cold else 0)
            entry.update({
                "bytes": None,
                "status": "no_crossover_within_1..%d" % MAX_BREAKEVEN,
                "upper_bound_bytes": MAX_BREAKEVEN,
                "native_cycles_at_upper": nat,
                "offload_cycles_per_call_at_upper": off,
                "total_native_at_upper": N * nat,
                "total_offload_at_upper": total_off,
                "net_saved_at_upper": N * nat - total_off,
            })
        else:
            if not pred(n):
                raise RuntimeError("crossing predicate false at n=%d" % n)
            if n > 1 and pred(n - 1):
                raise RuntimeError("crossing not minimal at n=%d" % n)
            nat = model.native(wl, n)
            off = offcost(n)
            total_nat = N * nat
            total_off = N * off + (load_cycles if cold else 0)
            entry.update({
                "bytes": n,
                "status": "crossed",
                "native_cycles_at_n": nat,
                "offload_cycles_per_call_at_n": off,
                "total_native_at_n": total_nat,
                "total_offload_at_n": total_off,
                "net_saved_at_n": total_nat - total_off,
                "margin_cycles_at_n": total_nat - total_off,
            })
            if n > 1:
                natp = model.native(wl, n - 1)
                offp = offcost(n - 1)
                entry["previous_byte"] = {
                    "bytes": n - 1,
                    "native_cycles": natp,
                    "offload_cycles_per_call": offp,
                    "total_native": N * natp,
                    "total_offload": N * offp + (load_cycles if cold else 0),
                    "net_saved": N * natp -
                    (N * offp + (load_cycles if cold else 0)),
                }
        out[label] = entry
    return out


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
    if args.device and "ttyUSB" in args.device:
        raise RuntimeError("refusing /dev/ttyUSB* (bench serial console, never HIL)")
    a2emu = find_a2emu()
    work = (args.work or (ROOT / "build/a23585-wpu-fast-dataplane")).resolve()
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    # Host daemon, a2wpuhil binary, and workload modules.
    daemon, daemon_asan = build_daemon(work)
    a2wpuhil = build_a2wpuhil(work)
    images, module_info = build_modules(work, daemon)
    sha_img = fast_sha_mock_image()

    # Fast data-plane replay: real firmware stack in PTY twin (crc/adler/rle)
    # and a2wpuhil --mock for the SHA-256 mock module.
    pty_corpus = build_pty_fast_corpus(images)
    pty_corpus_path = work / "fast-pty-corpus.json"
    pty_corpus_path.write_text(
        json.dumps(pty_corpus.json_obj(), indent=1) + "\n")
    mock_corpus = build_mock_sha_corpus()
    mock_corpus_path = work / "fast-mock-sha-corpus.json"
    mock_corpus_path.write_text(
        json.dumps(mock_corpus.json_obj(), indent=1) + "\n")

    pty1 = run_fast_replay_pty(a2wpuhil, daemon, pty_corpus_path,
                               work / "fast-trace-pty1.txt")
    pty2 = run_fast_replay_pty(a2wpuhil, daemon, pty_corpus_path,
                               work / "fast-trace-pty2.txt")
    if pty1["normalized"] != pty2["normalized"]:
        raise RuntimeError("fast PTY replay not byte-deterministic")
    if pty1["trace_sha256"] != pty2["trace_sha256"]:
        raise RuntimeError("fast PTY register trace not deterministic")
    if not args.skip_asan:
        asan_res = run_fast_replay_pty(
            a2wpuhil, daemon_asan, pty_corpus_path,
            work / "fast-trace-pty-asan.txt", asan=True)
        if asan_res["normalized"] != pty1["normalized"]:
            raise RuntimeError("fast ASan replay differs from plain")
        if asan_res["trace_sha256"] != pty1["trace_sha256"]:
            raise RuntimeError("fast ASan trace differs from plain")
        asan_clean = True
    else:
        asan_res = None
        asan_clean = False

    mock1 = run_fast_replay_mock(a2wpuhil, mock_corpus_path,
                                 work / "fast-trace-mock1.txt")
    mock2 = run_fast_replay_mock(a2wpuhil, mock_corpus_path,
                                 work / "fast-trace-mock2.txt")
    if mock1["normalized"] != mock2["normalized"]:
        raise RuntimeError("fast mock SHA replay nondeterministic")
    if mock1["trace_sha256"] != mock2["trace_sha256"]:
        raise RuntimeError("fast mock SHA trace nondeterministic")

    physical = None
    if args.device:
        physical = run_fast_replay_device(
            a2wpuhil, args.device, args.lock, pty_corpus_path,
            work / "fast-trace-device.txt")
        if physical["normalized"] != pty1["normalized"]:
            raise RuntimeError("device fast replay differs from PTY twin")
        if physical["trace_sha256"] != pty1["trace_sha256"]:
            raise RuntimeError("device fast register trace differs from PTY")

    # Build emulator drivers and anchor the old framed-client model.
    fastbin, fastlabels = build_fast_client(work)
    drivers = {
        "crc32": build_crc32_native(work),
        "adler32": build_adler32_native(work),
        "rle": build_rle_native(work),
        "sha256": build_sha256_native(work),
    }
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
                        "measured_cycles": meas, "model_cycles": pred,
                        "error": err})
    if max_model_err > 2:
        raise RuntimeError("guest frame model anchor error %d" %
                           max_model_err)

    # Module residency load costs over the existing framed control plane.
    load_defs = {
        "crc32": ("crc32", images["crc32"]),
        "adler32": ("adler32", images["adler32"]),
        "rle": ("rle_compress", images["rle_compress"]),
        "sha256": ("sha256_mock", sha_img),
    }
    load_info = {}
    for wl, (mname, img) in load_defs.items():
        fr = load_frames(img)
        b = frame_breakdown(fr, base_fixed)
        b["module"] = mname
        b["module_id"] = "0x%08x" % parse_module_header(img)[0]
        b["image_bytes"] = len(img)
        load_info[wl] = b

    # Measure native and fast client cycles over the six required sizes.
    native_cache = {}
    fast_cache = {}
    old_cache = {}
    native_rows = {}
    fast_rows = {}
    old_rows = {}
    sha_blocks = {}
    for wl in WORKLOADS:
        for n in SIZES:
            data = fixture_data(n)
            tag = "%s-%d" % (wl, n)
            if wl == "crc32":
                c1 = measure_native_crc32(a2emu, *drivers["crc32"], work,
                                          tag + "-a", data)
                c2 = measure_native_crc32(a2emu, *drivers["crc32"], work,
                                          tag + "-b", data)
            elif wl == "adler32":
                c1 = measure_native_adler32(a2emu, *drivers["adler32"], work,
                                            tag + "-a", data)
                c2 = measure_native_adler32(a2emu, *drivers["adler32"], work,
                                            tag + "-b", data)
            elif wl == "rle":
                c1 = measure_native_rle(a2emu, *drivers["rle"], work,
                                        tag + "-a", data, verify_output=True)
                c2 = measure_native_rle(a2emu, *drivers["rle"], work,
                                        tag + "-b", data, verify_output=True)
            elif wl == "sha256":
                c1, blk1 = measure_native_sha256(
                    a2emu, drivers["sha256"][0], drivers["sha256"][1],
                    work, tag + "-a", data, verify=True)
                c2, blk2 = measure_native_sha256(
                    a2emu, drivers["sha256"][0], drivers["sha256"][1],
                    work, tag + "-b", data, verify=True)
                if blk1 != blk2:
                    raise RuntimeError("sha256 block count changed")
                sha_blocks[n] = blk1
            else:
                raise RuntimeError("unknown workload " + wl)
            if c1 != c2:
                raise RuntimeError("native %s not deterministic: %d != %d" %
                                   (tag, c1, c2))
            native_cache[(wl, n)] = c1
            native_rows[(wl, n)] = c1

            seed, result_len = workload_ref(wl, data)
            mod_id = {"crc32": MOD_CRC, "adler32": MOD_ADLER,
                      "rle": MOD_RLE_C, "sha256": MOD_SHA}[wl]
            f1 = fast_client_measure(
                a2emu, fastbin, fastlabels, work, "table-%s-a" % tag,
                mod_id, data, result_len, seed)
            f2 = fast_client_measure(
                a2emu, fastbin, fastlabels, work, "table-%s-b" % tag,
                mod_id, data, result_len, seed)
            if (f1["total"] != f2["total"] or
                    f1["components"] != f2["components"] or
                    f1["result"] != f2["result"]):
                raise RuntimeError("fast client %s not deterministic" % tag)
            fkey = (n, result_len)
            if fkey in fast_cache and fast_cache[fkey] != f1["total"]:
                raise RuntimeError("fast client cache mismatch at %s" % tag)
            fast_cache[fkey] = f1["total"]
            fast_rows[(wl, n)] = f1

            fr = exec_frames(wl, data)
            old = frame_breakdown(fr, base_fixed)
            old_cache[(wl, n)] = old["total"]
            old_rows[(wl, n)] = old

    # Full five-component table.
    workload_rows = []
    for wl in WORKLOADS:
        load_cycles = load_info[wl]["total"]
        for n in SIZES:
            nat = native_rows[(wl, n)]
            fast = fast_rows[(wl, n)]
            old = old_rows[(wl, n)]
            f_exec = fast["total"]
            o_exec = old["total"]
            fast_comp = {
                "native_baseline_cycles": nat,
                "native_cycles_per_byte": round(nat / n, 3),
                "payload_transfer_cycles": fast["payload_transfer"],
                "payload_transfer_subtasks": {
                    "register_mailbox_cycles": fast["components"]["mailbox"],
                    "burst_fifo_cycles": fast["components"]["fifo_in"],
                },
                "completion_polling_cycles": fast["completion_polling"],
                "result_retrieval_cycles": fast["result_retrieval"],
                "result_retrieval_subtasks": {
                    "result_regs_cycles": fast["components"]["result_regs"],
                    "result_fifo_cycles": fast["components"]["result_fifo"],
                },
                "result_bytes": fast["result_len"],
                "exec_cycles": f_exec,
                "cycles_per_byte": fast["cycles_per_byte"],
                "residency_load_cycles": load_cycles,
                "amortized_residency_cycles_per_call": {
                    "N1": load_cycles,
                    "N4": round(load_cycles / 4, 3),
                    "N16": round(load_cycles / 16, 3),
                    "resident": 0,
                },
                "cold_total_cycles": {
                    "N1": f_exec + load_cycles,
                    "N4": 4 * f_exec + load_cycles,
                    "N16": 16 * f_exec + load_cycles,
                },
                "net_saved_vs_native_cycles": {
                    "resident": nat - f_exec,
                    "cold_N1": nat - (f_exec + load_cycles),
                    "cold_N4": 4 * nat - (4 * f_exec + load_cycles),
                    "cold_N16": 16 * nat - (16 * f_exec + load_cycles),
                },
                "net_saved_vs_native_pct": {
                    "resident": round(100.0 * (nat - f_exec) / nat, 3),
                    "cold_N1": round(100.0 * (nat - (f_exec + load_cycles)) /
                                     nat, 3),
                    "cold_N4": round(100.0 * (4 * nat -
                                              (4 * f_exec + load_cycles)) /
                                     (4 * nat), 3),
                    "cold_N16": round(100.0 * (16 * nat -
                                               (16 * f_exec + load_cycles)) /
                                      (16 * nat), 3),
                },
            }
            old_comp = {
                "native_baseline_cycles": nat,
                "native_cycles_per_byte": round(nat / n, 3),
                "payload_transfer_cycles": old["payload_transfer"],
                "completion_polling_cycles": old["completion_polling"],
                "result_retrieval_cycles": old["result_retrieval"],
                "exec_cycles": o_exec,
                "cycles_per_byte": round(o_exec / n, 3),
                "frames": old["frames"],
                "req_wire_bytes": old["req_wire_bytes"],
                "rsp_wire_bytes": old["rsp_wire_bytes"],
                "residency_load_cycles": load_cycles,
                "amortized_residency_cycles_per_call": {
                    "N1": load_cycles,
                    "N4": round(load_cycles / 4, 3),
                    "N16": round(load_cycles / 16, 3),
                    "resident": 0,
                },
                "cold_total_cycles": {
                    "N1": o_exec + load_cycles,
                    "N4": 4 * o_exec + load_cycles,
                    "N16": 16 * o_exec + load_cycles,
                },
                "net_saved_vs_native_cycles": {
                    "resident": nat - o_exec,
                    "cold_N1": nat - (o_exec + load_cycles),
                    "cold_N4": 4 * nat - (4 * o_exec + load_cycles),
                    "cold_N16": 16 * nat - (16 * o_exec + load_cycles),
                },
                "net_saved_vs_native_pct": {
                    "resident": round(100.0 * (nat - o_exec) / nat, 3),
                    "cold_N1": round(100.0 * (nat - (o_exec + load_cycles)) /
                                     nat, 3),
                    "cold_N4": round(100.0 * (4 * nat -
                                              (4 * o_exec + load_cycles)) /
                                     (4 * nat), 3),
                    "cold_N16": round(100.0 * (16 * nat -
                                               (16 * o_exec + load_cycles)) /
                                      (16 * nat), 3),
                },
                "component_note": old["completion_polling_note"],
            }
            workload_rows.append({
                "workload": wl,
                "bytes": n,
                "native_cycles": nat,
                "native_cycles_per_byte": round(nat / n, 3),
                "fast_plane": fast_comp,
                "old_framed": old_comp,
                "five_components": {
                    "a_native_baseline_cycles": nat,
                    "b_payload_transfer": {
                        "fast": fast["payload_transfer"],
                        "old": old["payload_transfer"],
                    },
                    "c_completion_polling": {
                        "fast": fast["completion_polling"],
                        "old": old["completion_polling"],
                    },
                    "d_result_retrieval": {
                        "fast": fast["result_retrieval"],
                        "old": old["result_retrieval"],
                    },
                    "e_residency_load_cycles": load_cycles,
                },
            })

    # Exact integer byte crossovers using on-demand a2emu65 measurements.
    model = CostModel(
        a2emu, work, fastbin, fastlabels, drivers, base_fixed,
        native_cache, fast_cache, old_cache)
    breakeven = {}
    for wl in WORKLOADS:
        load_cycles = load_info[wl]["total"]
        fast_be = search_breakeven(wl, load_cycles, model, "fast")
        old_be = search_breakeven(wl, load_cycles, model, "old")
        breakeven[wl] = {
            "workload": wl,
            "search_domain_bytes": [1, MAX_BREAKEVEN],
            "load_cycles": load_cycles,
            "fast_plane": fast_be,
            "old_framed": old_be,
        }
    search_stats = {
        "native_extra_measurements": model.native_queries,
        "fast_extra_measurements": model.fast_queries,
        "old_framed_extra_evaluations": model.old_queries,
        "native_cache_entries": len(model.native_cache),
        "fast_cache_entries": len(model.fast_cache),
        "old_cache_entries": len(model.old_cache),
        "upper_bound_note": (
            "Search domain is 1..16384 bytes; None means the offload path "
            "does not beat native at the 16384-byte upper bound (checked "
            "exactly, with predicate monotonicity validated on the six "
            "measured sizes and boundary n-1/n)."),
    }

    report = {
        "task": "A2-3585",
        "schema": "a2-3585-wpu-fast-dataplane-v1",
        "kind": "HOST" + (" + PHYSICAL" if physical else ""),
        "fixtures": {
            "payload": {
                "generator": "bytes((((i//8)*37+11)&0xff) for i in range(n))",
                "rle_run_length": 8,
                "sha256_16k": sha256_bytes(FIXTURE_MAX),
                "sizes": list(SIZES),
            },
        },
        "modules": module_info,
        "sha_mock_image": {
            "module_id": "0x%08x" % MOD_SHA,
            "size": len(sha_img),
            "sha256": sha256_bytes(sha_img),
        },
        "fast_plane_profile": {
            "id": "WF (0x57 0x46)",
            "abi": 1,
            "mailbox_window": "$C0n0-$C0nF (16 regs)",
            "burst_fifo_window": "$C5xx 256-byte alias page (offset 0x100..0x1FF)",
            "prototype_max_input_bytes": FAST_MAX_INPUT,
            "control_plane": ("existing framed WPU LOAD/UNLOAD/RESET_ALL/"
                              "EXEC_BEGIN/CHUNK/END/READ translated host-side; "
                              "installed firmware unchanged"),
        },
        "corpora": {
            "pty": {
                "name": pty_corpus.name,
                "steps": len(pty_corpus.steps),
                "sha256": sha256_bytes(pty_corpus_path.read_bytes()),
            },
            "mock_sha": {
                "name": mock_corpus.name,
                "steps": len(mock_corpus.steps),
                "sha256": sha256_bytes(mock_corpus_path.read_bytes()),
            },
        },
        "host_pty": {
            "replay": pty1["replay"],
            "steps": pty1["steps"],
            "deterministic_plain_x2": True,
            "asan_clean": asan_clean,
            "trace_sha256": pty1["trace_sha256"],
            "stats": pty1["stats"],
        },
        "host_mock_sha": {
            "replay": mock1["replay"],
            "steps": mock1["steps"],
            "deterministic_plain_x2": True,
            "trace_sha256": mock1["trace_sha256"],
        },
        "physical": physical,
        "guest_model": {
            "base_fixed_cycles": base_fixed,
            "anchors": anchors,
            "max_anchor_error_cycles": max_model_err,
            "note": ("bitwise-CRC16 wpu_mod_exec.s frame model anchored to "
                     "a2emu65 profiles; response-wait polling and TXFREE "
                     "stalls excluded for the old framed path (optimistic)"),
        },
        "native_sha256_blocks": sha_blocks,
        "module_load": load_info,
        "workloads": workload_rows,
        "breakeven": breakeven,
        "search_stats": search_stats,
    }
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=1) + "\n")

    print("A2-3585 WPU fast data plane & 65C02 break-even model")
    print("HOST PTY: %s | steps=%d | ASan=%s | trace=%s" %
          (pty1["replay"], pty1["steps"],
           "clean" if asan_clean else "skipped",
           pty1["trace_sha256"][:16]))
    print("HOST MOCK SHA: %s | steps=%d | trace=%s" %
          (mock1["replay"], mock1["steps"],
           mock1["trace_sha256"][:16]))
    if physical:
        print("PHYSICAL: %s | steps=%d (exact parity with PTY twin)" %
              (physical["replay"], physical["steps"]))
    print("GUEST model anchors: base_fixed=%d max_error=%d cycles" %
          (base_fixed, max_model_err))
    print("Module loads (old framed control plane):")
    for wl in WORKLOADS:
        li = load_info[wl]
        print("  %-8s %-12s %4d B %5d frames %7d cycles" %
              (wl, li["module"], li["image_bytes"], li["frames"],
               li["total"]))
    print("%-8s %6s %10s %10s %10s %10s %10s" %
          ("workload", "bytes", "native/B", "old/B", "fast/B",
           "old_net", "fast_net"))
    for row in workload_rows:
        nat = row["native_cycles"]
        old_c = row["old_framed"]["exec_cycles"]
        fast_c = row["fast_plane"]["exec_cycles"]
        print("%-8s %6d %10.2f %10.2f %10.2f %10d %10d" %
              (row["workload"], row["bytes"], nat / row["bytes"],
               old_c / row["bytes"], fast_c / row["bytes"],
               nat - old_c, nat - fast_c))
    print("Exact byte break-even crossovers (1..%d B):" %
          MAX_BREAKEVEN)
    print("%-8s %-10s %10s %10s %10s %10s" %
          ("workload", "path", "resident", "cold_N1", "cold_N4", "cold_N16"))
    for wl in WORKLOADS:
        for kind, label in (("fast_plane", "fast"), ("old_framed", "old")):
            be = breakeven[wl][kind]
            vals = []
            for key in ("resident", "cold_N1", "cold_N4", "cold_N16"):
                v = be[key]["bytes"]
                vals.append(str(v) if v is not None else "none")
            print("%-8s %-10s %10s %10s %10s %10s" %
                  (wl, label, *vals))
    print("Search extra measurements: native=%d fast=%d old=%d" %
          (model.native_queries, model.fast_queries, model.old_queries))
    print("PASS test-a2-3585-wpu-fast-dataplane")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as e:
        print("FAIL test-a2-3585-wpu-fast-dataplane: %s" % e,
              file=sys.stderr)
        sys.exit(1)
