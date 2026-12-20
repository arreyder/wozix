#!/usr/bin/env python3
"""HOST tests for the A2CoGS Slot-6 transport design (A2-2201).

Two layers:
  * tools/a2cogs_slot6.py -- probe, wire codec and deterministic card model
    against docs/hardware/a2cogs/techref.md (firmware 1.51).
  * tools/a2flash.py --cogs -- the host side of AF-over-CoGS-TCP against a
    scripted TCP Apple, including pipelining, --no-crc, safe fallback,
    refusal/short-write/mute exits and fragmented/coalesced stream framing.

0 hardware, 0 MAME, 127.0.0.1 TCP only.
"""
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
import a2cogs_slot6 as cogs  # noqa: E402

TOOL = os.path.join(ROOT, 'tools', 'a2flash.py')


class ProbeTests(unittest.TestCase):
    def test_good_probe_requires_stable_id_version_status(self):
        regs = {cogs.REG_STATUS: 0x50, cogs.REG_ID: 0xA2, cogs.REG_VERSION: 0x04}
        ok, why, ver = cogs.probe_registers(lambda off: regs[off])
        self.assertTrue(ok, why)
        self.assertEqual((why, ver), ('ok', 4))

    def test_empty_slot_and_w5100_and_changing_version_rejected(self):
        # Empty slot: floating bus reads $FF everywhere.
        ok, why, _ = cogs.probe_registers(lambda off: 0xFF)
        self.assertFalse(ok)
        self.assertIn('not $A2', why)
        # W5100 in Slot 6: +5 is an address byte, not the CoGS ID.
        w5100 = {cogs.REG_STATUS: 0x03, cogs.REG_ID: 0x04, cogs.REG_VERSION: 0x00}
        ok, why, _ = cogs.probe_registers(lambda off: w5100[off])
        self.assertFalse(ok)
        self.assertIn('W5100', why)
        # Status floating $FF fails even when ID happens to be $A2.
        regs = {cogs.REG_STATUS: 0xFF, cogs.REG_ID: 0xA2, cogs.REG_VERSION: 0x04}
        ok, _, _ = cogs.probe_registers(lambda off: regs[off])
        self.assertFalse(ok)
        # VERSION 0, $FF, $A2 and non-steady values are all invalid.
        for bad in (0x00, 0xFF, 0xA2):
            regs = {cogs.REG_STATUS: 0x50, cogs.REG_ID: 0xA2, cogs.REG_VERSION: bad}
            ok, _, _ = cogs.probe_registers(lambda off, r=regs: r[off])
            self.assertFalse(ok, hex(bad))
        seq = iter([0x04] * 7 + [0x05])
        regs = {cogs.REG_STATUS: 0x50, cogs.REG_ID: 0xA2}
        ok, why, _ = cogs.probe_registers(lambda off: regs[off] if off != cogs.REG_VERSION else next(seq))
        self.assertFalse(ok)
        self.assertIn('steady', why)

    def test_ping_caps_and_transport_priority(self):
        ping = bytes((1, 51, 4, 0xFF))
        self.assertTrue(cogs.ping_caps_net(ping))
        self.assertFalse(cogs.ping_caps_net(bytes((1, 51, 4, cogs.CAP_HASH))))
        self.assertEqual(cogs.parse_ping(ping),
                         {'fw_major': 1, 'fw_minor': 51, 'proto': 4, 'caps': 0xFF})
        self.assertEqual(cogs.reply_op(cogs.OP_PING), 0x80)
        self.assertEqual(cogs.reply_op(cogs.OP_HASH), 0xB0)
        self.assertEqual(cogs.select_transport(True, True, True), 'cogs')
        self.assertEqual(cogs.select_transport(False, True, True), 'w5100')
        self.assertEqual(cogs.select_transport(False, False, True), 'ssc')
        self.assertIsNone(cogs.select_transport(False, False, False))


