#!/usr/bin/env python3
"""a2benchctl -- the host side of a2bench, the lights-out resident control payload (A2-944).

The //e boots a2pxe.po from the A2Pico, a2pxe fetches a2bench.bin from tools/a2pxed.py, and from
then on the machine is an instrument with no keyboard: this tool talks to it over the Uthernet II
(UDP, the port a2pxe sends from, 6503 on the bench) or the Super Serial Card in slot 2 (9600 8N1,
which also takes the text console help/status/info/boot/reboot).

    a2pxed.py --payload build/a2pxe/a2bench.bin            # once, on the host; boots the //e
    a2benchctl.py ping                                      # --udp defaults to $A2_BENCH_UDP
    a2benchctl.py info
    a2benchctl.py peek 0x0800 64                            # main memory; --aux for the other bank
    a2benchctl.py poke 0x2000 a9ff8d00c060                  # or --file; --unsafe for page 0-1, I/O
    a2benchctl.py run build/test.bin --addr 0x2000          # load, run, print what it printed
    a2benchctl.py boot --unit 2                             # boot SmartPort unit 2 of slot 5 (A2-1301)
    a2benchctl.py chainboot --slot 5                        # boot the card in slot 5 (a2pxe again)
    a2benchctl.py reboot --wait 30
    a2benchctl.py --serial /dev/ttyUSB0 --baud 9600 info    # (the bench's: owner-authorised only)

--pace MS puts MS milliseconds between the bytes sent on the serial line. It is for an a2bench
older than A2-958, which overran the 6551 on a frame sent back to back; the current one does not
need it (default 0).

Every request is numbered and repeated (--retries) until it is answered; the device answers a
repeated request from its cache and does not run it twice, so a lost answer costs a repeat, not a
second RUN. Frames: os/maux/a2pxe/a2bench.h. Pure Python 3, standard library only.

Exit status: 0 done, 1 the device refused or what came back did not check, 2 usage, 3 no answer.
`run` exits 0 too (the program's A is printed on standard error; --propagate makes it the exit
status, 0-255, which cannot be told from the codes above).
"""
import argparse
import binascii
import json
import os
import random
import select
import socket
import struct
import sys
import time

try:
    import termios
except ImportError:                         # not on this platform: UDP only
    termios = None

DEFAULT_UDP = os.environ.get('A2_BENCH_UDP') or ('%s:6503' % os.environ.get('A2_APPLE_IP', '192.0.2.2'))
BC_PING, BR_PONG = 0x20, 0x21
BC_INFO, BR_INFO = 0x22, 0x23
BC_PEEK, BR_DATA = 0x24, 0x25
BC_POKE, BR_ACK = 0x26, 0x27
BC_RUN, BR_RUN = 0x28, 0x29
BC_OUTPUT, BR_OUT = 0x2A, 0x2B
BC_CHAIN = 0x2C
BC_REBOOT = 0x2E
BC_BOOT = 0x30
BR_ERROR = 0x3F
BODY_MAX = 264
DATA_MAX = 255
HEADER, TRAILER = 8, 2
ERRORS = {1: 'bad request', 2: 'unknown command', 3: 'range', 4: 'protected', 5: 'no aux memory',
          6: 'no SmartPort in slot 5', 7: 'the SmartPort read failed'}
CAPS = {1: 'W5100', 2: 'SSC', 4: 'enhanced //e', 8: 'aux memory', 16: '80 columns',
        32: 'CoGS'}
CAP_COGS = 32                    # proposed BR_INFO capability bit 5 (Slot-6 CoGS/W5500)


class PacketError(ValueError):
    pass


class NoAnswer(Exception):
    pass


class DeviceError(Exception):
    pass


