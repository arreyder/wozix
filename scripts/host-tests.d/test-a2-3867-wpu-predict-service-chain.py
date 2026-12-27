#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3867: validated predictive WPU service-chain coordinator (HOST).

Builds and runs `firmware/wpu-rp2350/test/wpu_predict_chain_host_test.c`
against the unchanged A2-1869 predictor core, the A2-1879 GH20 firmware
port and the real Slot-1 fast-plane register model:

  * plain -O2 build x2 and ASan/UBSan build x2 (all deterministic);
  * every emitted ORACLE/VECTOR digest is independently recomputed here
    with Python zlib.crc32 / hashlib.sha256;
  * the clean chain must show 3/3 prepared specs served, 1 reactive
    fallback, 3 early starts, 0 wasted results and 0 predictor
    disagreements, matching the GH20 accepted count;
  * hazards (stale generation write, wrong-owner poison, identity/size
    miss, not-ready ticket, flush, unsupported copy) are asserted by the
    C test to fail closed and recompute exact bytes.

Pure host: 0 MAME boots, 0 Docker, no USB/card/hardware access.
"""
import hashlib
import re
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "build" / "a23867-service-chain"
CC = "gcc"
SRC = [
    "firmware/wpu-rp2350/wpu_predict_chain.c",
    "firmware/wpu-rp2350/wpu_gh20_predict.c",
    "firmware/wpu-rp2350/src/wpu_a2pico2_slot1_fast.c",
    "tools/wpu-predictor/wpu_predictor.c",
    "firmware/wpu-rp2350/test/wpu_predict_chain_host_test.c",
]
INC = [
    "-Itools/wpu-predictor",
    "-Ifirmware/wpu-rp2350",
    "-Ifirmware/wpu-rp2350/include",
]
COMMON = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic",
          "-DWPU_GH20_PREDICT=1"] + INC + SRC + ["-lm"]
PLAIN = ["-O2"] + COMMON
ASAN = ["-O1", "-g", "-fsanitize=address,undefined",
        "-fno-sanitize-recover=all"] + COMMON


def fill_data(n, seed):
    return bytes((((i * 37) + (seed * 11) + ((i >> 3) * 5)) & 0xFF)
                 for i in range(n))


def build(out, flags):
    p = subprocess.run([CC] + flags + ["-o", str(out)], cwd=str(ROOT),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True, timeout=120)
    if p.returncode != 0:
        raise RuntimeError("compile failed: %s\n%s" %
                           (" ".join([CC] + flags), p.stdout[-4000:]))
    return out


def run(binary):
    p = subprocess.run([str(binary)], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, text=True, timeout=120)
    if p.returncode != 0:
        raise RuntimeError("%s rc=%d\nstdout:\n%s\nstderr:\n%s" %
                           (binary.name, p.returncode,
                            p.stdout[-4000:], p.stderr[-4000:]))
    for bad in ("AddressSanitizer", "UndefinedBehaviorSanitizer",
                "runtime error"):
        if bad in p.stderr or bad in p.stdout:
            raise RuntimeError("%s sanitizer output: %s" %
                               (binary.name, p.stderr[-2000:]))
    return p.stdout


def verify_output(text):
    checks_m = None
    stats = None
    footprint = None
    oracle_labels = set()
    vector_labels = set()
    n_oracle = 0
    for line in text.splitlines():
        if line.startswith("ORACLE "):
            m = re.match(r"^ORACLE (\S+) (crc32|sha256) (\d+) (\d+) "
                         r"([0-9a-f]+)$", line)
            if not m:
                raise RuntimeError("bad ORACLE line: %r" % line)
            label, algo, n_s, seed_s, got = m.groups()
            n, seed = int(n_s), int(seed_s)
            data = fill_data(n, seed)
            if algo == "crc32":
                want = "%08x" % (zlib.crc32(data) & 0xFFFFFFFF)
                # Coordinator/WPU CRC32 bytes are little-endian.
                want = bytes.fromhex(want)[::-1].hex()
            else:
                want = hashlib.sha256(data).hexdigest()
            if got != want:
                raise RuntimeError("oracle mismatch %s: got=%s want=%s" %
                                   (label, got, want))
            oracle_labels.add(label)
            n_oracle += 1
        elif line.startswith("VECTOR "):
            m = re.match(r"^VECTOR (\S+) (crc32|sha256) (\S+) "
                         r"([0-9a-f]+)$", line)
            if not m:
                raise RuntimeError("bad VECTOR line: %r" % line)
            label, algo, text_data, got = m.groups()
            raw = text_data.encode("ascii")
            if algo == "crc32":
                want = bytes.fromhex("%08x" % (zlib.crc32(raw) & 0xFFFFFFFF))
                want = want[::-1].hex()
            else:
                want = hashlib.sha256(raw).hexdigest()
            if got != want:
                raise RuntimeError("vector mismatch %s: got=%s want=%s" %
                                   (label, got, want))
            vector_labels.add(label)
        elif line.startswith("STATS chain "):
            stats = dict(kv.split("=", 1) for kv in line.split()[2:])
        elif line.startswith("FOOTPRINT "):
            footprint = dict(kv.split("=", 1) for kv in line.split()[1:])
        elif line.startswith("A2-3867 service-chain tests:"):
            m = re.match(r"^A2-3867 service-chain tests: (\d+) checks, "
                         r"(\d+) failures$", line)
            if not m:
                raise RuntimeError("bad summary line: %r" % line)
            checks_m = (int(m.group(1)), int(m.group(2)))
    if checks_m is None:
        raise RuntimeError("missing C test summary line")
    checks, failures = checks_m
    if failures != 0 or checks < 170:
        raise RuntimeError("C test summary: checks=%d failures=%d" %
                           (checks, failures))
    want_stats = {
        "prepared": "3", "served": "3", "recomputed": "1",
        "early_starts": "3", "wasted": "0", "disagreements": "0",
        "predictor_specs": "3", "predictor_accepted": "3",
    }
    if stats != want_stats:
        raise RuntimeError("chain stats mismatch: got=%r want=%r" %
                           (stats, want_stats))
    if footprint is None or int(footprint["chain"]) <= 0:
        raise RuntimeError("missing footprint line")
    required_oracle = {
        "chain-0-crc32", "chain-1-sha256", "chain-2-crc32",
        "chain-3-sha256", "stale-sha256", "owner-sha256",
        "identity-miss-sha256", "size-miss-sha256", "not-ready-sha256",
        "flush-sha256", "stream-crc-1", "stream-sha-1",
        "stream-crc-512", "stream-sha-512", "stream-crc-4096",
        "stream-sha-4096", "stream-crc-4097", "stream-sha-4097",
    }
    missing = required_oracle - oracle_labels
    if missing:
        raise RuntimeError("missing oracle labels: %s" % sorted(missing))
    if not {"vector-crc32", "vector-sha256"} <= vector_labels:
        raise RuntimeError("missing known-vector checks")
    return {"checks": checks, "oracle": n_oracle,
            "footprint": footprint, "stats": stats}


def main():
    WORK.mkdir(parents=True, exist_ok=True)
    print("== A2-3867 service-chain: build (plain + ASan/UBSan) ==")
    plain = build(WORK / "test_plain", PLAIN)
    asan = build(WORK / "test_asan", ASAN)
    print("== A2-3867 service-chain: run (plain x2, ASan/UBSan x2) ==")
    outs = [run(plain), run(plain), run(asan), run(asan)]
    if not all(o == outs[0] for o in outs[1:]):
        raise RuntimeError("non-deterministic C test output across runs")
    info = verify_output(outs[0])
    print("  checks=%d oracle_vectors=%d footprint=%s" %
          (info["checks"], info["oracle"], info["footprint"]))
    print("  chain stats=%s" % info["stats"])
    print("A2-3867 service-chain host gate: PASS "
          "(plain x2 + ASan/UBSan x2, %d oracle vectors)" %
          (info["oracle"] + 2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
