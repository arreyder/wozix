#!/usr/bin/env python3
"""tools/a2flash.py against a scripted Apple on 127.0.0.1 (A2-958): what it sends, what it
refuses to send, and what it does with each kind of answer and with none."""
import binascii
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2flash  # noqa: E402

TOOL = os.path.join(ROOT, 'tools/a2flash.py')


class FakeApple:
    """Answers as os/maux/a2flash does; SCRIPT maps (type, seq) to answers to give first:
    ('crc',), ('seq', want), ('err', code, detail), ('drop',), ('stale',), ('damaged',)."""

    def __init__(self, script=None, written=None):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        self.script = dict(script or {})
        self.written = written
        self.got, self.data, self.start, self.expect = [], {}, None, 0
        self.stop = False
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def answer(self, kind, seq, body, to):
        self.sock.sendto(a2flash.frame(kind, seq, body), to)

    def serve(self):
        while not self.stop:
            try:
                raw, to = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            kind, seq, body = a2flash.parse(raw)
            self.got.append((kind, seq))
            todo = self.script.get((kind, seq))
            if todo:
                what = todo.pop(0)
                if what[0] == 'crc':
                    self.answer('E', seq, bytes((7, 0, self.expect & 255, self.expect >> 8)), to)
                elif what[0] == 'seq':
                    self.expect = what[1]
                    self.answer('E', seq, bytes((6, 0, what[1], 0)), to)
                elif what[0] == 'err':
                    self.answer('E', seq, bytes((what[1], what[2], 0, 0)), to)
                elif what[0] == 'stale':
                    self.answer('A', (seq - 1) & 0xFFFF, b'\0\0\0', to)
                    self.sock.sendto(b'not a frame', to)
                elif what[0] == 'damaged':
                    bad = bytearray(a2flash.frame('A', seq, b'\0\0\0'))
                    bad[-1] ^= 1
                    self.sock.sendto(bytes(bad), to)
                continue
            if kind == 'S':
                self.start = struct.unpack('<BBHH', body)
                self.expect = 0
                self.answer('A', 0, bytes((0, 0x40, 6, 0, 1)), to)
            elif kind == 'D':
                self.data[seq] = body
                self.expect = max(self.expect, seq + 1)
                self.answer('A', seq, b'', to)
            else:
                n = self.written if self.written is not None else self.start[3]
                self.answer('A', seq, bytes((0, n & 255, n >> 8)), to)

    def close(self):
        self.stop = True
        self.thread.join(2)
        self.sock.close()


