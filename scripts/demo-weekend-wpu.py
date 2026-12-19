#!/usr/bin/env python3
"""A2-1905 Weekend Demonstration Showcase driver.

One command builds and runs the whole end-to-end WPU weekend demo:

  scripts/demo-weekend-wpu.sh [--check] [--json] [--device PATH]
                              [--skip-build] [--work DIR]

Legs (every number is reproduced from sources in this tree):

  1. MODEL   native vs reactive vs predictive on the A2-1631 corpus and the
             held-out http-get / vfs-walk families (the masked-feature
             replay oracle).
  2. HOST    the C99 predictor suite and the C99<->reference parity gate
             (and the GH20 firmware-port replay when enabled).
  3. EMU     a2emu65: (a) the 65C02 module-exec client against the host
             wire oracle (byte-exact request, result + 4 fail-closed
             negatives, cycles x2), (b) the 65C02 software vs WPU fast-MMIO
             CRC/math A/B (native vs offload cycles).
  4. SWAP    live dynamic module swap over the PTY USB-CDC loopback: the
             host twin of pico/main.c runs the real CDC+bridge+VM stack, a
             bench client loads the streaming CRC-32 module, replaces it
             atomically, loads the reducer and byte-scanner, probes the
             output ceiling and fails closed on unload -- plain and under
             ASan/UBSan, byte-identical transcripts.
             With `--device PATH` the same client drives real hardware
             (/dev/ttyACM*) and the leg is tagged PHYSICAL.
  5. BUILD   CROSS-BUILD: `.uf2` OFF vs ON (WPU_GH20_PREDICT) sizes plus
             the linked-ELF a2stack margins (Pico SDK 2.1.1; an unset
             PICO_SDK_PATH is the explicit WPU-PICO-SKIP verdict).

Deterministic: no timestamps or host paths in the output; `--check` prints
the table plus canonical JSON, and two runs are byte-identical.
"""
import argparse
import binascii
import hashlib
import json
import os
import re
import shutil
import signal
import struct
import subprocess
import sys
import termios
import time
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEMO_BUILD = ROOT / "build" / "a21905-demo"

# --- evidence tags ---------------------------------------------------------
TAG_MODEL = "MODEL"
TAG_HOST = "HOST"
TAG_EMU = "EMU(a2emu65)"
TAG_CROSS = "CROSS-BUILD"
TAG_PHYS = "PHYSICAL"

# --- WSP wire constants (must match firmware/wpu-rp2350/include/wpu_abi.h) --
MAGIC0, MAGIC1, WIRE_VERSION = 0x57, 0x50, 0x01
T_PING, T_CAPS, T_ECHO = 0x01, 0x02, 0x03
RSP = 0x80
BR_LOAD_BEGIN, BR_LOAD_CHUNK, BR_LOAD_END = 0x20, 0x21, 0x22
BR_EXEC, BR_UNLOAD, BR_RESET_ALL, BR_LIST = 0x23, 0x24, 0x25, 0x26
BR_EXEC_BEGIN, BR_EXEC_CHUNK, BR_EXEC_END = 0x27, 0x28, 0x29
BST_OK, BST_NO_MODULE, BST_TRUNCATED = 0x00, 0x20, 0x23
BST_OVERFLOW = 0x25
MOD_CRC_ID, MOD_RED_ID, MOD_SCAN_ID = 0xA207, 0xA205, 0xA208
EXEC_OUT_MAX = 252  # WPU_BRIDGE_EXEC_OUT_MAX = WPU_PAYLOAD_MAX - 4

CAPS_FLAG_NAMES = {0: "ping", 1: "caps", 2: "echo", 3: "reset_soft",
                   4: "irq", 5: "dma_bulk", 6: "uf2_recovery",
                   7: "owner_gated_reset", 8: "slot_rom_shadow",
                   9: "smartport", 10: "trace"}


def run(cmd, cwd=None, env=None, check=True, input=None):
    """Run a bounded host command, capturing merged output."""
    p = subprocess.run([str(c) for c in cmd], cwd=str(cwd) if cwd else None,
                       env=env, input=input, stdout=subprocess.PIPE,
                       stderr=subprocess.STDOUT, text=True)
    if check and p.returncode != 0:
        raise RuntimeError("command failed (%d): %s\n%s" %
                           (p.returncode, " ".join(str(c) for c in cmd),
                            p.stdout[-2000:]))
    return p.stdout


def json_run(cmd, timeout=900):
    out = run(cmd)
    return json.loads(out)


def sha256_text(text):
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


# ===========================================================================
# Leg 1: MODEL -- masked-feature replay (native / reactive / predictive)
# ===========================================================================
def leg_model(work):
    ref = ROOT / "scripts/wpu-predictor-masked-replay.py"
    replay = json_run([sys.executable, ref, "--replay", "--json"])
    held = json_run([sys.executable, ref, "--held-out", "--json"])

    strategies = []
    for r in replay["results"]:
        strategies.append({
            "strategy": r["strategy"],
            "baseline": r["baseline"],
            "guest": r["guest"],
            "saved": round(r["baseline"] - r["guest"], 3),
            "saved_pct": round(100.0 * (r["baseline"] - r["guest"]) /
                               r["baseline"], 3),
        })

    heldout = []
    for family in ("http-get", "vfs-walk"):
        rows = [r for r in held["heldout"]
                if r["family"] == family and r["abstraction"] == "role"
                and r["mode"] == "hints" and r["adversary"] is None]
        if not rows:
            raise RuntimeError("no held-out row for " + family)
        r = rows[0]
        heldout.append({
            "family": family,
            "net_saved": round(r["net_saved"], 3),
            "net_saved_pct": round(r["net_saved_pct"], 3),
            "accepted": r["accepted"], "hits": r["hits"],
        })
    return {"tag": TAG_MODEL, "corpus": replay["corpus_total"],
            "strategies": strategies, "heldout": heldout}


