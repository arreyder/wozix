#!/usr/bin/env python3
"""HOST self-test for the A2CoGS throughput benchmark (A2-1362).

  1. builds and runs the cogsbench core host unit test
     (apps/maux/cogsbench_host_test.c) -- CLI, framing, math, formatting;
  2. starts scripts/bench-cogs-throughput.py on an ephemeral 127.0.0.1 port
     and drives its three loopback paths:
        sink   -- the guest's `stream` transmit path,
        source -- the guest's `stream -r` receive path,
        http   -- the guest's HTTP streaming path;
  3. drives the --parse transcript helper.

No CoGS hardware and no guest are involved: the guest core is covered by the
C unit test and the peer by the loopback.  Run from the repo root:

    python3 scripts/test-cogsbench.py

Exit 0 iff every case passes.
"""
import importlib.util
import os
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CHECKS = 0
FAILS = 0


def check(cond, what):
    global CHECKS, FAILS
    CHECKS += 1
    if cond:
        print("ok: %s" % what)
    else:
        FAILS += 1
        print("FAIL: %s" % what)


def build_and_run_core_test(tmp):
    exe = os.path.join(tmp, "cogsbench_host_test")
    subprocess.run(["gcc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                    "-I", os.path.join(ROOT, "apps", "maux"),
                    os.path.join(ROOT, "apps", "maux", "cogsbench_host_test.c"),
                    "-o", exe], check=True)
    out = subprocess.run([exe], capture_output=True, text=True, check=True).stdout
    last = out.strip().splitlines()[-1] if out.strip() else ""
    check("0 failures" in last, "core host unit test passes (%s)" % last)


class Peer:
    def __init__(self, tmp, nbytes):
        self.log = os.path.join(tmp, "peer.log")
        self.proc = subprocess.Popen(
            [sys.executable, "-u",
             os.path.join(ROOT, "scripts", "bench-cogs-throughput.py"),
             "--bind", "127.0.0.1", "--port", "0",
             "--bytes", str(nbytes), "--idle", "0.6", "--log", self.log],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.host = self.port = None
        deadline = time.time() + 10
        while time.time() < deadline:
            line = self.proc.stdout.readline()
            if not line:
                break
            if line.startswith("LISTEN"):
                _, host, port = line.split()
                self.host, self.port = host, int(port)
                break
        check(self.host is not None, "peer bound a 127.0.0.1 port")

    def wait_run(self, mode, timeout=10):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if os.path.exists(self.log):
                with open(self.log) as f:
                    for line in f:
                        if line.startswith("RUN mode=" + mode):
                            return dict(
                                kv.split("=") for kv in line.strip().split()[1:])
            time.sleep(0.05)
        return None

    def connect(self):
        s = socket.create_connection((self.host, self.port), timeout=5)
        s.settimeout(10)
        return s

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)


def case_sink(peer):
    payload = bytes((i * 7) & 0xFF for i in range(100000))
    s = peer.connect()
    s.sendall(payload)
    s.shutdown(socket.SHUT_WR)
    try:
        s.recv(1)                # drain until the peer closes
    except OSError:
        pass
    s.close()
    run = peer.wait_run("sink")
    check(run is not None and int(run["bytes"]) == len(payload),
          "sink receives all %d bytes (%s)" % (len(payload), run))


def case_source(peer, nbytes):
    s = peer.connect()
    got = 0
    while True:
        try:
            chunk = s.recv(65536)
        except socket.timeout:
            break
        if not chunk:
            break
        got += len(chunk)
    s.close()
    run = peer.wait_run("source")
    check(got == nbytes, "source delivers %d bytes (got %d)" % (nbytes, got))
    check(run is not None and int(run["bytes"]) == nbytes,
          "source logs its run (%s)" % run)


def case_http(peer, nbytes):
    s = peer.connect()
    s.sendall(b"GET /bench?bytes=%d HTTP/1.0\r\nHost: x\r\n\r\n" % nbytes)
    data = b""
    while True:
        try:
            chunk = s.recv(65536)
        except socket.timeout:
            break
        if not chunk:
            break
        data += chunk
    s.close()
    head, _, body = data.partition(b"\r\n\r\n")
    check(head.startswith(b"HTTP/1.0 200 OK"), "HTTP status line")
    check(b"Content-Length: %d" % nbytes in head, "HTTP Content-Length")
    check(len(body) == nbytes, "HTTP body is %d bytes (got %d)" % (nbytes, len(body)))
    run = peer.wait_run("http")
    check(run is not None and int(run["bytes"]) == nbytes, "HTTP logs its run (%s)" % run)


def case_parse(tmp):
    transcript = "\n".join([
        "COGSBENCH_BEGIN",
        "PING_OK=4 PING_FAIL=0",
        "PING_MIN_MS=0",
        "FIFO_RANDOM_BYTES=1028",
        "FIFO_HASH_KBPS=12",
        "STREAM_TX_BYTES=65536",
        "HTTP_STATUS=200",
        "COGSBENCH_END",
    ]) + "\n"
    path = os.path.join(tmp, "transcript.txt")
    with open(path, "w") as f:
        f.write(transcript)
    out = subprocess.run(
        [sys.executable, os.path.join(ROOT, "scripts", "bench-cogs-throughput.py"),
         "--parse", "--log", path],
        capture_output=True, text=True, check=True).stdout
    check("FIFO_HASH_KBPS=12" in out, "parse keeps a KEY=VALUE line")
    check("HTTP_STATUS=200" in out, "parse keeps HTTP status")
    check("PING_OK=4" in out and "PING_FAIL=0" in out,
          "parse splits several pairs on one line")
    check("PARSED_KEYS=7" in out, "parse counts the keyed pairs (%s)" %
          out.strip().splitlines()[-1])


def main():
    tmp = tempfile.mkdtemp(prefix="cogsbench-")
    nbytes = 65536
    build_and_run_core_test(tmp)
    peer = Peer(tmp, nbytes)
    try:
        case_sink(peer)
        case_source(peer, nbytes)
        case_http(peer, nbytes)
    finally:
        peer.stop()
    case_parse(tmp)
    print("%d checks, %d failures" % (CHECKS, FAILS))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
