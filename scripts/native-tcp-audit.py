#!/usr/bin/env python3
"""Audit raw TUN packets using independent checksums and TCP stream reassembly."""

import base64
from collections import defaultdict
from dataclasses import dataclass, field
from datetime import datetime
import json
from pathlib import Path
import struct
import sys


APPLE = bytes((10, 77, 0, 2))
HOST = bytes((10, 77, 0, 1))
PAYLOAD = bytes(range(256)) * 32


def checksum(data):
    if len(data) % 2:
        data += b"\0"
    total = sum(word for (word,) in struct.iter_unpack("!H", data))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return total


@dataclass
class Flow:
    base: int | None = None
    data: dict[int, int] = field(default_factory=dict)
    first: float = float("inf")
    last: float = 0.0
    highest_sent: int = 0
    acknowledged: int = 0
    max_flight: int = 0
    repeats: int = 0
    segments: int = 0
    payload_times: list[float] = field(default_factory=list)

    def payload(self, at, seq, data):
        assert self.base is not None
        self.first = min(self.first, at)
        self.last = at
        self.payload_times.append(at)
        offset = (seq - self.base) % (1 << 32)
        assert offset + len(data) <= len(PAYLOAD)
        if offset in self.data:
            self.repeats += 1
        for index, value in enumerate(data, offset):
            assert self.data.setdefault(index, value) == value, "retransmit changed bytes"
        self.highest_sent = max(self.highest_sent, offset + len(data))
        self.max_flight = max(self.max_flight, self.highest_sent - self.acknowledged)
        self.segments += 1

    def ack(self, seq):
        if self.base is not None:
            offset = (seq - self.base) % (1 << 32)
            if offset <= len(PAYLOAD) + 1:
                self.acknowledged = max(self.acknowledged, offset)

    def bytes(self):
        assert self.acknowledged >= len(self.data)
        return bytes(self.data[index] for index in range(len(self.data)))


def read_capture(path):
    data = path.read_bytes()
    assert struct.unpack_from("<I", data, 20)[0] == 101
    cursor = 24
    while cursor < len(data):
        sec, usec, size, original = struct.unpack_from("<IIII", data, cursor)
        assert size == original
        packet = data[cursor + 16:cursor + 16 + size]
        assert len(packet) == size == struct.unpack_from("!H", packet, 2)[0]
        cursor += 16 + size
        yield sec + usec / 1e6, packet


