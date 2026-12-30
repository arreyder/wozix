#!/usr/bin/env python3
"""Pure-host tests for tools/a2tnfs.py: codec + loopback client vs an
in-process fake tnfsd. UDP on 127.0.0.1 only; no external network."""
import importlib.util
import os
import socket
import struct
import subprocess
import sys
import threading
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__)))
spec = importlib.util.spec_from_file_location("a2tnfs", os.path.join(os.path.dirname(__file__), "a2tnfs.py"))
m = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = m
spec.loader.exec_module(m)
TnfsClient, TnfsError = m.TnfsClient, m.TnfsError
ERR_GENERIC, ERR_NOENT, ERR_BADF, ERR_INVAL, ERR_EXIST = (
    m.ERR_GENERIC, m.ERR_NOENT, m.ERR_BADF, m.ERR_INVAL, m.ERR_EXIST)


def _ok(seq, cmd, body=b""):
    return bytes([seq, cmd | 0x80, 0]) + body


def _err(seq, cmd, code):
    return bytes([seq, cmd | 0x80, code & 0xFF])


class FakeTnfsd(threading.Thread):
    """In-process tnfsd stand-in: dict fs {path: bytearray}, dirs set."""

    def __init__(self):
        super().__init__(daemon=True)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.sock.settimeout(0.2)
        self.files = {"/HELLO.TXT": bytearray(b"Hello, TNFS!\n"), "/EMPTY": bytearray()}
        self.dirs = {"/", "/SUB"}
        self.fds = {}    # fd -> [path, pos, mode]
        self.dirfds = {}  # dirid -> path
        self.session = 0x4242
        self.next_fd = 1
        self.stop_evt = threading.Event()
        self.malformed = False
        self.drop_responses = 0   # next N responses are silently dropped (UDP loss)
        self.stale_first = False  # send a wrong-seq packet before the real reply
        self._last_req = None     # seq-aware replay cache: identical resend -> cached reply
        self._last_resp = None
        self.requests = 0

    def stop(self):
        self.stop_evt.set()
        self.join(timeout=2)
        self.sock.close()

    def run(self):
        while not self.stop_evt.is_set():
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if self.malformed:
                self.sock.sendto(b"\x00\x00", addr)
                continue
            self.requests += 1
            if data == self._last_req and self._last_resp is not None:
                resp = self._last_resp  # replay: do not re-execute (WRITE safety)
            else:
                resp = self.handle(data)
                self._last_req, self._last_resp = data, resp
            if self.drop_responses > 0:
                self.drop_responses -= 1
                continue
            if self.stale_first:
                self.stale_first = False
                self.sock.sendto(bytes([(data[0] + 1) & 0xFF, data[1] | 0x80, 0]), addr)
            if resp:
                self.sock.sendto(resp, addr)

    def handle(self, data):
        if len(data) < 2:
            return _err(0, 0, ERR_INVAL) if len(data) > 1 else b""
        seq, cmd, p = data[0], data[1], data[2:]

        def cstr(b, off):
            end = b.find(b"\x00", off)
            return bytes(b[off:end]).decode(), end + 1

        if cmd == m.CMD_MOUNT:
            return _ok(seq, cmd, struct.pack("<H", self.session))
        if cmd == m.CMD_UMOUNT:
            return _ok(seq, cmd)
        session = struct.unpack_from("<H", p)[0] if len(p) >= 2 else None
        if session != self.session:
            return _err(seq, cmd, ERR_INVAL)
        if cmd == m.CMD_OPEN:
            mode = p[2]
            path, _ = cstr(p, 3)
            if path in self.dirs:
                return _err(seq, cmd, ERR_INVAL)
            if path not in self.files:
                if not (mode & m.MODE_CREATE or mode & m.MODE_WRITE):
                    return _err(seq, cmd, ERR_NOENT)
                self.files[path] = bytearray()
            if mode & m.MODE_WRITE and not mode & m.MODE_APPEND:
                self.files[path] = bytearray(self.files[path]) if mode & m.MODE_CREATE else self.files[path]
            fd = self.next_fd
            self.next_fd += 1
            pos = len(self.files[path]) if mode & m.MODE_APPEND else 0
            self.fds[fd] = [path, pos, mode]
            return _ok(seq, cmd, struct.pack("<H", fd))
        # file/dir ops share <session><id> header (+op payload)
        if len(p) < 4:
            return _err(seq, cmd, ERR_INVAL)
        ident = struct.unpack_from("<H", p, 2)[0]
        if cmd == m.CMD_CLOSE:
            self.fds.pop(ident, None)
            return _ok(seq, cmd)
        if cmd == m.CMD_CLOSEDIR:
            self.dirfds.pop(ident, None)
            return _ok(seq, cmd)
        if cmd == m.CMD_READ:
            if ident not in self.fds:
                return _err(seq, cmd, ERR_BADF)
            path, pos, _ = self.fds[ident]
            n = struct.unpack_from("<H", p, 4)[0]
            data = bytes(self.files[path][pos:pos + n])
            self.fds[ident][1] = pos + len(data)
            return _ok(seq, cmd, data)
        if cmd == m.CMD_WRITE:
            if ident not in self.fds:
                return _err(seq, cmd, ERR_BADF)
            n = struct.unpack_from("<H", p, 4)[0]
            data = p[6:6 + n]
            path, pos, mode = self.fds[ident]
            if mode & m.MODE_APPEND:
                pos = len(self.files[path])
            buf = self.files[path]
            if pos > len(buf):
                buf.extend(b"\x00" * (pos - len(buf)))
            buf[pos:pos + len(data)] = data
            self.fds[ident][1] = Path_pos(buf, pos + len(data))
            return _ok(seq, cmd, struct.pack("<H", len(data)))
        if cmd in (m.CMD_LSEEK, m.CMD_TELL):
            if ident not in self.fds:
                return _err(seq, cmd, ERR_BADF)
            path, pos, _ = self.fds[ident]
            if cmd == m.CMD_LSEEK:
                off, whence = struct.unpack_from("<iB", p, 4)
                base = 0 if whence == 0 else pos if whence == 1 else len(self.files[path])
                pos = max(0, base + off)
                self.fds[ident][1] = pos
            return _ok(seq, cmd, struct.pack("<I", pos))
        if cmd == m.CMD_OPENDIR:
            path, _ = cstr(p, 2)
            if path not in self.dirs:
                return _err(seq, cmd, ERR_NOENT)
            did = self.next_fd
            self.next_fd += 1
            self.dirfds[did] = [path, 0]  # [path, READDIR cursor] (A2-2142)
            return _ok(seq, cmd, struct.pack("<H", did))
        if cmd == m.CMD_READDIR:
            if ident not in self.dirfds:
                return _err(seq, cmd, ERR_BADF)
            base, cursor = self.dirfds[ident]
            count = p[4] if len(p) > 4 else 0xFF
            entries = []
            for path in sorted(set(list(self.files) + list(self.dirs))):
                parent = os.path.dirname(path.encode()).decode() or "/"
                # paths are flat "/NAME" or "/SUB/NAME"
                pp = path.rsplit("/", 1)[0] or "/"
                if pp != base or path == base:
                    continue
                name = path.rsplit("/", 1)[1]
                if path in self.dirs:
                    entries.append(bytes([m.TYPE_DIR]) + struct.pack("<I", 0) + name.encode() + b"\x00")
                else:
                    entries.append(bytes([m.TYPE_FILE]) + struct.pack("<I", len(self.files[path])) + name.encode() + b"\x00")
            page = entries[cursor:cursor + count]
            self.dirfds[ident][1] = cursor + len(page)
            return _ok(seq, cmd, b"".join(page))
        if cmd == m.CMD_STAT:
            path, _ = cstr(p, 2)
            if path in self.dirs:
                return _ok(seq, cmd, struct.pack("<HI", 0x10, 0))
            if path not in self.files:
                return _err(seq, cmd, ERR_NOENT)
            return _ok(seq, cmd, struct.pack("<HI", 0, len(self.files[path])))
        return _err(seq, cmd, ERR_INVAL)


