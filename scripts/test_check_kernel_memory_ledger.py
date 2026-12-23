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
        direct = ROOT / 'build/direct'
        direct_base = (
            direct / 'maux/build/MAUXPLAY.SYSTEM',
            direct / 'maux/build/MAUXPLAY.SYSTEM_Output.txt',
            direct / 'obj/maux.a2k',
            direct / 'obj/b59.map',
        )
        direct_tmpfs = (
            direct / 'obj/b58.map',
            direct / 'obj/b58.bin',
            direct / 'obj/copyin.lc',
            direct / 'obj/copyin.page',
            direct / 'obj/bulkio.lc',
            direct / 'obj/p1code.bin',
        )
        legacy = (
            ROOT / 'build/maux-vfs/vfsmaux.map',
            ROOT / 'third_party/src/maux-patched/build/MAUXPLAY.SYSTEM',
            ROOT / 'third_party/src/maux-patched/build/MAUXPLAY.SYSTEM_Output.txt',
            ROOT / 'third_party/src/maux-patched/build/play.po',
        )
        if not any(p.exists() for p in direct_base + direct_tmpfs):
            self.skipTest('built direct artifacts are not present (run '
                          'scripts/build-direct-minix-image.sh --tmpfs)')
        if any(p.exists() for p in direct_base) and not all(
                p.is_file() for p in direct_tmpfs):
            self.skipTest(
                'plain (non --tmpfs) direct build has no b58/tmpfs artifacts; '
                'ledger covers the --tmpfs variant only')
        missing_direct = [str(p.relative_to(ROOT))
                          for p in direct_base + direct_tmpfs if not p.is_file()]
        if missing_direct:
            self.fail('incomplete --tmpfs direct artifacts: %s'
                      % ', '.join(missing_direct))
        missing_legacy = [str(p.relative_to(ROOT))
                          for p in legacy if not p.is_file()]
        if missing_legacy:
            self.skipTest('legacy hosted artifacts/maux-vfs glue not present '
                          '(build scripts/build-maux-vfs.sh GLUE_ONLY=1): %s'
                          % ', '.join(missing_legacy))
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
            self.assertEqual(ledger['profiles']['direct_boot']['variant'],
                             'direct-minix --tmpfs card')
            self.assertEqual(ledger['profiles']['legacy_prodos']['variant'],
                             'legacy ProDOS play.po (hosted VFS glue)')
            for key in ('direct_boot', 'legacy_prodos'):
                names = {r['region'] for r in ledger['profiles'][key]['regions']}
                for name in REQUIRED:
                    self.assertIn(name, names, (key, name))
                for r in ledger['profiles'][key]['regions']:
                    for field in ('window_bytes', 'resident_bytes',
                                  'padding_bytes', 'runtime_reserved_bytes',
                                  'reclaimable_bytes', 'protected_headroom_bytes',
                                  'floor_bytes'):
                        self.assertGreaterEqual(r[field], 0,
                                                (key, r['region'], field))
                    if r['status'] != 'absent':
                        self.assertEqual(
                            r['resident_bytes'] + r['padding_bytes'] +
                            r['runtime_reserved_bytes'] + r['reclaimable_bytes'] +
                            r['protected_headroom_bytes'],
                            r['window_bytes'], (key, r['region']))
            d = {r['region']: r for r in ledger['profiles']['direct_boot']['regions']}
            l = {r['region']: r for r in ledger['profiles']['legacy_prodos']['regions']}
            self.assertEqual(d['flat $2000..PT_HOLD']['floor_bytes'], 512)
            self.assertEqual(d['LSEG2']['status'], 'present')
            self.assertEqual(d['CSEG']['status'], 'artifact_only')
            self.assertEqual(d['COPYIN_LC']['resident_bytes'],
                             (direct / 'obj/copyin.lc').stat().st_size)
            self.assertEqual(d['COPYIN_LC']['padding_bytes'],
                             192 - d['COPYIN_LC']['resident_bytes'])
            self.assertEqual(d['COPYIN_LC']['runtime_reserved_bytes'], 64)
            self.assertEqual(l['LSEG2']['status'], 'absent')
            self.assertEqual(l['CSEG']['status'], 'present')
            self.assertEqual(l['CSEG']['window_bytes'], 7936)
            self.assertEqual(l['flat $2000..PT_HOLD']['floor_bytes'], 0)
            md = mp.read_text(encoding='utf-8')
            self.assertIn('Direct-Boot Wozix', md)
            self.assertIn('Legacy ProDOS play.po', md)
            self.assertIn('Variant: direct-minix --tmpfs card', md)
            self.assertIn('VFS Main-RAM reservations', md)


if __name__ == '__main__':
    unittest.main(verbosity=2)
