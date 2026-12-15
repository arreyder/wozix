"""Stress the httpd event loop on loopback with a deterministic snapshot."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import socket
import struct
import subprocess
import sys
import time

import os

exe = sys.argv[1]
guestbook = os.path.join(os.path.dirname(exe), 'loopback-guestbook.txt')
try:
    os.unlink(guestbook)
except FileNotFoundError:
    pass
expected = {p: subprocess.check_output([exe, p]) for p in ('/metrics',)}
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
        if path == '/metrics':
            assert reply == expected['/metrics'], (path, reply[:150])
        elif path in ('/', '/status'):
            assert reply.startswith(b'HTTP/1.0 200 OK') and b'Served by a 1983' in reply, \
                (path, reply[:150])
        else:
            assert reply == expected[path], (path, reply[:150])


def send(request, body=b'', ctype=None):
    """One raw request with an optional body; returns (status, body)."""
    head = request + '\r\nHost: loopback\r\n'
    if ctype:
        head += f'Content-Type: {ctype}\r\n'
    head += f'Content-Length: {len(body)}\r\n\r\n'
    with connect() as client:
        client.sendall(head.encode() + body)
        reply = client.makefile('rb').read()
    head, _, body = reply.partition(b'\r\n\r\n')
    return head.split(b'\r\n')[0].decode(), body


def expect_status(want, request, body=b'', ctype=None):
    status, _ = send(request, body, ctype)
    assert status.endswith(want), (request, body[:40], status)


def guestbook_flow():
    form = 'application/x-www-form-urlencoded'
    expect_status('415 Unsupported Media Type', 'POST /guestbook HTTP/1.0', b'name=a&message=x', 'text/plain')
    expect_status('400 Bad Request', 'POST /guestbook HTTP/1.0', b'name=a', form)
    expect_status('400 Bad Request', 'POST /guestbook HTTP/1.0', b'name=&message=x', form)
    expect_status('413 Payload Too Large', 'POST /guestbook HTTP/1.0', b'name=a&message=' + b'x' * 200, form)
    for i in range(6):
        status, body = send(f'POST /guestbook HTTP/1.0',
                            f'name=apple&message=hi%20{i}%3Cb%3E'.encode(), form)
        assert status.endswith('200 OK') and b'Signed' in body, (i, status)
    expect_status('429 Too Many Requests', 'POST /guestbook HTTP/1.0', b'name=a&message=x', form)
    status, body = send('GET /guestbook HTTP/1.0')
    assert status.endswith('200 OK') and b'hi 0&lt;b&gt;' in body and b'hi 5&lt;b&gt;' in body, body[:200]
    assert b'Guestbook' in body and b'method=post' in body, body[:200]


def settled():
    for _ in range(100):
        if len(list(fds.iterdir())) == baseline:
            return
        time.sleep(.02)
    raise AssertionError('accepted descriptors did not return to baseline')


def server(extra=None):
    env = dict(os.environ, HTTPD_GUEST_FILE=guestbook)
    env.update(extra or {})
    proc = subprocess.Popen([exe], stdout=subprocess.PIPE, text=True, env=env)
    return proc, int(proc.stdout.readline())


p, port = server()
try:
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
        reply = client.makefile('rb').read()
        assert reply.startswith(b'HTTP/1.0 200 OK') and b'Served by a 1983' in reply, reply[:120]
    for reset in (False, True):
        with connect() as client:
            client.sendall(b'GET /')
            if reset:
                client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
    request('/')
    settled()
    paths = ['/', '/status', '/metrics'] * 80
    with ThreadPoolExecutor(max_workers=5) as workers:
        list(workers.map(request, paths))
    settled()
    guestbook_flow()
    with open(guestbook, 'rb') as f:
        book = f.read()
    assert book.endswith(b'hi 5<b>\n') and book.count(b'\n') == 6, book
    p.terminate()
    p.wait(timeout=5)
    # The full-book path: the harness refuses the append with -2 (507).
    full, port = server({'HTTPD_GUEST_FULL': '1', 'HTTPD_LOOPBACK_QUIET': '1'})
    expect_status('507 Insufficient Storage', 'POST /guestbook HTTP/1.0', b'name=a&message=x',
                  'application/x-www-form-urlencoded')
    full.terminate()
    full.wait(timeout=5)
    print(f'httpd: {len(paths)} exact responses, idle and trickle timeout, EOF/reset, FD count {baseline}')
    print('guestbook: ctype/malformed/oversize refused, 6 stored, 7th rate-limited, full book 507')
finally:
    p.terminate()
    output, _ = p.communicate(timeout=5)
    print(output.strip())
if p.returncode:
    sys.exit(f'loopback server exited {p.returncode}')
print('test-httpd-24x7: PASS')
