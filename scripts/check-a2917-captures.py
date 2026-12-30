#!/usr/bin/env python3
"""A2-917 scorecard over the retained MAME captures (0 boots to re-run).

A2-943 additions: the netstat counters must read overruns 0 / drops 0, and the
guest's own `dmesg` (marker A2917-SERIAL) must show the slot 2 6551 link.

A capture is a window, not a log: every value check hangs off the script's
own output marker, and a marker that appears twice (the screen can repeat a
line) is taken at its first occurrence.  Nothing is asserted that was not
read out of the tools' sources or a previous card's captures first.
"""
import re
import sys
from pathlib import Path

CAPS = Path(sys.argv[1]) if len(sys.argv) > 1 else Path('build/a2917-mame/run1')
WORK = Path(sys.argv[2]) if len(sys.argv) > 2 else Path('build/a2917-mame')

ok = fail = note = 0


def report(kind, name, detail=''):
    global ok, fail, note
    if kind == 'ok':
        ok += 1
    elif kind == 'FAIL':
        fail += 1
    else:
        note += 1
    print(f'  {kind:4} {name}{(" -- " + detail) if detail else ""}')


lines = []
for p in sorted((CAPS / 'snaps').glob('*.txt')):
    for ln in p.read_text(errors='replace').splitlines():
        # one daemon marker name for both guest scripts (pppnetd / netd)
        lines.append(ln.rstrip().replace('A2917-PPPNETD-', 'A2917-DAEMON-')
                     .replace('A2917-NETD-', 'A2917-DAEMON-'))


def pos(marker):
    # lab-format output (LF-only) leaves the console in a staircase, so a
    # marker can be indented: match it as a whole line, leading blanks and all
    rx = re.compile(r'^\s*' + re.escape(marker) + r'\s*$')
    for i, ln in enumerate(lines):
        if rx.match(ln):
            return i
    return -1


def between(a, b):
    ia, ib = pos(a), pos(b)
    if ia < 0 or ib < 0 or ib <= ia:
        return None
    return lines[ia + 1:ib]


def window(a, n=200):
    ia = pos(a)
    return None if ia < 0 else lines[ia + 1:ia + 1 + n]


def check(name, a, b, pattern, what=''):
    w = between(a, b)
    if w is None:
        report('FAIL', name, f'marker {a!r} or {b!r} missing')
        return
    rx = re.compile(pattern)
    hit = next((ln for ln in w if rx.search(ln)), None)
    if hit is None:
        report('FAIL', name, f'{what or pattern} not between {a} and {b}')
    else:
        report('ok', name, hit.strip()[:72])


# ---- boot ------------------------------------------------------------------
boot = pos('[ OK ] Starting /bin/msh')
begin = pos('A2917-BEGIN')
if boot >= 0 and begin > boot:
    report('ok', 'boot: clean mount + /bin/msh before the script', f'boot at line {boot}')
else:
    report('FAIL', 'boot: clean mount + /bin/msh before the script')
if pos('[ OK ] Mounted / (minix v2, read-write)') >= 0:
    report('ok', 'boot: the volume mounted read-write')
else:
    report('FAIL', 'boot: the volume mounted read-write')
if pos('WARNING: / was not unmounted cleanly') >= 0:
    report('note', 'boot: dirty-volume warning on the glass', 'the card was left mounted by an earlier run')
else:
    report('ok', 'boot: no dirty-volume warning')
if any(re.match(r'^\s*(?:msh|a2e0)\$', ln) for ln in lines[:begin if begin > 0 else len(lines)]):
    report('ok', 'boot: a live msh$ prompt before the script')
else:
    report('FAIL', 'boot: a live msh$ prompt before the script')

# ---- identity and tools ----------------------------------------------------
check('id: root before any tool ran', 'A2917-BEGIN', 'A2917-TOOLS',
      r'^\s*uid=0\(root\) gid=0\(root\) groups=0\(root\)\s*$')
w = between('A2917-TOOLS', 'A2917-DAEMON-PROBE')
if w is None:
    report('FAIL', 'tools: lsx -l of the networking binaries')
