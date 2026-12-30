#!/usr/bin/env python3
"""A2-944: a2bench.bin, the lights-out resident control payload, driven by tools/a2benchctl.py.

usage: check-a2bench.py SIM WORKDIR A2PXE_PO ROOT

SIM is os/maux/a2boot/test/sim.c built. A case boots a copy of a2pxe.po from a SmartPort card with a
boot ROM in slot 5 (the A2Pico's place), in a stock 128 KB //e (--banks 1), with a W5100 in slot 3
whose socket 0 is a UDP socket to the real tools/a2pxed.py (serving a2bench.bin) and, as the
controller's way in, to the host (sim --net-ctl), and an SSC in slot 2 that is a pseudo-terminal
(sim --ssc-pty). The sim runs as a process of its own (--bridge): the host side, tools/a2benchctl.py,
is run against it as a user would, over UDP and over the pty's device, while the Apple runs. Faults
are armed by line on the sim's standard input, relative to the next datagram or byte; a RESET line
is the reset key. Nothing but 127.0.0.1 and a pty: no hardware, no MAME, no Docker.

  the boot        a2pxe.po fetches a2bench.bin (the stub at $4000 moves the resident part up to $8000),
                  and the first ping is answered; INFO says what the machine is, over both transports
  both ways       commands alternate between UDP and the serial line, each answered on its own;
                  a second controller from another port is answered at its own port
  memory          peek and poke of main and auxiliary memory in chunks (compared byte for byte, with
                  the CRC the device reads back), aux text page, what is refused (the resident part,
                  page 0-1 and I/O without --unsafe, past $FFFF, bad lengths)
  run             a program printed through COUT, A/X/Y/P and the exit code back, arguments, output past
                  what a frame holds fetched in pieces and what does not fit counted, a program that
                  trashes the zero page, stack and CSW (put back), the same over the serial line
  faults          a command lost, a command damaged, an answer lost, an answer damaged, a command twice:
                  on UDP by the datagram, on the serial line by the byte; the program runs exactly once
  the reset       a program that never returns, a reset, and a2bench answering again, its memory intact
  the way out     ESC, M, B at the keyboard; REBOOT and CHAINBOOT through the card's boot ROM (a2pxe runs
                  again and a2bench comes back); CHAINBOOT into a payload with the network as a2pxe leaves it
  the console     A2-1301: help, status, info, boot N, reboot as text lines on the serial line, and the
                  6551 at 9600 with command $01 (no interrupt: the old $0B armed the receiver)
  boot unit       A2-1301: BOOT unit N reads block 0 of a slot 5 SmartPort unit to $0800 and enters it at
                  $0801 (a unit 2 with a boot block of its own; a unit that is not there is refused)
  the handoff     A2-1342: a successful BOOT leaves $03E0-$03E2 = $42 $59 <unit> (the A2-1294 handoff
                  a2boot's stage 1 reads); a failed read stages nothing
"""
import json
import os
import re
import select
import socket
import struct
import subprocess
import sys
import threading
import time

# Keep child image/tool defaults deterministic when the lab shell exports A2_*.
for _env in ('A2_APPLE_IP', 'A2_GATEWAY_IP', 'A2_PXE_SERVER', 'A2_PXE_MAC'):
    os.environ.pop(_env, None)

SIM, W, PO, ROOT = sys.argv[1:5]
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2benchctl as bc  # noqa: E402

BENCH = os.environ.get('A2BENCH_BIN', os.path.join(ROOT, 'build/a2pxe/a2bench.bin'))
MAP = os.environ.get('A2BENCH_MAP', os.path.join(ROOT, 'build/a2pxe/a2bench.map'))
RES = os.environ.get('A2BENCH_RES', os.path.join(ROOT, 'build/a2pxe/a2bench.res'))
CTL = os.path.join(ROOT, 'tools/a2benchctl.py')
CC = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang')
fails = []
os.makedirs(W, exist_ok=True)
APPLESOFT, MONITOR = 0xE000, 0xFF69
BASE, END = 0x8000, 0xBEFF


