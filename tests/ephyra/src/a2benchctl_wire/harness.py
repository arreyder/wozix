#!/usr/bin/env python3
"""ROCK `a2benchctl_wire` driver (A2-1310, HOST-only, 0 prod guest bytes).

Loads the sha256-pinned `tools/a2benchctl.py` (a temp copy: the Rust
harness applies exactly one mutation to the copy, never to the tree) and
runs one JSON scenario from stdin against a scripted fake link. Emits one
canonical `R ...` line per op; the Rust model must reproduce every line
byte-for-byte, so any drift in the real tool's behavior kills the case.

Scenario ops (JSON objects, one `R` line each):

    {"op": "crc",       "a": <len 0-16>, "b": <seed>}
    {"op": "build",     "a": <ptype 0-4>, "b": <seq hi>, "c": <len/seq lo>, "d": <seed>}
    {"op": "parse",     "a": <case 0-8>}
    {"op": "stream",    "a": <plan 0-8>}
    {"op": "boot",      "a": <unit 0-255>, "b": <reply 0-9>, "c": <lost 0-6>}
    {"op": "boot_text", "a": <text 0-5>,    "b": <reply 0-9>, "c": <lost 0-6>}
    {"op": "sscmode",   "a": <mode 0-4>}
    {"op": "sscdirect", "a": <mode 0-2>}
    {"op": "serial",    "a": <baud 0-2>}
    {"op": "text",      "a": <case 0-4>}
"""
import importlib.util
import io
import json
import os
import random
import struct
import sys

SEQ_PIN = 0x1234  # random.randrange(1, 0x10000) is pinned here
BAUD_POOL = (9600, 19200, 12345)
MODE_POOL = ('console', 'binary', 'text', 'CONSOLE', '')
UNIT_TEXT_POOL = ('-1', '-255', 'x', '1x', '', ' 2')


