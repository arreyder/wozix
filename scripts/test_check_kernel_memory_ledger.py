#!/usr/bin/env python3
"""Unit and real-artifact checks for scripts/check-kernel-memory-ledger.py."""
import json
import pathlib
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
TOOL = ROOT / 'scripts' / 'check-kernel-memory-ledger.py'
SCHEMA = 'a2-kernel-memory-ledger-v1'
REQUIRED = (
    'flat $2000..PT_HOLD', 'CSEG', 'KSEG', 'LSEG', 'LSEG2', 'COPYIN_LC',
    'LC Driver Arena $E200-$FEFF', 'Bank 59 b59.bin', 'Bank 58 tmpfs',
    'direct.res', 'direct.init', 'VFS Main-RAM reservations',
)


class KernelMemoryLedgerTests(unittest.TestCase):
    def test_self_test_fixture(self):
        cp = subprocess.run([sys.executable, '-I', '-B', str(TOOL), '--self-test'],
                            capture_output=True, text=True, cwd=str(ROOT))
        self.assertEqual(cp.returncode, 0, cp.stdout + cp.stderr)
        self.assertIn('self-test PASS', cp.stdout)

    def test_real_artifacts_if_built(self):
        needed = (
            ROOT / 'build/direct/maux/build/MAUXPLAY.SYSTEM',
            ROOT / 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt',
            ROOT / 'build/direct/obj/maux.a2k',
            ROOT / 'build/direct/obj/b59.map',
            ROOT / 'build/maux-vfs/vfsmaux.map',
            ROOT / 'third_party/src/maux-patched/build/MAUXPLAY.SYSTEM',
            ROOT / 'third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt',
            ROOT / 'third_party/src/maux-patched/build/play.po',
        )
        if not all(p.is_file() for p in needed):
            self.skipTest('built direct/legacy artifacts are not present')
        with tempfile.TemporaryDirectory(prefix='a2-kml-test-') as td:
            jp = pathlib.Path(td) / 'ledger.json'
            mp = pathlib.Path(td) / 'ledger.md'
            cp = subprocess.run(
                [sys.executable, '-I', '-B', str(TOOL), '--root', str(ROOT),
                 '--json', str(jp), '--markdown', str(mp)],
                capture_output=True, text=True, cwd=str(ROOT))
            self.assertEqual(cp.returncode, 0, cp.stdout + cp.stderr)
            ledger = json.loads(jp.read_text(encoding='utf-8'))
            self.assertEqual(ledger['schema'], SCHEMA)
            self.assertEqual(list(ledger['profiles']),
                             ['direct_boot', 'legacy_prodos'])
            for key in ('direct_boot', 'legacy_prodos'):
                names = {r['region'] for r in ledger['profiles'][key]['regions']}
                for name in REQUIRED:
                    self.assertIn(name, names, (key, name))
                for r in ledger['profiles'][key]['regions']:
                    for field in ('resident_bytes', 'padding_bytes',
                                  'reclaimable_bytes', 'protected_headroom_bytes',
                                  'floor_bytes'):
                        self.assertGreaterEqual(r[field], 0,
                                                (key, r['region'], field))
            d = {r['region']: r for r in ledger['profiles']['direct_boot']['regions']}
            l = {r['region']: r for r in ledger['profiles']['legacy_prodos']['regions']}
            self.assertEqual(d['flat $2000..PT_HOLD']['floor_bytes'], 512)
            self.assertEqual(d['LSEG2']['status'], 'present')
            self.assertEqual(d['CSEG']['status'], 'artifact_only')
            self.assertEqual(l['LSEG2']['status'], 'absent')
            self.assertEqual(l['CSEG']['status'], 'present')
            self.assertEqual(l['CSEG']['window_bytes'], 7936)
            self.assertEqual(l['flat $2000..PT_HOLD']['floor_bytes'], 0)
            md = mp.read_text(encoding='utf-8')
            self.assertIn('Direct-Boot Wozix', md)
            self.assertIn('Legacy ProDOS play.po', md)
            self.assertIn('VFS Main-RAM reservations', md)


if __name__ == '__main__':
    unittest.main(verbosity=2)
