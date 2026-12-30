#!/usr/bin/env python3
"""check_flight_recorder_mame.py — independent MAME 0.285 oracle check
for the GitHub #51 flight recorder (A2-3799).

Converts internal/prof/testdata/proftest.trace (a retained MAME trace:
one opcode-fetch line per instruction plus @R/@W watchpoint lines) into a
strict a2trace_v1 file, then compares:

  * `a2trace hwprofile --json` counters against an independently computed
    Python oracle from the same MAME trace lines (bank changes, unknown
    banks, slot accesses, 4 KiB range hits, instruction fetches, dropped
    events, top PCs);
  * `--sync-source` gating: no PC hotspots without an explicit reliable
    SYNC source; PID attribution is always unavailable (no process map);
  * `a2trace hwcrash --json` bounded pre-event window around the IRQ
    interruption recorded in the MAME trace, plus an address/RW trigger.

Usage: check_flight_recorder_mame.py <a2trace> <proftest.trace> <workdir>
"""
from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mame_trace_to_a2tr import (  # noqa: E402
    FLAG_IRQ,
    FLAG_IOSEL,
    FLAG_MARKER,
    FLAG_RESET,
    FLAG_SYNC,
    FLAG_WRITE,
    parse_mame_trace,
    write_a2tr,
)

RANGE_BINS = 16
SLOTS = 8


def slot_of(addr: int) -> int | None:
    if 0xC080 <= addr <= 0xC0FF:
        return (addr - 0xC080) >> 4
    if 0xC100 <= addr <= 0xC7FF:
        return ((addr - 0xC100) >> 8) + 1
    return None


def oracle_profile(events, initial_known: bool, initial_bank: int, top_n: int):
    out = {
        "records": len(events),
        "samples": len(events),
        "bus_events": 0,
        "marker_events": 0,
        "dropped_header": 0,
        "overflow_markers": 0,
        "dropped_events": 0,
        "initial_known": int(initial_known),
        "initial": initial_bank if initial_known else 0,
        "bank_known": int(initial_known),
        "bank": initial_bank if initial_known else 0,
        "bank_changes": 0,
        "unknown_bank_writes": 0,
        "unknown_bank_accesses": 0,
        "io_page_events": 0,
        "reset_events": 0,
        "instruction_fetches": 0,
        "slot_reads": [0] * SLOTS,
        "slot_writes": [0] * SLOTS,
        "range_hits": [0] * RANGE_BINS,
    }
    pc_hist = {}
    for _cyc, addr, data, flags in events:
        if flags & FLAG_MARKER:
            out["marker_events"] += 1
            continue
        out["bus_events"] += 1
        if flags & FLAG_SYNC:
            out["instruction_fetches"] += 1
            pc_hist[addr] = pc_hist.get(addr, 0) + 1
        if flags & FLAG_RESET:
            out["reset_events"] += 1
        if (addr & 0xF000) == 0xC000:
            out["io_page_events"] += 1
        out["range_hits"][(addr >> 12) & 0xF] += 1
        slot = slot_of(addr)
        if slot is not None:
            if flags & FLAG_WRITE:
                out["slot_writes"][slot] += 1
            else:
                out["slot_reads"][slot] += 1
        if addr == 0xC073 and (flags & FLAG_WRITE):
            if (data & 0x80) == 0:
                if not out["bank_known"] or out["bank"] != data:
                    out["bank_changes"] += 1
                out["bank_known"] = 1
                out["bank"] = data
            else:
                out["unknown_bank_writes"] += 1
                out["bank_known"] = 0
                out["bank"] = 0
        if (not out["bank_known"]) and 0x0200 <= addr <= 0xBFFF:
            out["unknown_bank_accesses"] += 1
    top_pcs = sorted(pc_hist.items(), key=lambda kv: (-kv[1], kv[0]))[:top_n]
    out["top_pcs"] = [{"pc": f"0x{pc:04x}", "count": n} for pc, n in top_pcs]
    hot = [(i, hits) for i, hits in enumerate(out["range_hits"]) if hits]
    hot.sort(key=lambda kv: (-kv[1], kv[0]))
    out["hot_ranges"] = [
        {"base": f"0x{i << 12:04x}", "hits": hits} for i, hits in hot[:top_n]
    ]
    return out, pc_hist


