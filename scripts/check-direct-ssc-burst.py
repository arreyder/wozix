#!/usr/bin/env python3
"""Run netd and pppnetd against a paced, one-byte SSC on a booted HOST card, with the card's
IRQ jumper off (A2-960: the daemons' own work between polls is the gap that loses bytes) and on.

A2-1165: each daemon starts after a one second settle, so the burst's phase against the
kernel's tick does not depend on how long the boot took (see run())."""
import binascii
import hashlib
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile


def checksum(data):
    total = sum(struct.unpack('!%dH' % (len(data)//2), data))
    while total >> 16:
        total = (total & 65535) + (total >> 16)
    return struct.pack('!H', total ^ 65535)


def slip(i, size=16):
    body = bytes([8, 0, 0, 0, 70, 71, 0, i]) + bytes(range(size))
    body = body[:2] + checksum(body) + body[4:]
    hdr = bytes.fromhex('4500') + struct.pack('!H', 20 + len(body))
    hdr += bytes.fromhex('00010000400100000a4d00010a4d0002')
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


def replies(wire, is_ppp, size=16):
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
            assert ip[28:] == bytes(range(size))
            yield ip[27]


# A2-957's posture and A2-952's: the SSC's IRQ jumper off (only polling takes a byte; the peer
# may deliver two more characters after RTS goes high) and on.
# "late": the peer also takes two character times to start again after RTS goes low.
POSTURES = {'jumper-off': ['--ssc-noirq', '--ssc-inflight', '2'],
            'jumper-off-late': ['--ssc-noirq', '--ssc-inflight', '2', '--ssc-resume', '2126'],
            'jumper-on': []}


PROMPTLY = 1500000      # cycles: the whole of run_read's chain measures 0.94 M
CHARACTER = 1063        # cycles a byte at 9600: RTS is never low and unread that long (A2-960)

# A2-3526: deterministic card-layout perturbations. The card carries the same
# shipped binaries; only the free map, directories, and file-block placement
# move. The 2 KB /root filler is A2-3441's regression layout, the 30 KB filler
# is the A2-3365 failing layout, and dirs-grow shifts the code/config/boot
# directories and crosses /bin's directory-block boundary. Each staged card
# must differ from the unperturbed card; its burst runs keep the exact 60/60,
# zero-drop, zero-overrun assertions.
_PATTERN = bytes((i * 37 + 11) & 0xFF for i in range(256))


def filler(size, zero=False):
    if zero:
        return bytes(size)
    return (_PATTERN * ((size + 255) // 256))[:size]


LAYOUT_PERTURBATIONS = {
    'root2k': [('/root/filler2k', filler(2048, zero=True))],
    'root30k': [('/root/filler30k', filler(30720))],
    'dirs-grow': [
        ('/bin/a2-3526-pad', filler(2048)),
        ('/etc/a2-3526-pad', filler(2048)),
        ('/boot/a2-3526-pad', filler(2048)),
        *[(f'/bin/a2-3526-d{i:02d}', b'\xa2') for i in range(48)],
    ],
}


def stage_layout(tmp, card, a2minix, label, entries):
    """Copy the card and apply one deterministic layout perturbation."""
    out = tmp / f'layout-{label}.hdv'
    shutil.copyfile(card, out)
    for path, data in entries:
        filler_file = tmp / 'layout-filler'
        filler_file.write_bytes(data)
        subprocess.run([a2minix, 'put', out, filler_file, path],
                       check=True, capture_output=True)
    digest = hashlib.sha256(out.read_bytes()).hexdigest()
    if digest == hashlib.sha256(card.read_bytes()).hexdigest():
        raise SystemExit(f'check-direct-ssc-burst: layout {label} changed nothing')
    print(f'layout {label} card=sha256:{digest[:16]} files={len(entries)}', flush=True)
    return out


def run(work, card, stats, tmp, name, delay, posture, baud=9600, size=16, layout=''):
    ids = list(range(55, 115))
    is_ppp = name == 'ppp'
    payload = b''.join(ppp(i) if is_ppp else slip(i, size) for i in ids)
    (tmp / 'rx').write_bytes(payload)
    # netd -n counts idle poll rounds; Minix stat writes used to stretch
    # each round over the peer delay, but Bank 58 tmpfs writes are fast
    # (A2-1044), so scale the rounds with the delay instead.
    #
    # A2-1165: settle first. The peer starts DELAY cycles after the daemon
    # enables RX, so the burst's phase against the kernel's tick is set by
    # however long the boot and the command typing took -- and the 9600 /
    # payload=176 / jumper-off case sits on a knife-edge there: a /bin/chime
    # that boots ~29 k cycles later (A2-1161) flips it from 0 to 8 ring
    # drops, and a hardware-free volatile boot pad does the same. A one
    # second settle puts the daemon in the same tick regime on every boot,
    # which removes that sensitivity without touching what is asserted.
    cmd = 'sleep 1; ' + ('pppnetd -t -n 20' if is_ppp
                         else f'netd -t -n {max(6, delay // 25000)}')
    if baud != 9600 or size != 16:
        cmd += f' -b {baud}'
    cmd += r' >/dev/null 2>&1; echo FI""NISH\r'
    max_cycles = '400000000' if size > 16 else '240000000'
    result = subprocess.run([work / 'sim', tmp / 'boot', work / 'sp.bin', card,
                             '--mockingboard', '--max', max_cycles, '--on', 'a2e0$', cmd,
                             '--until', 'FINISH', '--dump', tmp / 'mem', '--ssc', tmp / 'tx',
                             '--ssc-wire', tmp / 'rx', str(delay), *POSTURES[posture]],
                            capture_output=True, check=True, timeout=120)
    out = result.stdout.decode('latin1')
    wire = re.search(r'^WIRE .*$', out, re.M)[0]
    counters = dict(re.findall(r'(\w+)=(\d+)', wire))
    irqs, errors, drops = struct.unpack_from('<HHH', (tmp / 'mem').read_bytes(), stats)
    received = list(replies((tmp / 'tx').read_bytes(), is_ppp, size))
    prefix = f'layout={layout} ' if layout else ''
    print(f'{prefix}{posture} {name} {baud} baud payload={size} delay={delay} {wire} '
          f'irqs={irqs} errors={errors} drops={drops} replies={len(received)}/{len(ids)}', flush=True)
    return (re.search(r'^SCREEN.*FINISH', out, re.M) and ('/1E ' if baud == 9600 else '/1F ') in out and
            int(counters['arrived']) == int(counters['taken']) == len(payload) and
            int(counters['holds']) and not int(counters['overruns']) and
            int(counters['unwatched']) < (CHARACTER if baud == 9600 else 532) and
            not errors and not drops and received == ids)


def run_read(work, card, tmp, posture):
    """A blocking read with no deadline: netd -n 1 leaves the port in idle mode, head sleeps in
    read(2), and the peer starts long after. Only the tick's windows can bring the bytes in."""
    payload = b'ABCDEFGHIJKLMNOPQRSTUVWXYZ012345'
    (tmp / 'rx').write_bytes(payload)
    cmd = r'netd -n 1 >/dev/null 2>&1; head -c 32 /dev/ttya0; echo; echo FI""NISH' + r'\r'
    out = subprocess.run([work / 'sim', tmp / 'boot', work / 'sp.bin', card,
                          '--mockingboard', '--max', '200000000', '--on', 'a2e0$', cmd,
                          '--until', 'FINISH', '--ssc', tmp / 'tx',
                          '--ssc-wire', tmp / 'rx', '30000000', '--ssc-tap', tmp / 'tap', *POSTURES[posture]],
                         capture_output=True, check=True, timeout=120).stdout.decode('latin1')
    wire = re.search(r'^WIRE .*$', out, re.M)[0]
    counters = dict(re.findall(r'(\w+)=(\d+)', wire))
    shown = bool(re.search(r'^SCREEN.*' + payload.decode(), out, re.M))
    # from the first byte taken off the chip to the reader's 32 on the screen and its echo done:
    # about 33 ms of line, the windows' cadence, and the program
    first = re.search(r'^RD \w\w @(\d+)', (tmp / 'tap').read_text(), re.M)
    took = int(re.search(r'^STATE .*cycles=(\d+)', out, re.M)[1]) - int(first[1]) if first else 10**9
    print(f'{posture} blocking-read {wire} read={shown} after={took} cycles', flush=True)
    return (shown and int(counters['arrived']) == int(counters['taken']) == len(payload) and
            not int(counters['overruns']) and took < PROMPTLY)


if __name__ == '__main__':
    work, card, listing = map(Path, sys.argv[1:])
    text = listing.read_text(errors='replace')
    stats = int(re.search(r'^\s+NET_STATB\s+=\s+\$([0-9A-F]+)', text, re.M)[1], 16)
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        # A2-1247: the card now auto-starts getty on the SSC (AUTO). This
        # gate is tick-phase sensitive (see run()), so stage a copy with
        # ENABLE_GETTY=NO instead of typing a stop command at it: boot
        # timing stays exactly what the phase calibration measured.
        staged = tmp / 'card.hdv'
        shutil.copyfile(card, staged)
        a2minix = work.parent / 'tools' / 'a2minix'
        rc = subprocess.run([a2minix, 'cat', staged, '/etc/rc.conf'],
                            capture_output=True, check=True).stdout.decode()
        rc = re.sub(r'^ENABLE_GETTY=.*$', 'ENABLE_GETTY=NO', rc, flags=re.M)
        (tmp / 'rc.conf').write_text(rc)
        subprocess.run([a2minix, 'rm', staged, '/etc/rc.conf'], capture_output=True)
        subprocess.run([a2minix, 'put', staged, tmp / 'rc.conf', '/etc/rc.conf',
                        '--mode', '0644'], check=True, capture_output=True)
        card = staged
        with card.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))
        results = [run(work, card, stats, tmp, name, delay, posture)
                   for posture in POSTURES for name in ('slip', 'ppp')
                   for delay in (0, 25000, 340000, 1000000, 3000000)]
        # Exercise simultaneous input/replies across the kernel ring and
        # force multiple writes per reply with the larger datagrams.
        results += [run(work, card, stats, tmp, 'slip', 340000, posture, baud, size)
                    for baud in (9600, 19200) for posture in POSTURES for size in (64, 176)]
        # A2-3441/A2-3526: run the largest burst across every deterministic
        # layout perturbation, at both baud rates and all postures. The
        # 19200-baud payload=176 case is the A2-3459 ring-pressure corner.
        for label, entries in LAYOUT_PERTURBATIONS.items():
            layout_card = stage_layout(tmp, card, a2minix, label, entries)
            results += [run(work, layout_card, stats, tmp, 'slip', 340000,
                            posture, baud, 176, layout=label)
                        for baud in (9600, 19200) for posture in POSTURES]
        results += [run_read(work, card, tmp, posture) for posture in POSTURES]
    if not all(results):
        sys.exit('check-direct-ssc-burst: FAIL')
    print('check-direct-ssc-burst: PASS')
