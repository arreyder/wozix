#!/usr/bin/env python3
"""A2-938: a2nbd.bin, the block-device payload, booted by a2pxe.po and served by tools/a2pxed.py.

usage: check-a2nbd.py SIM WORKDIR A2PXE_PO ROOT

SIM is os/maux/a2boot/test/sim.c built. Every case boots a copy of a2pxe.po from a SmartPort
card in slot 5 (the A2Pico's place), in a 256 KB //e (4 aux banks, A2K_MIN_BANKS) unless a case says otherwise, with a W5100
in slot 3 whose socket 0 is a real UDP socket to the real a2pxed.py (sim --net) serving a2nbd.bin
as the payload and a disk image as --blockdev: no Docker, no MAME, nothing but 127.0.0.1.

  the oracle      the same volume booted plainly (a card in slot 7, no network) is the reference:
                  after a boot over the network the memory a kernel gets ($2000-$4FFF, and the
                  aux bank of a Phase-A kernel) is byte for byte the same, the blocks the server
                  was asked for are block 0 and then, in order, exactly those the card was asked
                  for, and the slot-5 card was not read once after a2pxe's own loader (16 blocks)
  the boot        a2boot's stage 2 told that the SmartPort is a2nbd's (BI_SP_ENTRY and BI_BLK_ENTRY
                  in the boot-info block), root found on it, the kernel chosen from a2boot's menu
                  and loaded; a stock machine (one aux bank, main-only kernel) and 64 banks; the
                  old kernel by key; Return to go on at once
  the test        key T: 16 blocks in a row and 13 at pseudo-random places against an image of 300
                  blocks and one of 100,000 (past 16 bits), the SmartPort entry (ReadBlock,
                  Status, the error codes) and the ProDOS entry called as another program would,
                  the server's range errors; what it read is compared with the image
  faults          a lost, corrupted, duplicated, misaddressed answer, a lost request, at the size
                  query, block 0, a stage 2 sector, the kernel's first block and a late one
  the way out     ESC, M, B, at the countdown and while it waits; a server that has no block
                  device, that does not answer, whose image is not an a2boot volume (no S2@, 0 or
                  18 sectors of stage 2, a stage 2 without its mark, sectors past the end of the
                  image): each says why and goes to Applesoft, never a hang
"""
import os
import re
import socket
import struct
import subprocess
import sys
import threading

# Keep child image/tool defaults deterministic when the lab shell exports A2_*.
for _env in ('A2_APPLE_IP', 'A2_GATEWAY_IP', 'A2_PXE_SERVER', 'A2_PXE_MAC'):
    os.environ.pop(_env, None)

SIM, W, PO, ROOT = sys.argv[1:5]
sys.path.insert(0, os.path.join(ROOT, 'tools'))
import a2pxed as px  # noqa: E402

B = os.path.join(ROOT, 'build/a2boot')
NBD = os.environ.get('A2NBD_BIN', os.path.join(ROOT, 'build/a2pxe/a2nbd.bin'))
MAP = os.environ.get('A2NBD_MAP', os.path.join(ROOT, 'build/a2pxe/a2nbd.map'))
fails = []
os.makedirs(W, exist_ok=True)
APPLESOFT, MONITOR = 0xE000, 0xFF69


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


def wb(name, data):
    path = os.path.join(W, name)
    with open(path, 'wb') as f:
        f.write(data)
    return path


# ---- fixtures ---------------------------------------------------------------------------------------
CARD5 = os.path.join(W, 'sp5.bin')
CARD7 = os.path.join(W, 'sp7.bin')
sh(os.path.join(ROOT, 'scripts/build-sp-card.sh'), '--softsp', '5', CARD5)
sh(os.path.join(ROOT, 'scripts/build-sp-card.sh'), '7', CARD7)
A2I = os.path.join(ROOT, 'scripts/a2boot_image.py')
A2M = os.path.join(ROOT, 'build/tools/a2minix')


def kernel(name, *segs):
    path = os.path.join(W, name)
    sh(sys.executable, '-I', '-B', A2I, 'kernel', '--out', path, '--entry', '0x2000', *segs)
    return path


