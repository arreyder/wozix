#!/usr/bin/env python3
"""A2-992: the card's httpget and nc on the chip's sockets (sim.c's W5100 model and its
peers), their fallback to the serial gateway (scripts/pollgw on the far end of a paced 9600
wire), ports above 32767, and what one file costs each way.

usage: check-direct-clients.py SIM SPROM CARD ROOT [--bench]

--bench adds the matched 8 KiB timings (about 8 minutes: the gateway takes 90 s a transfer)."""
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time

MHZ = 1.020484
# printable, in lines: stdin and stdout of maux tools are text
BODY = b''.join(bytes(33 + (i * 7 + j) % 90 for j in range(63)) + b'\n' for i in range(128))
SHORT = b'echo this through the gateway\n'
LINE = BODY[:1024]      # through the gateway outside --bench: still far past one read
FAILED = []


def check(good, name, detail=''):
    if not good:
        FAILED.append(name)
        print(f'clients FAIL {name} {detail}')


def screen(out):
    return '\n'.join(m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out))


def plain(data):
    """maux text (bit 7 set, CR) as ASCII lines"""
    return bytes(b & 127 for b in data).replace(b'\r', b'\n')


def http(body, status=b'200 OK'):
    return (b'HTTP/1.0 ' + status + b'\r\nContent-Type: text/plain\r\nContent-Length: ' +
            str(len(body)).encode() + b'\r\n\r\n' + body)


class Card:
    def __init__(self, tmp, sim, sprom, card, root):
        self.tmp, self.sim, self.sprom = tmp, sim, sprom
        self.a2minix = root / 'build/tools/a2minix'
        self.base = tmp / 'card.hdv'
        shutil.copyfile(card, self.base)
        subprocess.run([root / 'sdk/maux/bin/mos-maux-clang', '-Os', '-o', tmp / 'ksockt',
                        root / 'os/maux/direct/test/ksockt.c'], check=True)
        self.put(tmp / 'ksockt', '/bin/ksockt', '--mode', '755', '--gid', '2048')
        for name, data in (('in', BODY), ('short', SHORT)):
            (tmp / name).write_bytes(data)
            self.put(tmp / name, f'/root/{name}', '--mode', '644')
        with self.base.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))

    def put(self, source, path, *how, disk=None):
        subprocess.run([self.a2minix, 'put', disk or self.base, source, path, *how], check=True)

    def run(self, lines, chip, fds=(), noinetd=False):
        """boot, run the lines in msh: (screen, sim output, {path: bytes} reader)"""
        # A2-1247: stop the AUTO getty first -- the gateway sections drive the SSC.
        (self.tmp / 'c.msh').write_text('service getty stop\n' + '\n'.join(lines) + '\necho CLI""DONE\n')
        disk, saved = self.tmp / 'run.hdv', self.tmp / 'after.hdv'
        shutil.copyfile(self.base, disk)
        saved.unlink(missing_ok=True)
        self.put(self.tmp / 'c.msh', '/etc/c.msh', disk=disk)
        if noinetd:
            # A2-1246: these runs count every chip socket; opt out of the
            # boot-time inetd auto-start (>= 8 banks + a chip) with the
            # noinetd boot cmdline the service manager honours.
            (self.tmp / 'cmdline').write_text('noinetd\n')
            self.put(self.tmp / 'cmdline', '/boot/cmdline', '--mode', '644', disk=disk)
        out = subprocess.run(
            [self.sim, self.tmp / 'boot', self.sprom, disk, '--mockingboard',
             '--max', '900000000', '--on', 'a2e0$', r'msh /etc/c.msh\r', '--until', 'CLIDONE',
             '--save', saved, *chip],
            capture_output=True, check=True, timeout=900, pass_fds=fds).stdout.decode('latin1')

        def read(path):
            got = subprocess.run([self.a2minix, 'cat', saved, path], capture_output=True)
            return got.stdout if got.returncode == 0 else None

        return screen(out), out, read


def status(read):
    return dict(re.findall(r'(R\d+)=(\d+)', (plain(read('/root/r') or b'')).decode('latin1')))


W5100 = ['--w5100', '3', '--w5100-net']


