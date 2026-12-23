#!/usr/bin/env python3
"""A2-989: the card's httpd on the chip's sockets (sim.c's W5100 model and its scripted HTTP
clients), its fallback to the serial gateway (scripts/pollgw on the far end of a paced 9600
wire), and what one file costs each way.

usage: check-direct-httpd.py SIM SPROM CARD ROOT"""
from pathlib import Path
import re
import runpy
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

MHZ = 1.020484
BIG = bytes(32 + (i * 7 + i // 64) % 95 for i in range(8192))  # the matched transfer
SMALL = b'small file on a 1983 Apple IIe\n'
FAILED = []


def check(good, name, detail=''):
    if not good:
        FAILED.append(name)
        print(f'httpd FAIL {name} {detail}')


def screen(out):
    return '\n'.join(m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out))


class Card:
    def __init__(self, tmp, sim, sprom, card, root):
        self.tmp, self.sim, self.sprom, self.root = tmp, sim, sprom, root
        self.a2minix = root / 'build/tools/a2minix'
        self.base = tmp / 'card.hdv'
        shutil.copyfile(card, self.base)
        subprocess.run([root / 'sdk/maux/bin/mos-maux-clang', '-Os', '-o', tmp / 'ksockt',
                        root / 'os/maux/direct/test/ksockt.c'], check=True)
        self.put(tmp / 'ksockt', '/bin/ksockt', '--mode', '755', '--gid', '2048')
        subprocess.run([self.a2minix, 'mkdir', self.base, '/www'], check=True)
        # A2-1246: this suite counts the chip's free sockets around httpd and
        # ksockt free, so opt the card out of the boot-time inetd auto-start
        # (>= 8 banks + a chip) with the noinetd boot cmdline.
        (tmp / 'noinetd').write_text('noinetd\n')
        self.put(tmp / 'noinetd', '/boot/cmdline', '--mode', '644')
        for name, data in (('big.bin', BIG), ('small.txt', SMALL)):
            (tmp / name).write_bytes(data)
            self.put(tmp / name, f'/www/{name}', '--mode', '644')
        with self.base.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))

    def put(self, source, path, *how, disk=None):
        subprocess.run([self.a2minix, 'put', disk or self.base, source, path, *how], check=True)

    def command(self, script, chip):
        """The sim's command line for one boot that runs script in msh."""
        (self.tmp / 'h.msh').write_text(f'service getty stop\n{script}\necho HTTPD""DONE\n')  # A2-1247: AUTO getty must not hold the SSC
        disk = self.tmp / 'run.hdv'
        shutil.copyfile(self.base, disk)
        self.put(self.tmp / 'h.msh', '/etc/h.msh', disk=disk)
        return [self.sim, self.tmp / 'boot', self.sprom, disk, '--mockingboard',
                '--max', '900000000', '--on', 'a2e0$', r'msh /etc/h.msh\r',
                '--until', 'HTTPDDONE', *chip]

    def run(self, script, chip):
        return subprocess.run(self.command(script, chip), capture_output=True, check=True,
                              timeout=900).stdout.decode('latin1')


W5100 = ['--w5100', '3', '--w5100-net']


def clients(tmp, requests):
    """sim.c options for requests [(request bytes, kind)] to port 80; kind: 'http', 'slow'
    (it acknowledges 100 ms late) or 'hangup' (gone once it has spoken)"""
    args = []
    for i, (request, kind) in enumerate(requests):
        (tmp / f'req{i}').write_bytes(request)
        args += [f'--w5100-{kind}', '80', tmp / f'req{i}']
        if kind != 'hangup':
            args.append(tmp / f'res{i}')
    return args


def served(out):
    """{client: (connect, first byte, close, bytes)} from the W5HTTP lines"""
    return {int(m[1]): tuple(map(int, m.group(2, 3, 4, 5))) for m in re.finditer(
        r'(?m)^W5HTTP (\d+) port=\d+ connect=(\d+) first=(\d+) close=(\d+) bytes=(\d+)', out)}


def answer(data):
    head, _, body = data.partition(b'\r\n\r\n')
    status = head.split(b'\r\n')[0].decode('latin1')
    length = re.search(rb'Content-Length: (\d+)', head)
    return status, int(length[1]) if length else -1, body


