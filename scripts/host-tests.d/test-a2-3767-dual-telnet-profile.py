#!/usr/bin/env python3
# a2-host-only: yes
"""A2-3767: pure-HOST regression for the dual-telnet latency profiler.

0 boots, 0 guest bytes: exercises W5CMD/W5KEY parsing, nearest-rank
min/median/p95/max statistics, interval containment, the deterministic
condition plan (including identical tmpfs/Minix2 payload paths), fail-closed
sample/timeout checks, and the CLI's plan/missing-image paths.
"""
import importlib.util
import json
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts" / "profile-dual-telnet-latency.py"
spec = importlib.util.spec_from_file_location("profile_dual_telnet", SCRIPT)
P = importlib.util.module_from_spec(spec)
spec.loader.exec_module(P)

checks = 0
failed = []


def ck(cond, what, detail=""):
    global checks
    checks += 1
    print("  %s %s%s" % ("ok  " if cond else "FAIL", what,
                         "" if not detail else ": " + str(detail)))
    if not cond:
        failed.append(what)


def raises(fn, exc=P.ProfileError):
    try:
        fn()
    except exc:
        return True
    except Exception:
        return False
    return False


# nearest-rank min/median/p95/max, matching scripts/a2_typist.py.
vals = [P.a2_typist.CYCLES_PER_S * i for i in range(1, 101)]
st = P.stats_from_cycles(vals, required=100)
ck((st["n"], st["min_ms"], st["median_ms"], st["p95_ms"], st["max_ms"]) ==
   (100, 1000.0, 50000.0, 95000.0, 100000.0),
   "min/median/p95/max nearest-rank of 1..100 guest seconds", st["median_ms"])
ck(st["raw_cycles"] == [P.a2_typist.CYCLES_PER_S * i for i in range(1, 101)],
   "raw cycles retained for audit")
ck(raises(lambda: P.stats_from_cycles([1] * 29, required=30)),
   "fewer than N samples fails closed")
ck(raises(lambda: P.stats_from_cycles([1] * 30, required=30, timeouts=1)),
   "timeout count fails closed")
ck(raises(lambda: P.stats_from_cycles([1] * 29 + [None], required=30)),
   "T marker fails closed")
ck(raises(lambda: P.stats_from_cycles([], required=1)), "empty samples fail closed")

# W5CMD / W5KEY parsers.
log = ("W5CMD 0 port=23 n=3 timeouts=0 pairs=100:200,300:T,500:600\n"
       "W5CMD 1 port=23 n=1 timeouts=0 pairs=9:10\n"
       "W5KEY 0 port=23 n=2 pairs=1:5,2:T\n")
cmds = P.parse_w5_pairs(log, "W5CMD")
ck(cmds[0]["pairs"] == [(100, 200), (300, None), (500, 600)] and
   cmds[1]["pairs"] == [(9, 10)], "W5CMD parse (start:cycles, T timeout)")
keys = P.parse_w5_pairs(log, "W5KEY")
ck(keys[0]["pairs"] == [(1, 5), (2, None)], "W5KEY parse (start:cycles / T)")
ck(raises(lambda: P.parse_w5_pairs(
    "W5CMD 0 port=23 n=2 timeouts=0 pairs=1:2\n", "W5CMD")),
   "declared n vs pairs mismatch fails closed")
ck(raises(lambda: P.parse_w5_pairs(
    "W5CMD 0 port=23 n=1 timeouts=0 pairs=1\n", "W5CMD")),
   "malformed pair fails closed")

# Fully-contained background-window overlap filter.
wins = [(100, 200), (300, 400)]
pairs = [(100, 100), (150, 50), (150, 51), (300, 100), (350, 10),
         (399, 2), (250, 10), (99, 1), (300, None)]
got = P.pairs_inside_windows(pairs, wins)
ck(got == [(100, 100), (150, 50), (300, 100), (350, 10)],
   "samples fully contained in a background window only", got)
ck(P.background_windows([(0, 10), (20, None), (30, 0), (40, 5)]) ==
   [(0, 10), (40, 45)], "background windows exclude T/zero")

# The keystroke line and the deterministic payload are fixed by the plan.
line, token = P.make_keystroke_line(30)
ck(len(line) == 32 and line == "echo " + token,
   "keystroke line covers N>=30 typed chars", len(line))
keys_bytes = (line + "\r").encode("ascii")
ck(len(P.a2_typist.timed_keys(keys_bytes)) == len(line) + 1,
   "timed keys include the chars plus CR")