def flag_tags(flags: int) -> str:
    table = [
        (FLAG_WRITE, "write"),
        (FLAG_SYNC, "sync"),
        (FLAG_IRQ, "irq"),
        (FLAG_RESET, "reset"),
        (FLAG_IOSEL, "iosel"),
        (0x20, "devsel"),
        (FLAG_MARKER, "marker"),
    ]
    tags = [name for bit, name in table if flags & bit]
    return ",".join(tags) if tags else "rd"


def run_cmd(cmd):
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(
            f"command failed ({proc.returncode}): {' '.join(map(str, cmd))}\n"
            f"stdout:\n{proc.stdout}\nstderr:\n{proc.stderr}"
        )
    return proc.stdout


def check_hwprofile(a2trace: Path, tr: Path, events, initial_known, initial_bank):
    top_n = 6
    args = [
        str(a2trace), "hwprofile", str(tr), "--json", "--top", str(top_n),
        "--sync-source", "emu-oracle",
    ]
    if initial_known:
        args += ["--initial-bank", str(initial_bank)]
    doc = json.loads(run_cmd(args))
    exp, _pc = oracle_profile(events, initial_known, initial_bank, top_n)

    for key in (
        "records", "samples", "bus_events", "marker_events",
        "dropped_header", "overflow_markers", "dropped_events",
        "slot_reads", "slot_writes", "range_hits",
        "io_page_events", "reset_events", "instruction_fetches",
    ):
        assert doc[key] == exp[key], f"hwprofile {key}: {doc[key]} != {exp[key]}"
    bank = doc["bank"]
    assert bank == {
        "initial_known": exp["initial_known"],
        "initial": exp["initial"],
        "final_known": exp["bank_known"],
        "final": exp["bank"],
        "changes": exp["bank_changes"],
        "unknown_writes": exp["unknown_bank_writes"],
        "unknown_accesses": exp["unknown_bank_accesses"],
    }, f"hwprofile bank mismatch: {bank}"
    assert doc["hot_ranges"] == exp["hot_ranges"], "hot_ranges mismatch"
    assert doc["top_pcs"] == exp["top_pcs"], "top_pcs mismatch"
    assert doc["pc_attribution"] == "emu-oracle"
    assert doc["pc_attribution_reason"] == "reliable-sync"
    assert doc["pid_attribution"] == "unavailable"
    assert doc["pid_attribution_reason"] == "no-process-map"
    assert doc["reset_retention"] == (
        "ring-and-counters-retained-across-cpu-res-cleared-on-fpga-reset"
    )
    assert doc["reset_retention_limits"] == (
        "CPU RES is recorded, never clears state; FPGA reset_n/clear "
        "clears ring and counters; hardware profile counters wrap at "
        "2^16, tap cycle/overflow at 2^32; HOST replay counters are 64-bit"
    )
    for item in doc["top_pcs"]:
        assert set(item.keys()) == {"pc", "count"}, "PID leaked into PC hot list"
    return doc


def check_hwprofile_gating(a2trace: Path, tr: Path, events):
    # No --sync-source: PC hotspots must be withheld.
    doc = json.loads(run_cmd([str(a2trace), "hwprofile", str(tr), "--json",
                              "--initial-bank", "0", "--top", "3"]))
    assert doc["pc_attribution"] == "unavailable"
    assert doc["pc_attribution_reason"] == "no-reliable-sync-source"
    assert doc["top_pcs"] == []
    assert doc["pid_attribution"] == "unavailable"
    # Unknown initial bank (no --initial-bank): conservative unknown count.
    exp, _ = oracle_profile(events, False, 0, 3)
    doc2 = json.loads(run_cmd([str(a2trace), "hwprofile", str(tr), "--json",
                               "--top", "3"]))
    assert doc2["bank"]["initial_known"] == 0
    assert (doc2["bank"]["unknown_accesses"] ==
            exp["unknown_bank_accesses"])
    assert doc2["bank"]["unknown_accesses"] > 0
    assert doc2["bank"]["changes"] == exp["bank_changes"]
    assert doc2["pc_attribution"] == "unavailable"
    return doc2


