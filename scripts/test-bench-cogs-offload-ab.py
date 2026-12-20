#!/usr/bin/env python3
"""A2-1768/A2-1825 HOST unit test for scripts/bench-cogs-offload-ab.py and the
guest script scripts/cogs-ab-bench.msh: manifest-driven required records,
@@AB-BEGIN/@@AB-END and @@ABC card-probe validation, duplicate/malformed/
truncated records, independent SHA-256 digests, refusal reasons, backend
provenance, alternating repeats, the telnet wire handling (maux high-bit/CR
text, IAC) and the command builder's guard.  No network, no guest; exit 0
iff every check passes."""
import contextlib
import importlib.util
import io
import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
spec = importlib.util.spec_from_file_location(
    'bench', os.path.join(ROOT, 'scripts', 'bench-cogs-offload-ab.py'))
bench = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = bench
spec.loader.exec_module(bench)

checks = fails = 0
TMPDIR = tempfile.mkdtemp(prefix='a2-1825-test-')
TMP = os.path.join(TMPDIR, 'transcript.txt')

DIG = 'a' * 64
DIG2 = 'b' * 64
SHA_ARGV = ['--known-sha', '/etc/motd=' + DIG, '--known-sha', '/bin/msh.real=' + DIG2]
REFUSAL = 'cogsfetch: off (WOZIX_NO_OFFLOAD is set); the fetch runs on the A2CoGS card'


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print('FAIL ' + what)


def case(c, mode, out=(), real=None, rc=0):
    lines = ['@@AB %s %s' % (c, mode)] + list(out)
    if real is not None:
        lines.append('real %.2f  user 0.10  sys 0.00' % real)
    lines.append('@@RC %d' % rc)
    return lines


def build(blocks=1, probe=(0, 0), host=None, ntp=None, url=None,
          digest=None, digest2=None):
    """The canonical transcript: sha-motd/sha-big/rand both modes, plus the
    optional host/timesync/https cases and the cogsfetch refusal."""
    digest = digest or DIG
    digest2 = digest2 or DIG2
    out = ['msh$ . /root/cogs-ab-bench.msh']
    for r in range(blocks):
        out.append('@@AB-BEGIN')
        for mode, prc in (('on', probe[0]), ('off', probe[1])):
            out.append('@@ABC %s card' % mode)
            if prc == 0:
                out.append('@@RC 0')
            else:
                out += ['cogsctl: no CoGS found', '@@RC %d' % prc]
            onp = mode == 'on'
            out += case('sha-motd', mode, [digest + '  /etc/motd'],
                        real=0.40 if onp else 1.00)
            out += case('sha-big', mode, [digest2 + '  /bin/msh.real'],
                        real=1.20 if onp else 6.00)
            out += case('rand', mode, real=0.20 if onp else 0.80)
            if host:
                out += case('host', mode, ['10.42.0.9'], real=0.10 if onp else 0.30)
            if ntp:
                line = '2026-12-18 21:00:00' if onp else '2026-12-18 21:00:05'
                out += case('timesync', mode, [line], real=0.05 if onp else 0.25)
            if url:
                if onp:
                    out += case('https', mode, ['HTTP/1.1 200 OK'], real=0.15)
                else:
                    out += case('https', mode,
                                ['httpget: https needs the A2CoGS card '
                                 '(WOZIX_NO_OFFLOAD is set)'], real=0.20, rc=1)
            if not onp:
                out += case('cogsfetch-refuse', 'off', [REFUSAL], rc=1)
        out.append('@@AB-END')
    out.append('msh$ ')
    return '\n'.join(out)


def run(text, argv=(), expect=None):
    """Write text, run main() with --transcript ... --json, return (rc, json)."""
    with open(TMP, 'w') as f:
        f.write(text)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        rc = bench.main(['--transcript', TMP, '--json'] + list(argv))
    try:
        data = json.loads(buf.getvalue())
    except ValueError:
        data = None
    if expect is not None:
        check(rc == expect, 'exit %s (want %s) argv=%s' % (rc, expect, argv))
    return rc, data