class WireTests(unittest.TestCase):
    def test_frame_header_is_little_endian_and_bounded(self):
        self.assertEqual(cogs.frame(cogs.OP_PING), b'\x00\x00\x00')
        f = cogs.frame(cogs.OP_CONNECT, b'abc')
        self.assertEqual(f[:3], b'\x10\x03\x00')
        self.assertEqual(len(cogs.frame(cogs.OP_HASH, b'\x00' * 2048)), 2051)
        with self.assertRaises(ValueError):
            cogs.frame(cogs.OP_HASH, b'\x00' * 2049)

    def test_connect_send_close_match_techref(self):
        c = cogs.connect_frame(2, 6504, '192.0.2.1')
        self.assertEqual(c[:3], b'\x10\x0e\x00')       # 1+1+2+1+9 = 14
        self.assertEqual(c[3:], b'\x02\x00\x68\x19\x09' + b'192.0.2.1')
        self.assertEqual(cogs.send_frame(1, b'hello')[3:], b'\x01hello')
        self.assertEqual(cogs.close_frame(3), b'\x12\x01\x00\x03')
        for bad in (-1, 4):
            with self.assertRaises(ValueError):
                cogs.connect_payload(bad, 6504, 'x')
            with self.assertRaises(ValueError):
                cogs.send_payload(bad, b'x')
        with self.assertRaises(ValueError):
            cogs.send_payload(0, b'x' * 2048)          # total frame would exceed 2048
        with self.assertRaises(ValueError):
            cogs.connect_payload(0, 0, 'x')
        with self.assertRaises(ValueError):
            cogs.connect_payload(0, 6504, '')

    def test_decoders_validate_shapes(self):
        self.assertEqual(cogs.parse_connected(b'\x02\x00'), {'sock': 2, 'result': 0})
        self.assertEqual(cogs.parse_send_ack(b'\x01\x00'), {'sock': 1, 'result': 0})
        self.assertEqual(cogs.parse_data(b'\x03abc'), {'sock': 3, 'data': b'abc'})
        self.assertEqual(cogs.parse_closed(b'\x00\x00'), {'sock': 0, 'reason': 0})
        self.assertEqual(cogs.parse_error(b'\xff\x0a\x03bad'),
                         {'sock': 255, 'code': 10, 'message': 'bad'})
        for bad in (b'\x00', b'\x00\x00\x00\x00'):
            with self.assertRaises(ValueError):
                cogs.parse_connected(bad)
        with self.assertRaises(ValueError):
            cogs.parse_data(b'')
        with self.assertRaises(ValueError):
            cogs.parse_data(b'\x00' + b'x' * 1025)
        with self.assertRaises(ValueError):
            cogs.parse_error(b'\xff\x0a\x05bad')

    def test_frame_stream_handles_byte_at_a_time_and_multiple_frames(self):
        a = cogs.frame(0x80, b'1234')
        b = cogs.frame(0x9A, b'\x01\x00')
        raw = a + b
        dec = cogs.FrameStream()
        got = []
        for i in range(len(raw)):
            got.extend(dec.feed(raw[i:i + 1]))
        self.assertEqual(got, [(0x80, b'1234'), (0x9A, b'\x01\x00')])
        self.assertEqual(dec.feed(b''), [])
        # One feed with both frames, and a partial frame left buffered.
        dec2 = cogs.FrameStream()
        c = cogs.frame(0x9A, b'\x01\x00')
        self.assertEqual(dec2.feed(raw + c[:3]), [(0x80, b'1234'), (0x9A, b'\x01\x00')])
        self.assertEqual(dec2.feed(c[3:]), [(0x9A, b'\x01\x00')])