def direct(card, tmp):
    get = lambda path, how=b'GET': how + b' ' + path + b' HTTP/1.0\r\nHost: a2\r\n\r\n'

    def post(body, ctype=b'application/x-www-form-urlencoded'):
        return (b'POST /guestbook HTTP/1.0\r\nHost: a2\r\nContent-Type: '
                + ctype + b'\r\nContent-Length: ' + str(len(body)).encode()
                + b'\r\n\r\n' + body)

    requests = [(b'', 'http'),                          # 0: connects and says nothing
                (get(b'/'), 'http'),                    # 1
                (get(b'/metrics'), 'http'),             # 2
                (get(b'/big.bin'), 'http'),             # 3
                (get(b'/nope'), 'http'),                # 4
                (get(b'/big.bin', b'HEAD'), 'http'),    # 5
                (b'GET /sm', 'hangup'),                 # 6: gone before its request ends
                (get(b'/../etc/passwd'), 'http'),       # 7
                (get(b'/small.txt'), 'http'),           # 8
                (get(b'/', b'POST'), 'http'),           # 9
                (get(b'/big.bin'), 'slow')]             # 10: the server has to ask again
    out = card.run(f'httpd -p 80 --direct -r /www -n {len(requests)}\necho rc=$?\n'
                   'ksockt free', W5100 + clients(tmp, requests))
    text, times = screen(out), served(out)
    check('httpd listening on 80 (chip sockets)' in text and 'rc=0' in text, 'exit', text)
    check('KSOCKT 1/1' in text, 'sockets free after exit', text)
    check(len(times) == len(requests) and all(t[0] and t[2] for t in times.values()),
          'every client connected and was closed', str(times))
    if FAILED:
        return
    replies = {i: answer((tmp / f'res{i}').read_bytes())
               for i, (_, kind) in enumerate(requests) if kind != 'hangup'}
    status, length, body = replies[1]
    check(status.endswith('200 OK') and length == len(body) and b'Served by a 1983' in body,
          'status page', status)
    status, length, body = replies[2]
    check(status.endswith('200 OK') and length == len(body) and
          b'apple2_uptime_seconds ' in body and b'apple2_serial_overruns_total ' in body,
          'metrics', status)
    status, length, body = replies[3]
    check(status.endswith('200 OK') and length == len(BIG) and body == BIG, 'the 8 KiB file',
          f'{status} {length} {len(body)}')
    check(replies[4][0].endswith('404 Not Found'), '404', replies[4][0])
    status, length, body = replies[5]
    check(status.endswith('200 OK') and length == len(BIG) and body == b'', 'HEAD', status)
    check(replies[7][0].endswith('403 Forbidden'), '403', replies[7][0])
    status, length, body = replies[8]
    check(status.endswith('200 OK') and body == SMALL, 'the small file', status)
    check(replies[9][0].endswith('405 Method Not Allowed'), '405', replies[9][0])
    status, length, body = replies[10]
    check(status.endswith('200 OK') and body == BIG, 'the file to a slow client',
          f'{status} {len(body)}')
    check(times[10][2] - times[10][0] > 300000, 'the slow client was slow', str(times[10]))
    check(times[0][3] == 0 and times[6][3] == 0, 'nothing for a silent or a departed client')
    idle = (times[0][2] - times[0][0]) / MHZ / 1e6
    check(9 < idle < 15, 'a silent client is dropped after 10 s', f'{idle:.1f} s')
    check(all(times[i][2] < times[0][2] for i in range(1, len(requests))),
          'the silent client held up no other', str(times))


