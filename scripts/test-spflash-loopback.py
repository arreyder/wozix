#!/usr/bin/env python3
"""End-to-end HOST loopback test for spflash chunked transport (A2-1298).

Builds apps/maux/spflash_loopback_receiver.c (the exact guest core over a
POSIX UDP socket) and drives it with scripts/spflash-send.py framing:

  1. a 4-block (2048-byte) image in 128-byte chunks, with an injected
     out-of-order chunk (E_SEQ must name the wanted seq), a CRC-damaged
     chunk (E_CRC, then a clean resend), and a duplicate chunk (re-ACKed,
     not appended twice) -- the reassembled file must equal the image;
  2. active-root refusal: START naming the root unit is refused E_UNIT
     and nothing is written; unknown root refuses everything;
  3. the spflash-send.py CLI itself, chunked against a fresh receiver.

Run: python3 scripts/test-spflash-loopback.py   (from the repo root)
Exit 0 iff every case passes.
"""
import importlib.util
import os
import random
import struct
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'scripts'))


def load_sender():
    spec = importlib.util.spec_from_file_location(
        'spflash_send', os.path.join(ROOT, 'scripts', 'spflash-send.py'))
    m = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = m
    spec.loader.exec_module(m)
    return m


S = load_sender()
checks = 0
fails = 0


def check(cond, what):
    global checks, fails
    checks += 1
    if cond:
        print('ok: %s' % what)
    else:
        fails += 1
        print('FAIL: %s' % what)


def build_receiver(tmp):
    exe = os.path.join(tmp, 'spflash_loopback_receiver')
    subprocess.run(['gcc', '-std=c99', '-Wall', '-Wextra', '-Werror', '-O2',
                    '-I', os.path.join(ROOT, 'apps/maux'),
                    os.path.join(ROOT, 'apps/maux/spflash_loopback_receiver.c'),
                    '-o', exe], check=True)
    return exe


class Receiver:
    def __init__(self, exe, tmp, name, root_unit, cap_blocks=64):
        self.out = os.path.join(tmp, name + '.img')
        self.port = 23100 + (abs(hash(name)) % 2000)
        self.proc = subprocess.Popen(
            [exe, str(self.port), self.out, str(root_unit), str(cap_blocks)],
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        line = self.proc.stdout.readline()
        check(line.startswith('READY'), 'receiver %s ready (%s)' % (name, line.strip()))
        self.guest = S.Guest('127.0.0.1', self.port, timeout=0.4, retries=12)

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=5)

    def image_bytes(self):
        with open(self.out, 'rb') as f:
            return f.read()


def start(g, unit, blocks, chunk=True):
    flags = S.FL_CHUNK if chunk else 0
    return g.exchange('S', 0, struct.pack('<BBHH', unit, flags, 0, blocks))


def chunk_of(image, seq):
    return image[seq * S.CHUNK:(seq + 1) * S.CHUNK]


def case_faulty_transfer(exe, tmp):
    rx = Receiver(exe, tmp, 'faulty', root_unit=1)
    image = bytes((i * 7 + (i >> 8)) & 0xFF for i in range(2048))   # 4 blocks, 16 chunks
    g = rx.guest
    kind, body = start(g, 2, 4)
    check(kind == 'A' and body[1] | body[2] << 8 | body[3] << 16 == 64,
          'START chunked unit2 acked with unit size 64')

    kind, _ = g.exchange('D', 0, chunk_of(image, 0))
    check(kind == 'A', 'chunk 0 acked')

    # injected drop/order fault: chunk 2 arrives before chunk 1
    kind, body = g.exchange('D', 2, chunk_of(image, 2))
    check(kind == 'E' and body and body[0] == S.E_SEQ and
          (body[2] | body[3] << 8) == 1,
          'out-of-order chunk gets E_SEQ naming wanted seq 1')
    kind, _ = g.exchange('D', 1, chunk_of(image, 1))
    check(kind == 'A', 'chunk 1 acked after rewind')
    kind, _ = g.exchange('D', 2, chunk_of(image, 2))
    check(kind == 'A', 'chunk 2 acked on resend')

    # duplicate chunk 2: re-ACKed, must not be appended twice
    kind, _ = g.exchange('D', 2, chunk_of(image, 2))
    check(kind == 'A', 'duplicate chunk 2 re-acked')

    # CRC damage on chunk 3, then a clean resend
    bad = bytearray(S.frame('D', 3, chunk_of(image, 3)))
    bad[-1] ^= 0xFF
    g.send_raw(bytes(bad))
    got = g.recv_reply(timeout=2.0)
    check(got is not None and got[0] == 'E' and got[2] and got[2][0] == S.E_CRC,
          'CRC-damaged chunk answered E_CRC')
    kind, _ = g.exchange('D', 3, chunk_of(image, 3))
    check(kind == 'A', 'chunk 3 acked on clean resend')

    for seq in range(4, 16):
        kind, _ = g.exchange('D', seq, chunk_of(image, seq))
        if kind != 'A':
            check(False, 'chunk %d acked' % seq)
            break
    else:
        check(True, 'chunks 4..15 acked')

    kind, body = g.exchange('F', 16)
    check(kind == 'A' and (body[1] | body[2] << 8) == 4,
          'FINISH acked, 4 blocks written')
    time.sleep(0.2)          # receiver exits after FINISH; let it flush
    rx.stop()
    check(rx.image_bytes() == image,
          'reassembled file equals the 2048-byte image (dups/drops survived)')


def case_root_refusal(exe, tmp):
    rx = Receiver(exe, tmp, 'rootref', root_unit=1)
    kind, body = start(rx.guest, 1, 4)
    check(kind == 'E' and body and body[0] == 2,
          'START on root unit 1 refused as E_UNIT')
    rx.stop()
    check(rx.image_bytes() == b'', 'nothing written for the root unit')

    rx = Receiver(exe, tmp, 'rootunk', root_unit=-1)
    kind, body = start(rx.guest, 2, 4)
    check(kind == 'E' and body and body[0] == 2,
          'START with unknown root refused (fail closed)')
    rx.stop()
    check(rx.image_bytes() == b'', 'nothing written when root unknown')


def case_cli(exe, tmp):
    rx = Receiver(exe, tmp, 'cli', root_unit=1)
    rnd = random.Random(1298)
    image = bytes(rnd.randrange(256) for _ in range(2048))
    imgpath = os.path.join(tmp, 'cli-input.po')
    with open(imgpath, 'wb') as f:
        f.write(image)
    r = subprocess.run([sys.executable, os.path.join(ROOT, 'scripts/spflash-send.py'),
                        '--unit', '3', '--host', '127.0.0.1', '--port', str(rx.port),
                        '--local-port', str(rx.port + 5000), '--chunk', '128',
                        imgpath], capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, 'spflash-send.py CLI chunked transfer exit 0 (%s)'
          % (r.stdout.strip().splitlines() or [r.stderr.strip()])[-1])
    time.sleep(0.2)
    rx.stop()
    check(rx.image_bytes() == image, 'CLI transfer file equals image')


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = build_receiver(tmp)
        case_faulty_transfer(exe, tmp)
        case_root_refusal(exe, tmp)
        case_cli(exe, tmp)
    print('spflash loopback: %d checks, %d failures' % (checks, fails))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
