#!/usr/bin/env python3
"""a2rp2350_stream -- bounded HOST reference for RP2350 USB/Wi-Fi image streaming.

This is a HOST-only protocol reference and test double: it never opens a
serial/USB device, never flashes or reboots an RP2350, and never uses BOOTSEL.
`--transport mock` runs the deterministic in-memory RP2350 receiver (simulated
USB-CDC byte fragmentation); `--transport tcp` is an explicit Wi-Fi byte-stream
client (unit tests use 127.0.0.1 loopback only). `--dry-run` builds the chunk
plan and exits without opening any transport.

Wire format (`RS`, version 1), all integers little-endian:

    0   1  magic 'R' (0x52)
    1   1  magic 'S' (0x53)
    2   1  version = 1
    3   1  type (START/DATA/END/ABORT request, ACK/NACK/FAULT response)
    4   1  seq (8-bit, echoes in responses)
    5   1  status (0 in requests; ST_* in responses)
    6   2  payload length (0..240)
    8   4  byte offset (START 0 / DATA chunk offset / END total / ACK next offset)
    12  n  payload
    12+n 2 CRC-16/CCITT-FALSE over bytes 0..12+n

START payload is `<IIH32s`: total image bytes, CRC-32 of the whole image,
chunk size, SHA-256 of the whole image (legacy 10-byte `<IIH` START frames
without the digest are still accepted, with SHA-256 verification skipped).
The START header offset is 0 for a fresh stream or the resume offset for a
resume request: a receiver holding a matching in-progress image ACKs with
its received byte count and the host continues DATA from there; a resume
request to an idle receiver or for a mismatched image is refused. DATA
payload is one chunk (<= chunk size). END has no payload and sets offset to
the total image size; the receiver verifies whole-image CRC-32 and, when
present, SHA-256 before ACKing END. ACK/NACK responses carry `<I` next
expected offset; NACK statuses describe the refusal/retry reason. The host
is stop-and-wait, retries a timed-out or retryable-NACKed request up to
bounded `--retries`, verifies every ACK offset, and aborts on failure. It is a
reference protocol for a future matching RP2350 receiver: this task changes
0 firmware bytes, and the wire magic is deliberately distinct from the live
WPU `WP` allowlist, so pointing current WPU firmware at it fails closed.

Exit codes: 0 streamed (or dry-run), 1 refused/failed, 2 usage/validation,
3 no answer / bounded retries exhausted.
"""
import argparse
import binascii
import hashlib
import json
import math
import os
import select
import socket
import stat
import struct
import sys
import time
import zlib
from dataclasses import dataclass

RESULT_SCHEMA = 'a2rp2350-stream-v1'
MAGIC = b'RS'
VERSION = 1
HDR_LEN = 12
CRC_LEN = 2
MAX_PAYLOAD = 240
MAX_FRAME = HDR_LEN + MAX_PAYLOAD + CRC_LEN
MAX_IMAGE_BYTES = 16 * 1024 * 1024
MIN_CHUNK = 16
MAX_CHUNK = MAX_PAYLOAD
DEFAULT_CHUNK = 128
DEFAULT_PORT = 7735
DEFAULT_TIMEOUT = 0.5
MAX_TIMEOUT = 30.0
DEFAULT_RETRIES = 8
MAX_RETRIES = 100

T_START, T_DATA, T_END, T_ABORT = 0x01, 0x02, 0x03, 0x04
T_ACK, T_NACK, T_FAULT = 0x81, 0x82, 0xF0
TYPE_NAMES = {
    T_START: 'START', T_DATA: 'DATA', T_END: 'END', T_ABORT: 'ABORT',
    T_ACK: 'ACK', T_NACK: 'NACK', T_FAULT: 'FAULT',
}
REQUEST_TYPES = (T_START, T_DATA, T_END, T_ABORT)

ST_OK, ST_BAD_MAGIC, ST_BAD_VERSION, ST_BAD_TYPE = 0x00, 0x01, 0x02, 0x03
ST_BAD_LEN, ST_BAD_CRC, ST_BAD_OFFSET, ST_IMAGE_CRC = 0x04, 0x05, 0x06, 0x07
ST_BUSY, ST_ABORTED, ST_TOO_LARGE, ST_PROTOCOL = 0x08, 0x09, 0x0A, 0x0B
ST_IMAGE_SHA256 = 0x0C
STATUS_NAMES = {
    ST_OK: 'ok', ST_BAD_MAGIC: 'bad magic', ST_BAD_VERSION: 'bad version',
    ST_BAD_TYPE: 'bad type', ST_BAD_LEN: 'bad length', ST_BAD_CRC: 'bad CRC',
    ST_BAD_OFFSET: 'bad offset', ST_IMAGE_CRC: 'image CRC mismatch',
    ST_BUSY: 'busy', ST_ABORTED: 'aborted', ST_TOO_LARGE: 'too large',
    ST_PROTOCOL: 'protocol error', ST_IMAGE_SHA256: 'image SHA-256 mismatch',
}
RETRYABLE_NACK = (ST_BAD_CRC, ST_BUSY)
MOCK_FAULTS = (
    'none', 'drop-data-once', 'nack-data-once', 'corrupt-ack-once',
    'corrupt-image', 'corrupt-sha', 'truncate-end', 'refuse-start',
    'drop-end-once',
)
START_PAYLOAD = struct.Struct('<IIH32s')
LEGACY_START_PAYLOAD = struct.Struct('<IIH')


