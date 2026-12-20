#!/usr/bin/env python3
"""mbplayd -- minimal Mockingboard player HOST reference (A2-2160).

Parses the MBP1 AY-3-8910 register-write stream format and renders a
deterministic register-write timeline using the 60 Hz tick scheduler.
Design and limits: docs/architecture/mbplayd.md.

Stream (little-endian, 64K-class hard cap of 65536 bytes total):
    16-byte header:
        0..3   magic b"MBP1"
        4      version = 1
        5      flags = 0
        6..7   tick_hz = 60 (u16)
        8..9   event_count (u16, <= 16380)
        10..15 reserved zero (three u16)
    4-byte records:
        0x01 write:  chip (0..1), reg (0..15), val (0..255)
        0x02 tick:   ticks (u16 LE, 1..65535), reserved 0
        0x03 reset:  chip (0..1), reserved 0, reserved 0

Scheduler: one global 60 Hz tick counter starts at 0; ticks advance the
counter, writes/resets apply at the current tick, and same-tick records
keep stream order.  Cumulative ticks <= 65535.  Render output is text:
    t=00000 WRITE chip=0 reg=0x07 val=0x3E
    t=00015 RESET chip=0
    t=00015 END ticks=15
"""
from __future__ import annotations

import argparse
import struct
import sys
from dataclasses import dataclass

__all__ = [
    "MbplayError", "WriteOp", "TickOp", "ResetOp", "Stream",
    "TimelineEvent", "RenderResult", "parse_stream", "encode_stream",
    "render", "render_text", "main",
    "MAGIC", "VERSION", "TICK_HZ", "CHIP_COUNT", "REG_COUNT",
    "HEADER_SIZE", "RECORD_SIZE", "MAX_STREAM_BYTES", "MAX_EVENTS",
    "MAX_TICKS", "OP_WRITE", "OP_TICK", "OP_RESET",
]

MAGIC = b"MBP1"
VERSION = 1
TICK_HZ = 60
CHIP_COUNT = 2
REG_COUNT = 16
HEADER_SIZE = 16
RECORD_SIZE = 4
MAX_STREAM_BYTES = 65536
MAX_EVENTS = (MAX_STREAM_BYTES - HEADER_SIZE) // RECORD_SIZE
MAX_TICKS = 65535

OP_WRITE = 0x01
OP_TICK = 0x02
OP_RESET = 0x03

_HEADER = struct.Struct("<4sBBHHHHH")
_WRITE = struct.Struct("<BBBB")
_TICK = struct.Struct("<BHB")
_RESET = struct.Struct("<BBBB")


class MbplayError(ValueError):
    """Malformed stream, invalid op, or 64K-class limit violation."""


@dataclass(frozen=True)
class WriteOp:
    chip: int
    reg: int
    val: int


@dataclass(frozen=True)
class TickOp:
    count: int


@dataclass(frozen=True)
class ResetOp:
    chip: int


@dataclass(frozen=True)
class Stream:
    ops: tuple
    total_ticks: int


@dataclass(frozen=True)
class TimelineEvent:
    tick: int
    kind: str
    chip: int
    reg: object = None
    val: object = None


@dataclass(frozen=True)
class RenderResult:
    stream: Stream
    events: tuple
    final_tick: int
    registers: tuple


def _check_int(value, lo: int, hi: int, what: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) \
            or not lo <= value <= hi:
        raise MbplayError(f"{what} must be {lo}..{hi}, got {value!r}")
    return value


def encode_stream(ops) -> bytes:
    """Validate and encode logical ops into canonical MBP1 bytes."""
    payloads = []
    elapsed = 0
    for idx, op in enumerate(ops):
        if len(payloads) >= MAX_EVENTS:
            raise MbplayError(f"stream exceeds {MAX_EVENTS} events")
        if isinstance(op, WriteOp):
            chip = _check_int(op.chip, 0, CHIP_COUNT - 1,
                              f"record {idx}: chip")
            reg = _check_int(op.reg, 0, REG_COUNT - 1,
                             f"record {idx}: register")
            val = _check_int(op.val, 0, 255, f"record {idx}: value")
            payloads.append(_WRITE.pack(OP_WRITE, chip, reg, val))
        elif isinstance(op, TickOp):
            count = _check_int(op.count, 1, MAX_TICKS,
                               f"record {idx}: ticks")
            elapsed += count
            if elapsed > MAX_TICKS:
                raise MbplayError(
                    f"record {idx}: total ticks exceed {MAX_TICKS}")
            payloads.append(_TICK.pack(OP_TICK, count, 0))
        elif isinstance(op, ResetOp):
            chip = _check_int(op.chip, 0, CHIP_COUNT - 1,
                              f"record {idx}: chip")
            payloads.append(_RESET.pack(OP_RESET, chip, 0, 0))
        else:
            raise MbplayError(f"record {idx}: unsupported op {op!r}")
    count = len(payloads)
    if count > MAX_EVENTS:
        raise MbplayError(f"stream exceeds {MAX_EVENTS} events")
    header = _HEADER.pack(MAGIC, VERSION, 0, TICK_HZ, count, 0, 0, 0)
    return header + b"".join(payloads)