class CardModelTests(unittest.TestCase):
    def setUp(self):
        self.card = cogs.CogsCard()

    def test_ping_probe_and_resync_after_timer_probe(self):
        self.card.timer_probe_pollution(b'\xFF\x00\xFF')
        self.card.resync()
        self.card.command(cogs.OP_PING)
        frames = self.card.drain_frames()
        self.assertEqual(frames, [(0x80, bytes((1, 51, 4, 0xFF)))])
        # Without the resync the stray bytes poison the parser: a BAD_FRAME event.
        self.card.timer_probe_pollution(b'\xFF')
        self.card.command(cogs.OP_PING)
        kinds = [op for op, _ in self.card.drain_frames()]
        self.assertIn(cogs.EV_ERROR, kinds)

    def test_connect_send_close_socket_path(self):
        self.card.command(cogs.OP_CONNECT, cogs.connect_payload(2, 6504, '192.0.2.1'))
        self.assertEqual(self.card.drain_frames(), [(cogs.EV_CONNECTED, b'\x02\x00')])
        self.assertEqual(self.card.socket_state(2), 'connected')
        self.card.command(cogs.OP_SEND, cogs.send_payload(2, b'AF-frame'))
        self.assertEqual(self.card.drain_frames(), [(cogs.EV_SEND_ACK, b'\x02\x00')])
        self.assertEqual(self.card.sent_data(2), b'AF-frame')
        # Inbound TCP bytes become 1..1024-byte DATA events, split at 1024.
        payload = bytes(range(256)) * 9                    # 2304 bytes
        self.card.peer_send(2, payload)
        got = self.card.drain_frames()
        self.assertEqual(len(got), 3)
        self.assertTrue(all(op == cogs.EV_DATA for op, _ in got))
        self.assertEqual([len(p) for _, p in got], [1025, 1025, 257])
        self.assertEqual(b''.join(p[1:] for _, p in got), payload)
        self.assertEqual(cogs.parse_data(got[0][1])['sock'], 2)
        self.card.command(cogs.OP_CLOSE, bytes((2,)))
        self.assertEqual(self.card.drain_frames(), [(cogs.EV_CLOSED, b'\x02\x00')])
        self.assertEqual(self.card.socket_state(2), 'closed')

    def test_refusals_and_bad_frames(self):
        # Wrong host/port -> CONNECTED nonzero (refused), socket stays closed.
        self.card.command(cogs.OP_CONNECT, cogs.connect_payload(0, 1234, '192.0.2.1'))
        self.assertEqual(self.card.drain_frames(), [(cogs.EV_CONNECTED, b'\x00\x04')])
        # SEND on a closed socket -> SEND_ACK result 8, no data delivered.
        self.card.command(cogs.OP_SEND, cogs.send_payload(0, b'x'))
        self.assertEqual(self.card.drain_frames(), [(cogs.EV_SEND_ACK, b'\x00\x08')])
        self.assertEqual(self.card.sent_data(0), b'')
        # Unsupported opcode -> ERROR sock $FF code 11.
        self.card.command(0x7E, b'')
        op, payload = self.card.drain_frames()[0]
        self.assertEqual(op, cogs.EV_ERROR)
        self.assertEqual(cogs.parse_error(payload)['sock'], 0xFF)
        self.assertEqual(cogs.parse_error(payload)['code'], cogs.ERR_UNSUPPORTED)
        # Oversize header -> BAD_FRAME (10), parser resynchronises on next byte.
        self.card.write(b'\x30\x01\x08')                   # length 2049
        op, payload = self.card.drain_frames()[0]
        self.assertEqual((op, cogs.parse_error(payload)['code']), (cogs.EV_ERROR, 10))
        self.card.resync()
        self.card.command(cogs.OP_PING)
        self.assertEqual(self.card.drain_frames()[0][0], 0x80)

    def test_soft_reset_drops_sockets_and_fifos(self):
        self.card.command(cogs.OP_CONNECT, cogs.connect_payload(1, 6504, '192.0.2.1'))
        self.card.drain_frames()
        self.card.peer_send(1, b'queued')
        self.card.drain_frames()
        self.card.soft_reset()
        self.assertEqual(self.card.socket_state(1), 'closed')
        self.assertEqual(self.card.drain_frames(), [])
        self.assertEqual(self.card.sync, 1)


