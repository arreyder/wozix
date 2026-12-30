#!/usr/bin/env python3
"""a2flash -- write a disk image to a SmartPort unit of a //e over the Uthernet II (A2-958).

    a2flash.py --unit 2 image.po                     # a2flash.bin is already running
    a2flash.py --unit 2 --launch image.po            # load and start it through a2bench first

The Apple side is os/maux/a2flash (a2flash.bin, at $4000; $4003 is its subroutine entry).
Unit 1 is what booted the machine: it is written only with --allow-unit1, and the Apple refuses
it too without being told. Every datagram carries a CRC-16 that the Apple checks before it
writes; --fast selects that no-CRC mode plus a pipelined --window 8 (an explicit --window
overrides the window only); --no-crc has it rely on the UDP checksum instead (1.5 to 2 times faster on the model;
that the W5100 drops a datagram with a bad one is assumed, not verified). --window N keeps up to
N data datagrams in flight instead of one at a time: the per-datagram CRC-16 stays on, so the
transfer is still verified, and the round trip leaves all but every Nth datagram. The Apple's
rewind answer (E_SEQ) drives loss recovery; a transfer that keeps drawing rewinds narrows the
window back to one (the safe fallback). An Apple that refuses the no-CRC flag is retried
CRC-checked. A window that stops making progress -- silence, or nothing but CRC rejections --
gives up after --retries consecutive rounds (exit 3) instead of resending forever. --stats adds
one summary line (datagrams sent/resent, round-trip waits, window, CRC mode) at the end.
--json prints one deterministic JSON result object on stdout (progress goes to stderr; no
elapsed-time fields) and keeps the same exit codes; usage/validation errors also emit one
ok:false JSON object (status "invalid", exit 2), and runtime failure objects include the
requested/effective mode plus sent/resent/rewind progress counters. --timeout must be finite,
positive and at most 300 seconds, --retries 1..1000, --window 1..32, --port 1..65535 and
--unit 1..127, all validated before any datagram is sent; an E_SEQ answer may only ask for
a datagram already sent. --allow-unit1 sets FL_UNIT1 only for unit 1.

Exit: 0 written, 1 refused or failed, 2 usage, 3 no answer.

--cogs is the Slot-6 A2CoGS host side: listen on TCP --bind:--port for the card's AF byte
stream (A2CoGS CONNECT/SEND/DATA; see docs/architecture/a2cogs-slot6-transport.md)."""
import argparse
import binascii
import json
import math
import os
import select
import socket
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PORT = 6504
ENTRY = 0x4003
LOAD = 0x4000
PACKET = 1024
MAX_FRAME_BODY = 2048
FL_UNIT1, FL_NOCRC = 1, 2
ERRORS = {1: 'bad request', 2: 'unit refused', 3: 'no such unit', 4: 'the image does not fit the unit',
          5: 'a block would not write', 6: 'out of sequence', 7: 'CRC', 8: 'the unit is write protected',
          9: 'no session', 10: 'aborted'}
E_SEQ, E_CRC = 6, 7
RESULT_SCHEMA = 'a2flash-result-v1'
MAX_TIMEOUT = 300.0
MAX_RETRIES = 1000
FAST_WINDOW = 8                 # --fast: --no-crc plus this pipelined window


def option_tokens(argv):
    """Option tokens before the first '--' separator; later tokens are operands."""
    for index, token in enumerate(argv):
        if token == '--':
            return list(argv[:index])
    return list(argv)


def json_option_requested(tokens):
    """True when option tokens (before '--') select --json, including its prefixes."""
    for token in tokens:
        if not token.startswith('--'):
            continue
        name = token.split('=', 1)[0]
        if name == '--json' or (name.startswith('--j') and '--json'.startswith(name)):
            return True
    return False


def _valid_ascii_token(value):
    return bool(value) and all(0x21 <= ord(ch) <= 0x7E for ch in value)


def emit_invalid(message, unit=None, blocks=None):
    """A machine-readable validation/usage failure for --json mode (exit 2)."""
    doc = {'schema': RESULT_SCHEMA, 'ok': False, 'status': 'invalid',
           'error': message, 'unit': unit, 'blocks': blocks}
    print(json.dumps(doc, sort_keys=True, separators=(',', ':')), flush=True)
    print('a2flash: ' + message, file=sys.stderr, flush=True)
    raise SystemExit(2)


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