def fail_text(data):
    return '\n'.join(data['failures']) if data else ''


# ---------------------------------------------------------------- 1. good run
rc, j = run(build(), SHA_ARGV, expect=0)
check(j and not j['failures'], 'canonical transcript scores clean')
by = {r['case']: r for r in j['rows']}
check(by['sha-big']['speedup_mean'] == 5.0, 'speedup_mean = off/on (6.00/1.20)')
check(by['sha-motd']['parity'] is True, 'parity judged for the deterministic cases')
check(by['rand']['parity'] is None, 'no parity claim for the timing-only cases')
check(by['sha-motd']['backend'] == {'on': 'soft', 'off': 'soft'},
      'sha cases are software controls both ways')
check(by['rand']['backend'] == {'on': 'cogs', 'off': 'soft'},
      'rand ON declares the card backend when the probe saw one')
check(j['meta']['digests_verified'] is True and not j['meta']['fallbacks'],
      'digests verified, no fallbacks')
check(any('backend' in l for l in bench.table(j['rows'], j['meta']).splitlines()),
      'table shows backend provenance')

# optional cases appear only when their export is requested
rc, j = run(build(host='a', ntp='b', url='c'),
            SHA_ARGV + ['--ab-host', 'h.example', '--ab-ntp', 'n.example',
                        '--ab-url', 'https://x.example/'], expect=0)
check(j and len(j['rows']) == 7, 'optional cases are scored when declared')
rc, j = run(build(host='a'), SHA_ARGV, expect=0)
check(j and 'host' not in [r['case'] for r in j['rows']] and not j['failures'],
      'registered extra records are validated but not required or scored')

# extra registered records are allowed but not required
rc, j = run(build(host='a'), SHA_ARGV + ['--ab-host', 'h.example'], expect=0)
check(j and not j['failures'], 'declared optional case present and scored')

# ------------------------------------------------------- 2. wire normalization
wire = bytes(0x8D if c == '\n' else ord(c) | 0x80 for c in build())
lines = bench.normalize(wire)
check('@@AB sha-motd on' in lines, 'high-bit/CR text normalizes to plain lines')
check('@@AB-BEGIN' in lines and '@@AB-END' in lines, 'block markers survive the wire')


class FakeSock(object):
    def __init__(self):
        self.sent = b''

    def sendall(self, b):
        self.sent += b


fs = FakeSock()
data = bench.strip_iac(bytes([255, 251, 1]) + b'msh$ ' + bytes([255, 253, 24]), fs)
check(data == b'msh$ ', 'IAC negotiation is stripped from the data')
check(fs.sent == bytes([255, 254, 1, 255, 252, 24]), 'WILL -> DONT, DO -> WONT')

# ------------------------------------------------- 3. structural negatives
rc, j = run(build().replace('@@AB-BEGIN\n', '', 1), SHA_ARGV, expect=1)
check('no @@AB-BEGIN' in fail_text(j), 'missing start marker fails')

rc, j = run(build().replace('@@AB-END\n', '', 1), SHA_ARGV, expect=1)
check('truncated' in fail_text(j) and 'no @@AB-END' in fail_text(j),
      'a cut-off capture (no end marker) fails')

