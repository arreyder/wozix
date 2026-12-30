#!/usr/bin/env python3
"""A2-944: tests of tools/a2benchctl.py, the host side of a2bench, against a device written here.

No Apple in this one: a model of a2bench's protocol (a2bench.h) answers on a UDP socket and on a
pseudo-terminal, and the tool is run as a process against it. What is tested is the tool: framing
and CRC (against a2pxed.py's, the same wire), the repeat-until-answered discipline with every kind
of bad answer (lost, corrupted, stale, duplicated, damaged by line noise), a repeated RUN that must
not run twice, chunked PEEK/POKE/OUTPUT with their checks, BOOT --unit (A2-1301: the unit on the
wire, its ACK and its refusals), the exit codes, the serial line's resync (noise, an echo, a frame
in pieces), `reboot --wait`, and the usage errors.
"""
import json
import os
import pty
import select
import socket
import struct
import subprocess
import sys
import threading
import time
import tty
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOLS = os.environ.get('A2BENCH_TOOLS', os.path.join(ROOT, 'tools'))     # (a mutant of the tool, in the tests of the tool)
sys.path.insert(0, TOOLS)
sys.path.append(os.path.join(ROOT, 'tools'))
import a2benchctl as ctl  # noqa: E402
import a2pxed  # noqa: E402

TOOL = os.path.join(TOOLS, 'a2benchctl.py')


class Model:
    """a2bench's protocol, in Python: what a frame does to memory, and the answer. A request that is
    repeated (same seq, type and CRC as the last) is answered from the cache, not run again."""

    def __init__(self):
        self.main = bytearray(0x10000)
        self.aux = bytearray(0x10000)
        self.runs = []
        self.run_result = (0x2A, 7, 9, 0x35, b'HELLO\r')
        self.out = b''
        self.commands = 0
        self.last = {}
        self.chained = []
        self.rebooted = 0
        self.boots = []
        self.fail_crc = False           # answer POKE with a wrong CRC
        self.bad_peek_crc = False       # answer PEEK with a wrong data CRC (the frame's own is right)
        self.pokes = []                 # (space, flags, addr, length) of every POKE
        self.data_max = 255
        self.caps = 0x1F

    def answer(self, frame):
        ptype, seq, body = ctl.parse(frame)
        key = (seq, ptype, frame[-2:])
        if self.last.get('key') == key:
            return self.last['reply']
        self.commands += 1
        reply = self.run(ptype, seq, body)
        self.last = {'key': key, 'reply': reply}
        return reply

    def run(self, ptype, seq, b):
        if ptype == ctl.BC_PING:
            return ctl.build(ctl.BR_PONG, seq, b)
        if ptype == ctl.BC_INFO:
            return ctl.build(ctl.BR_INFO, seq, struct.pack('<BBBBBBHHHHHIHHI', 1, 1, self.caps, 5, 3, 2, 0x8000, 0xBEFF,
                                                           0x0800, 0x7FFF, 255, self.commands, 0, 0, 99))
        if ptype == ctl.BC_PEEK:
            space, addr, n = struct.unpack('<BHH', b)
            if not 1 <= n <= self.data_max:
                return ctl.build(ctl.BR_ERROR, seq, bytes([3]) + b'peek refused')
            mem = self.aux if space else self.main
            data = bytes(mem[addr:addr + n])
            crc = ctl.crc16(data) ^ (1 if self.bad_peek_crc else 0)
            return ctl.build(ctl.BR_DATA, seq, struct.pack('<BHHH', space, addr, n, crc) + data)
        if ptype == ctl.BC_POKE:
            space, flags, addr = struct.unpack_from('<BBH', b)
            data = b[4:]
            self.pokes.append((space, flags, addr, len(data)))
            if not 1 <= len(data) <= self.data_max:
                return ctl.build(ctl.BR_ERROR, seq, bytes([3]) + b'poke refused')
            mem = self.aux if space else self.main
            mem[addr:addr + len(data)] = data
            crc = ctl.crc16(bytes(mem[addr:addr + len(data)]))
            if self.fail_crc:
                crc ^= 1
            return ctl.build(ctl.BR_ACK, seq, struct.pack('<BHHH', space, addr, len(data), crc))
        if ptype == ctl.BC_RUN:
            flags, addr, a, x, y = struct.unpack('<BHBBB', b)
            self.runs.append((addr, a, x, y))
            ra, rx, ry, rp, out = self.run_result
            self.out = out
            return ctl.build(ctl.BR_RUN, seq, struct.pack('<BBBBHH', ra, rx, ry, rp, len(out), 0) + out[:128])
        if ptype == ctl.BC_OUTPUT:
            off, n = struct.unpack('<HH', b)
            data = self.out[off:off + n]
            return ctl.build(ctl.BR_OUT, seq, struct.pack('<HHH', off, n, ctl.crc16(data)) + data)
        if ptype == ctl.BC_CHAIN:
            self.chained.append(tuple(b))
            return ctl.build(ctl.BR_ACK, seq, b)
        if ptype == ctl.BC_BOOT:
            unit = b[0] if len(b) == 1 else 0
            if not 1 <= unit <= 8:
                return ctl.build(ctl.BR_ERROR, seq, bytes([3]) + b'unit 1-8')
            self.boots.append(unit)
            return ctl.build(ctl.BR_ACK, seq, bytes([unit]))
        if ptype == ctl.BC_REBOOT:
            self.rebooted += 1
            return ctl.build(ctl.BR_ACK, seq, b'\x01\x05\x00')
        return ctl.build(ctl.BR_ERROR, seq, bytes([2]) + b'unknown command')


