#!/usr/bin/env python3
"""A2-2037/A2-2257/A2-2287/A2-2351 fast-mode host tests for tools/a2flash.py: pipelined UDP
windows, --no-crc, fail-closed validation, deterministic JSON status/progress and the
Unit-1 gate.

A scripted Apple on 127.0.0.1 (UDP, the A2-958 protocol) receives the image and has to come
out byte-identical to the file, window or no window, clean link or lossy one. --rtt models
the network round trip so the window's speedup is measured, not assumed. 0 hardware, 0 MAME.
"""
import heapq
import json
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

    def __init__(self, rtt=0.0, refuse_nocrc=False, drop=None, mute_after=None,
                 crc_reject=False, short_write=None, bad_rewind=None,
                 ack_delay=None, dup_ack=None, short_start=None, short_finish=None):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.05)
        self.port = self.sock.getsockname()[1]
        self.rtt, self.refuse_nocrc = rtt, refuse_nocrc
        self.drop = dict(drop or {})            # seq -> answers to swallow
        self.mute_after = mute_after            # A2-2069: seq >= this gets no answer at all
        self.crc_reject = crc_reject            # A2-2069: every DATA answered E_CRC, nothing written
        self.short_write = short_write          # A2-2069: FINISH reports this many blocks
        self.short_start = short_start          # truncate the START reply body
        self.short_finish = short_finish        # truncate the FINISH reply body
        self.bad_rewind = bad_rewind            # answer every DATA with E_SEQ(this target)
        self.ack_delay = dict(ack_delay or {})  # seq -> extra ACK delay (reordered answers)
        self.dup_ack = set(dup_ack or ())       # seqs whose ACK is sent twice
        self.starts, self.data, self.got = [], {}, []
        self.start, self.expect = None, 0
        # A2-2046: the largest DATA burst the host ever saw in one quiet window.  This is
        # the host-side evidence of pipelining: stop-and-wait can only ever deliver one
        # datagram per burst, a window delivers up to `window` of them at once.  Unlike
        # the tool's `waits` (a poll-drain count), it does not depend on how the tool's
        # process happens to be scheduled against the host's send loop.
        self.burst_max = 0
        self.stop = False
        self.replies, self.lock = [], threading.Lock()
        self.thread = threading.Thread(target=self.serve, daemon=True)
        # A2-2046: the answer timer only exists for tests that need a modeled round trip
        # (`rtt`); the default path answers in the receive thread.  The old 0.5 ms flush
        # timer made `waits` a function of host scheduling, so a loaded machine inflated
        # the windowed wait count past the pipelining bound.
        self.flusher = (threading.Thread(target=self.flush, daemon=True)
                        if rtt > 0 or self.ack_delay else None)
        self.thread.start()
        if self.flusher:
            self.flusher.start()

    def reply(self, kind, seq, body, to):
        data = a2flash.frame(kind, seq, body)
        copies = 2 if kind == 'A' and seq in self.dup_ack else 1
        delay = self.rtt + (self.ack_delay.get(seq, 0) if kind == 'A' else 0)
        for _ in range(copies):
            if delay <= 0:
                try:
                    self.sock.sendto(data, to)
                except OSError:
                    return
            else:
                with self.lock:
                    heapq.heappush(self.replies, (time.monotonic() + delay, data, to))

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
            # A2-2046: give the rest of a window burst a 2 ms quiet period to land, then
            # answer the whole batch.  The gap between datagrams of one burst is
            # microseconds, so this collects the window (and rejects the load-dependent
            # fragmentation that used to inflate the windowed wait count).
            raw_batch = [(raw, to)]
            while True:
                self.sock.settimeout(0.002)
                try:
                    raw_batch.append(self.sock.recvfrom(2048))
                except (socket.timeout, BlockingIOError):
                    break
                except OSError:
                    return
            self.sock.settimeout(0.05)
            parsed = [a2flash.parse(r) for r, _ in raw_batch]
            self.burst_max = max(self.burst_max,
                                 sum(1 for g in parsed if g and g[0] == 'D'))
            for raw, to in raw_batch:
                self.handle(raw, to)

    def handle(self, raw, to):
        got = a2flash.parse(raw)
        if got is None:
            return
        kind, seq, body = got
        self.got.append((kind, seq))
        if kind == 'S':
            start = struct.unpack('<BBHH', body)
            self.starts.append(start)
            if self.refuse_nocrc and start[1] & a2flash.FL_NOCRC:
                self.reply('E', 0, bytes((1, 0, 0, 0)), to)         # bad request
            else:
                self.start = start
                blocks = start[3]
                body = bytes((0, blocks & 255, (blocks >> 8) & 255, 0))
                if self.short_start is not None:
                    body = body[:self.short_start]
                self.reply('A', 0, body, to)
        elif kind == 'D':
            if self.bad_rewind is not None:
                want = self.bad_rewind
                self.reply('E', seq, bytes((a2flash.E_SEQ, 0, want & 255, (want >> 8) & 255)), to)
                return
            if self.mute_after is not None and seq >= self.mute_after:
                return                                              # the Apple went silent
            if self.crc_reject:
                self.reply('E', seq, bytes((7, 0, 0, 0)), to)       # E_CRC: rejected, not written
                return
            if self.drop.get(seq, 0):
                self.drop[seq] -= 1
                return                                              # swallowed
            if seq == self.expect:
                self.data[seq] = body
                self.expect += 1
                self.reply('A', seq, b'', to)
            elif seq < self.expect:
                self.reply('A', seq, b'', to)                        # already written
            else:
                self.reply('E', seq, bytes((6, 0, self.expect & 255, self.expect >> 8)), to)
        elif kind == 'F' and self.start:
            n = min(self.expect * 2, self.start[3])
            if self.short_write is not None:
                n = self.short_write
            body = bytes((0, n & 255, n >> 8))
            if self.short_finish is not None:
                body = body[:self.short_finish]
            self.reply('A', seq, body, to)

    def image(self):
        return b''.join(self.data[i] for i in range(self.expect))

    def close(self):
        self.stop = True
        self.thread.join(2)
        if self.flusher:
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
        return dict(kv.split('=', 1) for kv in line.split('stats: ')[1].split() if '=' in kv)

    def elapsed(self, out):
        line = [l for l in out.splitlines() if 'written in ' in l][0]
        return float(line.split('written in ', 1)[1].split(' s', 1)[0])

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
        self.assertEqual(int(self.stats(out)['resent']), 0)        # clean link, no retransmits
        # A2-2046: a whole window has to be in flight at once.  Measured on the host so a
        # loaded machine cannot turn the assertion into a scheduler test ("waits" did).
        self.assertGreaterEqual(self.apple.burst_max, 8)

    def test_window_32_is_byte_identical(self):
        path = self.image(96)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '32', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)

    def test_window_handles_odd_block_counts_and_first_block(self):
        for blocks in (1, 5):
            with self.subTest(blocks=blocks):
                path = self.image(blocks)
                rc, out, err, _ = self.run_tool(
                    ['--unit', '2', '--window', '8', '--first-block', '3',
                     '--json', path])
                self.assertEqual(rc, 0, out + err)
                doc = json.loads(out)
                self.assertEqual((doc['first_block'], doc['blocks'], doc['packets'],
                                  doc['written_blocks'], doc['window_requested'],
                                  doc['window_effective']),
                                 (3, blocks, (blocks + 1) // 2, blocks, 8, 8))
                self.assertEqual(self.apple.starts, [(2, 0, 3, blocks)])
                self.assert_identical(path, out)
                self.apple.close()
                self.apple = None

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

    def test_no_crc_window_matches_default_bytes(self):
        # A2-2069: the fastest path (no CRC, windowed) must reconstruct the same image as
        # the default stop-and-wait CRC path, not merely the same source file.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        default = self.apple.image()
        rc, out, err, _ = self.run_tool(['--unit', '2', '--no-crc', '--window', '8', '--stats', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertEqual(self.apple.image(), default)
        self.assertEqual(self.apple.starts, [(2, a2flash.FL_NOCRC, 0, 64)])
        s = self.stats(out)
        self.assertEqual(s['crc'], 'off')
        self.assertEqual(int(s['window']), 8)
        self.assertEqual(int(s['resent']), 0)

    def test_no_crc_window_recovers_a_dropped_datagram(self):
        # A2-2069: a transport that drops a checksum-failed datagram (the modeled no-crc
        # protection) is recovered by the rewind path with the image still byte-exact.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--no-crc', '--window', '8', '--stats', path],
                                        drop={5: 1})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        s = self.stats(out)
        self.assertEqual(s['crc'], 'off')
        self.assertGreaterEqual(int(s['rewinds']), 1)

    def test_window_fails_closed_when_the_apple_goes_mute(self):
        # A2-2069: a silent Apple must end the windowed transfer (exit 3, no success claim)
        # within the --retries budget, not resend forever.
        path = self.image(64)                       # 32 datagrams
        rc, out, err, took = self.run_tool(['--unit', '2', '--window', '8', path], mute_after=4)
        self.assertEqual(rc, 3, out + err)
        self.assertIn('stopped answering', out)
        self.assertNotIn('written in', out)
        self.assertLess(took, 15)

    def test_window_fails_closed_when_no_datagram_writes(self):
        # A2-2069: a link that only ever produces CRC rejections is a mismatch, not a
        # transfer: the tool gives up (exit 3) and never claims the image was written.
        path = self.image(8)
        rc, out, err, took = self.run_tool(['--unit', '2', '--window', '4', path], crc_reject=True)
        self.assertEqual(rc, 3, out + err)
        self.assertIn('keeps rejecting', out)
        self.assertNotIn('written in', out)
        self.assertLess(took, 15)

    def test_window_short_write_is_not_success(self):
        # A2-2069: the fast path keeps the default mode's fail-closed FINISH check.
        path = self.image(8)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '4', path], short_write=3)
        self.assertEqual(rc, 1, out + err)
        self.assertIn('the Apple wrote 3 blocks of 8', out)

    def test_short_start_and_finish_answers_fail_closed(self):
        path = self.image(4)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--window', '4', path], short_start=3)
        self.assertEqual(rc, 1, out + err)
        self.assertIn('short START answer', out)
        self.assertNotIn('blocks written', out)
        self.assertEqual(self.apple.got, [('S', 0)])
        self.apple.close()
        self.apple = None
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--window', '4', '--json', path], short_finish=2)
        self.assertEqual(rc, 1, out + err)
        self.assertEqual(len(out.splitlines()), 1, out)
        doc = json.loads(out)
        self.assertEqual((doc['ok'], doc['status']), (False, 'refused'))
        self.assertIn('short FINISH answer', doc['error'])
        self.assertNotIn('written in', out)

    def test_unit1_refused_in_fast_mode_before_sending(self):
        # A2-2226: the --allow-unit1 safety guard fires before anything is sent,
        # also on the fastest path (--no-crc + window); the mock Apple sees nothing.
        path = self.image(8)
        rc, out, err, _ = self.run_tool(['--unit', '1', '--no-crc', '--window', '8', path])
        self.assertEqual(rc, 2, out + err)
        self.assertIn('--allow-unit1', out + err)
        self.assertEqual(self.apple.got, [])

    def test_unit1_fast_mode_with_allow_flag(self):
        # A2-2226: with --allow-unit1 the start carries FL_UNIT1|FL_NOCRC and the
        # windowed no-CRC transfer is still byte-identical.
        path = self.image(16)
        rc, out, err, _ = self.run_tool(['--unit', '1', '--allow-unit1', '--no-crc',
                                         '--window', '8', '--stats', path])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.starts, [(1, a2flash.FL_UNIT1 | a2flash.FL_NOCRC, 0, 16)])
        self.assert_identical(path, out)
        s = self.stats(out)
        self.assertEqual(s['crc'], 'off')
        self.assertEqual(int(s['window']), 8)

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
        one_burst = self.apple.burst_max
        _, win, _, _ = self.run_tool(['--unit', '2', '--window', '16', '--stats', path])
        one_s, win_s = self.stats(one), self.stats(win)
        # Stop-and-wait spends one round trip on every datagram, and can never have more
        # than one DATA datagram in flight.
        self.assertEqual(int(one_s['waits']), 33)                   # 32 D + 1 finish
        self.assertEqual(one_burst, 1)
        # The window moves the same datagrams with no retransmits, and the host must have
        # seen a whole window of them at once: the pipelining proof is host-side, so it
        # survives host load (a2flash.py's `waits` is a poll-drain count and is not).
        self.assertEqual(int(win_s['sent']), int(one_s['sent']))
        self.assertEqual(int(win_s['resent']), 0)
        self.assertGreaterEqual(self.apple.burst_max, 16)
        self.assertLess(int(win_s['waits']), 33)

    def test_bad_timeout_retries_and_port_refused_before_sending(self):
        path = self.image(1)
        bad = [('--timeout', '0'), ('--timeout', '-0.1'), ('--timeout', 'nan'),
               ('--timeout', 'inf'), ('--timeout', '301'), ('--timeout', '1e309'),
               ('--retries', '0'), ('--retries', '-2'), ('--retries', '1001'),
               ('--port', '0'), ('--port', '65536')]
        for opt, value in bad:
            with self.subTest(opt=opt, value=value):
                self.apple = FakeApple()
                r = subprocess.run([sys.executable, '-I', '-B', TOOL, '--host', '127.0.0.1',
                                    '--port', str(self.apple.port), '--unit', '2', opt, value,
                                    path], capture_output=True, text=True, timeout=30)
                self.assertEqual(r.returncode, 2, (opt, value, r.stdout, r.stderr))
                self.assertEqual(self.apple.got, [], (opt, value))
                self.apple.close()
                self.apple = None

    def test_rewind_beyond_sent_range_fails_closed(self):
        # 4 blocks = 2 datagrams.  A window answer may not ask for datagram 2:
        # accepting a future rewind would end the loop and falsely report FINISH success.
        path = self.image(4)
        for want in (2, 65535):
            with self.subTest(want=want):
                rc, out, err, took = self.run_tool(
                    ['--unit', '2', '--window', '4', path], bad_rewind=want)
                self.assertEqual(rc, 1, out + err)
                self.assertIn('not already sent', out)
                self.assertNotIn('written in', out)
                self.assertLess(took, 15)
                self.apple.close()
                self.apple = None

    def test_allow_unit1_flag_is_scoped_to_unit_1(self):
        path = self.image(4)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--allow-unit1', '--no-crc',
                                         '--window', '8', path])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(self.apple.starts, [(2, a2flash.FL_NOCRC, 0, 4)])
        self.assert_identical(path, out)

    def test_json_success_is_deterministic_and_reports_effective_mode(self):
        path = self.image(64)
        args = ['--unit', '2', '--no-crc', '--window', '8', '--stats', '--json', path]
        rc, out1, err1, _ = self.run_tool(args)
        self.assertEqual(rc, 0, out1 + err1)
        self.apple.close()
        self.apple = None
        rc, out2, err2, _ = self.run_tool(args)
        self.assertEqual(rc, 0, out2 + err2)
        self.assertEqual(out1, out2)               # no elapsed/timing fields
        self.assertEqual(len(out1.splitlines()), 1)
        self.assertEqual(json.loads(out1), {
            'schema': 'a2flash-result-v1',
            'ok': True,
            'status': 'written',
            'unit': 2,
            'first_block': 0,
            'blocks': 64,
            'packets': 32,
            'flags': a2flash.FL_NOCRC,
            'no_crc': True,
            'no_crc_requested': True,
            'window_requested': 8,
            'window_effective': 8,
            'written_blocks': 64,
            'sent': 33,
            'resent': 0,
            'rewinds': 0,
            'timeout': 0.3,
            'retries': 5,
        })
        self.assertIn('64 blocks written', err1)
        self.assertNotIn('64 blocks written', out1)

    def test_json_reports_no_crc_fallback(self):
        path = self.image(16)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--no-crc', '--json', path],
                                        refuse_nocrc=True)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(len(out.splitlines()), 1)
        doc = json.loads(out)
        self.assertEqual((doc['ok'], doc['status'], doc['flags'], doc['no_crc'],
                          doc['no_crc_requested']), (True, 'written', 0, False, True))
        self.assertIn('falling back', err)

    def test_json_reports_window_fallback_and_effective_window(self):
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--window', '8', '--json', path], drop={2: 1, 20: 1})
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(len(out.splitlines()), 1)
        doc = json.loads(out)
        self.assertEqual((doc['ok'], doc['window_requested'], doc['window_effective']),
                         (True, 8, 1))
        self.assertGreaterEqual(doc['rewinds'], 2)
        self.assertIn('back to one datagram', err)

    def test_json_failures_are_single_objects_without_success_text(self):
        path = self.image(8)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--window', '4', '--json', path], short_write=3)
        self.assertEqual(rc, 1, out + err)
        self.assertEqual(len(out.splitlines()), 1)
        doc = json.loads(out)
        self.assertEqual((doc['schema'], doc['ok'], doc['status'], doc['unit'], doc['blocks']),
                         ('a2flash-result-v1', False, 'refused', 2, 8))
        self.assertIn('wrote 3 blocks of 8', doc['error'])
        self.assertNotIn('written in', out)
        self.apple.close()
        self.apple = None
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--window', '4', '--json', path], mute_after=2)
        self.assertEqual(rc, 3, out + err)
        self.assertEqual(len(out.splitlines()), 1)
        doc = json.loads(out)
        self.assertEqual((doc['ok'], doc['status']), (False, 'no_answer'))
        self.assertIn('stopped answering', doc['error'])
        self.assertNotIn('written in', out)

    def test_json_validation_errors_and_unit1_gate_are_single_objects(self):
        # A2-2287: machine-readable failures also cover CLI validation and the
        # Unit-1 safety gate (exit 2), and nothing reaches the mocked Apple.
        path = self.image(2)
        cases = [
            (['--unit', '1', '--no-crc', '--window', '8', '--json', path], '--allow-unit1'),
            (['--unit', '2', '--window', '0', '--json', path], '--window'),
            (['--unit', '2', '--timeout', '301', '--json', path], '--timeout'),
            (['--unit', '2', '--retries', '1001', '--json', path], '--retries'),
            (['--unit', '2', '--port', '70000', '--json', path], '--port'),
            (['--unit', '2', '--window', 'x', '--json', path], '--window'),
        ]
        for args, needle in cases:
            with self.subTest(args=args):
                rc, out, err, _ = self.run_tool(args)
                self.assertEqual(rc, 2, out + err)
                self.assertEqual(len(out.splitlines()), 1, out)
                doc = json.loads(out)
                self.assertEqual((doc['schema'], doc['ok'], doc['status']),
                                 ('a2flash-result-v1', False, 'invalid'))
                self.assertIn(needle, doc['error'])
                self.assertIn('a2flash:', err)
                self.assertEqual(self.apple.got, [])
                self.apple.close()
                self.apple = None

    def test_json_failure_reports_progress_and_requested_mode(self):
        # A2-2287: a runtime failure carries the requested/effective fast-mode
        # configuration and progress counters, not just unit/blocks/error.
        path = self.image(8)
        rc, out, err, took = self.run_tool(
            ['--unit', '2', '--no-crc', '--window', '4', '--json', path], mute_after=2)
        self.assertEqual(rc, 3, out + err)
        self.assertLess(took, 15)
        self.assertEqual(len(out.splitlines()), 1, out)
        doc = json.loads(out)
        self.assertEqual((doc['schema'], doc['ok'], doc['status'], doc['unit'], doc['blocks']),
                         ('a2flash-result-v1', False, 'no_answer', 2, 8))
        self.assertEqual((doc['flags'], doc['no_crc'], doc['no_crc_requested']),
                         (a2flash.FL_NOCRC, True, True))
        self.assertEqual((doc['window_requested'], doc['window_effective']), (4, 4))
        self.assertEqual((doc['timeout'], doc['retries']), (0.3, 5))
        self.assertGreater(doc['sent'], 0)
        self.assertGreater(doc['resent'], 0)
        self.assertEqual(doc['rewinds'], 0)
        self.assertIn('stopped answering', doc['error'])
        self.assertIn('stopped answering', err)
        self.assertNotIn('written in', out)

    def test_fast_timeout_and_retries_upper_bounds_accept_edges(self):
        # A2-2287: finite upper bounds remain inclusive for the fastest path.
        path = self.image(2)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--no-crc', '--window', '4', '--timeout', '300',
             '--retries', '1000', '--json', path])
        self.assertEqual(rc, 0, out + err)
        doc = json.loads(out)
        self.assertEqual((doc['status'], doc['timeout'], doc['retries']),
                         ('written', 300.0, 1000))
        self.assert_identical(path, out)

    def test_json_unit1_allow_flag_reports_effective_flags(self):
        # A2-2287: --allow-unit1 works with --json and still scopes FL_UNIT1 to unit 1.
        path = self.image(16)
        rc, out, err, _ = self.run_tool(
            ['--unit', '1', '--allow-unit1', '--no-crc', '--window', '8', '--json', path])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(len(out.splitlines()), 1)
        doc = json.loads(out)
        flags = a2flash.FL_UNIT1 | a2flash.FL_NOCRC
        self.assertEqual((doc['ok'], doc['status'], doc['flags'], doc['unit']),
                         (True, 'written', flags, 1))
        self.assertEqual(self.apple.starts, [(1, flags, 0, 16)])
        self.assert_identical(path, out)

    def test_fast_flag_selects_no_crc_window8_byte_identical(self):
        # A2-2351: --fast is the one-flag verified fast path: no-CRC START flag
        # plus a pipelined window of 8, byte-identical to the source image.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--fast', '--stats', path])
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertEqual(self.apple.starts, [(2, a2flash.FL_NOCRC, 0, 64)])
        s = self.stats(out)
        self.assertEqual((s['crc'], int(s['window']), int(s['resent'])), ('off', 8, 0))
        self.assertGreaterEqual(self.apple.burst_max, 8)

    def test_fast_flag_explicit_window_wins(self):
        # A2-2351: an explicit --window (either spelling) overrides the fast
        # default window; --fast still selects no-CRC.
        path = self.image(64)
        for style in (['--window', '4'], ['--window=4']):
            with self.subTest(style=style):
                rc, out, err, _ = self.run_tool(
                    ['--unit', '2', '--fast', *style, '--stats', '--json', path])
                self.assertEqual(rc, 0, out + err)
                doc = json.loads(out)
                self.assertEqual((doc['window_requested'], doc['window_effective'],
                                  doc['no_crc'], doc['no_crc_requested']), (4, 4, True, True))
                self.assert_identical(path, out)
                self.apple.close()
                self.apple = None

    def test_fast_abbreviated_explicit_window_wins(self):
        # A2-2401: argparse accepts unambiguous abbreviations (--win for
        # --window); an explicit abbreviated window must win over the --fast
        # default exactly like --window/--window= do, not be overridden to 8.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', '--win', '4', '--json', path])
        self.assertEqual(rc, 0, out + err)
        doc = json.loads(out)
        self.assertEqual((doc['window_requested'], doc['window_effective'],
                          doc['no_crc'], doc['no_crc_requested']), (4, 4, True, True))
        self.assert_identical(path, out)

    def test_fast_no_crc_refusal_keeps_window_with_crc_back_on(self):
        # A2-2401: an Apple that refuses FL_NOCRC under --fast falls back to
        # CRC-checked datagrams but keeps the pipelined window; stats must
        # report crc=on with the effective window, and bytes stay identical.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', '--stats', '--json', path], refuse_nocrc=True)
        self.assertEqual(rc, 0, out + err)
        doc = json.loads(out)
        self.assertEqual((doc['no_crc'], doc['no_crc_requested'],
                          doc['window_requested'], doc['window_effective']),
                         (False, True, 8, 8))
        self.assertEqual([s[1] for s in self.apple.starts], [a2flash.FL_NOCRC, 0])
        self.assertIn('falling back', err)
        self.assert_identical(path, out)
        self.assertGreaterEqual(self.apple.burst_max, 8)

    def test_fast_flag_json_reports_requested_mode(self):
        path = self.image(16)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--fast', '--json', path])
        self.assertEqual(rc, 0, out + err)
        doc = json.loads(out)
        self.assertEqual((doc['ok'], doc['status'], doc['flags'], doc['no_crc'],
                          doc['no_crc_requested'], doc['window_requested'],
                          doc['window_effective']),
                         (True, 'written', a2flash.FL_NOCRC, True, True, 8, 8))
        self.assert_identical(path, out)

    def test_fast_flag_unit1_gate_and_bad_window_fail_before_sending(self):
        # A2-2351: --fast does not bypass the Unit-1 gate or --window validation.
        path = self.image(8)
        rc, out, err, _ = self.run_tool(['--unit', '1', '--fast', path])
        self.assertEqual(rc, 2, out + err)
        self.assertIn('--allow-unit1', out + err)
        self.assertEqual(self.apple.got, [])
        self.apple.close()
        self.apple = None
        rc, out, err, _ = self.run_tool(['--unit', '2', '--fast', '--window', '0', path])
        self.assertEqual(rc, 2, out + err)
        self.assertIn('--window', out + err)
        self.assertEqual(self.apple.got, [])

    def test_trunk_ci_host_only_wires_fast_suite(self):
        # A2-2287 audit: both UDP host suites stay gated in the host-only CI entrypoint.
        trunk = os.path.join(ROOT, 'scripts', 'test-trunk-ci.sh')
        if not os.path.isfile(trunk):
            self.skipTest('scripts/test-trunk-ci.sh is not shipped in the public tree')
        with open(trunk, encoding='utf-8') as fh:
            script = fh.read()
        self.assertIn('run python3 -I -B scripts/test-a2flash.py', script)
        self.assertIn('run python3 -I -B scripts/test-a2flash-fast.py', script)

    def test_fast_recovers_reordered_acks(self):
        # A2-2373: UDP answers may arrive out of order.  Holding the ACK of each
        # window's first datagram lets the rest land first; the host must slide
        # its acked frontier over the early answers once the held ACK arrives,
        # with no retransmit and a byte-identical image.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', '--stats', path],
            rtt=0.02, ack_delay={0: 0.06, 8: 0.06, 16: 0.06, 24: 0.06})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        s = self.stats(out)
        self.assertEqual((s['crc'], int(s['window']), int(s['resent'])), ('off', 8, 0))

    def test_fast_duplicate_acks_are_ignored(self):
        # A2-2373: a duplicated ACK (a retransmit racing its own answer) is
        # stale once the frontier has passed it and must not corrupt the write.
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', '--stats', path], dup_ack={0, 1, 5, 31})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertEqual(int(self.stats(out)['resent']), 0)

    def test_fast_repeated_loss_of_same_datagram_fails_bounded(self):
        # A2-2373: losing the same datagram on every attempt must end the
        # transfer inside the retry/rewind budget, never loop or claim success.
        path = self.image(64)
        rc, out, err, took = self.run_tool(
            ['--unit', '2', '--fast', path], drop={3: 1000})
        self.assertIn(rc, (1, 3), out + err)
        self.assertNotIn('written in', out)
        self.assertLess(took, 15)

    def test_fast_overreported_finish_is_not_success(self):
        # A2-2373: FINISH reporting MORE blocks than expected is a mismatch,
        # exactly like a short write; the fast path must not claim success.
        path = self.image(8)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', path], short_write=9)
        self.assertEqual(rc, 1, out + err)
        self.assertIn('the Apple wrote 9 blocks of 8', out)
        self.assertNotIn('written in', out)

    def test_fast_stats_report_effective_window_after_fallback(self):
        # A2-2373: after rewinds narrow the window to one, --stats must report
        # the effective window (1), not the requested one (8).
        path = self.image(64)
        rc, out, err, _ = self.run_tool(
            ['--unit', '2', '--fast', '--stats', path], drop={2: 1, 20: 1})
        self.assertEqual(rc, 0, out + err)
        self.assert_identical(path, out)
        self.assertIn('back to one datagram', out)
        self.assertEqual(int(self.stats(out)['window']), 1)

    def test_window_cuts_measured_round_trip_time(self):
        # 128 KiB = 128 datagrams; 4 ms of network each way, answers delivered on a timer.
        # A2-2046: window 32 (the protocol maximum) keeps the comparison to four network
        # rounds, so per-round host scheduling under load cannot dominate the fixed 4 ms
        # of modeled latency; the structural speedup is ~32x, the floor stays meaningful.
        # A2-3549: compare the tool's own transfer time ("written in ... s"), not the
        # subprocess wall clock.  The wall clock also includes Python startup/launch,
        # which under the parallel pr-qualify host-scripts pool inflated the fast leg
        # (0.971 s vs 0.197 s, 4.9x on 3ab809d6) while the transfer itself was unchanged.
        path = self.image(256)
        rc, out, err, _ = self.run_tool(['--unit', '2', path], rtt=0.004)
        self.assertEqual(rc, 0, out + err)
        slow = self.elapsed(out)
        rc, out, err, _ = self.run_tool(['--unit', '2', '--window', '32', path], rtt=0.004)
        self.assertEqual(rc, 0, out + err)
        fast = self.elapsed(out)
        self.assert_identical(path, out)
        self.assertGreater(fast, 0)
        print('  round trip 4 ms, 128 KiB: window 1 %.3f s, window 32 %.3f s (%.1fx)'
              % (slow, fast, slow / fast))
        self.assertGreater(slow, fast * 5)


if __name__ == '__main__':
    unittest.main(verbosity=1)
