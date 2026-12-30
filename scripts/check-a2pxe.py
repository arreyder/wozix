#!/usr/bin/env python3
"""A2-935: a2pxe.po booted in the CPU harness, a2pxed.py serving it, end to end.

usage: check-a2pxe.py SIM WORKDIR A2PXE_PO ROOT

SIM is os/maux/a2boot/test/sim.c built. Each case boots a copy of the volume from a
SmartPort card in slot 5 (the A2Pico's place on the bench; scripts/build-sp-card.sh --softsp 5)
in a stock 128 KB //e (--banks 1: the 64 KB of aux memory the 80-column card has, no
RamWorks), with a W5100 behind four registers in slot 3 (sim --w5100 3) whose socket 0 is a
UDP socket to the real tools/a2pxed.py on the host's loopback (sim --net). The sim waits for
the server's answers, so nothing depends on timing; faults are injected by count
(--net-drop-rx and friends).

  the boot        cold boot to the payload: the screen, the W5100's registers (MAC, IP, mask,
                  gateway, socket 0), the payload in memory byte for byte, the boot-info
                  block and the netboot block it is left, X = the boot slot; stage 1 reads
                  the loader from where the volume's patch table says
  the transfer    payloads of 1 byte to the whole load window (the loader owns $0800-$2FFF);
                  chunks of every size around 1024; a bound on the cycles (the CRC loops)
  faults          a lost answer (manifest, first, middle and last chunk), a lost request, a
                  corrupted answer, an answer from the wrong address; the retry count on the
                  screen; payload still right
  the way out     no W5100; the wrong slot; a server that never answers; one that says no; one
                  whose manifest the loader will not run (six ways); a payload whose CRC-32 is
                  not the manifest's; ESC, M, B at the right moments: where it ends up ($E000
                  Applesoft, $FF69 the Monitor), never in the payload
  configuration   the image builder's network, slot and port options reach the registers
  other machines  slot 7; no aux memory (40 columns)
"""
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import zlib

# Keep a2pxe_image.py defaults deterministic when the lab shell exports A2_*.
for _env in ('A2_APPLE_IP', 'A2_GATEWAY_IP', 'A2_PXE_SERVER', 'A2_PXE_MAC'):
    os.environ.pop(_env, None)

SIM, W, PO, ROOT = sys.argv[1:5]
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2pxed as px  # noqa: E402

CC = os.path.join(ROOT, 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang')
fails = []
os.makedirs(W, exist_ok=True)
APPLESOFT, MONITOR = 0xE000, 0xFF69
DONE5, DONE7 = 'SLOT 5!!', 'SLOT 7!!'      # the end of the test payload's message
DEFAULT_MAC = '02:a2:00:00:00:01'          # lowercase literal; scrub-safe, guest prints uppercase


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


def pad(code, size, seed=935):
    """CODE followed by pseudo-random bytes up to SIZE."""
    out, x = bytearray(code), seed
    while len(out) < size:
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        out.append((x >> 16) & 255)
    return bytes(out[:size])


# ---- fixtures: the test payload, the cards, volumes -------------------------------------------
def build_payload(origin=0x4000):
    """The test payload linked to run at ORIGIN."""
    out = os.path.join(W, 'payload-%04x.bin' % origin)
    d = os.path.join(ROOT, 'os/maux/a2pxe/test')
    ld = os.path.join(W, 'payload-%04x.ld' % origin)
    with open(d + '/payload.ld') as f, open(ld, 'w') as g:
        g.write(f.read().replace('0x4000', '0x%X' % origin))
    sh(CC, '-mcpu=mos6502', '-Oz', '-ffreestanding', '-nostdlib', '-T', ld,
       '-o', out, d + '/payload.S', d + '/payload.c')
    return open(out, 'rb').read()


CODE = build_payload()
CARD5 = os.path.join(W, 'sp5.bin')
CARD7 = os.path.join(W, 'sp7.bin')
sh(os.path.join(ROOT, 'scripts/build-sp-card.sh'), '--softsp', '5', CARD5)
sh(os.path.join(ROOT, 'scripts/build-sp-card.sh'), '7', CARD7)


def volume(name, *opts):
    path = os.path.join(W, name)
    sh(sys.executable, '-I', '-B', os.path.join(ROOT, 'scripts/a2pxe_image.py'),
       '--stage1', os.path.join(ROOT, 'build/a2boot/stage1.bin'),
       '--loader', os.environ.get('A2PXE_LOADER', os.path.join(ROOT, 'build/a2pxe/a2pxe.bin')),
       '--out', path, *opts)
    return path


def write(name, data):
    path = os.path.join(W, name)
    with open(path, 'wb') as f:
        f.write(data)
    return path


# ---- running one boot ----------------------------------------------------------------------------
class Boot:
    pass


def start_server(payload, *args):
    p = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'),
                          '--bind', '127.0.0.1', '--port', '0', '--payload', payload, '-v', *args],
                         stdout=subprocess.PIPE, text=True, bufsize=1)
    m = re.search(r':(\d+),', p.stdout.readline())
    return p, int(m[1])