class UdpDevice(threading.Thread):
    """The model on a UDP socket, with faults: drop the next N requests, spoil the next N answers
    (flip a bit), send a stale answer (an old seq) before the real one, send every answer twice."""

    def __init__(self, model):
        super().__init__(daemon=True)
        self.model = model
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        self.drop = self.spoil = 0
        self.stale = self.twice = self.silent = False
        self.seen = 0
        self.stop = False

    def run(self):
        while not self.stop:
            try:
                data, addr = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            self.seen += 1
            if self.silent:
                continue
            if self.drop:
                self.drop -= 1
                continue
            try:
                reply = self.model.answer(data)
            except ctl.PacketError:
                continue
            if self.stale:
                self.sock.sendto(ctl.build(ctl.BR_PONG, 1, b'old'), addr)
            if self.spoil:
                self.spoil -= 1
                reply = reply[:10] + bytes([reply[10] ^ 1]) + reply[11:]
            self.sock.sendto(reply, addr)
            if self.twice:
                self.sock.sendto(reply, addr)


class PtyDevice(threading.Thread):
    """The model on a pty: bytes in, frames found the way the device finds them, answers out. Noise
    before an answer, an echo of every byte, and answers in pieces are options."""

    def __init__(self, model):
        super().__init__(daemon=True)
        self.model = model
        self.master, slave = pty.openpty()
        tty.setraw(self.master)
        tty.setraw(slave)
        self.slave = slave                      # held open
        self.path = os.ttyname(slave)
        self.noise = b''
        self.echo = False
        self.pieces = 0
        self.stop = False
        self.buf = bytearray()
        self.seen = 0

    def run(self):
        while not self.stop:
            r, _, _ = select.select([self.master], [], [], 0.1)
            if not r:
                continue
            try:
                data = os.read(self.master, 4096)
            except OSError:
                continue
            if self.echo:
                os.write(self.master, data)
            self.buf += data
            while True:
                at = self.buf.find(b'A2')
                if at < 0:                      # half the magic may be here already (--pace)
                    del self.buf[:len(self.buf) - 1 if self.buf[-1:] == b'A' else len(self.buf)]
                    break
                del self.buf[:at]
                if len(self.buf) < 8:
                    break
                total = 8 + struct.unpack_from('<H', self.buf, 6)[0] + 2
                if len(self.buf) < total:
                    break
                frame = bytes(self.buf[:total])
                del self.buf[:total]
                try:
                    reply = self.model.answer(frame)
                except ctl.PacketError:
                    del self.buf[:0]
                    continue
                self.seen += 1
                out = self.noise + reply
                if self.pieces:
                    step = max(1, len(out) // self.pieces)
                    for i in range(0, len(out), step):
                        os.write(self.master, out[i:i + step])
                        time.sleep(0.02)
                else:
                    os.write(self.master, out)


def cli(*args, timeout=30):
    r = subprocess.run([sys.executable, '-I', '-B', TOOL, *args], capture_output=True, timeout=timeout)
    return r.returncode, r.stdout, r.stderr.decode()


class Wire(unittest.TestCase):
    def test_framing_is_a2pxeds(self):
        for body in (b'', b'x', bytes(range(256)) + bytes(8)):
            for t in (0x20, 0x27, 0x3F):
                f = ctl.build(t, 0xBEEF, body)
                self.assertEqual(f, a2pxed.build(t, 0xBEEF, body))
                self.assertEqual(ctl.parse(f), a2pxed.parse(f))

    def test_every_bad_frame(self):
        good = ctl.build(0x24, 7, bytes(40))
        for bad in (good[:5], b'', b'B2' + good[2:], good[:-1], good + b'\0'):
            with self.assertRaises(ctl.PacketError):
                ctl.parse(bad)
        for bit in range(len(good) * 8):
            d = bytearray(good)
            d[bit // 8] ^= 1 << bit % 8
            with self.assertRaises(ctl.PacketError):
                ctl.parse(bytes(d))

    def test_addresses(self):
        self.assertEqual([ctl.parse_int(s) for s in ('0x2000', '8192', '$2000', ' $c000 ')], [0x2000, 8192, 0x2000, 0xC000])


class OverUdp(unittest.TestCase):
    def setUp(self):
        self.model = Model()
        self.dev = UdpDevice(self.model)
        self.dev.start()
        self.addCleanup(self.stop)

    def stop(self):
        self.dev.stop = True
        self.dev.join()
        self.dev.sock.close()

    def ctl(self, *args, retries='4', timeout='0.2'):
        return cli('--udp', '127.0.0.1:%d' % self.dev.port, '--retries', retries, '--timeout', timeout, *args)

    def test_ping_and_info(self):
        rc, out, err = self.ctl('ping', '--size', '30', '--count', '2')
        self.assertEqual((rc, out.count(b'pong from UDP')), (0, 2), err)
        rc, out, err = self.ctl('info')
        self.assertEqual(rc, 0, err)
        self.assertIn(b'answering on UDP', out)
        self.assertIn(b'W5100, SSC, enhanced //e, aux memory, 80 columns', out)
        self.assertIn(b'free RAM $0800-$7FFF', out)
        rc, out, err = self.ctl('info', '--json')
        j = json.loads(out)
        self.assertEqual((j['boot_slot'], j['w5100_slot'], j['ssc_slot'], j['free_ram'], j['max_data']), (5, 3, 2, [0x800, 0x7FFF], 255))

    def test_info_reports_cogs_capability_bit(self):
        self.model.caps = 0x3F
        rc, out, err = self.ctl('info')
        self.assertEqual(rc, 0, err)
        self.assertIn(b'80 columns, CoGS', out)
        rc, out, err = self.ctl('info', '--json')
        self.assertEqual(rc, 0, err)
        j = json.loads(out)
        self.assertIn('CoGS', j['capabilities'])
        self.assertEqual(len(j['capabilities']), 6)
        self.assertEqual(ctl.CAP_COGS, 32)

    def test_peek_poke_round_trips_in_chunks(self):
        data = bytes((i * 7 + 1) & 255 for i in range(700))
        rc, out, err = self.ctl('poke', '0x2000', data.hex())
        self.assertEqual(rc, 0, err)
        self.assertEqual(bytes(self.model.main[0x2000:0x2000 + 700]), data)
        sent = self.dev.seen
        rc, out, err = self.ctl('peek', '$2000', '700', '--raw')
        self.assertEqual((rc, out), (0, data))
        self.assertEqual(self.dev.seen - sent, 3, 'three requests of at most 255 bytes')
        rc, out, err = self.ctl('peek', '0x2000', '20')
        self.assertEqual(out.decode().splitlines()[0][:16], '2000: 01 08 0F 1')

    def test_aux_is_another_memory(self):
        self.ctl('poke', '0x3000', 'aabbcc')
        self.ctl('poke', '0x3000', '112233', '--aux')
        self.assertEqual(bytes(self.model.main[0x3000:0x3003]), b'\xaa\xbb\xcc')
        self.assertEqual(bytes(self.model.aux[0x3000:0x3003]), b'\x11\x22\x33')
        rc, out, _ = self.ctl('peek', '0x3000', '3', '--aux', '--raw')
        self.assertEqual(out, b'\x11\x22\x33')

    def test_a_poke_that_did_not_stick_is_an_error(self):
        self.model.fail_crc = True
        rc, out, err = self.ctl('poke', '0x2000', '0102')
        self.assertEqual(rc, 1)
        self.assertIn('not what was sent', err)

    def test_load_and_run(self):
        import tempfile
        with tempfile.NamedTemporaryFile(suffix='.bin') as f:
            f.write(bytes(range(200)) * 3)
            f.flush()
            rc, out, err = self.ctl('run', f.name, '--addr', '$2000', '--entry', '$2010', '--args', '1,2,3')
        self.assertEqual(rc, 0, err)
        self.assertEqual(out, b'HELLO\n')
        self.assertIn('A=$2A X=$07 Y=$09 P=$35', err)
        self.assertEqual(self.model.runs, [(0x2010, 1, 2, 3)])
        self.assertEqual(bytes(self.model.main[0x2000:0x2000 + 600]), bytes(range(200)) * 3)

    def test_run_propagates_a_when_asked(self):
        rc, out, err = self.ctl('runat', '$2000', '--propagate')
        self.assertEqual(rc, 0x2A)
        rc, out, err = self.ctl('runat', '$2000')
        self.assertEqual(rc, 0)

    def test_long_output_is_fetched_in_pieces(self):
        text = bytes(0xC1 + (i % 26) for i in range(500))
        self.model.run_result = (0, 0, 0, 0x30, text)
        rc, out, err = self.ctl('runat', '$2000')
        self.assertEqual((rc, out), (0, bytes(b & 0x7F for b in text)), err)
        self.assertIn('500 bytes of output', err)

    def test_a_peek_whose_data_crc_is_wrong_is_an_error(self):
        self.model.bad_peek_crc = True
        rc, out, err = self.ctl('peek', '0x2000', '16', '--raw')
        self.assertEqual(rc, 1)
        self.assertIn('does not check', err)

    def test_the_limits_of_a_frame_are_kept(self):
        # the device takes at most 255 data bytes a frame: a request of 256 is refused by it
        data = bytes(range(256)) * 3
        rc, out, err = self.ctl('poke', '0x2000', data.hex())
        self.assertEqual(rc, 0, err)
        self.assertTrue(all(n <= 255 for _, _, _, n in self.model.pokes), self.model.pokes)
        self.assertEqual(sum(n for _, _, _, n in self.model.pokes), 768)
        self.assertEqual(self.ctl('peek', '0x2000', '768', '--raw')[1], data)

    def test_unsafe_and_aux_reach_the_device(self):
        self.ctl('poke', '0x0010', '01')
        self.ctl('poke', '0x0010', '01', '--unsafe')
        self.ctl('poke', '0x0010', '01', '--aux', '--unsafe')
        self.assertEqual([(sp, fl) for sp, fl, _, _ in self.model.pokes], [(0, 0), (0, 1), (1, 1)])

    def test_reboot_wait_does_not_believe_a_device_that_never_went(self):
        rc, out, err = self.ctl('reboot', '--wait', '1.5')
        self.assertEqual(rc, 3, (out, err))
        self.assertIn('did not come back', err)

    def test_chain_and_reboot(self):
        self.assertEqual(self.ctl('chainboot', '--slot', '5')[0], 0)
        self.assertEqual(self.ctl('chainboot', '--addr', '$4000')[0], 0)
        self.assertEqual(self.model.chained, [(1, 5, 0), (2, 0, 0x40)])
        self.assertEqual(self.ctl('reboot')[0], 0)
        self.assertEqual(self.model.rebooted, 1)

    def test_boot_unit(self):
        rc, out, err = self.ctl('boot', '--unit', '2')
        self.assertEqual(rc, 0, err)
        self.assertIn(b'booting unit 2', out)
        self.assertEqual(self.model.boots, [2])

    def test_a_repeated_boot_is_answered_from_the_cache(self):
        self.dev.spoil = 2                     # both answers damaged: the request is repeated twice
        rc, out, err = self.ctl('boot', '--unit', '2')
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.model.boots, [2], 'the unit was read once')

    def test_a_refused_boot_is_exit_1(self):
        rc, out, err = self.ctl('boot', '--unit', '9')
        self.assertEqual(rc, 2, err)           # refused by the tool before it is sent
        self.assertIn('--unit', err)
        orig = self.model.run

        def refuse(ptype, seq, b):
            if ptype == ctl.BC_BOOT:
                return ctl.build(ctl.BR_ERROR, seq, bytes([7]) + b'read failed')
            return orig(ptype, seq, b)
        self.model.run = refuse
        rc, out, err = self.ctl('boot', '--unit', '5')
        self.assertEqual(rc, 1)
        self.assertIn('read failed (7)', err)

    def test_reboot_wait_sees_it_go_and_come_back(self):
        def blip():
            time.sleep(0.4)
            self.dev.silent = True
            time.sleep(0.8)
            self.dev.silent = False
        # the answer to REBOOT, then silence, then it is back
        orig = self.model.run

        def run(ptype, seq, b):
            r = orig(ptype, seq, b)
            if ptype == ctl.BC_REBOOT:
                threading.Thread(target=blip, daemon=True).start()
            return r
        self.model.run = run
        rc, out, err = self.ctl('reboot', '--wait', '15')
        self.assertEqual(rc, 0, err)
        self.assertIn(b'is back', out)

    def test_no_answer_is_exit_3_after_the_repeats(self):
        self.dev.silent = True
        t0 = time.monotonic()
        rc, out, err = self.ctl('ping', retries='3', timeout='0.15')
        self.assertEqual(rc, 3)
        self.assertIn('no answer', err)
        self.assertEqual(self.dev.seen, 4, 'the request and three repeats')
        self.assertLess(time.monotonic() - t0, 5)

    def test_a_lost_request_is_asked_again(self):
        self.dev.drop = 2
        rc, out, err = self.ctl('ping')
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.dev.seen, 3)

    def test_a_damaged_answer_is_not_believed(self):
        self.dev.spoil = 2
        rc, out, err = self.ctl('info')
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.dev.seen, 3)

    def test_a_repeated_run_is_run_once(self):
        # the answer is spoiled twice: the request is repeated twice; the device runs it once
        self.dev.spoil = 2
        rc, out, err = self.ctl('runat', '$2000')
        self.assertEqual(rc, 0, err)
        self.assertEqual(len(self.model.runs), 1)
        self.assertEqual(self.dev.seen, 3)

    def test_stale_and_doubled_answers_are_ignored(self):
        self.dev.stale = True
        self.dev.twice = True
        for i in range(4):
            rc, out, err = self.ctl('peek', '0x2000', '4', '--raw')
            self.assertEqual((rc, out), (0, bytes(4)), err)
            rc, out, err = self.ctl('ping', '--size', '3')        # the stale answer is a PONG, as this reply is
            self.assertEqual(rc, 0, err)

    def test_device_errors_are_exit_1(self):
        orig = self.model.run

        def refuse(ptype, seq, b):
            if ptype == ctl.BC_POKE:
                return ctl.build(ctl.BR_ERROR, seq, bytes([4]) + b'poke refused')
            return orig(ptype, seq, b)
        self.model.run = refuse
        rc, out, err = self.ctl('poke', '0x9000', '00')
        self.assertEqual(rc, 1)
        self.assertIn('protected (4): poke refused', err)

    def test_usage_errors_are_exit_2(self):
        for args in (('peek', 'zzz', '4'), ('poke', '0x2000'), ('poke', '0x2000', '01', '--file', 'x'),
                     ('poke', '0x2000', 'xyz'), ('ping', '--size', '65'), ('chainboot', '--slot', '8'),
                     ('boot', '--unit', '0'), ('boot', '--unit', '9'),
                     ('runat', '$2000', '--args', '1,2'), ('runat', '$2000', '--args', '1,2,300'),
                     ('--udp', 'nowhere', 'ping'), ('--serial', '/dev/null/x', 'ping')):
            rc, out, err = cli(*args)
            self.assertEqual(rc, 2, (args, err))


