#!/usr/bin/env python3
"""Host-side loopback fixtures for scripts/test-playground-mame.sh (A2-679).

Zero external Internet: every server binds 127.0.0.1 and answers exactly the
bytes the maux clients expect through the a2netgw / a2slipd peer.

  * HTTP      a known text page (httpget / the gateway's own HTTP client)
  * Gopher    an RFC 1436 menu (gopher -1)
  * Ollama    POST /api/generate -> {"response":"hello from 2026"} (ask)
  * RFC-868   4 big-endian bytes, seconds since 1900 (timesync)
  * X11       a >=4 KiB setup reply with resource_id_base 0x00400000 that
              records CreateWindow/MapWindow/CreateGC/ImageText8 and answers
              with an Expose (xhello / xsysmon)

Usage:
  playground_mame_fixtures.py --dir DIR [--xdisp N]

It writes DIR/ports.json ({"http":...,"gopher":...,"ollama":...,"time":...,
"x11":...,"xdisp":...}), DIR/x11.json (the recorded requests, rewritten on
every change) and DIR/fixtures.log, then serves until SIGTERM.
"""
import argparse
import http.server
import json
import os
import socket
import struct
import sys
import threading
import time

LOG_LOCK = threading.Lock()
LOG_PATH = None
X11_PATH = None
X11_STATE = {"create_window": [], "map_window": [], "create_gc": [],
             "image_text8": 0, "expose_sent": 0, "bad_ids": 0, "errors": 0,
             "bad_length": 0, "connections": 0}
X11_LOCK = threading.Lock()


def log(msg):
    with LOG_LOCK:
        with open(LOG_PATH, "a") as f:
            f.write("%.3f %s\n" % (time.time(), msg))
            f.flush()


def dump_x11():
    with X11_LOCK:
        tmp = X11_PATH + ".tmp"
        with open(tmp, "w") as f:
            json.dump(X11_STATE, f, sort_keys=True)
        os.replace(tmp, X11_PATH)


# ---------------------------------------------------------------- HTTP
HTTP_BODY = b"PLAYGROUND-HTTP-OK {\"page\":\"playground\",\"ok\":true}\n"


class HTTPHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def log_message(self, *a):
        pass

    def do_GET(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Content-Length", str(len(HTTP_BODY)))
        self.end_headers()
        self.wfile.write(HTTP_BODY)
        log("http GET %s -> 200 (%d B)" % (self.path, len(HTTP_BODY)))


# ---------------------------------------------------------------- raw servers
def raw_server(bind_port, handler, name):
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", bind_port))
    s.listen(8)
    port = s.getsockname()[1]
    log("%s listening 127.0.0.1:%d" % (name, port))

    def loop():
        while True:
            try:
                c, _ = s.accept()
            except OSError:
                return
            threading.Thread(target=handler, args=(c,), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()
    return port


def read_until(c, marker, limit=65536):
    data = b""
    while marker not in data and len(data) < limit:
        b = c.recv(4096)
        if not b:
            break
        data += b
    return data


def gopher_handler(c):
    try:
        data = read_until(c, b"\r\n")
        log("gopher request %r" % data[:80])
        menu = (b"iPlayground Gopher\tfake\t(NULL)\t0\r\n"
                b"0Playground menu\t/\t127.0.0.1\t%d\r\n"
                b"1Files\t/files\t127.0.0.1\t%d\r\n"
                b".\r\n")
        c.sendall(menu % (c.getsockname()[1], c.getsockname()[1]))
    finally:
        c.close()


OLLAMA_BODY = b'{"model":"llama3.2","response":"hello from 2026","done":true}'


def ollama_handler(c):
    try:
        data = read_until(c, b"\r\n\r\n")
        log("ollama request %r" % data[:120])
        head = (b"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
                b"Content-Length: %d\r\n\r\n" % len(OLLAMA_BODY))
        c.sendall(head + OLLAMA_BODY)
    finally:
        c.close()


def time_handler(c):
    try:
        secs1900 = int(time.time()) + 2208988800
        c.sendall(struct.pack(">I", secs1900 & 0xFFFFFFFF))
        log("rfc868 -> %d" % (secs1900 & 0xFFFFFFFF))
    finally:
        c.close()


# ---------------------------------------------------------------- X11
def x11_reply():
    rep = bytearray(4096)
    off = 8
    rep[0] = 1
    rep[2] = 11
    struct.pack_into("<I", rep, off, 11); off += 4
    struct.pack_into("<I", rep, off, 0x00400000); off += 4   # id_base
    struct.pack_into("<I", rep, off, 0x003FFFFF); off += 4   # id_mask
    off += 4                                                 # motion
    off += 2                                                 # vendor len
    struct.pack_into("<H", rep, off, 65535); off += 2
    rep[off] = 1; off += 1                                   # screens
    rep[off] = 1; off += 1                                   # formats
    rep[off] = 0; off += 1
    rep[off] = 0; off += 1
    rep[off] = 32; off += 1
    rep[off] = 32; off += 1
    rep[off] = 8; off += 1
    rep[off] = 255; off += 1
    off += 4                                                 # pad
    rep[off] = 24; off += 1
    rep[off] = 32; off += 1
    rep[off] = 32; off += 1
    off += 5                                                 # pad
    struct.pack_into("<I", rep, off, 0x123); off += 4        # root
    off += 4                                                 # colormap
    struct.pack_into("<I", rep, off, 0xFFFFFF); off += 4
    off += 4                                                 # black
    off += 4                                                 # input masks
    struct.pack_into("<H", rep, off, 1024); off += 2
    struct.pack_into("<H", rep, off, 768); off += 2
    struct.pack_into("<H", rep, off, 300); off += 2
    struct.pack_into("<H", rep, off, 225); off += 2
    struct.pack_into("<H", rep, off, 1); off += 2
    struct.pack_into("<H", rep, off, 1); off += 2
    off += 4                                                 # viewport
    rep[off] = 0; off += 1
    rep[off] = 0; off += 1
    rep[off] = 24; off += 1
    rep[off] = 0; off += 1
    struct.pack_into("<H", rep, 6, (len(rep) - 8) // 4)      # additional length
    return bytes(rep)


def read_full(c, n):
    b = b""
    while len(b) < n:
        r = c.recv(n - len(b))
        if not r:
            return b
        b += r
    return b


def x11_handler(c):
    with X11_LOCK:
        X11_STATE["connections"] += 1
    dump_x11()
    try:
        setup = read_full(c, 12)
        if len(setup) != 12 or setup[0] != 0x6C:
            log("x11 bad setup request %r" % setup)
            return
        c.sendall(x11_reply())
        log("x11 setup reply 4096 B (id_base 0x00400000)")
        while True:
            hdr = read_full(c, 4)
            if len(hdr) != 4:
                break
            op = hdr[0]
            length = struct.unpack_from("<H", hdr, 2)[0] * 4
            body = read_full(c, length - 4)
            if len(body) != length - 4:
                break
            req = hdr + body
            if op == 1:                       # CreateWindow
                wid = struct.unpack_from("<I", req, 4)[0]
                # A2-680: a real X server derives the request size from the
                # value mask and rejects a mismatch with BadLength (code 16,
                # major opcode 1). The old builder sent 9 words for a zero
                # mask (the header counted twice), which real Xwayland
                # rejected live.
                vm = struct.unpack_from("<I", req, 28)[0] if len(req) >= 32 else 0
                want = 8 + bin(vm).count("1")
                if length // 4 != want:
                    with X11_LOCK:
                        X11_STATE["bad_length"] += 1
                        X11_STATE["errors"] += 1
                    dump_x11()
                    log("x11 CreateWindow BADLENGTH words=%d want=%d valuemask=0x%08x"
                        % (length // 4, want, vm))
                    err = bytearray(32)
                    err[0] = 0                 # an X11 error packet
                    err[1] = 16                # BadLength
                    err[10] = 1                # major opcode: CreateWindow
                    c.sendall(bytes(err))
                    continue
                with X11_LOCK:
                    X11_STATE["create_window"].append(wid)
                    if wid < 0x00400000:
                        X11_STATE["bad_ids"] += 1
                dump_x11()
                log("x11 CreateWindow wid=0x%08x words=%d" % (wid, length // 4))
                # answer with an Expose so the client redraws
                ev = bytearray(32)
                ev[0] = 12                    # Expose
                struct.pack_into("<I", ev, 4, wid)
                struct.pack_into("<H", ev, 12, 320)
                struct.pack_into("<H", ev, 14, 120)
                c.sendall(bytes(ev))
                with X11_LOCK:
                    X11_STATE["expose_sent"] += 1
                dump_x11()
            elif op == 8:                     # MapWindow
                wid = struct.unpack_from("<I", req, 4)[0]
                with X11_LOCK:
                    X11_STATE["map_window"].append(wid)
                    if wid < 0x00400000:
                        X11_STATE["bad_ids"] += 1
                dump_x11()
                log("x11 MapWindow wid=0x%08x" % wid)
            elif op == 55:                    # CreateGC
                gc = struct.unpack_from("<I", req, 4)[0]
                with X11_LOCK:
                    X11_STATE["create_gc"].append(gc)
                    if gc < 0x00400000:
                        X11_STATE["bad_ids"] += 1
                dump_x11()
                log("x11 CreateGC gc=0x%08x" % gc)
            elif op == 76:                    # ImageText8
                n = req[1]
                s = req[16:16 + n]
                with X11_LOCK:
                    X11_STATE["image_text8"] += 1
                dump_x11()
                log("x11 ImageText8 %r" % s)
            # every other request (ClearArea/PolyLine/PolyRectangle) is accepted
    except OSError as e:
        log("x11 connection error: %s" % e)
    finally:
        c.close()


# ---------------------------------------------------------------- main
def main():
    global LOG_PATH, X11_PATH
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", required=True)
    ap.add_argument("--xdisp", type=int, default=60)
    args = ap.parse_args()
    os.makedirs(args.dir, exist_ok=True)
    LOG_PATH = os.path.join(args.dir, "fixtures.log")
    X11_PATH = os.path.join(args.dir, "x11.json")
    open(LOG_PATH, "w").close()
    dump_x11()

    http_srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HTTPHandler)
    http_port = http_srv.server_address[1]
    threading.Thread(target=http_srv.serve_forever, daemon=True).start()
    log("http listening 127.0.0.1:%d" % http_port)

    gopher_port = raw_server(0, gopher_handler, "gopher")
    ollama_port = raw_server(0, ollama_handler, "ollama")
    time_port = raw_server(0, time_handler, "rfc868")

    x11_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    x11_sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    x11_sock.bind(("127.0.0.1", 6000 + args.xdisp))
    x11_sock.listen(4)
    log("x11 listening 127.0.0.1:%d" % (6000 + args.xdisp))

    def x11_loop():
        while True:
            try:
                c, _ = x11_sock.accept()
            except OSError:
                return
            threading.Thread(target=x11_handler, args=(c,), daemon=True).start()

    threading.Thread(target=x11_loop, daemon=True).start()

    ports = {"http": http_port, "gopher": gopher_port, "ollama": ollama_port,
             "time": time_port, "x11": 6000 + args.xdisp, "xdisp": args.xdisp}
    tmp = os.path.join(args.dir, "ports.json") + ".tmp"
    with open(tmp, "w") as f:
        json.dump(ports, f, sort_keys=True)
    os.replace(tmp, os.path.join(args.dir, "ports.json"))
    log("ports.json written: %s" % json.dumps(ports, sort_keys=True))

    while True:
        time.sleep(1)


if __name__ == "__main__":
    sys.exit(main())
