#!/usr/bin/env python3
"""A2-3093/A2-3335/A2-3356: replaced native tail vs promoted sbase tail cycles.

Builds scratch old/new cards from the final workstation card.  The old card
replaces /bin/tail with the replaced native-asm binary built by the maux
release tree (third_party/src/maux-patched/build/tail.bin); the new card
keeps the promoted sbase tail from build/bin/ports/tail.bin (verified
byte-for-byte first).  Native release /bin/cat is unchanged on both cards and
is retained as a zero-delta control (A2-3356 SIZE-01).

Runs the same deterministic sim --profile harness on an 18,560 B (>=16 KiB)
Apple II CR-separated corpus over cat identity and tail main modes x
file/stdin/pipe (15 cases, 2 deterministic repeats per card).  Per card and
method it also profiles a same-card, same-shell-shape no-op baseline
(/bin/true with identical stdin/pipe/redirection shape) and subtracts it from
total and user-context (`u`) cycles so boot, shell and filesystem overhead do
not inflate the denominator (A2-3356 PERF-01).  Every normal case must stay
within +10% of the replaced binary on baseline-subtracted total cycles and on
baseline-subtracted user-context (`u`) cycles with deterministic profiles.  A
retained-native control is byte-identical on both cards; if subtracting the
baseline leaves a non-positive old user count (the shell/FS baseline footprint
exceeds a tiny native tool), its user gate instead holds the raw user delta to
+10% and records the fallback explicitly.  A deliberately slowed negative
control (new card running tail -n 64 twice, with the first invocation still
matching the output oracle) MUST exceed +10% and be rejected by the same gate.
Raw and adjusted deltas are reported for all 15 normal cases.

The new binary's raw stdout must equal the host corpus oracle (cat: exact
bytes; tail -n: exact maux high-bit text of the last N lines; tail -c: exact
last N raw bytes).  Old vs new output is also reported; the replaced native
tail.s `-c` byte-ring corrupts its own output on this >=16 KiB corpus, so
that one old-native defect is recorded explicitly while the new port is held
to the exact host oracle.

Each measurement is the mean over eight typing phases (PHASE_OFFSETS).

usage: check-a2-3093-native-cycles.py [--jobs N] [--repeats N]
       SIM SPROM WORKDIR CARD ROOT
"""
import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

TOOLS = ('cat', 'tail')
# A2-3579: extra idle cycles before the command is typed.  The profile window
# opens when the last key is read, so one sample depends on where the run sits
# against the timer tick (a /bin/true baseline moves by ~46K u cycles, >10%
# of the smallest user denominator).  Every metric is the mean over phase 0
# and these; the +10% ceiling is unchanged.
PHASE_OFFSETS = (1999, 4001, 5987, 8009, 9973, 12007, 13999)
REPLACED = ('tail',)
RETAINED = ('cat',)
CORPUS_LINES = 640
LINE = b'r0000:alpha beta:gamma:delta'   # 28 B; 640*29 = 18,560 B
CORPUS_LINES_DATA = [b'r%04d:alpha beta:gamma:delta' % i
                     for i in range(CORPUS_LINES)]
CORPUS = b'\x8d'.join(CORPUS_LINES_DATA) + b'\x8d'
CORPUS_PATH = '/root/a3c-corpus'
TAIL_LINE_COUNTS = {'default': 10, 'n10': 10, 'n64': 64}

MODES = {
    'cat': [('identity', 'cat')],
    'tail': [
        ('default', 'tail'),
        ('n10', 'tail -n 10'),
        ('n64', 'tail -n 64'),
        ('c200', 'tail -c 200'),
    ],
}


def die(msg):
    sys.exit('check-a2-3093-native-cycles: ' + msg)


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def guest_norm(raw):
    d = bytes(b & 0x7F for b in raw)
    return d.replace(b'\r\n', b'\n').replace(b'\r', b'\n')


def maux_text(data):
    """The bytes maux stdio text output produces: LF -> $8D, bit 7 set."""
    return bytes(0x8D if b == 0x0A else (b | 0x80) for b in data)


def expected_new_raw(tool, mode):
    """Byte-exact raw stdout oracle for the promoted sbase binary."""
    if tool == 'cat':
        return CORPUS
    if mode in TAIL_LINE_COUNTS:
        count = TAIL_LINE_COUNTS[mode]
        lines = CORPUS_LINES_DATA[-count:]
        return maux_text(b'\n'.join(lines) + b'\n')
    if mode == 'c200':
        return CORPUS[-200:]
    die('no output oracle for %s %s' % (tool, mode))


