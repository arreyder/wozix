#!/usr/bin/env python3
"""Check ld65's combined NMOS image before it can be provisioned."""
import re
import sys
from pathlib import Path

image = Path(sys.argv[1])
labels, sections = {}, {}
for line in image.with_suffix(".lbl").read_text().splitlines():
    match = re.fullmatch(r"al ([0-9A-F]+) \.(\S+)", line)
    if match:
        labels[match[2]] = int(match[1], 16)
for line in image.with_suffix(".map").read_text().splitlines():
    match = re.fullmatch(r"(\w+)\s+([0-9A-F]{6})\s+([0-9A-F]{6})\s+[0-9A-F]{6}\s+[0-9A-F]{5}", line)
    if match:
        sections[match[1]] = (int(match[2], 16), int(match[3], 16) + 1)


def require(condition, message):
    if not condition:
        raise SystemExit("combined SSC layout: " + message)


def disjoint(regions):
    ordered = sorted((start, end, name) for name, (start, end) in regions.items())
    for (start, end, name), (other, _, next_name) in zip(ordered, ordered[1:]):
        require(start < end <= other, f"{name} overlaps {next_name}")


start, end = labels["start"], labels["mon_end"]
require(start == 0x8100 and end <= 0xB800 and end - start == image.stat().st_size,
        "image must fit $8100–$B7FF and cover every protected section")
require(sections["ZEROPAGE"] == (0x06, 0x20), "zero page escaped Applesoft's saved area")
require(labels["ip_ptr"] == labels["zb_dst"] == labels["ptr"] == 0x08,
        "packet and decoder pointer contract changed")
require(labels["ip_sumlo"] == labels["hs_src"] == 0x1D
        and labels["ip_sumhi"] == 0x1E
        and labels["ip_limit"] == labels["hs_tick"] == 0x1F,
        "serializer/checksum scratch aliases changed")
for name in ("HSTAB", "PACKET", "SCREEN"):
    require(sections[name][0] % 256 == 0, f"{name} is not page-aligned")
live_sections = {k: v for k, v in sections.items() if k != "ZEROPAGE"}
disjoint(live_sections)
for name, (first, last) in live_sections.items():
    require(start <= first < last <= end, f"{name} is outside the protected image")
regions = {
    "compressed input": (0x1000, 0x1F00),
    "write/decoded-output scratch": (0x2000, 0x6000),
    "recovery monitor": (0x6000, 0x6000 + 1683),
    "A2TOP monitor": (0x7000, 0x8100),
    "combined image": (start, end),
}
disjoint(regions)
buffers = {
    name: (labels[name], labels[name] + size) for name, size in {
        "rxbuf": 256, "txbuf": 256,
        "tcp_state": labels["tcp_slots"] - labels["tcp_state"],
        "tcp_slots": 2 * (labels["tcp_slots"] - labels["tcp_state"]),
        "http_data": labels["http_data_second"] - labels["http_data"],
        "http_data_second": labels["http_data_second"] - labels["http_data"],
        "hs_crchi": 256, "hs_crclo": 256, "packet_buffer": 576, "top_saved": 1024,
    }.items()
}
disjoint(buffers)
for name, (first, last) in buffers.items():
    require(any(lo <= first < last <= hi for lo, hi in live_sections.values()),
            f"{name} buffer escaped its linker section")
for group in (regions, live_sections, buffers):
    for name, (lo, hi) in group.items():
        print(f"{name:28} ${lo:04X}–${hi-1:04X} {hi-lo:5d} bytes")
