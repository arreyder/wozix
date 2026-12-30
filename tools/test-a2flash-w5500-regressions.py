#!/usr/bin/env python3
"""A2-2464 HOST regressions for a2flash, CoGS Slot-6/W5500 probes, and A2BENCH wiring.

Pure host: loopback UDP/TCP sockets only, no hardware, no /dev/ttyUSB0, no MAME,
no guest/kernel/SDK/firmware build.  Covers strict --/--json/endpoint validation,
fail-closed Unit-1/error/timeout paths, fast/window/no-CRC framing, W5500/CoGS
probe and codec edge cases, and host-gate wiring.
"""
import ast
import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import types
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2benchctl  # noqa: E402
import a2cogs_slot6 as cogs  # noqa: E402
import a2flash  # noqa: E402
import a2w5500 as w5  # noqa: E402

TOOL = os.path.join(ROOT, 'tools', 'a2flash.py')
MAC = '02:a2:00:00:00:30'
IP = '192.0.2.197'
SUBNET = '255.255.255.0'
GATEWAY = '192.0.2.1'


class MiniApple:
    """Small scripted UDP Apple for CLI/framing/failure regressions."""

    def __init__(self, mode='ok'):
        self.mode = mode
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.05)
        self.port = self.sock.getsockname()[1]
        self.stop = False
        self.starts = []
        self.data = {}
        self.got = []
        self.start = None
        self.expect = 0
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def reply(self, kind, seq, body, to):
        try:
            self.sock.sendto(a2flash.frame(kind, seq, body), to)
        except OSError:
            pass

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
                unit, flags, first, blocks = struct.unpack('<BBHH', body)
                self.starts.append((unit, flags, first, blocks))
                if self.mode == 'refuse_nocrc' and flags & a2flash.FL_NOCRC:
                    self.reply('E', seq, bytes((1, 0, 0, 0)), to)
                    continue
                if self.mode == 'refuse_code2' and flags & a2flash.FL_NOCRC:
                    self.reply('E', seq, bytes((2, 0, 0, 0)), to)
                    continue
                self.start = (unit, flags, first, blocks)
                if self.mode == 'short_start':
                    self.reply('A', seq, bytes((0,)), to)
                    continue
                self.reply('A', seq, bytes((0, blocks & 255, (blocks >> 8) & 255, 0)), to)
            elif kind == 'D':
                if self.mode == 'short_e_seq':
                    self.reply('E', seq, bytes((6, 0)), to)
                    continue
                if self.start is None:
                    continue
                if seq == self.expect:
                    self.data[seq] = body
                    self.expect += 1
                    self.reply('A', seq, b'', to)
                elif seq < self.expect:
                    self.reply('A', seq, b'', to)
                else:
                    self.reply('E', seq, bytes((6, 0, self.expect & 255,
                                                (self.expect >> 8) & 255)), to)
            elif kind == 'F' and self.start is not None:
                n = min(self.expect * 2, self.start[3])
                self.reply('A', seq, bytes((0, n & 255, (n >> 8) & 255)), to)

    def image(self):
        return b''.join(self.data[i] for i in range(self.expect))

    def close(self):
        if self.stop:
            return
        self.stop = True
        try:
            self.thread.join(2)
        except RuntimeError:
            pass
        self.sock.close()