class AfOverCogsTests(unittest.TestCase):
    """The Slot-6 design contract: AF frames travel as an AF byte stream over
    CoGS TCP (SEND/DATA), not as UDP datagrams; boundaries survive arbitrary
    CoGS chunking because the AF header carries length and CRC-16."""

    def test_af_frames_survive_cogs_send_chunking_and_data_events(self):
        card = cogs.CogsCard()
        card.command(cogs.OP_CONNECT, cogs.connect_payload(0, 6504, '192.0.2.1'))
        self.assertEqual(card.drain_frames(), [(cogs.EV_CONNECTED, b'\x00\x00')])
        frames = [a2flash.frame('A', 0, b'\x00\x40\x06\x00\x01'),
                  a2flash.frame('A', 1, b''),
                  a2flash.frame('D', 0, bytes(range(256)) * 4)]
        wire = b''.join(frames)
        # Host->card direction: SEND payload cap 2047; feed through card parser.
        max_send = cogs.MAX_SEND_DATA
        for i in range(0, len(wire), max_send):
            card.command(cogs.OP_SEND, cogs.send_payload(0, wire[i:i + max_send]))
            self.assertEqual(card.drain_frames(), [(cogs.EV_SEND_ACK, b'\x00\x00')])
        self.assertEqual(card.sent_data(0), wire)
        # Parse the delivered byte stream back into AF frames.
        fs = a2flash.AfStream()
        got = []
        for i in range(0, len(wire), 7):               # arbitrary fragmentation
            got.extend(fs.feed(wire[i:i + 7]))
        self.assertEqual(got, [('A', 0, b'\x00\x40\x06\x00\x01'),
                               ('A', 1, b''),
                               ('D', 0, bytes(range(256)) * 4)])
        # Card->host direction: peer_send splits at 1024-byte CoGS DATA events.
        reply_wire = b''.join(frames[1:])
        card.peer_send(0, reply_wire)
        evs = card.drain_frames()
        self.assertTrue(all(op == cogs.EV_DATA for op, _ in evs))
        self.assertTrue(all(len(p) <= 1025 for _, p in evs))
        fs2 = a2flash.AfStream()
        got2 = []
        for _, payload in evs:
            got2.extend(fs2.feed(cogs.parse_data(payload)['data']))
        self.assertEqual(got2, [('A', 1, b''), ('D', 0, bytes(range(256)) * 4)])

    def test_af_stream_rejects_garbage_and_bad_crc_and_finds_next_frame(self):
        good = a2flash.frame('A', 7, b'\x00\x01\x02')
        bad = bytearray(a2flash.frame('A', 8, b'abcdef'))
        bad[-1] ^= 0xFF
        fs = a2flash.AfStream()
        got = []
        raw = b'noise' + b'\xaf' + bytes(bad[1:]) + b'xx' + good
        for i in range(0, len(raw), 3):
            got.extend(fs.feed(raw[i:i + 3]))
        self.assertEqual(got, [('A', 7, b'\x00\x01\x02')])
        # A length field larger than the AF cap is skipped, not buffered forever.
        fs2 = a2flash.AfStream()
        self.assertEqual(fs2.feed(b'AFD\x00\x00\x00\xff\x7f' + good), [('A', 7, b'\x00\x01\x02')])
        # A trailing 'A' is kept across a chunk split, then completes the frame.
        fs3 = a2flash.AfStream()
        self.assertEqual(fs3.feed(b'zz' + good[:1]), [])
        self.assertEqual(fs3.feed(good[1:]), [('A', 7, b'\x00\x01\x02')])
        fs4 = a2flash.AfStream()
        self.assertEqual(fs4.feed(good[:-1]), [])
        self.assertEqual(fs4.feed(good[-1:]), [('A', 7, b'\x00\x01\x02')])


def free_port():
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.bind(('127.0.0.1', 0))
    port = s.getsockname()[1]
    s.close()
    return port


class TcpFakeApple(threading.Thread):
    """A scripted Apple on a TCP connection: AF frames in, AF frames out."""

    def __init__(self, port, refuse_nocrc=False, mute=False, short_write=None,
                 split=False, garbage=False):
        super().__init__(daemon=True)
        self.port = port
        self.refuse_nocrc = refuse_nocrc
        self.mute = mute
        self.short_write = short_write
        self.split = split
        self.garbage = garbage
        self.stop = False
        self.conn = None
        self.starts = []
        self.data = {}
        self.expect = 0
        self.start_req = None
        self.error = None

    def send_reply(self, raw):
        if self.split:
            for i in range(0, len(raw), 3):
                self.conn.sendall(raw[i:i + 3])
                time.sleep(0.0005)
        else:
            self.conn.sendall(raw)

    def handle(self, kind, seq, body):
        raw = b''
        if self.garbage:
            raw += b'junk\x00not-a-frame'
            self.garbage = False
        if kind == 'S':
            self.start_req = tuple(body[0:6]) if len(body) >= 6 else None
            if self.start_req is not None:
                self.starts.append(struct.unpack('<BBHH', body[:6]))
            if self.refuse_nocrc and len(body) >= 2 and (body[1] & a2flash.FL_NOCRC):
                raw += a2flash.frame('E', 0, bytes((1, 0, 0, 0)))
            else:
                raw += a2flash.frame('A', 0, bytes((0, 0x40, 6, 0, 1)))
            return raw
        if kind == 'D':
            if self.mute:
                return raw
            self.data[seq] = body
            self.expect = max(self.expect, seq + 1)
            raw += a2flash.frame('A', seq, b'')
            return raw
        if kind == 'F':
            if self.mute:
                return raw
            if self.short_write is not None:
                n = self.short_write
            else:
                n = min(self.expect * 2, self.starts[-1][3] if self.starts else 0)
            raw += a2flash.frame('A', seq, bytes((0, n & 255, n >> 8)))
            return raw
        return raw

    def run(self):
        deadline = time.monotonic() + 5.0
        while not self.stop:
            try:
                self.conn = socket.create_connection(('127.0.0.1', self.port), timeout=0.2)
                break
            except OSError:
                if time.monotonic() > deadline:
                    self.error = 'could not connect to a2flash --cogs'
                    return
                time.sleep(0.01)
        if self.conn is None:
            return
        self.conn.settimeout(0.05)
        framer = a2flash.AfStream()
        try:
            while not self.stop:
                try:
                    chunk = self.conn.recv(4096)
                except socket.timeout:
                    continue
                except OSError:
                    break
                if not chunk:
                    break
                replies = b''
                for kind, seq, body in framer.feed(chunk):
                    replies += self.handle(kind, seq, body)
                if replies:
                    self.send_reply(replies)
        except OSError:
            pass
        finally:
            try:
                self.conn.close()
            except OSError:
                pass

    def close(self):
        self.stop = True
        if self.conn is not None:
            try:
                self.conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
        self.join(2)


