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
    body = (f'<html><body><h1>{code} {reason}</h1><p>Served by a 1983 Apple IIe (Wozix).</p>'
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
    # A2-3615: the old per-second window reset here and accepted the 7th;
    # the one-minute window must still refuse it across a second boundary.
    time.sleep(1.1)
    expect_status('429 Too Many Requests', 'POST /guestbook HTTP/1.0', b'name=a&message=x', form)
    status, body = send('GET /guestbook HTTP/1.0')
    assert status.endswith('200 OK') and b'hi 0&lt;b&gt;' in body and b'hi 5&lt;b&gt;' in body, body[:200]
    assert b'Guestbook' in body and b'method=post' in body, body[:200]


FORM = 'application/x-www-form-urlencoded'


def status_counters(body):
    """The /status counters as the page renders them: requests, posts, refused."""
    import re
    m = re.search(rb'(\d+) requests, (\d+) posts, (\d+) refused', body)
    assert m, body[:400]
    return tuple(int(g) for g in m.groups())


def esc(raw):
    """The HTML escaping httpd_put_esc applies to a guestbook line."""
    return (raw.replace(b'&', b'&amp;').replace(b'<', b'&lt;')
               .replace(b'>', b'&gt;').replace(b'"', b'&quot;'))


def rendered_entries(body):
    """The <li> entries of a rendered guestbook page, escaped text only."""
    assert b'<ul>\n' in body and b'</ul>' in body, body[:200]
    inner = body.split(b'<ul>\n', 1)[1].split(b'</ul>', 1)[0]
    return [e[len(b'<li>'):] for e in inner.split(b'</li>\n') if e]


def counters_flow():
    """A2-1227: every 200 is a request, a 200 POST is a post, and only a
    non-200 response is refused.  A fresh server starts at zero counters; the
    final GET /status renders its own accounting as the ninth request."""
    global port
    book = str(Path(exe).parent / 'loopback-counters.txt')
    Path(book).write_bytes(b'')
    proc, newport = server({'HTTPD_GUEST_FILE': book, 'HTTPD_LOOPBACK_QUIET': '1'})
    old, port = port, newport
    try:
        for req in ('GET /status HTTP/1.0', 'GET /metrics HTTP/1.0',
                    'HEAD /status HTTP/1.0'):
            status, _ = send(req)
            assert status.endswith('200 OK'), (req, status)
        status, body = send('POST /guestbook HTTP/1.0', b'name=a&message=x', FORM)
        assert status.endswith('200 OK') and b'Signed' in body, (status, body[:80])
        expect_status('404 Not Found', 'GET /missing HTTP/1.0')
        expect_status('405 Method Not Allowed', 'POST / HTTP/1.0')
        with connect() as client:
            client.sendall(b'X' * 2048)
            assert client.makefile('rb').read() == expected['bad']
        expect_status('403 Forbidden', 'GET /../x HTTP/1.0')
        status, body = send('GET /status HTTP/1.0')
        assert status.endswith('200 OK')
        got = status_counters(body)
        assert got == (9, 1, 4), got
        assert b'httpd 9 requests, 1 posts, 4 refused' in body, body[:600]
        print('counters: 9 requests, 1 posts, 4 refused (GET/HEAD/POST 200s are not refusals)')
    finally:
        port = old
        proc.terminate()
        proc.wait(timeout=5)


def tail_flow():
    """A2-1227: a book within HTTPD_GUEST_TAIL renders completely with no
    banner; a larger one drops any partial leading line, keeps only whole
    lines and says older entries are not shown."""
    global port
    book = str(Path(exe).parent / 'loopback-tail.txt')
    proc, newport = server({'HTTPD_GUEST_FILE': book, 'HTTPD_LOOPBACK_QUIET': '1'})
    old, port = port, newport

    def serve(data):
        Path(book).write_bytes(data)
        status, body = send('GET /guestbook HTTP/1.0')
        assert status.endswith('200 OK'), (status, body[:80])
        return body

    try:
        # 1. A small book (<= 192 B): everything, in order, escaped, no banner.
        lines = [b'alpha & <one>\n', b'beta "two"\n', b'gamma\n']
        data = b''.join(lines)
        assert len(data) <= 192
        body = serve(data)
        assert b'older entries not shown' not in body
        assert rendered_entries(body) == [esc(line[:-1]) for line in lines], body[:400]
        assert b'3 entries, %d B.' % len(data) in body, body[:200]

        # 2. Exactly 192 B: still the whole book, still no banner.
        width = 32
        lines = [b'%02d ' % i + b'z' * (width - 4) + b'\n' for i in range(6)]
        data = b''.join(lines)
        assert len(data) == 192
        body = serve(data)
        assert b'older entries not shown' not in body
        assert rendered_entries(body) == [esc(line[:-1]) for line in lines]

        # 3. 193 B: one byte over the window.  The tail starts inside line 0,
        #    so only that partial line is dropped: lines 1..5, with the banner.
        lines = [b'%02d ' % i + b'z' * (width - 4) + b'\n' for i in range(5)]
        lines.append(b'%02d ' % 5 + b'z' * (33 - 4) + b'\n')
        data = b''.join(lines)
        assert len(data) == 193
        body = serve(data)
        assert b'older entries not shown' in body
        assert rendered_entries(body) == [esc(line[:-1]) for line in lines[1:]]

        # 4. Aligned window: 25 x 32 = 800 B, and 800 - 192 = 608 = 19 lines,
        #    so the window starts exactly on a line boundary.  No line is
        #    dropped beyond the ones outside the 192-byte tail (19..24).
        lines = [b'%02d ' % i + b'a&<b>"' + b'z' * 22 + b'\n' for i in range(25)]
        data = b''.join(lines)
        assert len(data) == 800 and (len(data) - 192) % width == 0
        body = serve(data)
        assert b'older entries not shown' in body
        assert rendered_entries(body) == [esc(line[:-1]) for line in lines[19:]]
        assert b'25 entries, 800 B.' in body

        # 5. Mid-line window: 25 x 31 = 775 B; 775 - 192 = 583, inside line
        #    18, so the render starts at line 19 and stays on whole lines.
        lines = [b'%02d ' % i + b'a&<b>"' + b'z' * 21 + b'\n' for i in range(25)]
        data = b''.join(lines)
        assert len(data) == 775 and (len(data) - 192) % 31 != 0
        body = serve(data)
        assert b'older entries not shown' in body
        assert rendered_entries(body) == [esc(line[:-1]) for line in lines[19:]]

        # 6. One line longer than the whole window: nothing whole to show.
        body = serve(b'q' * 300 + b'\n')
        assert b'older entries not shown' in body
        assert rendered_entries(body) == [], body[:300]

        # 7. An empty book: an empty page, no banner.
        body = serve(b'')
        assert b'older entries not shown' not in body
        assert rendered_entries(body) == []
        print('guestbook tail: 192 B complete, 193 B and 775/800 B books skip partials,'
              ' banner exact, escaping intact')
    finally:
        port = old
        proc.terminate()
        proc.wait(timeout=5)


def index_parity():
    """A2-1250: GET / and GET /status are the same page and must carry the same
    tmpfs and guestbook numbers, with the tmpfs byte count's unit. On the
    physical //e GET / showed "tmpfs 0 dirs, 0" and an empty guestbook line
    while GET /status was right. The two bodies differ only in this server's
    own request counters, so compare the numbers, not the whole page."""
    import re
    global port
    book = str(Path(exe).parent / 'loopback-index.txt')
    Path(book).write_bytes(b'one: first\ntwo: second\n')
    proc, newport = server({'HTTPD_GUEST_FILE': book, 'HTTPD_LOOPBACK_QUIET': '1'})
    old, port = port, newport

    def stats(body, path):
        m = re.search(rb'<li>tmpfs (\d+) dirs, (\d+) B</li>', body)
        g = re.search(rb'<li>guestbook (\d+) entries, (\d+) bytes</li>', body)
        assert m, (path, body[:600])
        assert g, (path, body[:600])
        assert b'dirs, 1024</li>' not in body, (path, body[:600])
        return m.groups(), g.groups()

    try:
        status, home = send('GET / HTTP/1.0')
        assert status.endswith('200 OK'), (status, home[:80])
        status, page = send('GET /status HTTP/1.0')
        assert status.endswith('200 OK'), (status, page[:80])
        a, b = stats(home, '/'), stats(page, '/status')
        assert a == b, (a, b)
        print(f'index parity: GET / and GET /status both render tmpfs {a[0][0]} dirs, '
              f'{a[0][1]} B and guestbook {a[1][0]} entries, {a[1][1]} bytes')
    finally:
        port = old
        proc.terminate()
        proc.wait(timeout=5)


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
    counters_flow()
    tail_flow()
    index_parity()
    print(f'httpd: {len(paths)} exact responses, idle and trickle timeout, EOF/reset, FD count {baseline}')
    print('guestbook: ctype/malformed/oversize refused, 6 stored, 7th rate-limited, full book 507')
finally:
    p.terminate()
    output, _ = p.communicate(timeout=5)
    print(output.strip())
if p.returncode:
    sys.exit(f'loopback server exited {p.returncode}')
print('test-httpd-24x7: PASS')
