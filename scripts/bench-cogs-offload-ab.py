#!/usr/bin/env python3
"""bench-cogs-offload-ab.py -- A2-1768 A2CoGS Slot-6 offload A/B over telnet.

Drives /root/cogs-ab-bench.msh on a booted Wozix card through inetd's
telnet (port 23 on the W5100; default 10.42.0.2) and prints a matched
A/B table: each case once with the card path ON and once with
WOZIX_NO_OFFLOAD=1 (the bench script exports it -- msh drops `VAR=x cmd`
prefix assignments).  Deterministic cases (sha256sum, host) must print
the same bytes both ways; cogsfetch must refuse cleanly with the switch
off.  NEVER opens a serial device: the transport is TCP only.

usage: bench-cogs-offload-ab.py [--host 10.42.0.2] [--port 23]
           [--ab-host NAME] [--ab-ntp HOST] [--ab-url https://...]
           [--timeout 900] [--save LOG] [--json]
       bench-cogs-offload-ab.py --transcript LOG [--json]

Exit 0: every parity/refusal check passed (timings are reported, not
judged); 1: a check failed or a case is missing; 2: usage / connect error.
"""
import argparse
import json
import re
import socket
import sys
import time

# A2-1814: /etc/profile PS1 on the card; older images print msh$
PROMPTS = ('msh$', 'a2e0$')
END = '@@AB-END'
# cases whose output must be byte-identical with the card on and off
PARITY = ('sha-motd', 'sha-big', 'host')
# cases that must refuse (rc 1) with the switch off
REFUSE_OFF = ('cogsfetch-refuse',)

AB_RE = re.compile(r'^@@AB (\S+) (on|off)\s*$')
RC_RE = re.compile(r'^@@RC (\d+)\s*$')
TIME_RE = re.compile(r'^real\s+([\d.]+)\s+user\s+([\d.]+)\s+sys\s+([\d.]+)\s*$')


def normalize(raw):
    """Bytes or str from the wire -> clean lines: 7-bit, CR/LF folded."""
    if isinstance(raw, bytes):
        raw = bytes(b & 0x7F for b in raw).decode('ascii', 'replace')
    raw = raw.replace('\r\n', '\n').replace('\r', '\n')
    return [l.rstrip() for l in raw.split('\n')]


def parse(lines):
    """-> {(case, mode): {'out': [...], 'real','user','sys': float|None, 'rc': int|None}}"""
    res = {}
    cur = None
    for line in lines:
        m = AB_RE.match(line)
        if m:
            cur = {'out': [], 'real': None, 'user': None, 'sys': None, 'rc': None}
            res[(m.group(1), m.group(2))] = cur
            continue
        if line.startswith(END):
            cur = None
            continue
        if cur is None:
            continue
        m = RC_RE.match(line)
        if m:
            cur['rc'] = int(m.group(1))
            cur = None
            continue
        m = TIME_RE.match(line)
        if m:
            cur['real'], cur['user'], cur['sys'] = (float(x) for x in m.groups())
            continue
        if line.strip():
            cur['out'].append(line)
    return res


def score(res):
    """-> (rows, failures). rows: one per case with on/off timings."""
    rows, fails = [], []
    cases = []
    for (case, _mode) in res:
        if case not in cases:
            cases.append(case)
    for case in cases:
        on, off = res.get((case, 'on')), res.get((case, 'off'))
        row = {'case': case, 'on': on and on['real'], 'off': off and off['real'],
               'speedup': None, 'parity': None, 'rc_on': on and on['rc'],
               'rc_off': off and off['rc']}
        if on and off and on['real'] and off['real']:
            row['speedup'] = round(off['real'] / on['real'], 2)
        if case in PARITY:
            if not (on and off):
                fails.append('%s: missing a mode' % case)
            else:
                row['parity'] = on['out'] == off['out'] and on['rc'] == off['rc']
                if not row['parity']:
                    fails.append('%s: output differs on/off (%r vs %r)' % (case, on['out'], off['out']))
                if on['rc'] != 0:
                    fails.append('%s: rc %s' % (case, on['rc']))
        if case in REFUSE_OFF:
            if not off or off['rc'] != 1:
                fails.append('%s: off mode must refuse with rc 1 (got %s)' % (case, off and off['rc']))
        rows.append(row)
    for need in ('sha-motd', 'sha-big', 'rand'):
        if need not in cases:
            fails.append('%s: case missing from the transcript' % need)
    return rows, fails