def a2boot_volume(name, kern, old):
    path = os.path.join(W, name)
    sh(sys.executable, '-I', '-B', A2I, 'build', '--a2minix', A2M, '--stage1', B + '/stage1.bin',
       '--stage2', B + '/stage2.bin', '--out', path, '--kernel', kern, '--old', old)
    return path


STOCK = a2boot_volume('stock.hdv', kernel('k.a2k', 'main:0x2000:' + B + '/stub.main'),
                      kernel('ko.a2k', 'main:0x2000:' + B + '/stub-old.main'))
PHASEA = os.path.join(ROOT, 'build/disks/a2boot-phase-a.hdv')
STUB = rb(B + '/stub.main')


def stage2_blocks(vol):
    """The runs of 512-byte blocks stage 2 is in, from block 0's S2@ table."""
    b0 = rb(vol)[:512]
    at = b0.find(b'S2@') + 3
    return [(int.from_bytes(b0[at + 4 * i:at + 4 * i + 3], 'little'), b0[at + 4 * i + 3]) for i in range(3)], at


# ---- running ---------------------------------------------------------------------------------------------
class Run:
    pass


def start_server(payload, *args):
    p = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'),
                          '--bind', '127.0.0.1', '--port', '0', *(['--payload', payload] if payload else []),
                          '-v', *args], stdout=subprocess.PIPE, text=True, bufsize=1)
    m = re.search(r':(\d+),', p.stdout.readline())
    return p, int(m[1])


def stop_server(p):
    p.terminate()
    log = p.stdout.read()
    p.wait(timeout=5)
    p.stdout.close()
    return log


def sim(args, timeout=900):
    r = subprocess.run([SIM, *args], capture_output=True, timeout=timeout)
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-300:])
    return r.stdout.decode('latin-1')


def parse(out, r):
    r.screen = [l.rstrip() for l in re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)]
    r.text = '\n'.join(r.screen)
    r.state = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    r.pc = int(r.state['pc'], 16)
    r.cycles = int(r.state['cycles'])
    r.card_reads = int(r.state['spr'])
    n = re.search(r'(?m)^NET (.*)$', out)
    r.net = dict(re.findall(r'(\w+)=(\S+)', n[1])) if n else {}


def boot(dev, payload=NBD, server=(), sim_args=(), banks=4, until=None, halt=None, maxc=2000000000,
         dump=None, bank=None, port=None, with_dev=True, blocks=False, w5100='3'):
    """a2pxe.po in slot 5, a2pxed serving PAYLOAD and DEV."""
    r = Run()
    sector = os.path.join(W, 'a2pxe.sector')
    wb('a2pxe.sector', rb(PO)[:512])
    srv = None
    if port is None:
        srv, port = start_server(payload, *(('--blockdev', dev) if with_dev else ()), *server)
    args = [sector, CARD5, PO, '--slot', '5', '--banks', str(banks), '--w5100', w5100, '--net', str(port),
            '--net-wait', '2000']
    if until:
        args += ['--until', until]
    if halt is not None:
        args += ['--halt', '0x%X' % halt]
    r.dump = dump and os.path.join(W, dump)
    if dump:
        args += ['--dump', r.dump]
    if bank is not None:
        r.bankfile = os.path.join(W, 'bank.dump')
        args += ['--bank', str(bank), r.bankfile]
    args += ['--max', str(maxc), *sim_args]
    out = sim(args)
    r.log = stop_server(srv) if srv else ''
    parse(out, r)
    r.mem = rb(r.dump) if dump else None
    r.aux = rb(r.bankfile) if bank is not None else None
    r.blks = [int(x) for x in re.findall(r'BLKGET (\d+) x 1', r.log)]
    return r


def plain(vol, banks=4, until='STUB RUNNING', bank=None, maxc=700000000):
    """The same volume, booted the plain way: a card in slot 7, nothing on the network."""
    r = Run()
    copy = os.path.join(W, 'plain.hdv')
    wb('plain.hdv', rb(vol))
    wb('plain.sector', rb(vol)[:512])
    log = os.path.join(W, 'plain.blocks')
    args = [os.path.join(W, 'plain.sector'), CARD7, copy, '--banks', str(banks), '--until', until,
            '--dump', os.path.join(W, 'plain.dump'), '--blocks', log, '--max', str(maxc)]
    if bank is not None:
        args += ['--bank', str(bank), os.path.join(W, 'plain.bank')]
    parse(sim(args), r)
    r.mem = rb(os.path.join(W, 'plain.dump'))
    r.aux = rb(os.path.join(W, 'plain.bank')) if bank is not None else None
    r.blks = [int(l.split()[1]) for l in open(log).read().splitlines() if l.startswith('r ')]
    return r


