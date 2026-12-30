#!/usr/bin/env python3
"""a2pxed -- the A2PXE network boot server (A2-935).

Serves a 65C02 payload to an Apple //e that booted a2pxe.po, over UDP: the //e's Uthernet II
(the guest address, --bind/--host) asks this host (--bind, env A2_HOST_IP) what to load and fetches it in 1 KiB
chunks, each with a CRC-16, then checks the whole thing with a CRC-32 and runs it at its
entry address. Rebuild the payload, power-cycle (or PR#5) the //e, and the new one runs.

    tools/a2pxed.py --payload build/hello.bin --load-addr 0x4000            # on $A2_HOST_IP:6502
    tools/a2pxed.py --bind 0.0.0.0 --port 6502 --payload NAME=FILE ...       # named payloads
    tools/a2pxed.py --payload build/a2pxe/a2nbd.bin --blockdev disk.hdv      # a2nbd: boot from blocks

The wire protocol is in os/maux/a2pxe/a2pxe.h (and docs/architecture/a2pxe.md); all of it
that this file needs is below. Pure Python 3, standard library only. The payload file is read
again at every HELLO, so a rebuilt payload is the one served to the next boot; one transfer
is served from the copy its HELLO took, so a rebuild in the middle of a boot cannot give the
//e half of each.

HELLO (client -> server, seq 0)   body: version, name_len, name
MANIFEST (server -> client)       body: version, flags, chunk u16, length u32, load u16,
                                  entry u16, crc32 u32
GET (client -> server)            seq = chunk index         DATA (server -> client): the chunk
ERROR  body: code, text           DONE (client -> server)   body: status, crc32 u32
BLKGET (client -> server)         body: block u32, count    BLKDATA: block u32, count * 512 bytes
BLKINFO (client -> server)        body empty                BLKINFOR: blocks u32, flags u8 (1: read-only)

--blockdev FILE is a read-only block device of 512-byte blocks for a2nbd (a2pxe/a2nbd.bin, which
a2pxe.po fetches like any payload and which then reads blocks with BLKGET): a disk image of any
size. Out-of-range requests, bad counts and read errors are answered with ERROR, never ignored;
the size is read again at every request, so an image rebuilt (or grown) while the server runs
is the one served. A last block that is not a whole 512 bytes is served zero-padded.
"""
import argparse
import binascii
import os
import socket
import struct
import sys
import time
import zlib

VERSION = 1
HEADER = 8
TRAILER = 2
CHUNK_MAX = 1024
NAME_MAX = 32
BLK_MAX = 1
LOAD_MIN = 0x3000
LOAD_MAX = 0xBF00       # one past the last byte a payload may occupy

HELLO, MANIFEST, GET, DATA, ERROR, DONE, BLKGET, BLKDATA, BLKINFO, BLKINFOR = range(1, 11)
TYPE_NAMES = {HELLO: 'HELLO', MANIFEST: 'MANIFEST', GET: 'GET', DATA: 'DATA', ERROR: 'ERROR',
              DONE: 'DONE', BLKGET: 'BLKGET', BLKDATA: 'BLKDATA', BLKINFO: 'BLKINFO',
              BLKINFOR: 'BLKINFOR'}
E_NOPAYLOAD, E_BADREQ, E_RANGE, E_VERSION, E_IO, E_NODEV = 1, 2, 3, 4, 5, 6
BLK = 512


