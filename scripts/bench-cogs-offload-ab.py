#!/usr/bin/env python3
"""bench-cogs-offload-ab.py -- A2-1768/A2-1825 A2CoGS Slot-6 offload A/B over telnet.

Drives /root/cogs-ab-bench.msh on a booted Wozix card through inetd's
telnet (port 23 on the W5100; default 10.42.0.2) and prints a matched
A/B table: each case once with the card path ON and once with
WOZIX_NO_OFFLOAD=1 (the bench script exports it -- msh drops `VAR=x cmd`
prefix assignments).  Deterministic cases (sha256sum, host) must print
the same bytes both ways; the refusals must come back with the expected
reason.  NEVER opens a serial device: the transport is TCP only.

A2-1825 hardening: the required (case, mode) records are derived from
the CLI (--cases/--skip-cases/--modes and the optional AB_HOST/AB_NTP/
AB_URL exports), every transcript must carry @@AB-BEGIN ... @@AB-END
block markers and a per-mode card probe (@@ABC), sha256sum results are
checked against an independent digest (--known-sha), refusals are
checked against the reason pattern (--refuse-reason), and every row
carries backend provenance (cogs / soft / soft-fallback / refused).
--repeats N sends the bench N times (ON, OFF, ON, OFF, ...) and scores
each repeat plus the aggregate.  Truncated, duplicated, malformed or
fallback-only transcripts fail.

usage: bench-cogs-offload-ab.py [--host 10.42.0.2] [--port 23]
           [--ab-host NAME] [--ab-ntp HOST] [--ab-url https://...]
           [--cases a,b] [--skip-cases c] [--modes on,off]
           [--repeats N] [--known-sha PATH=HEX] [--known-sha-file PATH=FILE]
           [--no-digest-check] [--refuse-reason REGEX] [--card present|none]
           [--timeout 900] [--save LOG] [--json]
       bench-cogs-offload-ab.py --transcript LOG [same scoring options]
       bench-cogs-offload-ab.py --self-test

Exit 0: every required record is present, well-formed and passed its
checks; 1: a check failed, a record is missing/duplicated or the
transcript is truncated; 2: usage / connect / self-test error.
"""
import argparse
import hashlib
import json
import os
import re
import socket
import subprocess
import sys
import time

# A2-1814: /etc/profile PS1 on the card; older images print msh$
PROMPTS = ('msh$', 'a2e0$')
BEGIN = '@@AB-BEGIN'
END = '@@AB-END'

# The case registry: what each record in cogs-ab-bench.msh is and what the
# scorer must demand of it.  `backend` is the expected path per mode:
# 'cogs' = the A2CoGS card is the point of the ON pass, 'soft' = the 65C02
# path is the point (sha256sum has no card path at all), 'refused' = the
# tool must refuse with a reason.  `option` ties an optional case to the
# export that makes the guest script run it.
CASES = {
    'sha-motd': {'modes': ('on', 'off'), 'parity': True, 'timed': True,
                 'digest': '/etc/motd', 'backend': {'on': 'soft', 'off': 'soft'}},
    'sha-big': {'modes': ('on', 'off'), 'parity': True, 'timed': True,
                'digest': '/bin/msh.real', 'backend': {'on': 'soft', 'off': 'soft'}},
    'rand': {'modes': ('on', 'off'), 'timed': True,
             'backend': {'on': 'cogs', 'off': 'soft'}},
    'host': {'modes': ('on', 'off'), 'parity': True, 'timed': True,
             'option': 'ab_host', 'backend': {'on': 'cogs', 'off': 'soft'}},
    'timesync': {'modes': ('on', 'off'), 'timed': True, 'option': 'ab_ntp',
                 'backend': {'on': 'cogs', 'off': 'soft'},
                 'fallback': r'no A2CoGS clock available'},
    'https': {'modes': ('on', 'off'), 'timed': True, 'option': 'ab_url',
              'refuse_off': True, 'backend': {'on': 'cogs', 'off': 'refused'},
              'fallback': r'no A2CoGS card'},
    'cogsfetch-refuse': {'modes': ('off',), 'timed': False, 'refuse_off': True,
                         'backend': {'off': 'refused'}},
}
# Cases every run includes, regardless of the optional exports.
BASE_CASES = ('sha-motd', 'sha-big', 'rand')
# A cogs-expected ON record that prints this line fell back even though the
# probe may have seen a card: that is the masquerade the scorer rejects.
FALLBACK_RE = re.compile(r'no A2CoGS (?:card|clock)')