class A2FlashCliRegressions(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def image(self, blocks=5, name='image.po'):
        path = os.path.join(self.tmp.name, name)
        data = bytes((i * 11 + (i >> 9)) & 255 for i in range(blocks * 512))
        with open(path, 'wb') as f:
            f.write(data)
        return path, data

    def apple(self, **kwargs):
        apple = MiniApple(**kwargs)
        self.addCleanup(apple.close)
        return apple

    def run_cli(self, args, *, port=None, timeout='0.3', retries='3', cwd=None):
        argv = [sys.executable, '-I', '-B', TOOL]
        if port is not None:
            argv += ['--host', '127.0.0.1', '--port', str(port),
                     '--timeout', timeout, '--retries', retries]
        argv += list(args)
        return subprocess.run(argv, capture_output=True, text=True, timeout=30,
                              cwd=cwd or ROOT)

    def blind_udp(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.bind(('127.0.0.1', 0))
        self.addCleanup(sock.close)
        return sock

    def assert_invalid_json(self, run, needle):
        self.assertEqual(run.returncode, 2, run.stdout + run.stderr)
        lines = run.stdout.splitlines()
        self.assertEqual(len(lines), 1, run.stdout)
        doc = json.loads(lines[0])
        self.assertEqual((doc['schema'], doc['ok'], doc['status']),
                         (a2flash.RESULT_SCHEMA, False, 'invalid'))
        self.assertIn(needle, doc['error'])
        self.assertIn('a2flash:', run.stderr)
        self.assertNotIn('usage:', run.stderr)
        return doc

    def test_separator_stops_option_scan_and_abbreviated_json_frames_errors(self):
        path, _ = self.image(2)
        # --json after -- is a literal image operand: --timeout validation is
        # still plain CLI, not the --json machine envelope.
        run = self.run_cli(['--unit', '2', '--timeout', '0', '--', '--json'], cwd=self.tmp.name)
        self.assertEqual(run.returncode, 2)
        self.assertEqual(run.stdout, '')
        self.assertIn('usage:', run.stderr)
        # --js is an accepted abbreviation of --json and must frame validation errors.
        run = self.run_cli(['--unit', '2', '--timeout', '0', '--js', path])
        self.assert_invalid_json(run, '--timeout')
        missing = os.path.join(self.tmp.name, 'missing.po')
        run = self.run_cli(['--unit', '2', '--j', missing])
        self.assert_invalid_json(run, 'missing.po')
        # A valid image literally named --json flashes without enabling JSON mode.
        apple = self.apple()
        _, data = self.image(5, '--json')
        run = self.run_cli(['--unit', '2', '--', '--json'], port=apple.port, cwd=self.tmp.name)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertEqual(apple.image(), data)
        self.assertFalse(run.stdout.lstrip().startswith('{'))

    def test_empty_and_malformed_endpoint_tokens_fail_before_io(self):
        path, _ = self.image(1)
        cases = [
            (['--unit', '2', '--json', '--host', '', path], '--host'),
            (['--unit', '2', '--json', '--host', 'bad host', path], '--host'),
            (['--unit', '2', '--json', '--cogs', '--bind', '', path], '--bind'),
            (['--unit', '2', '--json', '--cogs', '--bind', 'bad\tbind', path], '--bind'),
            (['--unit', '2', '--json', '--launch', '--bench', '', '--payload', path, path], '--bench'),
            (['--unit', '2', '--json', '--launch', '--bench', '127.0.0.1',
              '--payload', path, path], '--bench'),
            (['--unit', '2', '--json', '--launch', '--bench', '127.0.0.1:0',
              '--payload', path, path], '--bench'),
            (['--unit', '2', '--json', '--launch', '--bench', '127.0.0.1:65536',
              '--payload', path, path], '--bench'),
            (['--unit', '2', '--json', '--bench', '', path], '--bench'),
        ]
        for args, needle in cases:
            with self.subTest(args=args):
                self.assert_invalid_json(self.run_cli(args), needle)

    def test_unit1_guard_fails_closed_with_fast_json_prefix_and_no_datagram(self):
        path, _ = self.image(1)
        monitor = self.blind_udp()
        monitor.settimeout(0.05)
        run = self.run_cli(['--unit', '1', '--fast', '--js', path],
                           port=monitor.getsockname()[1], timeout='0.05', retries='1')
        self.assert_invalid_json(run, '--allow-unit1')
        with self.assertRaises(socket.timeout):
            monitor.recvfrom(2048)

    def test_fast_window_and_no_crc_roundtrip_framing(self):
        path, data = self.image(5)
        for args, want_flags in (
            (['--unit', '2', '--fast', '--win', '4', '--json', path], a2flash.FL_NOCRC),
            (['--unit', '2', '--no-crc', '--window=4', '--json', path], a2flash.FL_NOCRC),
            (['--unit', '2', '--window', '4', '--json', path], 0),
        ):
            with self.subTest(args=args):
                apple = self.apple()
                run = self.run_cli(args, port=apple.port)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                doc = json.loads(run.stdout)
                self.assertTrue(doc['ok'])
                self.assertEqual(doc['window_requested'], 4)
                self.assertEqual(doc['window_effective'], 4)
                self.assertEqual(apple.starts, [(2, want_flags, 0, 5)])
                self.assertEqual(apple.image(), data)
                self.assertEqual(apple.got[0], ('S', 0))
                self.assertEqual(apple.got[-1], ('F', 3))
                apple.close()

    def test_no_crc_fallback_only_on_bad_request_else_fail_closed(self):
        path, data = self.image(5)
        apple = self.apple(mode='refuse_nocrc')
        run = self.run_cli(['--unit', '2', '--fast', '--json', path], port=apple.port)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        doc = json.loads(run.stdout)
        self.assertTrue(doc['ok'])
        self.assertTrue(doc['no_crc_requested'])
        self.assertFalse(doc['no_crc'])
        self.assertEqual(apple.starts, [(2, a2flash.FL_NOCRC, 0, 5), (2, 0, 0, 5)])
        self.assertEqual(apple.image(), data)
        apple.close()

        apple = self.apple(mode='refuse_code2')
        run = self.run_cli(['--unit', '2', '--no-crc', '--json', path], port=apple.port)
        self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
        doc = json.loads(run.stdout)
        self.assertEqual((doc['ok'], doc['status']), (False, 'refused'))
        self.assertIn('unit refused', doc['error'])
        self.assertEqual(len(apple.starts), 1)
        self.assertEqual(apple.image(), b'')
        apple.close()

    def test_short_answers_and_timeout_fail_closed(self):
        path, _ = self.image(2)
        for mode, needle in (('short_start', 'short START'),
                             ('short_e_seq', 'short E_SEQ')):
            with self.subTest(mode=mode):
                apple = self.apple(mode=mode)
                run = self.run_cli(['--unit', '2', '--json', path], port=apple.port)
                self.assertEqual(run.returncode, 1, run.stdout + run.stderr)
                doc = json.loads(run.stdout)
                self.assertEqual((doc['ok'], doc['status']), (False, 'refused'))
                self.assertIn(needle, doc['error'])
                self.assertEqual(apple.image(), b'')
                apple.close()

        blind = self.blind_udp()
        run = self.run_cli(['--unit', '2', '--json', path],
                           port=blind.getsockname()[1], timeout='0.05', retries='2')
        self.assertEqual(run.returncode, 3, run.stdout + run.stderr)
        doc = json.loads(run.stdout)
        self.assertEqual((doc['ok'], doc['status']), (False, 'no_answer'))
        self.assertIn('no answer', doc['error'])
        self.assertEqual(doc['retries'], 2)


class A2FlashFramingRegressions(unittest.TestCase):
    def test_frame_parse_boundaries_and_corruption(self):
        for kind, seq, body in (
            ('D', 0, b''), ('D', 0xFFFF, bytes(range(256)) * 8),
            ('S', 1, struct.pack('<BBHH', 2, 0, 0, 65535)),
        ):
            raw = a2flash.frame(kind, seq, body)
            self.assertEqual(a2flash.parse(raw), (kind, seq, body))
            self.assertIsNone(a2flash.parse(raw[:-1]))
            self.assertIsNone(a2flash.parse(raw + b'\x00'))
        raw = a2flash.frame('D', 7, b'abc')
        for pos in (0, 1, 2, 4, 6, 8, len(raw) - 1):
            bad = bytearray(raw)
            bad[pos] ^= 1
            self.assertIsNone(a2flash.parse(bytes(bad)), pos)
        self.assertIsNone(a2flash.parse(b'AF\x00' * 3))

    def test_afstream_splits_resyncs_and_enforces_limit(self):
        first = a2flash.frame('D', 1, b'one')
        second = a2flash.frame('D', 2, b'two')
        stream = a2flash.AfStream()
        got = []
        mixed = b'noiseA' + first + b'\xAA' + second + b'tail'
        for part in (mixed[:7], mixed[7:13], mixed[13:len(mixed) - 2], mixed[-2:]):
            got.extend(stream.feed(part))
        self.assertEqual(got, [('D', 1, b'one'), ('D', 2, b'two')])
        bad_crc = bytearray(first)
        bad_crc[-1] ^= 1
        self.assertEqual(stream.feed(bytes(bad_crc) + second), [('D', 2, b'two')])
        limited = a2flash.AfStream(limit=2)
        self.assertEqual(limited.feed(first + second), [])
        self.assertEqual(limited.feed(a2flash.frame('D', 9, b'ab')),
                         [('D', 9, b'ab')])

    def test_start_flags_select_unit1_and_no_crc_independently(self):
        def flags(unit, allow, nocrc):
            return a2flash.start_flags(types.SimpleNamespace(
                unit=unit, allow_unit1=allow, no_crc=nocrc))
        self.assertEqual(flags(1, False, False), 0)
        self.assertEqual(flags(1, True, False), a2flash.FL_UNIT1)
        self.assertEqual(flags(2, True, False), 0)
        self.assertEqual(flags(1, False, True), a2flash.FL_NOCRC)
        self.assertEqual(flags(1, True, True), a2flash.FL_UNIT1 | a2flash.FL_NOCRC)
        self.assertEqual(flags(3, True, True), a2flash.FL_NOCRC)


class W5500ProbeRegressions(unittest.TestCase):
    def test_integer_ip_mac_and_buffer_traps_fail_closed(self):
        for value in (4, -1, True, False, None, 1.5):
            with self.assertRaises(w5.W5500Error, msg=repr(value)):
                w5._ipv4_bytes(value, 'IP')
        self.assertEqual(w5._ipv4_bytes('192.0.2.197', 'IP'), b'\xc0\x00\x02\xc5')
        self.assertEqual(w5._ipv4_bytes(b'\xc0\x00\x02\xc5', 'IP'), b'\xc0\x00\x02\xc5')
        for mac in (0, 1, True, '+2:00:5e:10:20:30', '-0:00:5e:10:20:30',
                    '0g:00:5e:10:20:30', '02:00:5e:10:20', '01' + MAC[2:],
                    ':'.join(['00'] * 6), ':'.join(['ff'] * 6)):
            with self.assertRaises(w5.W5500Error, msg=repr(mac)):
                w5._mac_bytes(mac)
        self.assertEqual(w5._mac_bytes('02-a2-00-00-00-30'), b'\x02\xa2\x00\x00\x00\x30')
        self.assertEqual(w5._mac_bytes(MAC.upper()), b'\x02\xa2\x00\x00\x00\x30')

        dev = w5.W5500Device()
        before = (bytes(dev.common), bytes(dev.sreg[0]), bytes(dev.sreg[1]), dev.link_up)
        with self.assertRaises(w5.W5500Error):
            w5.slot6_configure(dev, MAC, 4, SUBNET, GATEWAY)
        after = (bytes(dev.common), bytes(dev.sreg[0]), bytes(dev.sreg[1]), dev.link_up)
        self.assertEqual(before, after)

    def test_slot6_probe_short_and_bad_type_phy_reads_fail_closed(self):
        dev = w5.W5500Device()
        w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY)

        def reader(phy_value):
            def read(bsb, addr, length):
                if (bsb, addr) == (w5.BSB_COMMON, w5.REG_PHYCFGR):
                    if isinstance(phy_value, Exception):
                        raise phy_value
                    return phy_value
                return dev.read(bsb, addr, length)
            return read

        for phy_value, needle in ((b'', 'PHYCFGR'), (b'\xbf\x00', 'PHYCFGR'),
                                  (b'\x04', 'PHY link down')):
            info = w5.slot6_probe(reader(phy_value))
            self.assertFalse(info['ok'], repr(phy_value))
            self.assertIn(needle, info['reason'])
        good = w5.slot6_probe(reader(b'\xbf'))
        self.assertTrue(good['ok'], good)
        self.assertEqual((good['version'], good['phycfgr'], good['link_up']), (4, 191, True))
        for bad in (None, 'x', True, RuntimeError('boom'), w5.W5500Timeout('spi timeout')):
            with self.subTest(bad=repr(bad)):
                info = w5.slot6_probe(reader(bad))
                self.assertFalse(info['ok'])
                self.assertIn('PHYCFGR read failed', info['reason'])

    def test_macraw_configuration_is_prevalidated_without_mutation(self):
        dev = w5.W5500Device()
        w5.slot6_configure(dev, MAC, IP, SUBNET, GATEWAY)

        def snapshot():
            return [(dev.read8(w5.bsb_socket_reg(n), w5.SR_RXBUF_SIZE),
                     dev.read8(w5.bsb_socket_reg(n), w5.SR_TXBUF_SIZE),
                     dev.socket_status(n)) for n in range(w5.W5500_SOCKETS)]

        before = snapshot()
        for args in ((1, 16, 16), (0, True, 16), (0, 16, False),
                     (0, 3, 16), (0, 65536, 16)):
            with self.subTest(args=args):
                with self.assertRaises(w5.W5500Error):
                    dev.slot6_configure_macraw(*args)
                self.assertEqual(snapshot(), before)
        self.assertTrue(dev.slot6_configure_macraw(0, 1, 16))
        self.assertEqual(dev.socket_status(0), w5.SR_MACRAW)
        self.assertEqual(dev.read8(w5.bsb_socket_reg(0), w5.SR_RXBUF_SIZE), 1)

    def test_send_socket_recovery_rolls_back_and_clears_stale_timeout(self):
        dev = w5.W5500Device()
        reg = w5.bsb_socket_reg(1)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(1, w5.CMD_OPEN)
        dev.command(1, w5.CMD_CONNECT)
        dev.link_up = False
        dev.common[w5.REG_PHYCFGR] = w5.PHYCFGR_LINK_DOWN
        self.assertFalse(dev.send_socket(1, b'first'))
        self.assertEqual(dev.tx_frames[1], [])
        self.assertTrue(dev.socket_irq(1) & w5.IR_TIMEOUT)
        self.assertEqual(dev.read16(reg, w5.SR_TX_WR), 0)
        dev.link_up = True
        dev.common[w5.REG_PHYCFGR] = w5.PHYCFGR_LINK_UP
        self.assertTrue(dev.send_socket(1, b'second'))
        self.assertEqual(dev.tx_frames[1], [b'second'])
        self.assertTrue(dev.socket_irq(1) & w5.IR_SEND_OK)
        self.assertFalse(dev.socket_irq(1) & w5.IR_TIMEOUT)

    def test_spi_frame_write16_and_payload_type_traps(self):
        for value in (4, True, False, None):
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                w5.spi_frame(w5.BSB_COMMON, False, 0, value)
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                w5.parse_spi_frame(value)
        self.assertEqual(w5.spi_frame(w5.BSB_COMMON, False, 0, b'\x01\x02'),
                         b'\x00\x00\x00\x01\x02')
        self.assertEqual(w5.spi_frame(w5.BSB_COMMON, False, 0, 'ab'),
                         b'\x00\x00\x00ab')
        with self.assertRaises(w5.W5500FrameError):
            w5.spi_header(w5.BSB_COMMON, 1, 0)
        for kwargs in ({'fail_at': True}, {'fail_at': -2}, {'force_miso': True},
                       {'force_miso': 256}, {'connect_mode': 'bogus'}):
            with self.subTest(kwargs=kwargs):
                with self.assertRaises(w5.W5500Error):
                    w5.W5500Device(**kwargs)
        dev = w5.W5500Device()
        for value in (True, False, 0, -1, '2'):
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                dev.read(w5.BSB_COMMON, w5.REG_VERSIONR, value)
        for value in (True, False, 1.5, 'x'):
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                dev.write16(w5.BSB_COMMON, w5.REG_SIPR, value)
        reg = w5.bsb_socket_reg(1)
        dev.write8(reg, w5.SR_MR, w5.MR_TCP)
        dev.command(1, w5.CMD_OPEN)
        for value in (4, True, None):
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                dev.queue_tx(1, value)
            with self.assertRaises(w5.W5500FrameError, msg=repr(value)):
                dev.peer_send(1, value)


class CoGSHostProbeRegressions(unittest.TestCase):
    def test_codecs_reject_integer_bool_payloads_and_bad_ports(self):
        bad_calls = [
            lambda: cogs.frame(cogs.OP_PING, 4),
            lambda: cogs.frame(True, b''),
            lambda: cogs.frame(256, b''),
            lambda: cogs.send_payload(0, 4),
            lambda: cogs.send_payload(True, b'x'),
            lambda: cogs.connect_payload(True, 80, 'host'),
            lambda: cogs.connect_payload(0, True, 'host'),
            lambda: cogs.connect_payload(0, 0, 'host'),
            lambda: cogs.connect_payload(0, 65536, 'host'),
            lambda: cogs.connect_payload(0, 80, 4),
            lambda: cogs.connect_payload(0, 80, 'host', flags=True),
            lambda: cogs.connect_payload(0, 80, 'host', flags=256),
            lambda: cogs.parse_ping(4),
            lambda: cogs.parse_status(9),
            lambda: cogs.decode_cardcfg(22),
            lambda: cogs.parse_result(1),
            lambda: cogs.parse_cardcfg_get_reply(23),
            lambda: cogs.parse_connected(2),
            lambda: cogs.parse_send_ack(2),
            lambda: cogs.parse_data(1),
            lambda: cogs.parse_closed(2),
            lambda: cogs.parse_error(3),
        ]
        for i, call in enumerate(bad_calls):
            with self.subTest(i=i):
                with self.assertRaises(ValueError):
                    call()
        self.assertEqual(cogs.parse_ping(b'\x01\x02\x03\xff'),
                         {'fw_major': 1, 'fw_minor': 2, 'proto': 3, 'caps': 255})
        self.assertEqual(cogs.connect_payload(0, 6504, '192.0.2.1'),
                         b'\x00\x00h\x19\x09192.0.2.1')

    def test_card_model_socket_and_payload_validation(self):
        stream = cogs.FrameStream()
        for value in (4, True, None):
            with self.assertRaises(ValueError, msg=repr(value)):
                stream.feed(value)
        self.assertEqual(cogs.FrameStream().feed(cogs.frame(cogs.OP_PING)),
                         [(cogs.OP_PING, b'')])
        card = cogs.CogsCard(host_ip='192.0.2.1')
        for call in (lambda: card.peer_send(-1, b'x'),
                     lambda: card.peer_send(4, b'x'),
                     lambda: card.sent_data(-1),
                     lambda: card.socket_state(4),
                     lambda: card.sent_data(True),
                     lambda: card.write(4),
                     lambda: card.timer_probe_pollution(3)):
            with self.subTest(call=call):
                with self.assertRaises(ValueError):
                    call()
        card.command(cogs.OP_CONNECT, cogs.connect_payload(0, 6504, '192.0.2.1'))
        card.drain_frames()
        for value in (4, True, None):
            with self.assertRaises(ValueError, msg=repr(value)):
                card.peer_send(0, value)
        card.peer_send(0, b'hello')
        frames = card.drain_frames()
        self.assertEqual(frames[0][0], cogs.EV_DATA)
        self.assertEqual(cogs.parse_data(frames[0][1]),
                         {'sock': 0, 'data': b'hello'})
        self.assertEqual(card.socket_state(0), 'connected')
        card.timer_probe_pollution(b'\xFF\x00')
        self.assertEqual(card.timer_probe_bytes, 2)

    def test_probe_registers_and_probe_card_fail_closed(self):
        valid = {cogs.REG_ID: cogs.CARD_ID, cogs.REG_STATUS: 0x40,
                 cogs.REG_VERSION: cogs.REG_VERSION_4}
        self.assertEqual(cogs.probe_registers(valid.__getitem__),
                         (True, 'ok', cogs.REG_VERSION_4))
        self.assertEqual(cogs.probe_registers(lambda off: valid[off], samples=1),
                         (True, 'ok', cogs.REG_VERSION_4))
        for samples in (0, True, 1025):
            with self.assertRaises(ValueError, msg=repr(samples)):
                cogs.probe_registers(valid.__getitem__, samples=samples)
        for reader in (lambda off: (_ for _ in ()).throw(RuntimeError('boom')),
                       lambda off: None, lambda off: 'bad'):
            with self.subTest(reader=reader):
                ok, reason, version = cogs.probe_registers(reader)
                self.assertFalse(ok)
                self.assertIn('register read failed', reason)
                self.assertIsNone(version)
        card = cogs.CogsCard()
        out = cogs.probe_card(lambda off: (_ for _ in ()).throw(RuntimeError('boom')), card)
        self.assertFalse(out['ok'])
        self.assertIn('register read failed', out['reason'])
        self.assertIsNone(out['ping'])
        self.assertIsNone(out['caps'])


class A2BenchAndWiringRegressions(unittest.TestCase):
    def test_cogs_listener_bind_failure_closes_socket_cleanly(self):
        holder = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        holder.bind(('127.0.0.1', 0))
        holder.listen(1)
        self.addCleanup(holder.close)
        port = holder.getsockname()[1]
        with self.assertRaises(OSError):
            a2flash.CogsApple('127.0.0.1', port, 0.05, 1)

    def test_a2bench_host_capability_and_assets_present(self):
        self.assertEqual(a2benchctl.CAP_COGS, 32)
        self.assertEqual(a2benchctl.CAPS[32], 'CoGS')
        for rel in ('tools/a2benchctl.py', 'scripts/test-a2benchctl.py',
                    'scripts/check-a2bench.py', 'tools/a2cogs_slot6.py',
                    'tools/a2w5500.py', 'tools/a2flash.py'):
            with self.subTest(rel=rel):
                self.assertTrue(os.path.isfile(os.path.join(ROOT, rel)), rel)

    def test_regression_suite_is_wired_and_documented(self):
        needle = 'test-a2flash-w5500-regressions.py'
        for rel in ('scripts/test-trunk-ci.sh', 'scripts/test-host-scripts.sh',
                    'tools/Makefile'):
            with self.subTest(rel=rel):
                if rel == 'scripts/test-trunk-ci.sh' and not os.path.isfile(os.path.join(ROOT, rel)):
                    continue
                with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
                    self.assertIn(needle, f.read())
        for rel, needles in (
            ('docs/architecture/a2bench-12-fast-flash.md',
             ('A2-2464', 'test-a2flash-w5500-regressions.py', '--bind', '--bench',
              'printable ASCII')),
            ('docs/architecture/a2cogs-slot6-transport.md',
             ('A2-2464', 'test-a2flash-w5500-regressions.py', 'PHYCFGR', 'MACRAW')),
        ):
            with self.subTest(rel=rel):
                with open(os.path.join(ROOT, rel), encoding='utf-8') as f:
                    text = f.read()
                for item in needles:
                    self.assertIn(item, text)

    def test_suite_imports_only_stdlib_and_host_tools(self):
        path = os.path.abspath(__file__)
        with open(path, encoding='utf-8') as f:
            tree = ast.parse(f.read(), path)
        allowed = {'ast', 'json', 'os', 'socket', 'struct', 'subprocess', 'sys',
                   'tempfile', 'threading', 'time', 'types', 'unittest',
                   'a2benchctl', 'a2cogs_slot6', 'a2flash', 'a2w5500'}
        found = set()
        for node in ast.walk(tree):
            if isinstance(node, ast.Import):
                found.update(alias.name.split('.')[0] for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                found.add(node.module.split('.')[0])
        self.assertEqual(found - allowed, set())


if __name__ == '__main__':
    unittest.main()