def expected_old_raw(tool, mode):
    """Raw stdout oracle for the replaced native binary, or None if it has
    a known defect on this corpus (native tail.s -c byte ring)."""
    if tool == 'cat':
        return CORPUS
    if mode in TAIL_LINE_COUNTS:
        count = TAIL_LINE_COUNTS[mode]
        lines = CORPUS_LINES_DATA[-count:]
        # Native tail.s prints 7-bit stored line bytes plus $8D terminators.
        return b'\x8d'.join(lines) + b'\x8d'
    if mode == 'c200':
        return None
    die('no old output oracle for %s %s' % (tool, mode))


def zero_free_zones(image):
    """Zero free data zones on a scratch card copy (A2-3286 a2minix fix)."""
    with open(image, 'r+b') as f:
        f.seek(1024)
        ninodes, nzones, imap, zmap, first, logz, maxsize, magic, state, zones = \
            struct.unpack('<6HI2HI', f.read(24))
        if magic != 0x2478 or first >= zones:
            die('unexpected Minix v2 geometry in %s' % image)
        f.seek((2 + imap) * 1024)
        zm = f.read(zmap * 1024)
        maxbit = zones - first
        for bit in range(1, maxbit + 1):
            if not (zm[bit // 8] & (1 << (bit % 8))):
                f.seek((first + bit - 1) * 1024)
                f.write(b'\0' * 1024)


def command_for(tool, mode, method):
    base = dict(MODES[tool])[mode]
    if method == 'file':
        return '%s %s' % (base, CORPUS_PATH)
    if method == 'stdin':
        return '%s < %s' % (base, CORPUS_PATH)
    # Isolate the tool under test: /bin/head is unchanged native on both cards.
    return 'head -c %d %s | %s' % (len(CORPUS), CORPUS_PATH, base)


METHOD_CODE = {'file': 'f', 'stdin': 's', 'pipe': 'p'}

# Same-card, same-shell-shape no-op baseline commands (A2-3356 PERF-01).  The
# runner adds " > /root/out; echo A\"\"3335CYCLE"; /bin/true forks/execs a
# real maux binary and the redirection/pipeline shape matches each method.
def baseline_command(method):
    if method == 'file':
        return '/bin/true > /root/out'
    if method == 'stdin':
        return '/bin/true < %s > /root/out' % CORPUS_PATH
    return 'head -c 0 %s | /bin/true > /root/out' % CORPUS_PATH


# Deliberately slowed control (A2-3356 PERF-01): the new card runs the same
# n64 file command twice (first still writes the oracle output), which is a
# real 2x workload regression the +10% gate must reject.
NEGATIVE_CONTROL = {
    'name': 'neg-slow-tail-n64-f',
    'tool': 'tail', 'mode': 'n64', 'method': 'file',
    'cmd': 'tail -n 64 %s' % CORPUS_PATH,
    'old_shell': 'tail -n 64 %s > /root/out' % CORPUS_PATH,
    'new_shell': ('tail -n 64 %s > /root/out; '
                  'tail -n 64 %s > /dev/null' % (CORPUS_PATH, CORPUS_PATH)),
    'negative_control': True,
}


def matrix():
    rows = []
    for tool in TOOLS:
        for mode, _ in MODES[tool]:
            for method in ('file', 'stdin', 'pipe'):
                rows.append({
                    'name': '%s-%s-%s' % (tool, mode, METHOD_CODE[method]),
                    'tool': tool,
                    'mode': mode,
                    'method': method,
                    'cmd': command_for(tool, mode, method),
                })
    return rows


class Cards:
    def __init__(self, sim, sp, work, card, root, jobs):
        self.sim = Path(sim)
        self.sp = Path(sp)
        self.work = Path(work)
        self.card = Path(card)
        self.root = Path(root)
        self.a2m = self.root / 'build' / 'tools' / 'a2minix'
        self.new_port = self.root / 'build' / 'bin' / 'ports'
        self.old_native = self.root / 'third_party' / 'src' / 'maux-patched' / 'build'
        self.jobs = jobs
        self.work.mkdir(parents=True, exist_ok=True)
        for p in (self.sim, self.sp, self.card, self.a2m):
            if not p.exists():
                die('missing %s' % p)
        self.old = self.work / 'old.hdv'
        self.new = self.work / 'new.hdv'

    def run(self, args, timeout=180, binary=False):
        return subprocess.run([str(a) for a in args], capture_output=True,
                              timeout=timeout, text=not binary)

    def a2cat(self, card, path):
        r = self.run([self.a2m, 'cat', str(card), path], binary=True)
        return r.returncode, r.stdout

    def a2put(self, card, host, guest, mode, uid='0', gid='2048'):
        return self.run([self.a2m, 'put', str(card), str(host), guest,
                         '--mode', mode, '--uid', uid, '--gid', gid])

    def bootfile(self, card, tag):
        boot = self.work / (tag + '.boot')
        with open(card, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        return boot

    def prepare(self):
        shutil.copyfile(self.card, self.new)
        shutil.copyfile(self.card, self.old)
        for t in TOOLS:
            want_path = (self.new_port / (t + '.bin')
                         if t in REPLACED else self.old_native / (t + '.bin'))
            want = want_path.read_bytes()
            rc, got = self.a2cat(self.new, '/bin/' + t)
            if rc != 0 or got != want:
                die('new card /bin/%s does not match expected binary' % t)
        for t in REPLACED:
            r = self.run([self.a2m, 'rm', str(self.old), '/bin/' + t])
            if r.returncode != 0:
                die('a2minix rm old /bin/%s failed: %s'
                    % (t, r.stderr.strip()))
        zero_free_zones(self.old)
        for t in REPLACED:
            src = self.old_native / (t + '.bin')
            if not src.exists():
                die('missing replaced binary %s' % src)
            r = self.a2put(self.old, src, '/bin/' + t, '0755')
            if r.returncode != 0:
                die('a2minix put old /bin/%s failed: %s'
                    % (t, r.stderr.strip()))
            rc, got = self.a2cat(self.old, '/bin/' + t)
            if rc != 0 or got != src.read_bytes():
                die('old card /bin/%s does not match replaced binary' % t)
        for t in RETAINED:
            src = self.old_native / (t + '.bin')
            rc_old, got_old = self.a2cat(self.old, '/bin/' + t)
            rc_new, got_new = self.a2cat(self.new, '/bin/' + t)
            if (rc_old != 0 or rc_new != 0 or
                    got_old != src.read_bytes() or got_new != got_old):
                die('retained /bin/%s differs between cards or native' % t)
        host = self.work / 'corpus.bin'
        host.write_bytes(CORPUS)
        for card in (self.old, self.new):
            r = self.a2put(card, host, CORPUS_PATH, '0644')
            if r.returncode != 0:
                die('stage corpus failed: %s' % r.stderr.strip())
            rc, got = self.a2cat(card, CORPUS_PATH)
            if rc != 0 or got != CORPUS:
                die('staged corpus readback failed on %s' % card)
            f = self.run([self.a2m, 'fsck', str(card)])
            if f.returncode != 0 or f.stdout.strip() != 'clean':
                die('scratch card fsck failed for %s: %s %s'
                    % (card, f.stdout.strip(), f.stderr.strip()))
        self.old_boot = self.bootfile(self.old, 'old')
        self.new_boot = self.bootfile(self.new, 'new')


def parse_profile(path):
    total = 0
    ctx = {}
    pcs = 0
    for line in path.read_text().splitlines():
        fields = line.split()
        if len(fields) != 3:
            continue
        n = int(fields[2])
        total += n
        ctx[fields[0]] = ctx.get(fields[0], 0) + n
        pcs += 1
    return total, ctx, pcs


def run_cycles(cards, rows, repeats):
    stage = cards.work / 'cycles'
    stage.mkdir(parents=True, exist_ok=True)
    jobs = []
    base_methods = []
    for row in rows:
        if row['method'] not in base_methods:
            base_methods.append(row['method'])

    for row in rows:
        for card_tag in ('old', 'new'):
            for rep in range(1, repeats + 1):
                jobs.append({
                    'kind': 'case', 'row': row, 'card': card_tag,
                    'rep': rep, 'key': row['name'],
                    'tag': '%s-%s-r%d' % (row['name'], card_tag, rep),
                    'shell': row['cmd'] + ' > /root/out',
                })
    for method in base_methods:
        for card_tag in ('old', 'new'):
            for rep in range(1, repeats + 1):
                jobs.append({
                    'kind': 'baseline', 'method': method,
                    'card': card_tag, 'rep': rep,
                    'key': 'baseline-' + method,
                    'tag': 'base-%s-%s-r%d' % (method, card_tag, rep),
                    'shell': baseline_command(method),
                })
    neg = NEGATIVE_CONTROL
    for card_tag in ('old', 'new'):
        for rep in range(1, repeats + 1):
            jobs.append({
                'kind': 'negative', 'row': neg, 'card': card_tag,
                'rep': rep, 'key': neg['name'],
                'tag': '%s-%s-r%d' % (neg['name'], card_tag, rep),
                'shell': (neg['old_shell'] if card_tag == 'old'
                          else neg['new_shell']),
            })

    # A2-3579: phase 0 keeps the repeat runs (determinism); add one run per
    # other phase.
    jobs += [dict(job, rep='p%d' % off, phase=off,
                  tag='%s-p%d' % (job['tag'], off))
             for job in jobs if job['rep'] == 1 for off in PHASE_OFFSETS]

    def one(job):
        card_tag = job['card']
        card = cards.old if card_tag == 'old' else cards.new
        boot = cards.old_boot if card_tag == 'old' else cards.new_boot
        tag = job['tag']
        prof = stage / (tag + '.prof')
        saved = stage / (tag + '.hdv')
        typed = job['shell'] + '; echo A""3335CYCLE\\r'
        if len(typed) > 240:
            die('typed command too long: %s' % tag)
        phase = job.get('phase', 0)
        when = (['--on', 'a2e0$', '', '--on', '+%d' % phase] if phase
                else ['--on', 'a2e0$'])
        args = [cards.sim, boot, cards.sp, card,
                '--mockingboard', '--settle', '0', '--max', '2000000000',
                '--save', saved] + when + [typed,
                '--until', 'A3335CYCLE', '--profile', prof]
        try:
            r = cards.run(args, timeout=300)
        except subprocess.TimeoutExpired:
            die('cycle sim timed out: %s' % tag)
        if r.returncode != 0:
            die('cycle sim failed %s: %s' % (tag, r.stderr[-300:]))
        if 'A3335CYCLE' not in r.stdout:
            die('cycle sim missed marker: %s' % tag)
        total, ctx, pcs = parse_profile(prof)
        rc, raw = cards.a2cat(saved, '/root/out')
        if rc != 0:
            die('cycle output missing: %s' % tag)
        saved.unlink(missing_ok=True)
        return (job['key'], card_tag, job['rep'], job['kind'], {
            'total_cycles': total,
            'ctx': ctx,
            'pcs': pcs,
            'profile_sha256': sha256_file(prof),
            'profile_bytes': prof.stat().st_size,
            'out_sha256': sha256_bytes(guest_norm(raw)),
            'out_bytes': len(guest_norm(raw)),
            'raw_out_bytes': len(raw),
            'raw_out_sha256': sha256_bytes(raw),
            'shell': job['shell'],
        })

    runs = {}
    with ThreadPoolExecutor(max_workers=cards.jobs) as ex:
        futs = [ex.submit(one, job) for job in jobs]
        done = 0
        for fut in as_completed(futs):
            key, card_tag, rep, kind, res = fut.result()
            runs[(key, card_tag, rep)] = res
            done += 1
            if done % 20 == 0:
                print('  cycles: %d/%d runs' % (done, len(futs)),
                      flush=True)

    failed = 0

    det_by_key = {}
    for key, card_tag in {(k[0], k[1]) for k in runs}:
        r1 = runs[(key, card_tag, 1)]
        det = True
        for rep in range(2, repeats + 1):
            rn = runs[(key, card_tag, rep)]
            det = det and rn['total_cycles'] == r1['total_cycles'] and \
                rn['profile_sha256'] == r1['profile_sha256'] and \
                rn['out_sha256'] == r1['out_sha256']
        samples = [r1] + [runs[(key, card_tag, 'p%d' % off)]
                          for off in PHASE_OFFSETS]
        # Output must not depend on the phase either.
        det = det and all(x['raw_out_sha256'] == r1['raw_out_sha256']
                          for x in samples)
        det_by_key[(key, card_tag)] = det
        n = len(samples)
        runs[(key, card_tag, 1)] = dict(
            r1,
            total_cycles=round(sum(x['total_cycles'] for x in samples) / n),
            ctx={c: round(sum(x['ctx'].get(c, 0) for x in samples) / n)
                 for c in sorted({c for x in samples for c in x['ctx']})},
            phase_total_cycles=[x['total_cycles'] for x in samples],
            phase_u_cycles=[x['ctx'].get('u', 0) for x in samples])

    def deterministic(key, card_tag):
        return det_by_key[(key, card_tag)]

    baselines = {}
    for method in base_methods:
        entry = {}
        for card_tag in ('old', 'new'):
            key = 'baseline-' + method
            det = deterministic(key, card_tag)
            entry[card_tag] = runs[(key, card_tag, 1)]
            entry[card_tag + '_deterministic'] = det
            if not det:
                failed += 1
        entry['old'] = {k: entry['old'][k] for k in
                        ('total_cycles', 'ctx', 'pcs', 'profile_sha256',
                         'out_sha256', 'shell')}
        entry['new'] = {k: entry['new'][k] for k in
                        ('total_cycles', 'ctx', 'pcs', 'profile_sha256',
                         'out_sha256', 'shell')}
        baselines[method] = entry

    def metrics(old, new, base_old, base_new):
        old_adj = old['total_cycles'] - base_old['total_cycles']
        new_adj = new['total_cycles'] - base_new['total_cycles']
        old_u_raw = old['ctx'].get('u', 0)
        new_u_raw = new['ctx'].get('u', 0)
        old_u = old_u_raw - base_old['ctx'].get('u', 0)
        new_u = new_u_raw - base_new['ctx'].get('u', 0)
        raw_pct = ((new['total_cycles'] - old['total_cycles']) /
                   old['total_cycles'] * 100.0)
        adj_pct = ((new_adj - old_adj) / old_adj * 100.0
                   if old_adj > 0 else float('inf'))
        raw_user_pct = ((new_u_raw - old_u_raw) / old_u_raw * 100.0
                        if old_u_raw > 0 else float('inf'))
        user_applicable = old_u > 0
        user_pct = ((new_u - old_u) / old_u * 100.0
                    if user_applicable else None)
        if user_applicable:
            user_gate_pct = user_pct
            user_gate_metric = 'baseline_subtracted'
        else:
            user_gate_pct = raw_user_pct
            user_gate_metric = 'raw_negative_baseline'
        return {
            'old_baseline_subtracted_cycles': old_adj,
            'new_baseline_subtracted_cycles': new_adj,
            'baseline_subtracted_delta_cycles': new_adj - old_adj,
            'baseline_subtracted_delta_pct': round(adj_pct, 4),
            'old_user_baseline_subtracted_cycles': old_u,
            'new_user_baseline_subtracted_cycles': new_u,
            'user_baseline_subtracted_delta_cycles': new_u - old_u,
            'user_baseline_subtracted_delta_pct': (
                round(user_pct, 4) if user_pct is not None else None),
            'old_user_raw_cycles': old_u_raw,
            'new_user_raw_cycles': new_u_raw,
            'user_raw_delta_cycles': new_u_raw - old_u_raw,
            'user_raw_delta_pct': round(raw_user_pct, 4),
            'user_gate_metric': user_gate_metric,
            'user_gate_delta_pct': round(user_gate_pct, 4),
            'raw_delta_cycles': new['total_cycles'] - old['total_cycles'],
            'raw_delta_pct': round(raw_pct, 4),
            'old_adjusted_positive': old_adj > 0,
            'old_user_baseline_positive': old_u > 0,
            'within_10pct': (old_adj > 0 and adj_pct <= 10.0 and
                             user_gate_pct <= 10.0),
        }

    cases = []
    for row in rows:
        rec = {
            'name': row['name'], 'tool': row['tool'], 'mode': row['mode'],
            'method': row['method'], 'command': row['cmd'],
        }
        for card_tag in ('old', 'new'):
            r1 = runs[(row['name'], card_tag, 1)]
            det = deterministic(row['name'], card_tag)
            rec[card_tag] = r1
            rec[card_tag + '_deterministic'] = det
            if not det:
                failed += 1
        old = rec['old']
        new = rec['new']
        m = metrics(old, new, baselines[row['method']]['old'],
                    baselines[row['method']]['new'])
        rec.update(m)
        rec['delta_cycles'] = m['raw_delta_cycles']
        rec['delta_pct'] = m['raw_delta_pct']
        rec['within_10pct'] = m['within_10pct']
        want_new = expected_new_raw(row['tool'], row['mode'])
        want_new_sha = sha256_bytes(want_new)
        want_old = expected_old_raw(row['tool'], row['mode'])
        want_old_sha = sha256_bytes(want_old) if want_old is not None else None
        rec['oracle_sha256'] = want_new_sha
        rec['new_output_exact_oracle'] = \
            new['raw_out_sha256'] == want_new_sha
        rec['old_output_exact_oracle'] = (
            old['raw_out_sha256'] == want_old_sha
            if want_old_sha is not None else False)
        rec['output_identical'] = old['out_sha256'] == new['out_sha256']
        rec['known_replaced_binary_defect'] = False
        if not rec['within_10pct']:
            failed += 1
        if not rec['new_output_exact_oracle']:
            failed += 1
        if want_old_sha is not None and not rec['old_output_exact_oracle']:
            failed += 1
        if not rec['output_identical']:
            if (row['tool'] == 'tail' and row['mode'] == 'c200' and
                    want_old_sha is None and
                    rec['new_output_exact_oracle']):
                rec['known_replaced_binary_defect'] = True
            else:
                failed += 1
        cases.append(rec)
        user_txt = ('%+7.2f%%' % m['user_baseline_subtracted_delta_pct']
                    if m['user_baseline_subtracted_delta_pct'] is not None
                    else 'raw %+5.2f%%' % m['user_raw_delta_pct'])
        print('%-18s old=%10d new=%10d raw=%+7.2f%% adj=%+7.2f%% '
              'user=%s out_eq=%s raw=%s/%s det=%s%s'
              % (row['name'], old['total_cycles'], new['total_cycles'],
                 m['raw_delta_pct'], m['baseline_subtracted_delta_pct'],
                 user_txt, rec['output_identical'],
                 'new' if rec['new_output_exact_oracle'] else 'NEW_FAIL',
                 ('old' if rec['old_output_exact_oracle'] else 'OLD_FAIL')
                 if want_old_sha is not None else 'old-defect',
                 rec['old_deterministic'] and rec['new_deterministic'],
                 '' if rec['within_10pct'] else '  +10% FAIL'), flush=True)

    # A2-3356 PERF-01 negative control: deliberately slowed new card must fail.
    neg_rec = {
        'name': neg['name'], 'tool': neg['tool'], 'mode': neg['mode'],
        'method': neg['method'],
        'old_shell': neg['old_shell'], 'new_shell': neg['new_shell'],
    }
    for card_tag in ('old', 'new'):
        det = deterministic(neg['name'], card_tag)
        neg_rec[card_tag] = runs[(neg['name'], card_tag, 1)]
        neg_rec[card_tag + '_deterministic'] = det
        if not det:
            failed += 1
    nm = metrics(neg_rec['old'], neg_rec['new'],
                 baselines[neg['method']]['old'],
                 baselines[neg['method']]['new'])
    neg_rec.update(nm)
    neg_want = expected_new_raw(neg['tool'], neg['mode'])
    neg_want_sha = sha256_bytes(neg_want)
    neg_old_want = expected_old_raw(neg['tool'], neg['mode'])
    neg_old_sha = sha256_bytes(neg_old_want)
    neg_rec['oracle_sha256'] = neg_want_sha
    neg_rec['old_oracle_sha256'] = neg_old_sha
    neg_rec['new_output_exact_oracle'] = \
        neg_rec['new']['raw_out_sha256'] == neg_want_sha
    neg_rec['old_output_exact_oracle'] = \
        neg_rec['old']['raw_out_sha256'] == neg_old_sha
    neg_rec['gate_rejected_slowdown'] = not nm['within_10pct']
    neg_rec['passed'] = (neg_rec['gate_rejected_slowdown'] and
                         neg_rec['new_output_exact_oracle'] and
                         neg_rec['old_output_exact_oracle'] and
                         neg_rec['old_deterministic'] and
                         neg_rec['new_deterministic'])
    if not neg_rec['passed']:
        failed += 1
    neg_user_txt = ('%+7.2f%%' % nm['user_baseline_subtracted_delta_pct']
                    if nm['user_baseline_subtracted_delta_pct'] is not None
                    else 'raw %+5.2f%%' % nm['user_raw_delta_pct'])
    print('%-18s old=%10d new=%10d raw=%+7.2f%% adj=%+7.2f%% '
          'user=%s gate_rejected=%s oracle=%s/%s det=%s'
          % (neg_rec['name'], neg_rec['old']['total_cycles'],
             neg_rec['new']['total_cycles'], nm['raw_delta_pct'],
             nm['baseline_subtracted_delta_pct'], neg_user_txt,
             neg_rec['gate_rejected_slowdown'],
             neg_rec['new_output_exact_oracle'],
             neg_rec['old_output_exact_oracle'],
             neg_rec['old_deterministic'] and neg_rec['new_deterministic']),
          flush=True)

    summary = {
        'mode': 'cycles',
        'corpus': {'lines': CORPUS_LINES, 'bytes': len(CORPUS),
                   'separator': '0x8d'},
        'repeats': repeats,
        'phase_offsets': [0] + list(PHASE_OFFSETS),
        'gate': {
            'ceiling_pct': 10.0,
            'metrics': ['baseline_subtracted_total',
                        'baseline_subtracted_user_context_u',
                        'raw_user_context_u_when_baseline_nonpositive'],
            'baseline': 'same-card same-shell-shape /bin/true no-op run '
                        'subtracted from total and u context cycles',
            'user_fallback': 'if old baseline-subtracted u <= 0 (retained '
                             'native control footprint below shell/FS '
                             'baseline), gate raw u delta and record '
                             'user_gate_metric=raw_negative_baseline',
            'negative_control': 'deliberately slowed new-card tail -n 64 '
                                'run twice must exceed +10% and be rejected',
        },
        'baselines': baselines,
        'cases': len(cases),
        'failed': failed,
        'worst_delta_pct': max(c['baseline_subtracted_delta_pct']
                               for c in cases),
        'worst_user_delta_pct': max(
            c['user_baseline_subtracted_delta_pct'] for c in cases
            if c['user_baseline_subtracted_delta_pct'] is not None),
        'worst_user_gate_delta_pct': max(c['user_gate_delta_pct']
                                         for c in cases),
        'worst_user_raw_delta_pct': max(c['user_raw_delta_pct']
                                        for c in cases),
        'user_gate_fallbacks': [
            c['name'] for c in cases
            if c['user_gate_metric'] != 'baseline_subtracted'],
        'worst_raw_delta_pct': max(c['raw_delta_pct'] for c in cases),
        'known_replaced_binary_defects': [
            c['name'] for c in cases if c['known_replaced_binary_defect']],
        'old_binaries_sha256': {
            t: sha256_file(cards.old_native / (t + '.bin'))
            for t in TOOLS},
        'new_binaries_sha256': {
            'cat': sha256_file(cards.old_native / 'cat.bin'),
            'tail': sha256_file(cards.new_port / 'tail.bin')},
        'retained_native_controls': list(RETAINED),
        'negative_control': neg_rec,
        'results': cases,
    }
    out = cards.work / 'cycle-summary.json'
    out.write_text(json.dumps(summary, indent=2, sort_keys=True) + '\n')
    print('native cycles: %d cases, worst raw %+0.2f%%, adjusted %+0.2f%%, '
          'user %+0.2f%% (gate %+0.2f%%; fallbacks %s), '
          'negative_control_rejected=%s, failed=%d'
          % (len(cases), summary['worst_raw_delta_pct'],
             summary['worst_delta_pct'], summary['worst_user_delta_pct'],
             summary['worst_user_gate_delta_pct'],
             summary['user_gate_fallbacks'] or 'none',
             neg_rec['passed'], failed))
    print('CYCLE_SUMMARY', out)
    return 1 if failed else 0

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--jobs', type=int, default=4)
    ap.add_argument('--repeats', type=int, default=2)
    ap.add_argument('sim')
    ap.add_argument('sprom')
    ap.add_argument('workdir')
    ap.add_argument('card')
    ap.add_argument('root')
    args = ap.parse_args()
    if args.jobs < 1 or args.repeats < 1:
        die('--jobs and --repeats must be positive')
    cards = Cards(args.sim, args.sprom, args.workdir, args.card, args.root,
                  args.jobs)
    cards.prepare()
    return run_cycles(cards, matrix(), args.repeats)


if __name__ == '__main__':
    sys.exit(main())
