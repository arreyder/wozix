#!/usr/bin/env python3
"""pppnetd on a booted HOST card against the real a2slipd, over a live 9600 SSC peer with the
card's IRQ jumper off (A2-977: the daemon read 32 bytes a round, so segments queued in the ring
while it did its other work and nc gave up: port 7 and 13 ended in errno 110).

The peer is a program, so the sim runs at 1.02 MHz of real time once the line is up: about a
minute of wall clock.

usage: check-direct-ppp.py SIM SPROM CARD ROOT"""
from pathlib import Path
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile

# echo hello-ppp | nc 192.0.2.1 7, echo x | nc 192.0.2.1 13: 8 to 11 s measured, nc waits 30
NC_LIMIT = 18.0

GUEST = r'''pppnetd -t -n 3000 > /dev/null 2>&1 &
sleep 8
httpget http://192.0.2.1:80/ >/tmp/h 2>&1; echo R80=$? >/tmp/r
echo hello-ppp | nc 192.0.2.1 7 >/tmp/e 2>&1; echo R7=$? >>/tmp/r
echo x | nc 192.0.2.1 13 >/tmp/d 2>&1; echo R13=$? >>/tmp/r
netstat >/tmp/n
clear
cat /tmp/e
cat /tmp/n
cat /tmp/r
echo PPP""DONE
'''


def durations(pcap):
    """{peer port: seconds from a connection's first packet to its last} (pcap of raw IPv4)."""
    data = pcap.read_bytes()
    off, seen = 24, {}
    while off + 16 <= len(data):
        sec, usec, size, _ = struct.unpack_from('<IIII', data, off)
        packet = data[off + 16:off + 16 + size]
        off += 16 + size
        if len(packet) < 40 or packet[9] != 6:
            continue
        ports = struct.unpack_from('>HH', packet, (packet[0] & 15) * 4)
        now = sec + usec / 1e6
        seen.setdefault(min(ports), [now, now])[1] = now
    return {port: last - first for port, (first, last) in seen.items()}


def main():
    sim, sprom, card, root = map(Path, sys.argv[1:])
    # UP-2: a2slipd defaults to neutral RFC 5737 192.0.2.1 <-> 192.0.2.2;
    # scrub ambient overrides so the guest target is deterministic.
    for var in ('A2_GATEWAY_IP', 'A2_APPLE_IP'):
        os.environ.pop(var, None)
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        disk = tmp / 'card.hdv'
        shutil.copyfile(card, disk)
        (tmp / 'ppp.msh').write_text(GUEST)
        subprocess.run([root / 'build/tools/a2minix', 'put', disk, tmp / 'ppp.msh', '/etc/ppp.msh'],
                       check=True)
        # A2-1255: on the unified card the AUTO getty autostarts and puts
        # the SSC in IRQ mode ($09) at boot; with the peer already sending
        # LCP and --ssc-noirq, that long pre-msh window overruns the wire
        # (34 overruns, unwatched ~1.37M cycles) before pppnetd polls.
        # Opt getty out on this test disk so PPP starts from the free,
        # polled line this gate was written against (the prompt-time
        # `service getty stop` below stays for cards that carry it).
        rc = subprocess.run([root / 'build/tools/a2minix', 'cat', disk, '/etc/rc.conf'],
                            capture_output=True, check=True).stdout.decode()
        if 'ENABLE_GETTY=AUTO' in rc:
            (tmp / 'rc.conf').write_text(rc.replace('ENABLE_GETTY=AUTO', 'ENABLE_GETTY=NO'))
            subprocess.run([root / 'build/tools/a2minix', 'rm', disk, '/etc/rc.conf'], check=True)
            subprocess.run([root / 'build/tools/a2minix', 'put', disk, tmp / 'rc.conf', '/etc/rc.conf'],
                           check=True)
        with disk.open('rb') as f:
            (tmp / 'boot').write_bytes(f.read(512))
        pcap = tmp / 'net.pcap'
        server = subprocess.Popen([root / 'build/tools/a2slipd', '-ppp', '-listen', '127.0.0.1:0',
                                   '-pcap', pcap], stderr=subprocess.PIPE, text=True)
        try:
            banner = server.stderr.readline()
            m = re.search(r'listening on 127\.0\.0\.1:(\d+) as 192\.0\.2\.1 <-> 192\.0\.2\.2', banner)
            if not m:
                raise SystemExit(f'check-direct-ppp: unexpected a2slipd banner: {banner!r}')
            port = int(m[1])
            with socket.create_connection(('127.0.0.1', port)) as link:
                # A2-1814: the console prompt ends in "0$ "; wait on that suffix.
                run = subprocess.run(
                    [sim, tmp / 'boot', sprom, disk, '--mockingboard', '--max', '400000000',
                     '--on', '0$', r'service getty stop; msh /etc/ppp.msh\r', '--until', 'PPPDONE', '--ssc', tmp / 'tx',  # A2-1247: free the SSC from AUTO getty
                     '--ssc-peer', str(link.fileno()), '--ssc-noirq'],
                    capture_output=True, check=True, pass_fds=(link.fileno(),), timeout=600)
        finally:
            server.terminate()
            server.wait()
        out = run.stdout.decode('latin1')
        screen = '\n'.join(m[1].rstrip() for m in re.finditer(r'(?m)^SCREEN +\d+\|(.*)$', out))
        status = dict(re.findall(r'\b(R\d+)=(\d+)', screen))
        counts = re.search(r'overruns: (\d+) +drops: (\d+)', screen)
        wire = re.search(r'(?m)^WIRE .*$', out)[0]
        taken = durations(pcap)
    shown = ' '.join(f'{p}:{s:.1f}s' for p, s in sorted(taken.items()))
    print(f'ppp status={status} ring(errors,drops)={counts and counts.groups()} {shown}')
    print(f'ppp {wire}')
    good = (status == {'R80': '0', 'R7': '0', 'R13': '0'} and 'hello-ppp' in screen and
            counts and counts.groups() == ('0', '0') and ' overruns=0 ' in wire and
            all(taken.get(p, NC_LIMIT) < NC_LIMIT for p in (7, 13)))
    if not good:
        sys.exit(screen + '\ncheck-direct-ppp: FAIL')
    print('check-direct-ppp: PASS')


if __name__ == '__main__':
    main()