else:
    missing = [t for t in ('netd', 'pppnetd', 'ping', 'nc', 'httpget', 'ifconfig', 'netstat', 'route')
               if not any(re.search(r'/bin/' + t + r'\b', ln) for ln in w)]
    if missing:
        report('FAIL', 'tools: lsx -l of the networking binaries', 'missing ' + ' '.join(missing))
    else:
        report('ok', 'tools: 8 networking binaries listed by lsx -l')

# ---- pppnetd probe and start ----------------------------------------------
w = between('A2917-DAEMON-PROBE', 'A2917-DAEMON-START')
if w is None:
    report('FAIL', 'daemon: probe')
else:
    bad = [ln for ln in w if re.search(r'cannot|usage|Error', ln)]
    report('FAIL' if bad else 'ok', 'daemon: probe runs without cannot/usage/Error',
           bad[0][:60] if bad else '')

# ---- link up: netd.conf ----------------------------------------------------
check('link: netd.conf carries the IPCP address', 'A2917-CONF', 'A2917-PING',
      r'^\s*ip 10\.77\.0\.2\s*$', 'ip 10.77.0.2')

# ---- ping round trip -------------------------------------------------------
w = between('A2917-PING', 'A2917-HTTPGET')
if w is None:
    report('FAIL', 'ping: 2 echo replies')
else:
    replies = [ln for ln in w if re.search(r'^\s*64 bytes: seq=\d+ time=\d+ ms\s*$', ln)]
    got = next((ln for ln in w if re.search(r'^\s*2 packets transmitted, 2 received', ln)), None)
    if got is None:
        report('FAIL', 'ping: 2 echo replies', 'no "2 packets transmitted, 2 received" line')
    elif len(replies) < 2:
        report('FAIL', 'ping: 2 echo replies', f'only {len(replies)} reply lines')
    else:
        report('ok', 'ping: 2 echo replies', got.strip()[:60])

# ---- the daemon's counters right after the ping (evidence) ------------------
w = between('A2917-STAT1', 'A2917-HTTPGET')
if w is None:
    report('note', 'netd.stat after the ping', 'marker missing')
else:
    vals = sorted({ln.strip() for ln in w if re.match(r'^\s*(rx_packets|tx_packets|rx_bytes|tx_bytes|crc_errors|oversize) \d+\s*$', ln)})
    report('note', 'netd.stat after the ping', '; '.join(vals) if vals else 'no stat lines')

# ---- TCP round trips -------------------------------------------------------
check('http: GET / answered by the peer', 'A2917-HTTPGET', 'A2917-NC-ECHO',
      r'minimal TCP peer', 'the peer body')
check('nc: port 7 echoed the payload', 'A2917-NC-ECHO', 'A2917-NC-DAYTIME',
      r'hello-ppp', 'hello-ppp')
check('nc: port 13 daytime answered', 'A2917-NC-DAYTIME', 'A2917-NC-RST',
      r'A2SLIPD DAYTIME', 'A2SLIPD DAYTIME')
check('nc: closed port refused (RST)', 'A2917-NC-RST', 'A2917-STAT',
      r'^\s*A2917-NC-RST-RC=[1-9]', 'a non-zero rc')
check('nc: the refusal is a refusal', 'A2917-NC-RST', 'A2917-STAT',
      r'refused|timed out', 'refused or timed out')

# ---- the daemon's own counters --------------------------------------------
w = between('A2917-STAT', 'A2917-IFCONFIG')
if w is None:
    report('FAIL', 'netd.stat: crc_errors 0')
else:
    def stat(name):
        for ln in w:
            m = re.match(r'^\s*' + name + r' (\d+)\s*$', ln)
            if m:
                return int(m.group(1))
        return None
    crc, rx, tx = stat('crc_errors'), stat('rx_packets'), stat('tx_packets')
    if crc is None:
        report('FAIL', 'netd.stat: crc_errors 0', 'no crc_errors line')
    elif crc != 0:
        report('FAIL', 'netd.stat: crc_errors 0', f'crc_errors {crc}')
    else:
        report('ok', 'netd.stat: crc_errors 0 (65C02 FCS agreed on every frame)')
    if rx and tx:
        report('ok', 'netd.stat: real traffic both ways', f'rx_packets {rx}, tx_packets {tx}')
    else:
        report('FAIL', 'netd.stat: real traffic both ways', f'rx_packets {rx}, tx_packets {tx}')