class StreamError(Exception):
    """Base error for protocol/transport failures."""


class Refused(StreamError):
    def __init__(self, message, status=ST_PROTOCOL):
        super().__init__(message)
        self.status = status


class NoAnswer(StreamError):
    """No usable response within the bounded retry budget."""


class FrameError(ValueError):
    def __init__(self, message, code=ST_PROTOCOL):
        super().__init__(message)
        self.code = code


@dataclass(frozen=True)
class Frame:
    kind: int
    seq: int
    status: int
    offset: int
    payload: bytes


def crc16(data):
    """CRC-16/CCITT-FALSE (init 0xFFFF, poly 0x1021), matching wpu_crc.c."""
    return binascii.crc_hqx(bytes(data), 0xFFFF)


def image_crc32(data):
    return zlib.crc32(data) & 0xFFFFFFFF


def image_sha256(data):
    return hashlib.sha256(bytes(data)).digest()


def encode_frame(kind, seq=0, status=ST_OK, offset=0, payload=b''):
    if not isinstance(kind, int) or not 0 <= kind <= 0xFF:
        raise ValueError('frame type must fit one byte')
    if not isinstance(seq, int) or not 0 <= seq <= 0xFF:
        raise ValueError('seq must fit one byte')
    if not isinstance(status, int) or not 0 <= status <= 0xFF:
        raise ValueError('status must fit one byte')
    if not isinstance(offset, int) or not 0 <= offset <= 0xFFFFFFFF:
        raise ValueError('offset must fit u32')
    if isinstance(payload, str):
        raise TypeError('payload must be bytes')
    payload = bytes(payload)
    if len(payload) > MAX_PAYLOAD:
        raise ValueError('payload exceeds %d bytes' % MAX_PAYLOAD)
    header = struct.pack('<2sBBBBHI', MAGIC, VERSION, kind, seq, status,
                         len(payload), offset)
    raw = header + payload
    return raw + struct.pack('<H', crc16(raw))


def decode_frame(raw):
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise TypeError('frame must be bytes-like')
    b = bytes(raw)
    if len(b) < HDR_LEN + CRC_LEN:
        raise FrameError('short frame', ST_BAD_LEN)
    if b[:2] != MAGIC:
        raise FrameError('bad magic', ST_BAD_MAGIC)
    if b[2] != VERSION:
        raise FrameError('bad version %d' % b[2], ST_BAD_VERSION)
    length = struct.unpack_from('<H', b, 6)[0]
    if length > MAX_PAYLOAD:
        raise FrameError('bad length %d' % length, ST_BAD_LEN)
    total = HDR_LEN + length + CRC_LEN
    if len(b) != total:
        raise FrameError('short frame' if len(b) < total else 'trailing bytes',
                         ST_BAD_LEN)
    if crc16(b[:HDR_LEN + length]) != struct.unpack_from('<H', b, HDR_LEN + length)[0]:
        raise FrameError('bad CRC', ST_BAD_CRC)
    kind, seq, status = b[3], b[4], b[5]
    offset = struct.unpack_from('<I', b, 8)[0]
    return Frame(kind, seq, status, offset, b[HDR_LEN:HDR_LEN + length])


class FrameStream:
    """Decode self-delimiting `RS` frames from an arbitrary byte stream.

    A stream may split a frame anywhere, coalesce several frames, or carry
    garbage and CRC-damaged frames; garbage is skipped one byte at a time so a
    later valid frame resynchronises.
    """

    def __init__(self):
        self.buf = bytearray()
        self.garbage_bytes = 0
        self.bad_frames = 0

    def feed(self, data):
        if data:
            self.buf.extend(data)
        out = []
        while self.buf:
            i = self.buf.find(MAGIC)
            if i < 0:
                keep = 1 if self.buf[-1] == MAGIC[0] else 0
                self.garbage_bytes += len(self.buf) - keep
                if keep:
                    self.buf[:] = self.buf[-1:]
                else:
                    self.buf.clear()
                break
            if i:
                self.garbage_bytes += i
                del self.buf[:i]
            if len(self.buf) < HDR_LEN:
                break
            if self.buf[2] != VERSION:
                self.garbage_bytes += 1
                self.bad_frames += 1
                del self.buf[:1]
                continue
            length = struct.unpack_from('<H', self.buf, 6)[0]
            if length > MAX_PAYLOAD:
                self.garbage_bytes += 1
                self.bad_frames += 1
                del self.buf[:1]
                continue
            total = HDR_LEN + length + CRC_LEN
            if len(self.buf) < total:
                break
            candidate = bytes(self.buf[:total])
            try:
                frame = decode_frame(candidate)
            except FrameError:
                self.bad_frames += 1
                self.garbage_bytes += 1
                del self.buf[:1]
                continue
            del self.buf[:total]
            out.append(frame)
        return out


