#!/usr/bin/env python3
"""A2-946 host test for check-a2946-captures.py (0 MAME boots).

Builds a synthetic run dir that must score PASS, then mutates one thing at a
time and requires the checker to fail on the intended check.  Run from the
worktree root: python3 -I -B scripts/test_check_a2946_captures.py
"""
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CHECK = ROOT / 'scripts' / 'check-a2946-captures.py'
ok = True

GOOD_TR = """[ OK ] Mounted / (minix v2, read-write)
[ OK ] Starting /bin/msh
msh$
A2946-BEGIN
uid=0(root) gid=0(root) groups=0(root)
A2946-TOOLS
-rwx 1234 /bin/netd
A2946-DAEMON-PROBE
A2946-DAEMON-START
A2946-CONF
ip 10.77.0.2
A2946-DBG0
A2946-PING
64 bytes: seq=1 time=312 ms
1 packets transmitted, 1 received, 0% packet loss
A2946-DBG1
l500 p480 r3 t477 e0 d3 q1 b0 s4 f3 x0 R96 L32 M32 hc0021a0d
A2946-TAP
RX c0021a0d
A2946-STAT1
rx_packets 1
tx_packets 2
rx_bytes 28
tx_bytes 67
crc_errors 0
oversize 0
A2946-HTTPGET
minimal TCP peer
A2946-NC-RST
A2946-NC-RST-OUT=nc: connect 10.77.0.1:9999 failed (111)
A2946-NC-RST-RC=1
A2946-DBG2
l900 p870 r9 t861 e0 d9 q1 b0 s8 f3 x0 R204 L32 M32 hc0
A2946-STAT
rx_packets 2
tx_packets 4
rx_bytes 96
tx_bytes 140
crc_errors 0
oversize 0
A2946-IFCONFIG
sl0
  inet 10.77.0.2  netmask 255.255.255.0
A2946-NETSTAT
Network transport (SYS_NET / 6551 SSC coprocessor link):
  irqs: 42  rx_ring_avail: 0 B  overruns: 0  drops: 0
A2946-SERIAL
[ OK ] Serial: slot 2 6551, RTS/CTS in interrupt mode
A2946-DONE
System halted -- it is safe to reset.
"""

GOOD_MAME = """CMD 1E
CMD 09
RD C0
RD 21
RD A0
"""

GOOD_SLIPD = """a2slipd: listening on 127.0.0.1:23456
a2slipd: guest connected
a2slipd: frames=4 rx=2 tx=2 crc=0 dropped=0 icmp=2/2
"""


def build(tmp, tr=GOOD_TR, mame=GOOD_MAME, slipd=GOOD_SLIPD, mode='slip'):
    shutil.rmtree(tmp, ignore_errors=True)
    caps = Path(tmp) / 'run-a2946-ppp' if mode == 'ppp' else Path(tmp) / 'run-a2946-slip'
    (caps / 'snaps').mkdir(parents=True)
    (caps / 'snaps' / '00001.txt').write_text(tr)
    (caps / 'mame.log').write_text(mame)
    (Path(tmp) / 'slipd.log').write_text(slipd)
    return caps


def expect(name, tmp, want_rc, want_text, mode='slip', **kw):
    global ok
    caps = build(tmp, mode=mode, **kw)
    p = subprocess.run([sys.executable, '-I', '-B', str(CHECK), str(caps), tmp, mode],
                       capture_output=True, text=True)
    out = p.stdout + p.stderr
    hit = want_text in out
    if p.returncode == want_rc and hit:
        print(f'ok   {name}')
    else:
        ok = False
        print(f'FAIL {name}: rc={p.returncode} want={want_rc} text={hit!r}')
        for ln in out.splitlines():
            if 'FAIL' in ln:
                print('      ' + ln.strip())


def mutate(name, old, new, want_text, **kw):
    expect(name, TMP, 1, want_text, tr=GOOD_TR.replace(old, new), **kw)


TMP = tempfile.mkdtemp(prefix='a2946-check-')
try:
    # the clean run must pass
    expect('clean synthetic run scores PASS', TMP, 0, 'A2-946 RX verdict: PASS')

    # the RX diagnostic itself
    mutate('a poll that never saw the fd ready',
           ' r3 ', ' r0 ', 'netd.dbg: the poll never saw the serial fd ready')
    mutate('a poll ready but no read',
           ' d3 ', ' d0 ', 'netd.dbg: poll ready but read returned nothing')
    expect('a 6551 overrun the MAME tap saw', TMP, 1,
           'mame: no 6551 overrun status reads',
           mame=GOOD_MAME.replace('RD C0', 'OVRN stat=34\nRD C0'))
    mutate('a guest-side overrun',
           'overruns: 0  drops: 0', 'overruns: 31  drops: 0',
           'netstat: no guest-side overruns or drops')

    # the RX verdict inputs
    mutate('no complete ping round trip',
           '1 packets transmitted, 1 received, 0% packet loss',
           '1 packets transmitted, 0 received, 100% packet loss',
           'ping: a complete echo round trip')
    mutate('a CRC error in netd.stat', 'crc_errors 0', 'crc_errors 5',
           'netd.stat: crc_errors 0')
    mutate('no frames received', 'rx_packets 2', 'rx_packets 0',
           'netd.stat: the guest received frames')
    mutate('httpget that never answered',
           'minimal TCP peer', 'httpget: connect failed (110)',
           'http: GET / answered by the peer')
    mutate('an nc probe that did not refuse', 'A2946-NC-RST-RC=1',
           'A2946-NC-RST-RC=0', 'nc: the closed-port probe reported a refusal')

    # the scaffolding
    mutate('a missing halt', 'System halted -- it is safe to reset.\n', '',
           'halt: sync then shutdown')
    mutate('a missing netd.conf address', 'ip 10.77.0.2', 'ip 10.77.0.9',
           'link: netd.conf carries the IPCP address')
    mutate('a daemon that refused to run', 'A2946-DAEMON-PROBE\n',
           'A2946-DAEMON-PROBE\nusage: pppnetd\n', 'daemon: probe')
    mutate('a missing serial line', '[ OK ] Serial: slot 2 6551, RTS/CTS in interrupt mode',
           'no serial', 'serial: dmesg shows the slot 2 6551 link')
    expect('a missing boot banner', TMP, 1, 'boot: clean mount',
           tr=GOOD_TR.replace('[ OK ] Starting /bin/msh\n', ''))

    # PPP mode: no netd.dbg is normal, the tap carries the diagnosis
    expect('PPP mode without netd.dbg scores PASS', TMP, 0,
           'A2-946 RX verdict: PASS', mode='ppp')
    expect('PPP mode with a 6551 overrun fails', TMP, 1,
           'mame: no 6551 overrun status reads', mode='ppp',
           mame=GOOD_MAME + 'OVRN stat=34\n')
finally:
    shutil.rmtree(TMP, ignore_errors=True)

print('test_check_a2946_captures: ' + ('PASS' if ok else 'FAIL'))
sys.exit(0 if ok else 1)