class AfStream:
    """AF frames over a byte stream (A2-2037 frames, Slot-6 CoGS TCP transport).

    A TCP stream has no datagram boundaries: one recv can carry half a frame or
    several frames.  The AF header's length and CRC-16 make a frame self-delimiting,
    so the host scans for 'AF', waits for the advertised body plus trailer, and
    keeps the rest for the next call.  Garbage between frames is skipped one byte
    at a time; a frame that fails the CRC is treated as garbage and rescanned.
    """

    def __init__(self, limit=MAX_FRAME_BODY):
        self.limit = limit
        self.buf = bytearray()

    def feed(self, data):
        self.buf.extend(data)
        out = []
        while True:
            i = self.buf.find(b'AF')
            if i < 0:
                if self.buf and self.buf[-1] == ord('A'):
                    self.buf[:] = self.buf[-1:]
                else:
                    self.buf.clear()
                break
            if i:
                del self.buf[:i]
            if len(self.buf) < 8:
                break
            _seq, length = struct.unpack_from('<HH', self.buf, 4)
            if length > self.limit:
                del self.buf[:1]
                continue
            total = length + 10
            if len(self.buf) < total:
                break
            got = parse(bytes(self.buf[:total]))
            if got is None:
                del self.buf[:1]
                continue
            del self.buf[:total]
            out.append(got)
        return out