def stop_server(p):
    p.terminate()
    log = p.stdout.read()
    p.wait(timeout=5)
    p.stdout.close()
    return log


def boot(image=PO, payload=None, card=CARD5, slot=5, server=(), sim=(), net=True, w5100='3',
         until=None, halt=None, maxc=1500000000, dump=False, port=None):
    """Boot IMAGE from the card in SLOT; the screen, the sim's lines, the server's log."""
    b = Boot()
    boot_sector = os.path.join(W, 'boot.sector')
    with open(image, 'rb') as f, open(boot_sector, 'wb') as g:
        g.write(f.read(512))
    srv = None
    args = [SIM, boot_sector, card, image, '--slot', str(slot), '--banks', '1']
    if w5100:
        args += ['--w5100', w5100]
    if net:
        if port is None:
            srv, port = start_server(payload, *server)
        args += ['--net', str(port), '--net-wait', '2000']
    if until:
        args += ['--until', until]
    if halt is not None:
        args += ['--halt', '0x%X' % halt]
    b.dump = os.path.join(W, 'mem.dump')
    if dump:
        args += ['--dump', b.dump]
    args += ['--max', str(maxc), *sim]
    r = subprocess.run(args, capture_output=True, timeout=600)
    b.log = stop_server(srv) if srv else ''
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-300:])
    b.screen = [l.rstrip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]
    b.text = '\n'.join(b.screen)
    b.state = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    b.pc = int(b.state['pc'], 16)
    b.cycles = int(b.state['cycles'])
    n = re.search(r'(?m)^NET (.*)$', out)
    b.net = dict(re.findall(r'(\w+)=(\S+)', n[1])) if n else {}
    b.mem = open(b.dump, 'rb').read() if dump else None
    b.hellos = len(re.findall(r'HELLO', b.log))
    return b


def ran(b, what, payload=None, load=0x4000, slot=5):
    """The payload was entered: its message is on the screen, its bytes are in memory."""
    ok = ('PAYLOAD RAN, BOOT SLOT %d!!' % slot) in b.text
    check(ok, '%s: the payload ran (%s)' % (what, 'its message is on the screen' if ok else b.text[-200:]),
          b.screen if not ok else ())
    if payload is not None and b.mem is not None:
        check(b.mem[load:load + len(payload)] == payload,
              '%s: its %d bytes are at $%04X, byte for byte' % (what, len(payload), load))


def ends(b, pc, what):
    check(b.pc == pc, '%s: ended at $%04X (%s): $%04X' % (
        what, pc, 'Applesoft' if pc == APPLESOFT else 'the Monitor', b.pc), b.screen)


# ---- the cases -------------------------------------------------------------------------------------
print('the volume')
out = sh(sys.executable, '-I', '-B', os.path.join(ROOT, 'scripts/a2pxe_image.py'), '--check', PO)
check('volume A2PXE, file A2PXE' in out and ('W5100 slot 3, 192.0.2.2 mask 255.255.255.0 gw 192.0.2.1, '
      'server 192.0.2.1 port 6502 (we send from 6503), MAC %s' % DEFAULT_MAC.upper()) in out,
      'a2pxe_image.py --check reads it back: ' + out.splitlines()[1].strip())
