#!/usr/bin/env python3
"""A2-1870 (GH16/#17): a2emu65 cycle-accurate smoke for the 65C02
guest-side module-exec client.

Builds the real host oracle (`firmware/wpu-rp2350/bench/mod_exec_oracle.c`,
which drives the reference crc32 image through wpu_proto + wpu_rp2350_bridge),
assembles the 65C02 client (`firmware/wpu-rp2350/bench/wpu_mod_exec.s`) with
the pinned cc65, and runs it on a2emu65 against a modeled framed card:

  exact on the 65C02 side: the request frame it builds (header/CRC-16),
  the $C080 + (slot << 4) window writes, the bounded TXFREE poll, the
  response CRC/type/seq/status verification and the result extraction;
  modeled (a2emu65 has no dynamic device): the canned response frame is
  seeded into the slot-5 card page $C500 and read after RXCNT -- the
  register-level RX path is host-verified by the loopback/USB-CDC suites.

Negative cases (bad response CRC, short response, no card, TX stall) must
fail closed with the documented status.  Cycle counts come from
a2emu65 --profile and must be deterministic x2.

Usage: scripts/test-a21870-65c02-mod-exec.py [--json OUT] [--work DIR]
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CC65 = ROOT / "toolchains/.install/cc65/bin"
SRC = ROOT / "firmware/wpu-rp2350/bench/wpu_mod_exec.s"
CFG = ROOT / "firmware/wpu-rp2350/bench/wpu_mod_exec.cfg"
ORACLE_SRC = ROOT / "firmware/wpu-rp2350/bench/mod_exec_oracle.c"
RT = ROOT / "firmware/wpu-runtime"
RP = ROOT / "firmware/wpu-rp2350"

STATUS = {0xE1: "magic", 0xE2: "tx-timeout", 0xE3: "short-response",
          0xE4: "bad-response-crc", 0xE5: "bad-response-type",
          0xE6: "no-card"}


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, text=True,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          **kw).stdout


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
    assert m, "no dump {}:${:04X}".format(region, addr)
    vals = bytes(int(x, 16) for x in m.group(1).split())
    assert len(vals) == length, (vals, length)
    return vals


def build_oracle(work):
    cc = os.environ.get("CC", "cc")
    run([cc, "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
         "-I", RT / "include", "-I", RP / "include",
         "-o", work / "mod_exec_oracle", ORACLE_SRC,
         RT / "src/wpu_verify.c", RT / "src/wpu_vm.c",
         RT / "src/wpu_rp2350_bridge.c", RP / "src/wpu_crc.c",
         RP / "src/wpu_ring.c", RP / "src/wpu_proto.c",
         RP / "src/wpu_board_a2pico2.c", RP / "src/wpu_board_cogs.c",
         RP / "src/wpu_board_cogs_open.c"])
    out = run([work / "mod_exec_oracle"])
    (work / "oracle.log").write_text(out)
    req = bytes.fromhex(re.search(r"^REQ=([0-9a-f]+)$", out, re.M).group(1))
    rsp = bytes.fromhex(re.search(r"^RSP=([0-9a-f]+)$", out, re.M).group(1))
    result = int(re.search(r"^RESULT=0x([0-9a-f]+)$", out, re.M).group(1), 16)
    return req, rsp, result


def build_smoke(work):
    assert (CC65 / "ca65").exists(), "cc65 toolchain missing at %s" % CC65
    run([CC65 / "ca65", "--cpu", "65C02", "-o", work / "smoke.o", SRC])
    run([CC65 / "ld65", "-C", CFG, "-o", work / "smoke.bin",
         "-Ln", work / "smoke.lbl", work / "smoke.o"])
    lbl = (work / "smoke.lbl").read_text()
    start = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.start\b",
                          lbl).group(1), 16)
    done = int(re.search(r"al\s+([0-9A-Fa-f]+)\s+\.done\b", lbl).group(1), 16)
    return work / "smoke.bin", start, done


def seed_params(mod_id, in_len, seq, magic=0x71):
    p = bytearray(16)
    p[0] = magic
    struct.pack_into("<I", p, 1, mod_id)
    struct.pack_into("<H", p, 5, in_len)
    p[7] = seq
    return bytes(p)


def seed_window(rsp_len, txfree=1):
    w = bytearray(16)
    w[0], w[1], w[2], w[3] = 0x57, 0x50, 0x01, 0x00
    w[8] = rsp_len
    w[9] = txfree
    return bytes(w)


def run_case(a2emu, driver, start, done, work, tag, params, input_bytes,
             win, fifo, dumps=(0x20, 0x2100)):
    par = work / (tag + "-par.bin")
    buf = work / (tag + "-in.bin")
    wfile = work / (tag + "-win.bin")
    ffile = work / (tag + "-fifo.bin")
    par.write_bytes(params)
    buf.write_bytes(input_bytes)
    wfile.write_bytes(win)
    ffile.write_bytes(fifo)
    cmd = [a2emu, "--load", "main:0x{:x}:{}".format(start, driver),
           "--load", "main:0x10:{}".format(par),
           "--load", "main:0x2000:{}".format(buf),
           "--load", "main:0xc0d0:{}".format(wfile),
           "--load", "main:0xc500:{}".format(ffile),
           "--pc", "0x{:x}".format(start),
           "--halt-pc", "0x{:x}".format(done),
           "--max-cycles", "200000000",
           "--dump", "main:0x{:x}:16".format(dumps[0]),
           "--dump", "main:0x{:x}:27".format(dumps[1])]
    out = run(cmd)
    assert "HALT=HALT_PC" in out, out[-500:]
    (work / (tag + ".log")).write_text(out)
    return out


def cycles_of(a2emu, driver, start, done, work, tag, params, input_bytes,
              win, fifo):
    par = work / (tag + "-par.bin")
    buf = work / (tag + "-in.bin")
    wfile = work / (tag + "-win.bin")
    ffile = work / (tag + "-fifo.bin")
    par.write_bytes(params)
    buf.write_bytes(input_bytes)
    wfile.write_bytes(win)
    ffile.write_bytes(fifo)
    cmd = [a2emu, "--load", "main:0x{:x}:{}".format(start, driver),
           "--load", "main:0x10:{}".format(par),
           "--load", "main:0x2000:{}".format(buf),
           "--load", "main:0xc0d0:{}".format(wfile),
           "--load", "main:0xc500:{}".format(ffile),
           "--pc", "0x{:x}".format(start),
           "--halt-pc", "0x{:x}".format(done),
           "--max-cycles", "200000000"]
    plain = run(cmd)
    cycles = []
    for rep in (1, 2):
        prof = work / (tag + "-{}.json".format(rep))
        out = run(cmd + ["--profile", prof])
        assert out == plain, tag + " profile run changed output"
        data = json.loads(prof.read_text())
        cycles.append(sum(s["cycles"] for s in data["samples"]))
    assert cycles[0] == cycles[1], tag + " nondeterministic cycles"
    return cycles[0], plain


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--work", type=Path)
    args = ap.parse_args()
    work = args.work or ROOT / "build/a21870-mod-exec"
    work.mkdir(parents=True, exist_ok=True)

    a2emu = shutil.which("a2emu65")
    assert a2emu, "a2emu65 not on PATH"

    req, rsp, result = build_oracle(work)
    assert result == 0xCBF43926, hex(result)
    assert len(req) == 27 and len(rsp) == 14, (len(req), len(rsp))
    driver, start, done = build_smoke(work)
    mod_id = struct.unpack_from("<I", req, 8)[0]

    input_bytes = b"123456789"
    params = seed_params(mod_id, 9, 1)
    win = seed_window(len(rsp))
    fails = 0

    # positive case: exact request, parsed response, cycles x2
    out = run_case(a2emu, driver, start, done, work, "positive", params,
                   input_bytes, win, rsp)
    got_req = parse_dump(out, "main", 0x2100, len(req))
    res = parse_dump(out, "main", 0x20, 16)
    pos_status = res[0]
    ok = (pos_status == 0 and got_req == req and res[1] == len(req) and
          struct.unpack_from("<H", res, 2)[0] == crc16(req[:-2]) and
          struct.unpack_from("<I", res, 4)[0] == result and
          res[8] == len(rsp) and res[9] == 1)
    print("EMU(a2emu65) positive: status=%02x req_bytes=%s result=0x%08x "
          "rsp_len=%d rsp_crc_ok=%d -> %s" %
          (res[0], "exact" if got_req == req else "MISMATCH",
           struct.unpack_from("<I", res, 4)[0], res[8], res[9],
           "PASS" if ok else "FAIL"))
    fails += 0 if ok else 1
    cycles, _ = cycles_of(a2emu, driver, start, done, work, "positive",
                          params, input_bytes, win, rsp)
    print("EMU(a2emu65) positive cycles=%d (deterministic x2)" % cycles)

    negatives = [
        ("bad-crc", params, input_bytes,
         seed_window(len(rsp)),
         bytes(rsp[:10]) + bytes([rsp[10] ^ 0x55]) + bytes(rsp[11:]), 0xE4),
        ("short", params, input_bytes, seed_window(0), b"", 0xE3),
        ("no-card", seed_params(mod_id, 9, 1, magic=0x00), input_bytes,
         win, rsp, 0xE1),
        ("tx-stall", params, input_bytes, seed_window(len(rsp), txfree=0),
         rsp, 0xE2),
    ]
    neg_report = []
    for tag, p, buf, w, f, want in negatives:
        out = run_case(a2emu, driver, start, done, work, tag, p, buf, w, f)
        res = parse_dump(out, "main", 0x20, 16)
        good = res[0] == want and res[9] == 0
        fails += 0 if good else 1
        neg_report.append({"case": tag, "status": res[0], "want": want,
                           "what": STATUS[want], "pass": good})
        print("EMU(a2emu65) %-8s status=%02x (%s) -> %s" %
              (tag, res[0], STATUS.get(res[0], "?"), "PASS" if good else "FAIL"))

    report = {"task": "A2-1870", "kind": "EMU(a2emu65)",
              "oracle": {"req_bytes": len(req), "rsp_bytes": len(rsp),
                         "result": "0x%08x" % result},
              "positive": {"status": int(pos_status), "pass": bool(ok),
                           "cycles": cycles,
                           "request_bytes": len(req),
                           "response_len": len(rsp)},
              "negatives": neg_report}
    if args.json:
        args.json.write_text(json.dumps(report, indent=1) + "\n")
    print("test-a21870-65c02-mod-exec: %s" % ("PASS" if fails == 0 else "FAIL"))
    return 0 if fails == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
