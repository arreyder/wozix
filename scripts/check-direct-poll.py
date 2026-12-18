#!/usr/bin/env python3
"""A2-961: poll() and O_NONBLOCK on a booted HOST card, with apps/maux/nbtest.c as the program.

usage: check-direct-poll.py SIM SPROM WORKDIR CARD ROOT

Two boots of a copy of CARD with /bin/nbtest added. The first: pipes, /dev/null, the console
(keys typed by the harness) and /dev/ttya0 (bytes sent by it). The second: connections through the
gateway (scripts/pollgw, internal/netgw on the SSC's far end) to servers here, all on 127.0.0.1.
Without Go the second is skipped, and says so."""
import os
import re
import shutil
import socket
import subprocess
import sys
import threading
import time

SIM, SPROM, W, CARD, ROOT = sys.argv[1:6]
PROG = os.path.join(ROOT, 'build/bin/maux-llvm/nbtest.bin')
A2M = os.path.join(ROOT, 'build/tools/a2minix')

subprocess.run(['make', '-s', PROG], cwd=ROOT, check=True, timeout=900, stdout=subprocess.DEVNULL)
card = os.path.join(W, 'poll.hdv')
shutil.copyfile(CARD, card)
# gid 2048 = aux type $0800, the load address (as the card builder's import records it)
subprocess.run([A2M, 'put', card, PROG, '/bin/nbtest', '--mode', '755', '--gid', '2048'], check=True)
boot = os.path.join(W, 'poll.boot')
with open(card, 'rb') as f:
    block = f.read(512)
with open(boot, 'wb') as f:
    f.write(block)


def screen(out):
    return [m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out)]


def verdict(name, lines, extra=''):
    done = next((m for m in map(lambda l: re.search(r'NBTEST (\d+)/(\d+)', l), lines) if m), None)
    fails = [l for l in lines if l.startswith('FAIL ')]
    for l in fails:
        print('  ' + l)
    if not done or done[1] != done[2] or fails:
        print('\n'.join('  | ' + l for l in lines if l))
        print('check-direct-poll: %s FAIL %s' % (name, extra))
        sys.exit(1)
    print('  %s: %s/%s' % (name, done[1], done[2]))


def run(args, **kw):
    return subprocess.run([SIM, boot, SPROM, card, '--mockingboard', '--max', '2000000000',
                           '--on', 'a2e0$', args[0], '--until', ' END', *args[1:]],
                          capture_output=True, timeout=600, **kw)


# ---- pipes, devices, console, serial line ------------------------------------
# A2-1247: AUTO getty would eat the ttya0 bytes; stop it first.
r = run([r'service getty stop; nbtest\r', '--on', 'TYPE>', r'abc\r', '--ssc', os.path.join(W, 'poll.ssc'), '--ssc-in', 'SER?', 'xyz'])
verdict('pipes, console, ttya0', screen(r.stdout.decode('latin1')))


# ---- connections through the gateway -----------------------------------------
go = shutil.which('go') or os.path.expanduser('~/.local/bin/go')
if not os.path.exists(go):
    print('check-direct-poll: PASS (sockets SKIPPED: no go to build scripts/pollgw)')
    sys.exit(0)
gw_bin = os.path.join(W, 'pollgw')
subprocess.run([go, 'build', '-o', gw_bin, './scripts/pollgw'], cwd=ROOT, check=True, timeout=600)

udp = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
udp.bind(('127.0.0.1', 0))
udp.settimeout(1)
echo = socket.socket()
echo.bind(('127.0.0.1', 0))
echo.listen(1)
reserved = socket.socket()
reserved.bind(('127.0.0.1', 0))
listen_port = reserved.getsockname()[1]
log = []


def far_end():
    """The server the card connects to: it echoes ping and obeys the other lines."""
    conn, _ = echo.accept()
    inbound, pending = None, b''
    while True:
        data = conn.recv(256)
        if not data:
            break
        pending += data
        while b'\n' in pending:
            line, pending = pending.split(b'\n', 1)
            log.append(line)
            if line == b'ping':
                conn.sendall(b'ping\n')
            elif line == b'connect':
                time.sleep(0.2)
                inbound = socket.create_connection(('127.0.0.1', listen_port), timeout=10)
            elif line == b'say':
                inbound.sendall(b'hi\n')
            elif line == b'bye':
                inbound.close()
    conn.close()


threading.Thread(target=far_end, daemon=True).start()
to_sim_r, to_sim_w = os.pipe()
from_sim_r, from_sim_w = os.pipe()
with reserved:
    fd = reserved.fileno()
    gw = subprocess.Popen([gw_bin, str(fd)], stdin=from_sim_r, stdout=to_sim_w,
                          pass_fds=(fd,))
os.close(from_sim_r)
os.close(to_sim_w)
try:
    cmd = r'service getty stop; nbtest net %d %d %d\r' % (echo.getsockname()[1], listen_port, udp.getsockname()[1])
    r = run([cmd, '--ssc-fd', str(to_sim_r), str(from_sim_w)], pass_fds=(to_sim_r, from_sim_w))
finally:
    os.close(to_sim_r)
    os.close(from_sim_w)
    gw.kill()
    gw.wait()
try:
    datagram = udp.recvfrom(64)[0]
except socket.timeout:
    datagram = None
verdict('connections', screen(r.stdout.decode('latin1')), '(far end saw %r, udp %r)' % (log, datagram))
if datagram != b'dgram':
    sys.exit('check-direct-poll: FAIL: the datagram was %r' % datagram)
print('check-direct-poll: PASS')
