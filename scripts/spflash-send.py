#!/usr/bin/env python3
"""spflash-send -- stream a disk image to Wozix `spflash` over UDP (A2-1298).

    spflash-send.py --unit 2 --host <guest> image.po              # full 1024-byte DATA frames
    spflash-send.py --unit 2 --host <guest> --chunk 128 \
  (--host defaults to $A2_APPLE_IP or an RFC 5737 documentation address)
        --local-port 6504 image.po                                  # sub-255-byte chunks

The peer is the guest's `spflash` (apps/maux/spflash.c), which speaks the
a2flash.py AF framing: 'AF' kind 0 seq<len body crc16-CCITT-FALSE, kinds
S/D/F in, A/E out, E_SEQ rewinds from error body[2..3], a damaged frame is
answered E_CRC and sent again.

Full mode is wire-compatible with tools/a2flash.py. Chunk mode (START flag
4) sends 128-byte DATA chunks (138-byte frames): for w5100.drv builds whose
UDP mailbox caps a datagram at 255 bytes. Bind the same fixed source port
spflash was given as --peer A.B.C.D:<local-port> when talking to such a
driver, whose replies go only to the peer configured at open; newer
drivers learn the sender from each datagram and do not need the bind.

Exit: 0 written, 1 refused or failed, 2 usage, 3 no answer.
"""
import argparse
import binascii
import os
import socket
import struct
import sys
import time

PORT = 6504
BLOCK = 512
PACKET = 1024
CHUNK = 128
FL_CHUNK = 4
ERRORS = {1: 'bad request', 2: 'unit refused (range, root unit, or unknown)',
          3: 'no such unit', 4: 'the image does not fit the unit',
          5: 'a block would not write', 6: 'out of sequence', 7: 'CRC',
          8: 'the unit is write protected', 9: 'no session', 10: 'aborted'}
E_SEQ, E_CRC = 6, 7


class Refused(Exception):
    pass


class NoAnswer(Exception):
    pass


def frame(kind, seq, body=b''):
    pkt = b'AF' + bytes((ord(kind), 0)) + struct.pack('<HH', seq, len(body)) + body
    return pkt + struct.pack('<H', binascii.crc_hqx(pkt, 0xFFFF))


def parse(datagram):
    """(kind, seq, body), or None unless it is one whole, checked frame."""
    if len(datagram) < 10 or datagram[:2] != b'AF':
        return None
    seq, length = struct.unpack_from('<HH', datagram, 4)
    if length + 10 != len(datagram) or \
            binascii.crc_hqx(datagram[:-2], 0xFFFF) != struct.unpack_from('<H', datagram, len(datagram) - 2)[0]:
        return None
    return chr(datagram[2]), seq, datagram[8:-2]


class Guest:
    """Send-until-answered exchange, as in a2flash.py's Apple class."""

    def __init__(self, host, port, timeout, retries, local_port=0):
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        if local_port:
            self.sock.bind(('0.0.0.0', local_port))
        self.timeout, self.retries = timeout, retries
        self.resent = 0

    def exchange(self, kind, seq, body=b'', retries=None):
        """('A', body) or ('E', body); a damaged (E_CRC) answer resends at once."""
        data = frame(kind, seq, body)
        for attempt in range(retries or self.retries):
            if attempt:
                self.resent += 1
            self.sock.sendto(data, self.addr)
            end = time.monotonic() + self.timeout
            while True:
                left = end - time.monotonic()
                if left <= 0:
                    break
                self.sock.settimeout(left)
                try:
                    got = parse(self.sock.recv(2048))
                except socket.timeout:
                    break
                except ConnectionRefusedError:
                    time.sleep(0.05)
                    continue
                if not got or got[1] != seq or got[0] not in 'AE':
                    continue                    # stale, or not one at all
                if got[0] == 'E' and got[2] and got[2][0] == E_CRC:
                    break                       # arrived damaged: send again
                return got[0], got[2]
        raise NoAnswer('no answer from %s:%d to %s %d' % (*self.addr, kind, seq))

    def send_raw(self, data):
        self.sock.sendto(data, self.addr)

    def recv_reply(self, timeout=2.0):
        self.sock.settimeout(timeout)
        try:
            got = parse(self.sock.recv(2048))
        except socket.timeout:
            return None
        return got


def refusal(body):
    code = body[0] if body else 0
    text = ERRORS.get(code, 'error %d' % code)
    if len(body) > 1 and body[1]:
        text += ' (guest detail $%02X)' % body[1]
    return Refused(text)