class Tool(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.apple = None

    def tearDown(self):
        if self.apple:
            self.apple.close()
        self.tmp.cleanup()

    def image(self, blocks, extra=0):
        path = os.path.join(self.tmp.name, 'i%d-%d.po' % (blocks, extra))
        with open(path, 'wb') as f:
            f.write(bytes((i * 7 + (i >> 9)) & 255 for i in range(blocks * 512 + extra)))
        return path

    def run_tool(self, *args, script=None, written=None):
        self.apple = FakeApple(script, written)
        r = subprocess.run([sys.executable, '-I', '-B', TOOL, '--host', '127.0.0.1', '--port', str(self.apple.port),
                            '--timeout', '0.2', '--retries', '4', *args], capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout, r.stderr

    def test_frame_is_checked(self):
        f = a2flash.frame('D', 0x1234, b'abc')
        self.assertEqual(f[:8], b'AFD\0\x34\x12\x03\0')
        self.assertEqual(struct.unpack('<H', f[-2:])[0], binascii.crc_hqx(f[:-2], 0xFFFF))
        self.assertEqual(a2flash.parse(f), ('D', 0x1234, b'abc'))
        for bad in (f[:-1], f + b'\0', b'AF' + f[3:], f[:9] + b'z' + f[10:]):
            self.assertIsNone(a2flash.parse(bad))

    def test_writes_an_image(self):
        path = self.image(5)
        rc, out, err = self.run_tool('--unit', '2', '--first-block', '0x10', path)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.start, (2, 0, 16, 5))
        self.assertEqual(self.apple.got, [('S', 0), ('D', 0), ('D', 1), ('D', 2), ('F', 3)])
        self.assertEqual([len(self.apple.data[i]) for i in range(3)], [1024, 1024, 512])
        with open(path, 'rb') as f:
            self.assertEqual(b''.join(self.apple.data[i] for i in range(3)), f.read())
        self.assertIn('5 blocks written', out)

    def test_flags(self):
        rc, out, err = self.run_tool('--unit', '1', '--allow-unit1', '--no-crc', self.image(1))
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.start, (1, a2flash.FL_UNIT1 | a2flash.FL_NOCRC, 0, 1))

    def test_nothing_is_sent_when_refused_here(self):
        for args in (['--unit', '1', self.image(2)],            # the boot unit
                     ['--unit', '1', '--launch', self.image(2)],
                     ['--unit', '0', self.image(2)],
                     ['--unit', '2', self.image(2, extra=1)],
                     ['--unit', '2', self.image(0)],
                     ['--unit', '2', '--first-block', '65534', self.image(2)],
                     ['--unit', '2', os.path.join(self.tmp.name, 'none.po')],
                     [self.image(2)]):                          # no unit named
            rc, out, err = self.run_tool(*args)
            self.assertEqual(rc, 2, (args, out, err))
            self.assertEqual(self.apple.got, [], args)
            self.apple.close()

    def test_damaged_on_the_way_is_sent_again(self):
        rc, out, err = self.run_tool('--unit', '2', self.image(4), script={('D', 1): [('crc',), ('crc',)]})
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.got.count(('D', 1)), 3)
        self.assertIn('2 sent again', out)

    def test_goes_back_where_the_apple_is(self):
        rc, out, err = self.run_tool('--unit', '2', self.image(6), script={('D', 2): [('seq', 1)]})
        self.assertEqual(rc, 0, out + err)
        self.assertEqual([s for k, s in self.apple.got if k == 'D'], [0, 1, 2, 1, 2])

    def test_rewind_to_a_datagram_not_already_sent_fails_closed(self):
        # E_SEQ may only ask for an earlier datagram.  A future target on D0 used
        # to skip straight to FINISH and be reported as a successful write.
        for want in (1, 99):
            rc, out, _ = self.run_tool('--unit', '2', self.image(4),
                                       script={('D', 0): [('seq', want)]})
            self.assertEqual(rc, 1, (want, out))
            self.assertIn('not already sent', out)
            self.assertNotIn('blocks written', out)
            self.apple.close()
            self.apple = None

    def test_lost_and_stale_answers(self):
        rc, out, err = self.run_tool('--unit', '2', self.image(4),
                                     script={('D', 0): [('drop',)], ('D', 1): [('stale',), ('damaged',)]})
        self.assertEqual(rc, 0, out + err)
        self.assertEqual((self.apple.got.count(('D', 0)), self.apple.got.count(('D', 1))), (2, 3))

    def test_refusals(self):
        rc, out, _ = self.run_tool('--unit', '9', self.image(2), script={('S', 0): [('err', 3, 0x28)]})
        self.assertEqual(rc, 1)
        self.assertIn('no such unit (SmartPort error $28)', out)
        self.assertEqual(self.apple.got, [('S', 0)])
        self.apple.close()
        rc, out, _ = self.run_tool('--unit', '2', self.image(6), script={('D', 1): [('err', 5, 0x27)]})
        self.assertEqual(rc, 1)
        self.assertIn('would not write (SmartPort error $27)', out)
        self.assertNotIn(('F', 3), self.apple.got)
        self.apple.close()
        rc, out, _ = self.run_tool('--unit', '2', self.image(2), script={('F', 1): [('err', 5, 0x2B)]})
        self.assertEqual(rc, 1)
        self.assertNotIn('blocks written', out)

    def test_a_short_count_is_not_success(self):
        rc, out, _ = self.run_tool('--unit', '2', self.image(4), written=3)
        self.assertEqual(rc, 1)
        self.assertIn('wrote 3 blocks of 4', out)

    def test_no_answer(self):
        rc, out, _ = self.run_tool('--unit', '2', self.image(2), script={('S', 0): [('drop',)] * 9})
        self.assertEqual(rc, 3, out)
        self.assertEqual(self.apple.got, [('S', 0)] * 4)


if __name__ == '__main__':
    unittest.main(verbosity=1)
