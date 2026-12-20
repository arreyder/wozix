#!/usr/bin/env python3
"""A2PXE HOST tests: ROM assembly/bytes + CRC golden + real pty handshake."""
import importlib.util
import sys
import os
import pty
import select
import shutil
import termios
import threading
import time
import tty
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.environ.get("A2LAB_ROOT", os.path.dirname(HERE))
ROM = os.path.join(ROOT, "apps", "a2pxe", "a2pxe_rom.bin")


def _ca65():
    """Locate the ca65 assembler: explicit CC65_BIN wins, then the repo's
    own toolchain checkout, then PATH. Returns None when unavailable."""
    explicit = os.environ.get("CC65_BIN")
    if explicit and os.path.isfile(explicit) and os.access(explicit, os.X_OK):
        return explicit
    repo = os.path.join(ROOT, "toolchains", ".install", "cc65", "bin", "ca65")
    if os.path.isfile(repo) and os.access(repo, os.X_OK):
        return repo
    return shutil.which("ca65")

spec = importlib.util.spec_from_file_location("a2pxe_serve", os.path.join(HERE, "a2pxe-serve.py"))
a2pxe = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = a2pxe
spec.loader.exec_module(a2pxe)


class TestRom(unittest.TestCase):
    def test_exactly_2048_bytes_and_signature(self):
        with open(ROM, "rb") as f:
            b = f.read()
        self.assertEqual(len(b), 2048)
        # Apple II autostart signature at the slot page $Cn01/$Cn03/$Cn05/$Cn07
        self.assertEqual([b[0x701], b[0x703], b[0x705], b[0x707]], [0x20, 0x00, 0x03, 0x3C])
        self.assertEqual(b[0x700:0x702], bytes([0xA2, 0x20]))    # $Cn00: LDX #$20 (signature stub)
        self.assertEqual(b[0x7FF], 0x00)                              # $CnFF clean
        self.assertIn(b"A2PXE1", b)

    def test_slot_page_stub_bytes(self):
        with open(ROM, "rb") as f:
            b = f.read()
        # $Cn00..$Cn07: executable signature (LDX #$20 / LDY #$00 / LDX #$03 / LDX #$00)
        self.assertEqual(b[0x700:0x708], bytes([0xA2, 0x20, 0xA0, 0x00, 0xA2, 0x03, 0xA2, 0x3C]))
        self.assertEqual(b[0x708:0x70B], bytes([0x2C, 0xFF, 0xCF]))   # BIT $CFFF
        self.assertEqual(b[0x70B:0x70E], bytes([0x20, 0x58, 0xFF]))   # JSR $FF58
        self.assertEqual(b[0x70E], 0xBA)                              # TSX
        self.assertEqual(b[0x70F:0x712], bytes([0xBD, 0x00, 0x01]))   # LDA $0100,X
        self.assertEqual(b[0x712:0x716], bytes([0x0A, 0x0A, 0x0A, 0x0A]))  # 4x ASL A
        self.assertEqual(b[0x718:0x71B], bytes([0x4C, 0x20, 0xC8]))   # JMP $C820

    def test_txbyte_delay_and_exit_trampoline(self):
        with open(ROM, "rb") as f:
            b = f.read()
        self.assertIn(bytes([0xA0, 0x03, 0xA2, 0x56, 0xCA, 0xD0, 0xFD, 0x88, 0xD0, 0xF8]), b)
        armed = [0xC800 + i for i in range(0, 0x700 - 2) if b[i:i + 3] == bytes([0x2C, 0xFF, 0xCF])]
        self.assertEqual(armed, [])
        self.assertEqual(b[0x708:0x70B], bytes([0x2C, 0xFF, 0xCF]))
        self.assertEqual(b.count(bytes([0x4C, 0x12, 0x00])), 2)
        self.assertIn(bytes([0x8D, 0xF2, 0x03, 0xA9, 0xE0, 0x8D, 0xF3, 0x03]), b)
        self.assertIn(bytes([0xA9, 0x45, 0x8D, 0xF4, 0x03]), b)  # PWREDUP = $E0 ^ $A5 = $45

    def test_reassembles_clean(self):
        import subprocess
        import tempfile
        ca65 = _ca65()
        if ca65 is None:
            self.skipTest("no ca65 (set CC65_BIN or install the cc65 toolchain)")
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "a2pxe-t.o")
            r = subprocess.run([ca65, "--cpu", "6502", "-o", out,
                                os.path.join(ROOT, "apps", "a2pxe", "a2pxe_rom.s")],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


class TestCrc(unittest.TestCase):
    def test_ccitt_golden_vector(self):
        # CRC-16/CCITT-FALSE("123456789") == 0x29B1
        self.assertEqual(a2pxe.crc16_ccitt(b"123456789"), 0x29B1)
        self.assertEqual(a2pxe.crc16_ccitt(b""), 0xFFFF)

    def test_frame_roundtrip(self):
        payload = bytes(range(64))
        f = a2pxe.frame(payload, 0x2000, 0x2000)
        self.assertEqual(f[:4], b"PX01")
        self.assertEqual(a2pxe.parse_frame(f), (0x2000, 0x2000, payload))

    def test_corrupt_crc_rejected(self):
        f = bytearray(a2pxe.frame(b"hello", 0x0300, 0x0300))
        f[10] ^= 0xFF  # corrupt a payload byte, CRC no longer matches
        with self.assertRaises(ValueError):
            a2pxe.parse_frame(bytes(f))


def _drive_pty(payload, rom_action, responder_timeout):
    master, slave = pty.openpty()
    tty.setraw(master)
    tty.setraw(slave)   # no echo: the slave must not echo our frame back to master
    result = {}

    def rd(n):
        r, _, _ = select.select([master], [], [], 0.1)
        return os.read(master, n) if r else b""

    def responder():
        result["rc"] = a2pxe.respond(rd, lambda d: os.write(master, d),
                                     payload, 0x2000, 0x2000, responder_timeout)

    t = threading.Thread(target=responder, daemon=True)
    t.start()
    got = None
    if rom_action != "none":
        os.write(slave, a2pxe.PING)
        data = b""
        deadline = time.time() + 3
        while time.time() < deadline:
            r, _, _ = select.select([slave], [], [], 0.5)
            if r:
                d = os.read(slave, 4096)
                data += d
                try:
                    got = a2pxe.parse_frame(data)
                    break
                except ValueError:
                    continue
        if rom_action == "ok" and got is not None:
            os.write(slave, a2pxe.OK)
        else:
            os.write(slave, a2pxe.ERR)
    t.join(timeout=6)
    os.close(slave)
    os.close(master)
    return result.get("rc"), got


class TestPtyHandshake(unittest.TestCase):
    def test_happy_path_delivers_and_oks(self):
        payload = bytes((i * 7) & 0xFF for i in range(200))
        rc, got = _drive_pty(payload, "ok", 3.0)
        self.assertEqual(rc, "ok")
        self.assertIsNotNone(got)
        self.assertEqual(got[2], payload)

    def test_corrupted_frame_gets_err(self):
        rc, _ = _drive_pty(b"payload", "corrupt", 3.0)
        self.assertEqual(rc, "err")

    def test_multipage_starfield_sized_payload(self):
        # 1,714 B (starfield.bin size) at $4000 spans multiple 256-byte pages.
        payload = bytes((i * 5 + 3) & 0xFF for i in range(1714))
        master, slave = pty.openpty()
        tty.setraw(master)
        tty.setraw(slave)
        result = {}

        def rd(n):
            r, _, _ = select.select([master], [], [], 0.1)
            return os.read(master, n) if r else b""

        t = threading.Thread(target=lambda: result.__setitem__("rc", a2pxe.respond(
            rd, lambda d: os.write(master, d), payload, 0x4000, 0x4000, 4.0)), daemon=True)
        t.start()
        os.write(slave, a2pxe.PING)
        data = b""
        got = None
        deadline = time.time() + 4
        while time.time() < deadline:
            r, _, _ = select.select([slave], [], [], 0.5)
            if r:
                data += os.read(slave, 8192)
                try:
                    got = a2pxe.parse_frame(data)
                    break
                except ValueError:
                    continue
        if got is not None:
            os.write(slave, a2pxe.OK)
        t.join(timeout=8)
        os.close(slave); os.close(master)
        self.assertEqual(result.get("rc"), "ok")
        self.assertIsNotNone(got)
        self.assertEqual(got[0], 0x4000)
        self.assertEqual(len(got[2]), 1714)
        self.assertEqual(got[2], payload)

    def test_timeout_without_ping(self):
        rc, _ = _drive_pty(b"payload", "none", 0.4)
        self.assertEqual(rc, "timeout")


if __name__ == "__main__":
    unittest.main(verbosity=2)
