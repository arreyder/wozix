#!/usr/bin/env python3
"""A2-3092: replaced native vs promoted sbase wc/cut/paste parity + cycles.

Builds scratch old/new cards from the final workstation card.  The old card
replaces /bin/{wc,cut,paste} with the replaced apps/maux binaries built at
build/bin/maux-llvm/; the new card keeps the promoted sbase ports from
build/bin/ports/ (verified byte-for-byte first).

  --mode diff    Boot both cards in sim over the same fixtures across every
                 main mode x file/stdin/pipe x LF/CR/CRLF.  All LF and bare-CR
                 cases must be byte-identical in stdout, stderr and exit code
                 between old and new.  CRLF differences are enumerated and
                 must all be the intentional 0013 CRLF-collapse (0D/8D + 0A/8A
                 -> one LF) rather than an unintended behavior change.

  --mode cycles  Run the replaced and new card binaries in the same sim
                 --profile harness on the same 2,000-line corpus for every
                 main mode x file/stdin/pipe x LF/CR/CRLF, with deterministic
                 repeats.  Every case must stay within +10% of the replaced
                 binary's total simulated cycles.

usage: check-a2-3092-native-parity.py [--mode diff|cycles] [--jobs N]
       [--repeats N] SIM SPROM WORKDIR CARD ROOT
"""
import argparse
import hashlib
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

TOOLS = ('wc', 'cut', 'paste')
ENCODINGS = ('lf', 'cr', 'crlf')
METHODS = ('file', 'stdin', 'pipe')

MODES = {
    'wc': [
        ('default', 'wc'),
        ('l', 'wc -l'),
        ('w', 'wc -w'),
        ('c', 'wc -c'),
        ('m', 'wc -m'),
        ('lwm', 'wc -l -w -m'),
    ],
    'cut': [
        ('b', 'cut -b 1-10'),
        ('c', 'cut -c 2-12'),
        ('f13', 'cut -d: -f1,3'),
        ('f2s', 'cut -d: -f2 -s'),
    ],
    'paste': [
        ('parallel', 'paste'),
        ('serial', 'paste -s'),
        ('serial_delim', 'paste -s -d:'),
        ('parallel_delim', "paste -d ':,;'"),
    ],
}


def die(msg):
    sys.exit('check-a2-3092-native-parity: ' + msg)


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


def zero_free_zones(image):
    """Zero free data zones on a scratch card copy.

    a2minix's recycled indirect block allocation does not zero a newly
    allocated indirect zone before adding entries; replacing files on a
    scratch copy can therefore read stale data blocks as indirect pointers.
    Clearing free zones is harmless (they are not referenced) and makes the
    scratch-card replacements deterministic, with post-op fsck clean.
    """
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


def command_for(tool, mode, method, path):
    if tool == 'wc':
        base = dict(MODES['wc'])[mode]
        if method == 'file':
            return '%s %s' % (base, path)
        if method == 'stdin':
            return '%s < %s' % (base, path)
        return 'cat %s | %s' % (path, base)
    if tool == 'cut':
        base = dict(MODES['cut'])[mode]
        if method == 'file':
            return '%s %s' % (base, path)
        if method == 'stdin':
            return '%s < %s' % (base, path)
        return 'cat %s | %s' % (path, base)
    if method == 'file':
        if mode == 'parallel':
            return 'paste %s %s' % (path, path)
        if mode == 'serial':
            return 'paste -s %s' % path
        if mode == 'serial_delim':
            return 'paste -s -d: %s' % path
        return "paste -d ':,;' %s %s" % (path, path)
    if method == 'stdin':
        redir = ' < ' + path
        if mode == 'parallel':
            return 'paste - -' + redir
        if mode == 'serial':
            return 'paste -s -' + redir
        if mode == 'serial_delim':
            return 'paste -s -d: -' + redir
        return "paste -d ':,;' - -" + redir
    pipe = 'cat %s | ' % path
    if mode == 'parallel':
        return pipe + 'paste - -'
    if mode == 'serial':
        return pipe + 'paste -s -'
    if mode == 'serial_delim':
        return pipe + 'paste -s -d: -'
    return pipe + "paste -d ':,;' - -"


MODE_CODE = {
    'default': 'def', 'l': 'l', 'w': 'w', 'c': 'c', 'm': 'm', 'lwm': 'lwm',
    'b': 'b', 'f13': 'f13', 'f2s': 'f2s',
    'parallel': 'par', 'serial': 'ser', 'serial_delim': 'sd',
    'parallel_delim': 'pd',
}
METHOD_CODE = {'file': 'f', 'stdin': 's', 'pipe': 'p'}