check(os.path.getsize(PO) == 143360, 'the volume is 143,360 bytes (280 blocks)')
# A2-2316: cp2 is an optional cross-check (absent from the CI image).
cp2 = (subprocess.run(['cp2', 'list', PO], capture_output=True, text=True)
       if shutil.which('cp2') else None)
if cp2 is None:
    print('  cp2 not on PATH: CiderPress II cross-check SKIP')
elif cp2.returncode == 0:
    check('A2PXE' in cp2.stdout, 'CiderPress II lists it as a ProDOS volume: ' + cp2.stdout.split()[0])

print('cold boot, stock 128 KB //e, slot 5 SmartPort, W5100 in slot 3')
b = boot(payload=write('hello.bin', CODE), until=DONE5, dump=True)
ran(b, 'boot', CODE)
for text in ('A2PXE 1.0  network boot', 'Boot     slot 5 SmartPort unit 1',
             'W5100    slot 3 Uthernet II RTR=07D0 RCR=08 MAC %s' % DEFAULT_MAC.upper(),
             'Network  192.0.2.2 mask 255.255.255.0 gw 192.0.2.1', 'Server   192.0.2.1:6502',
             'Payload  %d bytes at $4000, entry $4000, CRC-32 ' % len(CODE),
             'Transfer [' + '#' * 50 + '] 1/1 chunks', 'running the payload'):
    check(text in b.text, 'screen: ' + text, b.screen)
check(b.state['cols'] == '80' and b.state['80store'] == '1', 'the screen is 80 columns (80STORE on)')
n = b.net
check((n['mac'], n['ip'], n['mask'], n['gw']) == (DEFAULT_MAC.upper(), '192.0.2.2', '255.255.255.0', '192.0.2.1'),
      'W5100 common registers: MAC %s IP %s mask %s gateway %s' % (n['mac'], n['ip'], n['mask'], n['gw']))
check((n['dip'], n['dport'], n['sport'], n['s0mr'], n['sr'], n['rmsr'], n['tmsr']) ==
      ('192.0.2.1', '6502', '6503', '02', '22', '55', '55'),
      'socket 0: UDP (MR 02, SR 22) 6503 -> 192.0.2.1:6502, 2 KB buffers (RMSR/TMSR 55)')
check((n['tx'], n['rx']) == ('3', '2'), 'datagrams: HELLO, GET 0 and DONE out, MANIFEST and DATA in: tx=%s rx=%s' % (n['tx'], n['rx']))
check('DONE status 0, client CRC-32 %08x matches' % px.crc32(CODE) in b.log, 'the server was told it was done, with the right CRC-32')
m = b.mem
check(m[0x200] == 0x50 and m[0x201] == 0xA5 and m[0x202] == 0x5A, 'the payload got X = $50 (slot 5 * 16) and left its marks')
check(m[0x300:0x304] == b'A2BI' and m[0x30A] == 5 and m[0x30B] == 1 and m[0x313] == 80,
      'boot-info block: A2BI, slot 5, unit 1, 80 columns')
info = m[0x380:0x380 + 39]
check(info[:4] == b'A2PX' and info[4] == 3 and info[5:9] == bytes([192, 0, 2, 2]) and info[9:13] == bytes([255, 255, 255, 0])
      and info[13:17] == bytes([192, 0, 2, 1]) and info[17:21] == bytes([192, 0, 2, 1])
      and info[21:27] == bytes.fromhex(DEFAULT_MAC.replace(':', '')) and struct.unpack_from('<HHII', info, 27) ==
      (0x4000, 0x4000, len(CODE), px.crc32(CODE)),
      'netboot block at $0380: slot, IP, mask, gateway, server, MAC, load, entry, length, CRC-32')