def check(ok, what, detail=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in detail:
            if line:
                print('      | ' + str(line))


def sh(*args):
    r = subprocess.run(args, capture_output=True, text=True, cwd=ROOT)
    if r.returncode:
        raise SystemExit('%s: %s' % (' '.join(args), (r.stdout + r.stderr)[-400:]))
    return r.stdout


def rb(path):
    with open(path, 'rb') as f:
        return f.read()


# ---- fixtures ---------------------------------------------------------------------------------------
CARD = os.path.join(W, 'sp5b.bin')
sh(os.path.join(ROOT, 'scripts/build-sp-card.sh'), '--softsp', '--boot', '5', CARD)
PROG = {}
for name in ('hello', 'echo', 'spam', 'loop', 'trash', 'boot'):
    out = os.path.join(W, 'bench_%s.bin' % name)
    d = os.path.join(ROOT, 'os/maux/a2pxe/test')
    sh(CC, '-mcpu=mos65c02', '-Oz', '-ffreestanding', '-nostdlib', '-T', d + '/bench_prog.ld', '-o', out,
       d + '/bench_%s.S' % name)
    PROG[name] = out
SECTOR = os.path.join(W, 'a2pxe.sector')
with open(SECTOR, 'wb') as f:
    f.write(rb(PO)[:512])


class Result:
    pass


class Session:
    """A sim in bridge mode, the server that gave it a2bench.bin, and the way to run a2benchctl."""

    def __init__(self, label, ssc=True, sim_args=(), halt=None, server_args=(), banks=1):
        self.label = label
        self.srv = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'), '--bind',
                                     '127.0.0.1', '--port', '0', '--payload', BENCH, '-v', *server_args],
                                    stdout=subprocess.PIPE, text=True, bufsize=1)
        port = int(re.search(r':(\d+),', self.srv.stdout.readline())[1])
        self.dump = os.path.join(W, label + '.dump')
        self.aux = os.path.join(W, label + '.aux')
        args = [SIM, SECTOR, CARD, PO, '--slot', '5', '--banks', str(banks), '--w5100', '3', '--net', str(port),
                '--net-ctl', '--bridge', '--fill', '0x8000', '0x3F00', '0xAA', '--dump', self.dump, '--bank', '0', self.aux,
                '--max', '60000000000', *sim_args]
        if ssc:
            args.append('--ssc-pty')
        if halt is not None:
            args += ['--halt', '0x%X' % halt]
        self.sim = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.udp = self.tty = None
        for _ in range(2 if ssc else 1):
            line = self.sim.stderr.readline().strip()
            m = re.match(r'SIMNET udp 127.0.0.1:(\d+)', line)
            if m:
                self.udp = int(m[1])
            m = re.match(r'SIMSSC (\S+)', line)
            if m:
                self.tty = m[1]
        self.result = None

    def ctl(self, *args, serial=False, timeout=0.4, retries=12, udp=None):
        where = ['--serial', self.tty] if serial else ['--udp', '127.0.0.1:%d' % (udp or self.udp)]
        r = subprocess.run([sys.executable, '-I', '-B', CTL, *where, '--timeout', str(timeout), '--retries', str(retries),
                            '-v', *args], capture_output=True, timeout=180)
        return r.returncode, r.stdout, r.stderr.decode()

    def info(self, serial=False):
        rc, out, err = self.ctl('info', '--json', serial=serial)
        return json.loads(out) if rc == 0 else None

    def wait_ready(self, limit=90):
        end = time.monotonic() + limit
        while time.monotonic() < end:
            if self.ctl('ping', retries=0, timeout=0.3)[0] == 0:
                return True
            if self.sim.poll() is not None:
                return False
        return False

    def send(self, line):
        self.sim.stdin.write(line + '\n')
        self.sim.stdin.flush()

    def arm(self, kind, n=1):
        self.send('ARM %s %d' % (kind, n))
        time.sleep(0.05)

    def close(self, wait=60, let_it_stop=False):
        """Finish: tell the sim to stop (end of its standard input) and collect what it prints; with
        LET_IT_STOP, give it up to WAIT seconds to stop by itself first (a --halt)."""
        if self.result:
            return self.result
        if let_it_stop:
            end = time.monotonic() + wait
            while self.sim.poll() is None and time.monotonic() < end:
                time.sleep(0.1)
        try:
            self.sim.stdin.close()
        except (OSError, ValueError):
            pass
        out, err = self.sim.communicate(timeout=wait)
        self.srv.terminate()
        self.log = self.srv.stdout.read()
        self.srv.wait(timeout=5)
        self.srv.stdout.close()
        r = Result()
        r.screen = [l.rstrip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]
        r.text = '\n'.join(r.screen)
        r.state = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
        r.pc = int(r.state['pc'], 16)
        n = re.search(r'(?m)^NET (.*)$', out)
        r.net = dict(re.findall(r'(\w+)=(\S+)', n[1])) if n else {}
        c = re.search(r'(?m)^CTL (.*)$', out)
        r.ctl = {k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', c[1])} if c else {}
        r.mem = rb(self.dump) if os.path.exists(self.dump) else b''
        r.auxmem = rb(self.aux) if os.path.exists(self.aux) else b''
        r.log = self.log
        self.result = r
        return r


def text(out):
    return out.decode('latin-1')


def tty_line(path, data, want, timeout=8.0):
    """Write DATA to the SSC's pty and read until WANT appears (or the timeout)."""
    import termios
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY)
    a_ = termios.tcgetattr(fd)
    a_[0] = a_[1] = a_[3] = 0
    a_[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    termios.tcsetattr(fd, termios.TCSANOW, a_)
    os.write(fd, data)
    buf = b''
    end = time.monotonic() + timeout
    while time.monotonic() < end and want not in buf:
        r, _, _ = select.select([fd], [], [], 0.3)
        if r:
            buf += os.read(fd, 4096)
    os.close(fd)
    return buf


# ---- the payload ---------------------------------------------------------------------------------------
print('the payload')
img = rb(BENCH)
sym = {}
for line in open(MAP):
    f = line.split()
    if len(f) == 5 and f[4] in ('bench_start', 'bench_reset', 'cout_hook', 'run_guarded', 'p1_image'):
        sym[f[4]] = int(f[0], 16)
check(sym.get('bench_start') == BASE and sym.get('bench_reset') == BASE + 3,
      'the resident part is at $%04X, its reset entry at $%04X' % (sym.get('bench_start', 0), sym.get('bench_reset', 0)))
check(len(img) <= 0xBF00 - 0x4000, 'a2bench.bin is %d bytes: it fits the window at $4000 (the resident part is at $8000-$BEFF)' % len(img))
check(img[0] == 0x78, 'it starts with the stub: SEI')

# ---- one long session: UDP and the serial line ------------------------------------------------------------
print('boot, and both transports')
S = Session('main')
ready = S.wait_ready()
check(ready, 'a2pxe fetched a2bench.bin and a ping was answered over UDP')
if not ready:
    S.close()
    raise SystemExit('a2bench did not come up:\n' + S.log[-600:])
i = S.info()
check(i and i['version'] == 2 and i['transport'] == 'UDP', 'INFO over UDP: version 2, answering on UDP')
check(i['capabilities'] == ['W5100', 'SSC', 'enhanced //e', 'aux memory', '80 columns'] and (i['boot_slot'], i['w5100_slot'], i['ssc_slot']) == (5, 3, 2),
      'hardware: %s; boot slot %d, W5100 in %d, SSC in %d' % (i['capabilities'], i['boot_slot'], i['w5100_slot'], i['ssc_slot']))
check(i['free_ram'] == [0x0800, BASE - 1] and i['resident'] == [BASE, END] and i['max_data'] == 255,
      'free RAM $0800-$%04X, resident $%04X-$%04X, 255 data bytes a frame' % (i['free_ram'][1], i['resident'][0], i['resident'][1]))
j = S.info(serial=True)
check(j and j['transport'] == 'serial' and j['commands'] > i['commands'], 'INFO over the serial line: answering on serial; the counter counts both')
rc, out, err = S.ctl('ping', '--size', '64', '--count', '3')
check(rc == 0 and out.count(b'pong') == 3, 'ping with 64 bytes of echo, three times (UDP)')
rc, out, err = S.ctl('ping', '--size', '64', serial=True)
check(rc == 0, 'ping with 64 bytes of echo (serial)')
rc, out, err = S.ctl('ping', '--size', '65')
check(rc == 2, 'ping --size 65 is a usage error (exit 2)')

print('both ways at once')
n0 = S.info()['commands']
ok = True
for k in range(10):
    ok &= S.ctl('ping', '--size', str(k), serial=bool(k & 1))[0] == 0
n1 = S.info()['commands']
check(ok and n1 - n0 == 11, 'ten pings alternating UDP and serial, each answered: the counter went up by exactly the 10 and the INFO (%d)' % (n1 - n0))
# a second controller, from another port, is answered at its own port
socks = []
for _ in range(2):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(3)
    socks.append(s)
for k, s in enumerate(socks):
    s.sendto(bc.build(bc.BC_PING, 100 + k, bytes([k]) * 8), ('127.0.0.1', S.udp))
got = []
for s in socks:
    try:
        got.append(bc.parse(s.recv(4096)))
    except socket.timeout:
        got.append(None)
check(got == [(bc.BR_PONG, 100, bytes([0]) * 8), (bc.BR_PONG, 101, bytes([1]) * 8)],
      'two controllers on two ports are each answered at its own port')
for s in socks:
    s.close()

print('the serial console (A2-1301)')
buf = tty_line(S.tty, b'help\r', b'help status info boot N reboot')
check(b'help status info boot N reboot' in buf, 'the console: help lists the commands', [buf])
buf = tty_line(S.tty, b'status\r', b'st u1 s1 b5')
check(b'st u1 s1 b5' in buf, 'the console: status says what it is up on', [buf])
buf = tty_line(S.tty, b'info\r', b'st u1 s1 b5')
check(b'st u1 s1 b5' in buf, 'the console: info is the status line too', [buf])
buf = tty_line(S.tty, b'boot 9\r', b'err: unit 1-8')
check(b'err: unit 1-8' in buf, 'the console: boot 9 is refused (fail closed)', [buf])
buf = tty_line(S.tty, b'frobnicate\r', b'err: unknown')
check(b'err: unknown' in buf, 'the console: an unknown line gets an error', [buf])
rc, out, err = S.ctl('boot', '--unit', '2', retries=2)
check(rc == 1 and 'read failed' in err, 'boot --unit 2 with no such unit: refused (exit 1)', [err])
rc, out, err = S.ctl('peek', '0x03E0', '3', '--raw')
check(rc == 0 and out[:2] != b'BY', 'a failed boot did not stage the $03E0-$03E2 handoff: %s' % out.hex())
check(S.ctl('ping')[0] == 0 and S.info() is not None, 'and a2bench is still there: it did not jump to garbage')

print('raw frames: what is not answered, what is refused')
raw = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
raw.settimeout(0.4)


def talk(frame, expect_reply=True):
    raw.sendto(frame, ('127.0.0.1', S.udp))
    try:
        return bc.parse(raw.recv(4096))
    except socket.timeout:
        return None


bad0 = S.info()['bad_frames']
good = bc.build(bc.BC_PING, 500, b'abc')
damaged = good[:9] + bytes([good[9] ^ 1]) + good[10:]
check(talk(damaged) is None, 'a frame with a bad CRC is not answered')
check(talk(good[:-1]) is None, 'a frame one byte short is not answered')
check(talk(b'A2' + bytes(6)) is None, 'a frame of zeros is not answered')
check(talk(bc.build(0x21, 501, b'x')) is None, 'a reply type (odd) sent to it is not answered')
check(talk(b'hello') is None, 'a stray datagram is not answered')
check(talk(bc.build(bc.BC_PING, 502, bytes(300))) is None, 'a body over the limit is not answered')
check(talk(bc.build(bc.BC_PEEK, 505, struct.pack('<BHH', 0, 0x2000, 0))) == (bc.BR_ERROR, 505, bytes([3]) + b'peek refused'), 'a PEEK of length 0 is refused (range)')
check(talk(bc.build(bc.BC_PEEK, 506, struct.pack('<BHH', 0, 0x2000, 256))) == (bc.BR_ERROR, 506, bytes([3]) + b'peek refused'), 'and one of 256 bytes (a frame holds 255)')
check(talk(bc.build(bc.BC_PEEK, 507, struct.pack('<BHH', 2, 0x2000, 4))) == (bc.BR_ERROR, 507, bytes([1]) + b'peek refused'), 'and one of space 2')
check(talk(bc.build(0x32, 503, b'')) == (bc.BR_ERROR, 503, bytes([2]) + b'unknown command'), 'an unknown command ($32) gets BR_ERROR')
check(talk(bc.build(bc.BC_PEEK, 504, b'\x00\x00')) == (bc.BR_ERROR, 504, bytes([1]) + b'peek: space, addr, len'), 'a malformed PEEK gets BR_ERROR bad request')
check(S.info()['bad_frames'] - bad0 >= 3, 'the bad frames were counted (%d)' % (S.info()['bad_frames'] - bad0))
# a repeat is answered from the cache; the same seq with other content is a new request
rep0 = S.info()['repeats']
a1 = talk(bc.build(bc.BC_PING, 600, b'one'))
a2 = talk(bc.build(bc.BC_PING, 600, b'one'))
a3 = talk(bc.build(bc.BC_PING, 600, b'two'))
check(a1 == a2 == (bc.BR_PONG, 600, b'one') and a3 == (bc.BR_PONG, 600, b'two'),
      'a repeated request (same seq, type and CRC) gets the same answer; the same seq with other content is run')
check(S.info()['repeats'] - rep0 == 1, 'and the repeat was counted (1)')
raw.close()

print('memory: main and auxiliary')
data = bytes((i * 37 + 11) & 255 for i in range(1000))
rc, out, err = S.ctl('poke', '0x2000', data.hex())
check(rc == 0, 'poke 1000 bytes at $2000 (four frames, each read back and CRC-checked)', [err])
rc, out, err = S.ctl('peek', '$2000', '1000', '--raw')
check(rc == 0 and out == data, 'peek them back, byte for byte')
rc, out, err = S.ctl('peek', '$2000', '1000', '--raw', serial=True)
check(rc == 0 and out == data, 'and over the serial line')
auxdata = bytes((i * 91 + 5) & 255 for i in range(600))
rc, out, err = S.ctl('poke', '0x2000', auxdata.hex(), '--aux')
check(rc == 0, 'poke 600 bytes at $2000 in auxiliary memory')
rc, out, err = S.ctl('peek', '0x2000', '600', '--aux', '--raw')
check(rc == 0 and out == auxdata, 'peek them back from aux')
rc, out, err = S.ctl('peek', '0x2000', '600', '--raw')
check(out == data[:600], 'main at the same address is untouched by it')
rc, out, err = S.ctl('poke', '0x0500', 'c1c2c3c4', '--aux')
rc2, out2, err2 = S.ctl('peek', '0x0500', '4', '--aux', '--raw')
check(rc == 0 and out2 == b'\xc1\xc2\xc3\xc4', 'the aux text page ($0500): written and read back with 80STORE off while it works')
check(S.info() is not None, 'and the machine goes on (80STORE put back)')
for what, args in (('the resident part ($8000)', ('poke', '0x8000', '00')), ('its last byte ($BEFF)', ('poke', '0xBEFF', '00')),
                   ('across its start ($7FFF, 2 bytes)', ('poke', '0x7FFF', '0000')), ('page 0 without --unsafe', ('poke', '0x0010', '00')),
                   ('the stack page', ('poke', '0x0180', '00')), ('the soft switches', ('poke', '0xC010', '00')),
                   ('ROM', ('poke', '0xE000', '00')), ('past $FFFF', ('poke', '0xFFF0', '00' * 32)),
                   ('a peek of the resident part', ('peek', '0x8100', '4')), ('a peek of a soft switch ($C000)', ('peek', '0xC000', '1')),
                   ('a peek across $C0FF to $C100', ('peek', '0xC0F0', '32'))):
    rc, out, err = S.ctl(*args, retries=2)
    check(rc == 1 and ('refused' in err), '%s: refused (exit 1)' % what, [err])
rc, out, err = S.ctl('poke', '0x00F0', '5a', '--unsafe')
rc2, out2, err2 = S.ctl('peek', '0x00F0', '1', '--raw')
check(rc == 0 and out2 == b'\x5a', 'page 0 with --unsafe: written and read back (and page 0 is read freely)')
rc, out, err = S.ctl('poke', '0xE000', 'aa', '--unsafe', retries=2)
check(rc == 1 and 'not what was sent' in err, 'a poke into ROM (allowed with --unsafe) does not stick: the device reads it back and the CRCs differ (exit 1)', [err])
rc, out, err = S.ctl('peek', '0xFA62', '8', '--raw')
check(rc == 0 and len(out) == 8, 'ROM is read ($FA62)')

print('running programs')
rc, out, err = S.ctl('poke', '0x2100', '00')
rc, out, err = S.ctl('run', PROG['hello'])
check(rc == 0 and out == b'HELLO FROM THE BENCH\n', 'hello: what it printed through COUT comes back: %r' % out[:30], [err])
check('A=$2A X=$07 Y=$09 P=$35' in err, 'hello: A = $2A (the exit code), X = 7, Y = 9, P has the carry: %s' % err.strip().splitlines()[-1])
rc, out, err = S.ctl('peek', '0x2100', '1', '--raw')
check(out == b'\x01', 'hello ran once')
rc, out, err = S.ctl('run', PROG['hello'], '--propagate')
check(rc == 0x2A, '--propagate: the exit status is the program\'s A (%d)' % rc)
rc, out, err = S.ctl('run', PROG['echo'], '--args', '5,6,7')
check(rc == 0 and out == b'A=05 X=06 Y=07' and 'A=$06 X=$06 Y=$07' in err, 'echo: it was entered with A=5, X=6, Y=7 and returns A+1: %r' % out)
rc, out, err = S.ctl('run', PROG['spam'])
check(rc == 0 and len(out) == 512 and '88 lost' in err and out.startswith(b'01234567'),
      'spam: 600 characters printed, 512 kept (fetched in three frames), 88 counted as lost')
rc, out, err = S.ctl('run', PROG['hello'], '--entry', '0x2000')
check(out == b'HELLO FROM THE BENCH\n', 'the output of a run is its own (the last one is discarded)')
csw_before = S.ctl('peek', '0x0036', '2', '--raw')[1]
rc, out, err = S.ctl('run', PROG['trash'], '--propagate')
check(rc == 0x55, 'trash: a program that fills the zero page, the stack page and CSW returns A = $55')
csw_after = S.ctl('peek', '0x0036', '2', '--raw')[1]
check(csw_before == csw_after and len(csw_after) == 2 and csw_after != b'\xA5\xA5', 'CSW ($36/$37) is back as it was (%s), not the program\'s $A5A5' % csw_after.hex())
check(S.ctl('ping')[0] == 0 and S.info() is not None and S.ctl('peek', '0x2000', '4', '--aux', '--raw')[1] == auxdata[:4],
      'and the zero page, the stack page (aux access still works) and the machine are intact')
rc, out, err = S.ctl('run', PROG['hello'], serial=True)
check(rc == 0 and out == b'HELLO FROM THE BENCH\n' and 'A=$2A X=$07 Y=$09' in err, 'hello over the serial line: the same')
rc, out, err = S.ctl('run', PROG['spam'], serial=True)
check(rc == 0 and len(out) == 512 and '88 lost' in err, 'spam over the serial line: the same')
for what, args in (('a program at the resident part', ('runat', '0x8100')), ('a program in the soft switches', ('runat', '0xC010')),
                   ('a program in page 1', ('runat', '0x0100'))):
    rc, out, err = S.ctl(*args, retries=2)
    check(rc == 1 and 'refused' in err, '%s: refused' % what)

print('faults: UDP by the datagram, the serial line by the byte (a program runs once)')
S.ctl('load', PROG['hello'], '0x2000')


def runs():
    return S.ctl('peek', '0x2100', '1', '--raw')[1][0]


def counts():
    i = S.info()
    return i['repeats'], i['bad_frames']


for kind, what, expect_repeat, expect_bad in (
        ('ctl-drop-rx', 'the command lost on the way in', 0, 0),
        ('ctl-corrupt-rx', 'the command damaged on the way in', 0, 1),
        ('ctl-drop-tx', 'the answer lost on the way out', 1, 0),
        ('ctl-corrupt-tx', 'the answer damaged on the way out', 1, 0),
        ('ctl-dup-rx', 'the command arriving twice', 1, 0)):
    S.ctl('poke', '0x2100', '00')
    r0, b0 = counts()
    S.arm(kind, 1)
    rc, out, err = S.ctl('runat', '0x2000')
    n = runs()
    r1, b1 = counts()
    check(rc == 0 and out == b'HELLO FROM THE BENCH\n' and n == 1,
          'UDP, %s: the answer comes, the program ran %d time' % (what, n), [err])
    check((r1 - r0, b1 - b0) == (expect_repeat, expect_bad), '    repeats +%d, bad frames +%d (expected +%d, +%d)' % (r1 - r0, b1 - b0, expect_repeat, expect_bad))
for kind, at, what, expect_repeat in (
        ('ssc-drop-rx', 5, 'a byte of the command lost', 0),
        ('ssc-corrupt-rx', 11, 'a byte of the command damaged', 0),
        ('ssc-drop-tx', 6, 'a byte of the answer lost', 1),
        ('ssc-corrupt-tx', 14, 'a byte of the answer damaged', 1)):
    S.ctl('poke', '0x2100', '00')
    r0, b0 = counts()
    S.arm(kind, at)
    rc, out, err = S.ctl('runat', '0x2000', serial=True)
    n = runs()
    r1, b1 = counts()
    check(rc == 0 and out == b'HELLO FROM THE BENCH\n' and n == 1,
          'serial, %s: the answer comes, the program ran %d time' % (what, n), [err])
    check(r1 - r0 == expect_repeat, '    repeats +%d (expected +%d)' % (r1 - r0, expect_repeat))
# line noise ahead of a command, and a command split in two by a pause: the line resyncs
tty = os.open(S.tty, os.O_RDWR | os.O_NOCTTY)
import termios  # noqa: E402
a_ = termios.tcgetattr(tty)
a_[0] = a_[1] = a_[3] = 0
a_[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
termios.tcsetattr(tty, termios.TCSANOW, a_)
frame = bc.build(bc.BC_PING, 700, b'resync')
os.write(tty, b'\x00\xffA2 noise A\x05A2\x03\x00junk' + frame)
buf = b''
end = time.monotonic() + 5
while time.monotonic() < end and len(buf) < len(bc.build(bc.BR_PONG, 700, b'resync')):
    r, _, _ = select.select([tty], [], [], 0.3)
    if r:
        buf += os.read(tty, 4096)
check(buf.find(bc.build(bc.BR_PONG, 700, b'resync')) >= 0, 'line noise (with a false "A2" header) before a command: the command is found and answered')
# a false header ahead of the frame, one that wants more bytes than there are: it is found when the
# line has been quiet for the half second the device waits (its clock runs on while the host is silent)
false_head = b'A2\x20\x00\x01\x00\x30\x00'
t0 = time.monotonic()
os.write(tty, false_head + bc.build(bc.BC_PING, 701, b'late'))
want = bc.build(bc.BR_PONG, 701, b'late')
buf = b''
end = time.monotonic() + 8
while time.monotonic() < end and want not in buf:
    r, _, _ = select.select([tty], [], [], 0.3)
    if r:
        buf += os.read(tty, 4096)
check(want in buf, 'a false "A2" header that wants 48 bytes, then a whole frame: the frame is found when the line has been quiet half a second (%.1f s)' % (time.monotonic() - t0))
os.write(tty, frame[:7])
time.sleep(0.3)
os.write(tty, frame[7:])
buf = b''
end = time.monotonic() + 5
while time.monotonic() < end and len(buf) < 2 * len(bc.build(bc.BR_PONG, 700, b'resync')):
    r, _, _ = select.select([tty], [], [], 0.3)
    if r:
        buf += os.read(tty, 4096)
check(bc.build(bc.BR_PONG, 700, b'resync') in buf, 'a command in two pieces with a pause between: answered (and the repeat of seq 700 from the cache)')
os.close(tty)

print('the reset: a program that never returns')
S.ctl('poke', '0x2130', '00')
rc, out, err = S.ctl('load', PROG['loop'], '0x2000')
cmds0 = S.info()['commands']
rc, out, err = S.ctl('runat', '0x2000', retries=2, timeout=0.3)
check(rc == 3, 'the loop program: no answer (exit 3), a2bench is inside it')
check(S.ctl('ping', retries=1, timeout=0.3)[0] == 3, 'and a ping is not answered either')
S.send('RESET')
time.sleep(0.3)
back = S.ctl('ping', retries=20, timeout=0.3)[0] == 0
check(back, 'after a reset a2bench answers again')
i = S.info()
check(i and i['commands'] > cmds0, 'with its counters as they were: %d commands (was %d)' % (i['commands'], cmds0))
rc, out, err = S.ctl('peek', '0x2130', '1', '--raw')
check(out == b'\x01', 'the loop program ran once: the repeats of its RUN, queued while it spun, were not run after the reset (flushed)')
rc, out, err = S.ctl('peek', '0x03F2', '3', '--raw')
check(out == bytes([(BASE + 3) & 255, (BASE + 3) >> 8, ((BASE + 3) >> 8) ^ 0xA5]), 'the reset vector ($03F2) and its power-up byte ($03F4) point at a2bench: %s' % out.hex())
check(S.ctl('run', PROG['hello'])[0] == 0, 'and a program runs again')
S.send('RESET')
time.sleep(0.3)
check(S.ctl('ping', retries=20, timeout=0.3)[0] == 0, 'a reset with nothing running is harmless too')

R = S.close()
check(R.state['rebooted'] == '0' and R.ctl['resets'] == 2, 'the sim saw %d resets' % R.ctl['resets'])
check(R.state.get('ssc') == '01/1E',
      'the 6551: command $01 (DTR on, RX and TX interrupts off), control $1E (9600 8N1): %s' % R.state.get('ssc'))
for t in ('A2BENCH 1.1', 'UDP      slot 3  192.0.2.2:6503', 'Serial   SSC slot 2  9600 8N1',
          'Memory   free $0800-$7FFF  resident $8000-$BEFF', 'Booted   from slot 5'):
    check(t in R.text, 'the screen: ' + t, R.screen)
check(R.log.count('HELLO') == 1 and 'DONE status 0, client CRC-32' in R.log and 'matches' in R.log,
      'the server: one HELLO, the payload fetched and the CRC-32 matched')
check(R.mem[0x03F4] == (R.mem[0x03F3] ^ 0xA5), 'the reset vector is still set at the end')
res = rb(RES)
diff = [i for i in range(len(res)) if R.mem[BASE + i] != res[i]]
check(len(diff) <= 8 and not [i for i in diff if i >= len(res) - 256],
      'the resident part is in memory at $%04X as linked, all %d bytes (%d differ: the receive loop patches itself, %s)' % (BASE, len(res), len(diff), [hex(BASE + i) for i in diff[:4]]))
print('   (%d UDP datagrams in, %d out; %d serial bytes in, %d out)' % (R.ctl['udp_rx'], R.ctl['udp_tx'], R.ctl['ssc_rx'], R.ctl['ssc_tx']))

# ---- no SSC ------------------------------------------------------------------------------------------------------------
print('no Super Serial Card')
S = Session('nossc', ssc=False)
check(S.wait_ready(), 'a2bench comes up with no SSC in slot 2 (UDP only)')
i = S.info()
check(i['capabilities'] == ['W5100', 'enhanced //e', 'aux memory', '80 columns'] and i['ssc_slot'] == 0, 'INFO: no SSC (%s)' % i['capabilities'])
R = S.close()
check('no SSC in slot 2' in R.text, 'the screen says so')

# ---- the keyboard ---------------------------------------------------------------------------------------------------------
print('the local escape')
for what, key, pc in (('ESC', '\\e', MONITOR), ('M', 'M', MONITOR), ('m', 'm', MONITOR), ('B', 'B', APPLESOFT), ('b', 'b', APPLESOFT)):
    S = Session('key', sim_args=('--on', 'A2BENCH 1.1', key), halt=pc)
    try:
        R = S.close(wait=90, let_it_stop=True)
    except subprocess.TimeoutExpired:
        S.sim.kill()
        check(False, '%s: the sim did not stop' % what)
        continue
    check(R.pc == pc, '%s at the keyboard: ended at $%04X (%s)' % (what, pc, 'Monitor' if pc == MONITOR else 'Applesoft'))

# ---- reboot and chainboot -----------------------------------------------------------------------------------------------
print('REBOOT, CHAINBOOT, and the way on')
S = Session('reboot')
S.wait_ready()
before = S.info()['commands']
rc, out, err = S.ctl('reboot', '--wait', '60')
check(rc == 0 and b'a2bench is back' in out, 'reboot --wait: a2bench went and came back (%s)' % out.decode().strip().splitlines()[-1], [err])
check(S.info() is not None, 'and it answers INFO')
rc, out, err = S.ctl('chainboot', '--slot', '5')
check(rc == 0, 'chainboot --slot 5: accepted')
time.sleep(0.5)
check(S.ctl('ping', retries=60, timeout=0.5)[0] == 0, 'and a2bench is back again, through the card\'s boot ROM')
rc, out, err = S.ctl('boot', '--unit', '1')
check(rc == 0 and b'booting unit 1' in out, 'boot --unit 1 (a2pxe.po\'s own boot block): accepted', [err])
time.sleep(0.5)
check(S.ctl('ping', retries=60, timeout=0.5)[0] == 0, 'and a2bench is back: the unit boot reached $0801 and a2pxe ran')
check(S.ctl('chainboot', '--slot', '0', retries=2)[0] == 2, 'chainboot --slot 0 is a usage error (--slot is 1-7: exit 2)')
check(S.ctl('boot', '--unit', '9', retries=2)[0] == 2, 'boot --unit 9 is a usage error (--unit is 1-8: exit 2)')
raw = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
raw.settimeout(0.5)
for what, body in (('kind 3', bytes([3, 5, 0])), ('slot 0', bytes([1, 0, 0])), ('slot 8', bytes([1, 8, 0])), ('slot 5 with a high byte', bytes([1, 5, 1])),
                   ('a short body', bytes([1, 5]))):
    raw.sendto(bc.build(bc.BC_CHAIN, 900, body), ('127.0.0.1', S.udp))
    try:
        r = bc.parse(raw.recv(4096))
    except socket.timeout:
        r = None
    check(r is not None and r[0] == bc.BR_ERROR and r[2][0] == 1, 'CHAIN %s: refused (bad request)' % what)
for what, body in (('unit 0', bytes([0])), ('unit 9', bytes([9])), ('a short body', b''), ('too long', bytes([1, 2]))):
    raw.sendto(bc.build(bc.BC_BOOT, 910, body), ('127.0.0.1', S.udp))
    try:
        r = bc.parse(raw.recv(4096))
    except socket.timeout:
        r = None
    check(r is not None and r[0] == bc.BR_ERROR and r[2][0] == 3, 'BOOT %s: refused (range)' % what)
raw.close()
buf = tty_line(S.tty, b'boot 2\r', b'read failed')
check(b'err: read failed' in buf, 'the console boot 2 agrees with the datagram: refused while unit 2 is not there', [buf])
rc, out, err = S.ctl('load', PROG['boot'], '0x4000')
rc, out, err = S.ctl('chainboot', '--addr', '0x4000')
check(rc == 0, 'a payload loaded at $4000 (the stand-in for a2nbd.bin): chainboot --addr accepted')
time.sleep(1.0)
R = S.close()
check(R.mem[0x0210] == 0xA5 and R.mem[0x0211] == 0x50, 'it ran, entered with X = $50 (the boot slot * 16): marks %02X %02X' % (R.mem[0x0210], R.mem[0x0211]))
check((R.net['dip'], R.net['dport']) == ('192.0.2.1', '6502'), 'W5100 socket 0 was put back to the server (%s:%s), not left on the controller\'s address' % (R.net['dip'], R.net['dport']))
check(R.log.count('HELLO') == 4, 'the server saw four boots (a2pxe ran at the start, at REBOOT, at CHAINBOOT, and at boot --unit 1): %d' % R.log.count('HELLO'))

print('boot: a unit with a boot block of its own (A2-1301)')
# the block 0 a2bench must read to $0800 and enter at $0801: marks $0212-$0214 (unit 2, X = $50),
# drops 80STORE for page 1 and writes "U2" on the screen, then spins at $0825 (--until "U2").
UNIT2 = os.path.join(W, 'unit2.img')
with open(UNIT2, 'wb') as f:
    f.write(b'\x01' + bytes([0xA2, 0x02, 0x8E, 0x12, 0x02, 0xA9, 0xB2, 0x8D, 0x13, 0x02, 0xA2, 0x50,
                             0x8E, 0x14, 0x02, 0xA9, 0x00, 0x8D, 0x00, 0xC0, 0x8D, 0x54, 0xC0, 0xA9,
                             0xD5, 0x8D, 0x00, 0x04, 0xA9, 0xB2, 0x8D, 0x01, 0x04, 0x4C, 0x25, 0x08]))
    f.write(bytes(512 - (1 + 36)))

S = Session('unit2udp', sim_args=('--unit2', UNIT2, '--until', 'U2'))
check(S.wait_ready(), 'the unit 2 session: a2bench up')
rc, out, err = S.ctl('boot', '--unit', '2')
check(rc == 0 and b'booting unit 2' in out, 'boot --unit 2 over UDP: the read and the ACK', [err])
R = S.close(wait=120, let_it_stop=True)
check('U2' in R.text, 'the unit 2 block ran: its mark is on the screen', R.screen)
check(R.mem[0x0800] == 0x01 and R.mem[0x0801] == 0xA2, 'the boot block is at $0800 as the card read it')
check(R.mem[0x0212] == 2 and R.mem[0x0213] == 0xB2 and R.mem[0x0214] == 0x50,
      'the marks it left: unit 2, X = $50: %02X %02X %02X' % (R.mem[0x0212], R.mem[0x0213], R.mem[0x0214]))
check(R.mem[0x002B] == 0x50 and R.mem[0x0043] == 0x50,
      'the boot slot $2B and $43 hold slot 5 * 16, as a boot block expects: %02X %02X' % (R.mem[0x2B], R.mem[0x43]))
check(R.mem[0x03E0:0x03E3] == b'BY\x02',
      'the A2-1294 handoff is staged for stage 1: $03E0-$03E2 = 42 59 02: %s' % R.mem[0x03E0:0x03E3].hex())

S = Session('unit2ser', sim_args=('--unit2', UNIT2))
check(S.wait_ready(), 'the unit 2 console session: a2bench up')
buf = tty_line(S.tty, b'status\r', b'st u1 s1 b5')
check(b'st u1 s1 b5' in buf, 'the console: status before the boot', [buf])
buf = tty_line(S.tty, b'boot 2\r', b'boot 2')
check(b'boot 2' in buf and b'err' not in buf, 'the console: boot 2 accepted over the serial line', [buf])
time.sleep(5.0)
R = S.close()
check('U2' in R.text and R.mem[0x0212] == 2, 'and the unit 2 block ran from the console too', R.screen)
check(R.mem[0x03E0:0x03E3] == b'BY\x02',
      'and the handoff was staged for the console boot as well: $03E0-$03E2 = 42 59 02: %s' % R.mem[0x03E0:0x03E3].hex())

print('CHAINBOOT into the real a2nbd.bin: a2bench -> a2nbd -> a2boot\'s stage 2 and its kernel, over the network')
NBD = os.path.join(ROOT, 'build/a2pxe/a2nbd.bin')
B = os.path.join(ROOT, 'build/a2boot')
A2I = os.path.join(ROOT, 'scripts/a2boot_image.py')
if os.path.exists(NBD) and os.path.exists(B + '/stage2.bin') and os.path.exists(os.path.join(ROOT, 'build/tools/a2minix')):
    kern = os.path.join(W, 'k.a2k')
    old = os.path.join(W, 'ko.a2k')
    sh(sys.executable, '-I', '-B', A2I, 'kernel', '--out', kern, '--entry', '0x2000', 'main:0x2000:' + B + '/stub.main')
    sh(sys.executable, '-I', '-B', A2I, 'kernel', '--out', old, '--entry', '0x2000', 'main:0x2000:' + B + '/stub-old.main')
    vol = os.path.join(W, 'stock.hdv')
    sh(sys.executable, '-I', '-B', A2I, 'build', '--a2minix', os.path.join(ROOT, 'build/tools/a2minix'), '--stage1', B + '/stage1.bin',
       '--stage2', B + '/stage2.bin', '--out', vol, '--kernel', kern, '--old', old)
    # A2-2360: stage 2 needs A2K_MIN_BANKS (4) aux banks for this kernel (since A2-1108).
    S = Session('tonbd', server_args=('--blockdev', vol), sim_args=('--until', 'STUB RUNNING'), banks=4)
    S.wait_ready()
    rc, out, err = S.ctl('load', NBD, '0x4000')
    check(rc == 0, 'a2nbd.bin (%d bytes) streamed into $4000 over UDP, read back and checked' % os.path.getsize(NBD), [err])
    rc, out, err = S.ctl('chainboot', '--addr', '0x4000')
    check(rc == 0, 'chainboot --addr 0x4000 accepted')
    R = S.close(wait=120, let_it_stop=True)
    check('MAUX STUB RUNNING' in R.text, 'a2nbd ran from there, found the server\'s block device and a2boot loaded its kernel over the network: the kernel ran', R.screen)
    blks = re.findall(r'BLKGET (\d+) x 1', R.log)
    check(len(blks) > 40 and blks[0] == '0', 'the server was asked for block 0 and then %d more blocks' % (len(blks) - 1))
    check(R.log.count('HELLO') == 1, 'a2pxe fetched a2bench.bin once; a2nbd came from a2bench, not from the server')
else:
    check(False, 'a2nbd.bin and the a2boot products are built (build/a2pxe/a2nbd.bin, build/a2boot, build/tools/a2minix)')

if fails:
    print('check-a2bench: %d FAILED' % len(fails))
    sys.exit(1)
print('check-a2bench: PASS')
