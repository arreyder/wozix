#!/usr/bin/env python3
"""A2-2020: tap-RPC client for cmd/a2wpuhil (-sock) -- the P2 HOST preflight.

Drives the emulated WPU register file over <dir>/wpuhil.sock with the same
4-byte {op, off, val, seq} RPC the MAME Lua tap uses, and runs the P2 oracle
sequence: PING, CAPS, ECHO 255, crc32.wpu LOAD+EXEC on b"123456789"
(0xCBF43926), bad-CRC FAULT + resync, allowlist refusal, final PING.

    wpuhil-client.py SOCK MODULE_DIR      # prints one line per step, PASS/FAIL
"""
import socket
import struct
import sys
import zlib

M0, M1 = 0x57, 0x50
REG_STATUS, REG_TX, REG_RX, REG_RXCNT = 4, 6, 7, 8


def crc16(b):
    c = 0xFFFF
    for v in b:
        c ^= v << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def frame(t, seq, payload=b"", st=0):
    h = bytes([M0, M1, 1, t, seq, st, len(payload) & 0xFF, len(payload) >> 8]) + payload
    c = crc16(h)
    return h + bytes([c & 0xFF, c >> 8])


class Tap:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.s.connect(path)
        self.seq = 0
        assert self.rpc(ord("H"), 0, 1) == 1, "hello"

    def rpc(self, op, off, val):
        self.seq = (self.seq + 1) & 0xFF
        self.s.sendall(bytes([op, off, val, self.seq]))
        r = b""
        while len(r) < 4:
            r += self.s.recv(4 - len(r))
        if r[0] != 0 or r[2] != self.seq:
            raise RuntimeError("rpc fault %r" % r)
        return r[1]

    def txn(self, raw):
        for b in raw:
            self.rpc(ord("W"), REG_TX, b)
        out = bytearray()
        while self.rpc(ord("R"), REG_RXCNT, 0):
            out.append(self.rpc(ord("R"), REG_RX, 0))
        return bytes(out)


def parse(b):
    if len(b) < 10 or b[0] != M0 or b[1] != M1:
        return None
    n = b[6] | b[7] << 8
    if crc16(b[: 8 + n]) != (b[8 + n] | b[9 + n] << 8):
        return None
    return b[3], b[4], b[5], b[8 : 8 + n]


def main():
    sock, mods = sys.argv[1], sys.argv[2]
    tap = Tap(sock)
    fails = 0
    seq = [0x10]

    def step(name, raw, want):
        nonlocal fails
        r = parse(tap.txn(raw))
        ok = r is not None and want(r)
        fails += not ok
        desc = "none" if r is None else "type=%02X seq=%02X st=%02X len=%d" % (r[0], r[1], r[2], len(r[3]))
        print("%-4s %-22s %s" % ("ok" if ok else "FAIL", name, desc))
        return r

    def nxt():
        seq[0] = (seq[0] + 1) & 0xFF
        return seq[0]

    step("PING", frame(1, nxt()), lambda r: r[0] == 0x81 and r[2] == 0)
    c = step("CAPS", frame(2, nxt()), lambda r: r[0] == 0x82 and r[2] == 0 and len(r[3]) >= 20)
    if c:
        print("     caps=%s" % c[3].hex())
    e = bytes((i * 7 + 3) & 0xFF for i in range(255))
    step("ECHO 255", frame(3, nxt(), e), lambda r: r[0] == 0x83 and r[3] == e)
    img = open(mods + "/crc32.wpu", "rb").read()
    mid = struct.unpack_from("<I", img, 8)[0]
    step("LOAD_BEGIN", frame(0x20, nxt(), struct.pack("<IH", mid, len(img))), lambda r: r[2] == 0)
    for off in range(0, len(img), 64):
        step("LOAD_CHUNK @%d" % off, frame(0x21, nxt(), struct.pack("<H", off) + img[off : off + 64]),
             lambda r: r[2] == 0)
    step("LOAD_END", frame(0x22, nxt()), lambda r: r[2] == 0)
    data = b"123456789"
    x = step("EXEC crc32", frame(0x23, nxt(), struct.pack("<IHH", mid, len(data), 0) + data),
             lambda r: r[2] == 0 and len(r[3]) >= 4
             and struct.unpack_from("<I", r[3])[0] == 0xCBF43926 == zlib.crc32(data))
    if x and len(x[3]) >= 4:
        print("     crc32=0x%08X" % struct.unpack_from("<I", x[3])[0])
    bad = bytearray(frame(1, 0x42))
    bad[-1] ^= 0xFF
    step("NEG bad-CRC", bytes(bad), lambda r: r[0] == 0xF0 and r[2] == 0x05)
    step("PING resync", frame(1, nxt()), lambda r: r[0] == 0x81 and r[2] == 0)
    step("NEG refused 0x31", frame(0x31, nxt(), b"\x01\x02\x03"), lambda r: r[0] == 0xF0 and r[2] == 0xE0)
    step("PING final", frame(1, nxt()), lambda r: r[0] == 0x81 and r[2] == 0)
    print("wpuhil-client: " + ("PASS" if fails == 0 else "FAIL %d" % fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