def flash(guest, image, unit, first_block, chunk, say):
    """START/DATA/FINISH. Chunk mode: seq counts 128-byte chunks."""
    blocks = len(image) // BLOCK
    step = chunk or PACKET
    frames = (len(image) + step - 1) // step
    flags = FL_CHUNK if chunk else 0
    start = struct.pack('<BBHH', unit, flags, first_block, blocks)
    kind, body = guest.exchange('S', 0, start)
    if kind == 'E':
        raise refusal(body)
    if len(body) >= 4:
        say('unit %d holds %d blocks; writing %d from block %d%s' %
            (unit, body[1] | body[2] << 8 | body[3] << 16, blocks, first_block,
             ', chunked %d' % chunk if chunk else ''))
    began = time.monotonic()
    seq, rewinds, shown = 0, 0, 0
    while seq < frames:
        kind, body = guest.exchange('D', seq, image[seq * step:(seq + 1) * step])
        if kind == 'A':
            seq += 1
        elif body and body[0] == E_SEQ and len(body) >= 4 and rewinds < 40:
            rewinds += 1
            seq = body[2] | body[3] << 8        # the one the guest wants
        else:
            raise refusal(body)
        percent = seq * 100 // frames if frames else 100
        if percent >= shown + 20:
            shown = percent - percent % 20
            say('%d%%' % shown)
    kind, body = guest.exchange('F', frames)
    if kind == 'E':
        raise refusal(body)
    written = body[1] | body[2] << 8 if len(body) >= 3 else -1
    if written != blocks:
        raise Refused('the guest wrote %d blocks of %d' % (written, blocks))
    took = max(time.monotonic() - began, 1e-9)
    say('%d blocks written in %.2f s (%.1f KB/s), %d sent again' %
        (blocks, took, blocks / 2 / took, guest.resent))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('image')
    ap.add_argument('--unit', type=lambda s: int(s, 0), required=True,
                    help='the SmartPort unit in slot 5, 1..8')
    ap.add_argument('--host', default=os.environ.get('A2_APPLE_IP', '192.0.2.2'), help='the guest (spflash); env A2_APPLE_IP')
    ap.add_argument('--port', type=lambda s: int(s, 0), default=PORT,
                    help='guest UDP port (spflash --port)')
    ap.add_argument('--local-port', type=lambda s: int(s, 0), default=0,
                    help='bind this fixed local source port (match spflash --peer)')
    ap.add_argument('--chunk', type=lambda s: int(s, 0), default=0,
                    help='chunked DATA body bytes (128); 0 = full 1024-byte frames')
    ap.add_argument('--first-block', type=lambda s: int(s, 0), default=0)
    ap.add_argument('--root-unit', type=lambda s: int(s, 0), default=0,
                    help='refuse locally if --unit is this mounted root unit')
    ap.add_argument('--timeout', type=float, default=0.5)
    ap.add_argument('--retries', type=int, default=20)
    a = ap.parse_args(argv)
    say = lambda text: print('spflash-send: ' + text, flush=True)
    try:
        with open(a.image, 'rb') as f:
            image = f.read()
    except OSError as e:
        ap.error(str(e))
    if not image or len(image) % BLOCK:
        ap.error('%s is %d bytes, not a whole number of 512-byte blocks' % (a.image, len(image)))
    if not 0 <= a.first_block or a.first_block + len(image) // BLOCK > 0xFFFF:
        ap.error('at most 65535 blocks, --first-block included')
    if not 1 <= a.unit <= 8:
        ap.error('--unit is 1..8')
    if a.root_unit and a.unit == a.root_unit:
        ap.error('--unit %d is the mounted root unit: refusing' % a.unit)
    if a.chunk and a.chunk != CHUNK:
        ap.error('--chunk is 128 (the guest reassembler is built for 128)')
    if a.chunk and a.unit <= 0:
        ap.error('--unit is 1..8')
    try:
        guest = Guest(a.host, a.port, a.timeout, a.retries, a.local_port)
        flash(guest, image, a.unit, a.first_block, a.chunk, say)
        return 0
    except Refused as e:
        say('refused: %s' % e)
        return 1
    except NoAnswer as e:
        say(str(e))
        return 3
    except Exception as e:
        say('%s: %s' % (type(e).__name__, e))
        return 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(1)
