#!/usr/bin/env python3
"""a2xterm-mock-x11.py -- the X11 server the A2-921 guest's a2xterm talks to.

The guest reaches this server through a2netgw (slot-2 SSC, protocol v3), so
this process is the host-visible half of the A2-921 evidence.  The protocol
is the one scripts/a2xterm-host/test.py drives the *host* build with -- the
same os/maux/x11/x11_client.c -- kept compact because this branch's
sdk/maux/common/net.c runs reply_window = 1 (one reply byte in flight):

  * the X11 setup reply is 96 bytes (40 header + 1 format + screen 0) and
    declares min_keycode 8 / max_keycode 25, so x11_keyboard_map() asks for
    exactly the two chunks it needs and no more;
  * it answers OpenFont, QueryFont, GetKeyboardMapping, CreateWindow,
    CreateGC, ChangeGC, MapWindow, PolyFillRectangle and ImageText8, and it
    injects the typing as X11 KeyPress packets.

Typing: a2xterm draws its first full frame (24 rows + the cursor) before it
reads events, so the mock waits for that frame, types STR0 one KeyPress per
character (each character's keycode is the one *this* server mapped in its
GetKeyboardMapping reply, so the client sees exactly that keysym), waits for
STR0's own output to appear as a row, then types STR1.

usage: a2xterm-mock-x11.py --listen 127.0.0.1:PORT --log FILE \
         [--type0 S] [--type1 S] [--expect S] [--timeout SECS]
exit:  0 = every check passed, 1 = a check failed or the peer misbehaved.
"""
import argparse
import json
import os
import socket
import struct
import sys
import time


def setup_reply(min_keycode=8, max_keycode=25):
    """The reply x11_parse_setup() reads (os/maux/x11/x11_proto.c)."""
    rep = bytearray(96)
    rep[0] = 1                                    # success
    struct.pack_into("<H", rep, 2, 11)            # protocol major
    struct.pack_into("<H", rep, 6, 22)            # length in 4-byte units: 88
    struct.pack_into("<I", rep, 8, 11)            # release
    struct.pack_into("<I", rep, 12, 0x00400000)   # resource id base
    struct.pack_into("<I", rep, 16, 0x003FFFFF)   # resource id mask
    struct.pack_into("<H", rep, 26, 65535)        # maximum request length
    rep[28] = 1                                   # screens
    rep[29] = 1                                   # formats
    rep[32] = 32                                  # format: bits per pixel
    rep[33] = 32                                  # format: scanline pad
    rep[34] = min_keycode
    rep[35] = max_keycode
    rep[40] = 24                                  # screen: root depth
    rep[41] = 32                                  # screen: bits per pixel
    rep[42] = 32                                  # screen: scanline pad
    struct.pack_into("<I", rep, 48, 0x123)        # root window
    struct.pack_into("<I", rep, 52, 0x456)        # default colormap
    struct.pack_into("<I", rep, 56, 0xFFFFFF)     # white pixel
    struct.pack_into("<I", rep, 60, 0x000000)     # black pixel
    struct.pack_into("<H", rep, 68, 1024)         # width in pixels
    struct.pack_into("<H", rep, 70, 768)          # height in pixels
    struct.pack_into("<H", rep, 72, 300)          # width in mm
    struct.pack_into("<H", rep, 74, 225)          # height in mm
    rep[86] = 24                                  # root visual depth
    return bytes(rep)


def query_font_reply():
    """The 60 bytes x11_fixed_font() reads: words=7, min/max width 9,
    ascent 14, descent 3, so cell 9x17 and 80x24 cells fill 720x408."""
    r = bytearray(60)
    r[0] = 1
    struct.pack_into("<I", r, 4, 7)      # length in 4-byte units (28 bytes)
    struct.pack_into("<H", r, 12, 9)     # min_bounds width
    struct.pack_into("<H", r, 28, 9)     # max_bounds width
    struct.pack_into("<H", r, 52, 14)    # font ascent
    struct.pack_into("<H", r, 54, 3)     # font descent
    return bytes(r)


OP_NAMES = {1: "CreateWindow", 8: "MapWindow", 45: "OpenFont", 47: "QueryFont",
            55: "CreateGC", 56: "ChangeGC", 70: "PolyFillRectangle",
            76: "ImageText8", 101: "GetKeyboardMapping"}


def read_full(conn, n):
    b = b""
    while len(b) < n:
        c = conn.recv(n - len(b))
        if not c:
            return b if b else None
        b += c
    return b