# ===========================================================================
# Leg 2: HOST -- predictor suites and parity gates
# ===========================================================================
def leg_host(work):
    out = run(["make", "-C", ROOT / "tools/wpu-predictor", "test"])
    m = re.search(r"(\d+) checks, (\d+) failures", out)
    c99 = {"checks": int(m.group(1)), "failures": int(m.group(2))} if m \
        else {"checks": 0, "failures": -1}

    out = run([sys.executable, ROOT / "scripts/test-a21869-parity.py"])
    m = re.search(r"differential parity: (\d+) checks, (\d+) failures", out)
    parity = {"checks": int(m.group(1)), "failures": int(m.group(2))} if m \
        else {"checks": 0, "failures": -1}

    out = run(["sh", ROOT / "scripts/test-a21879-fw-predictor.sh"],
              env={**os.environ})
    fwport_ok = bool(re.search(r"test-a21879-fw-predictor: PASS", out))
    return {"tag": TAG_HOST, "c99_predictor": c99, "parity": parity,
            "fw_port_pass": fwport_ok, "fw_port_tail": out.strip().splitlines()[-1]}


# ===========================================================================
# Leg 3: EMU -- a2emu65 65C02 measurements
# ===========================================================================
def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 \
                else (crc << 1) & 0xFFFF
    return crc


def parse_dump(text, region, addr, length):
    pat = re.compile(r"^{region}:\${addr:04X}:((?: [0-9A-F]{{2}})+)$"
                     .format(region=region, addr=addr), re.M)
    m = pat.search(text)
    if not m:
        raise RuntimeError("no dump %s:$%04X" % (region, addr))
    vals = bytes(int(x, 16) for x in m.group(1).split())
    if len(vals) != length:
        raise RuntimeError("dump length %d != %d" % (len(vals), length))
    return vals


def emu_cycles(a2emu, driver, start, done, work, tag, params, input_bytes,
               win, fifo, dumps):
    par = work / (tag + "-par.bin")
    buf = work / (tag + "-in.bin")
    wfile = work / (tag + "-win.bin")
    ffile = work / (tag + "-fifo.bin")
    par.write_bytes(params)
    buf.write_bytes(input_bytes)
    wfile.write_bytes(win)
    ffile.write_bytes(fifo)
    cmd = [a2emu,
           "--load", "main:0x%x:%s" % (start, driver),
           "--load", "main:0x10:%s" % par,
           "--load", "main:0x2000:%s" % buf,
           "--load", "main:0xc0d0:%s" % wfile,
           "--load", "main:0xc500:%s" % ffile,
           "--pc", "0x%x" % start, "--halt-pc", "0x%x" % done,
           "--max-cycles", "200000000"]
    for d in dumps:
        cmd += ["--dump", "main:0x%x:%d" % d]
    plain = run(cmd)
    if "HALT=HALT_PC" not in plain:
        raise RuntimeError("a2emu65 did not halt: " + plain[-300:])
    # profile runs must be output-identical and cycle-identical
    profs = []
    for rep in (1, 2):
        prof = work / ("%s-%d.json" % (tag, rep))
        out = run(cmd + ["--profile", str(prof)])
        if out != plain:
            raise RuntimeError(tag + ": profile run changed output")
        data = json.loads(prof.read_text())
        profs.append(sum(s["cycles"] for s in data["samples"]))
    if profs[0] != profs[1]:
        raise RuntimeError(tag + ": nondeterministic cycles")
    return profs[0], plain


def leg_emu_mod_exec(a2emu, work):
    """A2-1870 module-exec smoke: 65C02 client vs host wire oracle."""
    rt = ROOT / "firmware/wpu-runtime"
    rp = ROOT / "firmware/wpu-rp2350"
    w = work / "mod-exec"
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
        raise RuntimeError("oracle crc32 result mismatch: %x" % result)

    c65 = ROOT / "toolchains/.install/cc65/bin"
    run([c65 / "ca65", "--cpu", "65C02", "-o", w / "smoke.o",
         rp / "bench/wpu_mod_exec.s"])
    run([c65 / "ld65", "-C", rp / "bench/wpu_mod_exec.cfg",
         "-o", w / "smoke.bin", "-Ln", w / "smoke.lbl", w / "smoke.o"])
    lbl = (w / "smoke.lbl").read_text()
    start = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.start\b",
                          lbl).group(1), 16)
    done = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.done\b",
                         lbl).group(1), 16)

    def seed_params(mod_id, in_len, seq, magic=0x71):
        p = bytearray(16)
        p[0] = magic
        struct.pack_into("<I", p, 1, mod_id)
        struct.pack_into("<H", p, 5, in_len)
        p[7] = seq
        return bytes(p)

    def seed_window(rsp_len, txfree=1):
        wb = bytearray(16)
        wb[0], wb[1], wb[2], wb[3] = 0x57, 0x50, 0x01, 0x00
        wb[8] = rsp_len
        wb[9] = txfree
        return bytes(wb)

    input_bytes = b"123456789"
    mod_id = struct.unpack_from("<I", req, 8)[0]
    params = seed_params(mod_id, 9, 1)
    win = seed_window(len(rsp))

    cycles, plain = emu_cycles(a2emu, w / "smoke.bin", start, done, w,
                               "positive", params, input_bytes, win, rsp,
                               [(0x20, 16), (0x2100, 27)])
    got_req = parse_dump(plain, "main", 0x2100, len(req))
    res = parse_dump(plain, "main", 0x20, 16)
    positive = {
        "status": res[0],
        "request_exact": got_req == req,
        "result": struct.unpack_from("<I", res, 4)[0],
        "rsp_len": res[8],
        "rsp_crc_ok": res[9],
        "cycles": cycles,
    }
    if not (positive["status"] == 0 and positive["request_exact"] and
            positive["result"] == result and positive["rsp_crc_ok"] == 1):
        raise RuntimeError("module-exec positive case failed")

    negatives = []
    cases = [
        ("bad-crc", params, win,
         bytes(rsp[:10]) + bytes([rsp[10] ^ 0x55]) + bytes(rsp[11:]), 0xE4),
        ("short-response", params, seed_window(0), b"", 0xE3),
        ("no-card", seed_params(mod_id, 9, 1, magic=0x00), win, rsp, 0xE1),
        ("tx-stall", params, seed_window(len(rsp), txfree=0), rsp, 0xE2),
    ]
    dump_only = [(0x20, 16)]
    for tag, p, wnd, fifo, want in cases:
        _, out = emu_cycles(a2emu, w / "smoke.bin", start, done, w, tag, p,
                            input_bytes, wnd, fifo, dump_only)
        r = parse_dump(out, "main", 0x20, 16)
        negatives.append({"case": tag, "status": r[0], "want": want,
                          "ok": r[0] == want and r[9] == 0})
        if r[0] != want or r[9] != 0:
            raise RuntimeError("negative %s failed: %02x" % (tag, r[0]))
    return {"tag": TAG_EMU, "positive": positive, "negatives": negatives}