check(m[0x4000 - 16:0x4000] == bytes(16) and m[0x4000 + len(CODE):0x4000 + len(CODE) + 16] == bytes(16),
      'nothing written just below or above the payload')

# the CRC tables crt.S builds (crc_init, in assembly) are the standard ones; their places come
# from the link map
def table16(i):
    c = i << 8
    for _ in range(8):
        c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c


def symbol(name):
    with open(os.environ.get('A2PXE_MAP', os.path.join(ROOT, 'build/a2pxe/a2pxe.map'))) as f:
        for line in f:
            f_ = line.split()
            if len(f_) == 5 and f_[4] == name:
                return int(f_[0], 16)
    raise SystemExit('no symbol ' + name)


t32 = []
for i in range(256):
    c = i
    for _ in range(8):
        c = (c >> 1) ^ 0xEDB88320 if c & 1 else c >> 1
    t32.append(c)
check(symbol('crc32_tab') == 0x0800 and all(m[0x800 + 256 * k + i] == (t32[i] >> 8 * k) & 255
                                          for k in range(4) for i in range(256)),
      'CRC-32 table at $0800 (crc_init, in assembly) is the standard one, byte-sliced, all 1,024 bytes')
hi, lo = symbol('crc16_hi'), symbol('crc16_lo')
check(all(m[hi + i] == table16(i) >> 8 and m[lo + i] == table16(i) & 255 for i in range(256)),
      'CRC-16 tables at $%04X and $%04X are the standard ones, all 512 bytes' % (hi, lo))

print('payload sizes and chunking')
for size in (1, 100, 1023, 1024, 1025, 2048, 2049, 5000):
    data = pad(CODE, size) if size >= len(CODE) else CODE[:size]
    b = boot(payload=write('p%d.bin' % size, data), until='running the payload', dump=True)
    nch = (size + 1023) // 1024
    check(b.mem[0x4000:0x4000 + size] == data and b.net['tx'] == str(nch + 2) and 'chunks' in b.text,
          '%5d bytes: %d chunk(s), memory right, tx=%s' % (size, nch, b.net['tx']))
data = pad(CODE, 30000)
b = boot(payload=write('p30000.bin', data), until=DONE5, dump=True)
ran(b, '30,000 bytes', data)
check(b.cycles < 6000000, '30,000 bytes in %d cycles (%.1f s at 1.02 MHz): the CRC loops are assembly'
      % (b.cycles, b.cycles / 1.0227e6))
top = px.LOAD_MAX - px.LOAD_MIN
data = pad(build_payload(0x3000), top)
b = boot(payload=write('pfull.bin', data), server=('--load-addr', '0x3000', '--entry-addr', '0x3000'),
         until=DONE5, dump=True)
ran(b, 'the whole window (%d bytes at $3000)' % top, data, load=0x3000)
check(b.mem[0xBF00 - 16:0xBF00] == data[-16:], 'the last byte of the window is $BEFF')
data = CODE + bytes(300)
b = boot(payload=write('pentry.bin', data), server=('--entry-addr', '0x4000', '--chunk', '100'),
         until=DONE5, dump=True)
ran(b, 'chunks of 100', data)
check(b.net['tx'] == '7', '5 chunks of 100: tx=%s' % b.net['tx'])
# an entry that is not the first byte: BRKs at the load address must not run
code20 = build_payload(0x4020)
b = boot(payload=write('pshift.bin', bytes(0x20) + code20), server=('--entry-addr', '0x4020'),
         until=DONE5, dump=True)
ran(b, 'entry $4020, with BRKs at the load address', bytes(0x20) + code20)

