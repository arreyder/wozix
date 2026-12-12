#!/usr/bin/env python3
"""a2xterm-serial-tee.py -- a transparent byte relay with a hex log.

MAME's SSC bitbanger connects to --listen; the relay dials --to (a2netgw) and
forwards both directions, one log line per read:

    > 0000  31 01 01 00 4f 00 ...  1.........O.     MAME -> a2netgw
    < 0000  31 01 01 00 4f 00 ...  1.........O.     a2netgw -> MAME

This is the A2-921 wire witness: it shows whether the guest put a frame on
the line at all, and what the gateway answered, without changing the
protocol (a2netgw still sees a plain stream, and MAME still sees one).

usage: a2xterm-serial-tee.py --listen PORT --to HOST:PORT --log FILE
"""
import argparse
import select
import socket
import sys
import time


def hexline(prefix, off, data):
    h = " ".join("%02x" % b for b in data)
    a = "".join(chr(b) if 32 <= b < 127 else "." for b in data)
    return "%s %04x  %-47s  %s" % (prefix, off, h, a)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", type=int, required=True)
    ap.add_argument("--to", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--timeout", type=float, default=1800.0)
    a = ap.parse_args()
    to_host, to_port = a.to.rsplit(":", 1)
    log = open(a.log, "w")

    def say(s):
        log.write(s + "\n")
        log.flush()

    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind(("127.0.0.1", a.listen))
    ls.listen(1)
    ls.settimeout(a.timeout)
    say("tee listening on 127.0.0.1:%d -> %s" % (a.listen, a.to))
    print("a2xterm-serial-tee: listening on 127.0.0.1:%d -> %s" % (a.listen, a.to),
          flush=True)
    mame = None
    peer = None
    off = {">": 0, "<": 0}
    n = {">": 0, "<": 0}
    try:
        mame, addr = ls.accept()
        say("MAME connected from %s:%d" % addr)
        peer = socket.create_connection((to_host, int(to_port)))
        mame.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        peer.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        print("a2xterm-serial-tee: connected to %s" % a.to, flush=True)
        while True:
            r, _, _ = select.select([mame, peer], [], [], 1.0)
            if not r:
                continue
            for s, direction, other in ((mame, ">", peer), (peer, "<", mame)):
                if s not in r:
                    continue
                try:
                    data = s.recv(4096)
                except OSError:
                    data = b""
                if not data:
                    say("EOF on %s after %d bytes both ways" % (direction, n[">"] + n["<"]))
                    return 0
                n[direction] += len(data)
                for i in range(0, len(data), 16):
                    say(hexline(direction, off[direction] + i, data[i:i + 16]))
                off[direction] += len(data)
                other.sendall(data)
    except socket.timeout:
        say("timeout (mame bytes %d, netgw bytes %d)" % (n[">"], n["<"]))
        return 1
    except Exception as e:  # noqa: BLE001
        say("error: %s: %s" % (type(e).__name__, e))
        return 1
    finally:
        for s in (mame, peer, ls):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        time.sleep(0.05)
        log.close()


if __name__ == "__main__":
    sys.exit(main())
