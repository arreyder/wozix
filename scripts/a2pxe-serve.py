#!/usr/bin/env python3
"""A2PXE host responder: answer an A2PXE SSC boot ping with a framed image.

stdlib-only. Speaks the A2PXE wire frame over a serial line:
  magic "PX01" | load(2 LE) | len(2 LE) | entry(2 LE) | payload | crc16(2 BE)
where crc16 = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over
magic..payload. The 6502 ROM (apps/a2pxe/a2pxe_rom.s) uses the same vector.
"""
import argparse
import os
import sys
import time

MAGIC = b"PX01"
PING = b"A2PXE1\r\n"
OK = b"OK\r\n"
ERR = b"ERR\r\n"


def crc16_ccitt(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def frame(payload, load, entry, magic=MAGIC):
    body = (magic + int(load).to_bytes(2, "little") + len(payload).to_bytes(2, "little")
            + int(entry).to_bytes(2, "little") + payload)
    return body + crc16_ccitt(body).to_bytes(2, "big")


def parse_frame(data):
    """Return (load, entry, payload) or raise ValueError."""
    if len(data) < 12 or data[:4] != MAGIC:
        raise ValueError("bad magic")
    load = int.from_bytes(data[4:6], "little")
    length = int.from_bytes(data[6:8], "little")
    entry = int.from_bytes(data[8:10], "little")
    payload = data[10:10 + length]
    if len(payload) != length:
        raise ValueError("short payload")
    got = int.from_bytes(data[10 + length:12 + length], "big")
    if crc16_ccitt(data[:10 + length]) != got:
        raise ValueError("bad crc")
    return load, entry, payload


def wait_for(read, needle, timeout):
    buf = b""
    deadline = time.time() + timeout
    while time.time() < deadline:
        b = read(1)
        if not b:
            continue
        buf = (buf + b)[-len(needle):]
        if buf == needle:
            return True
    return False


def respond(read, write, payload, load, entry, timeout=3.0, log=lambda m: None):
    """Answer one A2PXE boot ping. Returns 'ok' | 'err' | 'timeout'."""
    if not wait_for(read, PING, timeout):
        log("a2pxe: no boot ping")
        return "timeout"
    log(f"a2pxe: ping -> {len(payload)} B at ${load:04X}, entry ${entry:04X}")
    time.sleep(0.01)   # 10 ms settle: card 1-byte RX buffer + txbyte pacing
    write(frame(payload, load, entry))
    deadline = time.time() + 5.0
    buf = b""
    while time.time() < deadline:
        b = read(1)
        if not b:
            continue
        buf += b
        if buf.endswith(OK):
            log("a2pxe: OK")
            return "ok"
        if buf.endswith(ERR):
            log("a2pxe: ERR")
            return "err"
    log("a2pxe: timeout waiting for OK/ERR")
    return "timeout"


def _lock(path):
    if os.getenv("A2_SERIAL_LOCK_HELD") == "1":
        return None
    env = os.getenv("A2_SERIAL_LOCK", path + ".a2pxe.lock")
    if env == "none":
        return None
    import fcntl
    f = os.open(env, os.O_RDONLY | os.O_CREAT, 0o644)
    try:
        fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        os.close(f)
        raise SystemExit(f"a2pxe: serial lock busy ({env})")
    return f


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--port", required=True, help="serial device (or PTY) path")
    ap.add_argument("--file", required=True, help="raw .bin to deliver")
    ap.add_argument("--load-addr", type=lambda s: int(s, 0), default=0x2000)
    ap.add_argument("--entry-addr", type=lambda s: int(s, 0), default=0x2000)
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("--timeout", type=float, default=3.0)
    ap.add_argument("--no-lock", action="store_true")
    a = ap.parse_args(argv)
    with open(a.file, "rb") as f:
        payload = f.read()
    lockfd = None
    if not a.no_lock:
        lockfd = _lock(a.port)
    import termios
    fd = os.open(a.port, os.O_RDWR | os.O_NOCTTY)
    attr = termios.tcgetattr(fd)
    attr[0] = attr[1] = attr[3] = 0
    attr[2] = termios.CS8 | termios.CLOCAL | termios.CREAD
    attr[4] = attr[5] = getattr(termios, f"B{a.baud}")
    attr[6][termios.VMIN] = 0
    attr[6][termios.VTIME] = 1
    termios.tcsetattr(fd, termios.TCSANOW, attr)
    termios.tcflush(fd, termios.TCIOFLUSH)
    try:
        rc = respond(lambda n: os.read(fd, n), lambda d: os.write(fd, d),
                     payload, a.load_addr, a.entry_addr, a.timeout, log=lambda m: print(m, file=sys.stderr))
    finally:
        os.close(fd)
        if lockfd is not None:
            os.close(lockfd)
    return 0 if rc == "ok" else 1


if __name__ == "__main__":
    sys.exit(main())
