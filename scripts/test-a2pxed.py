#!/usr/bin/env python3
"""A2-935: tests of tools/a2pxed.py, the A2PXE network boot server.

usage: test-a2pxed.py [A2PXE_HOST_TEST]

No Apple in this one: the protocol as the server speaks it (build/parse, every kind of bad
datagram, HELLO/GET/DONE/BLKGET and every error), the payload rules (load window, entry,
chunking, re-reading the file at each HELLO, one transfer served from the copy its HELLO
took), the command line, and the server on a real UDP socket with a client written here from
the protocol text. With A2PXE_HOST_TEST (os/maux/a2pxe/host_test.c, built), the packets that
program makes with the loader's own C code are compared with these.
"""
import os
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2pxed as px  # noqa: E402

HOST_TEST = sys.argv.pop(1) if len(sys.argv) > 1 and not sys.argv[1].startswith('-') else None
CLIENT = ('192.0.2.2', 6503)
OTHER = ('192.0.2.77', 6503)


def rb(path):
    with open(path, 'rb') as f:
        return f.read()


def pattern(n, mul=7, add=3):
    return bytes((i * mul + add) & 255 for i in range(n))


def hello(name=b'', version=px.VERSION):
    return px.build(px.HELLO, 0, bytes([version, len(name)]) + name)


