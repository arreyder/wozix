#!/usr/bin/env python3
"""A2-958: a2flash end to end with the real tools.

usage: check-a2flash.py SIM WORKDIR A2PXE_PO ROOT

As check-a2bench.py: a2pxe.po boots from a SmartPort card in slot 5 of a 128 KB //e in the CPU
harness and fetches a2bench.bin from tools/a2pxed.py over the modelled W5100's socket 0. Then
tools/a2flash.py --launch loads a2flash.bin through a2bench and writes an image to the card's
unit 2 over socket 1 (--net1). Nothing but 127.0.0.1: no hardware, no MAME, no Docker."""
import os
import re
import subprocess
import sys
import time

SIM, W, PO, ROOT = sys.argv[1:5]
CTL = os.path.join(ROOT, 'tools/a2benchctl.py')
FLASH = os.path.join(ROOT, 'tools/a2flash.py')
BENCH = os.path.join(ROOT, 'build/a2pxe/a2bench.bin')
PAYLOAD = os.path.join(ROOT, 'build/a2flash/a2flash.bin')
os.makedirs(W, exist_ok=True)


def run(*args, timeout=300):
    r = subprocess.run([sys.executable, '-I', '-B', *args], capture_output=True, text=True, timeout=timeout)
    return r.returncode, r.stdout, r.stderr


def rb(path):
    with open(path, 'rb') as f:
        return f.read()


card = os.path.join(W, 'sp5b.bin')
subprocess.run([os.path.join(ROOT, 'scripts/build-sp-card.sh'), '--softsp', '--boot', '5', card], check=True,
               capture_output=True)
sector = os.path.join(W, 'a2pxe.sector')
with open(sector, 'wb') as f:
    f.write(rb(PO)[:512])
unit2, after = os.path.join(W, 'unit2.po'), os.path.join(W, 'unit2.after')
with open(unit2, 'wb') as f:
    f.write(b'\xE5' * (1600 * 512))
image = os.path.join(W, 'image.po')
payload = bytes((i * 29 + (i >> 9) * 11 + 3) & 255 for i in range(279 * 512))
with open(image, 'wb') as f:
    f.write(payload)

srv = subprocess.Popen([sys.executable, '-I', '-B', os.path.join(ROOT, 'tools/a2pxed.py'), '--bind', '127.0.0.1',
                        '--port', '0', '--payload', BENCH], stdout=subprocess.PIPE, text=True, bufsize=1)
port = int(re.search(r':(\d+),', srv.stdout.readline())[1])
sim = subprocess.Popen([SIM, sector, card, PO, '--slot', '5', '--banks', '1', '--w5100', '3', '--net', str(port),
                        '--net-ctl', '--net1', '--unit2-rw', unit2, '--save-unit2', after, '--bridge',
                        '--fill', '0x8000', '0x3F00', '0xAA', '--max', '60000000000'],
                       stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
try:
    ctl_port = flash_port = None
    for _ in range(2):
        line = sim.stderr.readline()
        m = re.match(r'SIMNET(1?) udp 127.0.0.1:(\d+)', line)
        if m and m[1]:
            flash_port = int(m[2])
        elif m:
            ctl_port = int(m[2])
    assert ctl_port and flash_port, 'the sim opened no sockets'
    udp = '127.0.0.1:%d' % ctl_port
    end = time.monotonic() + 90
    while run(CTL, '--udp', udp, '--timeout', '0.3', '--retries', '0', 'ping')[0]:
        assert time.monotonic() < end and sim.poll() is None, 'a2bench never answered'

    common = ['--bench', udp, '--payload', PAYLOAD, '--host', '127.0.0.1', '--port', str(flash_port)]
    rc, out, err = run(FLASH, '--unit', '1', '--launch', *common, image)
    assert rc == 2 and 'allow-unit1' in err, ('unit 1 refused by the tool', rc, out, err)

    began = time.monotonic()
    rc, out, err = run(FLASH, '--unit', '2', '--launch', *common, image)
    print('  ' + out.strip().replace('\n', '\n  '))
    assert rc == 0, ('flash', rc, out, err)
    assert 'unit 2 holds 1600 blocks; writing 279 from block 0' in out, out
    assert '279 blocks written' in out, out
    assert re.search(r'the Apple says: A2FLASH / LISTENING ON 6504 / .*WRITTEN / END 0 \(status 0\)', out), out
    rc, out, err = run(CTL, '--udp', udp, 'ping')
    assert rc == 0, ('a2bench answers again', out, err)

    # a second image further along, launched again, without CRC
    second = os.path.join(W, 'second.po')
    with open(second, 'wb') as f:
        f.write(payload[::-1][:64 * 512])
    rc, out, err = run(FLASH, '--unit', '2', '--first-block', '1000', '--no-crc', '--launch', *common, second)
    assert rc == 0 and '64 blocks written' in out and 'CRC off' in out, ('second', rc, out, err)

    # the Apple's own refusal of unit 3 (there is none), through the whole chain
    rc, out, err = run(FLASH, '--unit', '3', '--launch', *common, image)
    assert rc == 1 and 'no such unit' in out, ('unit 3', rc, out, err)
finally:
    try:
        sim.stdin.close()
    except OSError:
        pass
    out, err = sim.communicate(timeout=120)
    srv.terminate()
    srv.wait(timeout=5)

got = rb(after)
assert len(got) == 1600 * 512, len(got)
assert got[:len(payload)] == payload, 'unit 2 does not hold the first image'
at = 1000 * 512
assert got[at:at + 64 * 512] == payload[::-1][:64 * 512], 'nor the second'
rest = got[len(payload):at] + got[at + 64 * 512:]
assert rest == b'\xE5' * len(rest), 'something outside the images was written'
print('check-a2flash: PASS (two images through a2bench and a2flash to unit 2; units 1 and 3 refused)')
