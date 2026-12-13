"""Stress the httpd event loop on loopback with a deterministic snapshot."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

exe = sys.argv[1]
expected = {p: subprocess.check_output([exe, p]) for p in ('/', '/metrics')}
for code, reason, path in [(400, 'Bad Request', 'bad'), (404, 'Not Found', '/missing'),
                           (403, 'Forbidden', '/../'), (405, 'Method Not Allowed', 'post')]:
    body = (f'<html><body><h1>{code} {reason}</h1><p>Served by a 1983 Apple IIe (maux).</p>'
            '</body></html>\n').encode()
    expected[path] = (f'HTTP/1.0 {code} {reason}\r\nContent-Type: text/html\r\n'
                      f'Content-Length: {len(body)}\r\nConnection: close\r\n\r\n').encode() + body


def connect():
    return socket.create_connection(('127.0.0.1', port), timeout=6)


def request(path):
    data = {'bad': 'GARBAGE', 'post': 'POST / HTTP/1.0'}.get(path, f'GET {path} HTTP/1.0')
    with connect() as client:
        client.sendall((data + '\r\nHost: loopback\r\n\r\n').encode())
        reply = client.makefile('rb').read()
        assert reply == expected[path], (path, reply[:150])


def settled():
    for _ in range(100):
        if len(list(fds.iterdir())) == baseline:
            return
        time.sleep(.02)
    raise AssertionError('accepted descriptors did not return to baseline')


p = subprocess.Popen([exe], stdout=subprocess.PIPE, text=True)
try:
    port = int(p.stdout.readline())
    fds = Path(f'/proc/{p.pid}/fd')
    baseline = len(list(fds.iterdir()))
    with connect() as stalled, connect() as trickle:
        stalled.sendall(b'GET / HTTP/1.0\r\nHost:')
        trickle.sendall(b'GET /')
        request('/metrics')
        # The fast response must precede both timeouts.
        stalled.settimeout(.05)
        try:
            stalled.recv(1)
            raise AssertionError('stalled peer already closed')
        except TimeoutError:
            pass
        start = time.monotonic()
        trickle.settimeout(.25)
        while True:
            try:
                assert trickle.recv(1) == b''
                break
            except TimeoutError:
                assert time.monotonic() - start < 5
                trickle.sendall(b'a')
        assert time.monotonic() - start > 1.5
        assert stalled.recv(1) == b''
    settled()
    with connect() as client:
        client.sendall(b'X' * 2048)
        assert client.makefile('rb').read() == expected['bad']
    with connect() as client:
        client.sendall(b'GET / HTTP/1.0\r\n\r\n')
        client.shutdown(socket.SHUT_WR)
        assert client.makefile('rb').read() == expected['/']
    for reset in (False, True):
        with connect() as client:
            client.sendall(b'GET /')
            if reset:
                client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
    request('/')
    settled()
    paths = list(expected) * 40
    with ThreadPoolExecutor(max_workers=5) as workers:
        list(workers.map(request, paths))
    settled()
    print(f'httpd: {len(paths)} exact responses, idle and trickle timeout, EOF/reset, FD count {baseline}')
finally:
    p.terminate()
    output, _ = p.communicate(timeout=5)
    print(output.strip())
if p.returncode:
    sys.exit(f'loopback server exited {p.returncode}')
print('test-httpd-24x7: PASS')
