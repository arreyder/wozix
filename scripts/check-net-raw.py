#!/usr/bin/env python3
"""HOST card test for SDK raw TCP opt-in and the serial gateway fallback.

A2-1253 added the second half of that contract: the a2netgw gateway on the SSC
is opt-in (telnet --serial). The last block proves the refusal -- exit 3, a
message that names --serial, and no HDLC flag anywhere in the sim's SSC tap,
because on the bench that line is the getty console.
"""
import re
import runpy
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


def x11_replies():
    """A setup, one keysym row, fixed-font metrics and an expose event."""
    setup = bytearray(96)
    setup[0], setup[2], setup[6] = 1, 11, 22
    struct.pack_into('<III', setup, 8, 11, 0x400000, 0x3fffff)
    struct.pack_into('<H', setup, 26, 65535)
    setup[28:30] = bytes((1, 1))
    setup[34:36] = bytes((38, 38))
    setup[40:43] = bytes((24, 32, 32))
    struct.pack_into('<I', setup, 48, 0x123)
    struct.pack_into('<I', setup, 56, 0xffffff)
    struct.pack_into('<HH', setup, 68, 1024, 768)
    setup[86] = 24
    keys = bytearray(36)
    keys[0:2] = bytes((1, 1))
    struct.pack_into('<I', keys, 4, 1)
    struct.pack_into('<I', keys, 32, ord('x'))
    font = bytearray(60)
    font[0], font[4] = 1, 7
    for offset, value in ((12, 9), (28, 9), (52, 14), (54, 3)):
        struct.pack_into('<H', font, offset, value)
    return setup + keys + font + bytes((12,)) + bytes(31)


