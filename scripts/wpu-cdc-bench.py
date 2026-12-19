#!/usr/bin/env python3
"""A2-1875 (GH16/#17): host USB-CDC bench CLI for the WPU module stack.

Speaks the framed WSP protocol to either:

  --loopback-pty   a real Linux PTY running firmware/wpu-rp2350/tests/
                   wpu_cdc_sim (the exact wpu_usb_cdc + bridge stack)
  --port DEVICE    a serial device, e.g. a spare Pico 2 WH /dev/ttyACM*
                   running pico/main_cdc.c

Subcommands: ping, caps, load, exec, replace, unload, list, bench,
--self-test.  Python stdlib only (termios/select/pty); no pyserial.

--self-test covers chunked I/O, module swap, malformed-module rejection and
garbage-prefix resync; without --sim it runs the suite against the plain and
the ASan/UBSan wpu_cdc_sim builds.
"""
import argparse
import os
import pty
import select
import struct
import subprocess
import sys
import termios
import time
import tty
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FW = ROOT / "firmware/wpu-rp2350"
RT = ROOT / "firmware/wpu-runtime"
SIM = FW / "build/wpu_cdc_sim"
SIM_ASAN = FW / "build/wpu_cdc_sim_asan"

MAGIC0, MAGIC1, WIRE_VER = 0x57, 0x50, 0x01
T_PING, T_CAPS, T_ECHO = 0x01, 0x02, 0x03
BR_LOAD_BEGIN, BR_LOAD_CHUNK, BR_LOAD_END = 0x20, 0x21, 0x22
BR_EXEC, BR_UNLOAD, BR_LIST, BR_RESET_ALL = 0x23, 0x24, 0x26, 0x25
BR_EXEC_BEGIN, BR_EXEC_CHUNK, BR_EXEC_END = 0x27, 0x28, 0x29
RSP = 0x80
BST_OK, BST_NO_MODULE, BST_VERIFY = 0x00, 0x20, 0x24
BST_NAME = {0x00: "OK", 0x20: "NO_MODULE", 0x21: "BAD_STATE",
            0x22: "BAD_OFFSET", 0x23: "TRUNCATED", 0x24: "VERIFY",
            0x25: "OVERFLOW", 0x26: "FUEL", 0x27: "VM_FAULT",
            0x28: "BAD_PAYLOAD"}
SUM_ID, XOR_ID, CRC32_ID = 0xA250, 0xA251, 0xA252
CRC123456789 = 0xCBF43926


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 \
                else (crc << 1) & 0xFFFF
    return crc


def mk_frame(ftype, seq, payload=b""):
    hdr = struct.pack("<BBBBBBH", MAGIC0, MAGIC1, WIRE_VER, ftype, seq, 0,
                      len(payload))
    body = hdr + payload
    return body + struct.pack("<H", crc16(body))


class Link:
    """Byte-stream frame link with resync (skips garbage, verifies CRC)."""

    def __init__(self, fd):
        self.fd = fd
        self.buf = bytearray()
        self.resyncs = 0

    def write(self, data):
        os.write(self.fd, data)

    def poll(self, timeout=2.0):
        end = time.monotonic() + timeout
        while True:
            while len(self.buf) >= 2:
                i = self.buf.find(b"\x57\x50")
                if i < 0:
                    del self.buf[:-1]
                    break
                if i:
                    del self.buf[:i]
                    self.resyncs += 1
                if len(self.buf) < 10:
                    break
                ln = self.buf[6] | (self.buf[7] << 8)
                total = 8 + ln + 2
                if ln > 256:
                    del self.buf[:1]
                    self.resyncs += 1
                    continue
                if len(self.buf) < total:
                    break
                frame = bytes(self.buf[:total])
                if crc16(frame[:-2]) != (frame[-2] | (frame[-1] << 8)):
                    del self.buf[:1]
                    self.resyncs += 1
                    continue
                del self.buf[:total]
                return {"type": frame[3], "seq": frame[4],
                        "status": frame[5], "payload": frame[8:-2]}
            left = end - time.monotonic()
            if left <= 0:
                return None
            r, _, _ = select.select([self.fd], [], [], left)
            if not r:
                return None
            try:
                chunk = os.read(self.fd, 4096)
            except OSError:
                return None
            if not chunk:
                return None
            self.buf += chunk