def Path_pos(buf, pos):  # helper kept trivial: cursor after write
    return pos


class CodecTests(unittest.TestCase):
    def test_encode_exact(self):
        self.assertEqual(m.encode_request(7, m.CMD_MOUNT, b"AB\x00"), bytes([7, 0, 65, 66, 0]))

    def test_encode_rejects_range(self):
        for seq, cmd in [(256, 0), (-1, 0), (0, 0x80)]:
            with self.assertRaises(m.CodecError):
                m.encode_request(seq, cmd)

    def test_decode_roundtrip(self):
        err, body = m.decode_response(_ok(3, m.CMD_READ, b"xy"), 3, m.CMD_READ)
        self.assertEqual((err, body), (0, b"xy"))

    def test_decode_rejects(self):
        cases = [b"", b"\x01\x83", b"\x09\x83\x00zz", b"\x03\x01\x00zz", b"\x03\x83\x00"]
        for i, bad in enumerate(cases[:3] + cases[3:4]):
            with self.assertRaises(m.CodecError, msg=str(bad)):
                m.decode_response(bad, 3, m.CMD_READ)
        # err byte is signed: -2 surfaces as TnfsError at client layer
        err, _ = m.decode_response(_err(3, m.CMD_READ, m.ERR_NOENT), 3, m.CMD_READ)
        self.assertEqual(err, -2)

    def test_cstr_nul_rejected(self):
        with self.assertRaises(m.CodecError):
            m._cstr("a\x00b")


class ClientTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.srv = FakeTnfsd()
        cls.srv.start()

    @classmethod
    def tearDownClass(cls):
        cls.srv.stop()

    def setUp(self):
        self.c = TnfsClient("127.0.0.1", self.srv.port, timeout=2.0)
        self.assertEqual(self.c.mount("tnfsd://127.0.0.1", "/"), self.srv.session)

    def tearDown(self):
        try:
            self.c.umount()
        except Exception:
            pass
        self.c.close()

    def test_open_read_seek_tell(self):
        with self.c.open("/HELLO.TXT") as f:
            self.assertEqual(f.read_all(), b"Hello, TNFS!\n")
            self.assertEqual(f.tell(), 13)
            self.assertEqual(f.seek(0), 0)
            self.assertEqual(f.read(5), b"Hello")
            self.assertEqual(f.seek(-2, m.SEEK_END), 11)
            self.assertEqual(f.read_all(), b"!\n")

    def test_empty_file(self):
        with self.c.open("/EMPTY") as f:
            self.assertEqual(f.read_all(), b"")

    def test_open_missing(self):
        with self.assertRaises(m.TnfsError) as cm:
            self.c.open("/NOPE")
        self.assertEqual(cm.exception.code, m.ERR_NOENT)

    def test_write_create_readback(self):
        with self.c.open("/NEW.TXT", m.MODE_WRITE | m.MODE_CREATE) as f:
            self.assertEqual(f.write(b"abc"), 3)
            f.seek(0)
            self.assertEqual(f.write(b"X"), 1)
        with self.c.open("/NEW.TXT") as f:
            self.assertEqual(f.read_all(), b"Xbc")

    def test_closed_file_rejected(self):
        f = self.c.open("/HELLO.TXT")
        f.close()
        with self.assertRaises(m.TnfsError):
            f.read(1)

    def test_listdir_and_stat(self):
        entries = self.c.listdir("/")
        names = {n: (t, s) for n, t, s in entries}
        self.assertEqual(names["HELLO.TXT"], (m.TYPE_FILE, 13))
        self.assertEqual(names["SUB"], (m.TYPE_DIR, 0))
        st = self.c.stat("/HELLO.TXT")
        self.assertEqual(st, {"mode": 0, "size": 13, "is_dir": False})
        self.assertTrue(self.c.stat("/SUB")["is_dir"])
        with self.assertRaises(m.TnfsError):
            self.c.listdir("/NOPE")

    def test_seq_wraps(self):
        self.c.seq = 255
        with self.c.open("/EMPTY") as f:
            self.assertEqual(f.read_all(), b"")
        self.assertEqual(self.c.seq, 2)  # open=255, read=0, close=1

    def test_malformed_reply_fails_closed(self):
        self.srv.malformed = True
        try:
            with self.assertRaises(m.CodecError):
                self.c.open("/HELLO.TXT")
        finally:
            self.srv.malformed = False

    def test_no_session_rejected(self):
        c2 = TnfsClient("127.0.0.1", self.srv.port, timeout=1.0)
        try:
            with self.assertRaises(m.TnfsError):
                c2.open("/HELLO.TXT")
        finally:
            c2.close()

    def test_retry_after_dropped_response(self):
        c = TnfsClient("127.0.0.1", self.srv.port, timeout=0.3, retries=3)
        try:
            self.assertEqual(c.mount("tnfsd://127.0.0.1", "/"), self.srv.session)
            self.srv.drop_responses = 2  # lose the next 2 replies outright
            with c.open("/HELLO.TXT") as f:
                self.assertEqual(f.read_all(), b"Hello, TNFS!\n")
        finally:
            c.close()

    def test_retries_exhausted_raise_network_error(self):
        c = TnfsClient("127.0.0.1", self.srv.port, timeout=0.2, retries=2)
        try:
            c.mount("tnfsd://127.0.0.1", "/")
            self.srv.drop_responses = 99
            with self.assertRaises(m.TnfsNetworkError):
                c.stat("/HELLO.TXT")
        finally:
            self.srv.drop_responses = 0
            c.close()

    def test_stale_seq_packet_ignored(self):
        self.srv.stale_first = True
        with self.c.open("/HELLO.TXT") as f:
            self.assertEqual(f.read_all(), b"Hello, TNFS!\n")

    def test_write_resend_not_double_applied(self):
        c = TnfsClient("127.0.0.1", self.srv.port, timeout=0.3, retries=3)
        try:
            c.mount("tnfsd://127.0.0.1", "/")
            with c.open("/DROP.TXT", m.MODE_WRITE | m.MODE_CREATE) as f:
                self.srv.drop_responses = 1  # lose the WRITE reply once
                self.assertEqual(f.write(b"once"), 4)
            with c.open("/DROP.TXT") as f:
                self.assertEqual(f.read_all(), b"once")  # not b"onceonce"
        finally:
            c.close()

    def test_oversize_write_read_rejected_locally(self):
        # A2-2142 gap: WRITE/READ larger than MAX_PACKET must fail closed
        # locally instead of silently truncating at the recv buffer.
        with self.c.open("/BIG.BIN", m.MODE_WRITE | m.MODE_CREATE) as f:
            with self.assertRaises(m.CodecError):
                f.write(b"x" * (m.MAX_PACKET + 1))
            with self.assertRaises(m.CodecError):
                f.read(m.MAX_PACKET)  # response would exceed MAX_PACKET
        with self.c.open("/BIG.BIN") as f:
            self.assertEqual(f.read_all(), b"")  # nothing was sent/written

    def test_readdir_all_paginates(self):
        for i in range(5):
            self.srv.files[f"/SUB/F{i}.TXT"] = bytearray(b"x")
        try:
            names = [n for n, _t, _s in self.c.listdir("/SUB", count=2)]
            self.assertEqual(names, [f"F{i}.TXT" for i in range(5)])
            with self.c.opendir("/SUB") as d:
                self.assertEqual(len(d.readdir_all(count=2)), 5)
                with self.assertRaises(m.CodecError):
                    d.readdir_all(count=0)
        finally:
            for i in range(5):
                self.srv.files.pop(f"/SUB/F{i}.TXT", None)

    def test_client_context_manager_closes(self):
        with TnfsClient("127.0.0.1", self.srv.port, timeout=1.0) as c:
            c.mount("tnfsd://127.0.0.1", "/")
        c.close()  # idempotent second close must not raise

    def test_opendir_handle_and_closed_dir(self):
        with self.c.opendir("/") as d:
            names = {n for n, _t, _s in d.readdir()}
            self.assertIn("HELLO.TXT", names)
        with self.assertRaises(m.TnfsError) as cm:
            d.readdir()
        self.assertEqual(cm.exception.code, m.ERR_BADF)

    def test_error_code_names(self):
        with self.assertRaises(m.TnfsError) as cm:
            self.c.stat("/NOPE")
        self.assertEqual(cm.exception.code, m.ERR_NOENT)
        self.assertIn("noent", str(cm.exception))

    def test_cli_ls_cat_stat(self):
        tool = os.path.join(os.path.dirname(__file__), "a2tnfs.py")
        base = [sys.executable, tool, "--host", "127.0.0.1", "--port", str(self.srv.port)]
        r = subprocess.run(base + ["ls", "/"], capture_output=True, text=True, timeout=10)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("HELLO.TXT", r.stdout)
        r = subprocess.run(base + ["cat", "/HELLO.TXT"], capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, b"Hello, TNFS!\n")
        r = subprocess.run(base + ["stat", "/NOPE"], capture_output=True, text=True, timeout=10)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        # put: stdin and local-file forms, then cat the bytes back
        r = subprocess.run(base + ["put", "-", "/PUT.TXT"], input=b"via-stdin",
                           capture_output=True, timeout=10)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = subprocess.run(base + ["cat", "/PUT.TXT"], capture_output=True, timeout=10)
        self.assertEqual(r.stdout, b"via-stdin")
        import tempfile
        with tempfile.NamedTemporaryFile(delete=False) as tf:
            tf.write(b"via-file\x00\xff")
            local = tf.name
        try:
            r = subprocess.run(base + ["put", local, "/PUT2.BIN"], capture_output=True, timeout=10)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run(base + ["cat", "/PUT2.BIN"], capture_output=True, timeout=10)
            self.assertEqual(r.stdout, b"via-file\x00\xff")
        finally:
            os.unlink(local)


if __name__ == "__main__":
    unittest.main(verbosity=2)