class FrameEndpoint:
    """A FrameStream plus a bounded transport wait."""

    def __init__(self, transport):
        self.transport = transport
        self.stream = FrameStream()
        self.queue = []

    def wait(self, deadline):
        while True:
            if self.queue:
                return self.queue.pop(0)
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            data = self.transport.recv(left)
            if data is None:
                raise NoAnswer('transport closed while waiting for a response')
            if data:
                self.queue.extend(self.stream.feed(data))
                continue
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            # Mock transports return immediately when no reply is queued;
            # avoid a busy-spin until the bounded deadline.
            time.sleep(min(0.002, left))


class MockReceiver:
    """Deterministic in-memory RP2350 stream receiver and fault model.

    It validates every request frame, checks offsets/CRC/whole-image CRC-32,
    acknowledges duplicate DATA/END frames idempotently, and can inject one
    bounded fault per session for HOST retry/error tests.
    """

    def __init__(self, drop_data_once=False, nack_once=False,
                 corrupt_ack_once=False, corrupt_image=False,
                 corrupt_sha=False,
                 truncate_end=False, refuse_start=False, drop_end_once=False,
                 silent=False):
        self.drop_data_once = drop_data_once
        self.nack_once = nack_once
        self.corrupt_ack_once = corrupt_ack_once
        self.corrupt_image = corrupt_image
        self.corrupt_sha = corrupt_sha
        self.truncate_end = truncate_end
        self.refuse_start = refuse_start
        self.drop_end_once = drop_end_once
        self.silent = silent
        self.state = 'idle'
        self.total = 0
        self.chunk_size = 0
        self.expected_crc = 0
        self.expected_sha256 = None
        self.received = 0
        self._image = bytearray()
        self.frames_in = []
        self.reply_log = []
        self.aborted = False
        self.done = False
        self.garbage_bytes = 0
        self.bad_frames = 0
        self._inbuf = bytearray()
        self._outbuf = bytearray()
        self._drop_fired = False
        self._nack_fired = False
        self._corrupt_fired = False
        self._end_drop_fired = False

    def image(self):
        return bytes(self._image)

    def take_reply(self):
        data = bytes(self._outbuf)
        self._outbuf.clear()
        return data

    def _reply(self, kind, seq, status=ST_OK, next_offset=0, corrupt=False):
        body = struct.pack('<I', next_offset & 0xFFFFFFFF)
        raw = encode_frame(kind, seq, status, next_offset, body)
        if corrupt:
            raw = bytearray(raw)
            raw[-1] ^= 0xFF
            raw = bytes(raw)
        self._outbuf.extend(raw)
        self.reply_log.append((kind, seq, status, next_offset, corrupt))

    def feed(self, data):
        if not data:
            return
        self._inbuf.extend(data)
        while self._inbuf:
            i = self._inbuf.find(MAGIC)
            if i < 0:
                keep = 1 if self._inbuf[-1] == MAGIC[0] else 0
                self.garbage_bytes += len(self._inbuf) - keep
                if keep:
                    self._inbuf[:] = self._inbuf[-1:]
                else:
                    self._inbuf.clear()
                break
            if i:
                self.garbage_bytes += i
                del self._inbuf[:i]
            if len(self._inbuf) < HDR_LEN:
                break
            if self._inbuf[2] != VERSION:
                self.garbage_bytes += 1
                self.bad_frames += 1
                del self._inbuf[:1]
                continue
            length = struct.unpack_from('<H', self._inbuf, 6)[0]
            if length > MAX_PAYLOAD:
                self.garbage_bytes += 1
                self.bad_frames += 1
                del self._inbuf[:1]
                continue
            total = HDR_LEN + length + CRC_LEN
            if len(self._inbuf) < total:
                break
            raw = bytes(self._inbuf[:total])
            try:
                frame = decode_frame(raw)
            except FrameError as exc:
                self.bad_frames += 1
                if exc.code == ST_BAD_CRC and raw[3] in REQUEST_TYPES:
                    seq = raw[4]
                    nxt = self.received if self.state == 'receiving' else 0
                    if not self.silent:
                        self._reply(T_NACK, seq, ST_BAD_CRC, nxt)
                del self._inbuf[:total]
                continue
            del self._inbuf[:total]
            self._handle(frame)

    def _handle(self, frame):
        self.frames_in.append(frame)
        if self.silent:
            return
        if frame.kind == T_START:
            self._on_start(frame)
        elif frame.kind == T_DATA:
            self._on_data(frame)
        elif frame.kind == T_END:
            self._on_end(frame)
        elif frame.kind == T_ABORT:
            self._on_abort(frame)
        else:
            nxt = self.received if self.state == 'receiving' else 0
            self._reply(T_NACK, frame.seq, ST_BAD_TYPE, nxt)

    def _on_start(self, frame):
        if frame.status != ST_OK or len(frame.payload) not in (10, 42):
            code = ST_BAD_LEN if len(frame.payload) not in (10, 42) else ST_PROTOCOL
            self._reply(T_NACK, frame.seq, code, 0)
            return
        if self.refuse_start:
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, 0)
            return
        if len(frame.payload) == 42:
            total, expected_crc, chunk_size, sha = START_PAYLOAD.unpack(
                frame.payload)
        else:
            total, expected_crc, chunk_size = LEGACY_START_PAYLOAD.unpack(
                frame.payload)
            sha = None
        if self.state == 'receiving':
            # Resume handshake: START header offset > 0 resumes a matching
            # in-progress image; the ACK carries the held byte count.
            if frame.offset and total == self.total \
                    and expected_crc == self.expected_crc \
                    and sha == self.expected_sha256:
                self._reply(T_ACK, frame.seq, ST_OK, self.received)
            else:
                self._reply(T_NACK, frame.seq, ST_BUSY, self.received)
            return
        if frame.offset:
            self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, 0)
            return
        if total == 0:
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, 0)
            return
        if total > MAX_IMAGE_BYTES:
            self._reply(T_NACK, frame.seq, ST_TOO_LARGE, 0)
            return
        if not MIN_CHUNK <= chunk_size <= MAX_CHUNK:
            self._reply(T_NACK, frame.seq, ST_BAD_LEN, 0)
            return
        self.state = 'receiving'
        self.total = total
        self.chunk_size = chunk_size
        self.expected_crc = expected_crc ^ (1 if self.corrupt_image else 0)
        self.expected_sha256 = sha
        if self.corrupt_sha and self.expected_sha256 is not None:
            tampered = bytearray(self.expected_sha256)
            tampered[0] ^= 0xFF
            self.expected_sha256 = bytes(tampered)
        self.received = 0
        self._image = bytearray()
        self.aborted = False
        self.done = False
        self._drop_fired = False
        self._nack_fired = False
        self._corrupt_fired = False
        self._end_drop_fired = False
        self._reply(T_ACK, frame.seq, ST_OK, 0)

    def _on_data(self, frame):
        if frame.status != ST_OK:
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, self.received)
            return
        if self.state != 'receiving':
            self._reply(T_NACK, frame.seq, ST_PROTOCOL,
                        self.received if self.state == 'done' else 0)
            return
        if self.drop_data_once and not self._drop_fired:
            self._drop_fired = True
            return
        if self.nack_once and not self._nack_fired:
            self._nack_fired = True
            self._reply(T_NACK, frame.seq, ST_BUSY, self.received)
            return
        if not frame.payload or len(frame.payload) > self.chunk_size:
            self._reply(T_NACK, frame.seq, ST_BAD_LEN, self.received)
            return
        if frame.offset == self.received:
            if self.received + len(frame.payload) > self.total:
                self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, self.received)
                return
            self._image.extend(frame.payload)
            self.received += len(frame.payload)
            corrupt = False
            if self.corrupt_ack_once and not self._corrupt_fired:
                self._corrupt_fired = True
                corrupt = True
            self._reply(T_ACK, frame.seq, ST_OK, self.received, corrupt=corrupt)
        elif frame.offset < self.received:
            end = frame.offset + len(frame.payload)
            if end <= self.received and bytes(self._image[frame.offset:end]) == frame.payload:
                self._reply(T_ACK, frame.seq, ST_OK, self.received)
            else:
                self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, self.received)
        else:
            self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, self.received)

    def _on_end(self, frame):
        if frame.status != ST_OK or frame.payload:
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, self.received)
            return
        if self.state == 'done':
            if frame.offset == self.total:
                self._reply(T_ACK, frame.seq, ST_OK, self.total)
            else:
                self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, self.total)
            return
        if self.state != 'receiving':
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, 0)
            return
        if frame.offset != self.total or self.received != self.total:
            self._reply(T_NACK, frame.seq, ST_BAD_OFFSET, self.received)
            return
        if self.drop_end_once and not self._end_drop_fired:
            self._end_drop_fired = True
            return
        if (zlib.crc32(self._image) & 0xFFFFFFFF) != self.expected_crc:
            self._reply(T_NACK, frame.seq, ST_IMAGE_CRC, self.received)
            return
        if self.expected_sha256 is not None \
                and image_sha256(self._image) != self.expected_sha256:
            self._reply(T_NACK, frame.seq, ST_IMAGE_SHA256, self.received)
            return
        if self.truncate_end:
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, max(0, self.received - 1))
            return
        self.state = 'done'
        self.done = True
        self._reply(T_ACK, frame.seq, ST_OK, self.total)

    def _on_abort(self, frame):
        if frame.status != ST_OK or frame.payload:
            nxt = self.received if self.state == 'receiving' else 0
            self._reply(T_NACK, frame.seq, ST_PROTOCOL, nxt)
            return
        self.state = 'idle'
        self.aborted = True
        self.done = False
        self.total = 0
        self.chunk_size = 0
        self.expected_crc = 0
        self.expected_sha256 = None
        self.received = 0
        self._image = bytearray()
        self._reply(T_ACK, frame.seq, ST_ABORTED, 0)