class Client:
    def __init__(self, link):
        self.link = link
        self.seq = 0
        self.checks = 0

    def cmd(self, ftype, payload=b"", timeout=2.0):
        self.seq = (self.seq + 1) & 0xFF
        self.link.write(mk_frame(ftype, self.seq, payload))
        while True:
            r = self.link.poll(timeout)
            if r is None:
                raise TimeoutError("no response to type 0x%02x" % ftype)
            if r["seq"] == self.seq:
                return r

    def cmd_split(self, ftype, payload=b"", chunk=1):
        """Send one frame in `chunk`-sized writes (chunked I/O path)."""
        frame = mk_frame(ftype, (self.seq + 1) & 0xFF, payload)
        self.seq = (self.seq + 1) & 0xFF
        for i in range(0, len(frame), chunk):
            self.link.write(frame[i:i + chunk])
        while True:
            r = self.link.poll(2.0)
            if r is None:
                raise TimeoutError("no response to split type 0x%02x" % ftype)
            if r["seq"] == self.seq:
                return r

    def expect(self, ftype, payload=b"", status=BST_OK):
        r = self.cmd(ftype, payload)
        assert r["type"] == (RSP | ftype), "type 0x%02x != 0x%02x" % (
            r["type"], RSP | ftype)
        assert r["status"] == status, "status %s != %s" % (
            BST_NAME.get(r["status"], hex(r["status"])),
            BST_NAME.get(status, hex(status)))
        return r


class PtyLoopback:
    """Spawn wpu_cdc_sim on a raw PTY; the parent keeps the master fd."""

    def __init__(self, sim, asan=False):
        self.master, slave = pty.openpty()
        tty.setraw(slave)
        env = dict(os.environ)
        if asan:
            env["ASAN_OPTIONS"] = "detect_leaks=0"
        self.proc = subprocess.Popen([str(sim)], stdin=slave, stdout=slave,
                                     stderr=subprocess.DEVNULL,
                                     close_fds=True, env=env)
        os.close(slave)
        self.fd = self.master
        self.link = Link(self.fd)

    def close(self):
        try:
            os.close(self.fd)
        except OSError:
            pass
        self.proc.terminate()
        try:
            self.proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.proc.kill()


class SerialPort:
    """Real device transport (spare Pico 2 WH /dev/ttyACM*)."""

    def __init__(self, path):
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = 0  # iflag
        attrs[1] = 0  # oflag
        attrs[2] = termios.CLOCAL | termios.CREAD | termios.CS8
        attrs[3] = 0  # lflag
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.link = Link(self.fd)

    def close(self):
        os.close(self.fd)


def build_sim(asan=False):
    target = "build/wpu_cdc_sim_asan" if asan else "build/wpu_cdc_sim"
    subprocess.run(["make", "-C", str(FW), target], check=True,
                   stdout=subprocess.DEVNULL)
    return SIM_ASAN if asan else SIM


def build_image(name):
    pack = RT / "build/wpu-pack"
    if not pack.exists():
        subprocess.run(["make", "-C", str(RT), "build/wpu-pack"], check=True,
                       stdout=subprocess.DEVNULL)
    out = RT / ("build/bench-%s.wmod" % name)
    subprocess.run([str(pack), "build", name, str(out)], check=True,
                   stdout=subprocess.DEVNULL)
    return out.read_bytes()


def load_image(c, img, chunk=250, ident=None):
    if ident is None:
        ident = struct.unpack_from("<I", img, 8)[0]
    c.expect(BR_LOAD_BEGIN, struct.pack("<IH", ident, len(img)))
    for off in range(0, len(img), chunk):
        piece = img[off:off + chunk]
        c.expect(BR_LOAD_CHUNK, struct.pack("<H", off) + piece)
    return c.cmd(BR_LOAD_END)


