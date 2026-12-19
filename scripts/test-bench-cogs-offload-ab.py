#!/usr/bin/env python3
"""A2-1768 HOST unit test for scripts/bench-cogs-offload-ab.py and the guest
script scripts/cogs-ab-bench.msh: transcript parsing (maux high-bit/CR text,
telnet IAC), A/B scoring, parity and refusal rules, the WOZIX_NO_OFFLOAD
toggle, the command builder's guard, and the no-serial host guard.
No network, no guest; exit 0 iff every check passes."""
import importlib.util
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    'bench', os.path.join(ROOT, 'scripts', 'bench-cogs-offload-ab.py'))
bench = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bench)

checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('FAIL ' + what)


DIG = 'a' * 64
GOOD = '\n'.join([
    'msh$ . /root/cogs-ab-bench.msh',
    '@@AB sha-motd on', DIG + '  /etc/motd', 'real 0.40  user 0.10  sys 0.00', '@@RC 0',
    '@@AB sha-big on', 'b' * 64 + '  /bin/msh.real', 'real 1.20  user 0.30  sys 0.00', '@@RC 0',
    '@@AB rand on', 'real 0.20  user 0.05  sys 0.00', '@@RC 0',
    '@@AB sha-motd off', DIG + '  /etc/motd', 'real 1.00  user 0.90  sys 0.00', '@@RC 0',
    '@@AB sha-big off', 'b' * 64 + '  /bin/msh.real', 'real 6.00  user 5.80  sys 0.00', '@@RC 0',
    '@@AB rand off', 'real 0.80  user 0.70  sys 0.00', '@@RC 0',
    '@@AB cogsfetch-refuse off',
    'cogsfetch: off (WOZIX_NO_OFFLOAD is set); the fetch runs on the A2CoGS card', '@@RC 1',
    '@@AB-END', 'msh$'])

# 1. maux text on the wire: bit 7 set, CR line ends, plus a telnet IAC
wire = bytes(0x8D if c == '\n' else ord(c) | 0x80 for c in GOOD)
lines = bench.normalize(wire)
check('@@AB sha-motd on' in lines, 'high-bit/CR text normalizes to plain lines')


class FakeSock:
    def __init__(self):
        self.sent = b''

    def sendall(self, b):
        self.sent += b


fs = FakeSock()
data = bench.strip_iac(bytes([255, 251, 1]) + b'msh$ ' + bytes([255, 253, 24]), fs)
check(data == b'msh$ ', 'IAC negotiation is stripped from the data')
check(fs.sent == bytes([255, 254, 1, 255, 252, 24]), 'WILL -> DONT, DO -> WONT')

# 2. parse + score the good transcript
res = bench.parse(lines)
check(res[('sha-motd', 'on')]['real'] == 0.40 and res[('sha-motd', 'off')]['real'] == 1.00,
      'real seconds parsed per mode')
check(res[('sha-motd', 'on')]['out'] == [DIG + '  /etc/motd'], 'command output kept, time line not')
check(res[('cogsfetch-refuse', 'off')]['rc'] == 1, 'rc parsed')
rows, f = bench.score(res)
by = {r['case']: r for r in rows}
check(not f, 'good transcript scores clean (%s)' % f)
check(by['sha-big']['speedup'] == 5.0, 'speedup = off/on (6.00/1.20)')
check(by['sha-motd']['parity'] is True and by['rand']['parity'] is None,
      'parity judged only for deterministic cases')
check('5.00x' in bench.table(rows), 'table shows the speedup')

# 3. a digest that differs on/off is a parity failure
bad = GOOD.replace(DIG + '  /etc/motd', 'f' * 64 + '  /etc/motd', 1)
_, f = bench.score(bench.parse(bench.normalize(bad)))
check(any('sha-motd: output differs' in x for x in f), 'parity mismatch is reported')

# 4. cogsfetch must refuse (rc 1) with the switch off
bad = GOOD.replace('@@RC 1', '@@RC 0')
_, f = bench.score(bench.parse(bench.normalize(bad)))
check(any('cogsfetch-refuse' in x for x in f), 'a cogsfetch that does not refuse is a failure')

# 5. a missing mandatory case fails
bad = '\n'.join(l for l in GOOD.split('\n') if 'rand' not in l)
_, f = bench.score(bench.parse(bench.normalize(bad)))
check(any('rand: case missing' in x for x in f), 'a missing case is reported')

# 6. the toggle: the guest script exports (msh drops VAR=x cmd prefixes),
#    unsets for the ON pass, and stays under msh's ~2 KiB slurp ceiling
guest = open(os.path.join(ROOT, 'scripts', 'cogs-ab-bench.msh')).read()
check('export WOZIX_NO_OFFLOAD=1' in guest and 'unset WOZIX_NO_OFFLOAD' in guest,
      'guest script toggles WOZIX_NO_OFFLOAD with export/unset')
check(not any(l.startswith('WOZIX_NO_OFFLOAD=1 ') for l in guest.split('\n')),
      'guest script never uses the dropped VAR=x cmd prefix form')
check(len(guest.encode()) <= 2048, 'guest script <= 2 KiB (%d B)' % len(guest.encode()))
check('for m in on off' in guest, 'ON pass runs before OFF')

# 7. the command builder: optional exports, then the sourced bench; no injection
c = bench.commands('example.com', None, 'https://example.com/')
check(c == ['export AB_HOST=example.com', 'export AB_URL=https://example.com/',
            '. /root/cogs-ab-bench.msh'], 'commands: exports then source')
try:
    bench.commands('x; rm -rf /', None, None)
    check(False, 'unsafe AB value rejected')
except ValueError:
    check(True, 'unsafe AB value rejected')

# 8. never a serial device
for h in ('/dev/ttyUSB0', 'dev/ttyUSB0'):
    try:
        bench.run_telnet(h, 23, [], 1)
        check(False, 'device path refused: ' + h)
    except ValueError:
        check(True, 'device path refused: ' + h)

print('test-bench-cogs-offload-ab: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