AB_RE = re.compile(r'^@@AB (\S+) (on|off)\s*$')
PROBE_RE = re.compile(r'^@@ABC (on|off) card\s*$')
RC_RE = re.compile(r'^@@RC (-?\d+)\s*$')
TIME_RE = re.compile(r'^real\s+([\d.]+)\s+user\s+([\d.]+)\s+sys\s+([\d.]+)\s*$')
REAL_HEAD_RE = re.compile(r'^real\b')
DIGEST_RE = re.compile(r'^([0-9a-fA-F]{64})\s+(\S.*)$')


def normalize(raw):
    """Bytes or str from the wire -> clean lines: 7-bit, CR/LF folded."""
    if isinstance(raw, bytes):
        raw = bytes(b & 0x7F for b in raw).decode('ascii', 'replace')
    raw = raw.replace('\r\n', '\n').replace('\r', '\n')
    return [l.rstrip() for l in raw.split('\n')]


class Parsed(object):
    """The transcript structure: records, blocks, probes and problems."""

    def __init__(self):
        self.records = {}       # (case, mode, repeat) -> record dict
        self.order = []         # keys in transcript order
        self.problems = []      # structural failures (truncation, malformed)
        self.blocks = []        # [{'probes': {mode: rc}, 'records': [keys],
        #                          'ended': bool, 'line': int}]
        self.begin = None       # line of the first @@AB-BEGIN
        self.ends = 0           # @@AB-END markers seen

    def add_problem(self, line, what):
        self.problems.append('%s (line %d)' % (what, line))

    def card(self, repeat, mode):
        """Probe result for (repeat, mode): 0/1/None."""
        if 0 <= repeat < len(self.blocks):
            return self.blocks[repeat]['probes'].get(mode)
        return None


def _rname(rec):
    return ('%s %s' % (rec['case'], rec['mode'])) if rec['kind'] == 'case' \
        else ('card probe %s' % rec['mode'])


def parse(lines):
    """Transcript lines -> Parsed.  Never raises: structural issues land in
    Parsed.problems so score() reports them all at once."""
    p = Parsed()
    cur = None          # open record
    cur_block = None    # open block
    for no, line in enumerate(lines, 1):
        if line.startswith(BEGIN):
            if cur is not None:
                p.add_problem(no, 'record %s: %s before its @@RC'
                              % (_rname(cur), BEGIN))
                cur = None
            if cur_block is not None and not cur_block['ended']:
                p.add_problem(no, 'repeat %d: %s before %s'
                              % (len(p.blocks), BEGIN, END))
                cur_block = None
            cur_block = {'probes': {}, 'records': [], 'ended': False, 'line': no}
            p.blocks.append(cur_block)
            if p.begin is None:
                p.begin = no
            continue
        if line.startswith(END):
            if cur is not None:
                p.add_problem(no, 'record %s: %s before its @@RC (truncated)'
                              % (_rname(cur), END))
                cur = None
            if cur_block is None:
                p.add_problem(no, '%s without %s' % (END, BEGIN))
            else:
                cur_block['ended'] = True
                cur_block = None
            p.ends += 1
            continue
        if line.startswith('@@AB'):
            if cur is not None:
                p.add_problem(no, 'record %s: next marker before its @@RC'
                              % _rname(cur))
            m = PROBE_RE.match(line)
            if m:
                if cur_block is None:
                    p.add_problem(no, 'card probe %s before %s' % (m.group(1), BEGIN))
                cur = {'kind': 'probe', 'mode': m.group(1), 'out': [], 'rc': None,
                       'line': no, 'block': cur_block}
                continue
            m = AB_RE.match(line)
            if not m:
                p.add_problem(no, 'malformed record line: %r' % line)
                cur = None
                continue
            case, mode = m.group(1), m.group(2)
            if cur_block is None:
                p.add_problem(no, 'record %s %s before %s' % (case, mode, BEGIN))
            repeat = len(p.blocks) - 1 if p.blocks else 0
            key = (case, mode, repeat)
            if key in p.records:
                p.add_problem(p.records[key]['line'],
                              'duplicate record %s %s (repeat %d)'
                              % (case, mode, repeat))
            cur = {'kind': 'case', 'case': case, 'mode': mode, 'repeat': repeat,
                   'out': [], 'real': None, 'user': None, 'sys': None, 'rc': None,
                   'line': no, 'block': cur_block}
            p.records[key] = cur
            p.order.append(key)
            if cur_block is not None:
                cur_block['records'].append(key)
            continue
        m = RC_RE.match(line)
        if m:
            if cur is None:
                p.add_problem(no, '@@RC without an open record')
                continue
            cur['rc'] = int(m.group(1))
            if cur['kind'] == 'probe':
                if cur['block'] is not None:
                    cur['block']['probes'][cur['mode']] = cur['rc']
            cur = None
            continue
        if line.startswith('@@RC'):
            p.add_problem(no, 'malformed @@RC line: %r' % line)
            continue
        if cur is None:
            continue
        m = TIME_RE.match(line)
        if m:
            cur['real'], cur['user'], cur['sys'] = (float(x) for x in m.groups())
            continue
        if REAL_HEAD_RE.match(line):
            p.add_problem(no, 'malformed time line: %r' % line)
            continue
        if line.strip():
            cur['out'].append(line)
    if cur is not None:
        p.add_problem(len(lines), 'record %s: truncated, no @@RC' % _rname(cur))
    if cur_block is not None:
        p.add_problem(len(lines), 'repeat %d: truncated, no %s'
                      % (len(p.blocks), END))
    if p.begin is None and (p.records or p.ends):
        p.problems.append('transcript has no %s' % BEGIN)
    return p