text = build().replace('@@RC 0\n@@AB sha-big on', '@@AB sha-big on', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('before its @@RC' in fail_text(j), 'a record without its @@RC is truncated')

rc, j = run(build() + '\n@@AB sha-motd on\n@@RC 0\n', SHA_ARGV, expect=1)
check('before @@AB-BEGIN' in fail_text(j) or 'without @@AB-BEGIN' in fail_text(j),
      'a record after the final @@AB-END fails')

rc, j = run(build().replace('@@AB sha-big on', '@@AB sha-big maybe', 1), SHA_ARGV, expect=1)
check('malformed record line' in fail_text(j), 'a malformed @@AB line fails')

rc, j = run(build().replace('@@RC 0', '@@RC zero', 1), SHA_ARGV, expect=1)
check('malformed @@RC' in fail_text(j), 'a non-numeric @@RC fails')

rc, j = run(build().replace('@@RC 1\n@@AB-END', '@@RC 1 @@AB-END', 1), SHA_ARGV, expect=1)
check('malformed @@RC' in fail_text(j), 'trailing junk on @@RC fails')

rc, j = run(build().replace('real 1.20  user 0.10  sys 0.00', 'real soon now', 1),
            SHA_ARGV, expect=1)
check('malformed time line' in fail_text(j), 'a truncated time line fails')

text = build().replace('@@AB sha-big on', '@@AB sha-big on\n@@AB sha-big on', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('duplicate record' in fail_text(j), 'a duplicated (case, mode) record fails')

text = build().replace('@@AB sha-motd off', '@@AB bogus off', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('unknown case' in fail_text(j), 'an unregistered case name fails')

text = build()
for chunk in ('@@AB sha-big on\n' + DIG2 + '  /bin/msh.real\nreal 1.20  user 0.10  sys 0.00\n@@RC 0\n',
              '@@AB sha-big off\n' + DIG2 + '  /bin/msh.real\nreal 6.00  user 0.10  sys 0.00\n@@RC 0\n'):
    assert chunk in text, chunk
    text = text.replace(chunk, '', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('sha-big: case missing' in fail_text(j), 'a missing case fails')

lines = build().split('\n')
i = lines.index('real 0.40  user 0.10  sys 0.00')
text = '\n'.join(lines[:i] + ['real 0.40  user 0.10  sys 0.00']
                 + lines[i + 1:]).replace('@@AB rand on\nreal 0.20  user 0.10  sys 0.00\n@@RC 0\n', '', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('rand: mode on missing' in fail_text(j), 'a missing mode fails')

# unknown extra case before BEGIN is a structure problem
rc, j = run('@@AB-BEGIN\n@@RC 0\n', SHA_ARGV, expect=1)
check(any('@@RC without an open record' in x or 'malformed' in x for x in j['failures']),
      'a stray @@RC fails')

# ------------------------------------------------------ 4. digest validation
rc, j = run(build(digest='f' * 64), SHA_ARGV, expect=1)
check('!= independent' in fail_text(j), 'a digest that disagrees with --known-sha fails')

rc, j = run(build(), ['--known-sha', '/etc/motd=' + DIG], expect=1)
check('no independent digest' in fail_text(j),
      'a missing independent digest fails (silent ON==OFF equality is not enough)')

rc, j = run(build(), [], expect=1)
check('no independent digest' in fail_text(j), 'default run demands independent digests')

rc, j = run(build(), ['--no-digest-check'], expect=0)
check(j['meta']['digests_verified'] is False, '--no-digest-check records unverified digests')

with open(os.path.join(TMPDIR, 'hostfile'), 'wb') as f:
    f.write(b'digest source\n')
rc, j = run(build(digest=__import__('hashlib').sha256(b'digest source\n').hexdigest()),
            ['--known-sha-file', '/etc/motd=' + os.path.join(TMPDIR, 'hostfile'),
             '--known-sha', '/bin/msh.real=' + DIG2], expect=0)
check(j and not j['failures'], '--known-sha-file computes the digest host-side')

rc, j = run(build().replace(DIG + '  /etc/motd', DIG + '  /etc/other', 1), SHA_ARGV, expect=1)
check('no digest line' in fail_text(j), 'a digest line naming another file fails')

rc, j = run(build().replace(DIG + '  /etc/motd', 'abc  /etc/motd', 1), SHA_ARGV, expect=1)
check('no digest line' in fail_text(j), 'a malformed digest fails')

rc, j = run(build(), SHA_ARGV + ['--known-sha', '/etc/motd=' + 'x' * 64], expect=2)
check(rc == 2, 'a bad --known-sha value is a usage error')

# ------------------------------------------------------- 5. refusal reasons
rc, j = run(build().replace('@@RC 1\n@@AB-END', '@@RC 0\n@@AB-END', 1), SHA_ARGV, expect=1)
check('must refuse with rc 1' in fail_text(j), 'a card-only command that succeeds fails')

text = build().replace(REFUSAL, 'cogsfetch: something else happened')
rc, j = run(text, SHA_ARGV, expect=1)
check('refusal reason does not match' in fail_text(j), 'a wrong refusal reason fails')

rc, j = run(text, SHA_ARGV + ['--refuse-reason', 'something else happened'], expect=0)
check(j and not j['failures'], '--refuse-reason overrides the expected diagnostic')

rc, j = run(build(url='x'), SHA_ARGV + ['--ab-url', 'https://x.example/'], expect=0)
check(j and not j['failures'], 'https OFF refusal is checked with its reason')

text = build(url='x').replace('httpget: https needs the A2CoGS card (WOZIX_NO_OFFLOAD is set)',
                              'httpget: https needs the A2CoGS card')
rc, j = run(text, SHA_ARGV + ['--ab-url', 'https://x.example/'], expect=1)
check('refusal reason does not match' in fail_text(j),
      'an https refusal without the switch reason fails')

# ------------------------------------------------- 6. card / fallback provenance
rc, j = run(build(probe=(1, 1)), SHA_ARGV, expect=1)
check('no A2CoGS card (declared --card present)' in fail_text(j),
      'default --card present rejects a no-card transcript')

rc, j = run(build(probe=(1, 1)), SHA_ARGV + ['--card', 'none'], expect=0)
check(j and not j['failures'], '--card none explicitly scores a no-card (sim) run')
by = {r['case']: r for r in j['rows']}
check(by['rand']['backend']['on'] == 'soft-fallback',
      'a no-card ON record is provenance soft-fallback, never cogs')
check('rand repeat 0' in j['meta']['fallbacks'], 'fallbacks are reported in the meta')

rc, j = run(build(probe=(0, 0)), SHA_ARGV + ['--card', 'none'], expect=1)
check('a card answered but --card none was declared' in fail_text(j),
      'declaring no card while one answers fails')

text = build(ntp='n').replace('2026-12-18 21:00:00', 'timesync: no A2CoGS clock available')
rc, j = run(text, SHA_ARGV + ['--ab-ntp', 'n.example'], expect=1)
check('card answered but the record shows the 65C02 fallback' in fail_text(j),
      'fallback masquerading as CoGS (card present, no-clock diagnostic) fails')

rc, j = run(build(probe=(127, 127)), SHA_ARGV + ['--card', 'none'], expect=1)
check('probe could not run' in fail_text(j), 'a probe that cannot run fails (127)')

text = build().replace('@@ABC on card\n@@RC 0\n', '@@ABC on card\n', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('truncated' in fail_text(j) or 'no @@RC' in fail_text(j) or 'missing' in fail_text(j),
      'a probe without its rc fails')

text = build().replace('@@ABC off card\n@@RC 0\n', '', 1)
rc, j = run(text, SHA_ARGV, expect=1)
check('card probe repeat 0 off: missing' in fail_text(j),
      'a missing off probe fails even with --card present')

# ---------------------------------------------------------- 7. repeats
rc, j = run(build(blocks=1), SHA_ARGV + ['--repeats', '2'], expect=1)
check('expected 2' in fail_text(j), 'fewer blocks than --repeats fails')

rc, j = run(build(blocks=2), SHA_ARGV + ['--repeats', '1'], expect=1)
check('expected 1' in fail_text(j), 'more blocks than --repeats fails')

rc, j = run(build(blocks=2), SHA_ARGV + ['--repeats', '2'], expect=0)
check(j and not j['failures'], 'alternating ON/OFF repeats score clean')
check(j and all(len(r['speedup']) == 2 for r in j['rows'] if r['case'] != 'cogsfetch-refuse'),
      'per-repeat speedups are reported')
check(j and j['meta']['repeats'] == 2, 'meta records the repeat count')
text = build(blocks=2).replace('@@AB rand on\nreal 0.20  user 0.10  sys 0.00\n@@RC 0\n',
                               '', 1)
rc, j = run(text, SHA_ARGV + ['--repeats', '2'], expect=1)
check('rand: mode on missing in repeat 0' in fail_text(j),
      'an incomplete repeat is named in the failure')

# ------------------------------------------------- 8. manifest from options
rc, j = run(build(), SHA_ARGV + ['--cases', 'sha-motd,rand'], expect=0)
check(j and [r['case'] for r in j['rows']] == ['sha-motd', 'rand'],
      '--cases selects the required rows')
rc, j = run(build(), SHA_ARGV + ['--cases', 'sha-motd,rand,sha-big'], expect=0)
check(j and not j['failures'], '--cases accepts the base set explicitly')
rc, j = run(build(), SHA_ARGV + ['--cases', 'bogus'], expect=2)
check(rc == 2, 'an unknown --cases name is a usage error')

rc, j = run(build(), SHA_ARGV + ['--skip-cases', 'rand'], expect=0)
check(j and 'rand' not in [r['case'] for r in j['rows']],
      '--skip-cases drops a required case')

rc, j = run(build(), SHA_ARGV + ['--cases', 'host', '--ab-host', 'h.example'], expect=1)
check('sha-motd' in fail_text(j) or 'case missing' in fail_text(j),
      '--cases narrows the manifest')
rc, j = run(build(), SHA_ARGV + ['--cases', 'host'], expect=2)
check(rc == 2, '--cases host without --ab-host is a usage error')
rc, j = run(build(), SHA_ARGV + ['--ab-url', 'http://x.example/'], expect=2)
check(rc == 2, '--ab-url must be https (the https case is card-only)')
rc, j = run(build(), SHA_ARGV + ['--modes', 'on,sideways'], expect=2)
check(rc == 2, 'an invalid --modes value is a usage error')

rc, j = run(build(), SHA_ARGV + ['--modes', 'on'], expect=0)
check(j and not j['failures'],
      '--modes on requires only the ON records (OFF records stay informational)')
rc, j = run(build().replace('sha-motd on', 'sha-motd onX', 1), SHA_ARGV, expect=1)
check('malformed record line' in fail_text(j), 'a mode-mangled marker fails')

# ------------------------------------------------------------- 9. commands()
c = bench.commands('example.com', None, 'https://example.com/')
check(c == ['export AB_HOST=example.com', 'export AB_URL=https://example.com/',
            '. /root/cogs-ab-bench.msh'], 'commands: exports then source')
c = bench.commands(None, None, None, repeats=3)
check(c == ['. /root/cogs-ab-bench.msh'] * 3, 'commands: --repeats sources N times')
try:
    bench.commands('x; rm -rf /', None, None)
    check(False, 'unsafe AB value rejected')
except ValueError:
    check(True, 'unsafe AB value rejected')

# --------------------------------------------------------- 10. guest script
guest = open(os.path.join(ROOT, 'scripts', 'cogs-ab-bench.msh')).read()
check('echo "@@AB-BEGIN"' in guest and 'echo "@@AB-END"' in guest,
      'guest script brackets every run with BEGIN/END markers')
check('@@ABC $m card' in guest and 'cogsctl ping' in guest,
      'guest script probes the card per mode')
check('export WOZIX_NO_OFFLOAD=1' in guest and 'unset WOZIX_NO_OFFLOAD' in guest,
      'guest script toggles WOZIX_NO_OFFLOAD with export/unset')
check(not any(l.startswith('WOZIX_NO_OFFLOAD=1 ') for l in guest.split('\n')),
      'guest script never uses the dropped VAR=x cmd prefix form')
check(len(guest.encode()) <= 4096, 'guest script <= 4096 B (%d B)' % len(guest.encode()))
check('for m in on off' in guest, 'ON pass runs before OFF')
check(guest.index('echo "@@AB-BEGIN"') < guest.index('for m in on off')
      < guest.index('echo "@@AB-END"'),
      'BEGIN precedes the loop and END follows it')

# ------------------------------------------------------------ 11. no serial
for h in ('/dev/ttyUSB0', 'dev/ttyUSB0'):
    try:
        bench.run_telnet(h, 23, [], 1)
        check(False, 'device path refused: ' + h)
    except ValueError:
        check(True, 'device path refused: ' + h)

print('test-bench-cogs-offload-ab: %d checks, %d failed' % (checks, fails))
sys.exit(1 if fails else 0)