def load(path):
    spec = importlib.util.spec_from_file_location('abw_ctl', path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


def hexd(b):
    return b.hex().upper() if b else '-'


def enc(text):
    out = []
    for ch in text:
        if ch.isalnum() or ch in '_.-':
            out.append(ch)
        else:
            out.append('~%02X' % (ord(ch) & 0xFF))
    return ''.join(out)


def data_of(n, seed):
    return bytes(((seed + i * 13) & 0xFF) for i in range(n))


def build_inputs(op):
    ptypes = (0x20, 0x26, 0x30, 0x32, 0x3F)
    return ptypes[op['a'] % len(ptypes)], ((op['b'] << 8) | op['c']) & 0xFFFF, data_of(op['c'], op['d'])


def parse_pool(mod):
    good = mod.build(0x20, 0x1234, b'abc')
    bad_len = bytearray(good)
    bad_len[6] = (bad_len[6] + 1) & 0xFF
    bad_crc = bytearray(good)
    bad_crc[-1] ^= 0xFF
    return [
        good,
        b'A2',
        b'B2' + good[2:],
        bytes(bad_len),
        bytes(bad_crc),
        good + b'X',
        b'',
        mod.build(0x30, 0x0102, bytes([5])),
        mod.build(0x32, 0x0A0B, bytes([1])),
    ]


def stream_pool(mod):
    good = mod.build(0x20, 0x1234, b'abc')
    boot = mod.build(0x30, 0x1235, bytes([3]))
    corrupt = bytearray(good)
    corrupt[-1] ^= 0xFF
    return [
        [good],
        [b'\x99\x01' + good],
        [good[:7], good[7:]],
        [b'A2\x20\x00\x34\x12\x09\x01' + b'\x00' * 10],
        [bytes(corrupt) + boot],
        [good + b'A'],
        [b'A'],
        [b'A2\x20\x00\x34\x12\xF4\x01' + good],
        [good[:5]],
    ]


def replies(mod, reply, frame):
    seq = struct.unpack_from('<H', frame, 4)[0]
    body = frame[8:-2]
    if reply == 1:
        return [mod.build(mod.BR_ACK, seq, body)]
    if reply == 2:
        wrong = bytes([(body[0] + 1) & 0xFF]) if body else b''
        return [mod.build(mod.BR_ACK, seq, wrong)]
    if reply == 3:
        return [mod.build(mod.BR_ERROR, seq, bytes([3]) + b'unit 1-8')]
    if reply == 4:
        return [mod.build(mod.BR_ERROR, seq, bytes([6]) + b'no SmartPort in slot 5')]
    if reply == 5:
        return [mod.build(mod.BR_ERROR, seq, bytes([7]) + b'read failed')]
    if reply == 6:
        return [mod.build(mod.BR_ERROR, seq, b'')]
    if reply == 7:
        f = bytearray(mod.build(mod.BR_ACK, seq, body))
        f[-1] ^= 0xFF
        return [bytes(f)]
    if reply == 8:
        return [
            mod.build(mod.BR_ERROR, (seq - 1) & 0xFFFF, bytes([3]) + b'unit 1-8'),
            mod.build(mod.BR_ACK, seq, body),
        ]
    if reply == 9:
        return [mod.build(mod.BR_PONG, seq, b'')]
    return []


def make_fake(mod, reply, lost):
    class FakeLink:
        instances = []

        def __init__(self, target=None):
            self.name = 'UDP fake:1'
            self.sent = []
            self.queue = []
            self.attempt = 0
            FakeLink.instances.append(self)

        def flush(self):
            self.queue = []

        def send(self, frame):
            self.sent.append(frame)
            i = self.attempt
            self.attempt += 1
            self.queue = [] if i < lost else replies(mod, reply, frame)

        def frames(self, timeout):
            q = self.queue
            self.queue = []
            for raw in q:
                yield raw

        def close(self):
            pass

    return FakeLink


def run_main(mod, args):
    out, err = io.StringIO(), io.StringIO()
    old_out, old_err = sys.stdout, sys.stderr
    sys.stdout, sys.stderr = out, err
    exited = False
    try:
        rc = mod.main(args)
    except SystemExit as e:
        exited = True
        rc = e.code if isinstance(e.code, int) else 2
    except Exception as e:  # a mutated module may explode
        rc = -1
        err.write('crash:%s' % type(e).__name__)
    finally:
        sys.stdout, sys.stderr = old_out, old_err
    return rc, out.getvalue(), err.getvalue(), exited


def last_message(err):
    lines = err.strip().splitlines()
    text = lines[-1] if lines else ''
    if text.startswith('a2benchctl: '):
        text = text[len('a2benchctl: '):]
    return text


def cli_line(mod, tag, args, reply, lost):
    FakeLink = make_fake(mod, reply, lost)
    mod.UdpLink = FakeLink
    rc, out, err, exited = run_main(mod, ['--udp', 'fake:1'] + args)
    link = FakeLink.instances[-1] if FakeLink.instances else None
    sent = link.sent if link else []
    if exited:
        kind, text = 'exit', ''
    elif rc == 2:
        kind, text = 'usage', last_message(err)
    elif rc == 1:
        kind, text = 'error', last_message(err)
    elif rc == 3:
        kind, text = 'noanswer', last_message(err)
    elif rc == -1:
        kind, text = 'crash', last_message(err)
    else:
        kind, text = 'ok', last_message(err)
    return 'R %s rc=%d sent=%d frames=%s err=%s text=%s' % (
        tag, rc, len(sent), ';'.join(hexd(f) for f in sent) or '-', kind, enc(text))


def op_crc(mod, op):
    return 'R crc=%04X' % (mod.crc16(data_of(op['a'], op['b'])) & 0xFFFF)


def op_build(mod, op):
    ptype, seq, body = build_inputs(op)
    return 'R build=%s' % hexd(mod.build(ptype, seq, body))


def op_parse(mod, op):
    raw = parse_pool(mod)[op['a'] % 9]
    try:
        ptype, seq, body = mod.parse(raw)
    except mod.PacketError as e:
        return 'R parse=err=%s' % e
    except Exception as e:
        return 'R parse=crash=%s' % type(e).__name__
    return 'R parse=ok type=%02X seq=%04X body=%s' % (ptype, seq, hexd(body))


def op_stream(mod, op):
    chunks = stream_pool(mod)[op['a'] % 9]
    link = mod.SerialLink.__new__(mod.SerialLink)
    link.buf = bytearray()
    frames = []
    for chunk in chunks:
        link.buf += chunk
        while True:
            frame = link._take()
            if frame is None:
                break
            frames.append(frame)
    return 'R stream frames=%s left=%s' % (
        ';'.join(hexd(f) for f in frames) or '-', hexd(bytes(link.buf)))


def op_boot(mod, op):
    return cli_line(mod, 'boot', ['boot', '--unit', str(op['a'])], op['b'], op['c'])


def op_boot_text(mod, op):
    return cli_line(mod, 'boot', ['boot', '--unit', UNIT_TEXT_POOL[op['a'] % 6]], op['b'], op['c'])


def op_sscmode(mod, op):
    return cli_line(mod, 'sscmode', ['sscmode', MODE_POOL[op['a'] % 5]], 1, 0)


def op_sscdirect(mod, op):
    FakeLink = make_fake(mod, 1, 0)
    mod.UdpLink = FakeLink
    link = FakeLink()
    bench = mod.Bench(link, 1.0, 5, False)
    mode = op['a'] % 3
    frames = lambda: ';'.join(hexd(f) for f in link.sent) or '-'
    try:
        bench.sscmode(mode)
    except mod.UsageError as e:
        return 'R sscdirect err=usage sent=%d frames=- text=%s' % (len(link.sent), enc(str(e)))
    except mod.DeviceError as e:
        return 'R sscdirect err=device sent=%d frames=%s text=%s' % (len(link.sent), frames(), enc(str(e)))
    except mod.NoAnswer as e:
        return 'R sscdirect err=noanswer sent=%d frames=%s text=%s' % (len(link.sent), frames(), enc(str(e)))
    return 'R sscdirect ok sent=%d frames=%s' % (len(link.sent), frames())


def op_serial(mod, op):
    baud = BAUD_POOL[op['a'] % 3]
    try:
        import pty
        import termios
        master, slave = pty.openpty()
        # The kernel pty normalizes some cflag bits on read-back (CS7 -> CS8),
        # so pin what the tool programs into tcsetattr, not what comes back.
        calls = []
        orig = termios.tcsetattr

        def spy(fd, when, attrs):
            calls.append(list(attrs))
            return orig(fd, when, attrs)

        termios.tcsetattr = spy
        try:
            link = mod.SerialLink(os.ttyname(slave), baud, 0.0)
        finally:
            termios.tcsetattr = orig
        a = calls[0] if calls else termios.tcgetattr(link.fd)
        inv = {v: k for k, v in mod.BAUDS.items()}
        cs8 = 1 if (a[2] & termios.CSIZE) == termios.CS8 else 0
        par = 1 if a[2] & termios.PARENB else 0
        stop = 1 if a[2] & termios.CSTOPB else 0
        cread = 1 if a[2] & termios.CREAD else 0
        clocal = 1 if a[2] & termios.CLOCAL else 0
        raw = 1 if a[0] == (termios.IGNBRK | termios.IGNPAR) else 0
        speed = inv.get(a[4], -1)
        link.close()
        os.close(master)
        os.close(slave)
    except ValueError:
        return 'R serial err=baud sent=0'
    except Exception as e:
        return 'R serial crash=%s' % type(e).__name__
    return 'R serial cs8=%d par=%d stop=%d cread=%d clocal=%d raw=%d lflag=%d oflag=%d baud=%d' % (
        cs8, par, stop, cread, clocal, raw, a[3], a[1], speed)


def op_text(mod, op):
    pool = (b'hello\r', b'\x80\xC1\xFF', b'a\r\nb', b'\r', b'A\x00B')
    return 'R text=%s' % hexd(mod.text_of(pool[op['a'] % 5]).encode('ascii'))


OPS = {
    'crc': op_crc,
    'build': op_build,
    'parse': op_parse,
    'stream': op_stream,
    'boot': op_boot,
    'boot_text': op_boot_text,
    'sscmode': op_sscmode,
    'sscdirect': op_sscdirect,
    'serial': op_serial,
    'text': op_text,
}


def main():
    path = sys.argv[1]
    try:
        mod = load(path)
    except Exception as e:
        print('R load crash=%s' % type(e).__name__)
        return 0
    random.randrange = lambda a, b: SEQ_PIN
    ops = json.load(sys.stdin)['ops']
    for op in ops:
        fn = OPS[op['op']]
        try:
            print(fn(mod, op))
        except Exception as e:
            print('R %s crash=%s' % (op['op'], type(e).__name__))
    return 0


if __name__ == '__main__':
    sys.exit(main())