def direct_wozix(card, tmp):
    """The status page and the guestbook on the chip's sockets (A2-1075).
    A second boot: the sim takes at most 16 scripted clients per run."""
    get = lambda path, how=b'GET': how + b' ' + path + b' HTTP/1.0\r\nHost: a2\r\n\r\n'

    def post(body, ctype=b'application/x-www-form-urlencoded'):
        return (b'POST /guestbook HTTP/1.0\r\nHost: a2\r\nContent-Type: '
                + ctype + b'\r\nContent-Length: ' + str(len(body)).encode()
                + b'\r\n\r\n' + body)

    requests = [(get(b'/status'), 'http'),                                      # 0
                (get(b'/guestbook'), 'http'),                                   # 1
                (post(b'name=sim&message=hello%20from%20the%20card'), 'http'),  # 2
                (get(b'/guestbook'), 'http'),                                   # 3
                (post(b'name=sim&message=' + b'x' * 200), 'http'),              # 4
                (post(b'name=sim&message=x', ctype=b'text/plain'), 'http')]     # 5
    out = card.run(f'httpd -p 80 --direct -r /www -n {len(requests)}\necho rc=$?\n'
                   'ksockt free', W5100 + clients(tmp, requests))
    text = screen(out)
    check('rc=0' in text and 'KSOCKT 1/1' in text, 'wozix pages: server exit', text)
    if FAILED:
        return
    replies = {i: answer((tmp / f'res{i}').read_bytes()) for i in range(len(requests))}
    status, length, body = replies[0]
    check(status.endswith('200 OK') and length == len(body) and
          b'tmpfs' in body and b'bank RAM free' in body, 'the status page', status)
    status, length, body = replies[1]
    check(status.endswith('200 OK') and b'Guestbook' in body and b'method=post' in body,
          'the guestbook page', status)
    status, length, body = replies[2]
    check(status.endswith('200 OK') and b'Signed' in body, 'a guestbook post', status)
    status, length, body = replies[3]
    check(status.endswith('200 OK') and b'sim' in body and b'hello from the card' in body,
          'the entry on disk, rendered', status)
    check(replies[4][0].endswith('413 Payload Too Large'), 'an oversized post', replies[4][0])
    check(replies[5][0].endswith('415 Unsupported Media Type'), 'a wrong content type',
          replies[5][0])


def direct_cycles(card, tmp):
    """(cycles from connection to close, to the first byte) for the 8 KiB file alone"""
    out = card.run('httpd -p 80 --direct -r /www -n 1\necho rc=$?',
                   W5100 + clients(tmp, [(b'GET /big.bin HTTP/1.0\r\n\r\n', 'http')]))
    times = served(out)
    ok = 0 in times and answer((tmp / 'res0').read_bytes())[2] == BIG
    check(ok, 'the matched transfer on the chip', screen(out))
    return (times[0][2] - times[0][0], times[0][1] - times[0][0]) if ok else (0, 0)


def fetch(port, path, got, deadline):
    """one HTTP request to the gateway's listener, retried until the guest is listening"""
    while time.monotonic() < deadline:
        try:
            conn = socket.create_connection(('127.0.0.1', port), timeout=2)
        except OSError:
            time.sleep(0.25)
            continue
        with conn:
            conn.settimeout(120)
            start = time.monotonic()
            conn.sendall(b'GET ' + path + b' HTTP/1.0\r\n\r\n')
            data, first = b'', 0.0
            while True:
                block = conn.recv(4096)
                if not block:
                    break
                first = first or time.monotonic() - start
                data += block
            got.append((data, time.monotonic() - start, first))
            return


def gateway(card, tmp, gw, flags, chip, what):
    """httpd -p on the serial gateway: /big.bin then /nope. Returns (cycles, to first byte)."""
    suite = runpy.run_path(str(card.root / 'scripts/check-direct-clients.py'))
    reserved, port = suite['listener'](reserve=True)
    near, far = socket.socketpair()
    with reserved:
        peer = suite['start_gateway'](gw, far, reserved)
    far.close()
    got = []

    def client():
        deadline = time.monotonic() + 300
        for path in (b'/big.bin', b'/nope'):
            fetch(port, path, got, deadline)

    thread = threading.Thread(target=client, daemon=True)
    thread.start()
    try:
        script = f'httpd -p {port} {flags} -r /www -n 2\necho rc=$?\nksockt {what}'
        command = card.command(script, ['--ssc', tmp / 'ssc.tx', '--ssc-peer',
                                        str(near.fileno()), *chip])
        out = subprocess.run(command, capture_output=True, check=True, timeout=900,
                             pass_fds=(near.fileno(),)).stdout.decode('latin1')
        thread.join(10)
    finally:
        near.close()
        peer.kill()
        peer.wait()
    text = screen(out)
    label = f'gateway ({flags or "fallback"}, {what})'
    check(f'httpd listening on {port}' in text and 'chip sockets' not in text and 'rc=0' in text,
          label, text)
    check(len(got) == 2, f'{label}: two answers', str(len(got)))
    if len(got) != 2:
        return 0, 0
    status, length, body = answer(got[0][0])
    check(status.endswith('200 OK') and length == len(BIG) and body == BIG, f'{label}: the file',
          f'{status} {length} {len(body)}')
    check(answer(got[1][0])[0].endswith('404 Not Found'), f'{label}: 404')
    count = 1 if what == 'free' else 2
    check(f'KSOCKT {count}/{count}' in text,
          f'{label}: afterwards', text)
    return int(got[0][1] * MHZ * 1e6), int(got[0][2] * MHZ * 1e6)


