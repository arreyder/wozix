#!/usr/bin/env python3
"""A2-743: host verifier for an m7-phase5 MAME run.

Usage: check-m7-phase5-run.py RUN_DIR [--a2minix PATH] [--unit2-bytes N]

RUN_DIR is the emu-run.sh out dir: transcript.txt (80-col OCR of the
guest screen) plus disk.hdv (the booted 2-unit card, mutated by the run).
Verifies:
  (a) every required P5_<TAG>=PASS marker in transcript.txt, zero
      P5_*=FAIL lines, and the P5-DONE boot sentinel; exactly one of
      C_SELFMAKE / C_SELFMAKE_SKIP is PASS;
  (b) unit 2 (card block 65536) extracted from disk.hdv is fsck-clean
      under both a2minix and /sbin/fsck.minix -f, and its post-run state
      is what the guest scripts leave: CONTENT, LINKED, MODES and ABSENT
      below, and no overlong (>54 char) name under /.
Pre-cutover VFS_RENAME / VFS_SETATTR are refused by design (A2-747), so
pre-cutover mv copies (new inode) and the hard-link-preserving mv and the
chmods run post-cutover (A2-845). test_m7_phase5_contract.py replays the
scripts against these tables on the host.
Prints one line per check and "check-m7-phase5: PASS|FAIL".
"""
import argparse
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# Fixed markers (the staged guest script emits exactly one of the
# C_SELFMAKE pair, chosen by M7_PHASE5_SELFMAKE at stage time).
REQUIRED = """DF_MINIX_ROW DF_MINIX_K DF_PRODOS DF_NOPE DF_OVERLONG LN_LINK
LN_CAT LN_USAGE LN_PRODOS MV_ORDER DF_CONSOLE DF_MNT C_CUTOVER
C_DF_ROOT C_DF_MNT C_DF_TTY C_MV_HL C_CHMOD_HL C_MV_HL_CAT C_LINK C_LINK_CAT C_MV C_RM C_CHMOD
C_OVERLONG C_LINK2 C_LINK2_CAT C_REPEAT C_MV2 C_RM2""".split()

# Guest echo bytes after the console transform (strip high bit, CR -> LF).
P5DATA = b'P5DATA\n'
P5DATA2 = b'P5DATA2\n'
P5DATA3 = b'P5DATA3\n'

UNIT2_BLOCK = 65536

# Post-run state of the Minix root.
CONTENT = (('/P5B', P5DATA), ('/P5C', P5DATA), ('/P5N', P5DATA),
           ('/P5D', P5DATA2), ('/P5D2', P5DATA2), ('/P5G', P5DATA3))
LINKED = ('/P5B', '/P5C')
MODES = (('/P5C', '0644'), ('/P5G', '0600'))
ABSENT = ('/P5A', '/P5M', '/P5E', '/P5E2', '/P5F', '/P5F2')


def guest_bytes(raw):
    """Undo the guest console encoding (high-bit ASCII, CR ends)."""
    return bytes(b & 0x7F for b in raw).replace(b'\r', b'\n')


def check_markers(text):
    """Pure check of the transcript markers; returns a list of issues."""
    issues = []
    for tag in REQUIRED:
        m = re.search(r'(?m)P5_%s=(PASS|FAIL)' % re.escape(tag), text)
        if not m:
            issues.append('missing marker P5_%s' % tag)
        elif m.group(1) != 'PASS':
            issues.append('marker P5_%s is FAIL' % tag)
    selfmake = re.search(r'(?m)P5_C_SELFMAKE=(PASS|FAIL)', text)
    skip = re.search(r'(?m)P5_C_SELFMAKE_SKIP=(PASS|FAIL)', text)
    sm_ok = bool(selfmake) and selfmake.group(1) == 'PASS'
    sk_ok = bool(skip) and skip.group(1) == 'PASS'
    if sm_ok == sk_ok:  # neither PASS, or both: the run is inconsistent
        issues.append('want exactly one of C_SELFMAKE / C_SELFMAKE_SKIP PASS')
    if not re.search(r'(?m)P5-DONE', text):
        issues.append('missing P5-DONE boot sentinel')
    return issues


def check_timeout(text, result):
    """Say so when the run was cut off rather than the guest failing.

    The marks in result.json are the guest staging a new process's
    arguments. One within 60 s of the end of a run with no P5-DONE means
    commands were still being started when MAME stopped."""
    if not result or result.get('complete') or 'P5-DONE' in text:
        return None
    end, marks = result.get('emu_time'), result.get('marks')
    if not end or not marks or end - marks[-1][1] > 60:
        return None
    return ('time limit: the guest was still starting processes %.0f s before '
            'the run ended at %.0f s; missing markers are not failed commands'
            % (end - marks[-1][1], end))


