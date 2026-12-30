#!/usr/bin/env python3
"""Linux workload driver for the isolated NMOS TCP stream monitor."""

import concurrent.futures
import hashlib
import json
import math
from pathlib import Path
import socket
import subprocess
import sys
import threading
import time


ADDRESS = "10.77.0.2"
PAYLOAD = bytes(range(256)) * 32
SINK, SOURCE, ECHO = 8000, 8001, 8002


def connect(port):
    peer = socket.create_connection((ADDRESS, port), timeout=20)
    peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    return peer


def receive(peer, size):
    # Keep the Linux delayed-ACK timer out of the stop-and-wait comparison.
    peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_QUICKACK, 1)
    return peer.recv(size)


def read_all(peer):
    result = bytearray()
    while chunk := receive(peer, 2048):
        result.extend(chunk)
        if len(result) > len(PAYLOAD):
            raise RuntimeError("peer emitted beyond the fixture's bounded stream")
    return bytes(result)


def write_and_finish(peer, data):
    peer.sendall(data)
    peer.shutdown(socket.SHUT_WR)


def elapsed(start, tx, rx):
    duration = time.monotonic() - start
    return {"seconds": duration, "host_tx_bytes": tx, "host_rx_bytes": rx,
            "host_tx_Bps": tx / duration, "host_rx_Bps": rx / duration}


def upload():
    with connect(SINK) as peer:
        start = time.monotonic()
        write_and_finish(peer, PAYLOAD)
        assert read_all(peer) == b"", "sink returned unexpected application data"
        return elapsed(start, len(PAYLOAD), 0)


def download(ready=None, start_together=None):
    with connect(SOURCE) as peer:
        if ready is not None:
            ready.set()
        if start_together is not None:
            start_together.wait(timeout=15)
        start = time.monotonic()
        data = read_all(peer)
        assert data == PAYLOAD, f"source mismatch at {len(data)} bytes"
        return elapsed(start, 0, len(data))


def duplex():
    with connect(ECHO) as peer, concurrent.futures.ThreadPoolExecutor(1) as pool:
        start = time.monotonic()
        writer = pool.submit(write_and_finish, peer, PAYLOAD)
        data = read_all(peer)
        writer.result()
        assert data == PAYLOAD, f"duplex mismatch at {len(data)} bytes"
        return elapsed(start, len(PAYLOAD), len(data))


def percentiles(samples):
    ordered = sorted(samples)
    return {name: ordered[math.ceil(fraction * len(ordered)) - 1]
            for name, fraction in (("p50_ms", .50), ("p95_ms", .95), ("p99_ms", .99), ("max_ms", 1))}


def interactive(ready=None, bulk_done=None):
    if ready is not None and not ready.wait(timeout=15):
        raise RuntimeError("bulk connection failed to start")
    samples = []
    during_bulk = []
    with connect(ECHO) as peer:
        start = time.monotonic()
        for sequence in range(16):
            sent = bytes((sequence, 0, 0x7D, 0x7E))
            sent_at = time.monotonic()
            peer.sendall(sent)
            echoed = bytearray()
            while len(echoed) < len(sent):
                part = receive(peer, len(sent) - len(echoed))
                if not part:
                    raise EOFError("echo closed before returning an interactive request")
                echoed.extend(part)
            assert echoed == sent
            rtt = (time.monotonic() - sent_at) * 1000
            samples.append(rtt)
            if bulk_done is not None and not bulk_done.is_set():
                during_bulk.append(rtt)
            time.sleep(.035)
        peer.shutdown(socket.SHUT_WR)
        assert read_all(peer) == b""
    result = {"samples_ms": samples, **percentiles(samples), **elapsed(start, 64, 64)}
    if during_bulk:
        result["confirmed_during_bulk"] = {"count": len(during_bulk), **percentiles(during_bulk)}
    return result


def parallel():
    together = threading.Barrier(2)
    start = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        first = pool.submit(download, None, together)
        second = pool.submit(download, None, together)
        peers = [first.result(), second.result()]
    return {"peers": peers, **elapsed(start, 0, len(PAYLOAD) * 2)}


def mixed():
    ready, done = threading.Event(), threading.Event()

    def bulk():
        try:
            return download(ready)
        finally:
            done.set()

    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        background = pool.submit(bulk)
        foreground = pool.submit(interactive, ready, done)
        return {"bulk": background.result(), "interactive": foreground.result()}


def main(directory, mtu):
    results = {"stream_sha256": hashlib.sha256(PAYLOAD).hexdigest(), "workloads": {}}
    output = directory / "streams.json"

    def record(name, operation):
        print(f"Running {name}", flush=True)
        start = time.time()
        result = operation()
        results["workloads"][name] = {"start_unix": start, "end_unix": time.time(), **result}
        output.write_text(json.dumps(results, indent=2) + "\n")
        print(f"PASS {name}", flush=True)
        # Let the two fixed records leave TIME-WAIT before opening fresh peers.
        time.sleep(2.4)

    for name, workload in (("upload", upload), ("download", download), ("duplex", duplex),
                           ("interactive", interactive), ("parallel", parallel), ("mixed", mixed)):
        record(name, workload)
    for size in (84, mtu):
        def ping():
            run = subprocess.run(["ping", "-4", "-n", "-q", "-c", "4", "-i", ".9", "-W", "3",
                                  "-M", "do", "-s", str(size - 28), ADDRESS],
                                 capture_output=True, text=True, check=True)
            (directory / f"ping-{size}.txt").write_text(run.stdout)
            return {"packets": 4, "datagram_bytes": size}
        record(f"ping_{size}", ping)


if __name__ == "__main__":
    main(Path(sys.argv[1]), int(sys.argv[2]))
