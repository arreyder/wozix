#!/usr/bin/env python3
"""A2-946 scorecard: the /dev/ttya0 RX diagnostic over the retained captures.

Reads one boot's captures (plus the run's own mame.log and the peer's
slipd.log) and prints the exact counters A2-943 lacked:

  * guest netd.dbg (SLIP only -- pppnetd writes no dbg): l/p/r/t/e/d/q/b/s/f/
    x/R/L/M and the first RX bytes in hex;
  * guest netd.stat / ifconfig: rx_packets, rx_bytes, crc_errors, oversize;
  * guest netstat: irqs, overruns, drops, rx_ring_avail;
  * MAME's SSC taps (A2_DEBUG_SSC=3): CMD writes, OVRN status reads, RD bytes;
  * host a2slipd exit stats.

Verdict: PASS when the guest received a complete ICMP reply with crc_errors 0
and no 6551 overrun (MAME OVRN lines 0); FAIL otherwise, with the counters.

A capture is a window, not a log: every value check hangs off the script's own
output marker and a marker that repeats is taken at its first occurrence.
"""
import re
import sys
from pathlib import Path

CAPS = Path(sys.argv[1]) if len(sys.argv) > 1 else Path('build/a2917-mame/run-a2946-ppp')
WORK = Path(sys.argv[2]) if len(sys.argv) > 2 else Path('build/a2917-mame')
MODE = sys.argv[3] if len(sys.argv) > 3 else 'ppp'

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
        lines.append(ln.rstrip().replace('A2946-PPPNETD-', 'A2946-DAEMON-')
                     .replace('A2946-NETD-', 'A2946-DAEMON-'))


def pos(marker):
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


# ---- boot scaffolding ------------------------------------------------------
boot = pos('[ OK ] Starting /bin/msh')
begin = pos('A2946-BEGIN')
if boot >= 0 and begin > boot:
    report('ok', 'boot: clean mount + /bin/msh before the script', f'boot at line {boot}')
else:
    report('FAIL', 'boot: clean mount + /bin/msh before the script')
if pos('[ OK ] Mounted / (minix v2, read-write)') >= 0:
    report('ok', 'boot: the volume mounted read-write')
else:
    report('FAIL', 'boot: the volume mounted read-write')
if pos('WARNING: / was not unmounted cleanly') >= 0:
    report('note', 'boot: dirty-volume warning on the glass', 'left mounted by an earlier run')
else:
    report('ok', 'boot: no dirty-volume warning')

check('id: root before any tool ran', 'A2946-BEGIN', 'A2946-TOOLS',
      r'^\s*uid=0\(root\) gid=0\(root\) groups=0\(root\)\s*$')

w = between('A2946-DAEMON-PROBE', 'A2946-DAEMON-START')
if w is None:
    report('FAIL', 'daemon: probe marker missing')
else:
    bad = [ln for ln in w if re.search(r'cannot|usage|Error', ln)]
    report('FAIL' if bad else 'ok', 'daemon: probe runs without cannot/usage/Error',
           bad[0][:60] if bad else '')
if pos('A2946-DAEMON-START') >= 0:
    report('ok', 'daemon: started')
else:
    report('FAIL', 'daemon: started')

check('link: netd.conf carries the IPCP address', 'A2946-CONF', 'A2946-DBG0',
      r'^\s*ip 10\.77\.0\.2\s*$', 'ip 10.77.0.2')

# ---- netd.dbg (SLIP) -------------------------------------------------------
DBG = re.compile(r'^l(\d+) p(\d+) r(\d+) t(\d+) e(\d+) d(\d+) q(\d+) b(\d+) '
                 r's(\d+) f(-?\d+) x(-?\d+) R(\d+) L(-?\d+) M(-?\d+) h(.*)$')


def dbg_lines(a, b):
    w = between(a, b)
    if w is None:
        return []
    return [m.groups() for ln in w for m in [DBG.match(ln.strip())] if m]


d1 = dbg_lines('A2946-DBG1', 'A2946-TAP')
if d1:
    l, p, r, t, e, d, q, b, s, f, x, R, L, M, h = d1[-1]
    report('note', 'netd.dbg after the ping',
           f'loops {l} polls {p} ready {r} ptimo {t} perr {e} reads {d} '
           f'reqs {q} bad {b} sent {s} fd {f} errno {x} rbytes {R} rlast {L} '
           f'rmax {M} hex {h[:24]}')
    if r == '0' and p != '0':
        report('FAIL', 'netd.dbg: the poll never saw the serial fd ready',
               f'polls {p}, ready 0, timeouts {t}')
    elif int(r) > 0 and int(d) == 0:
        report('FAIL', 'netd.dbg: poll ready but read returned nothing',
               f'ready {r}, reads {d}')
    else:
        report('ok', 'netd.dbg: the poll/read path moved bytes',
               f'polls {p} ready {r} reads {d} rbytes {R}')