class Manifest(object):
    """The exact required (case, mode) set derived from the CLI options."""

    def __init__(self, cases, modes, repeats=1, known_sha=None, digests=None,
                 verify_digest=True, refuse_re=None, card='present'):
        self.cases = cases                  # ordered tuple of case names
        self.modes = tuple(modes)
        self.repeats = repeats
        self.known_sha = dict(known_sha or {})   # guest path -> hex digest
        self.digests = dict(digests or {})       # guest path -> host file
        self.verify_digest = verify_digest
        self.refuse_re = re.compile(refuse_re or r'WOZIX_NO_OFFLOAD')
        self.card = card

    def required(self):
        """[(case, mode)] in report order; cogsfetch-refuse is off-only."""
        out = []
        for case in self.cases:
            for mode in CASES[case]['modes']:
                if mode in self.modes:
                    out.append((case, mode))
        return out


def build_manifest(a):
    """argparse.Namespace -> Manifest; raises ValueError on contradictions."""
    known = {}
    digests = {}
    for item in a.known_sha or []:
        path, sep, val = item.partition('=')
        if not sep or not path or not re.match(r'^[0-9a-fA-F]{64}$', val):
            raise ValueError('--known-sha wants PATH=64-hex (got %r)' % item)
        known[path] = val.lower()
    for item in a.known_sha_file or []:
        path, sep, src = item.partition('=')
        if not sep or not path or not src:
            raise ValueError('--known-sha-file wants PATH=HOSTFILE (got %r)' % item)
        try:
            with open(src, 'rb') as f:
                digests[path] = hashlib.sha256(f.read()).hexdigest()
        except OSError as e:
            raise ValueError('--known-sha-file %s: %s' % (src, e))
    for path in digests:
        known.setdefault(path, digests[path])

    selected = None
    if a.cases:
        selected = [c.strip() for c in a.cases.split(',') if c.strip()]
        bad = [c for c in selected if c not in CASES]
        if bad:
            raise ValueError('unknown --cases: %s' % ', '.join(bad))
    modes = [m.strip() for m in (a.modes or 'on,off').split(',') if m.strip()]
    if not modes or any(m not in ('on', 'off') for m in modes):
        raise ValueError('--modes wants a comma list of on/off')
    skip = [c.strip() for c in (a.skip_cases or '').split(',') if c.strip()]
    bad = [c for c in skip if c not in CASES]
    if bad:
        raise ValueError('unknown --skip-cases: %s' % ', '.join(bad))
    if a.repeats < 1 or a.repeats > 20:
        raise ValueError('--repeats must be 1..20')
    if a.card not in ('present', 'none'):
        raise ValueError('--card wants present or none')
    if a.ab_url and not a.ab_url.startswith('https://'):
        raise ValueError('--ab-url must be https:// (the https case is card-only)')

    if selected is None:
        cases = []
        for name in BASE_CASES + tuple(c for c in CASES if c not in BASE_CASES):
            opt = CASES[name].get('option')
            if opt and not getattr(a, opt):
                continue
            if name in skip:
                continue
            cases.append(name)
    else:
        cases = []
        for name in selected:
            if name in skip:
                continue
            opt = CASES[name].get('option')
            if opt and not getattr(a, opt):
                raise ValueError('--cases %s needs --%s' % (name, opt.replace('_', '-')))
            cases.append(name)
    if not cases:
        raise ValueError('no cases selected')
    return Manifest(cases, modes, repeats=a.repeats, known_sha=known,
                    digests=digests, verify_digest=not a.no_digest_check,
                    refuse_re=a.refuse_reason, card=a.card)