def main():
    sim, sprom, image, root = (Path(p).resolve() for p in sys.argv[1:5])
    suite = runpy.run_path(str(root / 'scripts/check-direct-clients.py'))
    w5100 = suite['W5100']
    plain = suite['plain']
    line = b'TELNET-RAW-OK\r\n'
    body = b'Gopher raw socket transfer.\r\n' * 32
    x11 = x11_replies()
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        card = suite['Card'](tmp, sim, sprom, image, root)
        subprocess.run([root / 'sdk/maux/bin/mos-maux-clang', '-Os', '-o', tmp / 'netrawt',
                        root / 'os/maux/direct/test/netrawt.c'], check=True)
        card.put(tmp / 'netrawt', '/bin/netrawt', '--mode', '755', '--gid', '2048')
        (tmp / 'body').write_bytes(body)
        card.put(tmp / 'body', '/root/body', '--mode', '644')
        # A2-1246: as an Apple II writes it -- every byte high-bit, CR ends.
        conf = '7071 tcp /bin/echo INETD-RAW-OK'
        (tmp / 'inetd.conf').write_bytes(
            bytes(c | 0x80 for c in conf.encode()) + b'\x8d')
        card.put(tmp / 'inetd.conf', '/root/inetd.conf', '--mode', '644')
        # A2-1246: the boot already auto-started the shipped inetd (>= 8
        # banks + the W5100), so port 23 is the RFC 854-filtered /bin/msh
        # from /etc/inetd.conf. `exit` ends it and the greeting is checked.
        (tmp / 'exit23').write_bytes(b'exit\r\n')
        for name, data in [('selector', b'/body\r\n'), ('x11', x11), ('line', line),
                           ('probe', b'A'), ('silent', b'')]:
            (tmp / name).write_bytes(data)
        lines = [
            'netrawt chip >/root/probe', 'echo R1=$? >/root/r',
            'telnet 203.0.113.1 4023 </dev/null >/root/tel',
            'echo R2=$? >>/root/r',
            "a2xterm -d 203.0.113.1:13 -e 'echo RAWX11' >/root/x11 2>&1",
            'echo R3=$? >>/root/r',
            'inetd -1 --direct -f /root/inetd.conf >/root/inetd 2>&1',
            'echo R4=$? >>/root/r',
            'service inetd status >/root/inetd23 2>&1',
            'export GOPHER_ROOT=/root',
            'gopherd -p 7070 >/root/gd 2>&1 &', 'sleep 20',
        ]
        text, out, read = card.run(lines, w5100 + [
            '--w5100-http', '7020', tmp / 'probe', tmp / 'probe.reply',
            '--w5100-http', '7071', tmp / 'silent', tmp / 'inetd.reply',
            '--w5100-http', '23', tmp / 'exit23', tmp / 'inetd23.reply',
            '--w5100-http', '7070', tmp / 'selector', tmp / 'gopher.reply',
            '--w5100-greet', '4023', tmp / 'line', '--w5100-greet', '6013', tmp / 'x11'])
        assert suite['status'](read) == {'R1': '0', 'R2': '0', 'R3': '0', 'R4': '0'}, (
            text, read('/root/r'), read('/root/probe'), read('/root/gd'),
            read('/root/x11'), read('/root/inetd'), out[-3000:])
        assert b'NETRAWT PASS' in plain(read('/root/probe')), text
        assert b'TELNET-RAW-OK' in plain(read('/root/tel')), text
        assert (tmp / 'probe.reply').read_bytes() == b'A'
        assert b'INETD-RAW-OK' in plain((tmp / 'inetd.reply').read_bytes()), read('/root/inetd')
        # the boot auto-start answered on 23 with the server-side RFC 854
        # greeting (IAC WILL SGA, IAC WILL ECHO), before any msh input
        greeting = bytes((255, 251, 3, 255, 251, 1))
        assert plain(read('/root/inetd23') or b'').startswith(b'inetd: running'), read('/root/inetd23')
        tel23 = (tmp / 'inetd23.reply').read_bytes()
        assert tel23.startswith(greeting), (tel23, text, out[-2000:])
        assert (tmp / 'gopher.reply').read_bytes() == body, (read('/root/gd'), out[-3000:])
        peer = re.search(r'^W5PEER port=6013 uses=1 .* received=(\d+)$', out, re.M)
        assert peer and int(peer[1]) >= 100, out[-3000:]
        m = re.search(r'^W5HTTP \d+ port=7070 connect=(\d+) first=\d+ close=(\d+)', out, re.M)
        assert m and int(m[2]) > int(m[1]), out[-3000:]
        direct = int(m[2]) - int(m[1])
        print(f'chip: a2xterm, telnet, gopherd, inetd (high-bit CR conf --direct, '
              f'boot auto-start on 23 with the RFC 854 greeting) and SDK fcntl/poll PASS; '
              f'gopherd {len(body)} bytes in {direct} guest cycles '
              f'({len(body) * suite["MHZ"] * 1000 / direct:.2f} kB/s)')

        gw = tmp / 'pollgw'
        subprocess.run(['go', 'build', '-buildvcs=false', '-o', gw, './scripts/pollgw'], cwd=root, check=True)
        for chip, label in (([], 'absent driver'), (['--cogs', '5'], 'CoGS')):
            reserved, port = suite['listener'](reserve=True)
            with reserved:
                text, _, read = suite['gateway'](
                    card, tmp, gw, [f'netrawt fallback {port} >/root/probe', 'echo R1=$? >/root/r'],
                    [], chip, reserved=reserved)
            assert suite['status'](read) == {'R1': '0'}, text
            assert b'NETRAWT PASS' in plain(read('/root/probe')), text
            print(f'{label}: fixed and ephemeral gateway listen PASS')

        tel, telport = suite['listener']()
        web, webport = suite['listener']()
        # DISPLAY uses a signed 16-bit port in the guest.
        for port in range(16000, 16100):
            xserver = socket.socket()
            try:
                xserver.bind(('127.0.0.1', port))
                break
            except OSError:
                xserver.close()
        else:
            raise RuntimeError('no X11 fixture port')
        with xserver:
            xserver.listen(1)
            # A2-1860: wall-clock accept window. The guest reaches a2xterm
            # (R3) after boot + netrawt + telnet; with the A2-1814 profile pass
            # in every /bin/msh start that crossed 90 s on this host (no setup
            # reply), so the window matches the 240 s the conn already gets.
            xserver.settimeout(240)
            reserved, gp = suite['listener'](reserve=True)
            received = []

            def visit():
                # A2-1255: the read timeout must cover the whole guest boot
                # (inetd chip probe + getty autostart on the unified card
                # reach gopherd later than either track alone did).
                deadline = time.monotonic() + 180
                while time.monotonic() < deadline:
                    try:
                        conn = socket.create_connection(('127.0.0.1', gp), timeout=2)
                    except OSError:
                        time.sleep(0.1)
                        continue
                    with conn:
                        conn.settimeout(240)
                        start = time.monotonic()
                        conn.sendall(b'/body\r\n')
                        with conn.makefile('rb') as stream:
                            received.append((stream.read(), time.monotonic() - start))
                    return

            visitor = threading.Thread(target=visit, daemon=True)
            visitor.start()
            try:
                text, _, read = suite['gateway'](card, tmp, gw, [
                    'netrawt >/root/probe', 'echo R1=$? >/root/r',
                    # A2-1253: 127.0.0.1 is loopback, so it is never chip-eligible
                    # and this is deliberately the serial-gateway path: it has to
                    # ask for it now.
                    f'telnet --serial 127.0.0.1 {telport} </dev/null >/root/tel',
                    'echo R2=$? >>/root/r',
                    f"a2xterm -d 127.0.0.1:{port - 6000} -e 'echo RAWX11' >/root/x11 2>&1",
                    'echo R3=$? >>/root/r',
                    f'nget -o /root/nget http://127.0.0.1:{webport}/test',
                    'echo R4=$? >>/root/r', 'export GOPHER_ROOT=/root',
                    'export MAUX_NET_BACKEND=netd', f'gopherd -p {gp} >/root/gd &', 'sleep 20',
                ], [(tel, line, b''), (xserver, x11, b'l'),
                    (web, suite['http'](body), b'\r\n\r\n')], w5100, reserved=reserved)
                visitor.join(3)
            finally:
                reserved.close()
                tel.close()
                web.close()
            assert suite['status'](read) == {'R1': '0', 'R2': '0', 'R3': '0', 'R4': '0'}, (suite['status'](read), read('/root/x11'), text)
            # A2-2801: nget -o strips the leading HTTP status line and headers
            # and writes the body byte-for-byte; no HTTP/ prefix may leak.
            raw = read('/root/nget') or b''
            assert raw == body and not raw.startswith(b'HTTP/'), (raw[:64], len(raw), len(body))
            assert b'NETRAWT PASS' in plain(read('/root/probe')), text
            assert b'TELNET-RAW-OK' in plain(read('/root/tel')), text
            assert received and received[0][0] == body, (text, received)
            seconds = received[0][1]
            print(f'gateway with W5100 loaded: a2xterm, telnet, gopherd, nget HTTP, '
                  f'loopback and port 0 PASS; '
                  f'gopherd {len(body)} bytes in {seconds:.3f} host seconds '
                  f'({len(body)/seconds/1000:.2f} kB/s)')

        # A2-1253: the same loopback target with no --serial. The bench's Slot 2
        # SSC is the getty console, so the guard has to refuse before the first
        # a2netgw frame -- "~1 H ... ~" over a live login session is the bug that
        # filed this. Exit 3, a message naming --serial, no HDLC flag in the tap
        # and nothing reaching the fixture.
        guard, guardport = suite['listener']()
        try:
            text, _, read = suite['gateway'](card, tmp, gw, [
                f'telnet 127.0.0.1 {guardport} </dev/null >/root/telg 2>&1',
                'echo R1=$? >/root/r'], [], [])
            said = plain(read('/root/telg') or b'').decode('latin1')
            assert suite['status'](read) == {'R1': '3'}, (text, said, out[-2000:])
            assert '--serial' in said and 'no chip route' in said, said
            tap = (tmp / 'ssc.tx').read_bytes()
            assert b'\x7e' not in tap, (tap[:200], said, text)
            print(f'guard: telnet 127.0.0.1 without --serial exits 3, names --serial, '
                  f'and the SSC tap holds {len(tap)} bytes with no HDLC flag PASS')

            # MAUX_NET_BACKEND=netd turns the chip opt-in off inside the SDK, so
            # net_refuse_gateway never runs; the app has to catch it, and it must
            # do so even for a target the chip could have carried.
            text, _, read = suite['gateway'](card, tmp, gw, [
                'export MAUX_NET_BACKEND=netd',
                f'telnet 203.0.113.1 {guardport} </dev/null >/root/telg2 2>&1',
                'echo R1=$? >/root/r'], [], [])
            said = plain(read('/root/telg2') or b'').decode('latin1')
            assert suite['status'](read) == {'R1': '3'}, (text, said, out[-2000:])
            assert '--serial' in said, said
            tap = (tmp / 'ssc.tx').read_bytes()
            assert b'\x7e' not in tap, (tap[:200], said, text)
            guard.settimeout(5)
            try:
                conn = guard.accept()
            except OSError:
                conn = None
            if conn:
                conn.close()
            assert conn is None, 'a guarded telnet still reached the gateway'
            print(f'guard: MAUX_NET_BACKEND=netd is refused too, SSC tap '
                  f'{len(tap)} bytes, no HDLC flag, fixture untouched PASS')
        finally:
            guard.close()
    print('check-net-raw: PASS')


if __name__ == '__main__':
    main()