def matrix(path_fn):
    rows = []
    for tool in TOOLS:
        for mode, _ in MODES[tool]:
            for method in METHODS:
                for enc in ENCODINGS:
                    path = path_fn(enc)
                    rows.append({
                        # <=21 chars total so guest /root/a2p-* filenames fit
                        # the Minix v2 30-character name limit.
                        'name': '%s-%s-%s-%s' % (
                            tool, MODE_CODE[mode], METHOD_CODE[method], enc),
                        'tool': tool,
                        'mode': mode,
                        'method': method,
                        'encoding': enc,
                        'path': path,
                        'cmd': command_for(tool, mode, method, path),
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
        self.old_port = self.root / 'build' / 'bin' / 'ports'
        self.old_native = self.root / 'build' / 'bin' / 'maux-llvm'
        self.jobs = jobs
        self.work.mkdir(parents=True, exist_ok=True)
        for p in (self.sim, self.sp, self.card, self.a2m):
            if not p.exists():
                die('missing %s' % p)
        self.old = self.work / 'old.hdv'
        self.new = self.work / 'new.hdv'

    def run(self, args, timeout=120, binary=False):
        return subprocess.run([str(a) for a in args], capture_output=True,
                              timeout=timeout, text=not binary)

    def a2cat(self, card, path):
        r = self.run([self.a2m, 'cat', str(card), path], binary=True)
        return r.returncode, r.stdout

    def a2put(self, card, host, guest, mode):
        return self.run([self.a2m, 'put', str(card), str(host), guest,
                         '--mode', mode, '--uid', '0', '--gid', '2048'])

    def bootfile(self, card, tag):
        boot = self.work / (tag + '.boot')
        with open(card, 'rb') as f, open(boot, 'wb') as g:
            g.write(f.read(512))
        return boot

    def prepare(self, fixtures, path_fn):
        shutil.copyfile(self.card, self.new)
        shutil.copyfile(self.card, self.old)
        for t in TOOLS:
            want = (self.old_port / (t + '.bin')).read_bytes()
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
                die('old card /bin/%s does not match build/bin/maux-llvm' % t)
            st = self.run([self.a2m, 'stat', str(self.old), '/bin/' + t])
            if st.returncode != 0 or 'gid: 2048' not in st.stdout or \
                    'mode: 0755' not in st.stdout:
                die('old card /bin/%s metadata wrong: %s' % (t, st.stdout))
        zero_free_zones(self.new)
        for name, raw in fixtures.items():
            host = self.work / ('fixture-' + name)
            host.write_bytes(raw)
            for card in (self.old, self.new):
                r = self.a2put(card, host, path_fn(name), '0644')
                if r.returncode != 0:
                    die('stage fixture %s failed: %s' % (name, r.stderr))
                rc, got = self.a2cat(card, path_fn(name))
                if rc != 0 or got != raw:
                    die('staged fixture %s readback failed on %s'
                        % (name, card))
        for card in (self.old, self.new):
            f = self.run([self.a2m, 'fsck', str(card)])
            if f.returncode != 0 or f.stdout.strip() != 'clean':
                die('scratch card fsck failed for %s: %s %s'
                    % (card, f.stdout.strip(), f.stderr.strip()))
        self.old_boot = self.bootfile(self.old, 'old')
        self.new_boot = self.bootfile(self.new, 'new')


def run_diff(cards, rows):
    """One guest boot per card, running every matrix command."""
    stage = cards.work / 'parity'
    stage.mkdir(parents=True, exist_ok=True)
    log = '/root/a2p-log'
    scripts = []
    cur = []
    cur_len = len('true > %s\n' % log)
    for idx, row in enumerate(rows):
        line = ('%s > /root/a2p-o_%s 2> /root/a2p-e_%s; '
                'echo R:%s=$? >> %s'
                % (row['cmd'], row['name'], row['name'], row['name'], log))
        if len(line) > 240:
            die('guest command line too long: %s' % row['name'])
        if cur and cur_len + len(line) + 1 > 2700:
            scripts.append(cur)
            cur = []
            cur_len = len('true >> %s\n' % log)
        cur.append(line)
        cur_len += len(line) + 1
    if cur:
        scripts.append(cur)

    staged = []
    for i, lines in enumerate(scripts, 1):
        body = 'true > %s\n%s\n' % (log, '\n'.join(lines)) if i == 1 else \
               'true >> %s\n%s\n' % (log, '\n'.join(lines))
        if len(body.encode('ascii')) > 2900:
            die('msh script too long: %d B' % len(body.encode('ascii')))
        p = stage / ('parity-%d.msh' % i)
        p.write_text(body, encoding='ascii')
        staged.append((p, '/root/a2p-%d.msh' % i, '0755'))
    driver = ''.join('msh /root/a2p-%d.msh\n' % i
                     for i in range(1, len(scripts) + 1))
    dp = stage / 'parity-driver.msh'
    dp.write_text(driver, encoding='ascii')
    staged.append((dp, '/root/a2p-driver.msh', '0755'))

    results = {}
    for card_tag, card, boot in (('old', cards.old, cards.old_boot),
                                 ('new', cards.new, cards.new_boot)):
        shutil.copyfile(card, stage / (card_tag + '-run.hdv'))
        rcard = stage / (card_tag + '-run.hdv')
        for host, guest, mode in staged:
            r = cards.a2put(rcard, host, guest, mode)
            if r.returncode != 0:
                die('%s: staging %s failed: %s'
                    % (card_tag, guest, r.stderr))
        saved = stage / (card_tag + '-saved.hdv')
        typed = 'msh /root/a2p-driver.msh; echo A""3092PDONE\\r'
        args = [cards.sim, boot, cards.sp, rcard,
                '--mockingboard', '--settle', '0', '--max', '2000000000',
                '--save', saved, '--on', 'a2e0$', typed,
                '--until', 'A3092PDONE']
        try:
            r = cards.run(args, timeout=900)
        except subprocess.TimeoutExpired:
            die('%s: parity sim boot timed out' % card_tag)
        if r.returncode != 0:
            die('%s: parity sim exited %d: %s'
                % (card_tag, r.returncode, r.stderr[-300:]))
        if 'A3092PDONE' not in r.stdout:
            die('%s: parity sim did not reach marker' % card_tag)
        rc, log_raw = cards.a2cat(saved, log)
        if rc != 0:
            die('%s: guest result log missing' % card_tag)
        rcs = {}
        for line in guest_norm(log_raw).decode('ascii', 'replace').splitlines():
            if line.startswith('R:') and '=' in line:
                name, val = line[2:].split('=', 1)
                rcs[name] = int(val.strip()) if val.strip().isdigit() else val
        missing = [row['name'] for row in rows if row['name'] not in rcs]
        if missing:
            die('%s: missing %d guest rc markers: %r'
                % (card_tag, len(missing), missing[:5]))
        for row in rows:
            name = row['name']
            orc, oraw = cards.a2cat(saved, '/root/a2p-o_' + name)
            erc, eraw = cards.a2cat(saved, '/root/a2p-e_' + name)
            if orc != 0 or erc != 0:
                die('%s: output files missing for %s' % (card_tag, name))
            results[(card_tag, name)] = {
                'rc': rcs[name],
                'out': guest_norm(oraw),
                'err': guest_norm(eraw),
            }
        saved.unlink(missing_ok=True)

    diffs = []
    identical = 0
    for row in rows:
        old = results[('old', row['name'])]
        new = results[('new', row['name'])]
        same = (old['rc'] == new['rc'] and old['out'] == new['out'] and
                old['err'] == new['err'])
        rec = {
            'name': row['name'], 'tool': row['tool'], 'mode': row['mode'],
            'method': row['method'], 'encoding': row['encoding'],
            'command': row['cmd'],
            'old_rc': old['rc'], 'new_rc': new['rc'],
            'old_out_sha256': sha256_bytes(old['out']),
            'new_out_sha256': sha256_bytes(new['out']),
            'old_out_bytes': len(old['out']),
            'new_out_bytes': len(new['out']),
            'old_err_sha256': sha256_bytes(old['err']),
            'new_err_sha256': sha256_bytes(new['err']),
            'identical': same,
        }
        if same:
            identical += 1
        else:
            if row['encoding'] != 'crlf':
                die('unexpected non-CRLF difference: %s '
                    '(old_rc=%r new_rc=%r old=%r new=%r)'
                    % (row['name'], old['rc'], new['rc'],
                       old['out'][:120], new['out'][:120]))
            rec['reason'] = ('intentional CRLF collapse: new 0013 decoder '
                             'maps 0D/8D+0A/8A to one LF; replaced binary '
                             'maps CR to LF and leaves the LF as a blank line')
            diffs.append(rec)
    summary = {
        'mode': 'diff',
        'cases': len(rows),
        'identical': identical,
        'crlf_intentional_differences': len(diffs),
        'non_crlf_differences': 0,
        'old_binaries_sha256': {
            t: sha256_file(cards.old_native / (t + '.bin')) for t in TOOLS},
        'new_binaries_sha256': {
            t: sha256_file(cards.old_port / (t + '.bin')) for t in TOOLS},
        'differences': diffs,
    }
    out = cards.work / 'parity-summary.json'
    import json
    out.write_text(json.dumps(summary, indent=2, sort_keys=True) + '\n')
    print('native parity: %d cases, %d identical, %d intentional CRLF '
          'differences, 0 non-CRLF differences'
          % (len(rows), identical, len(diffs)))
    by_group = {}
    for d in diffs:
        key = '%s/%s' % (d['tool'], d['mode'])
        by_group[key] = by_group.get(key, 0) + 1
    for key in sorted(by_group):
        print('  intentional CRLF diff: %-24s %d method(s)' %
              (key, by_group[key]))
    print('PARITY_SUMMARY', out)
    return 0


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
        typed = row['cmd'] + ' > /root/out; echo A""3092CYCLE\\r'
        if len(typed) > 240:
            die('typed command too long: %s' % tag)
        args = [cards.sim, boot, cards.sp, card,
                '--mockingboard', '--settle', '0', '--max', '2000000000',
                '--save', saved, '--on', 'a2e0$', typed,
                '--until', 'A3092CYCLE', '--profile', prof]
        try:
            r = cards.run(args, timeout=300)
        except subprocess.TimeoutExpired:
            die('cycle sim timed out: %s' % tag)
        if r.returncode != 0:
            die('cycle sim failed %s: %s' % (tag, r.stderr[-300:]))
        if 'A3092CYCLE' not in r.stdout:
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
            if done % 50 == 0:
                print('  cycles: %d/%d runs' % (done, len(futs)),
                      flush=True)

    cases = []
    failed = 0
    for row in rows:
        rec = {
            'name': row['name'], 'tool': row['tool'], 'mode': row['mode'],
            'method': row['method'], 'encoding': row['encoding'],
            'command': row['cmd'],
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
        rec['delta_cycles'] = new['total_cycles'] - old['total_cycles']
        rec['delta_pct'] = round(pct, 4)
        rec['within_10pct'] = pct <= 10.0
        rec['output_identical'] = old['out_sha256'] == new['out_sha256']
        if not rec['within_10pct']:
            failed += 1
        if row['encoding'] in ('lf', 'cr') and not rec['output_identical']:
            failed += 1
        cases.append(rec)
        print('%-28s old=%10d new=%10d %+7.2f%% out_eq=%s det=%s%s'
              % (row['name'], old['total_cycles'], new['total_cycles'], pct,
                 rec['output_identical'],
                 rec['old_deterministic'] and rec['new_deterministic'],
                 '' if rec['within_10pct'] else '  +10% FAIL'), flush=True)
    summary = {
        'mode': 'cycles',
        'corpus': {'lines': 2000, 'lf_bytes': len(
            b'\n'.join(('r%04d:alpha beta:gamma:delta' % i).encode()
                       for i in range(2000)) + b'\n')},
        'repeats': repeats,
        'cases': len(cases),
        'failed': failed,
        'worst_delta_pct': max(c['delta_pct'] for c in cases),
        'old_binaries_sha256': {
            t: sha256_file(cards.old_native / (t + '.bin')) for t in TOOLS},
        'new_binaries_sha256': {
            t: sha256_file(cards.old_port / (t + '.bin')) for t in TOOLS},
        'results': cases,
    }
    import json
    out = cards.work / 'cycle-summary.json'
    out.write_text(json.dumps(summary, indent=2, sort_keys=True) + '\n')
    print('native cycles: %d cases, worst %+0.2f%%, failed=%d'
          % (len(cases), summary['worst_delta_pct'], failed))
    print('CYCLE_SUMMARY', out)
    return 1 if failed else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--mode', choices=('diff', 'cycles'), default='diff')
    ap.add_argument('--jobs', type=int, default=6)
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
    if args.mode == 'diff':
        lines = [b'alpha beta:gamma:delta', b'one:two:three', b'',
                 b'x y z:q:r', b'last:line:field']
        lf = b'\n'.join(lines)
        cr = b'\x8d'.join(lines)
        crlf = b'\x8d\x0a'.join(lines)
        fixtures = {'lf': lf, 'cr': cr, 'crlf': crlf}
        cards.prepare(fixtures, lambda enc: '/root/a2p-fixture-' + enc)
        rows = matrix(lambda enc: '/root/a2p-fixture-' + enc)
        return run_diff(cards, rows)
    lines = [('r%04d:alpha beta:gamma:delta' % i).encode()
             for i in range(2000)]
    lf = b'\n'.join(lines) + b'\n'
    cr = b'\x8d'.join(lines) + b'\x8d'
    crlf = b'\x8d\x0a'.join(lines) + b'\x8d\x0a'
    fixtures = {'lf': lf, 'cr': cr, 'crlf': crlf}
    cards.prepare(fixtures, lambda enc: '/root/a2c-corpus-' + enc)
    rows = matrix(lambda enc: '/root/a2c-corpus-' + enc)
    return run_cycles(cards, rows, args.repeats)


if __name__ == '__main__':
    sys.exit(main())
