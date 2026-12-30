#!/usr/bin/env python3
"""A2-3684: 65C02 guest streaming probe through vrEmu6502 + the real
Slot-1 fast-plane model (tests/wpu_slot1_sim.c).

Runs bench/wpu_slot1_stream.s, which streams a deterministic
300-byte payload (byte[i] = (0x11 + 29*i) & $FF):
  SHA-256 INIT(7)/UPDATE(65)/UPDATE(0)/FINAL(228),
  CRC-32 INIT(0)/UPDATE(64)/FINAL(236), one-shot CRC-32(300),
  then a streamless SHA-256 UPDATE expecting ERR_NO_STREAM.
Digests are compared against hashlib/binascii oracles.

usage: test_wpu_slot1_stream65.py --bin BIN --lbl LBL --sim SIM
       [--work DIR] [--json FILE]
"""
import argparse
import binascii
import hashlib
import json
import os
import re
import subprocess
import sys


def run(cmd, timeout=300):
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    if r.returncode != 0:
        raise RuntimeError("command failed %s\n%s\n%s" % (cmd, r.stdout, r.stderr))
    return r.stdout


def parse_lbl(text, name):
    m = re.search(r"al\s+([0-9A-Fa-f]+)\s+\.?" + re.escape(name) + r"\b",
                  text)
    if not m:
        raise RuntimeError("label %s missing from ld65 label file" % name)
    return int(m.group(1), 16)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bin", required=True)
    ap.add_argument("--lbl", required=True)
    ap.add_argument("--sim", required=True)
    ap.add_argument("--work", default="build/slot1-stream-test")
    ap.add_argument("--json", default=None)
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    labels = {n: parse_lbl(open(a.lbl).read(), n)
              for n in ("start", "stream_done")}
    if labels["start"] != 0x0800:
        raise RuntimeError("start is $%04X, expected $0800" % labels["start"])
    cmd = [a.sim, "--bin", a.bin,
           "--entry", hex(labels["start"]),
           "--halt", hex(labels["stream_done"]),
           "--present", "1", "--dump", "0x7100:72",
           "--max-cycles", "300000000"]
    j = json.loads(run(cmd))
    if a.json:
        with open(a.json, "w") as f:
            json.dump(j, f, indent=1, sort_keys=True)
    if j.get("halt") != "HALT_PC":
        raise RuntimeError("simulator did not halt at stream_done: %r" % j)
    out = bytes.fromhex(j["out_hex"])
    payload = bytes((0x11 + 0x1D * i) & 0xFF for i in range(300))
    want_sha = hashlib.sha256(payload).digest()
    want_crc = (binascii.crc32(payload) & 0xFFFFFFFF).to_bytes(4, "little")
    checks = []

    def check(ok, what):
        checks.append(ok)
        print("  %s %s" % ("ok" if ok else "FAIL", what))
        if not ok:
            raise RuntimeError("stream65 check failed: %s\nj=%r" % (what, j))

    check(j["probe_caps"] == 0x1F, "CAPS advertises STREAM (0x1F)")
    check(out[0x00:0x20] == want_sha, "streamed SHA-256 digest exact")
    check(out[0x20:0x24] == want_sha[:4], "RESULT snapshot = digest[0..4]")
    check(out[0x24:0x28] == want_crc, "streamed CRC-32 exact")
    check(out[0x28:0x2C] == want_crc, "one-shot CRC-32 equals streamed CRC-32")
    check(j["status"] == (0x20 | 5), "streamless UPDATE status ERR|NO_STREAM")
    check(j["error"] == 5, "error code field = ERR_NO_STREAM(5)")
    print("test_wpu_slot1_stream65: %d checks, 0 failed" % len(checks))
    return 0


if __name__ == "__main__":
    sys.exit(main())