def peers(tmp):
    (tmp / 'page').write_bytes(http(BODY))
    (tmp / 'gone').write_bytes(http(b'no such thing\n', b'404 Not Found'))
    (tmp / 'greet').write_bytes(BODY)
    return ['--w5100-serve', '40080', tmp / 'page', tmp / 'req', '--w5100-serve', '40081',
            tmp / 'gone', tmp / 'req404', '--w5100-echo', '40007', '--w5100-greet', '40019',
            tmp / 'greet']


def chip_clients(card, tmp):
    lines = [
        'httpget -o /root/b http://203.0.113.1:40080/big',
        'echo R1=$? >/root/r',
        'httpget -I http://203.0.113.1:40080/big >/root/i',
        'echo R2=$? >>/root/r',
        'httpget http://203.0.113.1:40081/missing 2>/root/m',
        'echo R3=$? >>/root/r',
        'httpget --direct http://203.0.113.1:1/ 2>/root/e1',
        'echo R4=$? >>/root/r',
        'nc 203.0.113.1 40007 </root/in >/root/x',
        'echo R5=$? >>/root/r',
        'nc 203.0.113.1 40019 </dev/null >/root/g',
        'echo R6=$? >>/root/r',
        'nc -z 203.0.113.1 40001',
        'echo R7=$? >>/root/r',
        'nc -z 203.0.113.1 1 2>/root/e2',
        'echo R8=$? >>/root/r',
        'echo datagram | nc -u 203.0.113.1 9',
        'echo R9=$? >>/root/r',
        'nc --direct 203.0.113.1 99999 2>/root/e3',
        'echo R10=$? >>/root/r',
        'ksockt free',
    ]
    text, out, read = card.run(lines, W5100 + peers(tmp), noinetd=True)
    want = dict(R1='0', R2='0', R3='1', R4='1', R5='0', R6='0', R7='0', R8='1', R9='0', R10='2')
    check(status(read) == want, 'exit statuses', f'{status(read)}\n{text}')
    check(read('/root/b') == BODY, 'httpget: the file', str(len(read('/root/b') or b'')))
    check(b'200 OK' in plain(read('/root/i') or b''), 'httpget -I')
    check(b'HTTP 404' in plain(read('/root/m') or b''), 'httpget: 404 said')
    check(b'errno 111' in plain(read('/root/e1') or b''), 'httpget: refused',
          plain(read('/root/e1') or b'').decode('latin1'))
    request = (tmp / 'req').read_bytes()
    check(request.startswith(b'GET /big HTTP/1.0\r\nHost: 203.0.113.1\r\n'), 'the request',
          repr(request[:60]))
    check(plain(read('/root/x') or b'') == BODY, 'nc: 8 KiB there and back',
          str(len(read('/root/x') or b'')))
    check(plain(read('/root/g') or b'') == BODY, 'nc: the peer that speaks first',
          str(len(read('/root/g') or b'')))
    sunk = sum(int(n) for n in re.findall(r'(?m)^W5NET \d .*sunk=(\d+)', out))
    check(sunk == len(b'datagram\n'), 'nc -u: one datagram', str(sunk))
    echo = re.search(r'(?m)^W5PEER port=40007 uses=(\d+) .*received=(\d+)', out)
    check(echo and echo.groups() == ('1', str(len(BODY))), 'nc: the peer got it all',
          str(echo and echo.groups()))
    check('KSOCKT 1/1' in text, 'no socket left behind', text)


def high_ports(card, tmp, gw):
    """gopher, timesync and gopherd on ports above 32767 (all gateway programs): each took
    such a port for something else before A2-992"""
    menu, menu_port = listener()
    clock, clock_port = listener()
    reserved, served_port = listener(reserve=True)
    fetched = []

    def visit():
        for _ in range(600):
            try:
                with socket.create_connection(('127.0.0.1', served_port), timeout=2) as conn:
                    conn.settimeout(60)
                    conn.sendall(b'\r\n')
                    data = b''
                    while True:
                        block = conn.recv(4096)
                        if not block:
                            break
                        data += block
                    fetched.append(data)
                    return
            except OSError:
                time.sleep(0.5)

    visitor = threading.Thread(target=visit, daemon=True)
    visitor.start()
    lines = [f'gopher -1 127.0.0.1 / {menu_port} >/root/gp', 'echo R1=$? >/root/r',
             f'timesync -p {clock_port} 127.0.0.1 >/root/t', 'echo R2=$? >>/root/r',
             f'gopherd -p {served_port} >/root/gd &', 'sleep 40',
             'gopherd -p 99999 2>/root/gbad', 'echo R3=$? >>/root/r']
    try:
        text, _, read = gateway(card, tmp, gw, lines,
                                [(menu, b'ihigh port menu\t\t\t70\r\n.\r\n', b'\r\n'),
                                 (clock, b'\xea\x00\x00\x00', b'')], [], reserved=reserved)
        visitor.join(5)
    finally:
        reserved.close()
        menu.close()
        clock.close()
    check(status(read) == dict(R1='0', R2='0', R3='2'), 'high ports: exit statuses',
          f'{status(read)}\n{text}')
    check(b'high port menu' in plain(read('/root/gp') or b''), 'gopher to a high port')
    check(f'gopherd listening on {served_port}'.encode() in plain(read('/root/gd') or b'') and
          fetched and fetched[0].startswith(b'Welcome to gopherd on a 1983 Apple IIe'),
          'gopherd on a high port',
          f'{plain(read("/root/gd") or b"")!r} {fetched[:1]}')