def ends(b, pc, what):
    check(b.pc == pc, '%s: ended at $%04X (%s): $%04X' % (what, pc, 'Applesoft' if pc == APPLESOFT else 'the Monitor', b.pc),
          b.screen)


def same_kernel_memory(net, ref, what, aux=False):
    check(net.mem[0x2000:0x5000] == ref.mem[0x2000:0x5000], '%s: main memory $2000-$4FFF is the plain boot\'s, byte for byte' % what)
    if aux:
        check(net.aux[0x4000:0x4800] == ref.aux[0x4000:0x4800], '%s: aux bank 1 $4000-$47FF is the plain boot\'s' % what)


# ---- the payload -----------------------------------------------------------------------------------------
print('the payload')
nbd = rb(NBD)
sym = {}
for line in open(MAP):
    f = line.split()
    if len(f) == 5 and f[4] in ('nbd_start', 'nbd_sp', 'nbd_pd', 'sp_shim', 'pd_shim'):
        sym[f[4]] = int(f[0], 16)
check(sym.get('nbd_start') == 0x4000 and sym.get('nbd_sp') == 0x4003 and sym.get('nbd_pd') == 0x4006,
      'the entries are at $4000, $4003 (SmartPort) and $4006 (ProDOS): %s' % {k: hex(v) for k, v in sym.items()})
check(nbd[0] == nbd[3] == nbd[6] == 0x4C, 'each is a JMP')
check(len(nbd) <= px.LOAD_MAX - 0x4000, 'it fits the window: %d bytes at $4000' % len(nbd))

# ---- a stock machine, a main-only kernel -----------------------------------------------------------------
# A2-2360: since A2-1108 stage 2 needs A2K_MIN_BANKS (4) for a non-wozix128 kernel, so the
# main-only kernel boots at that floor; one aux bank must be refused, over the network too.
print('boot over the network: one aux bank is refused (A2K_MIN_BANKS)')
one = boot(STOCK, banks=1, until='4 banks')
check('loading /boot/maux... 4 banks' in one.text and 'MAUX STUB RUNNING' not in one.text,
      'a 128 KB //e: stage 2 says the kernel needs 4 banks', one.screen)
print('boot over the network: a 256 KB //e (four aux banks, the floor)')
ref = plain(STOCK)
net = boot(STOCK, until='STUB RUNNING', dump='net.dump')
check('MAUX STUB RUNNING' in net.text, 'the kernel ran')
st2 = boot(STOCK, until='loading /boot/maux...')        # stage 2's screen, before the kernel takes it
for text in ('a2boot 1.0', '//e enhanced, 65C02, 80 col', 'RAM 256 KiB aux (4 banks), LC ok', 'memtest ok',
             'slots: 5:smartport*', 'root: minix v2, slot 5 unit 1', ' 1  /boot/maux (default)',
             ' 2  /boot/maux.old', 'loading /boot/maux...'):
    check(text in st2.text, 'stage 2 says: ' + text, st2.screen)
same_kernel_memory(net, ref, 'the stock boot')
check(net.card_reads == 16, 'the slot-5 card was read 16 times (a2pxe\'s loader), never again: %d' % net.card_reads)
check(net.blks == [0] + ref.blks, 'the server was asked for block 0, then for what the card was asked for in the plain boot: '
      '%d blocks, in the same order' % len(net.blks), ['asked: %s' % net.blks[:20], 'plain: %s' % ref.blks[:20]])
m = net.mem
check((m[0x30C] | m[0x30D] << 8, m[0x30E] | m[0x30F] << 8, m[0x30A], m[0x30B]) == (0x4003, 0x4006, 5, 1),
      'boot-info block: SmartPort entry $4003, ProDOS entry $4006, slot 5, unit 1')