class A2FlashCogsCliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()

    def tearDown(self):
        self.tmp.cleanup()

    def image(self, blocks):
        path = os.path.join(self.tmp.name, 'i%d.po' % blocks)
        with open(path, 'wb') as f:
            f.write(bytes((i * 11 + (i >> 9)) & 255 for i in range(blocks * 512)))
        return path

    def run_cogs(self, args, fake_kw=None, unit='2', start_fake=True, timeout=0.3, retries=4):
        port = free_port()
        fake = TcpFakeApple(port, **(fake_kw or {}))
        if start_fake:
            fake.start()
        try:
            cmd = [sys.executable, '-I', '-B', TOOL, '--cogs', '--bind', '127.0.0.1',
                   '--port', str(port), '--timeout', str(timeout), '--retries', str(retries),
                   '--unit', unit, *args]
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=30)
        finally:
            if start_fake:
                fake.close()
        return r, fake

    def assert_identical(self, path, fake, out):
        with open(path, 'rb') as f:
            expected = f.read()
        got = b''.join(fake.data[i] for i in range(fake.expect))
        self.assertEqual(got, expected, out)

    def test_cogs_tcp_writes_an_image_byte_identically(self):
        path = self.image(5)
        r, fake = self.run_cogs([path])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assert_identical(path, fake, r.stdout)
        self.assertEqual(fake.starts, [(2, 0, 0, 5)])
        self.assertIn('5 blocks written', r.stdout)

    def test_cogs_window_and_no_crc_match_default_bytes(self):
        path = self.image(64)
        r, fake = self.run_cogs(['--window', '8', '--no-crc', '--stats', path])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assert_identical(path, fake, r.stdout)
        self.assertEqual(fake.starts, [(2, a2flash.FL_NOCRC, 0, 64)])
        stats = dict(kv.split('=', 1) for kv in
                     [l for l in r.stdout.splitlines() if 'stats: ' in l][0].split('stats: ')[1].split()
                     if '=' in kv)
        self.assertEqual((stats['window'], stats['crc']), ('8', 'off'))
        self.assertGreaterEqual(fake.expect, 32)

    def test_cogs_no_crc_falls_back_when_apple_refuses(self):
        path = self.image(4)
        r, fake = self.run_cogs(['--no-crc', path], fake_kw={'refuse_nocrc': True})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assert_identical(path, fake, r.stdout)
        self.assertEqual([s[1] for s in fake.starts], [a2flash.FL_NOCRC, 0])
        self.assertIn('falling back', r.stdout)

    def test_cogs_stream_fragmentation_and_garbage_are_tolerated(self):
        path = self.image(48)
        r, fake = self.run_cogs(['--window', '8', path],
                                fake_kw={'split': True, 'garbage': True})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assert_identical(path, fake, r.stdout)

    def test_cogs_short_write_and_mute_fail_closed(self):
        path = self.image(4)
        r, fake = self.run_cogs([path], fake_kw={'short_write': 3})
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn('wrote 3 blocks of 4', r.stdout)
        # Mute after START: window mode must stop at --retries, exit 3.
        r, fake = self.run_cogs(['--window', '4', path], fake_kw={'mute': True},
                                timeout=0.15, retries=3)
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn('stopped answering', r.stdout)

    def test_cogs_no_connection_is_exit3_and_launch_or_unit1_refused(self):
        path = self.image(2)
        r, _ = self.run_cogs([path], start_fake=False, timeout=0.05, retries=2)
        self.assertEqual(r.returncode, 3, r.stdout + r.stderr)
        self.assertIn('no connection', r.stdout)
        r, _ = self.run_cogs(['--launch', path], start_fake=False)
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        r, _ = self.run_cogs([path], start_fake=False, unit='1')
        self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
        self.assertIn('--allow-unit1', r.stderr)


if __name__ == '__main__':
    unittest.main(verbosity=2)