def timed(command):
    """the script lines that time a command with the guest's own cycle marks: the second of
    two runs, when maux still holds the program (a first run loads it, about 5 M cycles)"""
    return [command, 'ksockt mark 1', command, 'echo R1=$? >/root/r', 'ksockt mark 2']


def cycles(out, read, what):
    marks = {int(a): int(b) for a, b in re.findall(r'(?m)^MARK (\d+) @(\d+)', out)}
    good = 1 in marks and 2 in marks and status(read) == dict(R1='0')
    check(good, f'the matched transfer: {what}', f'{marks} {status(read)}')
    return marks[2] - marks[1] if good else 0


def chip_bench(card, tmp):
    """(the commands' cycles, {tool: cycles its connection was open})"""
    result, open_for = [], {}
    for command, port in (('httpget http://203.0.113.1:40080/big >/dev/null', 40080),
                          ('nc 203.0.113.1 40019 </dev/null >/dev/null', 40019)):
        _, out, read = card.run(timed(command), W5100 + peers(tmp))
        result.append(cycles(out, read, command))
        m = re.search(rf'(?m)^W5PEER port={port} uses=2 connect=(\d+) close=(\d+)', out)
        check(m and int(m[2]) > int(m[1]), f'the connection was closed: {command}')
        open_for[command.split()[0]] = int(m[2]) - int(m[1]) if m else 0
    return result, open_for


def listener(*, reserve=False):
    """Bound loopback socket above 32767. A reservation listens in pollgw."""
    for port in range(40000, 60000):
        s = socket.socket()
        try:
            s.bind(('127.0.0.1', port))
        except OSError:
            s.close()
            continue
        if not reserve:
            s.listen(4)
            s.settimeout(600)
        return s, port


def serve(server, reply, after):
    """one connection: take the request (until `after` is in it: b'' answers at once; None:
    until the far side ends it), answer, then wait for the far side to close"""
    try:
        conn, _ = server.accept()
    except OSError:
        return
    with conn:
        conn.settimeout(600)
        data = b''
        while after is None or after not in data:
            block = conn.recv(4096)
            if not block:
                break
            data += block
        try:
            conn.sendall(reply(data) if callable(reply) else reply)
            conn.shutdown(socket.SHUT_WR)
            while conn.recv(4096):
                pass
        except OSError:
            pass                # the far side left first: the guest's side is what is checked


def start_gateway(gw, far, reserved):
    args = [gw]
    fds = ()
    if reserved is not None:
        fds = (reserved.fileno(),)
        args.append(str(fds[0]))
    return subprocess.Popen(args, stdin=far.fileno(), stdout=far.fileno(),
                            stderr=None, pass_fds=fds)


def gateway(card, tmp, gw, lines, servers, chip, *, reserved=None):
    """run lines with the gateway on the SSC; servers: [(socket, reply, after)]"""
    near, far = socket.socketpair()
    peer = start_gateway(gw, far, reserved)
    far.close()
    threads = [threading.Thread(target=serve, args=s, daemon=True) for s in servers]
    for t in threads:
        t.start()
    try:
        got = card.run(lines, ['--ssc', tmp / 'ssc.tx', '--ssc-peer', str(near.fileno()), *chip],
                       fds=(near.fileno(),))
        for t in threads:
            t.join(15)
        return got
    finally:
        near.close()
        peer.kill()
        peer.wait()