def exec_mod(c, ident, data=b"", out_len=0):
    if len(data) <= 248:
        r = c.expect(BR_EXEC, struct.pack("<IHH", ident, len(data), out_len)
                     + data)
    else:
        c.expect(BR_EXEC_BEGIN, struct.pack("<IHH", ident, len(data), out_len))
        for off in range(0, len(data), 250):
            piece = data[off:off + 250]
            c.expect(BR_EXEC_CHUNK, struct.pack("<H", off) + piece)
        r = c.expect(BR_EXEC_END)
    return struct.unpack_from("<I", r["payload"], 0)[0] if len(r["payload"]) >= 4 else None


def list_modules(c):
    r = c.expect(BR_LIST)
    n = r["payload"][1]
    out = []
    for i in range(n):
        e = r["payload"][2 + i * 10:12 + i * 10]
        out.append({"id": struct.unpack_from("<I", e, 0)[0],
                    "code": struct.unpack_from("<H", e, 4)[0],
                    "execs": struct.unpack_from("<H", e, 6)[0],
                    "flags": e[8], "slot": e[9]})
    return out


def run_self_test(link, label):
    c = Client(link)
    checks = 0

    def ok(cond, what):
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError("%s: %s" % (label, what))

    # 1. legacy commands, chunked and split
    r = c.cmd_split(T_PING, chunk=1)
    ok(r["type"] == RSP | T_PING, "split ping answers PONG")
    r = c.cmd(T_ECHO, b"abcde")
    ok(r["payload"] == b"abcde", "echo mirrors")
    r = c.expect(T_CAPS)
    ok(len(r["payload"]) == 20, "caps payload")

    # 2. garbage-prefix and bad-CRC resync (the device's own counters are
    # not on the wire; the observable is that a clean PING still answers)
    link.write(b"\x00\xff\x57\x57\x50\x00garbage!")
    r = c.cmd(T_PING)
    ok(r["type"] == RSP | T_PING, "garbage prefix resyncs")
    bad = bytearray(mk_frame(T_PING, 0x5A))
    bad[-1] ^= 0x55
    link.write(bytes(bad))
    r = c.cmd(T_PING)
    ok(r["type"] == RSP | T_PING, "bad-CRC frame resyncs")

    # 3. module swap: load three, unload one, verify
    imgs = {name: build_image(name) for name in ("sum", "xor", "crc32")}
    for name, img in imgs.items():
        r = load_image(c, img, chunk=7)
        ok(r["status"] == BST_OK, "load %s (%s)" % (name, BST_NAME.get(r["status"])))
    mods = list_modules(c)
    ids = sorted(m["id"] for m in mods)
    ok(ids == sorted([SUM_ID, XOR_ID, CRC32_ID]), "list shows three modules")
    c.expect(BR_UNLOAD, struct.pack("<I", SUM_ID))
    ok(True, "unload accepted")
    r = c.cmd(BR_EXEC, struct.pack("<IHH", SUM_ID, 0, 0))
    ok(r["status"] == BST_NO_MODULE, "unloaded id is NO_MODULE")
    ok(len(list_modules(c)) == 2, "two modules remain")

    # 4. exec + replace (same-id reload), malformed rejection
    r = exec_mod(c, CRC32_ID, b"123456789")
    ok(r == CRC123456789, "crc32 exec result")
    r = load_image(c, imgs["crc32"])
    ok(r["status"] == BST_OK, "same-id replace")
    r = exec_mod(c, CRC32_ID, b"123456789")
    ok(r == CRC123456789, "replaced module still executes")
    bad = bytearray(imgs["crc32"])
    bad[-1] ^= 0xA5
    r = load_image(c, bytes(bad))
    ok(r["status"] == BST_VERIFY, "malformed module rejected")
    r = exec_mod(c, CRC32_ID, b"123456789")
    ok(r == CRC123456789, "resident module survives the rejection")

    # 5. bench: host wall time through the PTY (transfer cost included)
    reps = 200
    t0 = time.monotonic()
    for _ in range(reps):
        exec_mod(c, CRC32_ID, b"123456789")
    dt = time.monotonic() - t0
    print("%s: bench crc32 9 B x%d: %.1f us/op (HOST, PTY round trip)"
          % (label, reps, dt / reps * 1e6))
    return checks


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="serial device, e.g. /dev/ttyACM0")
    ap.add_argument("--loopback-pty", action="store_true",
                    help="spawn wpu_cdc_sim on a PTY")
    ap.add_argument("--sim", type=Path, help="wpu_cdc_sim binary for the PTY")
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("cmd", nargs="?", default="ping")
    ap.add_argument("args", nargs="*")
    args = ap.parse_args()

    transports = []
    if args.port:
        transports.append(("port %s" % args.port, SerialPort(args.port)))
    elif args.loopback_pty or args.self_test:
        sims = []
        if args.sim:
            sims.append(("sim %s" % args.sim.name, args.sim, "asan" in args.sim.name))
        elif args.self_test:
            sims = [("plain", build_sim(False), False),
                    ("asan", build_sim(True), True)]
        else:
            sims = [("plain", build_sim(False), False)]
        for label, path, asan in sims:
            transports.append((label, PtyLoopback(path, asan=asan)))
    else:
        ap.error("one of --port / --loopback-pty / --self-test is required")

    rc = 0
    for label, t in transports:
        try:
            if args.self_test:
                checks = run_self_test(t.link, label)
                print("wpu-cdc-bench: self-test PASS (%s, %d checks)"
                      % (label, checks))
            else:
                c = Client(t.link)
                if args.cmd == "ping":
                    r = c.cmd(T_PING)
                    print("pong status=%s" % BST_NAME.get(r["status"]))
                elif args.cmd == "caps":
                    r = c.expect(T_CAPS)
                    board = struct.unpack_from("<H", r["payload"], 0)[0]
                    print("caps board=0x%04x abi=0x%04x caps=0x%08x" % (
                        board,
                        struct.unpack_from("<H", r["payload"], 2)[0],
                        struct.unpack_from("<I", r["payload"], 4)[0]))
                elif args.cmd == "list":
                    for m in list_modules(c):
                        print("slot %d id 0x%08x code %d execs %d flags 0x%02x"
                              % (m["slot"], m["id"], m["code"], m["execs"],
                                 m["flags"]))
                elif args.cmd in ("load", "replace"):
                    img = Path(args.args[0]).read_bytes()
                    r = load_image(c, img, chunk=7)
                    print("%s status=%s" % (args.cmd,
                                            BST_NAME.get(r["status"], r["status"])))
                    rc = 0 if r["status"] == BST_OK else 1
                elif args.cmd == "exec":
                    ident = int(args.args[0], 0)
                    data = b""
                    if len(args.args) > 1:
                        data = bytes.fromhex(args.args[1])
                    result = exec_mod(c, ident, data)
                    print("result %d (0x%08x)" % (result, result))
                elif args.cmd == "unload":
                    r = c.expect(BR_UNLOAD, struct.pack("<I", int(args.args[0], 0)))
                    print("unload status=%s" % BST_NAME.get(r["status"]))
                elif args.cmd == "bench":
                    img = build_image(args.args[0] if args.args else "crc32")
                    load_image(c, img)
                    ident = struct.unpack_from("<I", img, 8)[0]
                    reps = int(args.args[1]) if len(args.args) > 1 else 200
                    t0 = time.monotonic()
                    for _ in range(reps):
                        exec_mod(c, ident, b"123456789")
                    dt = time.monotonic() - t0
                    print("bench: %.1f us/op over %d reps (HOST, PTY)" %
                          (dt / reps * 1e6, reps))
                else:
                    ap.error("unknown command %s" % args.cmd)
        except (AssertionError, TimeoutError, OSError) as exc:
            print("wpu-cdc-bench: FAIL (%s): %s" % (label, exc))
            rc = 1
        finally:
            t.close()
    return rc


if __name__ == "__main__":
    sys.exit(main())