class Mock:
    def __init__(self, args):
        self.args = args
        self.ops = {}
        self.rows = []            # [y, text] for every ImageText8
        self.key_events = []      # keycodes sent
        self.checks = {}
        self.texts = 0
        self.keyboard_requests = 0
        self.typed = []
        self.create_window = None
        self.map_window = None
        self.prev_y = None
        self.burst_rows = 0
        self.bursts = []
        self.first_frame_rows = 0
        self.row_texts = []
        self.max_later_burst = 0
        chars = []
        for s in (args.type0, args.type1):
            for ch in s:
                if ch not in chars:
                    chars.append(ch)
        self.char_codes = {}
        self.sym_for_code = {}
        code = 8
        for ch in chars:
            if code > args.max_keycode:
                raise SystemExit(
                    "a2xterm-mock-x11: %d distinct characters do not fit "
                    "keycodes 8..%d" % (len(chars), args.max_keycode))
            self.char_codes[ch] = code
            self.sym_for_code[code] = ord(ch)
            code += 1
        self.char_codes["\r"] = code
        self.sym_for_code[code] = 0xFF0D     # XK_Return
        self.return_code = code

    # ---------------------------------------------------------------- wire
    def keyboard_reply(self, first, count, per=2):
        r = bytearray(32)
        r[0] = 1
        r[1] = per
        struct.pack_into("<I", r, 4, count * per)
        for i in range(count):
            sym = self.sym_for_code.get(first + i, 0)
            r += struct.pack("<II", sym, 0)
        return bytes(r)

    def send_events(self, conn, s):
        # a human types the line and presses Return; the trailing CR arrives
        # as XK_Return, which xt_key() turns into the child's newline
        s = s + "\r"
        for ch in s:
            ev = bytearray(32)
            ev[0] = 2                        # KeyPress
            ev[1] = self.char_codes[ch]      # detail = keycode
            conn.sendall(ev)
            self.key_events.append(ev[1])
            time.sleep(self.args.key_gap)
        self.typed.append(s)

    def row(self, y, text):
        if self.prev_y is not None and y <= self.prev_y:
            self.bursts.append(self.burst_rows)
            self.burst_rows = 0
        self.prev_y = y
        self.burst_rows += 1
        self.rows.append([y, text])
        if len(self.rows) > 400:
            del self.rows[0]
        if text.strip() and len(self.row_texts) < 60:
            self.row_texts.append(text.rstrip())

    # --------------------------------------------------------------- serve
    def serve(self, conn):
        a = self.args
        setup = read_full(conn, 12)
        self.checks["setup_request"] = bool(
            setup) and len(setup) == 12 and setup[0] == 0x6C
        if not self.checks["setup_request"]:
            self.checks["setup_seen"] = setup[:8].hex() if setup else "(eof)"
            return
        conn.sendall(setup_reply(8, a.max_keycode))
        while True:
            hdr = read_full(conn, 4)
            if not hdr or len(hdr) < 4:
                break
            op = hdr[0]
            length = struct.unpack_from("<H", hdr, 2)[0] * 4
            if length < 4:
                break
            body = read_full(conn, length - 4)
            if body is None:
                break
            req = hdr + body
            self.ops[op] = self.ops.get(op, 0) + 1
            if op == 101:                                   # GetKeyboardMapping
                self.keyboard_requests += 1
                conn.sendall(self.keyboard_reply(req[4], req[5]))
            elif op == 47:                                  # QueryFont
                conn.sendall(query_font_reply())
            elif op == 1:                                   # CreateWindow
                self.create_window = struct.unpack_from("<HH", req, 16)
            elif op == 8:                                   # MapWindow
                self.map_window = struct.unpack_from("<I", req, 4)[0]
            elif op == 76:                                  # ImageText8
                text = bytes(req[16:16 + req[1]]).decode("latin-1")
                y = struct.unpack_from("<H", req, 14)[0]
                self.texts += 1
                self.row(y, text)
                if not self.typed and self.texts >= a.first_frame_rows:
                    self.first_frame_rows = a.first_frame_rows
                    self.send_events(conn, a.type0)
                elif len(self.typed) == 1 and a.expect in text and \
                        "marker_injected" not in self.checks:
                    self.checks["marker_injected"] = True
                    self.bursts.append(self.burst_rows)
                    self.burst_rows = 0
                    self.send_events(conn, a.type1)
        self.bursts.append(self.burst_rows)
        # 25 texts = the 24 rows of the first frame plus the cursor cell
        self.checks["first_frame_full"] = self.first_frame_rows >= \
            a.first_frame_rows
        later = self.bursts[1:]
        self.max_later_burst = max(later) if later else 0
        # A2-916 draws only changed rows: after the first frame no burst may
        # be a full frame again (24 rows), and at least one must exist.
        self.checks["later_bursts_small"] = bool(later) and \
            self.max_later_burst <= a.max_burst
        seen = set(self.ops)
        self.missing_ops = sorted(set(a.need_ops) - seen)
        self.checks["ops_seen"] = not self.missing_ops
        self.checks["keyboard_map"] = self.keyboard_requests >= 1
        self.checks["create_window_720x408"] = self.create_window == \
            (a.win_w, a.win_h)
        want = [a.type0 + "\r", a.type1 + "\r"]
        self.checks["typed_all"] = self.typed == want
        self.checks["marker_seen"] = any(a.expect in r[1] for r in self.rows)
        # The *output*, not the shell's echo of the typed command.  Two
        # shapes, because the two children differ: the host build runs a
        # shell that does not echo its input, so the first row carrying the
        # marker *is* the answer; the guest's msh echoes the line it read, so
        # the answer is the next change to that row (the row text changes
        # while the marker's tail stays on the glass).
        self.checks["marker_output_seen"] = self.output_seen()
        self.checks["ok"] = all(bool(v) for k, v in self.checks.items()
                                if k != "ok")

    def output_seen(self):
        a = self.args
        mark = [i for i, r in enumerate(self.rows) if a.expect in r[1]]
        if not mark:
            return False
        if "echo" not in self.rows[mark[0]][1].lower():
            return True
        tail = a.expect[-6:]
        return any(tail in self.rows[j][1] and
                   self.rows[j][1].strip() != self.rows[mark[0]][1].strip()
                   for j in range(mark[0] + 1, min(len(self.rows), mark[0] + 12)))

    def verdict(self):
        a = self.args
        return {
            "listen": a.listen,
            "expect": a.expect,
            "type0": a.type0,
            "type1": a.type1,
            "keymap": {str(c): "0x%04x" % s
                       for c, s in sorted(self.sym_for_code.items())},
            "ops": {OP_NAMES.get(k, "op%d" % k): v
                    for k, v in sorted(self.ops.items())},
            "missing_ops": self.missing_ops if hasattr(self, "missing_ops") else [],
            "keyboard_requests": self.keyboard_requests,
            "image_text8_total": self.texts,
            "first_frame_rows": self.first_frame_rows,
            "bursts": self.bursts,
            "max_later_burst": self.max_later_burst,
            "rows_tail": self.rows[-48:],
            "row_texts": self.row_texts,
            "typed": self.typed,
            "typed_newline_added": True,
            "key_events_sent": len(self.key_events),
            "create_window": list(self.create_window) if self.create_window
            else None,
            "checks": self.checks,
            "ok": bool(self.checks.get("ok")),
        }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", default="127.0.0.1:6060")
    ap.add_argument("--log", required=True)
    ap.add_argument("--type0", default="echo A2921-X11-OK")
    ap.add_argument("--type1", default="exit")
    ap.add_argument("--expect", default="A2921-X11-OK")
    ap.add_argument("--max_keycode", type=int, default=25)
    ap.add_argument("--first_frame_rows", type=int, default=25)
    ap.add_argument("--max_burst", type=int, default=6)
    ap.add_argument("--win_w", type=int, default=720)
    ap.add_argument("--win_h", type=int, default=408)
    ap.add_argument("--key_gap", type=float, default=0.05)
    ap.add_argument("--timeout", type=float, default=1800.0)
    ap.add_argument("--need_ops", default="1,8,45,47,55,56,70,76,101")
    args = ap.parse_args()
    args.need_ops = [int(x) for x in args.need_ops.split(",")]
    host, port = args.listen.rsplit(":", 1)
    m = Mock(args)
    ls = socket.socket()
    ls.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    ls.bind((host, int(port)))
    ls.listen(1)
    ls.settimeout(args.timeout)
    print("a2xterm-mock-x11: listening on %s" % args.listen, flush=True)
    conn = None
    try:
        conn, peer = ls.accept()
        conn.settimeout(args.timeout)
        print("a2xterm-mock-x11: connection from %s:%d" % peer, flush=True)
        m.serve(conn)
    except socket.timeout:
        m.checks["timeout"] = True
        print("a2xterm-mock-x11: timeout", file=sys.stderr, flush=True)
    except Exception as e:  # noqa: BLE001 -- a broken peer is evidence too
        m.checks["exception"] = "%s: %s" % (type(e).__name__, e)
        print("a2xterm-mock-x11: %s" % m.checks["exception"], file=sys.stderr,
              flush=True)
    finally:
        if conn is not None:
            try:
                conn.close()
            except OSError:
                pass
        ls.close()
    rc = 0 if m.checks.get("ok") else 1
    tmp = args.log + ".tmp"
    with open(tmp, "w") as f:
        json.dump(m.verdict(), f, indent=1, sort_keys=True)
        f.write("\n")
    os.replace(tmp, args.log)
    for k in sorted(m.checks):
        print("  %-22s %s" % (k, m.checks[k]), flush=True)
    print("a2xterm-mock-x11: %s" % ("PASS" if rc == 0 else "FAIL"), flush=True)
    return rc


if __name__ == "__main__":
    sys.exit(main())
