#!/usr/bin/env python3
"""a2flash -- write a disk image to a SmartPort unit of a //e over the Uthernet II (A2-958).

    a2flash.py --unit 2 image.po                     # a2flash.bin is already running
    a2flash.py --unit 2 --launch image.po            # load and start it through a2bench first

The Apple side is os/maux/a2flash (a2flash.bin, at $4000; $4003 is its subroutine entry).
Unit 1 is what booted the machine: it is written only with --allow-unit1, and the Apple refuses
it too without being told. Every datagram carries a CRC-16 that the Apple checks before it
writes; --no-crc has it rely on the UDP checksum instead (1.5 to 2 times faster on the model;
that the W5100 drops a datagram with a bad one is assumed, not verified).

Exit: 0 written, 1 refused or failed, 2 usage, 3 no answer."""
import argparse
import binascii
import os
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = 6504
ENTRY = 0x4003
LOAD = 0x4000
PACKET = 1024
FL_UNIT1, FL_NOCRC = 1, 2
ERRORS = {1: 'bad request', 2: 'unit refused', 3: 'no such unit', 4: 'the image does not fit the unit',
          5: 'a block would not write', 6: 'out of sequence', 7: 'CRC', 8: 'the unit is write protected',
          9: 'no session', 10: 'aborted'}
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


class Apple:
    def __init__(self, host, port, timeout, retries):
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.timeout, self.retries = timeout, retries
        self.resent = 0

    def exchange(self, kind, seq, body=b'', retries=None):
        """Send until it is answered: ('A', body) or ('E', body). A damaged one is sent again."""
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
                    continue                    # an old answer, or not one at all
                if got[0] == 'E' and got[2] and got[2][0] == E_CRC:
                    break                       # it arrived damaged: again
                return got[0], got[2]
        raise NoAnswer('no answer from %s:%d to %s %d' % (*self.addr, kind, seq))


def refusal(body):
    code = body[0] if body else 0
    text = ERRORS.get(code, 'error %d' % code)
    if len(body) > 1 and body[1]:
        text += ' (SmartPort error $%02X)' % body[1]
    return Refused(text)


def flash(apple, image, a, say):
    blocks = len(image) // 512
    packets = (blocks + 1) // 2
    flags = (FL_UNIT1 if a.allow_unit1 else 0) | (FL_NOCRC if a.no_crc else 0)
    start = struct.pack('<BBHH', a.unit, flags, a.first_block, blocks)
    kind, body = apple.exchange('S', 0, start, retries=a.start_retries)
    if kind == 'E':
        raise refusal(body)
    size = body[1] | body[2] << 8 | body[3] << 16
    say('unit %d holds %d blocks; writing %d from block %d%s' %
        (a.unit, size, blocks, a.first_block, ', CRC off' if a.no_crc else ''))
    apple.resent = 0                # START may go unanswered while the payload is still starting
    began = time.monotonic()
    seq, rewinds, shown = 0, 0, 0
    while seq < packets:
        kind, body = apple.exchange('D', seq, image[seq * PACKET:(seq + 1) * PACKET])
        if kind == 'A':
            seq += 1
        elif body and body[0] == E_SEQ and len(body) >= 4 and rewinds < 20:
            rewinds += 1
            seq = body[2] | body[3] << 8        # the one the Apple wants
        else:
            raise refusal(body)
        percent = seq * 100 // packets
        if percent >= shown + 20:
            shown = percent - percent % 20
            say('%d%%' % shown)
    kind, body = apple.exchange('F', packets)
    if kind == 'E':
        raise refusal(body)
    written = body[1] | body[2] << 8
    if written != blocks:
        raise Refused('the Apple wrote %d blocks of %d' % (written, blocks))
    took = max(time.monotonic() - began, 1e-9)
    say('%d blocks written in %.2f s (%.1f KB/s), %d sent again' % (blocks, took, blocks / 2 / took, apple.resent))


class Bench:
    """a2bench: load the payload and RUN it without waiting for the answer, which comes when
    the flasher returns."""

    def __init__(self, target, payload, say):
        sys.path.insert(0, HERE)
        import a2benchctl
        self.ctl = a2benchctl
        self.link = a2benchctl.UdpLink(target)
        bench = a2benchctl.Bench(self.link, 1.0, 5)
        bench.poke(LOAD, payload)
        self.seq = (bench.seq + 1) & 0xFFFF or 1
        self.run = a2benchctl.build(a2benchctl.BC_RUN, self.seq, struct.pack('<BHBBB', 0, ENTRY, 0, 0, 0))
        self.link.flush()
        self.link.send(self.run)
        say('a2flash.bin loaded and started through a2bench')

    def result(self, say):
        """The program's A and output. Asked again is answered from a2bench's cache."""
        for attempt in range(6):
            for raw in self.link.frames(2.0):
                try:
                    kind, seq, body = self.ctl.parse(raw)
                except self.ctl.PacketError:
                    continue
                if seq == self.seq and kind == self.ctl.BR_RUN:
                    status = body[0]
                    say('the Apple says: %s (status %d)' %
                        (self.ctl.text_of(body[8:]).strip().replace('\n', ' / '), status))
                    return status
            self.link.send(self.run)
        raise NoAnswer('a2bench did not answer after the flasher')


def main(argv=None):
    number = lambda s: int(s, 0)
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('image')
    ap.add_argument('--unit', type=number, required=True, help='the SmartPort unit in slot 5')
    ap.add_argument('--allow-unit1', action='store_true', help='unit 1 is what booted the machine')
    ap.add_argument('--first-block', type=number, default=0)
    ap.add_argument('--host', default='192.0.2.2', help='the Uthernet II')
    ap.add_argument('--port', type=number, default=PORT)
    ap.add_argument('--no-crc', action='store_true', help='rely on the UDP checksum (faster)')
    ap.add_argument('--timeout', type=float, default=0.5)
    ap.add_argument('--retries', type=int, default=20)
    ap.add_argument('--launch', action='store_true', help='load and start a2flash.bin through a2bench')
    ap.add_argument('--bench', default='192.0.2.2:6503', help='a2bench, with --launch')
    ap.add_argument('--payload', default=os.path.join(HERE, '..', 'build', 'a2flash', 'a2flash.bin'))
    a = ap.parse_args(argv)
    say = lambda text: print('a2flash: ' + text, flush=True)
    a.start_retries = a.retries
    try:
        with open(a.image, 'rb') as f:
            image = f.read()
        if a.launch:
            with open(a.payload, 'rb') as f:
                payload = f.read()
    except OSError as e:
        ap.error(str(e))
    if not image or len(image) % 512:
        ap.error('%s is %d bytes, not a whole number of 512-byte blocks' % (a.image, len(image)))
    if not 0 <= a.first_block or a.first_block + len(image) // 512 > 0xFFFF:
        ap.error('at most 65535 blocks, --first-block included')
    if not 1 <= a.unit <= 127:
        ap.error('--unit is 1 to 127')
    if a.unit == 1 and not a.allow_unit1:
        ap.error('unit 1 is what booted the machine: --allow-unit1 if it is really meant')
    try:
        bench = Bench(a.bench, payload, say) if a.launch else None
        apple = Apple(a.host, a.port, a.timeout, a.retries)
        flash(apple, image, a, say)
        return (1 if bench.result(say) else 0) if bench else 0
    except Refused as e:
        say('refused: %s' % e)
        return 1
    except NoAnswer as e:
        say(str(e))
        return 3
    except Exception as e:                      # a2bench's own errors, and the network's
        say('%s: %s' % (type(e).__name__, e))
        return 1


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(1)