def check_hwcrash(a2trace: Path, tr: Path, events, mode_args, match_fn):
    before, after = 2, 2
    doc = json.loads(run_cmd([
        str(a2trace), "hwcrash", str(tr), "--json",
        "--before", str(before), "--after", str(after), *mode_args,
    ]))
    assert doc["verdict"] == "triggered", f"hwcrash verdict: {doc}"
    abs_cycles = []
    total = 0
    prev = None
    for cyc, _addr, _data, _flags in events:
        delta = 0 if prev is None else cyc - prev
        prev = cyc
        total += delta
        abs_cycles.append(total)
    ti = None
    for i, (_cyc, addr, data, flags) in enumerate(events):
        if flags & FLAG_MARKER:
            continue
        if match_fn(addr, data, flags):
            ti = i
            break
    assert ti is not None
    assert doc["trigger_index"] == ti, (doc["trigger_index"], ti)
    assert doc["trigger_abs_cycle"] == abs_cycles[ti]
    lo = max(0, ti - before)
    hi = min(len(events), ti + after + 1)
    window = doc["window"]
    assert len(window) == hi - lo
    for offset, rec in enumerate(window):
        idx = lo + offset
        cyc, addr, data, flags = events[idx]
        delta = 0 if idx == 0 else cyc - events[idx - 1][0]
        expected = {
            "index": idx,
            "abs_cycle": abs_cycles[idx],
            "delta_cycles": delta,
            "address": f"0x{addr:04x}",
            "data": f"0x{data:02x}",
            "flags": f"0x{flags:02x}",
            "tags": flag_tags(flags),
        }
        assert rec == expected, f"hwcrash window[{offset}]: {rec} != {expected}"
    return doc, ti


def main(argv):
    if len(argv) != 4:
        sys.stderr.write(
            f"usage: {argv[0]} <a2trace> <proftest.trace> <workdir>\n"
        )
        return 2
    a2trace = Path(argv[1]).resolve()
    trace = Path(argv[2]).resolve()
    work = Path(argv[3])
    work.mkdir(parents=True, exist_ok=True)
    events, initial_bank, n_inst = parse_mame_trace(trace)
    if not events:
        sys.stderr.write("flight-recorder-mame: FAIL no MAME events\n")
        return 1
    tr = work / "proftest.a2tr"
    write_a2tr(tr, events)
    verify = run_cmd([str(a2trace), "verify", str(tr)])
    assert verify.startswith("verdict=ok "), verify

    prof = check_hwprofile(a2trace, tr, events, True, initial_bank)
    check_hwprofile_gating(a2trace, tr, events)

    irq_doc, irq_ti = check_hwcrash(
        a2trace, tr, events, ["--initial-bank", "0"],
        lambda _a, _d, f: bool(f & FLAG_IRQ),
    )
    c073_doc, c073_ti = check_hwcrash(
        a2trace, tr, events,
        ["--initial-bank", "0", "--trigger-addr", "0xC073",
         "--trigger-rw", "write"],
        lambda a, _d, f: a == 0xC073 and bool(f & FLAG_WRITE),
    )
    assert irq_doc["window"], "empty IRQ crash window"
    assert c073_doc["window"], "empty C073 crash window"
    assert irq_doc["unknown_bank_accesses"] == 0
    assert c073_doc["unknown_bank_accesses"] == 0
    assert c073_doc["dropped_events"] == 0
    # The oracle's first C073 write is 3 (0 -> 3).
    assert events[c073_ti][2] == 0x03 and events[c073_ti][3] & FLAG_WRITE
    assert prof["bank"]["changes"] == 2
    assert prof["bank"]["final_known"] == 1 and prof["bank"]["final"] == 0
    top = prof["top_pcs"][0] if prof["top_pcs"] else {"pc": "none", "count": 0}
    print(
        "flight-recorder-mame: PASS "
        f"events={len(events)} instructions={n_inst} "
        f"bank_changes={prof['bank']['changes']} "
        f"slot_reads={prof['slot_reads']} "
        f"top_pc={top['pc']}({top['count']}) "
        f"irq_trigger={irq_ti} c073_trigger={c073_ti}"
    )
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except AssertionError as exc:
        sys.stderr.write(f"flight-recorder-mame: FAIL {exc}\n")
        sys.exit(1)
    except (RuntimeError, ValueError, OSError) as exc:
        sys.stderr.write(f"flight-recorder-mame: FAIL {exc}\n")
        sys.exit(1)