def digest_of(rec, path):
    """The sha256sum line <hex>  <path> for the expected guest path."""
    for line in rec['out']:
        m = DIGEST_RE.match(line)
        if m and m.group(2) == path:
            return m.group(1).lower(), None
    return None, 'no digest line for %s' % path


def backend_for(case, mode, probe, rec, conf):
    """Declared provenance for a record: cogs / soft / soft-fallback / refused."""
    want = CASES[case]['backend'].get(mode, 'soft')
    if want == 'refused':
        return 'refused'
    if want == 'soft':
        return 'soft'
    # want == 'cogs': the ON pass is supposed to use the card.
    if probe != 0:
        return 'soft-fallback'
    fallback = FALLBACK_RE.search('\n'.join(rec['out']))
    if fallback:
        return 'soft-fallback'
    return 'cogs'


def score(p, m):
    """Parsed + Manifest -> (rows, failures, meta)."""
    fails = list(p.problems)
    meta = {'repeats': m.repeats, 'card': m.card, 'fallbacks': [],
            'digests_verified': m.verify_digest, 'probes': []}
    need = m.required()
    for case in m.cases:
        if case in ('sha-motd', 'sha-big') and m.verify_digest:
            path = CASES[case]['digest']
            if path not in m.known_sha:
                fails.append('%s: no independent digest (--known-sha %s=HEX, '
                             '--known-sha-file %s=FILE or --no-digest-check)'
                             % (case, path, path))

    # 1. block structure and the card probes.
    if p.begin is None and not p.records:
        fails.append('transcript has no %s' % BEGIN)
    if len(p.blocks) != m.repeats:
        fails.append('expected %d @@AB-BEGIN block(s), found %d'
                     % (m.repeats, len(p.blocks)))
    for r, blk in enumerate(p.blocks):
        if not blk['ended']:
            # parse() already flagged truncation; keep one scorer-level line.
            if not any('truncated' in x for x in fails):
                fails.append('repeat %d: truncated, no %s' % (r, END))
        for mode in ('on', 'off'):
            rc = blk['probes'].get(mode)
            if rc is None:
                if mode in m.modes:
                    fails.append('card probe repeat %d %s: missing' % (r, mode))
                continue
            meta['probes'].append({'repeat': r, 'mode': mode, 'rc': rc})
            if rc == 0:
                state = 'present'
            elif rc == 1:
                state = 'absent'
            else:
                state = 'error'
                fails.append('card probe repeat %d %s: rc %d (probe could not run)'
                             % (r, mode, rc))
            if m.card == 'present' and state != 'present' and state != 'error':
                fails.append('card probe repeat %d %s: no A2CoGS card (declared '
                             '--card present)' % (r, mode))
            if m.card == 'none' and state == 'present':
                fails.append('card probe repeat %d %s: a card answered but '
                             '--card none was declared' % (r, mode))

    # 2. required records per repeat.
    for r in range(m.repeats):
        for case, mode in need:
            if (case, mode, r) not in p.records:
                if r == 0 and not any((case, mo, 0) in p.records for mo in ('on', 'off')):
                    fails.append('%s: case missing from the transcript' % case)
                else:
                    fails.append('%s: mode %s missing in repeat %d' % (case, mode, r))

    # 3. unknown cases and per-record checks.
    seen_cases = []
    for key in p.order:
        case, mode, r = key
        rec = p.records[key]
        if case not in CASES:
            fails.append('unknown case %r (not in the registry)' % case)
            continue
        if case not in seen_cases:
            seen_cases.append(case)
        conf = CASES[case]
        if conf.get('timed') and rec['real'] is None:
            fails.append('%s %s (repeat %d): no time line' % (case, mode, r))
        if rec['rc'] is None:
            continue                        # parse() flagged the truncation
        probed = p.card(r, mode)
        back = backend_for(case, mode, probed, rec, conf)
        if back == 'soft-fallback' and mode == 'on' and probed == 0:
            fails.append('%s on (repeat %d): the card answered but the record '
                         'shows the 65C02 fallback' % (case, r))
        if back == 'soft-fallback' and m.card == 'present':
            fails.append('%s on (repeat %d): ran the 65C02 fallback, not the '
                         'A2CoGS card' % (case, r))
        if back == 'soft-fallback':
            meta['fallbacks'].append('%s repeat %d' % (case, r))
        if conf.get('refuse_off') and mode == 'off':
            if rec['rc'] != 1:
                fails.append('%s off (repeat %d): must refuse with rc 1, got %s '
                             '(a card-only command silently succeeded?)'
                             % (case, r, rec['rc']))
            else:
                blob = '\n'.join(rec['out'])
                if not m.refuse_re.search(blob):
                    fails.append('%s off (repeat %d): refusal reason does not '
                                 'match /%s/ (got: %r)'
                                 % (case, r, m.refuse_re.pattern, blob))
        digest = None
        if 'digest' in conf:
            val, err = digest_of(rec, conf['digest'])
            if err:
                fails.append('%s %s (repeat %d): %s' % (case, mode, r, err))
            elif m.verify_digest:
                want = m.known_sha.get(conf['digest'])
                if want and val != want:
                    fails.append('%s %s (repeat %d): digest %s != independent %s'
                                 % (case, mode, r, val[:12], want[:12]))
                digest = val

    # 4. rows: per case, per mode times across repeats, parity, provenance.
    rows = []
    for case in [c for c in m.cases if c in seen_cases]:
        conf = CASES[case]
        row = {'case': case, 'real': {'on': [], 'off': []},
               'rc': {'on': [], 'off': []}, 'speedup': [], 'speedup_mean': None,
               'parity': None, 'backend': {}, 'digest': {}}
        for mode in ('on', 'off'):
            for r in range(m.repeats):
                rec = p.records.get((case, mode, r))
                if not rec:
                    continue
                row['real'][mode].append(rec['real'])
                row['rc'][mode].append(rec['rc'])
                probe = p.card(r, mode)
                back = backend_for(case, mode, probe, rec, conf)
                prev = row['backend'].get(mode)
                row['backend'][mode] = back if prev in (None, back) else 'mixed'
                if 'digest' in conf and rec['rc'] == 0:
                    val, err = digest_of(rec, conf['digest'])
                    row['digest'][mode] = val
        if all(row['real']['on']) and all(row['real']['off']):
            for on, off in zip(row['real']['on'], row['real']['off']):
                row['speedup'].append(round(off / on, 2))
            if row['speedup']:
                row['speedup_mean'] = round(sum(row['speedup']) / len(row['speedup']), 2)
        if conf.get('parity'):
            on = row['rc']['on']
            if on and on[0] != 0:
                fails.append('%s: the ON control must succeed (rc %s)' % (case, on[0]))
            same = True
            for r in range(m.repeats):
                a, b = p.records.get((case, 'on', r)), p.records.get((case, 'off', r))
                if not (a and b):
                    continue
                if a['out'] != b['out'] or a['rc'] != b['rc']:
                    same = False
                    fails.append('%s repeat %d: output differs on/off (%r vs %r)'
                                 % (case, r, a['out'], b['out']))
            row['parity'] = same
        rows.append(row)
    return rows, fails, meta