def audit(directory):
    counts = defaultdict(int)
    flows = defaultdict(Flow)
    for at, packet in read_capture(directory / "tun-ipv4.pcap"):
        src, dst = packet[12:16], packet[16:20]
        assert {src, dst} == {APPLE, HOST}
        side = "apple" if src == APPLE else "host"
        header = (packet[0] & 15) * 4
        assert packet[0] >> 4 == 4
        assert checksum(packet[:header]) == 0xFFFF, f"{side} IPv4 checksum"
        counts[f"{side}_ipv4"] += 1
        body = packet[header:]
        if packet[9] == 1:
            assert checksum(body) == 0xFFFF, f"{side} ICMP checksum"
            counts[f"{side}_icmp_{len(packet)}"] += 1
            continue
        assert packet[9] == 6
        pseudo = src + dst + struct.pack("!BBH", 0, 6, len(body))
        assert checksum(pseudo + body) == 0xFFFF, f"{side} TCP checksum"
        counts[f"{side}_tcp"] += 1
        sport, dport, seq, ack = struct.unpack_from("!HHII", body)
        flags = body[13]
        flow = flows[src, sport, dport]
        if flags & 2:
            proposed = (seq + 1) % (1 << 32)
            assert flow.base in (None, proposed)
            flow.base = proposed
        if flags & 16:
            flows[dst, dport, sport].ack(ack)
        payload = body[(body[12] >> 4) * 4:]
        if payload:
            flow.payload(at, seq, payload)

    workloads = json.loads((directory / "streams.json").read_text())["workloads"]
    notes = {}
    for name, workload in workloads.items():
        if name.startswith("ping_"):
            size = workload["datagram_bytes"]
            assert counts[f"apple_icmp_{size}"] == counts[f"host_icmp_{size}"] == 4
            continue
        start, end = workload["start_unix"], workload["end_unix"]
        selected = {key: flow for key, flow in flows.items() if start <= flow.first <= end}
        verified = {"apple": 0, "host": 0}
        for (src, sport, dport), flow in selected.items():
            data = flow.bytes()
            side = "apple" if src == APPLE else "host"
            verified[side] += len(data)
            service = sport if src == APPLE else dport
            if service in (8000, 8001) or len(data) == len(PAYLOAD):
                assert data == PAYLOAD
            elif service == 8002:
                peer = APPLE if src == HOST else HOST
                assert data == flows[peer, dport, sport].bytes()
        if name == "mixed":
            expected = {"apple": len(PAYLOAD) + 64, "host": 64}
        else:
            expected = {"apple": workload["host_rx_bytes"], "host": workload["host_tx_bytes"]}
        assert verified == expected, (name, verified, expected)
        down = [f for (side, sport, _), f in selected.items() if side == APPLE and sport == 8001]
        overlap = 0.0
        if len(down) == 2:
            overlap = min(f.last for f in down) - max(f.first for f in down)
            assert overlap > 0
        concurrent_echoes = 0
        if name == "mixed":
            assert len(down) == 1
            for (side, sport, _), flow in selected.items():
                if side == APPLE and sport == 8002:
                    concurrent_echoes += sum(down[0].first <= at <= down[0].last for at in flow.payload_times)
            assert concurrent_echoes > 0
        notes[name] = {
            "acknowledged_app_bytes": verified,
            "payload_segments": sum(f.segments for f in selected.values()),
            "retransmitted_payload_segments": sum(f.repeats for f in selected.values()),
            "peak_apple_flight_per_flow_bytes": max(
                (f.max_flight for (side, _, _), f in selected.items() if side == APPLE), default=0),
            "overlapping_download_seconds": overlap,
            "echo_segments_during_download": concurrent_echoes,
        }
    return {"checksums_verified": counts, "workloads": notes}


def serial_utilization(trace, rate, directory, results):
    workload = json.loads((directory / "streams.json").read_text())["workloads"]
    samples = {name: {"tx": 0, "rx": 0} for name in workload}
    start = next(iter(workload.values()))["start_unix"]
    end = next(reversed(workload.values()))["end_unix"]
    pid = None
    drops = 0
    with trace.open() as file:
        for line in file:
            event = json.loads(line)
            at = datetime.fromisoformat(event["at"]).timestamp()
            if at <= start and event.get("operation") == "Native IPv4 TUN online":
                pid = event["pid"]
            if not start <= at <= end or event["pid"] != pid:
                continue
            if event["kind"] == "dropped":
                drops += event["n"]
            if event["kind"] != "wire" or event.get("mode") != "a2mon":
                continue
            for name, measurement in workload.items():
                if measurement["start_unix"] <= at <= measurement["end_unix"]:
                    size = len(base64.b64decode(event["raw"]))
                    samples[name][event["direction"]] += size
                    break
    assert pid is not None and drops == 0 and sum(samples["download"].values()) > 0
    for name, wires in samples.items():
        measurement = workload[name]
        seconds = measurement["end_unix"] - measurement["start_unix"]
        results.setdefault("wire", {})[name] = {
            "host_serial_bytes": wires,
            "line_fraction_8n1_each_direction": {
                direction: 10 * size / (rate * seconds) for direction, size in wires.items()},
        }


if __name__ == "__main__":
    report = Path(sys.argv[1])
    results = audit(report)
    if len(sys.argv) == 4:
        serial_utilization(Path(sys.argv[3]), int(sys.argv[2]), report, results)
    (report / "packets-verified.json").write_text(json.dumps(results, indent=2) + "\n")
