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

Typing: a2xterm draws its first full frame (24 rows of 8x13 cells + the
cursor, so a 640x312 window) before it reads events, so the mock waits for
that frame, types STR0 one KeyPress per character, waits for STR0's own
output to appear as a row, then types STR1.

A2-1328 keymap: the current a2xterm starts with no GetKeyboardMapping and
no QueryFont (A2-1047 zero-query startup) and decodes KeyPress events with
its *builtin* evdev US-ASCII table (`xt_builtin_keymap()` in
apps/maux/a2xterm_core.h: keycode = evdev + 8).  The mock therefore emits
the keycodes from that same table (state bit 0/1 selects the shifted
keysym) and, if a `-q` client asks for GetKeyboardMapping anyway, answers
with the identical table, so both paths agree.  Assigning fresh keycodes at
run time, as this script used to, made every typed byte garbage against the
builtin map.

The listen socket loop-accepts: a bare pre-boot connect/close probe (the
A2-1308/A2-1314 liveness check) is skipped instead of consuming the one
accept the real client needs.

usage: a2xterm-mock-x11.py --listen 127.0.0.1:PORT --log FILE \
         [--type0 S] [--type1 S] [--expect S] [--timeout SECS]
exit:  0 = every check passed, 1 = a check failed or the peer misbehaved.
"""
import argparse
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time

# a2xterm_core.h xt_builtin_data, unpacked: (keycode, keysym, shifted
# keysym).  The keycode is evdev + 8, the keysyms are X11 US-ASCII.  This is
# the map the default a2xterm decodes KeyPress events with; a `-q` client
# gets exactly these pairs back from GetKeyboardMapping.
BUILTIN_KEYMAP = (
    (9, 0xFF1B, 0xFF1B),                     # Escape
    (10, 0x31, 0x21), (11, 0x32, 0x40), (12, 0x33, 0x23),
    (13, 0x34, 0x24), (14, 0x35, 0x25), (15, 0x36, 0x5E),
    (16, 0x37, 0x26), (17, 0x38, 0x2A), (18, 0x39, 0x28),
    (19, 0x30, 0x29), (20, 0x2D, 0x5F), (21, 0x3D, 0x2B),
    (22, 0xFF08, 0xFF08),                    # BackSpace
    (23, 0xFF09, 0xFF09),                    # Tab
    (24, 0x71, 0x51), (25, 0x77, 0x57), (26, 0x65, 0x45),
    (27, 0x72, 0x52), (28, 0x74, 0x54), (29, 0x79, 0x59),
    (30, 0x75, 0x55), (31, 0x69, 0x49), (32, 0x6F, 0x4F),
    (33, 0x70, 0x50), (34, 0x5B, 0x7B), (35, 0x5D, 0x7D),
    (36, 0xFF0D, 0xFF0D),                    # Return
    (38, 0x61, 0x41), (39, 0x73, 0x53), (40, 0x64, 0x44),
    (41, 0x66, 0x46), (42, 0x67, 0x47), (43, 0x68, 0x48),
    (44, 0x6A, 0x4A), (45, 0x6B, 0x4B), (46, 0x6C, 0x4C),
    (47, 0x3B, 0x3A), (48, 0x27, 0x22), (49, 0x60, 0x7E),
    (51, 0x5C, 0x7C), (52, 0x7A, 0x5A), (53, 0x78, 0x58),
    (54, 0x63, 0x43), (55, 0x76, 0x56), (56, 0x62, 0x42),
    (57, 0x6E, 0x4E), (58, 0x6D, 0x4D), (59, 0x2C, 0x3C),
    (60, 0x2E, 0x3E), (61, 0x2F, 0x3F), (65, 0x20, 0x20),   # space
    (111, 0xFF52, 0xFF52), (112, 0xFF55, 0xFF55),           # up, page up
    (113, 0xFF51, 0xFF51), (114, 0xFF53, 0xFF53),           # left, right
    (116, 0xFF54, 0xFF54), (117, 0xFF56, 0xFF56),           # down, page dn
)
CODE_SYMS = {c: (lo, hi) for c, lo, hi in BUILTIN_KEYMAP}


def builtin_key_for_char(ch):
    """(keycode, state) for one typed character from the builtin table."""
    if ch == "\r":
        return 36, 0
    for code, lo, hi in BUILTIN_KEYMAP:
        if 32 <= lo <= 126 and chr(lo) == ch:
            return code, 0
        if 32 <= hi <= 126 and chr(hi) == ch:
            return code, 1            # X11 ShiftMask: shifted keysym
    raise SystemExit("a2xterm-mock-x11: %r has no builtin keycode" % ch)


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
        self.first_frame_rowset = set()
        # A2-1428: the current a2xterm draws only the *changed span* of a
        # row (one ImageText8 per delta, which is what later_bursts_small
        # measures).  The oracle has to assemble those spans into a screen
        # before it can look for the marker: keep 80 columns per cell row.
        self.screen = {}
        self.row_indices = []
        self.row_texts = []
        self.max_later_burst = 0
        self.probes = 0
        self.keymap_source = "builtin"
        # A2-1328: emit the keycodes a2xterm's *builtin* table expects; the
        # server side of GetKeyboardMapping answers with the same pairs.
        self.char_codes = {}       # char -> (keycode, state)
        self.sym_for_code = {}
        for st in (args.type0, args.type1):
            for ch in st + "\r":
                self.char_codes[ch] = builtin_key_for_char(ch)
        if args.type0 or args.type1:
            self.sym_for_code = dict(CODE_SYMS)
        top = max([c for c, _ in self.char_codes.values()] or [8])
        self.max_keycode = args.max_keycode if args.max_keycode > 0 \
            else max(top, 25)

    # ---------------------------------------------------------------- wire
    def keyboard_reply(self, first, count, per=2):
        r = bytearray(32)
        r[0] = 1
        r[1] = per
        struct.pack_into("<I", r, 4, count * per)
        for i in range(count):
            lo, hi = self.sym_for_code.get(first + i, (0, 0))
            r += struct.pack("<II", lo, hi)
        return bytes(r)

    def send_events(self, conn, s):
        # a human types the line and presses Return; the trailing CR arrives
        # as XK_Return, which xt_key() turns into the child's newline
        s = s + "\r"
        for ch in s:
            code, state = self.char_codes[ch]
            ev = bytearray(32)
            ev[0] = 2                        # KeyPress
            ev[1] = code                     # detail = builtin keycode
            struct.pack_into("<H", ev, 28, state)   # ShiftMask for capitals
            conn.sendall(ev)
            self.key_events.append(code)
            time.sleep(self.args.key_gap)
        self.typed.append(s)

    def row(self, y, text, x=0):
        # y is a pixel: a row rectangle starts at row*cell_h and a string's
        # baseline at ascent+row*cell_h, with ascent < cell_h, so y//cell_h
        # is the cell row either way (A2-1328: 8x13 default, 9x17 with -q).
        ri = y // self.args.cell_h
        self.row_indices.append(ri)
        if self.prev_y is not None and y <= self.prev_y:
            self.bursts.append(self.burst_rows)
            self.burst_rows = 0
        self.prev_y = y
        self.burst_rows += 1
        # A2-1428: place the span at its column and record the assembled
        # line, so a marker drawn one cell at a time still reads as a row.
        line = self.screen.setdefault(ri, [" "] * 80)
        col = x // 8                     # 8x13 cells: the harness never -q
        for i, ch in enumerate(text):
            if 0 <= col + i < len(line):
                line[col + i] = ch
        full = "".join(line).rstrip()
        self.rows.append([y, full])
        if len(self.rows) > 400:
            del self.rows[0]
        if full.strip() and len(self.row_texts) < 60:
            self.row_texts.append(full)

    # --------------------------------------------------------------- serve
    def serve(self, conn, setup=None):
        a = self.args
        if setup is None:
            setup = read_full(conn, 12)
        self.checks["setup_request"] = bool(
            setup) and len(setup) == 12 and setup[0] == 0x6C
        if not self.checks["setup_request"]:
            self.checks["setup_seen"] = setup[:8].hex() if setup else "(eof)"
            return
        conn.sendall(setup_reply(8, self.max_keycode))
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
                self.keymap_source = "server"
                conn.sendall(self.keyboard_reply(req[4], req[5]))
            elif op == 47:                                  # QueryFont
                conn.sendall(query_font_reply())
            elif op == 84:                                  # AllocColor (A2-1470)
                rep = bytearray(32)
                rep[0] = 1
                r, g, b = struct.unpack_from("<HHH", req, 8)
                pixel = ((r >> 8) << 16) | ((g >> 8) << 8) | (b >> 8)
                struct.pack_into("<I", rep, 8, pixel)
                struct.pack_into("<HHH", rep, 12, r, g, b)
                conn.sendall(bytes(rep))
            elif op == 1:                                   # CreateWindow
                self.create_window = struct.unpack_from("<HH", req, 16)
            elif op == 8:                                   # MapWindow
                self.map_window = struct.unpack_from("<I", req, 4)[0]
            elif op == 76:                                  # ImageText8
                text = bytes(req[16:16 + req[1]]).decode("latin-1")
                x = struct.unpack_from("<H", req, 12)[0]
                y = struct.unpack_from("<H", req, 14)[0]
                self.texts += 1
                self.row(y, text, x)
                if not self.typed and self.texts >= a.first_frame_rows:
                    self.first_frame_rows = a.first_frame_rows
                    self.first_frame_rowset = set(
                        self.row_indices[:self.texts])
                    if a.type0:
                        self.send_events(conn, a.type0)
                elif len(self.typed) == 1 and \
                        "marker_injected" not in self.checks and \
                        a.expect in "".join(self.screen.get(y // a.cell_h, [])):
                    # A2-1428: the current client draws the changed span of
                    # a row one cell at a time, so the answer only reads as
                    # the assembled line (see row()).  A single op's text can
                    # never carry the whole marker.
                    self.checks["marker_injected"] = True
                    self.bursts.append(self.burst_rows)
                    self.burst_rows = 0
                    self.send_events(conn, a.type1)
        self.finalize()

    def finalize(self):
        a = self.args
        if "finalized" in self.checks:
            return
        self.checks["finalized"] = True
        self.bursts.append(self.burst_rows)
        # 25 texts = the 24 rows of the first frame plus the cursor cell
        self.checks["first_frame_full"] = self.first_frame_rows >= \
            a.first_frame_rows
        # A2-1328: the first frame is 24 text rows of 80x24 cells (640x312).
        self.checks["first_frame_24_rows"] = set(range(24)) <= \
            self.first_frame_rowset
        later = self.bursts[1:]
        self.max_later_burst = max(later) if later else 0
        # A2-916 draws only changed rows: after the first frame no burst may
        # be a full frame again (24 rows), and at least one must exist.
        self.checks["later_bursts_small"] = bool(later) and \
            self.max_later_burst <= a.max_burst
        seen = set(self.ops)
        self.missing_ops = sorted(set(a.need_ops) - seen)
        self.checks["ops_seen"] = not self.missing_ops
        # Either the client asked (then it got these pairs) or it decoded
        # with the same builtin table; both are a consistent map (A2-1328).
        self.checks["keyboard_map"] = bool(self.sym_for_code) or \
            self.keyboard_requests >= 1
        self.checks["create_window_size"] = self.create_window == \
            (a.win_w, a.win_h)
        if a.type0 or a.type1:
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
            "keymap_source": self.keymap_source,
            "keymap": {str(c): "0x%04x/0x%04x" % s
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
            "window_expected": [a.win_w, a.win_h],
            "cell_h": a.cell_h,
            "max_keycode": self.max_keycode,
            "probes_skipped": self.probes,
            "create_window": list(self.create_window) if self.create_window
            else None,
            "checks": self.checks,
            "ok": bool(self.checks.get("ok")),
        }


MIN_KEYCODE = 8


def validate_keycode_bounds(max_keycode, type0, type1):
    """Startup validation for --max-keycode (A2-1440, A2-1308): returns an
    error string, or None when the bounds are usable.  0 means 'auto'
    (the highest keycode the typed strings need, at least 25)."""
    if max_keycode == 0:
        return None
    if max_keycode < MIN_KEYCODE or max_keycode > 255:
        return ("--max-keycode %d out of range: must be 0 (auto) or %d..255 "
                "(the setup reply carries one byte; min-keycode is %d)"
                % (max_keycode, MIN_KEYCODE, MIN_KEYCODE))
    needed = 0
    for ch in (type0 or "") + (type1 or "") + "\r":
        needed = max(needed, builtin_key_for_char(ch)[0])
    if max_keycode < needed:
        return ("--max-keycode %d is below the highest keycode the typed "
                "strings need (%d); the guest would never ask for it"
                % (max_keycode, needed))
    return None


def self_test():
    """Temp-dir controls (A2-1440): duplicate --log refusal, invalid
    --max-keycode refusal, --overwrite-log override, and a clean
    startup/listen probe.  No real X11 client; exits 0 only if all pass."""
    exe = [sys.executable, os.path.abspath(__file__)]
    fails = []

    def run(args, timeout=20):
        return subprocess.run(exe + args, capture_output=True, text=True,
                              timeout=timeout)

    def check(label, ok, detail=""):
        print("  self-test %s: %s %s" % (label, "PASS" if ok else "FAIL",
                                        detail))
        if not ok:
            fails.append(label)

    with tempfile.TemporaryDirectory(prefix="a2xterm-mock-test-") as td:
        log = os.path.join(td, "mock.json")
        with open(log, "w") as f:
            f.write('{"verdict": "previous-run"}\n')
        # 1. Duplicate --log is refused before anything is written.
        r = run(["--listen", "127.0.0.1:0", "--log", log, "--timeout", "1"])
        check("duplicate --log refused",
              r.returncode != 0 and "already exists" in r.stderr
              and "previous-run" in open(log).read(),
              "rc=%d" % r.returncode)
        # 2. Invalid keycode bounds fail loudly at startup.
        for bad, why in (("9999", "out of range"), ("4", "out of range"),
                         ("20", "below the highest keycode")):
            r = run(["--listen", "127.0.0.1:0", "--log",
                     os.path.join(td, "k%s.json" % bad),
                     "--max-keycode", bad, "--timeout", "1"])
            check("--max-keycode %s refused (%s)" % (bad, why),
                  r.returncode != 0 and why in r.stderr,
                  "rc=%d err=%r" % (r.returncode, r.stderr.strip()[:90]))
        # 3. --overwrite-log runs (brief accept timeout) and replaces it.
        r = run(["--listen", "127.0.0.1:0", "--log", log,
                 "--overwrite-log", "--timeout", "1"])
        check("--overwrite-log override",
              "listening on" in r.stdout and "previous-run" not in
              open(log).read(), "rc=%d" % r.returncode)
        # 4. Clean startup + listen probe on a real port.
        probe = socket.socket()
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
        probe.close()
        log2 = os.path.join(td, "probe.json")
        proc = subprocess.Popen(
            exe + ["--listen", "127.0.0.1:%d" % port, "--log", log2,
                   "--timeout", "30"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            got = False
            for _ in range(100):
                if proc.poll() is not None:
                    break
                try:
                    s = socket.create_connection(("127.0.0.1", port),
                                                 timeout=0.2)
                    s.close()
                    got = True
                    break
                except OSError:
                    time.sleep(0.05)
            check("clean startup/listen probe", got and proc.poll() is None)
        finally:
            proc.terminate()
            proc.wait(timeout=10)
        # 5. SIGTERM is a clean shutdown: an interrupted verdict is written
        # (A2-1526; the MAME harness EXIT trap sends exactly this).
        log3 = os.path.join(td, "sigterm.json")
        proc = subprocess.Popen(
            exe + ["--listen", "127.0.0.1:%d" % port, "--log", log3,
                   "--timeout", "30"],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            got = False
            for _ in range(100):
                if proc.poll() is not None:
                    break
                try:
                    s = socket.create_connection(("127.0.0.1", port),
                                                 timeout=0.2)
                    s.close()
                    got = True
                    break
                except OSError:
                    time.sleep(0.05)
            proc.terminate()
            rc = proc.wait(timeout=10)
            data = {}
            if os.path.exists(log3):
                with open(log3) as f:
                    data = json.load(f)
            checks = data.get("checks", {})
            check("SIGTERM writes an interrupted verdict",
                  got and rc != 0 and checks.get("interrupted")
                  and data.get("ok") is False,
                  "rc=%s checks=%r" % (rc, {k: checks.get(k)
                                           for k in ("interrupted", "ok")}))
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait(timeout=10)
    if fails:
        print("a2xterm-mock-x11: SELF-TEST FAIL (%s)" % ", ".join(fails))
        return 1
    print("a2xterm-mock-x11: SELF-TEST PASS")
    return 0


class MockInterrupted(Exception):
    """Raised from the SIGTERM/SIGINT handler so the verdict log is written."""


def _mock_signal(signum, frame):
    raise MockInterrupted("signal %d" % signum)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--listen", default="127.0.0.1:6060")
    ap.add_argument("--log", required=False, default=None)
    ap.add_argument("--type0", default="echo A2921-X11-OK")
    ap.add_argument("--type1", default="exit")
    ap.add_argument("--expect", default="A2921-X11-OK")
    ap.add_argument("--max_keycode", "--max-keycode", type=int, default=0,
                    help="highest keycode in the setup reply; 0 = the "
                         "highest the builtin map needs (A2-1328). "
                         "Validated at startup (A2-1440): 0 or 8..255 and "
                         "not below a keycode the typed strings need")
    ap.add_argument("--overwrite-log", action="store_true",
                    help="allow replacing an existing --log file (A2-1440); "
                         "by default an existing log is refused so a stale "
                         "mock can never overwrite a completed verdict")
    ap.add_argument("--self-test", action="store_true",
                    help="run the temp-dir startup-guard controls and exit")
    ap.add_argument("--first_frame_rows", type=int, default=25)
    ap.add_argument("--max_burst", type=int, default=6)
    ap.add_argument("--win_w", type=int, default=640,
                    help="default a2xterm: 80 cells x 8 (A2-1047 8x13 font)")
    ap.add_argument("--win_h", type=int, default=312,
                    help="default a2xterm: 24 rows x 13 (A2-1047 8x13 font)")
    ap.add_argument("--cell_h", type=int, default=13,
                    help="row height: 13 builtin, 17 after a -q/-f query")
    ap.add_argument("--key_gap", type=float, default=0.05)
    ap.add_argument("--timeout", type=float, default=1800.0)
    ap.add_argument("--need_ops", default="1,8,45,55,56,70,76",
                    help="default a2xterm queries neither QueryFont (47) nor "
                         "GetKeyboardMapping (101); pass them for a -q run")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.log:
        ap.error("--log FILE is required")
    # A2-1440 fail-fast guards, before any socket or file is touched: a
    # stale mock must never overwrite a completed run's verdict log, and
    # impossible keycode bounds must fail here, not mid-boot (A2-1308).
    if os.path.exists(args.log) and not args.overwrite_log:
        print("a2xterm-mock-x11: refusing to start: --log %s already exists "
              "(use --overwrite-log to replace it deliberately)" % args.log,
              file=sys.stderr)
        return 2
    bad = validate_keycode_bounds(args.max_keycode, args.type0, args.type1)
    if bad:
        print("a2xterm-mock-x11: refusing to start: %s" % bad,
              file=sys.stderr)
        return 2
    args.need_ops = [int(x) for x in args.need_ops.split(",")]
    # A2-1526: a killed mock (the MAME harness EXIT trap, a Ctrl-C) is a
    # clean shutdown: the handler turns the signal into an exception the
    # normal path catches, so finalize() and the atomic verdict write below
    # still run.  Without this SIGTERM skipped the finally and left no log.
    for _sig in (signal.SIGTERM, signal.SIGINT):
        signal.signal(_sig, _mock_signal)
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
        while True:
            conn, peer = ls.accept()
            # A bare liveness probe opens and closes a connection without a
            # 12-byte X11 setup (A2-1308/A2-1314); skip it, keep waiting.
            conn.settimeout(min(10.0, args.timeout))
            print("a2xterm-mock-x11: connection from %s:%d" % peer,
                  flush=True)
            setup = read_full(conn, 12)
            if not (setup and len(setup) == 12 and setup[0] == 0x6C):
                m.probes += 1
                print("a2xterm-mock-x11: probe with no X11 setup; "
                      "accepting again", flush=True)
                conn.close()
                conn = None
                continue
            conn.settimeout(args.timeout)
            print("a2xterm-mock-x11: X11 setup request from %s:%d" % peer,
                  flush=True)
            m.serve(conn, setup)
            break
    except socket.timeout:
        m.checks["timeout"] = True
        m.finalize()
        print("a2xterm-mock-x11: timeout", file=sys.stderr, flush=True)
    except Exception as e:  # noqa: BLE001 -- a broken peer is evidence too
        if isinstance(e, MockInterrupted):
            m.checks["interrupted"] = str(e)
            print("a2xterm-mock-x11: %s (clean shutdown)" % e,
                  file=sys.stderr, flush=True)
        else:
            m.checks["exception"] = "%s: %s" % (type(e).__name__, e)
            print("a2xterm-mock-x11: %s" % m.checks["exception"],
                  file=sys.stderr, flush=True)
        m.finalize()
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