class Pace(unittest.TestCase):
    """--pace (A2-958): bytes one at a time, so far apart."""

    def setUp(self):
        self.master, slave = pty.openpty()
        tty.setraw(self.master)
        tty.setraw(slave)
        self.slave, self.path = slave, os.ttyname(slave)
        self.addCleanup(os.close, self.master)
        self.addCleanup(os.close, slave)

    def arrivals(self, pace, data):
        """The sizes and times the bytes of one send arrive in."""
        link = ctl.SerialLink(self.path, 19200, pace)
        self.addCleanup(link.close)
        got = []
        done = threading.Event()

        def read():
            total = 0
            while total < len(data) and select.select([self.master], [], [], 5)[0]:
                chunk = os.read(self.master, 4096)
                got.append((len(chunk), time.monotonic()))
                total += len(chunk)
            done.set()

        threading.Thread(target=read, daemon=True).start()
        began = time.monotonic()
        link.send(data)
        self.assertTrue(done.wait(10))
        return got, time.monotonic() - began

    def test_paced_bytes_are_apart(self):
        got, took = self.arrivals(5.0, bytes(range(40)))
        self.assertEqual(sum(n for n, _ in got), 40)
        self.assertGreaterEqual(took, 39 * 0.005)
        self.assertGreater(len(got), 30, got)               # one at a time, not one write

    def test_unpaced_is_one_write(self):
        got, took = self.arrivals(0.0, bytes(range(200)))
        self.assertEqual(sum(n for n, _ in got), 200)
        self.assertLess(took, 0.5)

    def test_bad_pace_is_exit_2(self):
        for bad in ('-1', '101', 'nan', 'inf', 'fast', ''):
            rc, _, err = cli('--serial', self.path, '--pace', bad, 'ping')
            self.assertEqual(rc, 2, (bad, err))
        rc, _, err = cli('--pace', '2', 'ping')
        self.assertEqual(rc, 2, err)
        self.assertIn('--serial', err)

    def test_a_paced_request_is_answered(self):
        model = Model()
        dev = PtyDevice(model)
        dev.start()
        self.addCleanup(lambda: setattr(dev, 'stop', True))
        rc, out, err = cli('--serial', dev.path, '--pace', '2', 'ping', '--size', '16')
        self.assertEqual(rc, 0, err)


