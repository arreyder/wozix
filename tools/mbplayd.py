#!/usr/bin/env python3
"""mbplayd -- minimal Mockingboard player HOST reference (A2-2160/A2-2279).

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

Host tooling additions (A2-2279): bounded incremental StreamDecoder frame
validation, bounded --json/--inspect status output, and a loopback-only
one-request TCP stream helper (LoopbackServer/request_loopback).  All
host-side; no audio, VIA bit-banging, guest code, or external network.
"""
from __future__ import annotations

import argparse
import hashlib
import ipaddress
import json
import math
import socket
import struct
import sys
from dataclasses import dataclass

__all__ = [
    "MbplayError", "WriteOp", "TickOp", "ResetOp", "Stream",
    "TimelineEvent", "RenderResult", "StreamInspection", "StreamDecoder",
    "LoopbackServer",
    "parse_stream", "encode_stream", "render", "render_text",
    "inspect_stream", "inspection_text", "request_loopback", "main",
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
MAX_RESPONSE_BYTES = 1 << 20
_MAX_TIMEOUT_S = 9223372036.0  # largest safe socket/PyTime_t timeout in seconds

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


@dataclass(frozen=True)
class StreamInspection:
    """Bounded status/inspection summary of a validated MBP1 stream."""
    status: str
    format: str
    version: int
    flags: int
    tick_hz: int
    bytes: int
    records: int
    writes: int
    ticks: int
    resets: int
    timeline_events: int
    total_ticks: int
    sha256: str
    registers: tuple

    def as_dict(self) -> dict:
        return {
            "status": self.status,
            "format": self.format,
            "version": self.version,
            "flags": self.flags,
            "tick_hz": self.tick_hz,
            "bytes": self.bytes,
            "records": self.records,
            "writes": self.writes,
            "ticks": self.ticks,
            "resets": self.resets,
            "timeline_events": self.timeline_events,
            "total_ticks": self.total_ticks,
            "sha256": self.sha256,
            "registers": [list(chip) for chip in self.registers],
        }


def _check_int(value, lo: int, hi: int, what: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) \
            or not lo <= value <= hi:
        raise MbplayError(f"{what} must be {lo}..{hi}, got {value!r}")
    return value


def _parse_header_fields(data: bytes):
    """Validate the fixed 16-byte MBP1 header and return parsed fields."""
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
    return version, flags, tick_hz, count, expected


def _decode_record(raw, idx: int, elapsed: int):
    """Validate one 4-byte MBP1 record; return (op, new_elapsed)."""
    opcode, a, b, c = raw[0], raw[1], raw[2], raw[3]
    if opcode == OP_WRITE:
        if a >= CHIP_COUNT:
            raise MbplayError(f"record {idx}: chip {a} out of range")
        if b >= REG_COUNT:
            raise MbplayError(f"record {idx}: register {b} out of range")
        return WriteOp(a, b, c), elapsed
    if opcode == OP_TICK:
        ticks = a | (b << 8)
        if c != 0:
            raise MbplayError(
                f"record {idx}: nonzero reserved byte 0x{c:02X}")
        if ticks == 0:
            raise MbplayError(f"record {idx}: tick count must be >= 1")
        if elapsed + ticks > MAX_TICKS:
            raise MbplayError(
                f"record {idx}: total ticks exceed {MAX_TICKS}")
        return TickOp(ticks), elapsed + ticks
    if opcode == OP_RESET:
        if a >= CHIP_COUNT:
            raise MbplayError(f"record {idx}: chip {a} out of range")
        if b or c:
            raise MbplayError(f"record {idx}: nonzero reserved bytes")
        return ResetOp(a), elapsed
    raise MbplayError(f"record {idx}: unknown opcode 0x{opcode:02X}")


def encode_stream(ops) -> bytes:
    """Validate and encode logical ops into canonical MBP1 bytes."""
    try:
        iterator = iter(ops)
    except TypeError:
        raise MbplayError("ops must be iterable") from None
    payloads = []
    elapsed = 0
    for idx, op in enumerate(iterator):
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
    _, _, _, count, expected = _parse_header_fields(data)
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
        op, elapsed = _decode_record(
            data[off:off + RECORD_SIZE], idx, elapsed)
        ops.append(op)
        off += RECORD_SIZE
    return Stream(tuple(ops), elapsed)


class StreamDecoder:
    """Bounded incremental MBP1 frame/stream validator.

    feed(chunk) accepts bytes-like chunks, buffers at most MAX_STREAM_BYTES,
    validates the header as soon as 16 bytes are available, and validates
    complete 4-byte records as they arrive.  Any error transitions the
    decoder into a permanent fail-closed error state.  finish() returns the
    Stream only after the exact header-declared length is complete with no
    truncated or trailing bytes.
    """

    def __init__(self):
        self._buf = bytearray()
        self._ops = []
        self._elapsed = 0
        self._header = None
        self._parsed = 0
        self._error = None
        self._finished = False

    def _fail(self, message: str):
        self._error = message
        raise MbplayError(message)

    @property
    def bytes_received(self) -> int:
        return len(self._buf)

    @property
    def event_count(self):
        return None if self._header is None else self._header[3]

    def feed(self, chunk) -> None:
        if self._error is not None:
            raise MbplayError(self._error)
        if self._finished:
            raise MbplayError("decoder already finished")
        if not isinstance(chunk, (bytes, bytearray, memoryview)):
            self._fail("stream must be bytes")
        chunk = bytes(chunk)
        if not chunk:
            return
        if len(self._buf) + len(chunk) > MAX_STREAM_BYTES:
            self._fail(
                f"stream exceeds {MAX_STREAM_BYTES}-byte buffer "
                f"({len(self._buf) + len(chunk)} bytes)")
        self._buf.extend(chunk)
        if self._header is None and len(self._buf) >= HEADER_SIZE:
            try:
                self._header = _parse_header_fields(bytes(self._buf[:HEADER_SIZE]))
            except MbplayError as exc:
                self._fail(str(exc))
        if self._header is None:
            return
        count = self._header[3]
        expected = self._header[4]
        try:
            if len(self._buf) > expected:
                self._fail(
                    f"trailing bytes after {count} events "
                    f"(expected {expected}, got {len(self._buf)})")
            complete = min(count, (len(self._buf) - HEADER_SIZE) // RECORD_SIZE)
            while self._parsed < complete:
                idx = self._parsed
                off = HEADER_SIZE + idx * RECORD_SIZE
                op, self._elapsed = _decode_record(
                    self._buf[off:off + RECORD_SIZE], idx, self._elapsed)
                self._ops.append(op)
                self._parsed += 1
        except MbplayError as exc:
            if self._error is None:
                self._fail(str(exc))
            raise

    def finish(self) -> Stream:
        if self._error is not None:
            raise MbplayError(self._error)
        if self._finished:
            raise MbplayError("decoder already finished")
        if len(self._buf) < HEADER_SIZE:
            self._fail(
                f"stream truncated: {len(self._buf)} < {HEADER_SIZE} header bytes")
        if self._header is None:
            try:
                self._header = _parse_header_fields(bytes(self._buf[:HEADER_SIZE]))
            except MbplayError as exc:
                self._fail(str(exc))
        count = self._header[3]
        expected = self._header[4]
        if len(self._buf) < expected:
            self._fail(
                f"stream truncated: expected {expected} bytes, got {len(self._buf)}")
        if len(self._buf) > expected:
            self._fail(
                f"trailing bytes after {count} events "
                f"(expected {expected}, got {len(self._buf)})")
        if self._parsed != count:
            self._fail(
                f"stream truncated: expected {expected} bytes, got {len(self._buf)}")
        self._finished = True
        return Stream(tuple(self._ops), self._elapsed)


def render(source) -> RenderResult:
    """Run the deterministic 60 Hz scheduler and collect timeline events."""
    if isinstance(source, Stream):
        try:
            ops = tuple(source.ops)
        except TypeError:
            raise MbplayError("stream ops must be iterable") from None
        if len(ops) > MAX_EVENTS:
            raise MbplayError(f"stream exceeds {MAX_EVENTS} events")
        total_ticks = _check_int(source.total_ticks, 0, MAX_TICKS,
                                 "total_ticks")
        stream = Stream(ops, total_ticks)
    else:
        stream = parse_stream(source)
        ops = stream.ops
        total_ticks = stream.total_ticks
    registers = [[0] * REG_COUNT for _ in range(CHIP_COUNT)]
    events = []
    tick = 0
    for op in ops:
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
    if tick != total_ticks:
        raise MbplayError(
            f"stream total_ticks {total_ticks} does not match computed {tick}")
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


def inspect_stream(source) -> StreamInspection:
    """Validate and return a bounded status/inspection summary."""
    result = render(source)
    stream = result.stream
    canonical = encode_stream(stream.ops)
    writes = sum(1 for op in stream.ops if isinstance(op, WriteOp))
    ticks = sum(1 for op in stream.ops if isinstance(op, TickOp))
    resets = sum(1 for op in stream.ops if isinstance(op, ResetOp))
    return StreamInspection(
        status="ok",
        format="MBP1",
        version=VERSION,
        flags=0,
        tick_hz=TICK_HZ,
        bytes=len(canonical),
        records=len(stream.ops),
        writes=writes,
        ticks=ticks,
        resets=resets,
        timeline_events=len(result.events),
        total_ticks=stream.total_ticks,
        sha256=hashlib.sha256(canonical).hexdigest(),
        registers=result.registers,
    )


def inspection_text(source) -> str:
    """Deterministic human-readable status/inspection summary."""
    info = source if isinstance(source, StreamInspection) \
        else inspect_stream(source)
    lines = [
        f"status={info.status} format={info.format} version={info.version} "
        f"flags={info.flags} tick_hz={info.tick_hz} bytes={info.bytes} "
        f"records={info.records} writes={info.writes} ticks={info.ticks} "
        f"resets={info.resets} timeline_events={info.timeline_events} "
        f"total_ticks={info.total_ticks} sha256={info.sha256}"
    ]
    for chip, regs in enumerate(info.registers):
        lines.append(f"chip{chip} regs=" + " ".join(f"{v:02X}" for v in regs))
    return "\n".join(lines) + "\n"


def _loopback_host(host) -> ipaddress.IPv4Address | ipaddress.IPv6Address:
    if not isinstance(host, str):
        raise ValueError("loopback host must be an IP string")
    try:
        addr = ipaddress.ip_address(host)
    except ValueError:
        raise ValueError(
            f"loopback host must be an IP address, got {host!r}") from None
    if not addr.is_loopback:
        raise ValueError(f"refusing non-loopback host {host!r}")
    return addr


def _check_port(port, what: str = "port") -> int:
    if isinstance(port, bool) or not isinstance(port, int) \
            or not 0 <= port <= 65535:
        raise ValueError(f"{what} must be 0..65535, got {port!r}")
    return port


def _check_timeout(timeout) -> float:
    if isinstance(timeout, bool) or not isinstance(timeout, (int, float)):
        raise ValueError(f"timeout must be a positive finite number, got {timeout!r}")
    try:
        value = float(timeout)
    except OverflowError:
        raise ValueError(
            f"timeout must be a positive finite number, got {timeout!r}") from None
    if not math.isfinite(value) or value <= 0:
        raise ValueError(f"timeout must be a positive finite number, got {timeout!r}")
    if value > _MAX_TIMEOUT_S:
        raise ValueError(
            f"timeout exceeds safe socket bound {_MAX_TIMEOUT_S:g}, got {timeout!r}")
    return value


def _error_response(mode: str, message: str) -> bytes:
    if mode == "json":
        return (json.dumps(
            {"error": message, "status": "error"},
            sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    return f"mbplayd: {message}\n".encode("utf-8")


class LoopbackServer:
    """Bounded loopback-only TCP MBP1 stream server.

    Binds an explicit numeric loopback address only (127.0.0.1 or ::1; never
    wildcard/external).  Each serve_one() accepts one connection, requires
    at most MAX_STREAM_BYTES input bytes followed by a write half-close, sends
    one bounded timeline/status response (or structured/text error), and
    closes the connection.  Use as a context manager or call close().
    """
    MODES = ("text", "inspect", "json")

    def __init__(self, host="127.0.0.1", port=0, mode="text", timeout=5.0):
        if mode not in self.MODES:
            raise ValueError(f"mode must be one of {self.MODES}")
        addr = _loopback_host(host)
        port = _check_port(port)
        timeout = _check_timeout(timeout)
        family = socket.AF_INET6 if addr.version == 6 else socket.AF_INET
        sock = socket.socket(family, socket.SOCK_STREAM)
        try:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            sock.bind((host, port))
            sock.listen(1)
            sock.settimeout(timeout)
        except OverflowError as exc:
            sock.close()
            raise ValueError(
                f"timeout exceeds safe socket bound {timeout!r}") from exc
        except OSError:
            sock.close()
            raise
        self._sock = sock
        self._closed = False
        self.host, self.port = sock.getsockname()[:2]
        self.mode = mode
        self.timeout = timeout

    def close(self) -> None:
        if not self._closed:
            self._closed = True
            self._sock.close()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        self.close()
        return False

    def _read_request(self, conn: socket.socket) -> bytes:
        chunks = []
        total = 0
        while total <= MAX_STREAM_BYTES:
            chunk = conn.recv(min(8192, MAX_STREAM_BYTES + 1 - total))
            if not chunk:
                break
            chunks.append(chunk)
            total += len(chunk)
        data = b"".join(chunks)
        if len(data) > MAX_STREAM_BYTES:
            raise MbplayError(
                f"stream exceeds {MAX_STREAM_BYTES}-byte buffer ({len(data)} bytes)")
        return data

    def _response(self, data: bytes) -> bytes:
        try:
            if self.mode == "text":
                return render_text(data).encode("utf-8")
            if self.mode == "inspect":
                return inspection_text(data).encode("utf-8")
            info = inspect_stream(data)
            return (json.dumps(info.as_dict(), sort_keys=True,
                               separators=(",", ":")) + "\n").encode("utf-8")
        except MbplayError as exc:
            return _error_response(self.mode, str(exc))

    def serve_one(self) -> bytes:
        """Accept and serve exactly one bounded loopback request."""
        if self._closed:
            raise MbplayError("server closed")
        try:
            conn, _ = self._sock.accept()
        except socket.timeout:
            raise MbplayError("accept timed out") from None
        with conn:
            conn.settimeout(self.timeout)
            try:
                data = self._read_request(conn)
                response = self._response(data)
            except socket.timeout:
                response = _error_response(self.mode, "request timed out")
            except (MbplayError, OSError) as exc:
                response = _error_response(self.mode, str(exc))
            try:
                conn.sendall(response)
            except OSError:
                pass
        return response


def request_loopback(data, port: int, host="127.0.0.1", timeout=5.0) -> bytes:
    """Send one bounded MBP1 stream to a loopback server and read reply."""
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise MbplayError("stream must be bytes")
    addr = _loopback_host(host)
    port = _check_port(port)
    timeout = _check_timeout(timeout)
    family = socket.AF_INET6 if addr.version == 6 else socket.AF_INET
    with socket.socket(family, socket.SOCK_STREAM) as sock:
        try:
            sock.settimeout(timeout)
        except OverflowError as exc:
            raise ValueError(
                f"timeout exceeds safe socket bound {timeout!r}") from exc
        sock.connect((host, port))
        sock.sendall(bytes(data))
        sock.shutdown(socket.SHUT_WR)
        chunks = []
        total = 0
        while True:
            chunk = sock.recv(8192)
            if not chunk:
                break
            total += len(chunk)
            if total > MAX_RESPONSE_BYTES:
                raise MbplayError(
                    f"loopback response exceeds {MAX_RESPONSE_BYTES}-byte bound")
            chunks.append(chunk)
    return b"".join(chunks)


def _parse_listen(value: str):
    if not isinstance(value, str) or ":" not in value:
        raise ValueError("--listen requires HOST:PORT")
    host, port_text = value.rsplit(":", 1)
    if not host or not port_text.isascii() or not port_text.isdigit():
        raise ValueError(f"invalid --listen value {value!r}")
    port = int(port_text)
    if port > 65535:
        raise ValueError(f"port must be 0..65535, got {port}")
    _loopback_host(host)
    return host, port


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="mbplayd.py",
        description="Parse and render an MBP1 AY-3-8910 register-write stream.")
    parser.add_argument(
        "stream", nargs="?", default=None,
        help="MBP1 stream file (default: stdin, or - for stdin)")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument(
        "--json", action="store_true",
        help="emit bounded JSON status/inspection output")
    mode.add_argument(
        "--inspect", action="store_true",
        help="emit bounded human-readable status/inspection output")
    parser.add_argument(
        "--listen", metavar="HOST:PORT",
        help="serve one bounded MBP1 stream request over loopback TCP")
    args = parser.parse_args(argv)
    if args.listen is not None:
        if args.stream is not None:
            parser.error("--listen does not accept a stream argument")
        try:
            host, port = _parse_listen(args.listen)
            server_mode = "json" if args.json else \
                "inspect" if args.inspect else "text"
            with LoopbackServer(host, port=port, mode=server_mode) as server:
                print(f"mbplayd: listening {server.host}:{server.port}",
                      file=sys.stderr, flush=True)
                server.serve_one()
        except (MbplayError, OSError, ValueError) as exc:
            print(f"mbplayd: {exc}", file=sys.stderr)
            return 2
        return 0
    source = "-" if args.stream is None else args.stream
    try:
        if source == "-":
            data = sys.stdin.buffer.read(MAX_STREAM_BYTES + 1)
        else:
            with open(source, "rb") as handle:
                data = handle.read(MAX_STREAM_BYTES + 1)
        if args.json:
            info = inspect_stream(data)
            sys.stdout.write(json.dumps(
                info.as_dict(), sort_keys=True, separators=(",", ":")) + "\n")
        elif args.inspect:
            sys.stdout.write(inspection_text(data))
        else:
            sys.stdout.write(render_text(data))
    except (MbplayError, OSError, ValueError) as exc:
        if args.json:
            sys.stderr.write(json.dumps(
                {"error": str(exc), "status": "error"},
                sort_keys=True, separators=(",", ":")) + "\n")
        else:
            sys.stderr.write(f"mbplayd: {exc}\n")
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