def table(rows, meta=None):
    out = ['%-18s %9s %9s %8s %7s %s'
           % ('case', 'on (s)', 'off (s)', 'off/on', 'parity', 'backend')]
    for r in rows:
        def mean(vals):
            vals = [v for v in vals if v is not None]
            return None if not vals else sum(vals) / len(vals)
        f = lambda v: '-' if v is None else '%.2f' % v
        p = '-' if r['parity'] is None else ('ok' if r['parity'] else 'DIFF')
        b = '%s/%s' % (r['backend'].get('on', '-'), r['backend'].get('off', '-'))
        out.append('%-18s %9s %9s %8s %7s %s'
                   % (r['case'], f(mean(r['real']['on'])), f(mean(r['real']['off'])),
                      '-' if r['speedup_mean'] is None else '%.2fx' % r['speedup_mean'],
                      p, b))
    if meta is not None:
        probes = meta.get('probes') or []
        states = {'0': 'present', '1': 'absent'}
        seen = []
        for pr in probes:
            s = states.get(str(pr['rc']), 'error')
            if s not in seen:
                seen.append(s)
        out.append('card: %s (%d probe(s)); fallbacks: %s; digests: %s'
                   % (','.join(seen) or 'none', len(probes),
                      ', '.join(meta.get('fallbacks')) or 'none',
                      'unverified (--no-digest-check)' if not meta.get('digests_verified')
                      else 'independent check ok'))
    return '\n'.join(out)


