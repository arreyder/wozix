#!/usr/bin/env python3
"""mame_trace_to_a2tr.py — convert a retained MAME 0.285 opcode/watchpoint
trace into an a2trace_v1 file for HOST flight-recorder replay.

Input format (e.g. internal/prof/testdata/proftest.trace):
  @S ... rwbank=<hex>              snapshot (initial RAMWorks bank)
  <cyc>|<op>|...|<operand>|<disasm>  one opcode-fetch line per instruction;
                                     the token ending in ':' in the last
                                     field is the PC; opcode is stored as
                                     the event data byte and A2F_FLAG_SYNC
                                     is asserted (MAME emulator oracle)
  @R <cyc> <addr> <data>            watchpoint read ($C0xx -> IOSEL)
  @W <cyc> <addr> <data>            watchpoint write
  (interrupted at ..., IRQ n)       annotation: the next event carries
                                     A2F_FLAG_IRQ

The injected SYNC flag is an emulator-oracle observation, never a
silicon-sensed signal (A2-1827 visibility matrix). `a2trace hwprofile`
still withholds PC attribution unless `--sync-source emu-oracle` is
passed. File order is chronological and preserved.

Usage:
  mame_trace_to_a2tr.py <mame.trace> <out.a2tr> [--capacity N]
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

MAGIC = 0x32525441  # "A2TR" little-endian
FLAG_WRITE = 0x01
FLAG_SYNC = 0x02
FLAG_IRQ = 0x04
FLAG_RESET = 0x08
FLAG_IOSEL = 0x10
FLAG_DEVSEL = 0x20
FLAG_MARKER = 0x40


def parse_mame_trace(path: Path):
    """Return (events, initial_rwbank, n_inst).

    events: list of (absolute_mame_cycle, addr, data, flags), file order.
    Opcode lines carry SYNC, @R/@W watchpoints do not; `(interrupted ...)`
    marks the next instruction/event as IRQ-flagged.
    """
    events = []
    initial_bank = 0
    n_inst = 0
    irq_pending = False
    with path.open("r", encoding="utf-8", errors="replace") as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line:
                continue
            if line.startswith("@S"):
                for tok in line.split():
                    if tok.startswith("rwbank="):
                        initial_bank = int(tok.split("=", 1)[1], 16)
                continue
            stripped = line.lstrip()
            if stripped.startswith("(interrupted"):
                irq_pending = True
                continue
            if line.startswith("@R ") or line.startswith("@W "):
                p = line.split()
                if len(p) != 4:
                    raise ValueError(f"bad watchpoint line: {line!r}")
                cyc = int(p[1])
                addr = int(p[2], 16)
                data = int(p[3], 16)
                flags = FLAG_WRITE if p[0] == "@W" else 0
                if 0xC000 <= addr <= 0xCFFF:
                    flags |= FLAG_IOSEL
                if irq_pending:
                    flags |= FLAG_IRQ
                    irq_pending = False
                events.append((cyc, addr, data, flags))
                continue
            if line.startswith("@") or "|" not in line:
                continue
            p = line.split("|")
            if len(p) < 9:
                continue
            cyc = int(p[0])
            opcode = int(p[1], 16)
            pc = None
            for tok in p[8].split():
                if tok.endswith(":"):
                    pc = int(tok[:-1], 16)
                    break
            if pc is None:
                raise ValueError(f"no PC in trace line: {line!r}")
            flags = FLAG_SYNC
            if 0xC000 <= pc <= 0xCFFF:
                flags |= FLAG_IOSEL
            if irq_pending:
                flags |= FLAG_IRQ
                irq_pending = False
            events.append((cyc, pc, opcode, flags))
            n_inst += 1
    # MAME trace file order is chronological; stable sort preserves
    # same-cycle watchpoint ordering after their instruction line.
    events.sort(key=lambda e: e[0])
    for a, b in zip(events, events[1:]):
        if b[0] < a[0] or b[0] - a[0] > 0xFFFFFFFF:
            raise ValueError("non-monotonic or oversized MAME cycle delta")
    return events, initial_bank, n_inst


def write_a2tr(path: Path, events, capacity=None):
    n = len(events)
    cap = max(n, 1) if capacity is None else capacity
    if cap < n or cap > 0xFFFFFFFF:
        raise ValueError(f"capacity {cap} cannot hold {n} records")
    payload = bytearray()
    total = 0
    prev = None
    for cyc, addr, data, flags in events:
        delta = 0 if prev is None else cyc - prev
        prev = cyc
        total += delta
        payload += struct.pack("<IHBB", delta, addr, data, flags)
    hdr = struct.pack(
        "<IHHHH", MAGIC, 0x0001, 48, 8, 0
    ) + struct.pack(
        "<IQQQQ", cap, total, n, 0, 0
    )
    path.write_bytes(hdr + payload)


def main(argv):
    ap = argparse.ArgumentParser(
        description="Convert a retained MAME opcode/watchpoint trace to a2trace_v1"
    )
    ap.add_argument("trace")
    ap.add_argument("out")
    ap.add_argument("--capacity", type=int, default=None)
    args = ap.parse_args(argv[1:])
    events, initial_bank, n_inst = parse_mame_trace(Path(args.trace))
    write_a2tr(Path(args.out), events, args.capacity)
    print(
        f"mame_trace_to_a2tr: events={len(events)} instructions={n_inst} "
        f"initial_rwbank={initial_bank} total_cycles="
        f"{sum((b[0] - a[0]) for a, b in zip(events, events[1:]))} -> {args.out}"
    )
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv))
    except (ValueError, OSError) as exc:
        sys.stderr.write(f"mame_trace_to_a2tr: FAIL {exc}\n")
        sys.exit(1)