class MockTransport:
    """In-memory byte-stream transport with configurable fragmentation."""

    def __init__(self, receiver=None, request_fragment=None, reply_fragment=None):
        self.receiver = receiver if receiver is not None else MockReceiver()
        self.request_fragment = request_fragment
        self.reply_fragment = reply_fragment
        self._outbuf = bytearray()
        self.closed = False

    def send(self, data):
        if self.closed:
            raise NoAnswer('mock transport is closed')
        data = bytes(data)
        if self.request_fragment:
            for i in range(0, len(data), self.request_fragment):
                self.receiver.feed(data[i:i + self.request_fragment])
        else:
            self.receiver.feed(data)

    def recv(self, timeout):
        if self.closed:
            return None
        if not self._outbuf:
            pending = self.receiver.take_reply()
            if pending:
                self._outbuf.extend(pending)
        if not self._outbuf:
            return b''
        n = self.reply_fragment or len(self._outbuf)
        chunk = bytes(self._outbuf[:n])
        del self._outbuf[:n]
        return chunk

    def close(self):
        self.closed = True


class TcpTransport:
    """Wi-Fi byte-stream client; unit tests use loopback 127.0.0.1 only."""

    def __init__(self, host, port, timeout):
        self.timeout = timeout
        self.closed = False
        try:
            self.sock = socket.create_connection((host, port), timeout=timeout)
            self.sock.settimeout(timeout)
        except OSError as exc:
            raise NoAnswer('cannot connect to %s:%d: %s' % (host, port, exc))

    def send(self, data):
        if self.closed:
            raise NoAnswer('tcp transport is closed')
        try:
            self.sock.sendall(data)
        except OSError as exc:
            self.closed = True
            raise NoAnswer('tcp write failed: %s' % exc)

    def recv(self, timeout):
        if self.closed:
            return None
        try:
            ready, _, _ = select.select([self.sock], [], [], max(0.0, timeout))
        except (OSError, ValueError) as exc:
            raise NoAnswer('tcp select failed: %s' % exc)
        if not ready:
            return b''
        try:
            data = self.sock.recv(4096)
        except OSError as exc:
            raise NoAnswer('tcp read failed: %s' % exc)
        if not data:
            self.closed = True
            return None
        return data

    def close(self):
        if not self.closed:
            self.closed = True
            try:
                self.sock.close()
            except OSError:
                pass


