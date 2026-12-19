#!/usr/bin/env python3
"""A2-2037 fast-mode host tests for tools/a2flash.py: pipelined UDP windows and --no-crc.

A scripted Apple on 127.0.0.1 (UDP, the A2-958 protocol) receives the image and has to come
out byte-identical to the file, window or no window, clean link or lossy one. --rtt models
the network round trip so the window's speedup is measured, not assumed. 0 hardware, 0 MAME.
"""
import heapq
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2flash  # noqa: E402

TOOL = os.path.join(ROOT, 'tools', 'a2flash.py')


class FakeApple:
    """The payload, as far as the host can see: START/DATA/FINISH, in-order writes, E_SEQ
    rewinds for a gap, optional dropped datagrams, optional refusal of the no-CRC flag, and
    an answer delay (`rtt`) applied on a timer so the receive loop itself is never the limit."""

    def __init__(self, rtt=0.0, refuse_nocrc=False, drop=None):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.05)
        self.port = self.sock.getsockname()[1]
        self.rtt, self.refuse_nocrc = rtt, refuse_nocrc
        self.drop = dict(drop or {})            # seq -> answers to swallow
        self.starts, self.data, self.got = [], {}, []
        self.start, self.expect = None, 0
        self.stop = False
        self.replies, self.lock = [], threading.Lock()
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.flusher = threading.Thread(target=self.flush, daemon=True)
        self.thread.start()
        self.flusher.start()

    def reply(self, kind, seq, body, to):
        data = a2flash.frame(kind, seq, body)
        with self.lock:
            heapq.heappush(self.replies, (time.monotonic() + self.rtt, data, to))

    def flush(self):
        while not self.stop:
            now, due = time.monotonic(), []
            with self.lock:
                while self.replies and self.replies[0][0] <= now:
                    due.append(heapq.heappop(self.replies))
            for _, data, to in due:
                try:
                    self.sock.sendto(data, to)
                except OSError:
                    return
            time.sleep(0.0005)

    def serve(self):
        while not self.stop:
            try:
                raw, to = self.sock.recvfrom(2048)
            except socket.timeout:
                continue
            except OSError:
                return
            got = a2flash.parse(raw)
            if got is None:
                continue
            kind, seq, body = got
            self.got.append((kind, seq))
            if kind == 'S':
                start = struct.unpack('<BBHH', body)
                self.starts.append(start)
                if self.refuse_nocrc and start[1] & a2flash.FL_NOCRC:
                    self.reply('E', 0, bytes((1, 0, 0, 0)), to)     # bad request
                else:
                    self.start = start
                    blocks = start[3]
                    self.reply('A', 0, bytes((0, blocks & 255, (blocks >> 8) & 255, 0)), to)
            elif kind == 'D':
                if self.drop.get(seq, 0):
                    self.drop[seq] -= 1
                    continue
                if seq == self.expect:
                    self.data[seq] = body
                    self.expect += 1
                    self.reply('A', seq, b'', to)
                elif seq < self.expect:
                    self.reply('A', seq, b'', to)                    # already written
                else:
                    self.reply('E', seq, bytes((6, 0, self.expect & 255, self.expect >> 8)), to)
            elif kind == 'F' and self.start:
                n = min(self.expect * 2, self.start[3])
                self.reply('A', seq, bytes((0, n & 255, n >> 8)), to)

    def image(self):
        return b''.join(self.data[i] for i in range(self.expect))

    def close(self):
        self.stop = True
        self.thread.join(2)
        self.flusher.join(2)
        self.sock.close()