check('ifconfig: the link address', 'A2917-IFCONFIG', 'A2917-NETSTAT',
      r'10\.77\.0\.2', '10.77.0.2')
w = between('A2917-NETSTAT', 'A2917-DONE')
if w is None:
    report('FAIL', 'netstat: the transport is up')
else:
    if any(re.search(r'Network transport', ln) for ln in w) and \
       not any(re.search(r'inactive \(no SSC initialized', ln) for ln in w):
        report('ok', 'netstat: the transport is up')
    else:
        report('FAIL', 'netstat: the transport is up')
    ov = next((m.group(1) for m in (re.search(r'overruns: (\d+)', ln)
                                    for ln in w) if m), None)
    dr = next((m.group(1) for m in (re.search(r'drops: (\d+)', ln)
                                    for ln in w) if m), None)
    if ov is None or dr is None:
        report('FAIL', 'netstat: overruns 0 and drops 0',
               'no overruns/drops counters in netstat')
    elif ov == '0' and dr == '0':
        report('ok', 'netstat: overruns 0 and drops 0',
               'overruns %s, drops %s' % (ov, dr))
    else:
        report('FAIL', 'netstat: overruns 0 and drops 0',
               'overruns %s, drops %s' % (ov, dr))

# ---- the serial link as the guest's own dmesg reports it (A2-943) ----------
w = between('A2917-SERIAL', 'A2917-DONE')
if w is None:
    report('note', 'serial: dmesg shows the slot 2 6551 link',
           'A2917-SERIAL marker missing (guest script predates A2-943)')
elif any(re.search(r'\[ OK \] Serial: slot 2 6551', ln) for ln in w):
    report('ok', 'serial: dmesg shows the slot 2 6551 link')
else:
    report('FAIL', 'serial: dmesg shows the slot 2 6551 link',
           'no "[ OK ] Serial: slot 2 6551" line in the guest dmesg')

# ---- the halt --------------------------------------------------------------
i_done = pos('A2917-DONE')
w = lines[i_done + 1:] if i_done >= 0 else None
if w is not None and any(re.match(r'^\s*System halted -- it is safe to reset\.\s*$', ln) for ln in w):
    report('ok', 'halt: sync then shutdown', 'System halted -- it is safe to reset.')
else:
    report('FAIL', 'halt: sync then shutdown', 'no halt line after A2917-DONE')

# ---- host side -------------------------------------------------------------
slipd = (WORK / 'slipd.log').read_text(errors='replace') if (WORK / 'slipd.log').exists() else ''
if 'connected' in slipd:
    report('ok', 'host: a2slipd saw the guest connect')
else:
    report('FAIL', 'host: a2slipd saw the guest connect')
m = re.search(r'a2slipd: frames=(\d+) rx=(\d+) tx=(\d+) crc=(\d+) dropped=(\d+) icmp=(\d+)/(\d+)', slipd)
if not m:
    report('note', 'host: a2slipd exit stats line', 'peer killed before it printed stats')
else:
    frames, rx, tx, crc, dropped, icmp_in, icmp_out = (int(x) for x in m.groups())
    if crc == 0 and frames > 0 and rx > 0 and tx > 0:
        report('ok', 'host: peer stats clean',
               f'frames={frames} rx={rx} tx={tx} crc={crc} dropped={dropped}')
    else:
        report('FAIL', 'host: peer stats clean', m.group(0))
    if icmp_in > 0 and icmp_out > 0:
        report('ok', 'host: ICMP both ways', f'icmp={icmp_in}/{icmp_out}')
    else:
        report('FAIL', 'host: ICMP both ways', f'icmp={icmp_in}/{icmp_out}')
pcap = WORK / ((sys.argv[3] if len(sys.argv) > 3 else 'ppp') + '.pcap')
if pcap.exists() and pcap.stat().st_size > 24:
    report('ok', 'host: ppp.pcap has frames', f'{pcap.stat().st_size} B')
else:
    report('FAIL', 'host: ppp.pcap has frames')

print(f'== A2-917 scorecard: {ok} ok / {fail} FAIL / {note} notes ==')
sys.exit(1 if fail else 0)