class OverSerial(unittest.TestCase):
    def setUp(self):
        self.model = Model()
        self.dev = PtyDevice(self.model)
        self.dev.start()
        self.addCleanup(self.stop)

    def stop(self):
        self.dev.stop = True
        self.dev.join()
        os.close(self.dev.master)
        os.close(self.dev.slave)

    def ctl(self, *args, retries='4', timeout='0.5'):
        return cli('--serial', self.dev.path, '--retries', retries, '--timeout', timeout, *args)

    def test_the_commands(self):
        rc, out, err = self.ctl('info')
        self.assertEqual(rc, 0, err)
        self.assertIn(b'answering on UDP', out)             # (the model says UDP; the framing is what is tested)
        data = bytes(range(256)) * 2
        self.assertEqual(self.ctl('poke', '0x2000', data.hex())[0], 0)
        rc, out, err = self.ctl('peek', '0x2000', '512', '--raw')
        self.assertEqual((rc, out), (0, data), err)
        rc, out, err = self.ctl('runat', '$2000')
        self.assertEqual((rc, out), (0, b'HELLO\n'))
        rc, out, err = self.ctl('boot', '--unit', '3')
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.model.boots, [3])

    def test_noise_before_an_answer(self):
        self.dev.noise = b'\x00\xff A2 junk A\x01A2\x07\x00'
        rc, out, err = self.ctl('ping', '--size', '20')
        self.assertEqual(rc, 0, err)

    def test_the_line_echoes(self):
        self.dev.echo = True
        rc, out, err = self.ctl('info')
        self.assertEqual(rc, 0, err)

    def test_a_false_header_before_the_answer(self):
        # "A2" and a length that wants 48 bytes, then the whole answer: the answer is found in what
        # the line holds, not waited for after the false frame
        self.dev.noise = b'A2\x20\x00\x01\x00\x30\x00'
        rc, out, err = self.ctl('ping', '--size', '8')
        self.assertEqual(rc, 0, err)

    def test_an_answer_in_pieces(self):
        self.dev.pieces = 5
        rc, out, err = self.ctl('peek', '0x2000', '100', '--raw')
        self.assertEqual((rc, out), (0, bytes(100)), err)

    def test_no_answer(self):
        self.dev.stop = True
        self.dev.join()
        rc, out, err = cli('--serial', self.dev.path, '--retries', '2', '--timeout', '0.2', 'ping')
        self.assertEqual(rc, 3, err)
        self.dev = PtyDevice(self.model)                   # for the cleanup
        self.dev.start()

    def test_bauds(self):
        for baud in ('9600', '19200', '38400', '115200'):
            rc, out, err = cli('--serial', self.dev.path, '--baud', baud, 'ping')
            self.assertEqual(rc, 0, (baud, err))
        rc, out, err = cli('--serial', self.dev.path, '--baud', '12345', 'ping')
        self.assertEqual(rc, 2)


if __name__ == '__main__':
    unittest.main(verbosity=1)