class Fast(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.apple = None

    def tearDown(self):
        if self.apple:
            self.apple.close()
        self.tmp.cleanup()

    def image(self, blocks):
        path = os.path.join(self.tmp.name, 'i%d.po' % blocks)
        with open(path, 'wb') as f:
            f.write(bytes((i * 7 + (i >> 9)) & 255 for i in range(blocks * 512)))
        return path

    def run_tool(self, args, **apple):
        self.apple = FakeApple(**apple)
        began = time.monotonic()
        r = subprocess.run([sys.executable, '-I', '-B', TOOL, '--host', '127.0.0.1',
                            '--port', str(self.apple.port), '--timeout', '0.3', '--retries', '5', *args],
                           capture_output=True, text=True, timeout=120)
        return r.returncode, r.stdout, r.stderr, time.monotonic() - began

    def assert_identical(self, path, out):
        with open(path, 'rb') as f:
            self.assertEqual(self.apple.image(), f.read(), out)

    def stats(self, out):
        line = [l for l in out.splitlines() if 'stats: ' in l][0]
        return dict(kv.split('=', 1) for kv in line.split('stats: ')[1].split())

    def test_frame_roundtrip_and_bad_crc_rejected(self):
        f = a2flash.frame('D', 7, b'abc')
        self.assertEqual(a2flash.parse(f), ('D', 7, b'abc'))
        bad = bytearray(f)
        bad[-1] ^= 1
        self.assertIsNone(a2flash.parse(bytes(bad)))

    def test_default_mode_is_stop_and_wait_and_unchanged(self):
        path = self.image(5)                        # 3 datagrams
        rc, out, err, _ = self.run_tool(['--unit', '2', path])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual([s for k, s in self.apple.got if k != 'S'], [0, 1, 2, 3])
        self.assertEqual(self.apple.starts, [(2, 0, 0, 5)])
        self.assertNotIn('window', out)
        self.assert_identical(path, out)

    def test_window_8_is_byte_identical(self):
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '8', '--stats', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertEqual(int(self.stats(out)['window']), 8)
        self.assertLessEqual(int(self.stats(out)['waits']), 12)     # 32 datagrams, not 32 waits

    def test_window_32_is_byte_identical(self):
        path = self.image(96)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '32', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)

    def test_window_recovers_a_dropped_datagram(self):
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '8', '--stats', path], drop={3: 1})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertGreaterEqual(int(self.stats(out)['rewinds']), 1)
        self.assertNotIn('back to one', out)                        # one rewind is normal

    def test_window_falls_back_to_one_on_rewinds(self):
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '8', path], drop={2: 1, 20: 1})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertIn('back to one datagram', out)

    def test_no_crc_flag_reaches_start(self):
        path = self.image(3)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--no-crc', path])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.starts, [(2, a2flash.FL_NOCRC, 0, 3)])
        self.assert_identical(path, out)

    def test_no_crc_falls_back_when_the_apple_refuses_the_flag(self):
        path = self.image(3)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--no-crc', path], refuse_nocrc=True)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual([s[1] for s in self.apple.starts], [a2flash.FL_NOCRC, 0])
        self.assertIn('falling back', out)
        self.assert_identical(path, out)

    def test_bad_window_refused_before_sending(self):
        for value in ('-1', '0', '33', 'x'):
            self.apple = FakeApple()
            r = subprocess.run([sys.executable, '-I', '-B', TOOL, '--host', '127.0.0.1',
                                '--port', str(self.apple.port), '--unit', '2', '--window', value,
                                self.image(1)], capture_output=True, text=True, timeout=30)
            self.assertEqual(r.returncode, 2, (value, r.stdout, r.stderr))
            self.assertEqual(self.apple.got, [], value)
            self.apple.close()
            self.apple = None

    def test_stats_counts_round_trips(self):
        path = self.image(64)                       # 32 datagrams
        _, one, _, _ = self.run_tool(['--unit', '2', '--stats', path])
        _, win, _, _ = self.run_tool(['--unit', '2', '--window', '16', '--stats', path])
        self.assertEqual(int(self.stats(one)['waits']), 33)         # 32 D + 1 finish
        self.assertLessEqual(int(self.stats(win)['waits']), 18)
        self.assertLess(int(self.stats(win)['waits']), int(self.stats(one)['waits']))

    def test_window_cuts_measured_round_trip_time(self):
        # 128 KiB = 128 datagrams; 4 ms of network each way, answers delivered on a timer.
        path = self.image(256)
        rc, out, err, slow = self.run_tool(['--unit', '2', path], rtt=0.004)
        self.assertEqual(rc, 0, out + err)
        rc, out, err, fast = self.run_tool(['--unit', '2', '--window', '16', path], rtt=0.004)
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        print('  round trip 4 ms, 128 KiB: window 1 %.3f s, window 16 %.3f s (%.1fx)'
              % (slow, fast, slow / fast))
        self.assertGreater(slow, fast * 5)


if __name__ == '__main__':
    unittest.main(verbosity=1)
