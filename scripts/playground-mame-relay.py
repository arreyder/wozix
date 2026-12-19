#!/usr/bin/env python3
"""Transparent serial relay for the A2-679 combined single-boot run.

MAME's SSC socket bit-banger connects to one TCP listener for the whole boot.
This relay accepts that one connection and forwards bytes to a backend peer,
and can swap the backend once (on a switch-file) so a single MAME boot can
exercise both the a2netgw gateway tools and the a2slipd SLIP/netd path while
staying inside the owner's MAME-run budget.

  playground-mame-relay.py --listen PORT --a host:portA --b host:portB \
                           --switch-file FILE
"""
import argparse
import os
import select
import socket
import threading
import time

stop = False


def parse_hostport(s):
    h, p = s.rsplit(":", 1)
    return (h, int(p))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", type=int, required=True)
    ap.add_argument("--a", required=True)
    ap.add_argument("--b", required=True)
    ap.add_argument("--switch-file", required=True)
    args = ap.parse_args()

    ls = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", args.listen))
    ls.listen(1)
    print("relay listening 127.0.0.1:%d -> %s (switch to %s on %s)"
          % (args.listen, args.a, args.b, args.switch_file), flush=True)

    conn, _ = ls.accept()
    conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    backend = socket.create_connection(parse_hostport(args.a))
    backend.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    state = {"backend": backend, "switched": False}
    lock = threading.Lock()

    def mame_to_backend():
        while not stop:
            try:
                r, _, _ = select.select([conn], [], [], 0.2)
            except OSError:
                break
            if not r:
                continue
            try:
                data = conn.recv(8192)
            except OSError:
                break
            if not data:
                break
            with lock:
                b = state["backend"]
            if b is not None:
                try:
                    b.sendall(data)
                except OSError:
                    pass

    def backend_to_mame():
        while not stop:
            with lock:
                b = state["backend"]
            if b is None:
                time.sleep(0.05)
                continue
            try:
                r, _, _ = select.select([b], [], [], 0.2)
            except OSError:
                time.sleep(0.05)
                continue
            if not r:
                continue
            try:
                data = b.recv(8192)
            except OSError:
                time.sleep(0.05)
                continue
            if not data:
                continue
            try:
                conn.sendall(data)
            except OSError:
                break

    def watch():
        while not stop:
            if os.path.exists(args.switch_file):
                with lock:
                    if not state["switched"]:
                        try:
                            state["backend"].close()
                        except OSError:
                            pass
                        state["backend"] = socket.create_connection(parse_hostport(args.b))
                        state["backend"].setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                        state["switched"] = True
                        print("relay switched to %s" % args.b, flush=True)
                try:
                    os.remove(args.switch_file)
                except OSError:
                    pass
            time.sleep(0.1)

    threading.Thread(target=mame_to_backend, daemon=True).start()
    threading.Thread(target=backend_to_mame, daemon=True).start()
    threading.Thread(target=watch, daemon=True).start()
    while True:
        time.sleep(1)


if __name__ == "__main__":
    main()
