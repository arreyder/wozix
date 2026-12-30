#!/usr/bin/env python3
"""Host peer for the A2CoGS throughput benchmark (A2-1362).

The guest tool (apps/maux/cogsbench.c -> /bin/cogsbench) measures the card;
this peer is the far end of its TCP and HTTP streaming tests.  It listens on
one port and adapts to the first bytes of each connection:

  * no bytes within --idle seconds  -> source: send --bytes bytes, then close
    (the guest's `stream -r` read path);
  * a line starting with GET/POST/HEAD -> HTTP: answer /bench with
    Content-Length: <bytes> and that many body bytes (the guest's HTTP
    streaming path, which passes the size in ?bytes=N);
  * anything else                   -> sink: drain until EOF or --bytes
    (the guest's `stream` transmit path).

Every run logs bytes, seconds and KB/s, and `--parse` folds a captured
cogsbench KEY=VALUE transcript into a stable summary.

Usage:
  bench-cogs-throughput.py [--bind HOST] [--port PORT] [--bytes N]
                           [--idle SECONDS] [--log FILE] [--once]
  bench-cogs-throughput.py --parse [FILE]

The listener prints `LISTEN <host> <port>` as soon as it is bound (port 0
picks an ephemeral port) so a test or runner can discover it.
"""
import argparse
import socket
import sys
import threading
import time

DEFAULT_BYTES = 65536
HTTP_METHODS = (b"GET", b"POST", b"HEAD")


def kbps(nbytes, seconds):
    if seconds <= 0:
        return 0.0
    return (nbytes / 1024.0) / seconds


class Peer:
    def __init__(self, host, port, nbytes, idle, log):
        self.host = host
        self.port = port
        self.nbytes = nbytes
        self.idle = idle
        self.log = log
        self.sock = None
        self.threads = []
        self.stop = threading.Event()

    def _log(self, line):
        print(line, flush=True)
        if self.log:
            with open(self.log, "a") as f:
                f.write(line + "\n")

    def bind(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((self.host, self.port))
        self.sock.listen(8)
        self.host, self.port = self.sock.getsockname()[:2]
        self._log("LISTEN %s %d" % (self.host, self.port))

    def serve_once(self, conn):
        conn.settimeout(self.idle)
        first = b""
        try:
            first = conn.recv(4096)
        except socket.timeout:
            first = b""
        except OSError:
            first = b""
        if first[:3] in HTTP_METHODS or first.startswith(b"GET ") \
                or first.startswith(b"POST ") or first.startswith(b"HEAD "):
            self._http(conn, first)
        elif first:
            self._sink(conn, first)
        else:
            self._source(conn)
        try:
            conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        conn.close()

    def _sink(self, conn, first):
        got = len(first)
        t0 = time.monotonic()
        cap = max(self.nbytes, 64 << 20)   # drain to EOF, with a hard ceiling
        conn.settimeout(self.idle)
        while got < cap:
            try:
                chunk = conn.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            got += len(chunk)
        dt = time.monotonic() - t0
        self._log("RUN mode=sink bytes=%d seconds=%.3f kbps=%.1f"
                  % (got, dt, kbps(got, dt)))

    def _source(self, conn):
        want = self.nbytes
        t0 = time.monotonic()
        sent = 0
        block = bytes(range(256)) * 256          # 64 KiB, deterministic
        conn.settimeout(self.idle)
        while sent < want:
            n = min(len(block), want - sent)
            try:
                conn.sendall(block[:n])
            except OSError:
                break
            sent += n
        dt = time.monotonic() - t0
        self._log("RUN mode=source bytes=%d seconds=%.3f kbps=%.1f"
                  % (sent, dt, kbps(sent, dt)))

    def _http(self, conn, first):
        req = first
        conn.settimeout(self.idle)
        while b"\r\n\r\n" not in req and b"\n\n" not in req and len(req) < 8192:
            try:
                chunk = conn.recv(4096)
            except (socket.timeout, OSError):
                break
            if not chunk:
                break
            req += chunk
        want = self.nbytes
        line = req.split(b"\n", 1)[0]
        if b"bytes=" in line:
            try:
                want = int(line.split(b"bytes=", 1)[1].split(b"&")[0].split()[0])
            except (ValueError, IndexError):
                pass
        body = (bytes(range(256)) * ((want // 256) + 1))[:want]
        hdr = (b"HTTP/1.0 200 OK\r\n"
               b"Content-Type: application/octet-stream\r\n"
               b"Content-Length: " + str(want).encode() + b"\r\n"
               b"Connection: close\r\n\r\n")
        t0 = time.monotonic()
        sent = 0
        try:
            conn.sendall(hdr)
            conn.sendall(body)
            sent = want
        except OSError:
            pass
        dt = time.monotonic() - t0
        self._log("RUN mode=http bytes=%d seconds=%.3f kbps=%.1f"
                  % (sent, dt, kbps(sent, dt)))

    def run(self, once=False):
        self.bind()
        try:
            while not self.stop.is_set():
                try:
                    conn, _ = self.sock.accept()
                except OSError:
                    break
                if once:
                    self.serve_once(conn)
                    break
                t = threading.Thread(target=self.serve_once, args=(conn,))
                t.daemon = True
                t.start()
                self.threads.append(t)
        finally:
            if once:
                self.close()

    def close(self):
        self.stop.set()
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass


def parse_transcript(lines):
    """Fold cogsbench KEY=VALUE output into a stable sorted summary.

    cogsbench prints several KEY=VALUE pairs on one line, so every
    whitespace-separated token is examined.
    """
    keys = {}
    for line in lines:
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        for token in line.split():
            if "=" not in token:
                continue
            key, _, val = token.partition("=")
            keys[key] = val
    out = []
    for key in sorted(keys):
        out.append("%s=%s" % (key, keys[key]))
    out.append("PARSED_KEYS=%d" % len(keys))
    return out


def main(argv=None):
    ap = argparse.ArgumentParser(description="A2CoGS throughput host peer")
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--bytes", type=int, default=DEFAULT_BYTES)
    ap.add_argument("--idle", type=float, default=0.5,
                    help="seconds to wait for a connection's first bytes")
    ap.add_argument("--log", default=None)
    ap.add_argument("--once", action="store_true",
                    help="serve one connection and exit (test mode)")
    ap.add_argument("--parse", action="store_true",
                    help="parse a cogsbench transcript instead of serving")
    args = ap.parse_args(argv)

    if args.parse:
        src = open(args.log) if args.log else sys.stdin
        for line in parse_transcript(src):
            print(line)
        return 0

    peer = Peer(args.bind, args.port, args.bytes, args.idle, args.log)
    try:
        peer.run(once=args.once)
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