class Tmp(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def file(self, name, data):
        path = os.path.join(self.dir.name, name)
        with open(path, 'wb') as f:
            f.write(data)
        return path


class Wire(unittest.TestCase):
    def test_check_values(self):
        self.assertEqual(px.crc16(b'123456789'), 0x29B1)
        self.assertEqual(px.crc32(b'123456789'), 0xCBF43926)
        self.assertEqual(px.crc32(b''), 0)

    def test_round_trip(self):
        for body in (b'', b'x', pattern(1024)):
            pkt = px.build(px.DATA, 0xABCD, body)
            self.assertEqual(len(pkt), 8 + len(body) + 2)
            self.assertEqual(pkt[:2], b'A2')
            self.assertEqual(px.parse(pkt), (px.DATA, 0xABCD, body))

    def test_layout_is_little_endian(self):
        pkt = px.build(px.DATA, 0x1234, bytes(1024))
        self.assertEqual(pkt[2:8], bytes([4, 0, 0x34, 0x12, 0x00, 0x04]))

    def test_every_bad_datagram(self):
        good = px.build(px.DATA, 7, pattern(100))
        cases = {'short': good[:5], 'empty': b'', 'magic': b'B2' + good[2:],
                 'truncated': good[:-1], 'padded': good + b'\0', 'length': good[:6] + b'\x65' + good[7:]}
        for name, d in cases.items():
            with self.subTest(name):
                with self.assertRaises(px.PacketError):
                    px.parse(d)
        for bit in range(len(good) * 8):    # no single flipped bit passes
            bad = bytearray(good)
            bad[bit // 8] ^= 1 << bit % 8
            with self.assertRaises(px.PacketError, msg='bit %d' % bit):
                px.parse(bytes(bad))

    @unittest.skipUnless(HOST_TEST, 'no host_test binary given')
    def test_c_core_agrees(self):
        out = subprocess.run([HOST_TEST], capture_output=True, text=True, check=True).stdout
        vec = dict(re.findall(r'^VEC (\w+) (\w+)$', out, re.M))
        self.assertIn('PASS', out)
        self.assertEqual(vec['get5'], px.build(px.GET, 5).hex())
        self.assertEqual(vec['hello'], px.build(px.HELLO, 0, bytes([1, 4]) + b'boot').hex())
        self.assertEqual(vec['data1024'], px.build(px.DATA, 0x1234, pattern(1024)).hex())
        self.assertEqual(int(vec['crc32pat'], 16), px.crc32(pattern(1024)))
        self.assertEqual(int(vec['crc16pat'], 16), px.crc16(pattern(1024)))


class Protocol(Tmp):
    def server(self, data=b'hello apple', **kw):
        self.path = self.file('p.bin', data)
        return px.Server({'': self.path}, **kw)

    def fetch(self, srv, client=CLIENT):
        """The whole conversation, as the loader holds it: (manifest fields, payload bytes)."""
        (m,) = srv.handle(hello(), client)
        ptype, seq, body = px.parse(m)
        self.assertEqual((ptype, seq, len(body)), (px.MANIFEST, 0, 16))
        ver, flags, chunk, length, load, entry, crc = struct.unpack('<BBHIHHI', body)
        got = b''
        for i in range((length + chunk - 1) // chunk):
            (d,) = srv.handle(px.build(px.GET, i), client)
            t, s, b = px.parse(d)
            self.assertEqual((t, s), (px.DATA, i))
            got += b
        return (ver, flags, chunk, length, load, entry, crc), got

    def test_manifest_and_chunks(self):
        data = pattern(5000)
        srv = self.server(data, load=0x4000)
        (ver, flags, chunk, length, load, entry, crc), got = self.fetch(srv)
        self.assertEqual((ver, flags, chunk, length, load, entry), (1, 0, 1024, 5000, 0x4000, 0x4000))
        self.assertEqual(crc, zlib.crc32(data))
        self.assertEqual(got, data)

    def test_chunk_sizes_and_the_last_one(self):
        for size in (1, 99, 100, 101, 1023, 1024, 1025, 2048, 3000):
            for chunk in (1, 100, 512, 1024):
                if size // chunk > 70 and chunk < 100:
                    continue
                with self.subTest(size=size, chunk=chunk):
                    data = pattern(size, 5, 1)
                    srv = self.server(data, load=0x3000, entry=0x3000 + size - 1, chunk=chunk)
                    man, got = self.fetch(srv)
                    self.assertEqual(got, data)
                    self.assertEqual(man[2], chunk)
                    self.assertEqual(man[5], 0x3000 + size - 1)

    def test_load_window(self):
        top = px.LOAD_MAX - px.LOAD_MIN
        px.Payload(bytes(top), px.LOAD_MIN, px.LOAD_MIN, 1024)      # exactly fills it
        for what, args in (('below', (bytes(10), 0x2FFF, 0x2FFF, 1024)),
                           ('above', (bytes(top + 1), px.LOAD_MIN, px.LOAD_MIN, 1024)),
                           ('late', (bytes(100), px.LOAD_MAX - 99, px.LOAD_MAX - 99, 1024)),
                           ('entry before', (bytes(100), 0x4000, 0x3FFF, 1024)),
                           ('entry after', (bytes(100), 0x4000, 0x4064, 1024)),
                           ('empty', (b'', 0x4000, 0x4000, 1024)),
                           ('chunk 0', (bytes(10), 0x4000, 0x4000, 0)),
                           ('chunk big', (bytes(10), 0x4000, 0x4000, 1025))):
            with self.subTest(what), self.assertRaises(ValueError):
                px.Payload(*args)

    def test_errors(self):
        srv = self.server()
        def err(datagram, code, client=CLIENT):
            (r,) = srv.handle(datagram, client)
            t, s, b = px.parse(r)
            self.assertEqual(t, px.ERROR)
            self.assertEqual(b[0], code, b)
            return s, b
        self.assertEqual(err(px.build(px.GET, 3), px.E_BADREQ)[0], 3)      # before HELLO
        err(hello(version=9), px.E_VERSION)
        err(px.build(px.HELLO, 0, b'\x01'), px.E_BADREQ)                    # no name length
        err(px.build(px.HELLO, 0, b'\x01\x05ab'), px.E_BADREQ)              # name too short
        err(hello(b'x' * 33), px.E_BADREQ)
        err(hello(b'nosuch'), px.E_NOPAYLOAD)
        srv.handle(hello(), CLIENT)
        s, b = err(px.build(px.GET, 1), px.E_RANGE)                         # one chunk: 0 only
        self.assertEqual(s, 1)
        err(px.build(px.GET, 0, b'junk'), px.E_BADREQ)
        # another client has no session of its own
        err(px.build(px.GET, 0), px.E_BADREQ, OTHER)

    def test_garbage_gets_no_answer(self):
        srv = self.server()
        for d in (b'', b'x' * 10, b'A2' + bytes(40), px.build(px.HELLO, 0, b'\x01\x00')[:-1],
                  px.build(px.MANIFEST, 0), px.build(px.DATA, 0, b'x'), px.build(99, 0)):
            self.assertEqual(srv.handle(d, CLIENT), [], d)
        self.assertEqual(srv.stats['bad'], 4)

    def test_named_payloads(self):
        a, b = self.file('a.bin', pattern(300)), self.file('b.bin', pattern(400, 3, 9))
        srv = px.Server({'': a, 'other': b}, load=0x5000)
        for name, want in ((b'', 300), (b'other', 400)):
            (m,) = srv.handle(hello(name), CLIENT)
            self.assertEqual(struct.unpack_from('<I', px.parse(m)[2], 4)[0], want)
        (m,) = srv.handle(hello(b'zzz'), CLIENT)
        self.assertEqual(px.parse(m)[2][0], px.E_NOPAYLOAD)

    def test_a_rebuilt_payload_is_served_at_the_next_hello(self):
        srv = self.server(pattern(2000))
        man1, got1 = self.fetch(srv)
        self.file('p.bin', pattern(3000, 11, 5))
        man2, got2 = self.fetch(srv)
        self.assertEqual((man1[3], man2[3]), (2000, 3000))
        self.assertEqual(got2, pattern(3000, 11, 5))
        self.assertEqual(man2[6], zlib.crc32(got2))

    def test_one_transfer_is_one_copy(self):
        srv = self.server(pattern(3000))
        (m,) = srv.handle(hello(), CLIENT)
        got = px.parse(srv.handle(px.build(px.GET, 0), CLIENT)[0])[2]
        self.file('p.bin', pattern(3000, 13, 1))                # rebuilt in the middle
        got += px.parse(srv.handle(px.build(px.GET, 1), CLIENT)[0])[2]
        got += px.parse(srv.handle(px.build(px.GET, 2), CLIENT)[0])[2]
        self.assertEqual(got, pattern(3000))

    def test_two_clients_do_not_mix(self):
        srv = self.server(pattern(2500))
        srv.handle(hello(), CLIENT)
        self.file('p.bin', pattern(100))
        srv.handle(hello(), OTHER)
        a = px.parse(srv.handle(px.build(px.GET, 2), CLIENT)[0])[2]
        self.assertEqual(a, pattern(2500)[2048:])
        b = px.parse(srv.handle(px.build(px.GET, 0), OTHER)[0])[2]
        self.assertEqual(b, pattern(100))
        self.assertEqual(px.parse(srv.handle(px.build(px.GET, 1), OTHER)[0])[2][0], px.E_RANGE)

    def test_retransmission_is_answered_the_same(self):
        srv = self.server(pattern(3000))
        srv.handle(hello(), CLIENT)
        a = srv.handle(px.build(px.GET, 1), CLIENT)
        b = srv.handle(px.build(px.GET, 1), CLIENT)
        self.assertEqual(a, b)

    def test_done_is_logged_and_not_answered(self):
        lines = []
        srv = self.server(log=lambda c, *m: lines.append(' '.join(map(str, m))))
        (m,) = srv.handle(hello(), CLIENT)
        crc = struct.unpack_from('<I', px.parse(m)[2], 12)[0]
        self.assertEqual(srv.handle(px.build(px.DONE, 0, bytes([0]) + struct.pack('<I', crc)), CLIENT), [])
        self.assertTrue(any('matches' in l for l in lines), lines)
        srv.handle(px.build(px.DONE, 0, bytes([0]) + struct.pack('<I', crc ^ 1)), CLIENT)
        self.assertTrue(any('DOES NOT MATCH' in l for l in lines), lines)

    def test_bad_manifest_crc_is_wrong(self):
        srv = self.server(bad_manifest_crc=True)
        man, got = self.fetch(srv)
        self.assertNotEqual(man[6], zlib.crc32(got))

    def device(self, nblocks=20, extra=0, name='disk.po'):
        data = pattern(512 * nblocks + extra, 3, 1)
        return self.file(name, data), data

    def blk(self, srv, block, count=1, client=CLIENT, seq=11):
        (r,) = srv.handle(px.build(px.BLKGET, seq, struct.pack('<IB', block, count)), client)
        return px.parse(r)

    def test_blocks(self):
        dev, data = self.device()
        srv = px.Server({}, blockdev=dev)
        t, s, b = self.blk(srv, 4)
        self.assertEqual((t, s), (px.BLKDATA, 11))
        self.assertEqual(struct.unpack_from('<I', b)[0], 4)
        self.assertEqual(b[4:], data[4 * 512:5 * 512])
        self.assertEqual(len(b), 4 + 512)
        # every block of the device, first to last, exactly
        for n in range(20):
            self.assertEqual(self.blk(srv, n)[2][4:], data[n * 512:(n + 1) * 512], n)

    def test_blocks_the_edges(self):
        dev, data = self.device(20)
        srv = px.Server({}, blockdev=dev)
        self.assertEqual(self.blk(srv, 19)[0], px.BLKDATA)               # the last one
        for block in (20, 21, 0xFFFF, 0xFFFFFFFF, 0x80000000):
            t, s, b = self.blk(srv, block)
            self.assertEqual((t, b[0]), (px.ERROR, px.E_RANGE), block)
        # a count of 0 or more than the server serves is a bad request, not a range
        for count in (0, 2, 255):
            t, s, b = self.blk(srv, 0, count)
            self.assertEqual((t, b[0]), (px.ERROR, px.E_BADREQ), count)
        # a body of the wrong size
        for body in (b'', b'\0', struct.pack('<I', 0), struct.pack('<IBB', 0, 1, 0)):
            (r,) = srv.handle(px.build(px.BLKGET, 3, body), CLIENT)
            t, s, b = px.parse(r)
            self.assertEqual((t, s, b[0]), (px.ERROR, 3, px.E_BADREQ), body)
        # the seq is echoed in errors too
        self.assertEqual(self.blk(srv, 20, seq=0xBEEF)[1], 0xBEEF)

    def test_a_short_last_block_is_zero_padded(self):
        dev, data = self.device(3, extra=100)           # 3 blocks and 100 bytes: 4 blocks
        srv = px.Server({}, blockdev=dev)
        info = px.parse(srv.handle(px.build(px.BLKINFO, 1), CLIENT)[0])
        self.assertEqual(struct.unpack('<IB', info[2]), (4, 1))
        last = self.blk(srv, 3)[2][4:]
        self.assertEqual(last, data[3 * 512:] + bytes(412))
        self.assertEqual(self.blk(srv, 4)[2][0], px.E_RANGE)

    def test_blkinfo(self):
        dev, _ = self.device(32768 // 8)
        srv = px.Server({}, blockdev=dev)
        t, s, b = px.parse(srv.handle(px.build(px.BLKINFO, 77), CLIENT)[0])
        self.assertEqual((t, s, len(b)), (px.BLKINFOR, 77, 5))
        self.assertEqual(struct.unpack('<IB', b), (4096, 1))
        for body in (b'x', bytes(5)):
            (r,) = srv.handle(px.build(px.BLKINFO, 1, body), CLIENT)
            self.assertEqual(px.parse(r)[2][0], px.E_BADREQ)
        (r,) = px.Server({}).handle(px.build(px.BLKINFO, 1), CLIENT)
        self.assertEqual(px.parse(r)[2][0], px.E_NODEV)

    def test_no_device(self):
        srv = px.Server({}, blockdev=None)
        for pkt in (px.build(px.BLKGET, 1, struct.pack('<IB', 0, 1)), px.build(px.BLKINFO, 1)):
            (r,) = srv.handle(pkt, CLIENT)
            t, s, b = px.parse(r)
            self.assertEqual((t, b[0]), (px.ERROR, px.E_NODEV))

    def test_the_device_is_looked_at_again_each_time(self):
        dev, data = self.device(4)
        srv = px.Server({}, blockdev=dev)
        self.assertEqual(self.blk(srv, 5)[2][0], px.E_RANGE)
        self.file('disk.po', pattern(512 * 8, 9, 2))              # rebuilt, bigger
        self.assertEqual(self.blk(srv, 5)[0], px.BLKDATA)
        self.assertEqual(self.blk(srv, 5)[2][4:], pattern(512 * 8, 9, 2)[5 * 512:6 * 512])
        info = px.parse(srv.handle(px.build(px.BLKINFO, 1), CLIENT)[0])[2]
        self.assertEqual(struct.unpack('<I', info[:4])[0], 8)
        os.truncate(dev, 512 * 2)                                 # and smaller
        self.assertEqual(self.blk(srv, 5)[2][0], px.E_RANGE)
        os.unlink(dev)                                            # and gone
        t, s, b = self.blk(srv, 0)
        self.assertEqual((t, b[0]), (px.ERROR, px.E_IO))
        (r,) = srv.handle(px.build(px.BLKINFO, 1), CLIENT)
        self.assertEqual(px.parse(r)[2][0], px.E_IO)

    def test_blkdev_refusals(self):
        for what, path in (('missing', os.path.join(self.dir.name, 'nope')), ('a directory', self.dir.name),
                           ('empty', self.file('empty.po', b''))):
            with self.subTest(what), self.assertRaises(ValueError):
                px.BlockDevice(path)

    def test_block_transfers_are_logged(self):
        dev, _ = self.device(600)
        lines = []
        srv = px.Server({}, blockdev=dev, log=lambda c, *m: lines.append(' '.join(map(str, m))))
        srv.handle(px.build(px.BLKINFO, 1), CLIENT)
        for n in range(300):
            self.blk(srv, n)
        self.blk(srv, 600)
        self.assertEqual(srv.stats['blocks'], 300)
        self.assertEqual(srv.stats['blkerrs'], 1)
        self.assertTrue(any(l.startswith('BLKINFO: a block client, 600 blocks') for l in lines), lines[:3])
        self.assertTrue(any(l.startswith('BLK progress: 256 blocks') for l in lines))
        self.assertTrue(any(l.startswith('BLKERR: BLKGET 600 x 1 refused') for l in lines))


class CommandLine(Tmp):
    def run_cli(self, *args, timeout=10):
        return subprocess.run([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'), *args],
                              capture_output=True, text=True, timeout=timeout)

    def test_refusals(self):
        good = self.file('p.bin', pattern(200))
        r = self.run_cli()
        self.assertEqual(r.returncode, 2)
        self.assertIn('--payload', r.stderr)
        r = self.run_cli('--payload', os.path.join(self.dir.name, 'missing'))
        self.assertEqual(r.returncode, 2)
        self.assertIn('no such file', r.stderr)
        r = self.run_cli('--payload', good, '--load-addr', '0x2000')
        self.assertEqual(r.returncode, 2)
        self.assertIn('outside', r.stderr)
        r = self.run_cli('--payload', good, '--entry-addr', '0x8000')
        self.assertEqual(r.returncode, 2)
        self.assertIn('entry', r.stderr)
        empty = self.file('e.bin', b'')
        self.assertEqual(self.run_cli('--payload', empty).returncode, 2)

    def test_blockdev_refusals(self):
        good = self.file('p.bin', pattern(200))
        for what, path in (('missing', os.path.join(self.dir.name, 'nope')), ('a directory', self.dir.name),
                           ('empty', self.file('empty.po', b''))):
            with self.subTest(what):
                r = self.run_cli('--payload', good, '--blockdev', path)
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertIn(os.path.basename(path), r.stderr)

    def test_blockdev_alone_and_a_short_last_block(self):
        dev = self.file('d.po', pattern(512 * 3 + 7))
        p = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'),
                              '--bind', '127.0.0.1', '--port', '0', '--blockdev', dev],
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            line = p.stdout.readline()
            self.assertIn('block device', line)
            self.assertIn('(4 blocks)', line)
        finally:
            p.terminate()
            err = p.stderr.read()
            p.wait(timeout=5)
            p.stdout.close()
            p.stderr.close()
        self.assertIn('not a whole number of 512-byte blocks', err)

    def test_bind_failure_says_so(self):
        good = self.file('p.bin', pattern(200))
        r = self.run_cli('--payload', good, '--bind', '192.0.2.77', '--port', '0')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('cannot bind 192.0.2.77', r.stderr)

    def test_help_mentions_the_things(self):
        r = self.run_cli('--help')
        for word in ('--bind', '--port', '--payload', '--load-addr', '--entry-addr', '--verbose'):
            self.assertIn(word, r.stdout)


class OnTheWire(Tmp):
    """The real thing: a2pxed.py as a process, a UDP client written from the protocol text."""

    def start(self, *extra):
        data = pattern(3500)
        path = self.file('p.bin', data)
        self.proc = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'),
                                      '--bind', '127.0.0.1', '--port', '0', '--payload', path,
                                      '--load-addr', '0x4000', *extra],
                                     stdout=subprocess.PIPE, text=True)
        self.addCleanup(self.stop)
        line = self.proc.stdout.readline()
        m = re.search(r'listening on 127\.0\.0\.1:(\d+)', line)
        self.assertTrue(m, line)
        self.addr = ('127.0.0.1', int(m[1]))
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(2)
        self.addCleanup(self.sock.close)
        return data

    def stop(self):
        self.proc.terminate()
        self.proc.wait(timeout=5)
        self.proc.stdout.close()

    def ask(self, pkt):
        self.sock.sendto(pkt, self.addr)
        return px.parse(self.sock.recv(4096))

    def test_a_boot(self):
        data = self.start()
        t, s, body = self.ask(hello())
        self.assertEqual((t, s), (px.MANIFEST, 0))
        _, _, chunk, length, load, entry, crc = struct.unpack('<BBHIHHI', body)
        got = b''.join(self.ask(px.build(px.GET, i))[2] for i in range((length + chunk - 1) // chunk))
        self.assertEqual((got, load, entry, crc), (data, 0x4000, 0x4000, zlib.crc32(data)))
        self.sock.sendto(px.build(px.DONE, 0, bytes([0]) + struct.pack('<I', crc)), self.addr)
        self.assertEqual(self.ask(px.build(px.GET, 1))[2], data[1024:2048])    # still there

    def test_garbage_does_not_stop_it(self):
        self.start()
        for d in (b'', b'junk', b'A2' + bytes(30), px.build(px.GET, 0)[:-2]):
            self.sock.sendto(d, self.addr)
        self.sock.settimeout(0.3)
        with self.assertRaises(socket.timeout):
            self.sock.recv(4096)
        self.sock.settimeout(2)
        self.assertEqual(self.ask(hello())[0], px.MANIFEST)

    def test_blocks_on_the_wire(self):
        data = self.start('--blockdev', self.file('d.hdv', pattern(512 * 40, 5, 9)))
        img = pattern(512 * 40, 5, 9)
        t, s, b = self.ask(px.build(px.BLKINFO, 5))
        self.assertEqual((t, s, struct.unpack('<IB', b)), (px.BLKINFOR, 5, (40, 1)))
        for n in (0, 39, 17, 1, 38):
            t, s, b = self.ask(px.build(px.BLKGET, 100 + n, struct.pack('<IB', n, 1)))
            self.assertEqual((t, s, b[4:]), (px.BLKDATA, 100 + n, img[n * 512:(n + 1) * 512]))
        t, s, b = self.ask(px.build(px.BLKGET, 9, struct.pack('<IB', 40, 1)))
        self.assertEqual((t, b[0]), (px.ERROR, px.E_RANGE))
        self.assertEqual(self.ask(hello())[0], px.MANIFEST)           # the payload still works

    def test_a_late_duplicate_is_harmless(self):
        self.start()
        self.ask(hello())
        a = self.ask(px.build(px.GET, 2))
        self.sock.sendto(px.build(px.GET, 2), self.addr)
        self.sock.sendto(px.build(px.GET, 2), self.addr)
        self.assertEqual(px.parse(self.sock.recv(4096)), a)
        self.assertEqual(px.parse(self.sock.recv(4096)), a)


class ImageBuilder(Tmp):
    """scripts/a2pxe_image.py: what it writes, and what it refuses."""
    STAGE1 = os.path.join(ROOT, 'build/a2boot/stage1.bin')
    LOADER = os.path.join(ROOT, 'build/a2pxe/a2pxe.bin')

    def setUp(self):
        super().setUp()
        if not (os.path.exists(self.STAGE1) and os.path.exists(self.LOADER)):
            self.skipTest('build/a2boot/stage1.bin and build/a2pxe/a2pxe.bin are not built')

    def run_builder(self, *opts, loader=None, stage1=None, env=None):
        out = os.path.join(self.dir.name, 'out.po')
        child_env = {k: v for k, v in os.environ.items()
                     if k not in ('A2_APPLE_IP', 'A2_GATEWAY_IP', 'A2_PXE_SERVER', 'A2_PXE_MAC')}
        if env:
            child_env.update(env)
        r = subprocess.run([sys.executable, '-I', '-B', os.path.join(ROOT, 'scripts/a2pxe_image.py'),
                            '--stage1', stage1 or self.STAGE1, '--loader', loader or self.LOADER,
                            '--out', out, *opts], capture_output=True, text=True, env=child_env)
        return r, out

    def test_defaults_are_neutral_rfc5737(self):
        r, out = self.run_builder()
        self.assertEqual(r.returncode, 0, r.stderr)
        img = rb(out)
        self.assertEqual(len(img), 143360)
        self.assertIn('server 192.0.2.1 port 6502', r.stdout)
        self.assertEqual(img[0], 0x01, 'the boot signature')
        cfg = img.find(b'PXCF')
        self.assertEqual(img[cfg + 4:cfg + 27], bytes([3, 192, 0, 2, 2, 255, 255, 255, 0, 192, 0, 2, 1, 192, 0, 2, 1])
                         + bytes.fromhex('02a200000001'))

    def test_environment_overrides_defaults(self):
        r, out = self.run_builder(env={'A2_APPLE_IP': '203.0.113.9', 'A2_GATEWAY_IP': '203.0.113.254',
                                       'A2_PXE_SERVER': '203.0.113.1', 'A2_PXE_MAC': '02:a2:00:00:00:44'})
        self.assertEqual(r.returncode, 0, r.stderr)
        img = rb(out)
        self.assertIn('server 203.0.113.1 port 6502', r.stdout)
        cfg = img.find(b'PXCF')
        self.assertEqual(img[cfg + 4:cfg + 27], bytes([3, 203, 0, 113, 9, 255, 255, 255, 0, 203, 0, 113, 254, 203, 0, 113, 1])
                         + bytes.fromhex('02a200000044'))

    def test_image_from_explicit_inputs(self):
        # Explicit RFC 5737 CLI inputs; the clean-env defaults have their own test.
        r, out = self.run_builder('--ip', '192.0.2.2', '--gw', '192.0.2.1',
                                  '--server', '192.0.2.1', '--mac', '02:a2:00:00:00:01')
        self.assertEqual(r.returncode, 0, r.stderr)
        img = rb(out)
        self.assertEqual(len(img), 143360)
        self.assertIn('server 192.0.2.1 port 6502', r.stdout)
        self.assertEqual(img[0], 0x01, 'the boot signature')
        cfg = img.find(b'PXCF')
        self.assertEqual(img[cfg + 4:cfg + 27], bytes([3, 192, 0, 2, 2, 255, 255, 255, 0, 192, 0, 2, 1, 192, 0, 2, 1])
                         + bytes.fromhex('02a200000001'))

    def test_the_same_inputs_give_the_same_bytes(self):
        a = rb(self.run_builder()[1])
        b = rb(self.run_builder()[1])
        self.assertEqual(a, b)

    def test_stage1_is_patched_and_nothing_else_of_it(self):
        _, out = self.run_builder()
        img = rb(out)
        s1 = rb(self.STAGE1)
        at = s1.find(b'S2@') + 3
        self.assertEqual(img[at:at + 4], bytes([8, 0, 0, 16]), 'blocks 8..23')
        diff = [i for i in range(len(s1)) if img[i] != s1[i]]
        self.assertEqual(diff[0], at)
        self.assertTrue(all(at <= i < at + 4 for i in diff), diff)

    def test_options_reach_the_image(self):
        r, out = self.run_builder('--ip', '203.0.113.9', '--mask', '255.255.0.0', '--gw', '203.0.113.254',
                                  '--server', '203.0.113.1', '--mac', '02:a2:00:00:00:22', '--port', '7000',
                                  '--local-port', '7001', '--w5100-slot', '5', '--name', 'boot')
        self.assertEqual(r.returncode, 0, r.stderr)
        img = rb(out)
        c = img.find(b'PXCF')
        self.assertEqual(img[c + 4:c + 31], bytes([5, 203, 0, 113, 9, 255, 255, 0, 0, 203, 0, 113, 254, 203, 0, 113, 1,
                                                  0x02, 0xA2, 0, 0, 0, 0x22]) + struct.pack('<HH', 7000, 7001))
        self.assertEqual(img[c + 31:c + 35], b'boot')
        self.assertEqual(img[c + 35], 0)

    def test_refusals(self):
        for what, opts in (('ip', ('--ip', '192.0.2')), ('ip range', ('--ip', '192.0.2.256')), ('ip word', ('--server', 'localhost')),
                           ('mac', ('--mac', '02:a2:2e:19:83')), ('mac hex', ('--mac', '02:a2:2e:19:83:zz')),
                           ('slot 0', ('--w5100-slot', '0')), ('slot 8', ('--w5100-slot', '8')),
                           ('port 0', ('--port', '0')), ('port 65536', ('--local-port', '65536')),
                           ('name', ('--name', 'x' * 33))):
            with self.subTest(what):
                r, out = self.run_builder(*opts)
                self.assertNotEqual(r.returncode, 0)
                self.assertFalse(os.path.exists(out))

    def test_a_bad_loader_or_stage1_is_refused(self):
        good = rb(self.LOADER)
        for what, blob in (('no A2S2', b'XXXX' + good[4:]), ('no PXCF', good.replace(b'PXCF', b'PXCG')),
                           ('two PXCF', good + b'PXCF'), ('too big', good + bytes(8192 - len(good) + 1)),
                           ('empty', b'')):
            with self.subTest(what):
                r, out = self.run_builder(loader=self.file('bad.bin', blob))
                self.assertNotEqual(r.returncode, 0, what)
        s1 = rb(self.STAGE1)
        for what, blob in (('no mark', s1.replace(b'S2@', b'S2#')), ('two marks', s1 + b'S2@'), ('2 blocks', s1 + bytes(512))):
            with self.subTest('stage 1: ' + what):
                r, out = self.run_builder(stage1=self.file('s1.bin', blob))
                self.assertNotEqual(r.returncode, 0, what)

    def test_the_volume_reads_back(self):
        _, out = self.run_builder()
        r = subprocess.run([sys.executable, '-I', '-B', os.path.join(ROOT, 'scripts/a2pxe_image.py'), '--check', out],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        img = bytearray(rb(out))
        for what, at, val in (('the boot signature', 0, 0x00), ('the bitmap', 6 * 512 + 3, 0x7F),
                              ('the index block', 7 * 512, 0x55), ('the key block pointer', 2 * 512 + 2, 0x09)):
            bad = bytearray(img)
            bad[at] = val
            path = self.file('bad.po', bytes(bad))
            r = subprocess.run([sys.executable, '-I', '-B', os.path.join(ROOT, 'scripts/a2pxe_image.py'), '--check', path],
                               capture_output=True, text=True)
            self.assertNotEqual(r.returncode, 0, what)


if __name__ == '__main__':
    unittest.main(verbosity=1)
