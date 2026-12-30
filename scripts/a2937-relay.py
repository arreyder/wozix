#!/usr/bin/env python3
"""A2-937: passive logging serial relay (listener -> a2netgw).

MAME's SSC socket bit-banger connects to one TCP listener for the whole boot.
This relay accepts that connection, forwards every byte to the a2netgw peer,
and writes one line per recv() event to its log:

    <epoch_ns> <c2b|b2c> <bytes>

`c2b` is guest -> gateway (request frames and $16 reply credits), `b2c` is
gateway -> guest (reply bytes).  At the pinned one-byte window a2netgw
releases one reply byte per credit, so a b2c event is one byte and the count
of b2c events is the number of reply bytes that crossed the wire -- an
independent witness for the download and for the sscstat deltas.

The relay never parses or alters bytes; TCP_NODELAY on both sockets keeps the
gateway's write boundaries visible to the logger.

usage: a2937-relay.py --listen PORT --peer HOST:PORT --log FILE
"""
import argparse
import select
import socket
import sys
import threading
import time

stop = False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", type=int, required=True)
    ap.add_argument("--peer", required=True)
    ap.add_argument("--log", required=True)
    a = ap.parse_args()
    host, port = a.peer.rsplit(":", 1)
    port = int(port)

    logf = open(a.log, "w")
    lock = threading.Lock()

    def log(direction, n):
        with lock:
            logf.write("%d %s %d\n" % (time.time_ns(), direction, n))
            logf.flush()

    ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", a.listen))
    ls.listen(1)
    print("a2937-relay listening 127.0.0.1:%d -> %s" % (a.listen, a.peer), flush=True)

    conn, _ = ls.accept()
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    backend = socket.create_connection((host, port))
    backend.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    log("up", 0)

    def pump(src, dst, direction):
        while not stop:
            try:
                r, _, _ = select.select([src], [], [], 0.2)
            except OSError:
                break
            if not r:
                continue
            try:
                data = src.recv(8192)
            except OSError:
                break
            if not data:
                break
            log(direction, len(data))
            try:
                dst.sendall(data)
            except OSError:
                break

    t1 = threading.Thread(target=pump, args=(conn, backend, "c2b"), daemon=True)
    t2 = threading.Thread(target=pump, args=(backend, conn, "b2c"), daemon=True)
    t1.start()
    t2.start()
    while t1.is_alive() or t2.is_alive():
        time.sleep(0.2)
    try:
        logf.close()
    except OSError:
        pass


if __name__ == "__main__":
    sys.exit(main())
