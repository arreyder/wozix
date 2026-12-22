#!/usr/bin/env python3
"""A2-3093/A2-3335: replaced native-asm vs promoted sbase cat/tail cycles.

Builds scratch old/new cards from the final workstation card.  The old card
replaces /bin/{cat,tail} with the replaced native-asm binaries built by the
maux release tree (third_party/src/maux-patched/build/{cat,tail}.bin); the new
card keeps the promoted sbase ports from build/bin/ports/ (verified
byte-for-byte first).

Runs the same deterministic sim --profile harness on an 18,560 B (>=16 KiB)
Apple II CR-separated corpus over cat and tail main modes x file/stdin/pipe
(15 cases, 2 deterministic repeats per card).  Every case must stay within
+10% of the replaced binary's total simulated cycles with deterministic
profiles.  The new binary's raw stdout must equal the host corpus oracle
(cat: exact bytes; tail -n: exact maux high-bit text of the last N lines;
tail -c: exact last N raw bytes).  Old vs new output is also reported; the
replaced native tail.s `-c` byte-ring corrupts its own output on this
>=16 KiB corpus, so that one old-native defect is recorded explicitly while
the new port is held to the exact host oracle.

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
            want = (self.new_port / (t + '.bin')).read_bytes()
            rc, got = self.a2cat(self.new, '/bin/' + t)
            if rc != 0 or got != want:
                die('new card /bin/%s does not match build/bin/ports' % t)
        for t in TOOLS:
            r = self.run([self.a2m, 'rm', str(self.old), '/bin/' + t])
            if r.returncode != 0:
                die('a2minix rm old /bin/%s failed: %s'
                    % (t, r.stderr.strip()))
        zero_free_zones(self.old)
        for t in TOOLS:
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

    def one(row, card_tag, rep):
        card = cards.old if card_tag == 'old' else cards.new
        boot = cards.old_boot if card_tag == 'old' else cards.new_boot
        tag = '%s-%s-r%d' % (row['name'], card_tag, rep)
        prof = stage / (tag + '.prof')
        saved = stage / (tag + '.hdv')
        typed = row['cmd'] + ' > /root/out; echo A""3335CYCLE\\r'
        if len(typed) > 240:
            die('typed command too long: %s' % tag)
        args = [cards.sim, boot, cards.sp, card,
                '--mockingboard', '--settle', '0', '--max', '2000000000',
                '--save', saved, '--on', 'a2e0$', typed,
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
        return (row['name'], card_tag, rep, {
            'total_cycles': total,
            'ctx': ctx,
            'pcs': pcs,
            'profile_sha256': sha256_file(prof),
            'profile_bytes': prof.stat().st_size,
            'out_sha256': sha256_bytes(guest_norm(raw)),
            'out_bytes': len(guest_norm(raw)),
            'raw_out_bytes': len(raw),
            'raw_out_sha256': sha256_bytes(raw),
        })

    for row in rows:
        for card_tag in ('old', 'new'):
            for rep in range(1, repeats + 1):
                jobs.append((row, card_tag, rep))
    runs = {}
    with ThreadPoolExecutor(max_workers=cards.jobs) as ex:
        futs = [ex.submit(one, *job) for job in jobs]
        done = 0
        for fut in as_completed(futs):
            name, card_tag, rep, res = fut.result()
            runs[(name, card_tag, rep)] = res
            done += 1
            if done % 20 == 0:
                print('  cycles: %d/%d runs' % (done, len(futs)),
                      flush=True)

    cases = []
    failed = 0
    for row in rows:
        rec = {
            'name': row['name'], 'tool': row['tool'], 'mode': row['mode'],
            'method': row['method'], 'command': row['cmd'],
        }
        for card_tag in ('old', 'new'):
            r1 = runs[(row['name'], card_tag, 1)]
            det = True
            for rep in range(2, repeats + 1):
                rn = runs[(row['name'], card_tag, rep)]
                det = det and rn['total_cycles'] == r1['total_cycles'] and \
                    rn['profile_sha256'] == r1['profile_sha256'] and \
                    rn['out_sha256'] == r1['out_sha256']
            rec[card_tag] = r1
            rec[card_tag + '_deterministic'] = det
            if not det:
                failed += 1
        old = rec['old']
        new = rec['new']
        pct = ((new['total_cycles'] - old['total_cycles']) /
               old['total_cycles'] * 100.0)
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
        rec['delta_cycles'] = new['total_cycles'] - old['total_cycles']
        rec['delta_pct'] = round(pct, 4)
        rec['within_10pct'] = pct <= 10.0
        # Semantic (normalized) output equality, as in the guest test
        # oracle; line-mode raw bytes differ in bit-7 text encoding only.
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
        print('%-18s old=%10d new=%10d %+7.2f%% out_eq=%s raw=%s/%s '
              'det=%s%s'
              % (row['name'], old['total_cycles'], new['total_cycles'], pct,
                 rec['output_identical'],
                 'new' if rec['new_output_exact_oracle'] else 'NEW_FAIL',
                 ('old' if rec['old_output_exact_oracle'] else 'OLD_FAIL')
                 if want_old_sha is not None else 'old-defect',
                 rec['old_deterministic'] and rec['new_deterministic'],
                 '' if rec['within_10pct'] else '  +10% FAIL'), flush=True)
    summary = {
        'mode': 'cycles',
        'corpus': {'lines': CORPUS_LINES, 'bytes': len(CORPUS),
                   'separator': '0x8d'},
        'repeats': repeats,
        'cases': len(cases),
        'failed': failed,
        'worst_delta_pct': max(c['delta_pct'] for c in cases),
        'known_replaced_binary_defects': [
            c['name'] for c in cases if c['known_replaced_binary_defect']],
        'old_binaries_sha256': {
            t: sha256_file(cards.old_native / (t + '.bin')) for t in TOOLS},
        'new_binaries_sha256': {
            t: sha256_file(cards.new_port / (t + '.bin')) for t in TOOLS},
        'results': cases,
    }
    out = cards.work / 'cycle-summary.json'
    out.write_text(json.dumps(summary, indent=2, sort_keys=True) + '\n')
    print('native cycles: %d cases, worst %+0.2f%%, failed=%d'
          % (len(cases), summary['worst_delta_pct'], failed))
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
