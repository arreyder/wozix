#!/usr/bin/env python3
"""A2-743: host unit tests for scripts/check-m7-phase5-run.py.

Builds synthetic RUN_DIRs (transcript.txt + disk.hdv with a tiny real
Minix image at card block 65536) and asserts PASS/FAIL per case. The
host a2minix cannot create hardlinks, so the all-pass fixture uses a
stub a2minix that delegates cat/ls/fsck to the real binary and fakes
only `stat` (one shared inode, links=2 for /P5B + /P5C). Every other
case runs the real a2minix end to end.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
import importlib.util as _ilu
_spec = _ilu.spec_from_file_location(
    'check_m7_phase5_run',
    os.path.join(REPO, 'scripts', 'check-m7-phase5-run.py'))
chkmod = _ilu.module_from_spec(_spec)
sys.modules[_spec.name] = chkmod
_spec.loader.exec_module(chkmod)

os.environ.setdefault('GOFLAGS', '-buildvcs=false')
os.environ.setdefault('GOCACHE', os.path.join(REPO, 'build', 'gocache'))

CHECKER = os.path.join(REPO, 'scripts', 'check-m7-phase5-run.py')
TAGS = chkmod.REQUIRED


def guest_raw(text):
    """Guest console encoding of an echo line: high-bit ASCII, CR end."""
    return bytes(c | 0x80 for c in (text + '\r').encode())


def good_transcript(selfmake=True):
    lines = ['P5_%s=PASS' % t for t in TAGS]
    lines.append('P5_C_SELFMAKE=PASS' if selfmake else 'P5_C_SELFMAKE_SKIP=PASS')
    lines.append('=== P5-DONE ok=99 fail=0 ===')
    return '\n'.join('row filler %s filler\n' % ln for ln in lines) + '\n'


STUB = '''#!/usr/bin/env python3
import os, subprocess, sys
real = os.environ['REAL_A2MINIX']
stubdir = os.environ['STUB_DIR']
cmd = sys.argv[1]
if cmd == 'stat':
    base = os.path.basename(sys.argv[3]).lstrip('/')
    p = os.path.join(stubdir, 'stat_' + base + '.txt')
    sys.stdout.write(open(p).read())
    sys.exit(0)
os.execvp(real, [real] + sys.argv[1:])
'''


class Phase5RunTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix='p5check-test-')
        cls.a2minix = os.path.join(cls.tmp, 'a2minix')
        p = subprocess.run(
            ['go', 'build', '-buildvcs=false', '-o', cls.a2minix, './cmd/a2minix'],
            cwd=REPO, capture_output=True, text=True)
        assert p.returncode == 0, p.stderr
        cls.stub = os.path.join(cls.tmp, 'stub-a2minix')
        open(cls.stub, 'w').write(STUB)
        os.chmod(cls.stub, 0o755)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def setUp(self):
        self.work = tempfile.mkdtemp(prefix='p5run-', dir=self.tmp)

    def mkimage(self, files, corrupt=False):
        """files: {path: (bytes, mode)}; returns image path."""
        img = os.path.join(self.work, 'unit2.img')
        self._run([self.a2minix, 'mkfs', '-2', '-n', '30',
                   '-i', '128', '-z', '64', img])
        for path, (data, mode) in files.items():
            host = os.path.join(self.work, 'h_' + os.path.basename(path))
            open(host, 'wb').write(data)
            self._run([self.a2minix, 'put', img, host, path,
                       '--mode', '%04o' % mode])
        if corrupt:
            with open(img, 'r+b') as f:
                f.seek(1024 + 16)
                f.write(b'\x00')  # kill the 0x2478 magic
        return img

    def _run(self, cmd):
        p = subprocess.run(cmd, capture_output=True, text=True)
        assert p.returncode == 0, (cmd, p.stdout, p.stderr)

    def mkrun(self, transcript, img):
        with open(os.path.join(self.work, 'transcript.txt'), 'w') as f:
            f.write(transcript)
        with open(os.path.join(self.work, 'disk.hdv'), 'wb') as f:
            f.seek(65536 * 512)
            f.write(open(img, 'rb').read())
        return self.work

    def check(self, rundir, a2minix=None):
        cmd = [sys.executable, CHECKER, rundir]
        if a2minix:
            cmd += ['--a2minix', a2minix]
        else:
            cmd += ['--a2minix', self.a2minix]
        env = dict(os.environ, A2MINIX=self.a2minix,
                   REAL_A2MINIX=self.a2minix, STUB_DIR=self.work)
        return subprocess.run(cmd, capture_output=True, text=True, env=env)

    def std_files(self):
        return {
            '/P5B': (guest_raw('P5DATA'), 0o644),
            '/P5C': (guest_raw('P5DATA'), 0o644),
            '/P5N': (guest_raw('P5DATA'), 0o644),
            '/P5D': (guest_raw('P5DATA2'), 0o644),
            '/P5D2': (guest_raw('P5DATA2'), 0o644),
            '/P5G': (guest_raw('P5DATA3'), 0o600),
        }

    def fake_stat(self, inode, links, mode):
        open(os.path.join(self.work, 'stat_P5B.txt'), 'w').write(
            '  inode: %d  type: file  mode: 0644\n  links: %d  uid: 0'
            '  gid: 0  aux: $0000  size: 7\n' % (inode, links))
        open(os.path.join(self.work, 'stat_P5C.txt'), 'w').write(
            '  inode: %d  type: file  mode: 0644\n  links: %d  uid: 0'
            '  gid: 0  aux: $0000  size: 7\n' % (inode, links))
        open(os.path.join(self.work, 'stat_P5G.txt'), 'w').write(
            '  inode: 9  type: file  mode: %s\n  links: 1  uid: 0'
            '  gid: 0  aux: $0000  size: 8\n' % mode)

    # -- cases ---------------------------------------------------------
    def test_all_pass(self):
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(good_transcript(), img), self.stub)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('check-m7-phase5: PASS', r.stdout)

    def test_selfmake_skip_pass(self):
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(good_transcript(selfmake=False), img),
                       self.stub)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_missing_marker(self):
        t = good_transcript().replace('P5_C_RM=PASS', 'row filler\n')
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(t, img), self.stub)
        self.assertEqual(r.returncode, 1)
        self.assertIn('missing marker P5_C_RM', r.stdout)

    def test_fail_marker(self):
        t = good_transcript().replace('P5_C_MV=PASS', 'P5_C_MV=FAIL')
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(t, img), self.stub)
        self.assertEqual(r.returncode, 1)
        self.assertIn('marker P5_C_MV is FAIL', r.stdout)

    def test_missing_done(self):
        t = good_transcript().replace('P5-DONE', 'P5-ALMOST')
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(t, img), self.stub)
        self.assertEqual(r.returncode, 1)
        self.assertIn('P5-DONE', r.stdout)

    def test_both_selfmake(self):
        t = good_transcript() + 'P5_C_SELFMAKE_SKIP=PASS\n'
        img = self.mkimage(self.std_files())
        self.fake_stat(4, 2, '0600')
        r = self.check(self.mkrun(t, img), self.stub)
        self.assertEqual(r.returncode, 1)
        self.assertIn('exactly one', r.stdout)

    def test_dirty_fsck(self):
        img = self.mkimage(self.std_files(), corrupt=True)
        r = self.check(self.mkrun(good_transcript(), img))
        self.assertEqual(r.returncode, 1)
        self.assertIn('fsck', r.stdout)

    def test_wrong_contents(self):
        files = self.std_files()
        files['/P5B'] = (guest_raw('WRONG'), 0o644)
        img = self.mkimage(files)
        r = self.check(self.mkrun(good_transcript(), img))
        self.assertEqual(r.returncode, 1)
        self.assertIn('/P5B content mismatch', r.stdout)

    def test_wrong_mode(self):
        files = self.std_files()
        files['/P5C'] = (guest_raw('P5DATA'), 0o600)
        img = self.mkimage(files)
        r = self.check(self.mkrun(good_transcript(), img))
        self.assertEqual(r.returncode, 1)
        self.assertIn('/P5C mode is not 0644', r.stdout)

    def test_single_link(self):
        img = self.mkimage(self.std_files())  # P5B/P5C: separate inodes
        r = self.check(self.mkrun(good_transcript(), img))
        self.assertEqual(r.returncode, 1)
        self.assertIn('not one hardlinked inode', r.stdout)

    def test_rm_survivor(self):
        files = self.std_files()
        files['/P5F'] = (guest_raw('P5DATA2'), 0o644)
        img = self.mkimage(files)
        r = self.check(self.mkrun(good_transcript(), img))
        self.assertEqual(r.returncode, 1)
        self.assertIn('/P5F still exists', r.stdout)

    def test_timeout_is_named(self):
        """A guest still starting processes at the end was cut off."""
        marks = [[101, 100.0], [53, 894.1]]
        active = {'complete': False, 'emu_time': 900.0, 'marks': marks}
        self.assertIn('time limit', chkmod.check_timeout('', active))
        quiet = dict(active, marks=[[101, 400.0]])
        self.assertIsNone(chkmod.check_timeout('', quiet))
        self.assertIsNone(chkmod.check_timeout('P5-DONE ok=9', active))
        self.assertIsNone(chkmod.check_timeout('', None))

    def test_overlong_names(self):
        self.assertEqual(chkmod.check_names(['P5A', 'bin']), [])
        self.assertEqual(len(chkmod.check_names(['x' * 55])), 1)

    def test_markers_pure(self):
        self.assertEqual(chkmod.check_markers(good_transcript()), [])
        bad = chkmod.check_markers('nothing here\n')
        self.assertTrue(any('missing marker' in x for x in bad))
        self.assertTrue(any('P5-DONE' in x for x in bad))


if __name__ == '__main__':
    unittest.main()