class ImageStreamer:
    """Stop-and-wait bounded host streamer with offset-checked ACK/NACKs."""

    def __init__(self, transport, chunk_size=DEFAULT_CHUNK,
                 timeout=DEFAULT_TIMEOUT, retries=DEFAULT_RETRIES,
                 transport_name='mock', say=None):
        self.transport = transport
        self.endpoint = FrameEndpoint(transport)
        self.chunk_size = chunk_size
        self.timeout = timeout
        self.retries = retries
        self.transport_name = transport_name
        self.say = say
        self.image_bytes = 0
        self.image_crc32 = 0
        self.image_sha256 = b''
        self.resumed_from = 0
        self.chunks = 0
        self.frames_sent = 0
        self.data_frames = 0
        self.retransmits = 0
        self.acks = 0
        self.nacks = 0
        self.timeouts = 0
        self.aborts_sent = 0
        self.received_bytes = 0
        self.done = False
        self._last_seq = 0
        self._last_offset = 0
        self._shown = -1

    def _progress(self, text):
        if self.say:
            self.say(text)

    def _abort(self):
        raw = encode_frame(T_ABORT, self._last_seq & 0xFF, ST_OK,
                           self._last_offset, b'')
        try:
            self.transport.send(raw)
            self.aborts_sent += 1
        except Exception:
            pass

    def _request(self, kind, seq, offset, payload=b'', expected_next=0):
        raw = encode_frame(kind, seq, ST_OK, offset, payload)
        self._last_seq = seq
        self._last_offset = offset
        last_reason = 'timeout'
        label = TYPE_NAMES.get(kind, str(kind))
        for attempt in range(self.retries):
            if attempt:
                self.retransmits += 1
            self.frames_sent += 1
            if kind == T_DATA:
                self.data_frames += 1
            try:
                self.transport.send(raw)
            except OSError as exc:
                raise NoAnswer('transport write failed: %s' % exc)
            deadline = time.monotonic() + self.timeout
            while True:
                resp = self.endpoint.wait(deadline)
                if resp is None:
                    self.timeouts += 1
                    last_reason = ('timeout waiting for response to %s seq %d'
                                   % (label, seq))
                    break
                if resp.seq != seq or resp.kind not in (T_ACK, T_NACK, T_FAULT):
                    continue
                if resp.kind == T_FAULT:
                    raise Refused('receiver fault: %s' %
                                  STATUS_NAMES.get(resp.status, hex(resp.status)),
                                  resp.status)
                if len(resp.payload) != 4:
                    raise Refused('receiver sent a malformed %s response' %
                                  TYPE_NAMES.get(resp.kind, 'response'),
                                  ST_PROTOCOL)
                nxt = struct.unpack('<I', resp.payload)[0]
                if resp.kind == T_NACK:
                    self.nacks += 1
                    why = STATUS_NAMES.get(resp.status, hex(resp.status))
                    if resp.status in RETRYABLE_NACK:
                        if attempt + 1 < self.retries:
                            last_reason = ('receiver NACK %s for %s seq %d'
                                           % (why, label, seq))
                            break
                        raise NoAnswer('receiver kept rejecting %s seq %d (%s) '
                                       'after %d attempts'
                                       % (label, seq, why, self.retries))
                    raise Refused('receiver NACK %s for %s seq %d at offset %d '
                                  '(next %d)' % (why, label, seq, offset, nxt),
                                  resp.status)
                if resp.status != ST_OK:
                    raise Refused('receiver ACK status %s for %s seq %d' %
                                  (STATUS_NAMES.get(resp.status, hex(resp.status)),
                                   label, seq), resp.status)
                if expected_next is not None and nxt != expected_next:
                    raise Refused('receiver acknowledged offset %d, expected %d'
                                  % (nxt, expected_next), ST_PROTOCOL)
                self.acks += 1
                self.received_bytes = nxt
                return nxt
        raise NoAnswer('%s after %d attempts' % (last_reason, self.retries))

    def run(self, image, resume_offset=0):
        self.image_bytes = len(image)
        self.image_crc32 = image_crc32(image)
        self.image_sha256 = image_sha256(image)
        if not 0 <= resume_offset <= len(image):
            raise Refused('resume offset %d outside image of %d bytes'
                          % (resume_offset, len(image)), ST_BAD_OFFSET)
        self.chunks = (len(image) + self.chunk_size - 1) // self.chunk_size
        try:
            self._progress('streaming %d bytes in %d chunks of %d over %s' %
                           (self.image_bytes, self.chunks, self.chunk_size,
                            self.transport_name))
            start = START_PAYLOAD.pack(self.image_bytes, self.image_crc32,
                                       self.chunk_size, self.image_sha256)
            acked = self._request(T_START, 0, resume_offset, start,
                                  expected_next=None)
            if resume_offset == 0 and acked != 0:
                raise Refused('fresh START acknowledged offset %d' % acked,
                              ST_PROTOCOL)
            if acked > self.image_bytes or \
                    (acked % self.chunk_size and acked != self.image_bytes):
                raise Refused('resume acknowledged unaligned offset %d'
                              % acked, ST_BAD_OFFSET)
            self.resumed_from = acked
            seq = 1
            offset = acked
            while offset < self.image_bytes:
                payload = image[offset:offset + self.chunk_size]
                self._request(T_DATA, seq & 0xFF, offset, payload,
                              expected_next=offset + len(payload))
                self._last_seq = (seq + 1) & 0xFF
                self._last_offset = offset + len(payload)
                offset += len(payload)
                seq += 1
                percent = offset * 100 // self.image_bytes
                if percent >= self._shown + 25:
                    self._shown = percent
                    self._progress('%d%%' % percent)
            self._request(T_END, seq & 0xFF, self.image_bytes, b'',
                          expected_next=self.image_bytes)
            self._last_seq = (seq + 1) & 0xFF
            self._last_offset = self.image_bytes
            self.done = True
            self._progress('%d bytes streamed, %d data chunks, %d retransmits' %
                           (self.image_bytes, self.chunks, self.retransmits))
            return {
                'schema': RESULT_SCHEMA,
                'ok': True,
                'status': 'streamed',
                'dry_run': False,
                'transport': self.transport_name,
                'image_bytes': self.image_bytes,
                'image_crc32': self.image_crc32,
                'image_sha256': self.image_sha256.hex(),
                'resumed_from': self.resumed_from,
                'chunk_size': self.chunk_size,
                'chunks': self.chunks,
                'frames_sent': self.frames_sent,
                'data_frames': self.data_frames,
                'retransmits': self.retransmits,
                'acks': self.acks,
                'nacks': self.nacks,
                'timeouts': self.timeouts,
                'aborts_sent': self.aborts_sent,
                'received_bytes': self.received_bytes,
                'timeout': self.timeout,
                'retries': self.retries,
            }
        except (Refused, NoAnswer):
            self._abort()
            raise