def main():
    sim, sprom, image, root = map(Path, sys.argv[1:5])
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        card = Card(tmp, sim, sprom, image, root)
        direct(card, tmp)
        direct_wozix(card, tmp)
        print(f'httpd on chip sockets: {"ok" if not FAILED else "FAIL"}')

        before = len(FAILED)
        # A2-3473: each cycle waits for the listening line (no fixed sleep),
        # SIGKILLs the real pid and requires four free sockets BEFORE reaping
        # the zombie. Six cycles catch any OFT/socket drift under restart.
        cycles = 6
        out = card.run('ksockt kill /bin/httpd -p 80 --direct\n' * cycles, W5100)
        text = screen(out)
        check(text.count('KSOCKT 4/4') == cycles and 'FAIL' not in text and
              text.count('httpd listening on 80 (chip sockets)') == cycles,
              f'killed server gives its sockets back ({cycles} cycles)', text)
        print(f'httpd killed: {"ok" if len(FAILED) == before else "FAIL"}')

        before = len(FAILED)
        out = card.run('ksockt stress 6\necho STRESS=$?', W5100)
        text = screen(out)
        result = re.search(r'KSOCKT (\d+)/(\d+)', text)
        check('STRESS=0' in text and 'FAIL' not in text and result and
              result[1] == result[2], 'spawn/kill/connect/disconnect stress', text)
        print(f'httpd spawn/kill stress: {"ok" if len(FAILED) == before else "FAIL"}')

        before = len(FAILED)
        for chip, number in (([], 19), (['--cogs', '5'], 38)):
            out = card.run('httpd -p 80 --direct\necho rc=$?', chip)
            check(f'no chip socket for 80: errno {number}' in screen(out) and
                  'rc=1' in screen(out), f'--direct without sockets (errno {number})', screen(out))
        go = shutil.which('go')
        if not go:
            print('httpd gateway fallback: SKIPPED (no go to build scripts/pollgw)')
        else:
            gw = tmp / 'pollgw'
            subprocess.run([go, 'build', '-o', gw, './scripts/pollgw'], cwd=root, check=True,
                           timeout=600)
            chip_cycles, chip_first = direct_cycles(card, tmp)
            line_cycles, line_first = gateway(card, tmp, gw, '', [], 'nodev')
            gateway(card, tmp, gw, '', ['--cogs', '5'], 'nosys')
            gateway(card, tmp, gw, '--netd', W5100, 'free')
            print(f'httpd gateway fallback: {"ok" if len(FAILED) == before else "FAIL"}')
            for what, total, first in (('chip sockets', chip_cycles, chip_first),
                                       ('serial gateway 9600', line_cycles, line_first)):
                if total:
                    print(f'httpd {what:19s} {len(BIG)} B file: {total:9d} cycles, '
                          f'{total / len(BIG):7.1f} cyc/B, {len(BIG) / total * MHZ * 1000:6.2f} kB/s,'
                          f' first byte after {first / MHZ / 1000:.0f} ms')
    if FAILED:
        sys.exit('check-direct-httpd: FAIL')
    print('check-direct-httpd: PASS')


if __name__ == '__main__':
    main()