print('faults on the wire (what is lost is asked for again)')
good = write('hello5000.bin', pad(CODE, 5000))
data5 = pad(CODE, 5000)
for what, sim in (('the manifest lost', ('--net-drop-rx', '1')),
                  ('the first chunk lost', ('--net-drop-rx', '2')),
                  ('a middle chunk lost', ('--net-drop-rx', '4')),
                  ('the last chunk lost', ('--net-drop-rx', '6')),
                  ('the HELLO lost on the way out', ('--net-drop-tx', '1')),
                  ('a GET lost on the way out', ('--net-drop-tx', '3')),
                  ('the manifest corrupted', ('--net-corrupt-rx', '1')),
                  ('a chunk corrupted', ('--net-corrupt-rx', '3')),
                  ('the last chunk corrupted', ('--net-corrupt-rx', '6')),
                  ('the manifest from the wrong address', ('--net-spoof-rx', '1')),
                  ('a chunk from the wrong address', ('--net-spoof-rx', '4')),
                  ('the manifest from the wrong port', ('--net-spoof-port-rx', '1')),
                  ('a chunk from the wrong port', ('--net-spoof-port-rx', '4')),
                  ('three at once', ('--net-drop-rx', '2', '--net-corrupt-rx', '4', '--net-drop-tx', '6'))):
    b = boot(payload=good, sim=sim, until=DONE5, dump=True)
    ran(b, what, data5)
    r = re.search(r'retries (\d+)', b.text)
    check(r is not None and int(r[1]) >= 1 and int(b.net['tx']) > 7, '    asked again: retries %s, tx=%s (7 without a fault)'
          % (r and r[1], b.net['tx']))
# a datagram that arrives twice: the copy is the answer to nothing and must be thrown away. A
# chunk of 400 bytes, so two copies fit the W5100's 2 KiB buffer; the copy of chunk 1 waits
# behind the answer to GET 2 and has seq 1, not 2
for what, n in (('the manifest twice', 1), ('chunk 0 twice', 2), ('chunk 1 twice (the copy answers the next request, with the wrong seq)', 3),
                ('a middle chunk twice', 8), ('the last chunk twice', 14)):
    b = boot(payload=good, server=('--chunk', '400'), sim=('--net-dup-rx', str(n)), until=DONE5, dump=True)
    ran(b, what, data5)
    check(b.net['dups'] == '1' and b.net['tx'] == '15' and 'retries' not in b.text,
          '    the copy was thrown away, nothing asked again: dups=%s tx=%s (15 without a fault)' % (b.net['dups'], b.net['tx']))
b = boot(payload=good, sim=('--net-drop-rx', '2', '--net-drop-rx', '3', '--net-drop-rx', '4', '--net-drop-rx', '5',
                            '--net-drop-rx', '6', '--net-drop-rx', '7', '--net-drop-rx', '8'), until=DONE5, dump=True)
ran(b, 'seven answers in a row lost (the retries are the budget: 8 a chunk)', data5)
b = boot(payload=good, sim=sum((('--net-drop-rx', str(i)) for i in range(2, 10)), ()), until='Nothing to run')
check('Nothing to run' in b.text and 'PAYLOAD RAN' not in b.text, 'eight in a row lost: the budget is spent, and it gives up', b.screen)

print('the way out: no network')
nopay = write('nopay.bin', CODE)
for what, sim, w in (('no W5100 in slot 3', (), None), ('a card that remembers what is written, in slot 3', ('--echo-io', '3'), None),
                     ('a floating bus in slot 3', ('--ff-io', '3'), None),
                     ('a W5100 in slot 4, none in slot 3', ('--w5100', '4'), None)):
    args = dict(net=False, w5100=w, until='Applesoft in a moment')
    b = boot(sim=sim, **args)
    check('no W5100 there' in b.text and 'Applesoft in a moment' in b.text,
          '%s: says so, and that Applesoft is next' % what, b.screen)
    b = boot(sim=sim, halt=APPLESOFT, **dict(net=False, w5100=w))
    ends(b, APPLESOFT, what)
    check(5.0e6 < b.cycles < 6.5e6, '    after about 5 s (%d cycles), not a hang' % b.cycles)
b = boot(net=False, w5100='3', until='Applesoft in a moment')
check('Nothing to run. Applesoft in a moment' in b.text and 'W5100 could not send' in b.text,
      'the server unreachable (ARP never answered): says so', b.screen)
b = boot(net=False, w5100='3', halt=APPLESOFT)
ends(b, APPLESOFT, 'the server unreachable')