else:
    report('note', 'netd.dbg after the ping', 'no netd.dbg line (pppnetd writes none)')

# ---- the tap (RX/TX datagram lines) ---------------------------------------
w = between('A2946-TAP', 'A2946-STAT1')
if w is None:
    report('note', 'netd.tap', 'marker missing')
else:
    rx = [ln for ln in w if re.match(r'^\s*RX [0-9a-f]+', ln)]
    tx = [ln for ln in w if re.match(r'^\s*TX [0-9a-f]+', ln)]
    report('note', 'netd.tap', f'{len(rx)} RX / {len(tx)} TX lines')

# ---- netd.stat -------------------------------------------------------------
def stat_lines(a, b):
    w = between(a, b)
    if w is None:
        return {}
    out = {}
    for ln in w:
        m = re.match(r'^\s*(rx_packets|tx_packets|rx_bytes|tx_bytes|crc_errors|oversize) (\d+)\s*$', ln)
        if m:
            out[m.group(1)] = int(m.group(2))
    return out


s1 = stat_lines('A2946-STAT1', 'A2946-HTTPGET')
if s1:
    report('note', 'netd.stat after the ping',
           ' '.join(f'{k} {v}' for k, v in sorted(s1.items())))

# ---- ping ------------------------------------------------------------------
w = between('A2946-PING', 'A2946-DBG1')
ping_ok = False
if w is None:
    report('FAIL', 'ping: a complete echo round trip')
else:
    got = next((ln for ln in w if re.search(r'^\s*1 packets transmitted, 1 received', ln)), None)
    reply = next((ln for ln in w if re.search(r'^\s*64 bytes: seq=\d+ time=\d+ ms\s*$', ln)), None)
    if got and reply:
        report('ok', 'ping: a complete echo round trip', got.strip()[:60])
        ping_ok = True
    else:
        report('FAIL', 'ping: a complete echo round trip',
               (got or (reply or 'no reply line')).strip()[:70])

# ---- httpget ---------------------------------------------------------------
w = between('A2946-HTTPGET', 'A2946-NC-RST')
if w is None:
    report('note', 'httpget', 'marker missing')
elif any(re.search(r'minimal TCP peer', ln) for ln in w):
    report('ok', 'http: GET / answered by the peer')
elif any(re.search(r'failed|timeout', ln) for ln in w):
    report('FAIL', 'http: GET / answered by the peer',
           next(ln.strip() for ln in w if re.search(r'failed|timeout', ln))[:70])
else:
    report('FAIL', 'http: GET / answered by the peer', 'no body and no error')

# ---- nc closed-port probe --------------------------------------------------
check('nc: the closed-port probe reported a refusal', 'A2946-NC-RST', 'A2946-DBG2',
      r'^\s*A2946-NC-RST-RC=[1-9]', 'a non-zero rc')
check('nc: the refusal is a refusal', 'A2946-NC-RST', 'A2946-DBG2',
      r'refused|failed \(111\)', 'refused (errno 111) or an explicit refusal')

# ---- the final counters ----------------------------------------------------
s2 = stat_lines('A2946-STAT', 'A2946-IFCONFIG')
crc = s2.get('crc_errors')
rxp = s2.get('rx_packets')
if crc is None:
    report('FAIL', 'netd.stat: crc_errors 0', 'no crc_errors line')
elif crc == 0:
    report('ok', 'netd.stat: crc_errors 0 (65C02 FCS agreed on every frame)')
else:
    report('FAIL', 'netd.stat: crc_errors 0', f'crc_errors {crc}')
if rxp:
    report('ok', 'netd.stat: the guest received frames', f'rx_packets {rxp}')
else:
    report('FAIL', 'netd.stat: the guest received frames', f'rx_packets {rxp}')

w = between('A2946-IFCONFIG', 'A2946-NETSTAT')
if w is None:
    report('FAIL', 'ifconfig: the link address')
else:
    if any(re.search(r'10\.77\.0\.2', ln) for ln in w):
        report('ok', 'ifconfig: the link address', '10.77.0.2')
    else:
        report('FAIL', 'ifconfig: the link address', 'no 10.77.0.2 line')