def check_names(names):
    """Pure check of unit-2 root names; returns a list of issues."""
    return ['overlong name: %s' % n for n in names if len(n) > 54]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('run')
    ap.add_argument('--a2minix', default=os.environ.get(
        'A2MINIX', os.path.join(ROOT, 'build', 'tools', 'a2minix')))
    ap.add_argument('--unit2-bytes', type=int, default=0)
    a = ap.parse_args()
    bad = []
    notes = []

    def note(s):
        notes.append(s)
        print(s)

    tpath = os.path.join(a.run, 'transcript.txt')
    try:
        with open(tpath, errors='replace') as f:
            text = f.read()
    except OSError as e:
        print('check-m7-phase5: FAIL (no transcript: %s)' % e)
        return 1
    for issue in check_markers(text):
        bad.append(issue)
    try:
        with open(os.path.join(a.run, 'result.json')) as f:
            result = json.load(f)
    except (OSError, ValueError):
        result = None
    cut_off = check_timeout(text, result)
    if cut_off:
        bad.insert(0, cut_off)
    note('markers: %d required checked' % len(REQUIRED))

    hpath = os.path.join(a.run, 'disk.hdv')
    try:
        size = os.path.getsize(hpath)
    except OSError as e:
        print('check-m7-phase5: FAIL (no disk.hdv: %s)' % e)
        return 1
    nbytes = a.unit2_bytes or (size - UNIT2_BLOCK * 512)
    if nbytes <= 0:
        print('check-m7-phase5: FAIL (unit 2 size %d)' % nbytes)
        return 1
    unit2 = os.path.join(a.run, 'unit2-after.img')
    with open(hpath, 'rb') as f:
        f.seek(UNIT2_BLOCK * 512)
        data = f.read(nbytes)
    open(unit2, 'wb').write(data)
    note('unit2: extracted %d B' % len(data))

    def run(cmd):
        p = subprocess.run(cmd, capture_output=True, text=True)
        return p.returncode, (p.stdout + p.stderr).strip()

    def qrun(cmd):
        p = subprocess.run(cmd, capture_output=True)
        return p.returncode, p.stdout

    rc, out = run([a.a2minix, 'fsck', unit2])
    note('a2minix fsck rc=%d' % rc)
    if rc:
        bad.append('a2minix fsck not clean')
    rc, out = run(['/sbin/fsck.minix', '-f', unit2])
    note('fsck.minix -f rc=%d' % rc)
    if rc:
        bad.append('fsck.minix -f not clean:\n' + out)

    def cat(path):
        return qrun([a.a2minix, 'cat', unit2, path])

    def stat(path):
        rc, out = qrun([a.a2minix, 'stat', unit2, path])
        d = {}
        for line in out.decode(errors='replace').splitlines():
            for k, v in re.findall(r'(inode|links|mode|size):\s*(\S+)', line):
                d[k] = v
        return rc, d

    for path, want in CONTENT:
        rc, b = cat(path)
        ok = rc == 0 and guest_bytes(b) == want
        note('%s bytes=%r %s' % (path, guest_bytes(b)[:12], 'ok' if ok else 'MISMATCH'))
        if not ok:
            bad.append('%s content mismatch' % path)
    rc_b, st_b = stat(LINKED[0])
    rc_c, st_c = stat(LINKED[1])
    linked = (rc_b == 0 and rc_c == 0 and
              st_b.get('inode') == st_c.get('inode') and
              st_b.get('links', '1') != '1')
    note('/P5B inode=%s links=%s /P5C inode=%s links=%s %s' % (
        st_b.get('inode'), st_b.get('links'), st_c.get('inode'),
        st_c.get('links'), 'linked' if linked else 'NOT LINKED'))
    if not linked:
        bad.append('/P5B and /P5C are not one hardlinked inode')
    for path, mode in MODES:
        rc, st = stat(path)
        ok = rc == 0 and st.get('mode') == mode
        note('%s mode=%s %s' % (path, st.get('mode'), 'ok' if ok else 'MISMATCH'))
        if not ok:
            bad.append('%s mode is not %s' % (path, mode))
    for path in ABSENT:
        rc, _ = cat(path)
        note('%s rc=%d (want absent)' % (path, rc))
        if rc == 0:
            bad.append('%s still exists after mv/rm' % path)
    rc, out = qrun([a.a2minix, 'ls', unit2, '/'])
    names = [ln.strip().rstrip('/') for ln in
             out.decode(errors='replace').splitlines() if ln.strip()]
    note('/ names: %s' % ' '.join(names))
    bad.extend(check_names(names))

    for x in bad:
        print('FAIL:', x)
    print('check-m7-phase5: ' + ('PASS' if not bad else 'FAIL'))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