def commands(ab_host=None, ab_ntp=None, ab_url=None, repeats=1):
    """The lines typed at msh$: optional exports, then the sourced bench."""
    cmds = []
    for var, val in (('AB_HOST', ab_host), ('AB_NTP', ab_ntp), ('AB_URL', ab_url)):
        if val:
            if not re.match(r'^[A-Za-z0-9.:/_-]+$', val):
                raise ValueError('unsafe value for %s: %r' % (var, val))
            cmds.append('export %s=%s' % (var, val))
    cmds.extend(['. /root/cogs-ab-bench.msh'] * repeats)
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


def run_telnet(host, port, cmds, timeout, repeats=1):
    if host.startswith('/dev/') or '/' in host:
        raise ValueError('--host must be a network address, never a device path')
    s = socket.create_connection((host, port), timeout=15)
    s.settimeout(2)
    got = bytearray()
    deadline = time.time() + timeout

    def wait_for(needle, count):
        while time.time() < deadline:
            try:
                d = s.recv(4096)
                if not d:
                    return False
                got.extend(strip_iac(d, s))
            except socket.timeout:
                pass
            text = '\n'.join(normalize(bytes(got)))
            needles = (needle,) if isinstance(needle, str) else needle
            if any(text.count(n) >= count for n in needles):
                return True
        return False

    if not wait_for(PROMPTS, 1):
        raise RuntimeError('no shell prompt from %s:%d' % (host, port))
    for c in cmds:
        s.sendall(c.encode() + b'\r\n')
        time.sleep(0.5)
    ok = wait_for(END, repeats)
    try:
        s.sendall(b'exit\r\n')
    finally:
        s.close()
    if not ok:
        raise RuntimeError('timed out before %s' % END)
    return bytes(got)


def self_test():
    """Run the HOST unit suite (scripts/test-bench-cogs-offload-ab.py)."""
    here = os.path.dirname(os.path.abspath(__file__))
    suite = os.path.join(here, 'test-bench-cogs-offload-ab.py')
    if not os.path.exists(suite):
        print('bench-cogs-offload-ab: self-test suite missing: %s' % suite,
              file=sys.stderr)
        return 2
    return subprocess.call([sys.executable, suite])


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--host', default='10.42.0.2')
    ap.add_argument('--port', type=int, default=23)
    ap.add_argument('--ab-host')
    ap.add_argument('--ab-ntp')
    ap.add_argument('--ab-url')
    ap.add_argument('--cases')
    ap.add_argument('--skip-cases')
    ap.add_argument('--modes', default='on,off')
    ap.add_argument('--repeats', type=int, default=1)
    ap.add_argument('--known-sha', action='append', metavar='PATH=HEX', default=[])
    ap.add_argument('--known-sha-file', action='append', metavar='PATH=FILE', default=[])
    ap.add_argument('--no-digest-check', action='store_true')
    ap.add_argument('--refuse-reason', metavar='REGEX')
    ap.add_argument('--card', choices=('present', 'none'), default='present')
    ap.add_argument('--timeout', type=int, default=900)
    ap.add_argument('--save')
    ap.add_argument('--transcript')
    ap.add_argument('--json', action='store_true')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args(argv)
    if a.self_test:
        return self_test()
    try:
        manifest = build_manifest(a)
        cmds = commands(a.ab_host, a.ab_ntp, a.ab_url, a.repeats)
    except (ValueError, re.error) as e:
        print('bench-cogs-offload-ab: %s' % e, file=sys.stderr)
        return 2
    try:
        if a.transcript:
            with open(a.transcript, 'rb') as f:
                raw = f.read()
        else:
            raw = run_telnet(a.host, a.port, cmds, a.timeout, repeats=a.repeats)
            if a.save:
                with open(a.save, 'wb') as f:
                    f.write(raw)
    except (OSError, ValueError, RuntimeError) as e:
        print('bench-cogs-offload-ab: %s' % e, file=sys.stderr)
        return 2
    parsed = parse(normalize(raw))
    rows, fails, meta = score(parsed, manifest)
    if a.json:
        print(json.dumps({'rows': rows, 'failures': fails, 'meta': meta}, indent=1))
    else:
        print(table(rows, meta))
        for f in fails:
            print('FAIL ' + f)
        print('bench-cogs-offload-ab: %s' % ('PASS' if not fails else 'FAIL'))
    return 0 if not fails else 1


if __name__ == '__main__':
    sys.exit(main())
