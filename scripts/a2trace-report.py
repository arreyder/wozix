#!/usr/bin/env python3
"""Attribute the framed physical benchmark from the spectator recording."""

import argparse
import base64
import datetime
import json
import statistics
from collections import defaultdict

OPS = {"write": "Write memory", "read": "Read memory", "echo": "Binary echo"}


def timestamp(event):
    return datetime.datetime.fromisoformat(event["at"]).timestamp()


def measure(lines, count, baud):
    active = {}
    rates = {}
    requests = {}
    samples = defaultdict(list)
    for line in lines:
        event = json.loads(line)
        pid, kind = event["pid"], event["kind"]
        op = event.get("operation", "")
        if kind == "session" and op == "19200 baud confirmed":
            rates[pid] = 19200
        if kind == "operation" and op.startswith("Benchmark "):
            mode = op.split()[1]
            size = event["n"]
            # Logical bulk cases span multiple wire requests and are
            # measured separately by the application benchmark.
            active[pid] = (pid, rates.get(pid, baud), mode, size) if size <= 249 else None
        key = active.get(pid)
        if key is None or len(samples[key]) == count:
            continue
        if kind == "request":
            requests[pid] = {"rx": [], "tx": []} if op == OPS[key[2]] and event.get("n") == key[3] else None
        current = requests.get(pid)
        if current is None:
            continue
        if kind == "wire" and event.get("mode") == "a2mon":
            current[event["direction"]].append(
                (timestamp(event), len(base64.b64decode(event["raw"])), event.get("duration_ns", 0)))
        if kind == "reply":
            requests[pid] = None
            if event.get("result") != "ok" or not current["rx"] or not current["tx"]:
                raise ValueError(f"incomplete trace for {key}")
            tx, rx = current["tx"], current["rx"]
            ntx, nrx = sum(x[1] for x in tx), sum(x[1] for x in rx)
            rate = key[1]
            wire = 1e4 * (ntx + nrx) / rate  # 8N1 has ten bits per byte
            elapsed = event["duration_ns"] / 1e6
            samples[key].append({
                "tx_wire_bytes": ntx,
                "rx_wire_bytes": nrx,
                "request_wire_ms": 1e4 * ntx / rate,
                "response_wire_ms": 1e4 * nrx / rate,
                "wire_ms": wire,
                "end_to_end_ms": elapsed,
                "residual_ms": elapsed - wire,
                "queued_to_first_receive_ms": 1e3 * (rx[0][0] - tx[-1][0]),
                "host_write_us": sum(x[2] for x in tx) / 1e3,
                "receive_chunk_gaps_ms": [1e3 * (b[0] - a[0]) for a, b in zip(rx, rx[1:])],
            })
    results = []
    for (pid, rate, operation, size), rows in samples.items():
        if len(rows) != count:
            raise ValueError(f"{pid} {operation} {size}: expected {count} exchanges, got {len(rows)}")
        gaps = [gap for sample in rows for gap in sample["receive_chunk_gaps_ms"]]
        scalars = rows[0].keys() - {"receive_chunk_gaps_ms"}
        results.append({
            "pid": pid, "baud": rate, "operation": operation, "payload_bytes": size, "samples": len(rows),
            **{f"median_{name}": round(statistics.median(row[name] for row in rows), 3)
               for name in sorted(scalars)},
            "median_receive_chunk_gap_ms": round(statistics.median(gaps), 3) if gaps else None,
        })
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording")
    parser.add_argument("--count", type=int, default=12, help="exchanges per benchmark case")
    parser.add_argument("--baud", type=int, default=9600)
    args = parser.parse_args()
    if args.count < 1 or args.baud < 1:
        parser.error("count and baud must be positive")
    with open(args.recording) as lines:
        print(json.dumps(measure(lines, args.count, args.baud), indent=2))


if __name__ == "__main__":
    main()
