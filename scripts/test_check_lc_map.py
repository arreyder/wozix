"""Check the direct LC staging audit without compiling a kernel."""
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

CHECKER = Path(__file__).with_name("check-lc-map.py").resolve()


class StagedCopyinTest(unittest.TestCase):
    def check(self, extension_offset, *, change_packaged_byte=False):
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp)
            core = bytes([0x60]) * 0xAC
            bulk = bytes([0x60])
            page = bytearray(512)
            page[:len(core)] = core
            page[0x100] = bulk[0]
            page[extension_offset:extension_offset + 19] = bytes([0xEA]) * 19
            (obj / "copyin.lc").write_bytes(core)
            (obj / "bulkio.lc").write_bytes(bulk)
            (obj / "copyin.page").write_bytes(page)

            header = bytearray(512)
            header[:6] = b"A2K1\x01\x01"
            struct.pack_into("<BBHH", header, 16, 0, 0, 0x0A00, len(page))
            if change_packaged_byte:
                page[0xBF] = 0xEA
            (obj / "maux.a2k").write_bytes(header + page)
            return subprocess.run(
                [sys.executable, "-I", "-B", CHECKER, "--obj-dir", obj],
                capture_output=True, text=True, check=False,
            )

    def test_extension_can_fill_copyin_tail(self):
        result = self.check(0xAD)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("tail uses 20 of 20 bytes", result.stdout)

    def test_extension_one_byte_into_socket_abi_fails(self):
        result = self.check(0xAE)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("encroach on the socket ABI at $E0C0", result.stdout)

    def test_packaged_bytes_must_match_staging(self):
        result = self.check(0xAC, change_packaged_byte=True)
        self.assertEqual(result.returncode, 1, result.stdout + result.stderr)
        self.assertIn("A2K1 LC staging bytes disagree", result.stdout)


if __name__ == "__main__":
    unittest.main()
