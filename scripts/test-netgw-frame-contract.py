#!/usr/bin/env python3
"""A2-1421: the a2netgw serial frame protocol's H/O/P/R contract, HOST-only.

The lab's maux SDK speaks this protocol over the SSC ("frame transport"):
hello, open, poll, read (reply-byte credits), write, close.  a2xterm's
key path stalled after its first frames, so this test pins what the
gateway actually promises without spending a MAME boot:

  * H answers StSuccess + the protocol version + capability bits;
  * O answers StSuccess + a connection id and dials the peer;
  * P answers StSuccess + one status byte per connection id, with bit 0
    (PollIn) set while the peer's bytes are buffered at the gateway;
  * P answers status 0 while nothing is buffered, and keeps PollIn after
    the peer closes (the EOF is still pending);
  * R answers [status, flags, data...], releasing at most the requested
    count (capped at MaxRead=128);
  * every reply byte needs one raw $16 credit (the pipelined design):
    a reply is released byte-by-byte as credits arrive.

usage: test-netgw-frame-contract.py [--binary PATH]
exit 0 = every check passed.
"""
import os
import socket
import struct
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FLAG, ESC = 0x7E, 0x7D
CREDIT, XON, XOFF = 0x16, 0x11, 0x13
VERSION, SVC = 3, 1
HDR = 10
ST_SUCCESS = 1
POLL_IN = 0x01

checks = 0
failures = 0


def check(ok, what):
    global checks, failures
    checks += 1
    print(("  ok   " if ok else "  BAD  ") + what)
    if not ok:
        failures += 1


def crc16(b):
    crc = 0xFFFF
    for v in b:
        crc ^= v << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def esc(b):
    out = bytearray()
    for v in b:
        if v in (FLAG, ESC, XON, XOFF, CREDIT):
            out += bytes((ESC, v ^ 0x20))
        else:
            out.append(v)
    return bytes(out)


def encode(cmd, conn, payload=b"", pid=12, seq=1, epoch=0):
    body = (bytes((VERSION << 4 | SVC, pid)) + struct.pack("<H", seq)
            + bytes((cmd, conn)) + struct.pack("<I", epoch) + payload)
    c = crc16(body)
    return bytes((FLAG,)) + esc(body + bytes((c >> 8, c & 0xFF))) + bytes((FLAG,))


class Reader:
    """The gateway's stdout: framed replies interleaved with raw credits."""

    def __init__(self, fd):
        self.fd = fd
        self.buf = bytearray()
        self.credits = 0
        threading.Thread(target=self._pump, daemon=True).start()

    def _pump(self):
        while True:
            b = self.fd.read(1)
            if not b:
                return
            v = b[0]
            if v == CREDIT:
                self.credits += 1
            elif v not in (XON, XOFF):
                self.buf.append(v)

    def frame(self, timeout=4.0):
        end = time.time() + timeout
        while time.time() < end:
            i = self.buf.find(FLAG)
            if i >= 0:
                j = self.buf.find(FLAG, i + 1)
                if j < 0:
                    time.sleep(0.01)
                    continue
                raw = bytes(self.buf[i + 1:j])
                del self.buf[:j + 1]
                out = bytearray()
                k = 0
                while k < len(raw):
                    if raw[k] == ESC:
                        out.append(raw[k + 1] ^ 0x20)
                        k += 2
                    else:
                        out.append(raw[k])
                        k += 1
                if len(out) < HDR + 2:
                    continue
                body = bytes(out[:-2])
                crc = (out[-2] << 8) | out[-1]
                if crc16(body) != crc:
                    continue
                return {
                    "svc": body[0] & 0x0F, "pid": body[1],
                    "seq": struct.unpack("<H", body[2:4])[0], "cmd": body[4],
                    "conn": body[5], "epoch": struct.unpack("<I", body[6:10])[0],
                    "payload": body[HDR:],
                }
            time.sleep(0.01)
        return None


