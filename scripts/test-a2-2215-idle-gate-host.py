#!/usr/bin/env python3
"""A2-2370: pure-HOST regression for the A2-2215 idle-gate symbol resolver.

The idle gate must derive IDLE_PROC bounds, POLL_SYSCALL and TIMER_ISR_MB
from the direct-kernel Merlin listing.  A2-2218's +5-byte MAIN_IRQ_SHIM
fix shifted IDLE_PROC $A2AE->$A2B3 and POLL_SYSCALL $407E->$4083; stale
hard-coded addresses silently counted zero polls and under-reported idle
occupancy (63.9% instead of 85.3% on current main).

Runs with `python3 -I -B`; missing/ambiguous symbols fail closed (exit 2
in the gate), never PASS or SKIP.  0 MAME boots, 0 guest bytes.
"""
import importlib.util
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GATE = os.path.join(ROOT, "scripts", "check-a2-2215-idle-sim.py")
MODNAME = "check_a2_2215_idle_sim"

spec = importlib.util.spec_from_file_location(MODNAME, GATE)
if spec is None or spec.loader is None:
    sys.exit("test-a2-2215-idle-gate-host: cannot load gate")
gate = importlib.util.module_from_spec(spec)
sys.modules[MODNAME] = gate
spec.loader.exec_module(gate)

checks = 0
failed = []


def ck(ok, what, detail=""):
    global checks
    checks += 1
    print("  %s %s%s" % ("ok  " if ok else "FAIL", what,
                         "" if not detail else ": " + str(detail)))
    if not ok:
        failed.append(what)


def listing_text(idle_lo, idle_hi, poll, mb):
    return "\n".join([
        "   IDLE_PROC_LEN = ozunid_962-IDLE_PROC",
        "   IDLE_PROC =   $%04X" % idle_lo,
        "   ozunid_962 =   $%04X" % idle_hi,
        "   POLL_SYSCALL =   $%04X" % poll,
        "   TIMER_ISR_MB =   $%04X" % mb,
    ]) + "\n"


with tempfile.TemporaryDirectory(prefix="a2-2370-idle-gate-") as td:
    old = os.path.join(td, "old.lst")
    with open(old, "w") as f:
        f.write(listing_text(0xA2AE, 0xA2CE, 0x407E, 0x2C03))
    sym = gate.parse_idle_symbols(old)
    ck((sym["IDLE_PROC"], sym["IDLE_PROC_END"], sym["POLL_SYSCALL"],
        sym["poll_addr"], sym["mb_addr"]) ==
       (0xA2AE, 0xA2CE, 0x407E, "407E", "2C06"),
       "old layout resolves IDLE_PROC $A2AE-$A2CE / POLL $407E / MB 2C06", sym)

    new = os.path.join(td, "new.lst")
    with open(new, "w") as f:
        f.write(listing_text(0xA2B3, 0xA2D3, 0x4083, 0x2C03))
    sym = gate.parse_idle_symbols(new)
    ck((sym["IDLE_PROC"], sym["IDLE_PROC_END"], sym["POLL_SYSCALL"],
        sym["poll_addr"], sym["mb_addr"]) ==
       (0xA2B3, 0xA2D3, 0x4083, "4083", "2C06"),
       "A2-2218 +5 layout resolves shifted IDLE_PROC/POLL", sym)

    prof = os.path.join(td, "idle.prof")
    with open(prof, "w") as f:
        f.write("u A2B3 90\nu A2D3 10\nk 2C03 10\n")
    occ = gate.occupancy(prof, sym["IDLE_PROC"], sym["IDLE_PROC_END"])
    ck(occ == {"total": 110, "idle": 90,
               "by_context": {"u": 100, "k": 10}},
       "occupancy counts shifted IDLE_PROC and excludes IDLE_PROC_END", occ)

    runlog = os.path.join(td, "idle.run")
    with open(runlog, "w") as f:
        f.write("COUNT poll 12\nCOUNT mb 60\n")
    ck(gate.read_counts(runlog) == {"poll": 12, "mb": 60},
       "count parser reads poll/mb")

    def expect_value_error(text, label):
        path = os.path.join(td, label + ".lst")
        with open(path, "w") as f:
            f.write(text)
        try:
            gate.parse_idle_symbols(path)
        except ValueError:
            return True
        return False

    base = listing_text(0xA2B3, 0xA2D3, 0x4083, 0x2C03)
    ck(expect_value_error(base.replace("IDLE_PROC =", "NOT_IDLE ="),
                          "missing_idle"),
       "missing IDLE_PROC fails closed")
    ck(expect_value_error(base.replace("POLL_SYSCALL =", "NOT_POLL ="),
                          "missing_poll"),
       "missing POLL_SYSCALL fails closed")
    ck(expect_value_error(base.replace("IDLE_PROC_LEN", "IDLE_LEN"),
                          "missing_bounds"),
       "missing IDLE_PROC_LEN fails closed")
    ck(expect_value_error(listing_text(0xA2B3, 0xA2F4, 0x4083, 0x2C03),
                          "bad_range"),
       "oversized/wrapped IDLE_PROC range fails closed")

    missing_json = os.path.join(td, "missing.json")
    cp = subprocess.run(
        [sys.executable, "-I", "-B", GATE,
         "--sim", sys.executable, "--sp", new, "--image", new,
         "--listing", os.path.join(td, "nope.lst"), "--out", td,
         "--json", missing_json],
        capture_output=True, timeout=30)
    ck(cp.returncode == 2 and not os.path.exists(missing_json),
       "CLI missing listing exits 2 and writes no PASS JSON", cp.returncode)

print("test-a2-2215-idle-gate-host: PASS=%d FAIL=%d"
      % (checks - len(failed), len(failed)))
if failed:
    for name in failed:
        print("  failed: " + name)
    sys.exit(1)
sys.exit(0)