def parse_stream(data) -> Stream:
    """Strictly decode and validate one MBP1 stream."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise MbplayError("stream must be bytes")
    data = bytes(data)
    if len(data) < HEADER_SIZE:
        raise MbplayError(
            f"stream truncated: {len(data)} < {HEADER_SIZE} header bytes")
    if len(data) > MAX_STREAM_BYTES:
        raise MbplayError(
            f"stream exceeds {MAX_STREAM_BYTES}-byte buffer ({len(data)} bytes)")
    (magic, version, flags, tick_hz, count,
     r0, r1, r2) = _HEADER.unpack_from(data, 0)
    if magic != MAGIC:
        raise MbplayError("bad magic (expected MBP1)")
    if version != VERSION:
        raise MbplayError(f"unsupported version {version}")
    if flags != 0:
        raise MbplayError(f"unsupported flags 0x{flags:02X}")
    if tick_hz != TICK_HZ:
        raise MbplayError(
            f"unsupported tick rate {tick_hz} (expected {TICK_HZ})")
    if r0 or r1 or r2:
        raise MbplayError("nonzero reserved header bytes")
    if count > MAX_EVENTS:
        raise MbplayError(f"event count {count} exceeds {MAX_EVENTS}")
    expected = HEADER_SIZE + count * RECORD_SIZE
    if len(data) < expected:
        raise MbplayError(
            f"stream truncated: expected {expected} bytes, got {len(data)}")
    if len(data) > expected:
        raise MbplayError(
            f"trailing bytes after {count} events "
            f"(expected {expected}, got {len(data)})")
    ops = []
    elapsed = 0
    off = HEADER_SIZE
    for idx in range(count):
        opcode = data[off]
        a, b, c = data[off + 1], data[off + 2], data[off + 3]
        off += RECORD_SIZE
        if opcode == OP_WRITE:
            if a >= CHIP_COUNT:
                raise MbplayError(f"record {idx}: chip {a} out of range")
            if b >= REG_COUNT:
                raise MbplayError(f"record {idx}: register {b} out of range")
            ops.append(WriteOp(a, b, c))
        elif opcode == OP_TICK:
            ticks = a | (b << 8)
            if c != 0:
                raise MbplayError(
                    f"record {idx}: nonzero reserved byte 0x{c:02X}")
            if ticks == 0:
                raise MbplayError(f"record {idx}: tick count must be >= 1")
            if elapsed + ticks > MAX_TICKS:
                raise MbplayError(
                    f"record {idx}: total ticks exceed {MAX_TICKS}")
            elapsed += ticks
            ops.append(TickOp(ticks))
        elif opcode == OP_RESET:
            if a >= CHIP_COUNT:
                raise MbplayError(f"record {idx}: chip {a} out of range")
            if b or c:
                raise MbplayError(f"record {idx}: nonzero reserved bytes")
            ops.append(ResetOp(a))
        else:
            raise MbplayError(f"record {idx}: unknown opcode 0x{opcode:02X}")
    return Stream(tuple(ops), elapsed)


def render(source) -> RenderResult:
    """Run the deterministic 60 Hz scheduler and collect timeline events."""
    stream = source if isinstance(source, Stream) else parse_stream(source)
    registers = [[0] * REG_COUNT for _ in range(CHIP_COUNT)]
    events = []
    tick = 0
    for op in stream.ops:
        if isinstance(op, TickOp):
            count = _check_int(op.count, 1, MAX_TICKS, "tick count")
            tick += count
            if tick > MAX_TICKS:
                raise MbplayError(f"total ticks exceed {MAX_TICKS}")
        elif isinstance(op, WriteOp):
            chip = _check_int(op.chip, 0, CHIP_COUNT - 1, "chip")
            reg = _check_int(op.reg, 0, REG_COUNT - 1, "register")
            val = _check_int(op.val, 0, 255, "value")
            registers[chip][reg] = val
            events.append(TimelineEvent(tick, "write", chip, reg, val))
        elif isinstance(op, ResetOp):
            chip = _check_int(op.chip, 0, CHIP_COUNT - 1, "chip")
            registers[chip] = [0] * REG_COUNT
            events.append(TimelineEvent(tick, "reset", chip))
        else:
            raise MbplayError(f"invalid stream op {op!r}")
    final_registers = tuple(tuple(regs) for regs in registers)
    return RenderResult(stream, tuple(events), tick, final_registers)


def render_text(source) -> str:
    """Canonical deterministic text timeline."""
    result = source if isinstance(source, RenderResult) else render(source)
    lines = []
    for ev in result.events:
        if ev.kind == "write":
            lines.append(
                f"t={ev.tick:05d} WRITE chip={ev.chip} "
                f"reg=0x{ev.reg:02X} val=0x{ev.val:02X}")
        else:
            lines.append(f"t={ev.tick:05d} RESET chip={ev.chip}")
    lines.append(f"t={result.final_tick:05d} END ticks={result.final_tick}")
    return "\n".join(lines) + "\n"


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="mbplayd.py",
        description="Parse and render an MBP1 AY-3-8910 register-write stream.")
    parser.add_argument(
        "stream", nargs="?", default="-",
        help="MBP1 stream file (default: stdin, or - for stdin)")
    args = parser.parse_args(argv)
    try:
        if args.stream == "-":
            data = sys.stdin.buffer.read(MAX_STREAM_BYTES + 1)
        else:
            with open(args.stream, "rb") as handle:
                data = handle.read(MAX_STREAM_BYTES + 1)
        result = render(data)
    except (MbplayError, OSError) as exc:
        print(f"mbplayd: {exc}", file=sys.stderr)
        return 2
    sys.stdout.write(render_text(result))
    return 0


if __name__ == "__main__":
    sys.exit(main())