def make_mock_receiver(fault='none'):
    if fault not in MOCK_FAULTS:
        raise ValueError('unknown mock fault %r' % fault)
    return MockReceiver(
        drop_data_once=fault == 'drop-data-once',
        nack_once=fault == 'nack-data-once',
        corrupt_ack_once=fault == 'corrupt-ack-once',
        corrupt_image=fault == 'corrupt-image',
        corrupt_sha=fault == 'corrupt-sha',
        truncate_end=fault == 'truncate-end',
        refuse_start=fault == 'refuse-start',
        drop_end_once=fault == 'drop-end-once',
    )


def dry_run_result(image, args):
    chunks = (len(image) + args.chunk_size - 1) // args.chunk_size
    return {
        'schema': RESULT_SCHEMA,
        'ok': True,
        'status': 'dry_run',
        'dry_run': True,
        'transport': args.transport,
        'image_bytes': len(image),
        'image_crc32': image_crc32(image),
        'image_sha256': image_sha256(image).hex(),
        'resumed_from': getattr(args, 'resume_offset', 0),
        'chunk_size': args.chunk_size,
        'chunks': chunks,
        'frames_planned': chunks + 2,
        'frames_sent': 0,
        'data_frames': 0,
        'retransmits': 0,
        'acks': 0,
        'nacks': 0,
        'timeouts': 0,
        'aborts_sent': 0,
        'received_bytes': 0,
        'timeout': args.timeout,
        'retries': args.retries,
    }