print('the way out: a server that does not answer')
b = boot(net=True, payload=nopay, port=9, w5100='3', halt=APPLESOFT, sim=('--net-wait', '20'))
ends(b, APPLESOFT, 'a silent server: 40 asks of half a second, then 5 s, then Applesoft')
check(20e6 < b.cycles < 30e6, '    taking about 25 s (%d cycles)' % b.cycles)
for what, key, pc in (('ESC', '\\e', MONITOR), ('M', 'M', MONITOR), ('lower-case m', 'm', MONITOR),
                      ('B', 'B', APPLESOFT), ('lower-case b', 'b', APPLESOFT)):
    b = boot(net=True, payload=nopay, port=9, w5100='3', halt=pc, sim=('--net-wait', '20', '--on', 'asking the server', key))
    ends(b, pc, '%s while waiting' % what)
    check(b.cycles < 3e6 and b.state['rebooted'] == '0', '    at once (%d cycles)' % b.cycles)
b = boot(net=True, payload=nopay, port=9, w5100='3', until='retries 3',
         sim=('--net-wait', '20', '--on', 'asking the server', 'R', '--on', 'retries 1', 'R',
              '--on', 'retries 2', 'R'))
check('retries 3' in b.text and b.cycles < 3e6, 'R asks again at once: retries 3 after %d cycles, not 1.5 s' % b.cycles)
b = boot(net=False, w5100='3', halt=MONITOR, sim=('--on', 'network boot', '\\e'))
ends(b, MONITOR, 'ESC with no W5100 (the 5 s wait)')

print('the way out: a server that says no, and manifests the loader will not run')
img = volume('named.po', '--name', 'nosuch')
b = boot(image=img, payload=nopay, until='server: no payload nosuch')
check('server: no payload nosuch' in b.text and b.hellos == 1, 'an unknown payload name: the server said so and the loader showed it', b.screen)
b = boot(image=img, payload=nopay, halt=APPLESOFT)
ends(b, APPLESOFT, 'an unknown payload name')
named = write('named.bin', CODE)
p, port = start_server('boot=' + named)
img2 = volume('named2.po', '--name', 'boot')
b = boot(image=img2, net=True, port=port, until=DONE5, dump=True)
ran(b, 'a named payload', CODE)
stop_server(p)


class Rogue(threading.Thread):
    """A server that sends the manifest it is given, and counts what it is asked."""

    def __init__(self, manifest_body):
        super().__init__(daemon=True)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.body, self.seen, self.stop = manifest_body, [], False

    def run(self):
        while not self.stop:
            try:
                d, a = self.sock.recvfrom(2048)
                t, s, _ = px.parse(d)
            except (socket.timeout, px.PacketError):
                continue
            self.seen.append(t)
            if t == px.HELLO:
                self.sock.sendto(px.build(px.MANIFEST, 0, self.body), a)
            elif t == px.GET:
                self.sock.sendto(px.build(px.DATA, s, bytes(1024)), a)


def manifest(chunk=1024, length=2000, load=0x4000, entry=0x4000, crc=0, version=1):
    return struct.pack('<BBHIHHI', version, 0, chunk, length, load, entry, crc)


for what, body in (('a load address below the loader ($2FFF)', manifest(load=0x2FFF, entry=0x2FFF)),
                   ('a payload running past $BEFF', manifest(length=0x9000)),
                   ('a payload ending at $BF01', manifest(length=0x7F01)),
                   ('an entry below the payload', manifest(entry=0x3FFF)),
                   ('an entry past the payload', manifest(entry=0x4000 + 2000)),
                   ('a chunk bigger than the buffer (1025)', manifest(chunk=1025)),
                   ('a chunk of 0', manifest(chunk=0)),
                   ('no bytes', manifest(length=0)),
                   ('an unknown version', manifest(version=2)),
                   ('a length with the high bits set', manifest(length=0x10002000))):
    rg = Rogue(body)
    rg.start()
    b = boot(net=True, payload=None, port=rg.port, until='manifest refused: size, load or entry', dump=True)
    rg.stop = True
    rg.join()
    check('manifest refused' in b.text and px.GET not in rg.seen and
          b.mem[0x4000:0x4040] == bytes(0x40), '%s: refused, nothing asked for, nothing written' % what, b.screen)