class UsageError(Exception):
    pass


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE (poly $1021, init $FFFF)."""
    return binascii.crc_hqx(data, crc)


def build(ptype, seq, body=b''):
    pkt = b'A2' + bytes([ptype, 0]) + struct.pack('<HH', seq & 0xFFFF, len(body)) + body
    return pkt + struct.pack('<H', crc16(pkt))


def parse(datagram):
    """(type, seq, body); PacketError unless it is one whole, checked frame."""
    if len(datagram) < HEADER + TRAILER:
        raise PacketError('short')
    if datagram[:2] != b'A2':
        raise PacketError('magic')
    ptype, _flags, seq, length = struct.unpack_from('<BBHH', datagram, 2)
    if HEADER + length + TRAILER != len(datagram):
        raise PacketError('length')
    if crc16(datagram[:HEADER + length]) != struct.unpack_from('<H', datagram, HEADER + length)[0]:
        raise PacketError('crc')
    return ptype, seq, datagram[HEADER:HEADER + length]


# ---- transports --------------------------------------------------------------------------------------
class UdpLink:
    def __init__(self, target):
        host, _, port = target.rpartition(':')
        if not host or not port.isdigit():
            raise ValueError('--udp wants HOST:PORT, not %r' % target)
        self.addr = (host, int(port))
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.name = 'UDP %s:%s' % self.addr

    def send(self, frame):
        self.sock.sendto(frame, self.addr)

    def frames(self, timeout):
        """Frames arriving within TIMEOUT seconds (whole datagrams, whatever they hold)."""
        end = time.monotonic() + timeout
        while True:
            left = end - time.monotonic()
            if left <= 0:
                return
            r, _, _ = select.select([self.sock], [], [], left)
            if not r:
                return
            try:
                data, src = self.sock.recvfrom(4096)
            except ConnectionRefusedError:
                continue
            yield data

    def flush(self):
        self.sock.setblocking(False)
        try:
            while True:
                self.sock.recvfrom(4096)
        except (BlockingIOError, ConnectionRefusedError):
            pass
        finally:
            self.sock.setblocking(True)

    def close(self):
        self.sock.close()


BAUDS = {}
if termios:
    for _n in (1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200):
        if hasattr(termios, 'B%d' % _n):
            BAUDS[_n] = getattr(termios, 'B%d' % _n)


class SerialLink:
    """A serial line as a byte stream: a frame is found by its magic, length and CRC, and what
    does not fit is skipped a byte at a time (so noise, an echo or half a frame costs nothing)."""

    def __init__(self, device, baud=9600, pace=0.0):
        self.pace = pace / 1000.0                               # seconds between bytes
        if termios is None:
            raise ValueError('no termios here: use --udp')
        if baud not in BAUDS:
            raise ValueError('baud %d: one of %s' % (baud, ', '.join(map(str, sorted(BAUDS)))))
        self.fd = os.open(device, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        attrs = termios.tcgetattr(self.fd)
        attrs[0] = termios.IGNBRK | termios.IGNPAR                    # iflag: raw
        attrs[1] = 0                                                  # oflag
        attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL       # cflag: 8N1, no flow control
        attrs[3] = 0                                                  # lflag
        attrs[4] = attrs[5] = BAUDS[baud]
        attrs[6][termios.VMIN] = 0
        attrs[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, attrs)
        self.buf = bytearray()
        self.name = 'serial %s %d 8N1' % (device, baud)

    def send(self, frame):
        view = memoryview(frame)
        while view:
            _, w, _ = select.select([], [self.fd], [], 5)
            if not w:
                raise NoAnswer('the serial line does not accept bytes')
            n = os.write(self.fd, view[:1] if self.pace else view)
            view = view[n:]
            if self.pace and view:
                termios.tcdrain(self.fd)                        # the byte gone, then the pause
                time.sleep(self.pace)

    def _fill(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        try:
            data = os.read(self.fd, 4096)
        except (BlockingIOError, OSError):
            return False
        self.buf += data
        return bool(data)

    def _take(self):
        """A frame in the buffer, if any candidate ('A2' and a length) is a whole, checked one: the
        first candidate may be noise that looks like a header and wants more bytes than will come, so
        every one is tried. Bytes before a frame are dropped, and so is what no candidate can use."""
        buf = self.buf
        keep = len(buf) - 1 if buf[-1:] == b'A' else len(buf)
        at = buf.find(b'A2')
        while at >= 0:
            if len(buf) - at < HEADER:
                keep = min(keep, at)
                break
            length = struct.unpack_from('<H', buf, at + 6)[0]
            total = HEADER + length + TRAILER
            if length <= BODY_MAX:
                if len(buf) - at < total:
                    keep = min(keep, at)
                else:
                    frame = bytes(buf[at:at + total])
                    try:
                        parse(frame)
                    except PacketError:
                        pass
                    else:
                        del buf[:at + total]
                        return frame
            at = buf.find(b'A2', at + 1)
        del buf[:keep]
        return None

    def frames(self, timeout):
        end = time.monotonic() + timeout
        while True:
            frame = self._take()
            while frame:
                yield frame
                frame = self._take()
            left = end - time.monotonic()
            if left <= 0 or not self._fill(left):
                if time.monotonic() >= end:
                    return

    def flush(self):
        self.buf.clear()
        try:
            termios.tcflush(self.fd, termios.TCIFLUSH)
        except termios.error:
            pass

    def close(self):
        os.close(self.fd)


# ---- the conversation ---------------------------------------------------------------------------------
class Bench:
    def __init__(self, link, timeout=1.0, retries=5, verbose=False):
        self.link = link
        self.timeout = timeout
        self.retries = retries
        self.verbose = verbose
        self.seq = random.randrange(1, 0x10000)         # not 1: the device remembers the last request
        self.sent = 0

    def ask(self, ptype, body=b'', want=None):
        """Send a request, repeat it until it is answered: (type, body). DeviceError on BR_ERROR."""
        self.seq = (self.seq + 1) & 0xFFFF or 1
        frame = build(ptype, self.seq, body)
        want = want if want is not None else ptype + 1
        for attempt in range(1 + self.retries):
            self.link.flush()
            self.link.send(frame)
            self.sent += 1
            if self.verbose and attempt:
                print('a2benchctl: asking again (%d)' % attempt, file=sys.stderr)
            for raw in self.link.frames(self.timeout):
                try:
                    rtype, rseq, rbody = parse(raw)
                except PacketError:
                    continue                            # damaged on the way: wait for the repeat
                if rseq != self.seq:
                    continue                            # an old answer
                if rtype == BR_ERROR:
                    code = rbody[0] if rbody else 0
                    raise DeviceError('%s (%d): %s' % (ERRORS.get(code, 'error'), code,
                                                       rbody[1:].decode('ascii', 'replace')))
                if rtype == want:
                    return rbody
        raise NoAnswer('no answer from %s after %d tries' % (self.link.name, 1 + self.retries))

    # -- commands
    def ping(self, data=b''):
        t0 = time.monotonic()
        body = self.ask(BC_PING, data)
        if body != data:
            raise DeviceError('the echo is not what was sent')
        return time.monotonic() - t0

    def info(self):
        b = self.ask(BC_INFO)
        if len(b) != 28:
            raise DeviceError('INFO is %d bytes, not 28' % len(b))
        (ver, tr, caps, boot, w5, ssc, base, end, lo, hi, maxd, cmds, bad, rep, frames) = \
            struct.unpack('<BBBBBBHHHHHIHHI', b)
        return {'version': ver, 'transport': {1: 'UDP', 2: 'serial'}.get(tr, str(tr)),
                'capabilities': [n for bit, n in CAPS.items() if caps & bit], 'boot_slot': boot,
                'w5100_slot': w5, 'ssc_slot': ssc, 'resident': [base, end], 'free_ram': [lo, hi],
                'max_data': maxd, 'commands': cmds, 'bad_frames': bad, 'repeats': rep, 'frames': frames}

    def peek(self, addr, length, aux=False):
        out = bytearray()
        while length:
            n = min(length, DATA_MAX)
            b = self.ask(BC_PEEK, struct.pack('<BHH', 1 if aux else 0, addr, n))
            space, a, cnt, crc = struct.unpack_from('<BHHH', b)
            data = b[7:]
            if (space, a, cnt) != (1 if aux else 0, addr, n) or len(data) != n or crc16(data) != crc:
                raise DeviceError('PEEK $%04X: the answer does not check' % addr)
            out += data
            addr += n
            length -= n
        return bytes(out)

    def poke(self, addr, data, aux=False, unsafe=False):
        """Write DATA; each chunk is read back by the device and its CRC-16 compared with ours."""
        done = 0
        while done < len(data):
            chunk = data[done:done + DATA_MAX]
            b = self.ask(BC_POKE, struct.pack('<BBH', 1 if aux else 0, 1 if unsafe else 0, addr + done) + chunk)
            space, a, cnt, crc = struct.unpack_from('<BHHH', b)
            if (a, cnt) != (addr + done, len(chunk)) or crc != crc16(chunk):
                raise DeviceError('POKE $%04X: what memory holds is not what was sent' % (addr + done))
            done += len(chunk)

    def run(self, addr, a=0, x=0, y=0):
        """(a, x, y, p, output bytes, lost)."""
        b = self.ask(BC_RUN, struct.pack('<BHBBB', 0, addr, a, x, y))
        ra, rx, ry, rp, outlen, lost = struct.unpack_from('<BBBBHH', b)
        out = bytearray(b[8:])
        while len(out) < outlen:
            at = len(out)
            n = min(DATA_MAX, outlen - at)
            c = self.ask(BC_OUTPUT, struct.pack('<HH', at, n))
            off, cnt, crc = struct.unpack_from('<HHH', c)
            data = c[6:]
            if (off, cnt) != (at, n) or len(data) != n or crc16(data) != crc:
                raise DeviceError('OUTPUT at %d does not check' % at)
            out += data
        return ra, rx, ry, rp, bytes(out), lost

    def chain(self, kind, arg):
        self.ask(BC_CHAIN, struct.pack('<BH', kind, arg), want=BR_ACK)

    def boot(self, unit):
        """Read block 0 of the slot 5 SmartPort unit to $0800 and enter it at $0801."""
        body = self.ask(BC_BOOT, bytes([unit]), want=BR_ACK)
        if body != bytes([unit]):
            raise DeviceError('BOOT: the answer is not the unit')

    def reboot(self):
        self.ask(BC_REBOOT, want=BR_ACK)


def text_of(data):
    """What COUT printed: the high bit off, carriage return as a newline."""
    return bytes((b & 0x7F) for b in data).replace(b'\r', b'\n').decode('ascii', 'replace')


PACE_MAX = 100.0


def pace_ms(text):
    """--pace: milliseconds between bytes, 0 to PACE_MAX."""
    try:
        ms = float(text)
    except ValueError:
        raise argparse.ArgumentTypeError('%r is not a number of milliseconds' % text) from None
    if not 0.0 <= ms <= PACE_MAX:                               # not a number fails this too
        raise argparse.ArgumentTypeError('%s ms is outside 0 to %g' % (text, PACE_MAX))
    return ms


def parse_int(s):
    """0x2000, 8192 or $2000 (the Apple way)."""
    s = s.strip()
    return int(s[1:], 16) if s.startswith('$') else int(s, 0)


def hexdump(data, addr):
    for i in range(0, len(data), 16):
        row = data[i:i + 16]
        print('%04X: %-47s  %s' % ((addr + i) & 0xFFFF, ' '.join('%02X' % b for b in row),
                                   ''.join(chr(b) if 32 <= b < 127 else '.' for b in row)))


def main(argv=None):
    ap = argparse.ArgumentParser(description='Control an Apple //e running a2bench (A2-944)')
    g = ap.add_mutually_exclusive_group()
    g.add_argument('--udp', metavar='HOST:PORT', help='the Uthernet II (default %s)' % DEFAULT_UDP)
    g.add_argument('--serial', metavar='DEVICE', help='the SSC in slot 2, as a serial device')
    ap.add_argument('--baud', type=int, default=9600, help='with --serial (default 9600, 8N1)')
    ap.add_argument('--pace', type=pace_ms, default=0.0, metavar='MS',
                    help='with --serial: milliseconds between bytes sent, 0-100 (default 0)')
    ap.add_argument('--timeout', type=float, default=1.0, help='seconds to wait for an answer')
    ap.add_argument('--retries', type=int, default=5, help='repeats of an unanswered request')
    ap.add_argument('-v', '--verbose', action='store_true')
    sub = ap.add_subparsers(dest='cmd', required=True)
    p = sub.add_parser('ping', help='is it there? how long does an answer take')
    p.add_argument('--size', type=int, default=0, help='bytes to echo (0-64)')
    p.add_argument('--count', type=int, default=1)
    p = sub.add_parser('info', help='what it is: version, hardware, memory, counters')
    p.add_argument('--json', action='store_true')
    p = sub.add_parser('peek', help='read memory')
    p.add_argument('addr', type=parse_int)
    p.add_argument('len', type=parse_int)
    p.add_argument('--aux', action='store_true', help='the auxiliary bank')
    p.add_argument('--raw', action='store_true', help='the bytes themselves, not a hex dump')
    p = sub.add_parser('poke', help='write memory (read back and checked)')
    p.add_argument('addr', type=parse_int)
    p.add_argument('bytes', nargs='?', help='hex digits')
    p.add_argument('--file', help='the bytes of a file')
    p.add_argument('--aux', action='store_true')
    p.add_argument('--unsafe', action='store_true', help='allow page 0-1 and I/O ($C000-$C0FF)')
    p = sub.add_parser('load', help='put a file in memory')
    p.add_argument('file')
    p.add_argument('addr', type=parse_int)
    p.add_argument('--aux', action='store_true')
    p = sub.add_parser('run', help='load a binary, run it, print what it printed')
    p.add_argument('file')
    p.add_argument('--addr', type=parse_int, default=0x2000, help='where it loads (default $2000)')
    p.add_argument('--entry', type=parse_int, help='where it starts (default: where it loads)')
    p.add_argument('--args', default='0,0,0', help='A,X,Y at entry')
    p.add_argument('--propagate', action='store_true', help='exit with the program\'s A')
    p = sub.add_parser('runat', help='run what is already in memory')
    p.add_argument('addr', type=parse_int)
    p.add_argument('--args', default='0,0,0')
    p.add_argument('--propagate', action='store_true')
    p = sub.add_parser('boot', help='boot a SmartPort unit of the card in slot 5 (1-8)')
    p.add_argument('--unit', type=int, default=1, help='the SmartPort unit (1-8, default 1)')
    p = sub.add_parser('chainboot', help='boot a slot (1-7), or enter a payload loaded at an address')
    g = p.add_mutually_exclusive_group()
    g.add_argument('--slot', type=int, default=5)
    g.add_argument('--addr', type=parse_int, help='enter the code at ADDR as a2pxe does (a2nbd.bin)')
    p = sub.add_parser('reboot', help='boot slot 5 again (a2pxe)')
    p.add_argument('--wait', type=float, default=0, help='seconds to wait for a2bench to come back')
    a = ap.parse_args(argv)

    if a.pace and not a.serial:
        print('a2benchctl: --pace is for --serial', file=sys.stderr)
        return 2
    try:
        link = SerialLink(a.serial, a.baud, a.pace) if a.serial else UdpLink(a.udp or DEFAULT_UDP)
    except (ValueError, OSError) as e:
        print('a2benchctl: %s' % e, file=sys.stderr)
        return 2
    bench = Bench(link, a.timeout, a.retries, a.verbose)
    try:
        return command(a, bench)
    except UsageError as e:
        print('a2benchctl: %s' % e, file=sys.stderr)
        return 2
    except NoAnswer as e:
        print('a2benchctl: %s' % e, file=sys.stderr)
        return 3
    except DeviceError as e:
        print('a2benchctl: %s' % e, file=sys.stderr)
        return 1
    finally:
        link.close()


def regs(text):
    try:
        v = [int(x, 0) for x in text.split(',')]
    except ValueError:
        v = []
    if len(v) != 3 or any(not 0 <= x < 256 for x in v):
        raise UsageError('--args is A,X,Y: three numbers 0-255')
    return v


def report_run(a, res):
    ra, rx, ry, rp, out, lost = res
    sys.stdout.write(text_of(out))
    sys.stdout.flush()
    print('a2benchctl: returned A=$%02X X=$%02X Y=$%02X P=$%02X, %d bytes of output%s' % (
        ra, rx, ry, rp, len(out), ', %d lost' % lost if lost else ''), file=sys.stderr)
    return ra if a.propagate else 0


def command(a, b):
    if a.cmd == 'ping':
        if not 0 <= a.size <= 64:
            raise UsageError('--size is 0-64')
        for i in range(a.count):
            dt = b.ping(bytes((i + j) & 255 for j in range(a.size)))
            print('pong from %s: %d bytes, %.1f ms' % (b.link.name, a.size, dt * 1000))
        return 0
    if a.cmd == 'info':
        info = b.info()
        if a.json:
            print(json.dumps(info))
        else:
            print('a2bench %d, answering on %s' % (info['version'], info['transport']))
            print('hardware: %s' % ', '.join(info['capabilities']))
            print('slots: boot %d, W5100 %d, SSC %d' % (info['boot_slot'], info['w5100_slot'], info['ssc_slot']))
            print('free RAM $%04X-$%04X, resident $%04X-$%04X, %d data bytes a frame' % (
                info['free_ram'][0], info['free_ram'][1], info['resident'][0], info['resident'][1], info['max_data']))
            print('%d commands, %d bad frames, %d repeats, %d frames idle' % (
                info['commands'], info['bad_frames'], info['repeats'], info['frames']))
        return 0
    if a.cmd == 'peek':
        data = b.peek(a.addr, a.len, a.aux)
        if a.raw:
            sys.stdout.buffer.write(data)
        else:
            hexdump(data, a.addr)
        return 0
    if a.cmd == 'poke':
        if (a.bytes is None) == (a.file is None):
            raise UsageError('poke wants hex digits or --file')
        try:
            data = bytes.fromhex(a.bytes) if a.bytes else open(a.file, 'rb').read()
        except (ValueError, OSError) as e:
            raise UsageError(str(e))
        b.poke(a.addr, data, a.aux, a.unsafe)
        print('poked %d bytes at $%04X' % (len(data), a.addr))
        return 0
    if a.cmd == 'load':
        try:
            data = open(a.file, 'rb').read()
        except OSError as e:
            raise UsageError(str(e))
        b.poke(a.addr, data, a.aux)
        print('loaded %d bytes at $%04X' % (len(data), a.addr))
        return 0
    if a.cmd in ('run', 'runat'):
        r = regs(a.args)
        if a.cmd == 'run':
            try:
                data = open(a.file, 'rb').read()
            except OSError as e:
                raise UsageError(str(e))
            b.poke(a.addr, data)
            entry = a.entry if a.entry is not None else a.addr
        else:
            entry = a.addr
        return report_run(a, b.run(entry, *r))
    if a.cmd == 'boot':
        if not 1 <= a.unit <= 8:
            raise UsageError('--unit is 1-8')
        b.boot(a.unit)
        print('booting unit %d' % a.unit)
        return 0
    if a.cmd == 'chainboot':
        if a.addr is not None:
            b.chain(2, a.addr)
            print('entering the code at $%04X' % a.addr)
        else:
            if not 1 <= a.slot <= 7:
                raise UsageError('--slot is 1-7')
            b.chain(1, a.slot)
            print('booting slot %d' % a.slot)
        return 0
    if a.cmd == 'reboot':
        before = None
        try:
            before = b.info()['commands']
        except (NoAnswer, DeviceError):
            pass
        b.reboot()
        print('rebooting (slot 5: a2pxe)')
        if a.wait:
            end = time.monotonic() + a.wait
            went = False
            probe = Bench(b.link, 0.3, 0, False)
            while time.monotonic() < end:
                try:
                    n = probe.info()['commands']
                except (NoAnswer, DeviceError):
                    went = True
                    time.sleep(0.2)
                    continue
                if went or (before is not None and n < before):
                    print('a2bench is back (%d commands since it started)' % n)
                    return 0
                time.sleep(0.2)
            print('a2benchctl: a2bench did not come back in %g s' % a.wait, file=sys.stderr)
            return 3
        return 0
    return 2


if __name__ == '__main__':
    sys.exit(main())