# ---- netstat: irqs / overruns / drops / ring --------------------------------
w = between('A2946-NETSTAT', 'A2946-SERIAL')
if w is None:
    report('FAIL', 'netstat: the transport counters')
    nstat = None
else:
    m = next((re.search(r'irqs: (\d+)\s+rx_ring_avail: (\d+) B\s+overruns: (\d+)\s+drops: (\d+)', ln)
              for ln in w if re.search(r'irqs:', ln)), None)
    nstat = tuple(int(x) for x in m.groups()) if m else None
    if nstat is None:
        report('FAIL', 'netstat: the transport counters', 'no irqs/overruns line')
    else:
        report('note', 'netstat', f'irqs {nstat[0]} ring {nstat[1]} B '
                                  f'overruns {nstat[2]} drops {nstat[3]}')
        if nstat[2] == 0 and nstat[3] == 0:
            report('ok', 'netstat: no guest-side overruns or drops')
        else:
            report('FAIL', 'netstat: no guest-side overruns or drops',
                   f'overruns {nstat[2]} drops {nstat[3]}')

# ---- guest dmesg -----------------------------------------------------------
w = between('A2946-SERIAL', 'A2946-DONE')
if w is None:
    report('note', 'serial: dmesg shows the slot 2 6551 link', 'A2946-SERIAL missing')
elif any(re.search(r'\[ OK \] Serial: slot 2 6551', ln) for ln in w):
    report('ok', 'serial: dmesg shows the slot 2 6551 link')
else:
    report('FAIL', 'serial: dmesg shows the slot 2 6551 link',
           'no "[ OK ] Serial: slot 2 6551" line in the guest dmesg')

# ---- the halt --------------------------------------------------------------
i_done = pos('A2946-DONE')
w = lines[i_done + 1:] if i_done >= 0 else None
if w is not None and any(re.match(r'^\s*System halted -- it is safe to reset\.\s*$', ln) for ln in w):
    report('ok', 'halt: sync then shutdown', 'System halted -- it is safe to reset.')
else:
    report('FAIL', 'halt: sync then shutdown', 'no halt line after A2946-DONE')

# ---- MAME's own SSC taps ----------------------------------------------------
mame = (CAPS / 'mame.log').read_text(errors='replace') if (CAPS / 'mame.log').exists() else ''
cmd = re.findall(r'^CMD ([0-9A-F]{2})', mame, re.M)
ovrn = re.findall(r'^OVRN stat=([0-9A-F]{2})', mame, re.M)
rd = re.findall(r'^RD ([0-9A-F]{2})', mame, re.M)
if not mame:
    report('note', 'mame: SSC tap log', 'no mame.log (A2_DEBUG_SSC=0?)')
else:
    report('note', 'mame: SSC command writes', ' '.join(cmd) if cmd else 'none')
    if ovrn:
        report('FAIL', 'mame: no 6551 overrun status reads',
               f'{len(ovrn)} OVRN lines, first {ovrn[:4]}')
    else:
        report('ok', 'mame: no 6551 overrun status reads')
    report('note', 'mame: bytes the guest read from the 6551',
           f'{len(rd)} reads, first {"".join(rd[:12])}')

# ---- host peer -------------------------------------------------------------
slipd = (WORK / 'slipd.log').read_text(errors='replace') if (WORK / 'slipd.log').exists() else ''
m = re.search(r'a2slipd: frames=(\d+) rx=(\d+) tx=(\d+) crc=(\d+) dropped=(\d+) icmp=(\d+)/(\d+)', slipd)
if not m:
    report('note', 'host: a2slipd exit stats line', 'peer killed before it printed stats')
else:
    frames, rx, tx, crc, dropped, icmp_in, icmp_out = (int(x) for x in m.groups())
    report('note', 'host: peer stats',
           f'frames={frames} rx={rx} tx={tx} crc={crc} dropped={dropped} icmp={icmp_in}/{icmp_out}')

# ---- verdict ---------------------------------------------------------------
ovrn_n = len(ovrn)
rx_ok = ping_ok and crc == 0 and ovrn_n == 0
if rx_ok:
    report('ok', 'A2-946 RX verdict: PASS',
           'ping round trip completed, crc_errors 0, 0 6551 overruns')
else:
    report('FAIL', 'A2-946 RX verdict: FAIL',
           f'ping_ok={ping_ok} crc_errors={crc} mame_ovrn={ovrn_n} '
           f'guest_overruns={nstat[2] if nstat else None}')

print(f'== A2-946 scorecard ({MODE}): {ok} ok / {fail} FAIL / {note} notes ==')
sys.exit(1 if fail else 0)