def table(rows):
    out = ['%-18s %9s %9s %8s %7s' % ('case', 'on (s)', 'off (s)', 'off/on', 'parity')]
    for r in rows:
        f = lambda v: '-' if v is None else '%.2f' % v
        p = '-' if r['parity'] is None else ('ok' if r['parity'] else 'DIFF')
        out.append('%-18s %9s %9s %8s %7s' % (r['case'], f(r['on']), f(r['off']),
                                              '-' if r['speedup'] is None else '%.2fx' % r['speedup'], p))
    return '\n'.join(out)


def commands(ab_host=None, ab_ntp=None, ab_url=None):
    """The lines typed at msh$: optional exports, then the sourced bench."""
    cmds = []
    for var, val in (('AB_HOST', ab_host), ('AB_NTP', ab_ntp), ('AB_URL', ab_url)):
        if val:
            if not re.match(r'^[A-Za-z0-9.:/_-]+$', val):
                raise ValueError('unsafe value for %s: %r' % (var, val))
            cmds.append('export %s=%s' % (var, val))
    cmds.append('. /root/cogs-ab-bench.msh')
    return cmds


def strip_iac(buf, sock):
    """Answer telnet negotiation with refusals; return the data bytes."""
    out = bytearray()
    i = 0
    while i < len(buf):
        b = buf[i]
        if b == 255 and i + 2 < len(buf) and buf[i + 1] in (251, 252, 253, 254):
            cmd, opt = buf[i + 1], buf[i + 2]
            reply = 254 if cmd in (251, 252) else 252      # DONT / WONT
            sock.sendall(bytes([255, reply, opt]))
            i += 3
            continue
        if b == 255 and i + 1 < len(buf):
            i += 2
            continue
        out.append(b)
        i += 1
    return bytes(out)


def run_telnet(host, port, cmds, timeout):
    if host.startswith('/dev/') or '/' in host:
        raise ValueError('--host must be a network address, never a device path')
    s = socket.create_connection((host, port), timeout=15)
    s.settimeout(2)
    got = bytearray()
    deadline = time.time() + timeout

    def pump(until):
        if isinstance(until, str):
            until = (until,)
        while time.time() < deadline:
            try:
                d = s.recv(4096)
                if not d:
                    return False
                got.extend(strip_iac(d, s))
            except socket.timeout:
                pass
            if any(u in '\n'.join(normalize(bytes(got))) for u in until):
                return True
        return False

    if not pump(PROMPTS):
        raise RuntimeError('no shell prompt from %s:%d' % (host, port))
    for c in cmds:
        s.sendall(c.encode() + b'\r\n')
        time.sleep(0.5)
    ok = pump(END)
    try:
        s.sendall(b'exit\r\n')
    finally:
        s.close()
    if not ok:
        raise RuntimeError('timed out before %s' % END)
    return bytes(got)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--host', default='10.42.0.2')
    ap.add_argument('--port', type=int, default=23)
    ap.add_argument('--ab-host')
    ap.add_argument('--ab-ntp')
    ap.add_argument('--ab-url')
    ap.add_argument('--timeout', type=int, default=900)
    ap.add_argument('--save')
    ap.add_argument('--transcript')
    ap.add_argument('--json', action='store_true')
    a = ap.parse_args(argv)
    try:
        if a.transcript:
            raw = open(a.transcript, 'rb').read()
        else:
            raw = run_telnet(a.host, a.port, commands(a.ab_host, a.ab_ntp, a.ab_url), a.timeout)
            if a.save:
                open(a.save, 'wb').write(raw)
    except (OSError, ValueError, RuntimeError) as e:
        print('bench-cogs-offload-ab: %s' % e, file=sys.stderr)
        return 2
    rows, fails = score(parse(normalize(raw)))
    if a.json:
        print(json.dumps({'rows': rows, 'failures': fails}, indent=1))
    else:
        print(table(rows))
        for f in fails:
            print('FAIL ' + f)
        print('bench-cogs-offload-ab: %s' % ('PASS' if not fails else 'FAIL'))
    return 0 if not fails else 1


if __name__ == '__main__':
    sys.exit(main())