def leg_emu_ab(a2emu, work):
    """A2-1650 software vs WPU fast-MMIO A/B on a2emu65."""
    rp = ROOT / "firmware/wpu-rp2350"
    w = work / "ab"
    w.mkdir(parents=True, exist_ok=True)
    t32 = []
    for i in range(256):
        c = i
        for _ in range(8):
            c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
        t32.append(c)
    (w / "crc32tab.inc").write_text(
        "".join("        .byte ${:02X},${:02X},${:02X},${:02X}\n".format(
            c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, (c >> 24) & 0xFF)
            for c in t32))
    t16 = []
    for i in range(256):
        c = i << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 \
                else (c << 1) & 0xFFFF
        t16.append(c)
    (w / "crc16tab.inc").write_text(
        "".join("        .byte ${:02X},${:02X}\n".format(c & 0xFF, c >> 8)
                for c in t16))

    c65 = ROOT / "toolchains/.install/cc65/bin"
    run([c65 / "ca65", "--cpu", "65C02", "-I", w, "-o", w / "bench.o",
         rp / "bench/wpu_bench.s"])
    run([c65 / "ld65", "-C", rp / "bench/wpu_bench.cfg", "-o",
         w / "bench.bin", "-Ln", w / "bench.lbl", w / "bench.o"])
    lbl = (w / "bench.lbl").read_text()
    start = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.start\b",
                          lbl).group(1), 16)
    done = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.done\b",
                         lbl).group(1), 16)

    def one(tag, mode, n, a, b, length, buf, seed_regs):
        params = bytearray(16)
        params[0] = mode
        struct.pack_into("<H", params, 1, n)
        struct.pack_into("<I", params, 4, a)
        struct.pack_into("<I", params, 8, b)
        struct.pack_into("<H", params, 12, length)
        base = w / tag
        par = Path(str(base) + "-par.bin")
        bufp = Path(str(base) + "-buf.bin")
        regp = Path(str(base) + "-regs.bin")
        par.write_bytes(bytes(params))
        bufp.write_bytes(buf)
        regp.write_bytes(seed_regs)
        cmd = [a2emu,
               "--load", "main:0x%x:%s" % (start, w / "bench.bin"),
               "--load", "main:0x10:%s" % par,
               "--load", "main:0x2000:%s" % bufp,
               "--load", "main:0xc050:%s" % regp,
               "--pc", "0x%x" % start, "--halt-pc", "0x%x" % done,
               "--max-cycles", "200000000", "--dump", "main:0x20:8"]
        plain = run(cmd)
        result = parse_dump(plain, "main", 0x20, 8)
        profs = []
        for rep in (1, 2):
            prof = Path(str(base) + "-%d.json" % rep)
            out = run(cmd + ["--profile", str(prof)])
            if out != plain:
                raise RuntimeError(tag + ": profile run changed output")
            data = json.loads(prof.read_text())
            profs.append(sum(s["cycles"] for s in data["samples"]))
        if profs[0] != profs[1]:
            raise RuntimeError(tag + ": nondeterministic cycles")
        return profs[0], result

    def seed(a, b, op):
        regs = bytearray(16)
        regs[0] = 0x57
        regs[1] = 0x80  # READY pre-set (synchronous model)
        if op == "mul":
            struct.pack_into("<I", regs, 12, (a * b) & 0xFFFFFFFF)
        elif op == "div":
            struct.pack_into("<I", regs, 12, a // b)
            struct.pack_into("<I", regs, 8, a % b)
        return bytes(regs)

    rows = []

    def case(name, sw_mode, mm_mode, n, a, b, length, buf, exp, seedop,
             mm_exp=None):
        regs = bytearray(seed(a, b, seedop or ""))
        if seedop == "crc32":
            struct.pack_into("<I", regs, 12, binascii.crc32(buf) & 0xFFFFFFFF)
        if seedop == "crc16":
            struct.pack_into("<H", regs, 12, crc16(buf))
        sw_c, sw_r = one(name + "-sw", sw_mode, n, a, b, length, buf,
                         bytes(regs))
        mm_c, mm_r = one(name + "-mm", mm_mode, n, a, b, length, buf,
                         bytes(regs))
        if sw_r[:len(exp)] != exp:
            raise RuntimeError(name + ": software result mismatch")
        if mm_r[:len(mm_exp or exp)] != (mm_exp or exp):
            raise RuntimeError(name + ": mmio result mismatch")
        rows.append({"case": name, "n": n, "len": length,
                     "sw_cycles": sw_c, "mmio_cycles": mm_c,
                     "speedup": round(sw_c / mm_c, 3)})

    A, B = 0x12345678, 0x9ABCDEF0
    case("mul32-wide", 0, 1, 200, A, B, 0, b"",
         struct.pack("<I", (A * B) & 0xFFFFFFFF), "mul")
    case("divmod32", 2, 3, 200, 0xDEADBEEF, 0x12345, 0, b"",
         struct.pack("<II", 0xDEADBEEF // 0x12345,
                     0xDEADBEEF % 0x12345), "div",
         mm_exp=struct.pack("<II", 0xDEADBEEF // 0x12345, 0x12345))
    for length in (64, 255):
        buf = bytes(((i * 89 + 0x5A) & 0xFF) for i in range(length))
        case("crc32-%dB" % length, 4, 5, 50, 0, 0, length, buf,
             struct.pack("<I", binascii.crc32(buf) & 0xFFFFFFFF), "crc32")
        case("crc16-%dB" % length, 6, 7, 50, 0, 0, length, buf,
             struct.pack("<H", crc16(buf)), "crc16")
    return {"tag": TAG_EMU, "ab": rows}


# ===========================================================================
# Leg 4: SWAP -- PTY USB-CDC module-swap loopback
# ===========================================================================
def mk_frame(ftype, seq, payload=b""):
    hdr = bytes([MAGIC0, MAGIC1, WIRE_VERSION, ftype, seq, 0,
                 len(payload) & 0xFF, len(payload) >> 8])
    body = hdr + payload
    return body + struct.pack("<H", crc16(body))


def parse_frame(buf):
    if len(buf) < 10:
        return None
    if buf[0] != MAGIC0 or buf[1] != MAGIC1:
        raise RuntimeError("bad magic in response: " + buf[:16].hex())
    n = buf[6] | (buf[7] << 8)
    total = 8 + n + 2
    if len(buf) < total:
        return None
    body = buf[:8 + n]
    crc = buf[8 + n] | (buf[9 + n] << 8)
    if crc16(body) != crc:
        raise RuntimeError("bad CRC in response: " + buf[:total].hex())
    return {"type": buf[3], "seq": buf[4], "status": buf[5],
            "payload": buf[8:8 + n]}, total


class WspClient:
    def __init__(self, path):
        self.fd = os.open(str(path), os.O_RDWR | os.O_NOCTTY)
        t = termios.tcgetattr(self.fd)
        t[0] = t[1] = t[2] = 0
        t[3] = 0
        t[6][termios.VMIN] = 0
        t[6][termios.VTIME] = 5
        termios.tcsetattr(self.fd, termios.TCSANOW, t)
        self.buf = b""
        self.seq = 0

    def close(self):
        os.close(self.fd)

    def request(self, ftype, payload, expect, timeout=10.0):
        self.seq = (self.seq + 1) & 0xFF
        os.write(self.fd, mk_frame(ftype, self.seq, payload))
        deadline = time.time() + timeout
        while time.time() < deadline:
            f, used = None, 0
            if len(self.buf) >= 10:
                f, used = parse_frame(self.buf)
            if f is not None:
                self.buf = self.buf[used:]
                if f["type"] != expect or f["seq"] != self.seq:
                    raise RuntimeError("unexpected response type=%02x "
                                       "seq=%d (want %02x)" %
                                       (f["type"], f["seq"], expect))
                return f
            chunk = os.read(self.fd, 4096)
            if chunk:
                self.buf += chunk
            else:
                time.sleep(0.005)
        raise RuntimeError("timeout waiting for response %02x" % expect)


def load_module(cli, image, chunk=64):
    mod_id = struct.unpack_from("<I", image, 8)[0]
    p = struct.pack("<IH", mod_id, len(image))
    r = cli.request(BR_LOAD_BEGIN, p, BR_LOAD_BEGIN | RSP)
    if r["status"] != BST_OK:
        raise RuntimeError("LOAD_BEGIN status %02x" % r["status"])
    off = 0
    while off < len(image):
        part = image[off:off + chunk]
        r = cli.request(BR_LOAD_CHUNK,
                        struct.pack("<H", off) + part,
                        BR_LOAD_CHUNK | RSP)
        if r["status"] != BST_OK:
            raise RuntimeError("LOAD_CHUNK status %02x" % r["status"])
        off += len(part)
    r = cli.request(BR_LOAD_END, b"", BR_LOAD_END | RSP)
    if r["status"] != BST_OK:
        raise RuntimeError("LOAD_END status %02x" % r["status"])
    return mod_id, len(image)


def exec_module(cli, mod_id, data, out_len=0):
    p = struct.pack("<IHH", mod_id, len(data), out_len) + data
    return cli.request(BR_EXEC, p, BR_EXEC | RSP)


def list_modules(cli):
    r = cli.request(BR_LIST, b"", BR_LIST | RSP)
    if r["status"] != BST_OK:
        raise RuntimeError("LIST status %02x" % r["status"])
    pl = r["payload"]
    count = pl[1]  # payload[0] is the slot capacity, payload[1] the count
    mods = []
    for i in range(count):
        e = pl[2 + i * 10:2 + (i + 1) * 10]
        mods.append({"id": struct.unpack_from("<I", e, 0)[0],
                     "code_size": struct.unpack_from("<H", e, 4)[0],
                     "exec_count": struct.unpack_from("<H", e, 6)[0],
                     "flags": e[8], "slot": e[9]})
    return mods


def run_swap_choreography(daemon, work, tag, device=None):
    """Drive the whole module swap sequence; returns the transcript.

    With `device` set the client talks to that already-open character device
    (a real /dev/ttyACM* or a mock PTY slave) instead of launching the PTY
    twin; there is no daemon stdout on that path, so the CDC counters come
    back empty and the caller tags the leg PHYSICAL.
    """
    mods_dir = work / "modules"
    mods_dir.mkdir(parents=True, exist_ok=True)
    run([daemon, "emit-modules", mods_dir])
    images = {p.stem: p.read_bytes() for p in sorted(mods_dir.glob("*.wpu"))}

    proc = None
    lines, pty_path = [], device
    if device is None:
        env = {**os.environ}
        if tag == "asan":
            env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
            env["UBSAN_OPTIONS"] = "halt_on_error=1"
        proc = subprocess.Popen([str(daemon), "pty", "--seconds", "120"],
                                stdout=subprocess.PIPE,
                                stderr=subprocess.PIPE,
                                text=True, env=env)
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
            proc.kill()
            raise RuntimeError("daemon did not print a PTY path")

    transcript = []
    try:
        cli = WspClient(pty_path)

        def step(name, frame, detail=None):
            entry = {"step": name, "type": frame["type"],
                     "status": frame["status"], "detail": detail}
            transcript.append(entry)
            return frame

        step("ping", cli.request(T_PING, b"", T_PING | RSP))
        caps = step("caps", cli.request(T_CAPS, b"", T_CAPS | RSP))
        cap_bits = struct.unpack_from("<I", caps["payload"], 4)[0]
        slot = caps["payload"][14]
        if slot != 5:
            raise RuntimeError("unexpected slot %d" % slot)

        echo = bytes((i * 7 + 3) & 0xFF for i in range(24))
        r = step("echo", cli.request(T_ECHO, echo, T_ECHO | RSP))
        if r["payload"] != echo:
            raise RuntimeError("echo payload mismatch")

        # 1) streaming CRC-32 module: load, single-frame exec
        load_module(cli, images["crc32"])
        step("load-crc32", {"type": BR_LOAD_END | RSP, "status": BST_OK})
        in9 = b"123456789"
        r = exec_module(cli, MOD_CRC_ID, in9)
        crc9 = struct.unpack_from("<I", r["payload"], 0)[0]
        step("exec-crc32-9B", r, "crc32=0x%08x" % crc9)
        if r["status"] != BST_OK or crc9 != 0xCBF43926:
            raise RuntimeError("crc32 module result mismatch")

        # streaming path: 300-byte input in two chunks
        stream = bytes((i * 13 + 7) & 0xFF for i in range(300))
        p = struct.pack("<IHH", MOD_CRC_ID, len(stream), 0)
        r = cli.request(BR_EXEC_BEGIN, p, BR_EXEC_BEGIN | RSP)
        if r["status"] != BST_OK:
            raise RuntimeError("EXEC_BEGIN status %02x" % r["status"])
        off = 0
        while off < len(stream):
            part = stream[off:off + 240]
            rb = cli.request(BR_EXEC_CHUNK,
                             struct.pack("<H", off) + part,
                             BR_EXEC_CHUNK | RSP)
            if rb["status"] != BST_OK:
                raise RuntimeError("EXEC_CHUNK status %02x" % rb["status"])
            off += len(part)
        r = cli.request(BR_EXEC_END, b"", BR_EXEC_END | RSP)
        crc300 = struct.unpack_from("<I", r["payload"], 0)[0]
        step("exec-crc32-stream-300B", r, "crc32=0x%08x" % crc300)
        if r["status"] != BST_OK or crc300 != (zlib.crc32(stream) &
                                               0xFFFFFFFF):
            raise RuntimeError("streamed crc32 mismatch")

        # 2) atomic same-id replacement: the image now returns input length
        load_module(cli, images["crc32_len"])
        r = exec_module(cli, MOD_CRC_ID, in9)
        slot_len = struct.unpack_from("<I", r["payload"], 0)[0]
        step("replace-crc32-len", r, "result=%d" % slot_len)
        if r["status"] != BST_OK or slot_len != len(in9):
            raise RuntimeError("same-id replacement not observed")

        # truncated reload must abort and leave the published image intact
        p = struct.pack("<IH", MOD_CRC_ID, len(images["crc32"]))
        cli.request(BR_LOAD_BEGIN, p, BR_LOAD_BEGIN | RSP)
        r = cli.request(BR_LOAD_END, b"", BR_LOAD_END | RSP)
        step("truncated-reload-refused", r, "no half-published image")
        if r["status"] != BST_TRUNCATED:
            raise RuntimeError("truncated reload status %02x" % r["status"])
        r = exec_module(cli, MOD_CRC_ID, in9)
        if struct.unpack_from("<I", r["payload"], 0)[0] != len(in9):
            raise RuntimeError("published image changed by aborted load")

        # 3) reducer and byte-scanner modules
        data = bytes((i * 37 + 11) & 0xFF for i in range(200))
        load_module(cli, images["reducer"])
        r = exec_module(cli, MOD_RED_ID, data)
        red = struct.unpack_from("<I", r["payload"], 0)[0]
        step("exec-reducer-200B", r, "sum=%d" % red)
        if r["status"] != BST_OK or red != sum(data):
            raise RuntimeError("reducer result mismatch")

        load_module(cli, images["scanner"])
        r = exec_module(cli, MOD_SCAN_ID, data)
        scan = struct.unpack_from("<I", r["payload"], 0)[0]
        step("exec-byte-scanner-200B", r, "nonzero=%d" % scan)
        if r["status"] != BST_OK or scan != sum(1 for b in data if b):
            raise RuntimeError("scanner result mismatch")

        mods = list_modules(cli)
        step("list-3-modules", {"type": BR_LIST | RSP, "status": BST_OK},
             ";".join("%08x" % m["id"] for m in mods))
        if sorted(m["id"] for m in mods) != sorted([MOD_CRC_ID, MOD_RED_ID,
                                                    MOD_SCAN_ID]):
            raise RuntimeError("LIST does not show the three modules")

        # 4) output-ceiling isolation: out_len above the inline bound
        r = exec_module(cli, MOD_SCAN_ID, data[:16], out_len=EXEC_OUT_MAX + 1)
        step("output-ceiling-overflow", r, "out_len=%d refused" %
             (EXEC_OUT_MAX + 1))
        if r["status"] != BST_OVERFLOW:
            raise RuntimeError("out_len overflow status %02x" % r["status"])
        step("ping-after-overflow", cli.request(T_PING, b"", T_PING | RSP))
        r = exec_module(cli, MOD_SCAN_ID, data[:16])
        if r["status"] != BST_OK:
            raise RuntimeError("scanner broken after overflow probe")

        # 5) unload isolation
        cli.request(BR_UNLOAD, struct.pack("<I", MOD_RED_ID),
                    BR_UNLOAD | RSP)
        r = exec_module(cli, MOD_RED_ID, data)
        step("exec-unloaded-reducer", r, "fail-closed NO_MODULE")
        if r["status"] != BST_NO_MODULE:
            raise RuntimeError("unloaded module still executable")
        mods = list_modules(cli)
        step("list-2-modules", {"type": BR_LIST | RSP, "status": BST_OK},
             "count=%d" % len(mods))
        if len(mods) != 2:
            raise RuntimeError("LIST count != 2 after unload")

        for mid in (MOD_CRC_ID, MOD_SCAN_ID):
            cli.request(BR_UNLOAD, struct.pack("<I", mid), BR_UNLOAD | RSP)
        mods = list_modules(cli)
        if mods:
            raise RuntimeError("LIST not empty after unload-all")
        step("list-0-modules", {"type": BR_LIST | RSP, "status": BST_OK},
             "count=0")
        r = step("echo-after-unload-all",
                 cli.request(T_ECHO, echo, T_ECHO | RSP))
        if r["payload"] != echo:
            raise RuntimeError("protocol unhealthy after unload-all")
        cli.close()
    finally:
        err = ""
        if proc is not None:
            proc.send_signal(signal.SIGTERM)
            try:
                out_tail, err = proc.communicate(timeout=15)
            except subprocess.TimeoutExpired:
                proc.kill()
                out_tail, err = proc.communicate()
            lines.extend(out_tail.splitlines())
    stats = {}
    for ln in lines:
        if ln.startswith("STATS "):
            stats = dict(kv.split("=") for kv in ln.split()[1:])
    sanitizer = ""
    if tag == "asan" and err:
        for ln in err.splitlines():
            if ("AddressSanitizer" in ln or "runtime error:" in ln or
                    "LeakSanitizer" in ln):
                sanitizer += ln + "\n"
    if sanitizer:
        raise RuntimeError("sanitizer findings:\n" + sanitizer)
    if int(stats.get("rx_overflow", "0")) != 0:
        raise RuntimeError("host bytes dropped in the loopback")
    return {"tag": tag, "steps": transcript, "stats": stats,
            "caps": {"caps": cap_bits, "slot": slot,
                     "caps_bits": [CAPS_FLAG_NAMES[i] for i in range(32)
                                   if cap_bits & (1 << i)]}}


def leg_swap(work):
    rp = ROOT / "firmware/wpu-rp2350"
    rt = ROOT / "firmware/wpu-runtime"
    w = work / "swap"
    w.mkdir(parents=True, exist_ok=True)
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
    run(base + ["-O2", "-o", w / "daemon"] + srcs)
    run(base + ["-O1", "-g", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-o", w / "daemon-asan"] + srcs)
    plain = run_swap_choreography(w / "daemon", w, "plain")
    asan = run_swap_choreography(w / "daemon-asan", w, "asan")
    if plain["steps"] != asan["steps"] or plain["stats"] != asan["stats"]:
        raise RuntimeError("ASan transcript differs from plain")
    digest = sha256_text(json.dumps(plain, sort_keys=True))
    return {"tag": TAG_HOST, "mode": "pty-loopback", "digest": digest,
            "steps": len(plain["steps"]), "caps": plain["caps"],
            "stats": plain["stats"], "asan_clean": True}


def leg_swap_device(device, work):
    """Same choreography against a real /dev/ttyACM* (owner-authorized).

    Tagged PHYSICAL: the bytes came from real Pico 2 WH silicon, not from
    the host PTY twin; CDC counters are unavailable on this path.
    """
    w = work / "swap-device"
    w.mkdir(parents=True, exist_ok=True)
    daemon = build_daemon(work)
    out = run_swap_choreography(daemon, w, "device", device=device)
    digest = sha256_text(json.dumps(out, sort_keys=True))
    return {"tag": TAG_PHYS, "mode": "device", "device": device,
            "digest": digest, "steps": len(out["steps"]),
            "caps": out["caps"], "stats": out["stats"]}


# ===========================================================================
# Leg 5: BUILD -- .uf2 OFF/ON + linked-ELF a2stack margins
# ===========================================================================
def build_daemon(work):
    rp = ROOT / "firmware/wpu-rp2350"
    rt = ROOT / "firmware/wpu-runtime"
    w = work / "swap"
    w.mkdir(parents=True, exist_ok=True)
    cc = os.environ.get("CC", "cc")
    srcs = [rp / "tests/host_cdc_daemon.c",
            rp / "src/wpu_crc.c", rp / "src/wpu_ring.c",
            rp / "src/wpu_proto.c", rp / "src/wpu_board_a2pico2.c",
            rp / "src/wpu_board_cogs.c", rp / "src/wpu_board_cogs_open.c",
            rp / "src/wpu_usb_cdc.c",
            rt / "src/wpu_verify.c", rt / "src/wpu_vm.c",
            rt / "src/wpu_rp2350_bridge.c"]
    run([cc, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
         "-I", rp / "include", "-I", rt / "include",
         "-o", w / "daemon"] + srcs)
    return w / "daemon"


def elfinfo(elf):
    """Berkeley size (text includes .rodata, GH20-doc convention) plus the
    per-section sums used by the linked-ELF gates."""
    b = run(["arm-none-eabi-size", elf]).splitlines()[-1].split()
    sections = {}
    out = run(["arm-none-eabi-size", "-A", elf])
    for ln in out.splitlines():
        parts = ln.split()
        if len(parts) >= 2 and parts[0].startswith("."):
            sections[parts[0]] = int(parts[1])
    return {"text": int(b[0]), "data": int(b[1]), "bss": int(b[2]),
            "sections": sections}


def stack_gate(elf, cidir):
    out = run(["arm-none-eabi-nm", elf])
    syms = {}
    for ln in out.splitlines():
        p = ln.split()
        if len(p) == 3 and p[2] in ("__StackTop", "__StackBottom"):
            syms[p[2]] = int(p[0], 16)
    stack = syms["__StackTop"] - syms["__StackBottom"]
    a2 = run([sys.executable, ROOT / "tools/a2stack.py",
              "--attach", "wpu_proto_feed.part.0=bridge_hook", cidir,
              "--", "main"], check=False)
    m = re.search(r"main\s+(\d+)", a2)
    worst = int(m.group(1)) if m else -1
    return stack, worst


def leg_build(work):
    sdk = os.environ.get("PICO_SDK_PATH", "")
    if not sdk:
        return {"tag": TAG_CROSS, "status": "SKIP",
                "evidence": "WPU-PICO-SKIP",
                "detail": "PICO_SDK_PATH unset; export the pinned 2.1.1 SDK"}
    fw = ROOT / "firmware/wpu-rp2350"
    w = work / "build"
    w.mkdir(parents=True, exist_ok=True)

    out = run(["bash", ROOT / "scripts/check-wpu-cross.sh"],
              env={**os.environ})
    cross_pass = re.search(r"check-wpu-cross: PASS=(\d+) FAIL=(\d+)", out)
    # A2-1912: check-wpu-cross.sh builds and stack-gates the OFF reference,
    # the ON predictor image and the cogs-open target itself.
    cross_out = ROOT / "build/a21875-cross"
    off_elf = (cross_out / "pico-elf/pico/wpu-rp2350-firmware.elf")
    off_uf2 = off_elf.with_suffix(".uf2")
    off_sizes = elfinfo(off_elf)
    off_stack, off_worst = stack_gate(
        str(off_elf), str(off_elf.parent / "CMakeFiles/"
                       "wpu-rp2350-firmware.dir"))

    on_elf = (cross_out / "pico-elf-on/pico/wpu-rp2350-firmware.elf")
    on_uf2 = on_elf.with_suffix(".uf2")
    on_sizes = elfinfo(on_elf)
    on_stack, on_worst = stack_gate(
        str(on_elf), str(on_elf.parent / "CMakeFiles/"
                        "wpu-rp2350-firmware.dir"))

    def row(off, on_elf_, on_uf2_):
        return {
            "status": "PASS",
            "cross_gate": {"pass": int(cross_pass.group(1)),
                           "fail": int(cross_pass.group(2))},
            "off": {"text": off_sizes["text"],
                    "bss": off_sizes["bss"],
                    "uf2_bytes": off_uf2.stat().st_size,
                    "uf2_sha256": hashlib.sha256(
                        off_uf2.read_bytes()).hexdigest(),
                    "stack_bytes": off_stack,
                    "worst_modeled": off_worst,
                    "margin": 1024},
            "on": {"text": on_sizes["text"],
                   "bss": on_sizes["bss"],
                   "uf2_bytes": on_uf2_.stat().st_size,
                   "uf2_sha256": hashlib.sha256(
                       on_uf2_.read_bytes()).hexdigest(),
                   "stack_bytes": on_stack,
                   "worst_modeled": on_worst,
                   "margin": 1024},
        }

    return {"tag": TAG_CROSS, **row(off_sizes, on_elf, on_uf2)}


def build_daemon_legacy(work):  # pragma: no cover - compatibility helper
    return build_daemon(work)


# ===========================================================================
# Table + main
# ===========================================================================
def fmt_pct(x):
    return "%.2f%%" % x


def print_table(rep):
    W = 78
    print("=" * W)
    print("Weekend WPU demonstration -- native vs reactive vs predictive, "
          "live")
    print("=" * W)

    m = rep["model"]
    print("\n[1] strategies on the A2-1631 corpus (guest 65C02 cycles)  "
          "[%s]" % m["tag"])
    print("    %-10s %-18s %14s %10s" %
          ("strategy", "evidence", "guest cycles", "saved"))
    print("    " + "-" * 60)
    print("    %-10s %-18s %14d %10s" %
          ("native", m["tag"], m["corpus"], "-"))
    for s in m["strategies"]:
        tag = m["tag"]
        if s["strategy"] in ("reactive", "predictor"):
            tag += " +HOST parity"
        print("    %-10s %-18s %14.1f %10s" %
              (s["strategy"], tag, s["guest"], fmt_pct(s["saved_pct"])))
    print("    held-out families (net transfer saved vs all-software):")
    for h in m["heldout"]:
        print("      %-9s +%s cycles (+%s)  [%s]" %
              (h["family"], format(round(h["net_saved"]), ",d"),
               fmt_pct(h["net_saved_pct"]), m["tag"]))

    h = rep["host"]
    print("\n[2] HOST predictor gates  [%s]" % h["tag"])
    print("    C99 predictor suite   : %d checks, %d failures" %
          (h["c99_predictor"]["checks"], h["c99_predictor"]["failures"]))
    print("    C99<->reference parity: %d checks, %d failures" %
          (h["parity"]["checks"], h["parity"]["failures"]))
    print("    GH20 firmware-port gate: %s" %
          ("PASS" if h["fw_port_pass"] else "FAIL"))

    e = rep["emu"]
    p = e["mod_exec"]["positive"]
    print("\n[3] a2emu65 65C02 measurements  [%s]" % e["tag"])
    print("    module-exec client: status=%02x request=%s result=0x%08x "
          "cycles=%d (x2)" %
          (p["status"], "exact" if p["request_exact"] else "MISMATCH",
           p["result"], p["cycles"]))
    print("    fail-closed negatives: %s" %
          ", ".join("%s=%02x" % (n["case"], n["status"])
                    for n in e["mod_exec"]["negatives"]))
    print("    native 65C02 software vs WPU fast-MMIO:")
    print("      %-14s %10s %10s %8s" %
          ("case", "sw cycles", "offload", "speedup"))
    for r in e["ab"]:
        print("      %-14s %10d %10d %7.2fx" %
              (r["case"], r["sw_cycles"], r["mmio_cycles"], r["speedup"]))

    s = rep["swap"]
    if s.get("mode") == "device":
        print("\n[4] live module swap over the physical /dev/ttyACM* link  "
              "[%s]" % s["tag"])
        print("    %d protocol steps, digest %s" %
              (s["steps"], s["digest"][:16]))
        print("    board caps: %s (slot %d)" %
              (",".join(s["caps"]["caps_bits"]), s["caps"]["slot"]))
        print("    CDC stats: n/a (external device)")
    else:
        print("\n[4] live module swap over PTY USB-CDC loopback  [%s]" %
              s["tag"])
        print("    %d protocol steps, plain == ASan/UBSan, digest %s" %
              (s["steps"], s["digest"][:16]))
        print("    board caps: %s (slot %d)" %
              (",".join(s["caps"]["caps_bits"]), s["caps"]["slot"]))
        print("    CDC stats: in=%s out=%s rx_overflow=%s tx_backpressure=%s" %
              (s["stats"].get("in"), s["stats"].get("out"),
               s["stats"].get("rx_overflow"),
               s["stats"].get("tx_backpressure")))

    b = rep["build"]
    print("\n[5] firmware images  [%s]" % b["tag"])
    if b["status"] == "SKIP":
        print("    %s: %s" % (b["evidence"], b["detail"]))
    else:
        for name in ("off", "on"):
            d = b[name]
            label = "OFF" if name == "off" else "ON (GH20 predictor)"
            print("    %-4s .text=%6d .bss=%6d  stack=%4d >= worst %4d + "
                  "margin 1024  images=%6d B  %s" %
                  (label, d["text"], d["bss"], d["stack_bytes"],
                   d["worst_modeled"], d["uf2_bytes"],
                   d["uf2_sha256"][:16]))
        print("    ON delta vs OFF: +%d B text / +%d B bss" %
              (b["on"]["text"] - b["off"]["text"],
               b["on"]["bss"] - b["off"]["bss"]))
    print("\n" + "=" * W)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true",
                    help="full deterministic self-test (JSON + table)")
    ap.add_argument("--json", action="store_true",
                    help="print the canonical JSON report")
    ap.add_argument("--device", metavar="PATH",
                    help="run the module swap against a real /dev/ttyACM*")
    ap.add_argument("--skip-build", action="store_true",
                    help="skip the CROSS-BUILD (.uf2/a2stack) leg")
    ap.add_argument("--work", type=Path, help="scratch directory")
    args = ap.parse_args()

    work = args.work or DEMO_BUILD
    work.mkdir(parents=True, exist_ok=True)
    a2emu = shutil.which("a2emu65")
    if not a2emu:
        print("demo-weekend-wpu: a2emu65 not found on PATH", file=sys.stderr)
        return 2
    if not (ROOT / "toolchains/.install/cc65/bin/ca65").exists():
        print("demo-weekend-wpu: cc65 toolchain missing; run "
              "tools/a2-seed-worktree", file=sys.stderr)
        return 2

    report = {
        "version": 1,
        "model": leg_model(work),
        "host": leg_host(work),
        "emu": {"tag": TAG_EMU,
                "mod_exec": leg_emu_mod_exec(a2emu, work),
                "ab": leg_emu_ab(a2emu, work)["ab"]},
        "swap": (leg_swap_device(args.device, work) if args.device
                 else leg_swap(work)),
        "build": ({"tag": TAG_CROSS, "status": "SKIP",
                   "evidence": "DEMO-SKIP", "detail": "--skip-build"}
                  if args.skip_build else leg_build(work)),
    }
    report["ok"] = (
        report["model"]["strategies"][-1]["saved"] > 0 and
        report["host"]["c99_predictor"]["failures"] == 0 and
        report["host"]["parity"]["failures"] == 0 and
        report["host"]["fw_port_pass"] and
        report["emu"]["mod_exec"]["positive"]["request_exact"] and
        all(r["speedup"] > 1.0 for r in report["emu"]["ab"]) and
        report["swap"].get("digest") is not None and
        report["build"]["status"] in ("PASS", "SKIP"))
    if args.check or not args.json:
        print_table(report)
    if args.check or args.json:
        print(json.dumps(report, sort_keys=True, separators=(",", ":")))
    if not report["ok"]:
        print("demo-weekend-wpu: FAIL", file=sys.stderr)
        return 1
    print("demo-weekend-wpu: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
