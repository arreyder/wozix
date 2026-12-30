#!/usr/bin/env python3
"""A2-937: a deterministic HTTP/1.0 file server for the unified card smoke.

The guest runs `httpget http://127.0.0.1:<port>/a2937.bin` through the host
a2netgw; the download is the serial RX + disk write path.  The payload is
printable ASCII with no CR, LF, XON or XOFF, so nothing in it is escaped or
flow-controlled; the file extracted from the card is compared byte-for-byte
with --payload-out.  HTTP/1.0 with an explicit Content-Length and a close:
httpget's own parser expects that shape.

usage: a2937-mock-http.py --port N --payload-out FILE [--log FILE]
"""
import argparse
import http.server
import sys

LINES = 64
LINE = b"A2-937-DL-%05d"          # 15 bytes x 64 = 960 bytes, no newline


def payload() -> bytes:
    return b"".join(LINE % i for i in range(LINES))


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"
    body = b""
    logpath = ""

    def _log(self, note):
        if self.logpath:
            with open(self.logpath, "a") as f:
                f.write("%s %s %s\n" % (self.command, self.path, note))

    def do_GET(self):
        if self.path.split("?")[0] != "/a2937.bin":
            self._log("404")
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        self._log("200 %d" % len(self.body))
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(self.body)))
        self.end_headers()
        self.wfile.write(self.body)

    def log_message(self, fmt, *args):
        pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, required=True)
    ap.add_argument("--payload-out", required=True)
    ap.add_argument("--log", default="")
    a = ap.parse_args()

    body = payload()
    with open(a.payload_out, "wb") as f:
        f.write(body)
    Handler.body = body
    Handler.logpath = a.log

    httpd = http.server.HTTPServer(("127.0.0.1", a.port), Handler)
    httpd.timeout = 1
    sys.stderr.write("a2937-mock-http: 127.0.0.1:%d /a2937.bin %d bytes\n"
                     % (a.port, len(body)))
    sys.stderr.flush()
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    httpd.server_close()


if __name__ == "__main__":
    main()