def fallback(card, tmp, gw, flags, chip, what):
    web, web_port = listener()
    echo, echo_port = listener()
    send, send_port = listener()
    lines = [f'httpget {flags} -o /root/b http://127.0.0.1:{web_port}/big', 'echo R1=$? >/root/r',
             f'nc {flags} 127.0.0.1 {echo_port} </root/short >/root/x', 'echo R2=$? >>/root/r',
             f'nc {flags} 127.0.0.1 {send_port} </dev/null >/root/g', 'echo R3=$? >>/root/r']
    try:
        text, _, read = gateway(card, tmp, gw, lines,
                                [(web, http(LINE), b'\r\n\r\n'),
                                 (echo, lambda data: data, None), (send, LINE, None)], chip)
    finally:
        web.close()
        echo.close()
        send.close()
    check(status(read) == dict(R1='0', R2='0', R3='0'), f'{what}: exit statuses',
          f'{status(read)}\n{text}')
    check(read('/root/b') == LINE, f'{what}: httpget', str(len(read('/root/b') or b'')))
    check(plain(read('/root/x') or b'') == SHORT, f'{what}: nc',
          repr(read('/root/x') or b'')[:80])
    check(plain(read('/root/g') or b'') == LINE, f'{what}: nc drains all 1 KiB',
          str(len(read('/root/g') or b'')))


def line_bench(card, tmp, gw):
    result = []
    for command, reply, after in (
            ('httpget http://127.0.0.1:{}/big >/dev/null', http(BODY), b'\r\n\r\n'),
            ('nc 127.0.0.1 {} </dev/null >/dev/null', BODY, None)):
        server, port = listener()
        try:
            _, out, read = gateway(card, tmp, gw, timed(command.format(port)),
                                   [(server, reply, after)] * 2, [])
        finally:
            server.close()
        result.append(cycles(out, read, command))
    return result


def main():
    sim, sprom, image, root = map(Path, sys.argv[1:5])
    bench = sys.argv[5:] == ['--bench']
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        card = Card(tmp, sim, sprom, image, root)
        chip_clients(card, tmp)
        print(f'clients on chip sockets: {"ok" if not FAILED else "FAIL"}')

        before = len(FAILED)
        for chip, number in (([], 19), (['--cogs', '5'], 38)):
            _, _, read = card.run(['httpget --direct http://203.0.113.1/ 2>/root/e',
                                   'echo R1=$? >/root/r', 'nc --direct 203.0.113.1 80 2>>/root/e',
                                   'echo R2=$? >>/root/r'], chip)
            said = plain(read('/root/e') or b'').decode('latin1')
            check(status(read) == dict(R1='1', R2='1') and
                  len(re.findall(r'errno (\d+)', said)) == 2,
                  f'--direct without sockets {chip}', said)
        go = shutil.which('go')
        if not go:
            print('clients gateway fallback: SKIPPED (no go to build scripts/pollgw)')
        else:
            gw = tmp / 'pollgw'
            subprocess.run([go, 'build', '-o', gw, './scripts/pollgw'], cwd=root, check=True,
                           timeout=600)
            fallback(card, tmp, gw, '', [], 'no chip')
            fallback(card, tmp, gw, '--netd', W5100, '--netd with a chip')
            print(f'clients fallback: {"ok" if len(FAILED) == before else "FAIL"}')
            before = len(FAILED)
            high_ports(card, tmp, gw)
            print(f'clients high ports: {"ok" if len(FAILED) == before else "FAIL"}')
            if bench:
                (direct, open_for), line = chip_bench(card, tmp), line_bench(card, tmp, gw)
            for tool, fast, slow in zip(('httpget', 'nc'), direct, line) if bench else ():
                for what, total in (('chip socket', fast), ('serial gateway 9600', slow)):
                    if total:
                        print(f'clients {tool:8s} {what:19s} {len(BODY)} B: {total:9d} cycles, '
                              f'{total / len(BODY):7.1f} cyc/B, '
                              f'{len(BODY) / total * MHZ * 1000:6.2f} kB/s')
                print(f'clients {tool:8s} of the chip run, the connection was open '
                      f'{open_for[tool]} cycles, {open_for[tool] / len(BODY):.1f} cyc/B')
    if FAILED:
        sys.exit('check-direct-clients: FAIL')
    print('check-direct-clients: PASS')


if __name__ == '__main__':
    main()