class PacketError(ValueError):
    """A datagram that is not an A2PXE packet; the message says why."""


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE: poly $1021, init $FFFF, no xor-out."""
    return binascii.crc_hqx(data, crc)


def crc32(data):
    """CRC-32/IEEE, what zlib.crc32 gives."""
    return zlib.crc32(data) & 0xFFFFFFFF


def build(ptype, seq, body=b''):
    head = b'A2' + bytes([ptype, 0]) + struct.pack('<HH', seq & 0xFFFF, len(body))
    pkt = head + body
    return pkt + struct.pack('<H', crc16(pkt))


def parse(datagram):
    """(type, seq, body); PacketError if it is not one packet, whole and uncorrupted."""
    if len(datagram) < HEADER + TRAILER:
        raise PacketError('short (%d bytes)' % len(datagram))
    if datagram[:2] != b'A2':
        raise PacketError('bad magic')
    ptype, _flags, seq, length = struct.unpack_from('<BBHH', datagram, 2)
    if HEADER + length + TRAILER != len(datagram):
        raise PacketError('length %d does not match the datagram (%d bytes)' % (
            length, len(datagram)))
    want = struct.unpack_from('<H', datagram, HEADER + length)[0]
    if crc16(datagram[:HEADER + length]) != want:
        raise PacketError('bad CRC-16')
    return ptype, seq, datagram[HEADER:HEADER + length]


def error(seq, code, text):
    return build(ERROR, seq, bytes([code]) + text.encode('ascii', 'replace')[:23])


class Payload:
    """One payload as served: its bytes, where it loads, where it starts."""

    def __init__(self, data, load, entry, chunk):
        if not data:
            raise ValueError('the payload is empty')
        if not LOAD_MIN <= load or load + len(data) > LOAD_MAX:
            raise ValueError('a payload of %d bytes at $%04X is outside $%04X-$%04X' % (
                len(data), load, LOAD_MIN, LOAD_MAX - 1))
        if not load <= entry < load + len(data):
            raise ValueError('entry $%04X is outside the payload ($%04X-$%04X)' % (
                entry, load, load + len(data) - 1))
        if not 1 <= chunk <= CHUNK_MAX:
            raise ValueError('chunk size 1 to %d' % CHUNK_MAX)
        self.data, self.load, self.entry, self.chunk = data, load, entry, chunk
        self.crc32 = crc32(data)

    @property
    def nchunks(self):
        return (len(self.data) + self.chunk - 1) // self.chunk

    def manifest(self, crc_override=None):
        crc = self.crc32 if crc_override is None else crc_override
        return build(MANIFEST, 0, struct.pack('<BBHIHHI', VERSION, 0, self.chunk, len(self.data),
                                              self.load, self.entry, crc))

    def chunk_at(self, i):
        return self.data[i * self.chunk:(i + 1) * self.chunk]


class BlockDevice:
    """A file served as a read-only device of 512-byte blocks. The size is looked at again at
    every request: an image that is rebuilt while the server runs is the one served."""

    def __init__(self, path):
        self.path = path
        self.check()

    def blocks(self):
        """How many blocks it has now (OSError if it cannot be looked at)."""
        return (os.stat(self.path).st_size + BLK - 1) // BLK

    def check(self):
        """Refuse what cannot be a device: a missing file, a directory, nothing at all."""
        try:
            st = os.stat(self.path)
        except OSError as e:
            raise ValueError('%s: %s' % (self.path, e.strerror))
        if not os.path.isfile(self.path):
            raise ValueError('%s is not a regular file' % self.path)
        if st.st_size == 0:
            raise ValueError('%s is empty: no blocks to serve' % self.path)

    def read(self, block, count=1):
        """COUNT blocks from BLOCK: bytes. ValueError(range) if not all inside the device."""
        with open(self.path, 'rb') as f:
            n = (os.fstat(f.fileno()).st_size + BLK - 1) // BLK
            if block < 0 or count < 1 or block + count > n:
                raise IndexError('block %d..%d is past the end (%d blocks)' % (
                    block, block + count - 1, n))
            f.seek(block * BLK)
            data = f.read(count * BLK)
        return data + bytes(count * BLK - len(data))     # the last block, if a short one


class Server:
    """The protocol, without sockets: handle(datagram, client) -> [datagram, ...]."""

    def __init__(self, payloads, load=0x4000, entry=None, chunk=CHUNK_MAX, blockdev=None,
                 bad_manifest_crc=False, log=None):
        """payloads: {name: path}; '' is the default. A payload is read at each HELLO."""
        self.sources = dict(payloads)
        self.load, self.entry, self.chunk = load, entry, chunk
        self.blockdev = BlockDevice(blockdev) if isinstance(blockdev, str) else blockdev
        self.bad_crc = bad_manifest_crc
        self.log = log or (lambda *a: None)
        self.sessions = {}
        self.stats = {'packets': 0, 'bad': 0, 'transfers': 0, 'done': 0, 'chunks': 0,
                      'blocks': 0, 'blkerrs': 0, 'blkinfo': 0}
        self.blk_clients = {}

    def load_payload(self, name):
        path = self.sources.get(name)
        if path is None and name == '' and self.sources:
            path = self.sources.get(next(iter(self.sources)))
        if path is None:
            return None
        with open(path, 'rb') as f:
            data = f.read()
        entry = self.load if self.entry is None else self.entry
        return Payload(data, self.load, entry, self.chunk)

    def handle(self, datagram, client):
        self.stats['packets'] += 1
        try:
            ptype, seq, body = parse(datagram)
        except PacketError as e:
            self.stats['bad'] += 1
            self.log(client, 'dropped:', e)
            return []
        name = TYPE_NAMES.get(ptype, str(ptype))
        if ptype == HELLO:
            return self.hello(client, seq, body)
        if ptype == GET:
            return self.get(client, seq, body)
        if ptype == DONE:
            if len(body) == 5:
                status, got = body[0], struct.unpack_from('<I', body, 1)[0]
                self.stats['done'] += 1
                sess = self.sessions.get(client)
                ok = sess is not None and got == sess.crc32
                self.log(client, 'DONE status %d, client CRC-32 %08x %s' % (
                    status, got, 'matches' if ok else 'DOES NOT MATCH the manifest'))
            return []
        if ptype == BLKGET:
            return self.blkget(client, seq, body)
        if ptype == BLKINFO:
            return self.blkinfo(client, seq, body)
        self.log(client, 'ignored a %s packet' % name)
        return []

    def hello(self, client, seq, body):
        if len(body) < 2 or len(body) != 2 + body[1] or body[1] > NAME_MAX:
            return [error(seq, E_BADREQ, 'bad HELLO')]
        if body[0] != VERSION:
            return [error(seq, E_VERSION, 'version %d only' % VERSION)]
        pname = body[2:].decode('ascii', 'replace')
        try:
            pay = self.load_payload(pname)
        except (OSError, ValueError) as e:
            self.log(client, 'HELLO %r: %s' % (pname, e))
            return [error(seq, E_NOPAYLOAD, 'cannot serve it')]
        if pay is None:
            self.log(client, 'HELLO %r: no such payload' % pname)
            return [error(seq, E_NOPAYLOAD, 'no payload %s' % pname)]
        self.sessions[client] = pay
        self.stats['transfers'] += 1
        self.log(client, 'HELLO %r: %d bytes at $%04X, entry $%04X, %d chunks of %d, CRC-32 %08x' % (
            pname, len(pay.data), pay.load, pay.entry, pay.nchunks, pay.chunk, pay.crc32))
        return [pay.manifest(pay.crc32 ^ 1 if self.bad_crc else None)]

    def get(self, client, seq, body):
        pay = self.sessions.get(client)
        if pay is None or body:
            return [error(seq, E_BADREQ, 'GET before HELLO' if pay is None else 'bad GET')]
        if seq >= pay.nchunks:
            return [error(seq, E_RANGE, 'no chunk %d' % seq)]
        self.stats['chunks'] += 1
        self.log(client, 'GET %d/%d' % (seq, pay.nchunks))
        return [build(DATA, seq, pay.chunk_at(seq))]

    def blkinfo(self, client, seq, body):
        if self.blockdev is None:
            return [error(seq, E_NODEV, 'no block device')]
        if body:
            return [error(seq, E_BADREQ, 'bad BLKINFO')]
        try:
            n = self.blockdev.blocks()
        except OSError as e:
            self.stats['blkerrs'] += 1
            self.log(client, 'BLKERR: BLKINFO failed: %s' % e.strerror)
            return [error(seq, E_IO, 'cannot read device')]
        self.stats['blkinfo'] += 1
        if client not in self.blk_clients:
            self.blk_clients[client] = 0
            self.log(client, 'BLKINFO: a block client, %d blocks (%d KiB)' % (n, n // 2))
        return [build(BLKINFOR, seq, struct.pack('<IB', n, 1))]

    def blkget(self, client, seq, body):
        if self.blockdev is None:
            return [error(seq, E_NODEV, 'no block device')]
        if len(body) != 5 or not 1 <= body[4] <= BLK_MAX:
            self.stats['blkerrs'] += 1
            self.log(client, 'BLKERR: BLKGET refused: body %d bytes, count %s' % (
                len(body), body[4] if len(body) == 5 else '-'))
            return [error(seq, E_BADREQ, 'bad BLKGET')]
        block, count = struct.unpack_from('<I', body, 0)[0], body[4]
        try:
            data = self.blockdev.read(block, count)
        except IndexError as e:
            self.stats['blkerrs'] += 1
            self.log(client, 'BLKERR: BLKGET %d x %d refused: %s' % (block, count, e))
            return [error(seq, E_RANGE, 'block %d past the end' % block)]
        except OSError as e:
            self.stats['blkerrs'] += 1
            self.log(client, 'BLKERR: BLKGET %d x %d failed: %s' % (block, count, e.strerror))
            return [error(seq, E_IO, 'cannot read block')]
        self.stats['blocks'] += count
        sent = self.blk_clients[client] = self.blk_clients.get(client, 0) + count
        self.log(client, 'BLKGET %d x %d' % (block, count))
        if sent % 256 < count:
            self.log(client, 'BLK progress: %d blocks served to this client' % sent)
        return [build(BLKDATA, seq, struct.pack('<I', block) + data)]


def parse_payload_arg(text):
    name, sep, path = text.partition('=')
    if not sep:
        return '', text
    return name, path


def main(argv=None):
    ap = argparse.ArgumentParser(description='A2PXE network boot server for the Apple //e')
    ap.add_argument('--bind', default=os.environ.get('A2_HOST_IP', '192.0.2.1'), help='address to bind; env A2_HOST_IP')
    ap.add_argument('--port', type=int, default=6502, help='UDP port (default 6502; 0: any)')
    ap.add_argument('--payload', action='append', default=[], metavar='[NAME=]FILE',
                    help='a payload; without NAME the default. Read again at each boot')
    ap.add_argument('--load-addr', type=lambda s: int(s, 0), default=0x4000,
                    help='where it loads (default $4000; $3000-$BEFF)')
    ap.add_argument('--entry-addr', type=lambda s: int(s, 0), default=None,
                    help='where it starts (default: the load address)')
    ap.add_argument('--chunk', type=int, default=CHUNK_MAX, help='bytes a DATA packet carries')
    ap.add_argument('--blockdev', metavar='FILE', help='serve its 512-byte blocks (BLKGET)')
    ap.add_argument('--verbose', '-v', action='store_true', help='log every packet')
    ap.add_argument('--bad-manifest-crc', action='store_true', help=argparse.SUPPRESS)
    a = ap.parse_args(argv)
    if not a.payload and not a.blockdev:
        ap.error('--payload FILE (or --blockdev FILE)')
    sources = dict(parse_payload_arg(p) for p in a.payload)
    for path in sources.values():
        if not os.path.isfile(path):
            ap.error('%s: no such file' % path)
    blockdev = None
    if a.blockdev:
        try:
            blockdev = BlockDevice(a.blockdev)
        except ValueError as e:
            ap.error(str(e))
        if blockdev.blocks() * BLK != os.stat(a.blockdev).st_size:
            print('a2pxed: %s is not a whole number of 512-byte blocks: the last is served '
                  'zero-padded' % a.blockdev, file=sys.stderr)
    t0 = time.monotonic()

    def log(client, *msg):
        if a.verbose or msg[0].split(' ')[0] in ('HELLO', 'DONE', 'BLKINFO:', 'BLK', 'BLKERR:'):
            print('%7.2f %s:%d %s' % (time.monotonic() - t0, client[0], client[1],
                                      ' '.join(str(m) for m in msg)), flush=True)

    srv = Server(sources, a.load_addr, a.entry_addr, a.chunk, blockdev, a.bad_manifest_crc, log)
    for name in sources:                    # fail now, not at the first boot
        try:
            srv.load_payload(name)
        except (OSError, ValueError) as e:
            ap.error('payload %r: %s' % (name, e))
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        sock.bind((a.bind, a.port))
    except OSError as e:
        sys.exit('a2pxed: cannot bind %s:%d: %s%s' % (a.bind, a.port, e.strerror, (
            ' (is the bind address on an interface? --bind 0.0.0.0 listens everywhere)'
            if e.errno == 99 else '')))
    host, port = sock.getsockname()
    print('a2pxed: listening on %s:%d, %d payload(s)%s' % (
        host, port, len(sources), ', block device %s (%d blocks)' % (a.blockdev, blockdev.blocks())
        if blockdev else ''), flush=True)
    try:
        while True:
            data, client = sock.recvfrom(4096)
            for reply in srv.handle(data, client):
                sock.sendto(reply, client)
    except KeyboardInterrupt:
        print('a2pxed: %(packets)d packets, %(bad)d bad, %(transfers)d transfers, '
              '%(chunks)d chunks, %(done)d done, %(blocks)d blocks, %(blkerrs)d block errors' % srv.stats)
        return 0


if __name__ == '__main__':
    sys.exit(main())