def emit_invalid(message):
    doc = {'schema': RESULT_SCHEMA, 'ok': False, 'status': 'invalid',
           'error': message}
    print(json.dumps(doc, sort_keys=True, separators=(',', ':')), flush=True)
    print('a2rp2350_stream: ' + message, file=sys.stderr, flush=True)
    raise SystemExit(2)


def open_transport(args):
    if args.transport == 'mock':
        receiver = make_mock_receiver(args.mock_fault)
        return MockTransport(receiver, request_fragment=7, reply_fragment=5)
    return TcpTransport(args.host, args.port, args.timeout)


def main(argv=None):
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    json_requested = '--json' in raw_argv

    class Parser(argparse.ArgumentParser):
        def error(self, message):
            if json_requested:
                emit_invalid(message)
            super().error(message)

    number = lambda s: int(s, 0)
    ap = Parser(description=__doc__.split('\n')[0])
    ap.add_argument('image', help='image file to stream (1 byte .. 16 MiB)')
    ap.add_argument('--transport', choices=('mock', 'tcp'), default='mock',
                    help='mock: deterministic in-memory receiver; tcp: Wi-Fi byte stream')
    ap.add_argument('--host', default='127.0.0.1', help='tcp peer address (Wi-Fi)')
    ap.add_argument('--port', type=number, default=DEFAULT_PORT,
                    help='tcp peer port (default %d)' % DEFAULT_PORT)
    ap.add_argument('--chunk-size', type=number, default=DEFAULT_CHUNK,
                    help='DATA chunk bytes, %d to %d' % (MIN_CHUNK, MAX_CHUNK))
    ap.add_argument('--timeout', type=float, default=DEFAULT_TIMEOUT,
                    help='per-frame response timeout, seconds (max %g)' % MAX_TIMEOUT)
    ap.add_argument('--retries', type=number, default=DEFAULT_RETRIES,
                    help='attempts per request, 1 to %d' % MAX_RETRIES)
    ap.add_argument('--dry-run', action='store_true',
                    help='validate image/options and print the chunk plan; open no transport')
    ap.add_argument('--json', action='store_true',
                    help='print one deterministic JSON result object on stdout')
    ap.add_argument('--mock-fault', choices=MOCK_FAULTS, default='none',
                    help='deterministic mock receiver fault injection (mock only)')
    ap.add_argument('--resume-offset', type=number, default=0,
                    help='resume a matching in-progress receiver session at '
                         'this byte offset (0 = fresh stream)')
    args = ap.parse_args(argv)

    def fail_usage(message):
        if json_requested:
            emit_invalid(message)
        ap.error(message)

    if not (MIN_CHUNK <= args.chunk_size <= MAX_CHUNK):
        fail_usage('--chunk-size is %d to %d' % (MIN_CHUNK, MAX_CHUNK))
    if not math.isfinite(args.timeout) or not 0 < args.timeout <= MAX_TIMEOUT:
        fail_usage('--timeout must be positive, finite and at most %g seconds' %
                   MAX_TIMEOUT)
    if not 1 <= args.retries <= MAX_RETRIES:
        fail_usage('--retries must be 1 to %d' % MAX_RETRIES)
    if not 1 <= args.port <= 0xFFFF:
        fail_usage('--port is 1 to 65535')
    if not args.host or any(c.isspace() or ord(c) < 32 for c in args.host):
        fail_usage('--host must be a non-empty host name or address')
    if args.mock_fault != 'none' and args.transport != 'mock':
        fail_usage('--mock-fault is only valid with --transport mock')
    if args.resume_offset < 0:
        fail_usage('--resume-offset must not be negative')

    try:
        st = os.stat(args.image)
    except OSError as exc:
        fail_usage(str(exc))
    if not stat.S_ISREG(st.st_mode):
        fail_usage('%s is not a regular file' % args.image)
    if st.st_size == 0:
        fail_usage('image is empty')
    if st.st_size > MAX_IMAGE_BYTES:
        fail_usage('image is %d bytes; maximum is %d' % (st.st_size, MAX_IMAGE_BYTES))
    try:
        with open(args.image, 'rb') as stream:
            image = stream.read()
    except OSError as exc:
        fail_usage(str(exc))
    if not image or len(image) > MAX_IMAGE_BYTES:
        fail_usage('image size %d is outside 1..%d bytes' %
                   (len(image), MAX_IMAGE_BYTES))
    if args.resume_offset > len(image):
        fail_usage('--resume-offset %d exceeds image size %d' %
                   (args.resume_offset, len(image)))

    say = lambda text: print('a2rp2350_stream: ' + text,
                             file=(sys.stderr if args.json else sys.stdout),
                             flush=True)

    def emit(doc):
        if args.json:
            print(json.dumps(doc, sort_keys=True, separators=(',', ':')),
                  flush=True)

    if args.dry_run:
        result = dry_run_result(image, args)
        if args.json:
            emit(result)
        else:
            say('dry run: %d bytes, %d chunks of %d, crc32=0x%08x, '
                'transport=%s, no frames sent'
                % (len(image), result['chunks'], args.chunk_size,
                   result['image_crc32'], args.transport))
        return 0

    transport = None
    streamer = None
    try:
        transport = open_transport(args)
        streamer = ImageStreamer(transport, args.chunk_size, args.timeout,
                                 args.retries, args.transport, say)
        result = streamer.run(image, resume_offset=args.resume_offset)
        emit(result)
        return 0
    except Refused as exc:
        say('refused: %s' % exc)
        status, code = 'refused', 1
        error = str(exc)
    except NoAnswer as exc:
        say(str(exc))
        status, code = 'no_answer', 3
        error = str(exc)
    except Exception as exc:
        say('%s: %s' % (type(exc).__name__, exc))
        status, code = 'error', 1
        error = '%s: %s' % (type(exc).__name__, exc)
    finally:
        if transport is not None:
            transport.close()

    doc = {
        'schema': RESULT_SCHEMA, 'ok': False, 'status': status,
        'error': error, 'dry_run': False, 'transport': args.transport,
        'image_bytes': len(image), 'image_crc32': image_crc32(image),
        'image_sha256': image_sha256(image).hex(),
        'resumed_from': args.resume_offset,
        'chunk_size': args.chunk_size,
        'chunks': (len(image) + args.chunk_size - 1) // args.chunk_size,
        'timeout': args.timeout, 'retries': args.retries,
        'frames_sent': 0, 'data_frames': 0, 'retransmits': 0, 'acks': 0,
        'nacks': 0, 'timeouts': 0, 'aborts_sent': 0, 'received_bytes': 0,
    }
    if streamer is not None:
        for key in ('frames_sent', 'data_frames', 'retransmits', 'acks',
                    'nacks', 'timeouts', 'aborts_sent', 'received_bytes'):
            doc[key] = getattr(streamer, key)
    emit(doc)
    return code


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(1)