class Apple:
    def __init__(self, host, port, timeout, retries):
        self.addr = (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.timeout, self.retries = timeout, retries
        self.resent = 0
        self.sent = 0
        self.waits = 0
        self.rewinds = 0

    def send(self, kind, seq, body=b''):
        """One datagram, no wait (the pipelined path)."""
        self.sent += 1
        self.sock.sendto(frame(kind, seq, body), self.addr)

    def wait(self, deadline):
        """One checked answer, or None at the deadline; stale and damaged ones are skipped."""
        self.waits += 1
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                return None
            self.sock.settimeout(left)
            try:
                got = parse(self.sock.recv(2048))
            except socket.timeout:
                return None
            except ConnectionRefusedError:
                time.sleep(0.05)
                continue
            if got:
                return got

    def poll(self):
        """An answer that is already here, or None, without waiting (draining a burst)."""
        self.sock.settimeout(0)
        try:
            return parse(self.sock.recv(2048))
        except (socket.timeout, BlockingIOError):
            return None
        except ConnectionRefusedError:
            return None

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def exchange(self, kind, seq, body=b'', retries=None):
        """Send until it is answered: ('A', body) or ('E', body). A damaged one is sent again."""
        data = frame(kind, seq, body)
        for attempt in range(retries or self.retries):
            if attempt:
                self.resent += 1
            self.sent += 1
            self.waits += 1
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


class CogsApple:
    """Slot-6 A2CoGS transport: an AF byte stream over one accepted TCP connection.

    A2CoGS sockets are TCP (CONNECT/SEND/DATA/CLOSE); the card firmware opens a
    connection to this host's TCP listener and carries the same AF frames a2flash
    already uses.  The guest shim, not this host, drives the CoGS FIFO; the TCP
    stream is AF-framed by AfStream, so segmentation and coalescing are harmless.
    --window and --no-crc keep their existing semantics.
    """

    def __init__(self, bind, port, timeout, retries):
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.timeout, self.retries = timeout, retries
        self.resent = self.sent = self.waits = self.rewinds = 0
        self.framer = AfStream()
        self.queue = []
        self.closed = False
        try:
            self.listener.bind((bind, port))
            self.listener.listen(1)
            wait = max(0.05, timeout * retries)
            self.listener.settimeout(wait)
            try:
                self.conn, self.peer = self.listener.accept()
            except (socket.timeout, OSError):
                raise NoAnswer('no connection from the card on %s:%d' % (bind, port))
        finally:
            try:
                self.listener.close()
            except OSError:
                pass
        self.conn.settimeout(self.timeout)
        self.addr = '%s:%d' % self.peer[:2]

    def _write(self, data):
        if self.closed:
            raise NoAnswer('the card closed the %s connection' % self.addr)
        try:
            self.conn.sendall(data)
        except OSError as e:
            self.closed = True
            raise NoAnswer('connection to %s failed: %s' % (self.addr, e))
        self.sent += 1

    def send(self, kind, seq, body=b''):
        """One AF frame on the stream, no wait (the pipelined path)."""
        self._write(frame(kind, seq, body))

    def _read_more(self, deadline):
        left = deadline - time.monotonic()
        if left <= 0 or self.closed:
            return False
        try:
            r, _, _ = select.select([self.conn], [], [], left)
        except (OSError, ValueError):
            self.closed = True
            return False
        if not r:
            return False
        try:
            data = self.conn.recv(4096)
        except OSError:
            self.closed = True
            return False
        if not data:
            self.closed = True
            return False
        self.queue.extend(self.framer.feed(data))
        return True

    def wait(self, deadline):
        """One checked answer before the deadline, or None; damaged ones are skipped."""
        self.waits += 1
        while True:
            if self.queue:
                return self.queue.pop(0)
            if self.closed or not self._read_more(deadline):
                return None

    def poll(self):
        """An answer that is already here, or None, without waiting."""
        while not self.queue and not self.closed:
            if not self._read_more(time.monotonic()):
                break
        return self.queue.pop(0) if self.queue else None

    def close(self):
        for s in (getattr(self, 'conn', None), getattr(self, 'listener', None)):
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass

    def exchange(self, kind, seq, body=b'', retries=None):
        """Send an AF frame until answered: ('A', body) or ('E', body)."""
        data = frame(kind, seq, body)
        for attempt in range(retries or self.retries):
            if attempt:
                self.resent += 1
            self._write(data)
            end = time.monotonic() + self.timeout
            while True:
                got = self.wait(end)
                if got is None:
                    break
                if not got or got[1] != seq or got[0] not in 'AE':
                    continue
                if got[0] == 'E' and got[2] and got[2][0] == E_CRC:
                    break
                return got[0], got[2]
        raise NoAnswer('no answer from %s to %s %d' % (self.addr, kind, seq))


def refusal(body):
    code = body[0] if body else 0
    text = ERRORS.get(code, 'error %d' % code)
    if len(body) > 1 and body[1]:
        text += ' (SmartPort error $%02X)' % body[1]
    return Refused(text)


def start_flags(a):
    return ((FL_UNIT1 if a.unit == 1 and a.allow_unit1 else 0) |
            (FL_NOCRC if a.no_crc else 0))


def rewind_target(body, upper):
    """The datagram a valid E_SEQ asks for, strictly before `upper` (already sent)."""
    if len(body) < 4:
        raise Refused('the Apple sent a short E_SEQ answer')
    want = body[2] | body[3] << 8
    if want >= upper:
        raise Refused('the Apple asked to rewind to datagram %d, which was not already sent' % want)
    return want


def do_start(apple, a, say, blocks):
    """START, with the safe fallback: an Apple that refuses the no-CRC flag gets CRC back."""
    start = struct.pack('<BBHH', a.unit, start_flags(a), a.first_block, blocks)
    kind, body = apple.exchange('S', 0, start, retries=a.start_retries)
    if kind == 'E' and a.no_crc and body and body[0] == 1:
        say('the Apple answered "bad request" to the no-CRC flag: falling back to CRC-checked datagrams')
        a.no_crc = False
        start = struct.pack('<BBHH', a.unit, start_flags(a), a.first_block, blocks)
        kind, body = apple.exchange('S', 0, start, retries=a.start_retries)
    return kind, body


def pipelined(apple, image, a, say, packets):
    """Up to `window` data datagrams per round trip; the CRC-16 stays on. The Apple ACKs
    before it writes, so a clean link keeps the window full; E_SEQ rewinds it, and a transfer
    that draws two rewinds narrows the window back to one (the safe fallback)."""
    window, acked, next_seq, done, shown = a.window, 0, 0, set(), 0
    a.window_effective = window
    last_want = None
    stuck = 0                                       # A2-2069: rounds with no forward progress

    def handle(kind, seq, body):
        nonlocal window, acked, next_seq, done, last_want, stuck
        if seq in done or not acked <= seq < next_seq:
            return                                  # a stale answer
        if kind == 'A':
            done.add(seq)
            while acked in done:                    # slide over the answers that arrived early
                done.discard(acked)
                acked += 1
            stuck = 0
        elif body and body[0] == E_SEQ:
            if apple.rewinds >= 20:
                raise refusal(body)
            want = rewind_target(body, next_seq)    # must name a datagram already sent
            if want >= acked and want != last_want:
                last_want = want
                apple.rewinds += 1
                acked, next_seq, done = want, want, set()
                stuck = 0
                if apple.rewinds >= 2 and window > 1:
                    window = 1
                    a.window_effective = 1
                    say('the Apple keeps rewinding: the window is back to one datagram')
        elif body and body[0] == E_CRC:
            stuck += 1
            if stuck >= a.retries:                  # A2-2069: never fail open, never loop forever
                raise NoAnswer('the Apple keeps rejecting datagram %d (window %d, %d of %d datagrams acknowledged)'
                               % (seq, window, acked, packets))
            apple.resent += 1
            apple.send('D', seq, image[seq * PACKET:(seq + 1) * PACKET])
        else:
            raise refusal(body)

    while acked < packets:
        while next_seq < packets and next_seq < acked + window:
            apple.send('D', next_seq, image[next_seq * PACKET:(next_seq + 1) * PACKET])
            next_seq += 1
        got = apple.wait(time.monotonic() + a.timeout)
        if got is None:                             # the oldest one is what a rewind wants
            stuck += 1
            if stuck >= a.retries:                  # A2-2069: a silent Apple ends the transfer
                raise NoAnswer('the Apple stopped answering (window %d, %d of %d datagrams acknowledged)'
                               % (window, acked, packets))
            apple.resent += 1
            apple.send('D', acked, image[acked * PACKET:(acked + 1) * PACKET])
            continue
        while got:                                  # a burst of answers: one wait, not N
            handle(*got)
            got = apple.poll()
        percent = acked * 100 // packets
        if percent >= shown + 20:
            shown = percent - percent % 20
            say('%d%%' % shown)
    return window


def flash(apple, image, a, say):
    blocks = len(image) // 512
    packets = (blocks + 1) // 2
    a.window_effective = 1
    kind, body = do_start(apple, a, say, blocks)
    if kind == 'E':
        raise refusal(body)
    if len(body) < 4:
        raise Refused('the Apple sent a short START answer')
    size = body[1] | body[2] << 8 | body[3] << 16
    say('unit %d holds %d blocks; writing %d from block %d%s' %
        (a.unit, size, blocks, a.first_block, ', CRC off' if a.no_crc else ''))
    apple.resent = 0                # START may go unanswered while the payload is still starting
    apple.sent = 0
    apple.waits = 0
    apple.rewinds = 0
    began = time.monotonic()
    window = 1
    if a.window > 1:
        window = pipelined(apple, image, a, say, packets)
        a.window_effective = window
    else:
        seq, shown = 0, 0
        while seq < packets:
            kind, body = apple.exchange('D', seq, image[seq * PACKET:(seq + 1) * PACKET])
            if kind == 'A':
                seq += 1
            elif body and body[0] == E_SEQ:
                if apple.rewinds >= 20:
                    raise refusal(body)
                seq = rewind_target(body, seq)       # must name a datagram already sent
                apple.rewinds += 1
            else:
                raise refusal(body)
            percent = seq * 100 // packets
            if percent >= shown + 20:
                shown = percent - percent % 20
                say('%d%%' % shown)
    kind, body = apple.exchange('F', packets)
    if kind == 'E':
        raise refusal(body)
    if len(body) < 3:
        raise Refused('the Apple sent a short FINISH answer')
    written = body[1] | body[2] << 8
    if written != blocks:
        raise Refused('the Apple wrote %d blocks of %d' % (written, blocks))
    took = max(time.monotonic() - began, 1e-9)
    say('%d blocks written in %.2f s (%.1f KB/s), %d sent again' % (blocks, took, blocks / 2 / took, apple.resent))
    if a.stats:
        say('stats: sent=%d resent=%d waits=%d rewinds=%d window=%d crc=%s timeout=%g retries=%d' %
            (apple.sent, apple.resent, apple.waits, apple.rewinds, a.window_effective,
             'off (--no-crc)' if a.no_crc else 'on', a.timeout, a.retries))
    return {
        'schema': RESULT_SCHEMA,
        'ok': True,
        'status': 'written',
        'unit': a.unit,
        'first_block': a.first_block,
        'blocks': blocks,
        'packets': packets,
        'flags': start_flags(a),
        'no_crc': bool(a.no_crc),
        'no_crc_requested': bool(getattr(a, 'no_crc_requested', a.no_crc)),
        'window_requested': a.window,
        'window_effective': window,
        'written_blocks': written,
        'sent': apple.sent,
        'resent': apple.resent,
        'rewinds': apple.rewinds,
        'timeout': a.timeout,
        'retries': a.retries,
    }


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
    raw_argv = list(sys.argv[1:] if argv is None else argv)
    json_requested = json_option_requested(option_tokens(raw_argv))

    class Parser(argparse.ArgumentParser):
        def error(self, message):
            if json_requested:
                emit_invalid(message)
            super().error(message)

    number = lambda s: int(s, 0)
    ap = Parser(description=__doc__.split('\n')[0])
    ap.add_argument('image')
    ap.add_argument('--unit', type=number, required=True, help='the SmartPort unit in slot 5')
    ap.add_argument('--allow-unit1', action='store_true', help='unit 1 is what booted the machine')
    ap.add_argument('--cogs', action='store_true', help='Slot-6 CoGS transport: listen for an AF TCP stream instead of UDP')
    ap.add_argument('--bind', default='0.0.0.0', help='with --cogs, the local TCP address to listen on')
    ap.add_argument('--first-block', type=number, default=0)
    ap.add_argument('--host', default=os.environ.get('A2_APPLE_IP', '192.0.2.2'), help='the Uthernet II; env A2_APPLE_IP')
    ap.add_argument('--port', type=number, default=PORT)
    ap.add_argument('--no-crc', action='store_true', help='rely on the UDP checksum (faster)')
    ap.add_argument('--fast', action='store_true',
                    help='fast mode: --no-crc with --window %d (an explicit --window wins)' % FAST_WINDOW)
    ap.add_argument('--window', type=number, default=None,
                    help='data datagrams kept in flight, 1 to 32 (1 = one at a time; '
                         'default 1, or %d with --fast)' % FAST_WINDOW)
    ap.add_argument('--stats', action='store_true', help='one summary line at the end')
    ap.add_argument('--json', action='store_true',
                    help='print one deterministic JSON result object on stdout (progress on stderr)')
    ap.add_argument('--timeout', type=float, default=0.5)
    ap.add_argument('--retries', type=int, default=20)
    ap.add_argument('--launch', action='store_true', help='load and start a2flash.bin through a2bench')
    ap.add_argument('--bench', default=os.environ.get('A2_BENCH_UDP') or ('%s:6503' % os.environ.get('A2_APPLE_IP', '192.0.2.2')), help='a2bench, with --launch; env A2_BENCH_UDP')
    ap.add_argument('--payload', default=os.path.join(HERE, '..', 'build', 'a2flash', 'a2flash.bin'))
    a = ap.parse_args(argv)
    say = lambda text: print('a2flash: ' + text,
                             file=(sys.stderr if a.json else sys.stdout), flush=True)
    if a.fast:                    # A2-2351: one flag for the verified fast path; explicit --window wins
        a.no_crc = True
    if a.window is None:          # A2-2401: resolve the default here, after argparse, so any
        a.window = FAST_WINDOW if a.fast else 1   # spelling of an explicit --window wins
    a.start_retries = a.retries
    a.no_crc_requested = bool(a.no_crc)
    a.window_effective = 1

    def fail_usage(message, unit=None, blocks=None):
        if json_requested:
            emit_invalid(message, unit, blocks)
        ap.error(message)

    if a.cogs and a.launch:
        fail_usage('--launch uses a2bench over UDP; --cogs cannot be combined with --launch',
                   unit=a.unit)
    if not 1 <= a.window <= 32:
        fail_usage('--window is 1 to 32', unit=a.unit)
    if not math.isfinite(a.timeout) or not 0 < a.timeout <= MAX_TIMEOUT:
        fail_usage('--timeout must be positive, finite and at most %g seconds' % MAX_TIMEOUT,
                   unit=a.unit)
    if not 1 <= a.retries <= MAX_RETRIES:
        fail_usage('--retries must be 1 to %d' % MAX_RETRIES, unit=a.unit)
    if not 1 <= a.port <= 0xFFFF:
        fail_usage('--port is 1 to 65535', unit=a.unit)
    if a.unit == 1 and not a.allow_unit1:
        fail_usage('unit 1 is what booted the machine: --allow-unit1 if it is really meant',
                   unit=a.unit)
    if not 1 <= a.unit <= 127:
        fail_usage('--unit is 1 to 127', unit=a.unit)
    if not _valid_ascii_token(a.host):
        fail_usage('--host must be a non-empty printable ASCII token', unit=a.unit)
    if not _valid_ascii_token(a.bind):
        fail_usage('--bind must be a non-empty printable ASCII token', unit=a.unit)
    bench_host, sep, bench_port = a.bench.rpartition(':')
    if (not sep or not _valid_ascii_token(bench_host) or not bench_port.isascii()
            or not bench_port.isdigit() or not 1 <= int(bench_port) <= 0xFFFF):
        fail_usage('--bench wants HOST:PORT with a printable host and port 1..65535',
                   unit=a.unit)
    try:
        with open(a.image, 'rb') as f:
            image = f.read()
        if a.launch:
            with open(a.payload, 'rb') as f:
                payload = f.read()
    except OSError as e:
        fail_usage(str(e), unit=a.unit)
    blocks = len(image) // 512
    if not image or len(image) % 512:
        fail_usage('%s is %d bytes, not a whole number of 512-byte blocks' % (a.image, len(image)),
                   unit=a.unit, blocks=blocks)
    if not 0 <= a.first_block or a.first_block + blocks > 0xFFFF:
        fail_usage('at most 65535 blocks, --first-block included',
                   unit=a.unit, blocks=blocks)

    def emit(result):
        if a.json:
            print(json.dumps(result, sort_keys=True, separators=(',', ':')), flush=True)

    def emit_failure(status, error):
        if a.json:
            emit({'schema': RESULT_SCHEMA, 'ok': False, 'status': status, 'error': error,
                  'unit': a.unit, 'blocks': blocks,
                  'flags': start_flags(a),
                  'no_crc': bool(getattr(a, 'no_crc', False)),
                  'no_crc_requested': bool(getattr(a, 'no_crc_requested', False)),
                  'window_requested': a.window,
                  'window_effective': getattr(a, 'window_effective', 1),
                  'timeout': a.timeout, 'retries': a.retries,
                  'sent': getattr(apple, 'sent', 0) if apple is not None else 0,
                  'resent': getattr(apple, 'resent', 0) if apple is not None else 0,
                  'rewinds': getattr(apple, 'rewinds', 0) if apple is not None else 0})

    apple = None
    try:
        bench = Bench(a.bench, payload, say) if a.launch else None
        apple = (CogsApple(a.bind, a.port, a.timeout, a.retries) if a.cogs
                 else Apple(a.host, a.port, a.timeout, a.retries))
        result = flash(apple, image, a, say)
        if bench:
            status = bench.result(say)
            if status:
                result.update(ok=False, status='launch_failed', launch_status=status)
            else:
                result['launch_status'] = 0
            rc = 1 if status else 0
        else:
            rc = 0
        emit(result)
        return rc
    except Refused as e:
        say('refused: %s' % e)
        emit_failure('refused', str(e))
        return 1
    except NoAnswer as e:
        say(str(e))
        emit_failure('no_answer', str(e))
        return 3
    except Exception as e:                      # a2bench's own errors, and the network's
        say('%s: %s' % (type(e).__name__, e))
        emit_failure('error', '%s: %s' % (type(e).__name__, e))
        return 1
    finally:
        if apple is not None:
            apple.close()


if __name__ == '__main__':
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(1)