rg = Rogue(manifest(length=2000))
rg.start()
b = boot(net=True, payload=None, port=rg.port, halt=APPLESOFT)
rg.stop = True
rg.join()
ends(b, APPLESOFT, 'a refused manifest')

print('the way out: the payload is not the one the manifest describes')
b = boot(payload=good, server=('--bad-manifest-crc',), until='payload CRC-32 mismatch')
check('payload CRC-32 mismatch' in b.text, 'a CRC-32 that is not the payload\'s: refused', b.screen)
b = boot(payload=good, server=('--bad-manifest-crc',), halt=APPLESOFT)
ends(b, APPLESOFT, 'a wrong CRC-32')
check(b.hellos == 3 and 'PAYLOAD' not in b.text, '    asked for the whole payload 3 times (%d HELLOs), never ran it' % b.hellos)

print('configuration the builder patches')
cfg_mac = '02:a2:00:00:00:55'
img = volume('cfg.po', '--ip', '203.0.113.9', '--mask', '255.255.0.0', '--gw', '203.0.113.254',
             '--server', '203.0.113.1', '--mac', cfg_mac, '--port', '7000', '--local-port', '7001')
b = boot(image=img, payload=good, until=DONE5, dump=True)
ran(b, 'other network', data5)
n = b.net
check((n['mac'], n['ip'], n['mask'], n['gw'], n['dip'], n['dport'], n['sport']) ==
      (cfg_mac.upper(), '203.0.113.9', '255.255.0.0', '203.0.113.254', '203.0.113.1', '7000', '7001'),
      'registers: %s %s/%s via %s -> %s:%s from %s' % (n['mac'], n['ip'], n['mask'], n['gw'], n['dip'], n['dport'], n['sport']))
check('Network  203.0.113.9 mask 255.255.0.0 gw 203.0.113.254' in b.text and 'Server   203.0.113.1:7000' in b.text, 'and the screen says so', b.screen)
img = volume('slot4.po', '--w5100-slot', '4')
b = boot(image=img, payload=good, w5100='4', until=DONE5, dump=True)
ran(b, 'the Uthernet II in slot 4', data5)
check('W5100    slot 4' in b.text and b.mem[0x384] == 4, 'W5100 slot 4 on the screen and in the netboot block')
b = boot(image=img, payload=good, w5100='3', until='Applesoft in a moment')
check('no W5100 there' in b.text, 'the image for slot 4 does not use a W5100 in slot 3')

print('other machines')
b = boot(payload=write('hello.bin', CODE), card=CARD7, slot=7, until=DONE7, dump=True)
ran(b, 'boot from slot 7', CODE, slot=7)
check('Boot     slot 7 SmartPort unit 1' in b.text and b.mem[0x200] == 0x70, 'the loader says slot 7, and the payload got X = $70')
boot_sector = os.path.join(W, 'boot.sector')
p, port = start_server(good)
with open(PO, 'rb') as f, open(boot_sector, 'wb') as g:
    g.write(f.read(512))
r = subprocess.run([SIM, boot_sector, CARD5, PO, '--slot', '5', '--banks', '0', '--w5100', '3', '--net', str(port),
                    '--until', 'running the payload', '--dump', os.path.join(W, 'noaux.dump'), '--max', '900000000'],
                   capture_output=True)
stop_server(p)
out = r.stdout.decode('latin-1')
st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
mem = open(os.path.join(W, 'noaux.dump'), 'rb').read()
check(st['cols'] == '40' and mem[0x4000:0x4000 + 5000] == data5 and mem[0x313] == 40,
      'no aux memory: 40-column screen, and it still boots (BI_COLS %d)' % mem[0x313])

if fails:
    print('check-a2pxe: %d FAILED' % len(fails))
    sys.exit(1)
print('check-a2pxe: PASS')