good_typ = ("W5TYPE 0 port=23 keys=3 sent=3 timeouts=0 bursts=0 hung=0 lat=1,2,3\n")
P.check_typist(good_typ, 0, b"ab\r")
ck(True, "complete typist accepted")
bad_typ = ("W5TYPE 0 port=23 keys=3 sent=2 timeouts=0 bursts=0 hung=0 lat=1,2\n")
ck(raises(lambda: P.check_typist(bad_typ, 0, b"ab\r")),
   "incomplete typist rejected")
to_typ = ("W5TYPE 0 port=23 keys=3 sent=3 timeouts=1 bursts=0 hung=0 lat=1,2,3\n")
ck(raises(lambda: P.check_typist(to_typ, 0, b"ab\r")),
   "typist timeout rejected")

payload = P.build_payload(4096)
ck(len(payload) == 4096 and payload == P.build_payload(4096),
   "payload deterministic, 4 KiB")
ck(P.sha256_bytes(payload) ==
   "4e441a3533bb2c10cd5649981d395744213e09a336746b5a3458fee4057205ec",  # pin-ok: deterministic 4 KiB profile payload SHA-256
   "payload SHA-256 pinned")
plan = P.condition_plan(30, len(payload), payload)
ids = [c["id"] for c in plan["concurrent"]["conditions"]]
ck(ids == ["concurrent_sha256sum_tmpfs", "concurrent_sha256sum_minix2",
           "concurrent_crc32_tmpfs", "concurrent_crc32_minix2"],
   "all four concurrent tool/filesystem conditions planned", ids)
ck(all(c["id"].endswith(("_tmpfs", "_minix2")) for c in plan["concurrent"]["conditions"]),
   "concurrent conditions cover tmpfs and Minix2")
ck(plan["payload"]["path"] == P.PAYLOAD_PATH and
   plan["payload"]["tmpfs_path"] == P.TMPFS_PATH and
   plan["payload"]["bytes"] == 4096 and
   plan["payload"]["sha256"] == P.sha256_bytes(payload),
   "concurrent conditions share identical payload metadata")
ck(plan["idle"]["builtin_true"]["command"] == "true" and
   "msh builtin" in plan["idle"]["builtin_true"]["note"] and
   plan["idle"]["external_echo"]["command"] == "echo A23767B" and
   plan["idle"]["external_pwd"]["command"] == "pwd",
   "msh builtin vs external echo/pwd labelled correctly")
ck(plan["samples_required"] == 30 and
   plan["concurrent"]["foreground_probes"] >= 30 and
   plan["concurrent"]["background_repeats"] >= 2,
   "N>=30 samples per condition planned")

# CLI: plan JSON works with 0 boots and no card; missing image fails closed.
with tempfile.TemporaryDirectory(prefix="a2-3767-profile-test-") as td:
    tdp = Path(td)
    pj = tdp / "plan.json"
    cp = subprocess.run(
        [sys.executable, "-I", "-B", str(SCRIPT), "--plan-json", str(pj)],
        capture_output=True, text=True, timeout=60)
    doc = json.loads(pj.read_text()) if pj.exists() else None
    ck(cp.returncode == 0 and doc is not None and
       doc["schema"] == "a2-dual-telnet-profile-plan-v1" and
       doc["samples_required"] == 30,
       "CLI --plan-json writes plan (0 boots)", cp.stderr[-200:])
    cp = subprocess.run(
        [sys.executable, "-I", "-B", str(SCRIPT), "--samples", "29",
         "--plan-json", str(tdp / "bad.json")],
        capture_output=True, text=True, timeout=60)
    ck(cp.returncode == 2 and "samples must be >= 30" in cp.stderr,
       "CLI rejects N < 30", (cp.returncode, cp.stderr.strip()))
    cp = subprocess.run(
        [sys.executable, "-I", "-B", str(SCRIPT), "--image",
         str(tdp / "missing.hdv"), "--out", str(tdp / "out")],
        capture_output=True, text=True, timeout=60)
    ck(cp.returncode == 2 and "image not found" in cp.stderr,
       "CLI missing image fails closed rc 2", (cp.returncode, cp.stderr.strip()))

print("test-a2-3767-dual-telnet-profile: PASS=%d FAIL=%d" %
      (checks - len(failed), len(failed)))
sys.exit(1 if failed else 0)
