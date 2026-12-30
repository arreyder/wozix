"""Synthetic emitted bytes with the same metadata schemas as the HOST gate."""

import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest


CHECKER = Path(__file__).with_name("check-65c02-code.py").resolve()


class CodeGateTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def check(self, spec, want=None, *, strict=True):
        manifest = self.root / "input.json"
        manifest.write_text(json.dumps([spec]))
        command = [sys.executable, "-I", "-B", str(CHECKER), str(manifest), "--root", str(self.root)]
        if strict:
            command.append("--strict-advisories")
        result = subprocess.run(command, text=True, capture_output=True, check=False)
        output = result.stdout + result.stderr
        if want and strict:
            self.assertEqual(result.returncode, 1, output)
            self.assertIn(f"FAIL fixture [{want}]", output)
        else:
            self.assertEqual(result.returncode, 0, output)
            self.assertIn("65C02 code gate: PASS", output)
            if want:
                self.assertIn(f"WARN fixture [{want}]", output)
            else:
                self.assertIn("0 failures, 0 warnings", output)
        return output

    def merlin(self, regions):
        listing = []
        binaries = []
        lineno = 0
        for region, start, rows in regions:
            origin = start
            binary = bytearray()
            for label, code, kind in rows:
                raw = bytes.fromhex(code)
                lineno += 1
                listing.append(f"{lineno} | 1 test.s {lineno} | {kind} | 11 |   | {len(raw)} "
                               f"| 00/{start:04X} : {raw.hex(' ')} | {label:16s} instruction")
                binary.extend(raw)
                start += len(raw)
            path = self.root / region
            path.write_bytes(binary)
            binaries.append([region, region, hex(origin)])
        (self.root / "rows.lst").write_text("\n".join(listing))
        return {"name": "fixture", "format": "merlin", "listing": "rows.lst", "binaries": binaries}

    def test_strict_opcode_and_data_separation(self):
        rows = [("ENTRY", "07 40", "Code"), ("", "0f 40 00", "Code"),
                ("", "cb", "Code"), ("", "db", "Code"), ("TABLE", "03 02", "Data")]
        spec = self.merlin([("Main", 0x2000, rows)])
        self.check(spec)
        # Mutate emitted code while leaving the listing untouched.
        path = self.root / "Main"
        path.write_bytes(b"\x03" + path.read_bytes()[1:])
        self.check(spec, "opcode")
        path.write_bytes(b"\x44" + path.read_bytes()[1:])
        self.check(spec, "opcode")

    def test_backward_branch_page_and_advisory_tier(self):
        rows = [("HOT", "ea", "Code"), ("", "d0 fd", "Code"), ("", "60", "Code")]
        # At $20fc, next PC is $20ff. Moving by a byte pushes only next PC
        # across a page. Using the branch instruction PC would miss it.
        self.check(self.merlin([("Main", 0x20fc, rows)]) | {"hot": ["HOT"]})
        spec = self.merlin([("Main", 0x20fd, rows)]) | {"hot": ["HOT"]}
        self.check(spec, "page")
        self.check(spec, "page", strict=False)

    def test_index_inside_and_outside_sized_object(self):
        rows = [("ENTRY", "a2 03", "Code"), ("", "bd 06 20", "Code"),
                ("", "60", "Code"), ("OBJECT", "00 00 00 00", "Data"),
                ("NEXT", "00", "Data")]
        self.check(self.merlin([("Main", 0x2000, rows)]) | {"index_objects": ["OBJECT"]})
        rows[0] = ("ENTRY", "a2 04", "Code")
        self.check(self.merlin([("Main", 0x2000, rows)]) | {"index_objects": ["OBJECT"]}, "index")

    def test_zero_page_index_wrap(self):
        rows = [("ENTRY", "a0 01", "Code"), ("", "b6 fe", "Code"), ("", "60", "Code")]
        self.check(self.merlin([("Main", 0x2000, rows)]))
        rows[0] = ("ENTRY", "a0 02", "Code")
        self.check(self.merlin([("Main", 0x2000, rows)]), "index")

    def test_transitive_irq_call_and_resident_trampoline(self):
        main = [("IRQ", "20 04 20", "Code"), ("", "40", "Code"),
                ("SERVICE", "20 08 20", "Code"), ("", "60", "Code"), ("TAIL", "60", "Code")]
        banks = [("BANK", 0xe000, [("BANK_FUNC", "60", "Code")])]
        policy = {"irq": ["IRQ"], "resident": ["Main"]}
        self.check(self.merlin([("Main", 0x2000, main), *banks]) | policy)
        main[2] = ("SERVICE", "4c 00 e0", "Code")
        spec = self.merlin([("Main", 0x2000, main), *banks]) | policy
        self.check(spec, "irq")
        self.check(spec | {"trampolines": {"SERVICE": "BANK_FUNC"}})

    def test_irq_walk_uses_live_lc_code_at_cutover_address(self):
        main = [("IRQ", "4c 00 e1", "Code")]
        cutover = [("CUTOVER", "4c 00 e2", "Code")]
        spec = self.merlin([("Main", 0x2000, main), ("CSEG", 0xe100, cutover)])
        binary = self.root / "lc.bin"
        binary.write_bytes(bytes.fromhex("40"))
        (self.root / "lc.dbg").write_text(
            'seg\tid=0,name="CODE",start=0xe100,size=1,ooffs=0\n'
            'span\tid=0,seg=0,start=0,size=1\n')
        spec |= {
            "irq": ["IRQ"], "resident": ["Main", "bulk"],
            "banked_ranges": [["0xe200", "0xff00"]],
            "ld65_extensions": [
                {"name": "bulk", "format": "ld65", "binary": "lc.bin", "debug": "lc.dbg"}
            ],
        }
        self.check(spec)
        binary.write_bytes(bytes.fromhex("4c 00 e2"))
        (self.root / "lc.dbg").write_text(
            'seg\tid=0,name="CODE",start=0xe100,size=3,ooffs=0\n'
            'span\tid=0,seg=0,start=0,size=3\n')
        self.check(spec, "irq")

    def test_ld65_data_span_and_unreferenced_static_function_and_data(self):
        # RODATA begins within a containing ca65 macro/proc span.
        (self.root / "cc.bin").write_bytes(b"\xad\x05\x20\x60\x03\x02\x60")
        debug = [
            'seg id=0,name="CODE",start=0x2000,size=7,ooffs=0',
            'span id=0,seg=0,start=0,size=7',
            'span id=1,seg=0,start=4,size=2,type=0',
            'sym id=0,name="entry",type=lab,seg=0,val=0x2000,size=4',
            'sym id=1,name="live",type=lab,seg=0,val=0x2005,size=1',
            'sym id=2,name="unused",type=lab,seg=0,val=0x2004,size=1',
            'sym id=3,name="unused_code",type=lab,seg=0,val=0x2006,size=1',
            'csym id=0,sc=static,sym=2', 'csym id=1,sc=static,sym=3',
        ]
        (self.root / "cc.dbg").write_text("\n".join(row.replace(" ", "\t", 1) for row in debug))
        spec = {"name": "fixture", "format": "ld65", "binary": "cc.bin", "debug": "cc.dbg"}
        output = self.check(spec, "dead")
        self.assertIn("unused at 2004", output)
        self.assertIn("unused_code at 2006", output)
        self.assertNotIn("live at", output)
        self.check(spec | {"keep": ["unused", "unused_code"]})

    def test_elf_overlay_and_helper_pull_in(self):
        # ELF32-MOS code has a virtual address of $d000 but loads at $0801.
        # The leading raw byte is padding and deliberately a reserved opcode.
        code = bytes.fromhex("20 03 d0 60")
        header = b"\x7fELF\x01\x01\x01" + bytes(9)
        header += struct.pack("<HHIIIIIHHHHHH", 2, 0x1966, 1, 0xd000, 52, 88, 0,
                              52, 32, 1, 40, 4, 0)
        program = struct.pack("<8I", 1, 84, 0xd000, 0x0801, len(code), len(code), 5, 1)
        strings = b"\0__udivsi3\0"
        symbols = bytes(16) + struct.pack("<IIIBBH", 1, 0xd003, 1, 0x12, 0, 1)
        sections = bytes(40) + struct.pack("<10I", 0, 1, 6, 0xd000, 84, len(code), 0, 0, 1, 0)
        sections += struct.pack("<10I", 0, 2, 0, 0, 248, len(symbols), 3, 1, 4, 16)
        sections += struct.pack("<10I", 0, 3, 0, 0, 248 + len(symbols), len(strings), 0, 0, 1, 0)
        (self.root / "overlay.elf").write_bytes(header + program + code + sections + symbols + strings)
        binary = self.root / "overlay.bin"
        binary.write_bytes(b"\x03" + code)
        spec = {"name": "fixture", "format": "elf", "binary": binary.name,
                "elf": "overlay.elf", "origin": "0x800"}
        self.check(spec, "helper")
        spec["expected_helpers"] = ["__udivsi3"]
        self.check(spec)
        binary.write_bytes(b"\x03\x03" + code[1:])
        self.check(spec, "opcode")

    def test_irq_vector_store_from_emitted_bytes(self):
        main = [("IRQ", "6c 0e 20", "Code"), ("INSTALL", "a9 0d", "Code"),
                ("", "8d 0e 20", "Code"), ("", "a9 20", "Code"),
                ("", "8d 0f 20", "Code"), ("ISR", "40", "Code"), ("VECTOR", "0d 20", "Data")]
        banks = [("BANK", 0xe000, [("BANK_FUNC", "60", "Code")])]
        policy = {"irq": ["IRQ"], "resident": ["Main"], "vectors": {"VECTOR": ["ISR"]}}
        self.check(self.merlin([("Main", 0x2000, main), *banks]) | policy)
        main[1] = ("INSTALL", "a9 00", "Code")
        main[3] = ("", "a9 e0", "Code")
        self.check(self.merlin([("Main", 0x2000, main), *banks]) | policy, "irq")

    def test_poll_narrowing_self_test(self):
        # A2-1553: the 16-bit poll() timeout guard must flag the old
        # mshwrap pattern, pass the clamped pattern, and stay clean on
        # the live tree (repo root, not this fixture's temp root).
        repo = Path(__file__).resolve().parent.parent
        result = subprocess.run(
            [sys.executable, "-I", "-B", str(CHECKER), "--self-test", "--root", str(repo)],
            text=True, capture_output=True, check=False)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, 0, output)
        self.assertIn("poll-narrowing self-test: PASS", output)

    def test_unreviewed_external_irq_target_fails(self):
        spec = self.merlin([("Main", 0x2000, [("IRQ", "4c 00 bf", "Code")])])
        spec |= {"irq": ["IRQ"], "resident": ["Main"]}
        self.check(spec, "irq")
        self.check(spec | {"irq_external": {"0xbf00": "fixture firmware entry"}})


if __name__ == "__main__":
    unittest.main()