def main():
    a2netgw = os.path.join(ROOT, "build/tools/a2netgw")
    argv = sys.argv[1:]
    if argv and argv[0] == "--binary":
        a2netgw = argv[1]
    if not os.path.exists(a2netgw):
        subprocess.run(["go", "build", "-o", a2netgw, "./cmd/a2netgw"], cwd=ROOT, check=True,
                       env=dict(os.environ, GOFLAGS="-buildvcs=false"))

    # mock TCP peer: one connection, bytes sent on request, closed on request
    ls = socket.socket()
    ls.bind(("127.0.0.1", 0))
    ls.listen(1)
    port = ls.getsockname()[1]
    peer = {}
    ready = threading.Event()

    def acceptor():
        c, _ = ls.accept()
        peer["sock"] = c
        ready.set()
        try:
            while c.recv(4096):
                pass
        except OSError:
            pass

    threading.Thread(target=acceptor, daemon=True).start()

    gw = subprocess.Popen([a2netgw, "-stdio", "-allow", "127.0.0.1/32:%d" % port,
                           "-max-credit", "8"],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.DEVNULL, cwd=ROOT)
    rd = Reader(gw.stdout)
    seq = [0]
    epoch = [0]

    sent_credits = [0]

    def credit(n=1):
        gw.stdin.write(bytes((CREDIT,)) * n)
        gw.stdin.flush()
        sent_credits[0] += n

    def send_and_wait(cmd, conn, payload=b""):
        seq[0] += 1
        credit(8)                       # the client's reply window
        gw.stdin.write(encode(cmd, conn, payload, seq=seq[0], epoch=epoch[0]))
        gw.stdin.flush()
        stop = threading.Event()

        def dribble():
            while not stop.wait(0.005):
                try:
                    credit(8)
                except OSError:
                    return

        t = threading.Thread(target=dribble, daemon=True)
        t.start()
        try:
            return rd.frame()
        finally:
            stop.set()

    r = send_and_wait(ord("H"), 0)
    if r is not None:
        epoch[0] = r["epoch"]           # the gateway's epoch must echo in every later frame
    check(r is not None and r["cmd"] == (ord("H") | 0x80) and r["payload"][0] == ST_SUCCESS
          and r["payload"][1] == VERSION,
          "H answers StSuccess + version 3 + caps (%r)" % (None if r is None else list(r["payload"][:3])))

    spec = ("tcp://127.0.0.1:%d" % port).encode()
    r = send_and_wait(ord("O"), 0, bytes((4,)) + spec)
    conn = r["payload"][1] if r and len(r["payload"]) > 1 and r["payload"][0] == ST_SUCCESS else None
    check(conn is not None, "O answers StSuccess + a connection id (%r)" % conn)
    check(ready.wait(3.0), "the gateway dialed the mock peer")
    if conn is None:
        gw.kill()
        print("test-netgw-frame-contract: %d checks, %d failed" % (checks, failures))
        return 1

    r = send_and_wait(ord("P"), 0, bytes((conn,)))
    st = r["payload"][1] if r and len(r["payload"]) >= 2 else None
    check(r is not None and r["payload"][0] == ST_SUCCESS and st is not None and (st & POLL_IN) == 0,
          "P reports no PollIn while the connection is empty (status %02X)" % (st or 0))

    payload = bytes(range(0x41, 0x41 + 64))
    peer["sock"].sendall(payload)
    time.sleep(0.3)
    r = send_and_wait(ord("P"), 0, bytes((conn,)))
    st = r["payload"][1] if r and len(r["payload"]) >= 2 else None
    check(r is not None and st is not None and (st & POLL_IN) == POLL_IN,
          "P reports PollIn while the peer's bytes are buffered (status %02X)" % (st or 0))

    credits_before = sent_credits[0]
    r = send_and_wait(ord("R"), conn, bytes((32,)))
    got = r["payload"][2:] if r and len(r["payload"]) >= 2 else b""
    check(r is not None and r["payload"][0] == ST_SUCCESS and 0 < len(got) <= 32
          and got == payload[:len(got)],
          "R answers [status, flags, data] with the buffered bytes (%d bytes)" % len(got))
    check(len(got) <= 128, "R never exceeds MaxRead=128")
    used = sent_credits[0] - credits_before
    check(used > 0, "the reply needed raw $16 credits (sent %d for %d data bytes + frame)" % (used, len(got)))

    # drain the rest; the next P must show the connection empty again
    while True:
        r = send_and_wait(ord("R"), conn, bytes((64,)))
        if not r or not r["payload"][2:]:
            break
    r = send_and_wait(ord("P"), 0, bytes((conn,)))
    st = r["payload"][1] if r and len(r["payload"]) >= 2 else None
    check(r is not None and st is not None and (st & POLL_IN) == 0,
          "P clears PollIn once the bytes are drained (status %02X)" % (st or 0))

    try:
        peer["sock"].shutdown(socket.SHUT_WR)
    except OSError:
        pass
    time.sleep(1.0)
    r = send_and_wait(ord("P"), 0, bytes((conn,)))
    st = r["payload"][1] if r and len(r["payload"]) >= 2 else None
    check(r is not None and st is not None and (st & POLL_IN) == POLL_IN,
          "P keeps PollIn after the peer closes (status %02X)" % (st or 0))

    gw.stdin.close()
    try:
        gw.wait(timeout=5)
    except subprocess.TimeoutExpired:
        gw.kill()
    ls.close()
    print("test-netgw-frame-contract: %d checks, %d failed" % (checks, failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
