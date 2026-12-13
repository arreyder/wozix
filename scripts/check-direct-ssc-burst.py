#!/usr/bin/env python3
"""Run netd and pppnetd against a paced, one-byte SSC on a booted HOST card."""
import binascii
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile


def checksum(data):
    total = sum(struct.unpack('!%dH' % (len(data)//2), data))
    while total >> 16:
        total = (total & 65535) + (total >> 16)
    return struct.pack('!H', total ^ 65535)


def slip(i):
    body = bytes([8, 0, 0, 0, 70, 71, 0, i]) + bytes(range(16))
    body = body[:2] + checksum(body) + body[4:]
    hdr = bytes.fromhex('4500002c00010000400100000a4d00010a4d0002')
    raw = b'@' + hdr[:10] + checksum(hdr) + hdr[12:] + body
    raw += struct.pack('!H', binascii.crc_hqx(raw, 65535))
    return b'~' + b''.join(bytes([125, c ^ 32]) if c in (125, 126, 17, 19, 22)
                           else bytes([c]) for c in raw) + b'~'


def fcs(data):
    value = 65535
    for c in data:
        value ^= c
        for _ in range(8):
            value = (value >> 1) ^ (0x8408 if value & 1 else 0)
    return value


def ppp(i):
    body = bytes([255, 3, 192, 33, 1, i, 0, 4])
    body += struct.pack('<H', fcs(body) ^ 65535)
    return b'~' + b''.join(bytes([125, c ^ 32]) if c < 32 or c in (125, 126)
                           else bytes([c]) for c in body) + b'~'


def replies(wire, is_ppp):
    for frame in wire.split(b'~'):
        if not frame:
            continue
        data = re.sub(rb'\x7d(.)', lambda m: bytes([m[1][0] ^ 32]), frame, flags=re.S)
        if is_ppp:
            assert fcs(data) == 0xf0b8, data.hex()
            if data[:5] == bytes.fromhex('ff03c02102'):
                assert data[6:-2] == b'\0\4'
                yield data[5]
        else:
            assert binascii.crc_hqx(data, 65535) == 0 and data[0] == 64
            ip = data[1:-2]
            assert ip[12:20] == bytes.fromhex('0a4d00020a4d0001')
            assert checksum(ip[:20]) == checksum(ip[20:]) == b'\0\0'
            assert ip[20:22] == b'\0\0' and ip[24:27] == b'FG\0'
            assert ip[28:] == bytes(range(16))
            yield ip[27]


def run(work, card, stats, tmp, name, delay):
    ids = list(range(55, 115))
    is_ppp = name == 'ppp'
    payload = b''.join(map(ppp if is_ppp else slip, ids))
    (tmp / 'rx').write_bytes(payload)
    cmd = ('pppnetd -t -n 20' if is_ppp else 'netd -t -n 6')
    cmd += r' >/dev/null 2>&1; echo FI""NISH\r'
    result = subprocess.run([work / 'sim', tmp / 'boot', work / 'sp.bin', card,
                             '--mockingboard', '--max', '240000000', '--on', 'msh$', cmd,
                             '--until', 'FINISH', '--dump', tmp / 'mem', '--ssc', tmp / 'tx',
                             '--ssc-wire', tmp / 'rx', str(delay)],
                            capture_output=True, check=True, timeout=120)
    out = result.stdout.decode('latin1')
    wire = re.search(r'^WIRE .*$', out, re.M)[0]
    counters = dict(re.findall(r'(\w+)=(\d+)', wire))
    irqs, errors, drops = struct.unpack_from('<HHH', (tmp / 'mem').read_bytes(), stats)
    received = list(replies((tmp / 'tx').read_bytes(), is_ppp))
    print(f'{name} delay={delay} {wire} irqs={irqs} errors={errors} drops={drops} '
          f'replies={len(received)}/{len(ids)}', flush=True)
    return (re.search(r'^SCREEN.*FINISH', out, re.M) and '/1E ' in out and
            int(counters['arrived']) == int(counters['taken']) == len(payload) and
            int(counters['holds']) and irqs and not int(counters['overruns']) and
            not errors and not drops and received == ids)


if __name__ == '__main__':
    work, card, listing = map(Path, sys.argv[1:])
    text = listing.read_text(errors='replace')
    stats = int(re.search(r'^\s+NET_STATB\s+=\s+\$([0-9A-F]+)', text, re.M)[1], 16)
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        with card.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))
        results = [run(work, card, stats, tmp, name, delay)
                   for name in ('slip', 'ppp') for delay in (0, 25000, 340000, 1000000, 3000000)]
    if not all(results):
        sys.exit('check-direct-ssc-burst: FAIL')
    print('check-direct-ssc-burst: PASS')