runs, _ = stage2_blocks(STOCK)
want0 = [b for s, n in runs for b in range(s, s + n)]
check(net.blks[1:1 + len(want0)] == want0, 'stage 2 came from the sectors stage 1 would read: %s' % runs[0:1])
check('BLKINFO: a block client, %d blocks' % (os.path.getsize(STOCK) // 512) in net.log, 'the server saw the size query')
print('   %d cycles (%.1f s at 1.02 MHz), %d blocks over the network' % (net.cycles, net.cycles / 1.0227e6, len(net.blks)))

print('boot over the network: 64 aux banks, the Phase-A kernel (an aux segment too)')
ref = plain(PHASEA, banks=64, bank=1)
net = boot(PHASEA, banks=64, until='STUB RUNNING', dump='net.dump', bank=1)
check('MAUX STUB RUNNING' in net.text, 'the kernel ran, 64 banks', net.screen)
same_kernel_memory(net, ref, 'the Phase-A boot', aux=True)
check(net.blks == [0] + ref.blks and net.card_reads == 16, 'the blocks asked for are the plain boot\'s (%d), the card untouched' % len(net.blks))
net = boot(PHASEA, banks=64, until='STUB (old) RUNNING', sim_args=('--on', 'booting 1 in', '2'))
check('MAUX STUB (old) RUNNING' in net.text, 'key 2 at stage 2\'s menu: /boot/maux.old, over the network', net.screen)
now = boot(STOCK, banks=4, until='STUB RUNNING', sim_args=('--on', 'Booting in a second', '\\r'))
slow = boot(STOCK, banks=4, until='STUB RUNNING')
check(slow.cycles - now.cycles > 0.7 * 1022700, 'Return at the countdown boots at once: %d cycles sooner (about a second)' % (slow.cycles - now.cycles))

print('a2nbd\'s own screen')
net = boot(STOCK, until='Booting in a second')
for text in ('A2NBD 1.0  block device over the network', 'W5100    slot 3, us 192.0.2.2', 'Server   192.0.2.1:6502',
             'Image    %d blocks, %d KiB' % (os.path.getsize(STOCK) // 512, os.path.getsize(STOCK) // 1024)):
    check(text in net.text, text, net.screen)

# ---- faults ---------------------------------------------------------------------------------------------------
print('faults on the wire, at every stage of the boot')
n_chunks = (len(nbd) + 1023) // 1024
first = 2 + n_chunks                    # the datagram that answers the size query
clean = boot(STOCK, until='STUB RUNNING', dump='clean.dump')
stages = (('the size query', first), ('block 0', first + 1), ('a stage 2 sector', first + 5), ('the last stage 2 sector', first + 16),
          ('the kernel\'s first block', first + 40), ('a block late in the kernel', len(clean.blks) + first - 3))
for kind, flag, what in (('lost answer', '--net-drop-rx', 'lost_rx'), ('corrupted answer', '--net-corrupt-rx', 'corrupted'),
                         ('answer from the wrong address', '--net-spoof-rx', 'spoofed'),
                         ('answer from the wrong port', '--net-spoof-port-rx', 'spoofed'), ('duplicated answer', '--net-dup-rx', 'dups')):
    for stage, n in stages:
        b = boot(STOCK, until='STUB RUNNING', dump='f.dump', sim_args=(flag, str(n)))
        good = 'MAUX STUB RUNNING' in b.text and b.mem[0x2000:0x5000] == clean.mem[0x2000:0x5000]
        extra = int(b.net['tx']) - int(clean.net['tx'])
        ok = good and b.net[what] == '1' and (extra == 0 if what == 'dups' else extra >= 1)
        check(ok, '%s at %s: the kernel is right (%s), %d more requests sent' % (kind, stage, 'ok' if good else 'WRONG', extra),
              b.screen if not ok else ())
for stage, n in (('block 0', first + 1), ('a stage 2 sector', first + 5), ('the kernel', first + 40)):
    # a request lost on the way out is asked again
    b = boot(STOCK, until='STUB RUNNING', dump='f.dump', sim_args=('--net-drop-tx', str(n)))
    check('MAUX STUB RUNNING' in b.text and b.mem[0x2000:0x5000] == clean.mem[0x2000:0x5000] and b.net['lost_tx'] == '1',
          'a request lost on the way out (%s): asked again, the kernel is right' % stage, b.screen)
# a key typed while a read is being asked again is not the shim's: it does not read the keyboard
# inside a call from stage 2 (a2boot may want it); the answer that was lost is asked for again
b = boot(STOCK, until='STUB RUNNING', dump='f.dump',
         sim_args=('--net-drop-rx', str(first + 40), '--on', 'loading /boot/maux...', 'M', '--on', 'loading /boot/maux...', 'B'))
check('MAUX STUB RUNNING' in b.text and b.mem[0x2000:0x5000] == clean.mem[0x2000:0x5000] and b.net['lost_rx'] == '1',
      'M and B typed while stage 2 reads (and one answer is lost): not taken by the shim, the kernel runs')
b = boot(STOCK, until='STUB RUNNING', dump='f.dump', sim_args=sum((('--net-drop-rx', str(first + 5 + i)) for i in range(7)), ()))
check('MAUX STUB RUNNING' in b.text and b.mem[0x2000:0x5000] == clean.mem[0x2000:0x5000],
      'seven answers in a row lost: the eighth try gets through')
b = boot(STOCK, until='Applesoft in a moment', sim_args=sum((('--net-drop-rx', str(first + 5 + i)) for i in range(8)), ()))
check('a stage 2 sector could not be read' in b.text, 'eight lost in a row while a2nbd loads stage 2: it says so', b.screen)
b = boot(STOCK, halt=APPLESOFT, sim_args=sum((('--net-drop-rx', str(first + 5 + i)) for i in range(8)), ()))
ends(b, APPLESOFT, 'eight lost in a row while a2nbd loads stage 2')
b = boot(STOCK, until='read error', sim_args=sum((('--net-drop-rx', str(first + 40 + i)) for i in range(8)), ()))
check('read error' in b.text, 'eight lost in a row inside stage 2\'s read: the shim answers I/O error ($27), stage 2 says "read error"', b.screen)

# ---- the self-test (key T), against an image with known contents --------------------------------------------------
print('the self-test: sequential and pseudo-random reads, both entries, range errors')


def block(k):
    return bytes((k * 131 + i * 7 + 5) & 255 for i in range(512))


def rnd_blocks(n):
    out, x = [], 0xACE1
    for _ in range(13):
        x ^= (x << 7) & 0xFFFF
        x ^= x >> 9
        x ^= (x << 8) & 0xFFFF
        b = x
        while n <= 0xFFFF and b >= n:
            b -= n
        out.append(b)
    return out


def image(name, n, written):
    path = os.path.join(W, name)
    with open(path, 'wb') as f:
        f.truncate(n * 512)
        for k in sorted(set(written)):
            f.seek(k * 512)
            f.write(block(k))
    return path


for n in (300, 100000):
    r = rnd_blocks(n)
    img = image('t%d.img' % n, n, list(range(16)) + r + [5, 11, n - 1])
    t = boot(img, until='A2NBD TEST PASS', dump='t.dump', maxc=400000000, sim_args=('--on', 'Booting in a second', 'T'))
    check('A2NBD TEST PASS' in t.text, 'an image of %d blocks: the self-test passes' % n, t.screen)
    oks = [l for l in t.screen if l.startswith('ok ')]
    check(len(oks) == 11 and not any(l.startswith('FAIL') for l in t.screen), '    all 11 checks ok on the screen (%d)' % len(oks))
    m = t.mem
    check(all(m[0x8000 + 512 * i:0x8000 + 512 * (i + 1)] == block(i) for i in range(16)),
          '    blocks 0-15 at $8000 are the image\'s, byte for byte (8,192 bytes)')
    check(all(m[0xA000 + 512 * i:0xA000 + 512 * (i + 1)] == block(b) for i, b in enumerate(r)),
          '    the 13 pseudo-random blocks %s at $A000 are the image\'s' % r[:4] + '...')
    check(m[0xBE00:0xC000] == block(5) or m[0xBE00:0xC000] == block(11), '    the SmartPort-entry block (5) and ProDOS-entry block (11) landed')
t = boot(img, until='A2NBD TEST PASS', dump='t.dump', maxc=400000000, sim_args=('--on', 'Booting in a second', 'T', '--net-drop-rx', str(first + 3),
                                                                                '--net-corrupt-rx', str(first + 20), '--net-dup-rx', str(first + 8)))
check('A2NBD TEST PASS' in t.text and all(t.mem[0x8000 + 512 * i:0x8000 + 512 * (i + 1)] == block(i) for i in range(16)),
      'the self-test with a lost, a corrupted and a duplicated answer: passes, same bytes')
check('BLKERR: BLKGET 100000 x 1 refused: block 100000..100000 is past the end (100000 blocks)' in t.log and
      'BLKERR: BLKGET 4294967295 x 1 refused' in t.log, 'the server refused the blocks past the end, and said so in its log')

# ---- the way out ---------------------------------------------------------------------------------------------------
print('the way out')
for what, key, pc in (('ESC', '\\e', MONITOR), ('M', 'M', MONITOR), ('m', 'm', MONITOR), ('B', 'B', APPLESOFT), ('b', 'b', APPLESOFT)):
    b = boot(STOCK, halt=pc, sim_args=('--on', 'Booting in a second', key))
    ends(b, pc, '%s at the countdown' % what)
    check(b.cycles < 6e6 and b.state['rebooted'] == '0', '    at once (%d cycles)' % b.cycles)
b = boot(STOCK, with_dev=False, until='Applesoft in a moment', maxc=100000000)
check('the server has no block device' in b.text, 'a server with no block device: says so', b.screen)
b = boot(STOCK, with_dev=False, halt=APPLESOFT)
ends(b, APPLESOFT, 'no block device')


class Silent(threading.Thread):
    """Serves the payload, then answers nothing: a server that went away."""

    def __init__(self, answer=(px.HELLO, px.GET), blockdev=None):
        super().__init__(daemon=True)
        self.answer = answer
        self.srv = px.Server({'': NBD}, load=0x4000, blockdev=blockdev)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.stop = False
        self.asked = []

    def run(self):
        while not self.stop:
            try:
                d, a = self.sock.recvfrom(4096)
            except socket.timeout:
                continue
            try:
                t = px.parse(d)[0]
            except px.PacketError:
                continue
            self.asked.append(t)
            if t in self.answer:
                for reply in self.srv.handle(d, a):
                    self.sock.sendto(reply, a)


s = Silent()
s.start()
b = boot(STOCK, port=s.port, halt=APPLESOFT, sim_args=('--net-wait', '20'))
s.stop = True
s.join()
ends(b, APPLESOFT, 'a server that goes away after the payload')
check(s.asked.count(px.BLKINFO) == 20 and 15e6 < b.cycles < 30e6,
      '    asked for the size 20 times (half a second apart), then 5 s: %d cycles' % b.cycles)
s = Silent()
s.start()
b = boot(STOCK, port=s.port, halt=MONITOR, sim_args=('--net-wait', '20', '--on', 'asking the server for the size', '\\e'))
s.stop = True
s.join()
ends(b, MONITOR, 'ESC while it waits for the size')

s = Silent(answer=(px.HELLO, px.GET, px.BLKINFO), blockdev=STOCK)
s.start()
b = boot(STOCK, port=s.port, halt=MONITOR, sim_args=('--net-wait', '20', '--on', 'reading blocks', '\\e'))
s.stop = True
s.join()
ends(b, MONITOR, 'ESC while it waits for block 0')
s = Silent(answer=(px.HELLO, px.GET, px.BLKINFO), blockdev=STOCK)
s.start()
b = boot(STOCK, port=s.port, until='Applesoft in a moment', sim_args=('--net-wait', '20'))
check('block 0 could not be read' in b.text and s.asked.count(px.BLKGET) == 8, 'block 0 never answered: 8 asks, then it says so (%d)' % s.asked.count(px.BLKGET), b.screen)
s.stop = True
s.join()

class Liar(threading.Thread):
    """A server whose BLKDATA says it is another block than the one asked for (the right seq)."""

    def __init__(self, dev):
        super().__init__(daemon=True)
        self.srv = px.Server({'': NBD}, load=0x4000, blockdev=dev)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.stop = False

    def run(self):
        while not self.stop:
            try:
                d, a = self.sock.recvfrom(4096)
                t, seq, body = px.parse(d)
            except (socket.timeout, px.PacketError):
                continue
            for reply in self.srv.handle(d, a):
                rt, rs, rb_ = px.parse(reply)
                if rt == px.BLKDATA:
                    rb_ = struct.pack('<I', struct.unpack_from('<I', rb_)[0] ^ 1) + rb_[4:]
                    reply = px.build(rt, rs, rb_)
                self.sock.sendto(reply, a)


lg = Liar(STOCK)
lg.start()
b = boot(STOCK, port=lg.port, until='Applesoft in a moment', sim_args=('--net-wait', '50'))
lg.stop = True
lg.join()
check('block 0 could not be read' in b.text and 'the server said:' in b.text,
      'a server whose answer names another block than the one asked for: not taken (it is told it is an I/O error)', b.screen)

print('stage 2 in several runs of sectors (stage 1\'s table has three)')
runs, at = stage2_blocks(STOCK)
vol = rb(STOCK)
# A2-2360: stage 2 is 17 sectors now and the builder may already split it ((30, 16), (48, 1)),
# so lay all of it out contiguously in unused blocks at the end of the image and split that.
s2_data = b''.join(vol[512 * st:512 * (st + k)] for st, k in runs if k)
n2 = len(s2_data) // 512
s2 = len(vol) // 512 - 32
assert vol[512 * s2:] == bytes(len(vol) - 512 * s2), 'the last 32 blocks of the volume are not free'
vol = vol[:512 * s2] + s2_data + vol[512 * s2 + len(s2_data):]
half, third = n2 // 2, n2 // 3
for what, split in (('two runs', (half, n2 - half)), ('three runs', (third, third, n2 - 2 * third)),
                    ('one sector and the rest', (1, n2 - 1))):
    table = b''
    at_ = s2
    for k in split:
        table += struct.pack('<I', at_)[:3] + bytes([k])
        at_ += k
    table += bytes(12 - len(table))
    data = vol[:at] + table + vol[at + 12:]
    path = wb('split.img', data)
    b = boot(path, until='STUB RUNNING', dump='f.dump')
    ok = 'MAUX STUB RUNNING' in b.text and b.mem[0x2000:0x5000] == clean.mem[0x2000:0x5000]
    check(ok, 'stage 2 in %s %s: the same kernel is loaded' % (what, split), b.screen if not ok else ())
    check(b.blks[1:1 + n2] == list(range(s2, s2 + n2)), '    and the sectors are asked for in order: %s...' % b.blks[1:4])

print('images that are not what a2nbd boots')
vol = rb(STOCK)
runs, at = stage2_blocks(STOCK)
s2 = runs[0][0]


def broken(name, data, patterns=(), **kw):
    path = wb(name, data)
    b = boot(path, until=patterns[0] if patterns else None, halt=None if patterns else APPLESOFT, **kw)
    return b


for what, data, text in (
        ('no S2@ table in block 0', vol.replace(b'S2@', b'S2#', 1), 'is not an a2boot stage 1'),
        ('no stage 2 sectors', vol[:at] + bytes(12) + vol[at + 12:], 'stage 2 is not 1 to 17 sectors'),
        ('18 sectors of stage 2', vol[:at + 3] + bytes([18]) + vol[at + 4:], 'stage 2 is not 1 to 17 sectors'),
        ('a stage 2 without its mark', vol[:s2 * 512] + b'XXXX' + vol[s2 * 512 + 4:], 'is not an a2boot stage 2'),
        ('stage 2 past the end of the image', vol[:at] + struct.pack('<I', 5000)[:3] + vol[at + 3:2048 * 512], 'could not be read'),
        ('a ProDOS volume (block 0 with no S2@)', bytes([1]) + bytes(511) + vol[512:], 'is not an a2boot stage 1'),
        ('nothing but zeros', bytes(512 * 64), 'is not an a2boot stage 1')):
    b = broken('bad.img', data, ('Applesoft in a moment',))
    check(text in b.text, '%s: "%s"' % (what, text), b.screen)
    b = broken('bad.img', data)
    ends(b, APPLESOFT, what)
b = broken('bad.img', vol[:at] + struct.pack('<I', 5000)[:3] + vol[at + 3:2048 * 512], ('Applesoft in a moment',))
check('the server said: block' in b.text, 'a sector past the end: the server\'s own words are shown', b.screen)

if fails:
    print('check-a2nbd: %d FAILED' % len(fails))
    sys.exit(1)
print('check-a2nbd: PASS')
