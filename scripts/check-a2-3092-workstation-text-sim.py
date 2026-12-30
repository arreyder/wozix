#!/usr/bin/env python3
"""A2-3092: shipped sbase /bin/{wc,cut,paste} on the real card in sim.

Boots the ACTUAL build/disks/maux-direct-workstation.hdv built by
scripts/build-direct-workstation-image.sh, proves /bin/wc, /bin/cut and
/bin/paste are build/bin/ports/{wc,cut,paste}.bin (the 65C02 sbase ports),
then exercises the shipped 65C02 binaries in the guest against exact Python
oracles:
  * Unix LF ($0A), Apple II CR/high-bit ($8D, bit 7 set), CRLF, mixed,
    blank lines, empty files, final unterminated lines, and a CRLF pair
    split across the 1 KiB read boundary;
  * records >255 B and >512 B (including a >512 B field);
  * file arguments, stdin (`-`, direct redirect) and pipes for all tools;
  * wc -c raw bytes vs -m/-l/-w decoded 7-bit text, default -l -w -c,
    single flags, multi-file total, missing-file continuation, usage errors;
  * cut -b/-c streaming ranges and -d/-f/-s field selection, escapes,
    multi-byte delimiters, linear scans and bounded line memory;
  * paste parallel/serial, delimiter cycling/NUL suppression, shared stdin
    operands, empty/unterminated inputs and exact output termination;
  * 2,000-line / >=16 KiB stress corpora in LF, CR and CRLF (file/stdin/pipe)
    in a second fresh-card boot so the small root volume never fills;
  * WOZIX_NO_OFFLOAD / WOZIX_OFFLOAD_TRACE env prefixes are harmless (these
    tools have no offload path); exact stdout, stderr and exit codes.

The guest corpus is split into <=2900 B msh scripts (msh slurp cap).

usage: check-a2-3092-workstation-text-sim.py SIM SPROM WORKDIR CARD ROOT
"""
import hashlib
import re
import shutil
import subprocess
import sys
from pathlib import Path

if len(sys.argv) != 6:
    sys.exit(__doc__)
SIM, SPROM, W, CARD, ROOT = sys.argv[1:6]
ROOT = Path(ROOT)
WORK = Path(W)
WORK.mkdir(parents=True, exist_ok=True)
A2M = ROOT / 'build' / 'tools' / 'a2minix'
if not A2M.exists():
    sys.exit('check-a2-3092-workstation-text-sim: missing %s' % A2M)
TOOLS_DIR = ROOT / 'build' / 'bin' / 'ports'
for tool in ('wc', 'cut', 'paste'):
    p = TOOLS_DIR / (tool + '.bin')
    if not p.exists():
        sys.exit('check-a2-3092-workstation-text-sim: missing %s' % p)
    e = TOOLS_DIR / (tool + '.bin.elf')
    if not e.exists():
        sys.exit('check-a2-3092-workstation-text-sim: missing %s' % e)

checks = fails = 0


def check(ok, what, detail=''):
    global checks, fails
    checks += 1
    if ok:
        print('  ok   ' + what)
    else:
        fails += 1
        print('  FAIL ' + what + ((': ' + str(detail)) if detail else ''))


def guest_norm(raw):
    d = bytes(b & 0x7F for b in raw)
    return d.replace(b'\r\n', b'\n').replace(b'\r', b'\n')


def a2cat(card, path):
    r = subprocess.run([str(A2M), 'cat', str(card), path],
                       capture_output=True)
    return r.returncode, r.stdout


def a2put(card, host_path, guest, mode):
    r = subprocess.run([str(A2M), 'put', str(card), str(host_path), guest,
                        '--mode', mode], capture_output=True)
    return r.returncode, r.stderr.decode('latin-1', 'replace')


def maux_decode(raw):
    """The shipped tools' explicit text decoder (one pass, whole stream)."""
    out = bytearray()
    prev_cr = False
    for b in raw:
        c = b & 0x7F
        if prev_cr:
            prev_cr = False
            if c == 0x0A:
                continue
        if c == 0x0D:
            c = 0x0A
            prev_cr = True
        out.append(c)
    return bytes(out)


def text_lines(decoded):
    """Split decoded bytes into (content, terminated) logical lines."""
    out = []
    start = 0
    for i, b in enumerate(decoded):
        if b == 0x0A:
            out.append((decoded[start:i], True))
            start = i + 1
    if start < len(decoded):
        out.append((decoded[start:], False))
    return out


def parse_ranges(spec):
    ranges = []
    if not spec:
        raise ValueError('empty list')
    for part in spec.replace(' ', ',').split(','):
        if not part:
            raise ValueError('empty list item')
        if '-' in part:
            a, b = part.split('-', 1)
            lo = int(a) if a else 1
            hi = int(b) if b else None
        else:
            lo = hi = int(part)
        if lo <= 0 or (hi is not None and hi < lo):
            raise ValueError('bad list')
        ranges.append((lo, hi))
    return ranges


def in_ranges(n, ranges):
    for lo, hi in ranges:
        if n < lo:
            return False
        if hi is None or n <= hi:
            return True
    return False


# --------------------------------------------------------------- oracles --

WHITESPACE = set(b' \t\n\v\f\r')


def wc_counts(raw):
    dec = maux_decode(raw)
    lines = dec.count(0x0A)
    words = 0
    inword = False
    for b in dec:
        if b in WHITESPACE:
            if inword:
                words += 1
                inword = False
        else:
            inword = True
    if inword:
        words += 1
    return {
        'l': lines,
        'w': words,
        'c': len(raw),
        'm': len(dec),
    }


def wc_fields(flags):
    lflag = 'l' in flags
    wflag = 'w' in flags
    cmode = None
    for f in flags:
        if f in ('c', 'm'):
            cmode = f
    if not lflag and not wflag and cmode is None:
        cmode = 'c'
        lflag = wflag = True
    return lflag, wflag, cmode


def wc_format(counts, flags, name=None):
    lflag, wflag, cmode = wc_fields(flags)
    parts = []
    if lflag:
        parts.append(str(counts['l']))
    if wflag:
        parts.append(str(counts['w']))
    if cmode:
        parts.append(str(counts[cmode]))
    s = ' '.join(parts)
    if name is not None:
        s += ' ' + name
    return (s + '\n').encode('ascii')


def wc_digits(v):
    return len(str(v))


def wc_render(rows, flags, saw_stdin=False, noperand=0, has_file=None,
              total_counts=None):
    """GNU wc right-aligned columns across all rows and the total."""
    lflag, wflag, cmode = wc_fields(flags)
    nf = int(lflag) + int(wflag) + (1 if cmode else 0)
    width = 1
    for counts, _name in rows:
        if lflag:
            width = max(width, wc_digits(counts['l']))
        if wflag:
            width = max(width, wc_digits(counts['w']))
        if cmode:
            width = max(width, wc_digits(counts[cmode]))
    if total_counts is not None:
        if lflag:
            width = max(width, wc_digits(total_counts['l']))
        if wflag:
            width = max(width, wc_digits(total_counts['w']))
        if cmode:
            width = max(width, wc_digits(total_counts[cmode]))
    if has_file is None:
        has_file = any(name not in (None, '-') for _c, name in rows)
    if (saw_stdin and noperand > 1) or (
            not has_file and len(rows) > 0 and nf > 1):
        width = 7

    def fmt(counts, name):
        vals = []
        if lflag:
            vals.append(counts['l'])
        if wflag:
            vals.append(counts['w'])
        if cmode:
            vals.append(counts[cmode])
        line = ' '.join(str(v).rjust(width) for v in vals)
        if name is not None:
            line += ' ' + name
        return (line + '\n').encode('ascii')

    out = bytearray()
    for counts, name in rows:
        out += fmt(counts, name)
    if total_counts is not None:
        out += fmt(total_counts, 'total')
    return bytes(out)


def wc_oracle(raw, flags, name=None):
    c = wc_counts(raw)
    return wc_render([(c, name)], flags,
                     saw_stdin=(name == '-'),
                     noperand=(0 if name is None else 1),
                     has_file=(name not in (None, '-')),
                     total_counts=None)


def wc_multi_oracle(items, flags, force_total=False):
    """items = [(raw, name), ...]; emits total for >1 operand (or missing)."""
    rows = [(wc_counts(raw), name) for raw, name in items]
    noperand = len(items) + (1 if force_total else 0)
    has_total = force_total or len(items) > 1
    total = {'l': 0, 'w': 0, 'c': 0, 'm': 0}
    for c, _name in rows:
        for k in total:
            total[k] += c[k]
    return wc_render(rows, flags,
                     saw_stdin=any(name == '-' for _c, name in rows),
                     noperand=noperand,
                     has_file=any(name not in (None, '-')
                                  for _c, name in rows),
                     total_counts=(total if has_total else None))


def cut_bytes_oracle(raw, ranges_spec):
    ranges = parse_ranges(ranges_spec)
    out = bytearray()
    for content, _term in text_lines(maux_decode(raw)):
        for i, b in enumerate(content, 1):
            if in_ranges(i, ranges):
                out.append(b)
        out.append(0x0A)
    return bytes(out)


def cut_fields_oracle(raw, delim, fields_spec, sflag=False):
    ranges = parse_ranges(fields_spec)
    out = bytearray()
    for content, _term in text_lines(maux_decode(raw)):
        if delim not in content:
            if not sflag:
                out += content + b'\n'
            continue
        parts = content.split(delim)
        chosen = [parts[i - 1] for i in range(1, len(parts) + 1)
                  if in_ranges(i, ranges)]
        out += delim.join(chosen) + b'\n'
    return bytes(out)


def paste_lines(raw):
    dec = maux_decode(raw)
    out = []
    start = 0
    for i, b in enumerate(dec):
        if b == 0x0A:
            out.append(dec[start:i])
            start = i + 1
    if start < len(dec):
        out.append(dec[start:])
    return out


def paste_oracle(operands, files, stdin_raw=b'', seq=False, delims=b'\t'):
    out = bytearray()
    if not delims:
        return None

    def emit_delim(idx):
        d = delims[idx % len(delims)]
        if d:
            out.append(d)

    stdin_lines = paste_lines(stdin_raw)
    stdin_pos = 0
    if seq:
        used = False
        for op in operands:
            if op == '-':
                lines = stdin_lines if not used else []
                used = True
            else:
                lines = paste_lines(files[op])
            for j, line in enumerate(lines):
                if j:
                    emit_delim(j - 1)
                out += line
            out.append(0x0A)
        return bytes(out)

    file_lines = [None if op == '-' else paste_lines(files[op])
                  for op in operands]
    curs = [0] * len(operands)
    while True:
        once = False
        row = []
        for i, op in enumerate(operands):
            if op == '-':
                if stdin_pos < len(stdin_lines):
                    line = stdin_lines[stdin_pos]
                    stdin_pos += 1
                    once = True
                else:
                    line = None
            else:
                if curs[i] < len(file_lines[i]):
                    line = file_lines[i][curs[i]]
                    curs[i] += 1
                    once = True
                else:
                    line = None
            row.append(line)
        if not once:
            break
        for i, line in enumerate(row):
            if i:
                emit_delim(i - 1)
            if line is not None:
                out += line
        out.append(0x0A)
    return bytes(out)


# ------------------------------------------------------------- provenance --

print('== A2-3092 provenance / bar 1, 4, 6 checks ==')
for tool in ('wc', 'cut', 'paste'):
    brc, bcard = a2cat(CARD, '/bin/' + tool)
    bbuild = (TOOLS_DIR / (tool + '.bin')).read_bytes()
    check(brc == 0 and bcard == bbuild,
          'card /bin/%s is byte-identical to build/bin/ports/%s.bin (%d B)'
          % (tool, tool, len(bbuild)))
    st = subprocess.run([str(A2M), 'stat', str(CARD), '/bin/' + tool],
                        capture_output=True, text=True)
    stxt = st.stdout
    check(st.returncode == 0 and 'mode: 0755' in stxt and
          'uid: 0' in stxt and 'gid: 2048' in stxt and
          'aux: $0800' in stxt and ('size: %d' % len(bbuild)) in stxt,
          'card /bin/%s mode 0755 uid 0 gid 2048 aux $0800 size %d'
          % (tool, len(bbuild)), stxt)
    check(0 < len(bbuild) < 0xB700,
          'sbase %s binary is %d B (< 46848 B userland image cap)'
          % (tool, len(bbuild)))
    elfs = [str(TOOLS_DIR / (tool + '.bin.elf'))]
    r = subprocess.run([sys.executable, '-I', '-B',
                        str(ROOT / 'scripts' / 'check-tool-stack.py')] + elfs,
                       cwd=str(ROOT), capture_output=True, text=True)
    check(r.returncode == 0 and 'PASS' in r.stdout,
          'check-tool-stack PASS for %s below $BE00' % tool,
          r.stdout[-200:] + r.stderr[-200:])

mrc_m, mraw_m = a2cat(CARD, '/etc/bin-manifest.txt')
mlines = mraw_m.decode('latin-1').splitlines() if mrc_m == 0 else []
check(mrc_m == 0 and len(mlines) == 14,
      'card /etc/bin-manifest.txt is readable with header + 13 rows '
      '(wc/cut/paste/tail sbase + sort/uniq/nl/expand/unexpand/grep/tsort native A2-3119/A2-3321/A2-3474/A2-3617 + echo/printf native A2-3199)',
      'rc=%d lines=%d' % (mrc_m, len(mlines)))
check(bool(mlines) and mlines[0] ==
      '# name\tsource\tversion\tbuild\tsha256\tbytes\ttoolchain',
      'card /etc/bin-manifest.txt header is the 7-column TSV contract',
      repr(mlines[:1]))
for tool, patch in (('wc', '0013-maux-wc-cut-paste-raw-io.patch'),
                    ('cut', '0013-maux-wc-cut-paste-raw-io.patch'),
                    ('paste', '0013-maux-wc-cut-paste-raw-io.patch'),
                    ('tail', '0011-tail-cat-maux-conformance.patch')):
    brc2, bcard2 = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in mlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard2).hexdigest() if brc2 == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard2)) and
          all(fields[i] for i in (1, 2, 3, 6)) and
          patch in fields[1] and
          '-Oz -ffunction-sections -fdata-sections' in fields[3],
          'card manifest /bin/%s row sha256/bytes match shipped bytes'
          % tool,
          repr(rows[:1]))
for tool in ('echo', 'printf'):
    brc2, bcard2 = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in mlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard2).hexdigest() if brc2 == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard2)) and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card manifest /bin/%s row sha256/bytes match shipped bytes'
          % tool,
          repr(rows[:1]))
for tool in ('tsort',):
    brc2, bcard2 = a2cat(CARD, '/bin/' + tool)
    rows = [l for l in mlines[1:] if l.startswith(tool + '\t')]
    fields = rows[0].split('\t') if len(rows) == 1 else []
    want_sha = hashlib.sha256(bcard2).hexdigest() if brc2 == 0 else ''
    check(len(rows) == 1 and len(fields) == 7 and
          fields[0] == tool and fields[4] == want_sha and
          fields[5] == str(len(bcard2)) and
          'patch 0047' in fields[1] and
          all(fields[i] for i in (1, 2, 3, 6)),
          'card manifest /bin/%s row sha256/bytes/patch 0047 match'
          % tool,
          repr(rows[:1]))
mnames = sorted(l.split('\t', 1)[0] for l in mlines[1:] if l.strip())
check(mnames == ['cut', 'echo', 'expand', 'grep', 'nl', 'paste', 'printf',
                 'sort', 'tail', 'tsort', 'unexpand', 'uniq', 'wc'],
      'card /etc/bin-manifest.txt rows are exactly wc/cut/paste/tail + sort/uniq/nl/expand/unexpand/grep/tsort + echo/printf',
      repr(mnames))

mk = (ROOT / 'Makefile').read_text(encoding='latin-1')
m_ports = re.search(r'^PORTS_SBASE := (.*)$', mk, re.M)
check(bool(m_ports) and all(t in m_ports.group(1).split()
                            for t in ('wc', 'cut', 'paste')),
      'PORTS_SBASE includes wc cut paste')
m_sp = re.search(r'^SBASE_PROMOTED := (.*)$', mk, re.M)
check(bool(m_sp) and set(m_sp.group(1).split()) ==
      {'wc', 'cut', 'paste', 'tail'},
      'SBASE_PROMOTED is wc/cut/paste/tail (A2-3093 adds tail; native cat kept)')
m_gen = re.search(r'^\$\(BIN\)/ports/%\.bin:.*?\n(?:.*\n){0,4}'
                  r'\s*\$\(MAUX_LLVM\) ([^\n]+)', mk, re.M)
check(bool(m_gen) and
      '-Os -ffunction-sections -fdata-sections' in m_gen.group(1) and
      '-Oz' not in m_gen.group(1),
      'generic sbase port recipe stays -Os with function/data sections')
m_prom = re.search(r'^\$\(addprefix \$\(BIN\)/ports/.*?\n(?:.*\n){0,4}'
                   r'\s*\$\(MAUX_LLVM\) ([^\n]+)', mk, re.M)
promblock = m_prom.group(0) if m_prom else ''
check(bool(m_prom) and
      '-Oz -ffunction-sections -fdata-sections' in m_prom.group(1) and
      'libutil-oz.a' in promblock,
      'promoted wc/cut/paste recipe uses -Oz and separate libutil-oz.a')
m_lib = re.search(r'^\$\(PORTS\)/sbase/libutil\.a:.*?'
                  r'(?=^\$\(PORTS\)/sbase/libutil-oz\.a:)', mk, re.M | re.S)
libblock = m_lib.group(0) if m_lib else ''
# Only Makefile recipe lines (tab-led) count: prose comments between
# rules mention -Os/-Oz and must not pollute the flag audit.
librecipe = "\n".join(l for l in libblock.splitlines() if l.startswith("\t"))
check(librecipe.count('-Os -ffunction-sections -fdata-sections') >= 2 and
      '-Oz -ffunction-sections' not in librecipe,
      'shared sbase libutil/libutf archive stays -Os')
# Terminate at the next ports-binary rule (any tool): PR #112 inserted
# the sha256sum.bin rule (whose comment mentions -Os) between
# libutil-oz.a and sha1sum.bin, so anchoring on sha1sum.bin made the
# -Oz block swallow that rule (A2-3755 WP #1093 1/549).
m_oz = re.search(r'^\$\(PORTS\)/sbase/libutil-oz\.a:.*?'
                 r'(?=^\$\(BIN\)/ports/)', mk, re.M | re.S)
ozblock = m_oz.group(0) if m_oz else ''
ozrecipe = "\n".join(l for l in ozblock.splitlines() if l.startswith("\t"))
check(ozrecipe.count('-Oz -ffunction-sections -fdata-sections') >= 2 and
      '-Os' not in ozrecipe,
      'separate libutil-oz archive compiles libutil/libutf at -Oz')
for tool in ('wc', 'cut', 'paste'):
    src = (ROOT / 'build' / 'ports' / 'sbase' / 'src' / (tool + '.c'))
    txt = src.read_text(encoding='latin-1')
    check('maux_set_binary(0, 1)' in txt and
          not re.search(r'\b(fopen|fgets|getc|getline)\s*\(', txt),
          '%s uses raw fd I/O with maux_set_binary(0,1)' % tool)
    # A2-3919: wc ibuf grew 1024 -> 2048 B (P0-FS-THROUGHPUT-OPT
    # Slice 6, PR #153); require >=1 KiB buffers, not exactly 1024.
    bufs = [n for n, s in re.findall(r'([A-Za-z_]\w*)\[(\d+)\]', txt)
            if int(s) >= 1024]
    used = [b for b in bufs
            if len(re.findall(r'\b%s\b' % re.escape(b), txt)) >= 2]
    check(len(bufs) >= 2 and len(used) == len(bufs) and
          re.search(r'\bread\s*\([^;]*\bsizeof\s*\(', txt) and
          re.search(r'\bwrite\s*\([^;]*\bobuf\b', txt),
          '%s batches reads/writes through used >=1 KiB buffers' % tool,
          'bufs=%r used=%r' % (bufs, used))
for tool in ('wc', 'cut', 'paste'):
    txt = (ROOT / 'build' / 'ports' / 'sbase' / 'src' /
           (tool + '.c')).read_text(encoding='latin-1')
    check(not re.search(r'\b(cogs_|wpu_|maux_offload|getenv\s*\()', txt),
          '%s has no offload/env hook (bar 6 not applicable)' % tool)

rrc, rc_raw = a2cat(CARD, '/etc/rc.conf')
rc_lf = (rrc == 0 and len(rc_raw) > 512 and b'\r' not in rc_raw and
         b'\x8d' not in rc_raw and all(b < 0x80 for b in rc_raw) and
         b'\n' in rc_raw)
check(rc_lf, 'card /etc/rc.conf is pure Unix-LF >512 B (%d B)' % len(rc_raw))
fsk = subprocess.run([str(A2M), 'fsck', str(CARD)], capture_output=True,
                     text=True)
check(fsk.returncode == 0 and fsk.stdout.strip() == 'clean',
      'card filesystem fsck clean', fsk.stdout[-120:])

# ---------------------------------------------------------------- fixtures --

lf_lines = [b'alpha', b'beta', b'', b'gamma', b'delta']
field_lines = [b'a:b:c', b'', b'd::f', b':lead', b'trail:', b'plain',
               b'b:c:d']


def joined(lines, sep, final=True):
    d = sep.join(lines)
    return d + (sep if final else b'')


fixtures = {
    'lf': joined(lf_lines, b'\n'),
    'cr': joined(lf_lines, b'\x8d'),
    'crlf': joined(lf_lines, b'\x8d\x0a'),
    'mixed': b'one\x0dtwo\x8dthree\x0d\x0afour\nfive\x8d\x0asix',
    'blank_lf': b'\n\nalpha\n\n',
    'blank_cr': b'\x8d\x8dalpha\x8d\x8d',
    'empty': b'',
    'unterm_lf': b'a\nb',
    'unterm_cr': b'a\x8db',
    'unterm_crlf': b'a\x8d\x0ab',
    'long300': b'L' * 300 + b'\nend\n',
    'long600': bytes(65 + (i % 26) for i in range(600)) + b'\n' +
               b'tail\n',
    'long600_cr': bytes(65 + (i % 26) for i in range(600)) + b'\x8d' +
                  b'tail\x8d',
    'longfield_lf': b'head:' + b'X' * 600 + b':tail\na:b:c\n',
    'longfield_cr': b'head:' + b'X' * 600 + b':tail\x8da:b:c\x8d',
    'longfield_crlf': b'head:' + b'X' * 600 + b':tail\x8d\x0aa:b:c\x8d\x0a',
    'highbit': b'\xc1\xc2 \xc3\n\xc4\xc5',
    'split1024': b'a' * 1023 + b'\x8d\x0a' + b'b\n',
    'fields_lf': joined(field_lines, b'\n'),
    'fields_cr': joined(field_lines, b'\x8d'),
    'fields_crlf': joined(field_lines, b'\x8d\x0a'),
    'fields_unterm': b'\n'.join(field_lines),
    'fields_mixed': b'a:b:c\r\nd::f\x8de:g\rplain\r\nlast:line',
    'tabs': b'a\tb\tc\nd\te\n',
    'tabs_cr': b'a\tb\tc\x8dd\te\x8d',
    'multi_delim': b'a::b::c\nd::e\n',
    'multi_delim_cr': b'a::b::c\x8dd::e\x8d',
    'cols_lf': b'abcdef\n123456\n\nxy\n',
    'cols_cr': b'abcdef\x8d123456\x8d\x8dxy\x8d',
    'paste_a': b'1\n2\n\n3\nlast',
    'paste_a_cr': b'1\x8d2\x8d\x8d3\x8dlast',
    'paste_a_crlf': b'1\x8d\x0a2\x8d\x0a\x8d\x0a3\x8d\x0alast',
    'paste_a_mixed': b'1\x8d2\r\n3\x8d\x0a4\nlast',
    'paste_b': b'x\ny\n\nz\n',
    'paste_b_cr': b'x\x8dy\x8d\x8dz\x8d',
    'paste_b_crlf': b'x\x8d\x0ay\x8d\x0a\x8d\x0az\x8d\x0a',
    'paste_c': b'p\nq',
    'paste_c_crlf': b'p\x8d\x0aq',
    # A2-3092 EDGE-01: 4 KiB record cap.  4096 B is accepted; 4097 B fails
    # with a clean diagnostic after flushing earlier buffered output.
    'limit_ok_cut': b'Z' * 4091 + b':tail\n',
    'limit_over_cut': (b''.join(b'L%03d:abc\n' % i for i in range(250)) +
                       b'Y' * 4097 + b'\n'),
    'limit_ok_paste': b'Q' * 4096 + b'\n',
    'limit_over_paste': (b''.join(b'P%03d\n' % i for i in range(250)) +
                         b'W' * 4097 + b'\n'),
}

# 2,000 lines / >=16 KiB stress fixtures in LF, CR and CRLF, terminated so
# wc -l is 2000 and exact full output proves no silent truncation/OOM.
stress_lines = [('r%04d:alpha beta:gamma:delta' % i).encode('ascii')
                for i in range(2000)]
stress_lf = joined(stress_lines, b'\n')
stress_cr = joined(stress_lines, b'\x8d')
stress_crlf = joined(stress_lines, b'\x8d\x0a')
check(len(stress_lines) == 2000 and len(stress_lf) >= 16 * 1024,
      'stress LF fixture has 2000 lines / %d B (>=16 KiB)' % len(stress_lf))
check(len(stress_cr) == len(stress_lf) and
      stress_cr.count(b'\x8d') == 2000 and b'\n' not in stress_cr,
      'stress CR fixture is %d B with 2000 $8D terminators' % len(stress_cr))
check(len(stress_crlf) > len(stress_lf) and
      stress_crlf.count(b'\x8d\x0a') == 2000,
      'stress CRLF fixture is %d B with 2000 $8D+$0A pairs'
      % len(stress_crlf))
fixtures['stress_lf'] = stress_lf
fixtures['stress_cr'] = stress_cr
fixtures['stress_crlf'] = stress_crlf

L = '/root/a3092.log'
SHARED_ERR = '/root/a3092-stderr'
NOFILE = '/root/a3092-no-such'
normal_tests = []
stress_tests = []
seen = set()


def add(name, cmd, want, want_rc=0, err_want=None, stress=False):
    assert name not in seen, name
    seen.add(name)
    rec = (name, cmd, want, want_rc, err_want)
    (stress_tests if stress else normal_tests).append(rec)


def fp(enc):
    return '/root/a3092-f-' + enc


WC_USAGE = b'usage: wc [-c | -m] [-lw] [file ...]\n'
CUT_USAGE = (b'usage: cut -b list [-n] [file ...]\n'
             b'       cut -c list [file ...]\n'
             b'       cut -f list [-d delim] [-s] [file ...]\n')
PASTE_USAGE = b'usage: paste [-s] [-d list] file ...\n'
NOFILE_MSG = ('No such file or directory')


# --- wc: LF vs high-bit CR vs CRLF/mixed, blanks, empty, unterminated. ---
for enc in ('lf', 'cr', 'crlf', 'mixed', 'blank_lf', 'blank_cr'):
    raw = fixtures[enc]
    p = fp(enc)
    add('wc_lwc_' + enc, 'wc -l -w -c %s' % p,
        wc_oracle(raw, ['l', 'w', 'c'], p))
    add('wc_lwm_' + enc, 'wc -l -w -m %s' % p,
        wc_oracle(raw, ['l', 'w', 'm'], p))
    if enc in ('lf', 'crlf', 'mixed'):
        add('wc_m_' + enc, 'wc -m %s' % p, wc_oracle(raw, ['m'], p))
        add('wc_pipe_' + enc, 'cat %s | wc -l -w -c' % p,
            wc_oracle(raw, ['l', 'w', 'c']))
        add('wc_redir_' + enc, 'wc -l -w -m < %s' % p,
            wc_oracle(raw, ['l', 'w', 'm']))
for enc in ('unterm_lf', 'unterm_cr', 'unterm_crlf'):
    raw = fixtures[enc]
    p = fp(enc)
    add('wc_lwc_' + enc, 'wc -l -w -c %s' % p,
        wc_oracle(raw, ['l', 'w', 'c'], p))
    add('wc_lwm_' + enc, 'wc -l -w -m %s' % p,
        wc_oracle(raw, ['l', 'w', 'm'], p))
    add('wc_l_' + enc, 'wc -l %s' % p, wc_oracle(raw, ['l'], p))
    add('wc_pipe_' + enc, 'cat %s | wc -l -w -c' % p,
        wc_oracle(raw, ['l', 'w', 'c']))
    add('wc_dash_' + enc, 'wc -m - < %s' % p,
        wc_oracle(raw, ['m'], '-'))
add('wc_dash_default', 'wc - < %s' % fp('crlf'),
    wc_oracle(fixtures['crlf'], [], '-'))
add('wc_noarg_default', 'wc < %s' % fp('crlf'),
    wc_oracle(fixtures['crlf'], []))
add('wc_empty', 'wc %s' % fp('empty'),
    wc_oracle(b'', [], fp('empty')))
add('wc_empty_m', 'wc -l -w -m < %s' % fp('empty'),
    wc_oracle(b'', ['l', 'w', 'm']))
add('wc_empty_pipe', 'cat %s | wc -c' % fp('empty'),
    wc_oracle(b'', ['c']))
for enc in ('long300', 'long600', 'highbit', 'split1024'):
    raw = fixtures[enc]
    p = fp(enc)
    add('wc_lwc_' + enc, 'wc -l -w -c %s' % p,
        wc_oracle(raw, ['l', 'w', 'c'], p))
    add('wc_lwm_' + enc, 'wc -l -w -m %s' % p,
        wc_oracle(raw, ['l', 'w', 'm'], p))
add('wc_pipe_long600', 'cat %s | wc -l -w -c' % fp('long600'),
    wc_oracle(fixtures['long600'], ['l', 'w', 'c']))
add('wc_pipe_split1024', 'cat %s | wc -l -w -m' % fp('split1024'),
    wc_oracle(fixtures['split1024'], ['l', 'w', 'm']))
add('wc_multi', 'wc -l -w -c %s %s %s' % (
    fp('lf'), fp('crlf'), fp('unterm_lf')),
    wc_multi_oracle([(fixtures['lf'], fp('lf')),
                     (fixtures['crlf'], fp('crlf')),
                     (fixtures['unterm_lf'], fp('unterm_lf'))],
                    ['l', 'w', 'c']))
add('wc_multi_m', 'wc -m %s %s' % (fp('crlf'), fp('highbit')),
    wc_multi_oracle([(fixtures['crlf'], fp('crlf')),
                     (fixtures['highbit'], fp('highbit'))], ['m']))
add('wc_multi_missing', 'wc -l -w -c %s %s' % (
    fp('lf'), NOFILE),
    wc_multi_oracle([(fixtures['lf'], fp('lf'))], ['l', 'w', 'c'],
                    force_total=True),
    1, b'wc: fopen ' + NOFILE.encode() + b': ' + NOFILE_MSG.encode() +
    b'\n')
add('wc_missing_only', 'wc -l %s' % NOFILE, b'', 1,
    b'wc: fopen ' + NOFILE.encode() + b': ' + NOFILE_MSG.encode() + b'\n')
add('wc_usage', 'wc -z %s' % fp('lf'), b'', 1, WC_USAGE)
add('wc_rc_conf', 'wc -l -w -c /etc/rc.conf',
    wc_oracle(rc_raw, ['l', 'w', 'c'], '/etc/rc.conf'))
add('wc_rc_conf_m', 'wc -m /etc/rc.conf',
    wc_oracle(rc_raw, ['m'], '/etc/rc.conf'))
add('wc_offload_env', 'WOZIX_NO_OFFLOAD=1 wc -l -w -c %s' % fp('lf'),
    wc_oracle(fixtures['lf'], ['l', 'w', 'c'], fp('lf')))
add('wc_trace_env', 'WOZIX_OFFLOAD_TRACE=1 wc -m %s' % fp('crlf'),
    wc_oracle(fixtures['crlf'], ['m'], fp('crlf')))

# --- cut: byte/char streaming and field selection across all encodings. ---
for enc in ('lf', 'cr', 'crlf', 'mixed', 'blank_lf', 'blank_cr',
            'unterm_lf', 'unterm_cr', 'unterm_crlf'):
    raw = fixtures[enc]
    p = fp(enc)
    add('cut_b_1_3_' + enc, 'cut -b 1-3 %s' % p,
        cut_bytes_oracle(raw, '1-3'))
    add('cut_c_2_4_' + enc, 'cut -c 2-4 %s' % p,
        cut_bytes_oracle(raw, '2-4'))
for enc in ('fields_lf', 'fields_cr', 'fields_crlf', 'fields_mixed',
            'fields_unterm'):
    raw = fixtures[enc]
    p = fp(enc)
    add('cut_f13_' + enc, 'cut -d: -f1,3 %s' % p,
        cut_fields_oracle(raw, b':', '1,3'))
    add('cut_f2s_' + enc, 'cut -d: -f2 -s %s' % p,
        cut_fields_oracle(raw, b':', '2', sflag=True))
raw = fixtures['tabs']
add('cut_tab_default', 'cut -f2 %s' % fp('tabs'),
    cut_fields_oracle(raw, b'\t', '2'))
add('cut_tab_escape', "cut -d '\\t' -f2 %s" % fp('tabs_cr'),
    cut_fields_oracle(fixtures['tabs_cr'], b'\t', '2'))
add('cut_tab_f13', "cut -d '\\t' -f1,3 %s" % fp('tabs'),
    cut_fields_oracle(raw, b'\t', '1,3'))
raw = fixtures['multi_delim']
add('cut_multidelim', "cut -d '::' -f2 %s" % fp('multi_delim'),
    cut_fields_oracle(raw, b'::', '2'))
add('cut_multidelim_cr', "cut -d '::' -f2 %s" % fp('multi_delim_cr'),
    cut_fields_oracle(fixtures['multi_delim_cr'], b'::', '2'))
for enc in ('longfield_lf', 'longfield_cr', 'longfield_crlf'):
    add('cut_longfield_' + enc, 'cut -d: -f1,3 %s' % fp(enc),
        cut_fields_oracle(fixtures[enc], b':', '1,3'))
add('cut_long600_cols', 'cut -c 1-3,500-512,590-600 %s' % fp('long600'),
    cut_bytes_oracle(fixtures['long600'], '1-3,500-512,590-600'))
add('cut_long600_b', 'cut -b 2-4,600 %s' % fp('long600'),
    cut_bytes_oracle(fixtures['long600'], '2-4,600'))
add('cut_highbit_c', 'cut -c 1-5 %s' % fp('highbit'),
    cut_bytes_oracle(fixtures['highbit'], '1-5'))
add('cut_highbit_b', 'cut -b 1,3,5 %s' % fp('highbit'),
    cut_bytes_oracle(fixtures['highbit'], '1,3,5'))
add('cut_split1024_c', 'cut -c 1018-1024 %s' % fp('split1024'),
    cut_bytes_oracle(fixtures['split1024'], '1018-1024'))
add('cut_split1024_b', 'cut -b 1-3,1022-1027 %s' % fp('split1024'),
    cut_bytes_oracle(fixtures['split1024'], '1-3,1022-1027'))
for tag, opt, spec, enc in (
        ('b1', '-b', '1', 'cols_lf'),
        ('c13', '-c', '1-3', 'cols_lf'),
        ('b24', '-b', '2-4', 'cols_lf'),
        ('b134', '-b', '1,3-4', 'cols_lf'),
        ('bopen', '-b', '2-', 'cols_lf'),
        ('cn', '-c', '2-4 -n', 'cols_cr')):
    cmd = 'cut %s %s %s' % (opt, spec, fp(enc))
    add('cut_' + tag, cmd, cut_bytes_oracle(fixtures[enc],
                                            spec.split()[0]))
add('cut_pipe', 'cat %s | cut -c 2-4' % fp('lf'),
    cut_bytes_oracle(fixtures['lf'], '2-4'))
add('cut_redir', 'cut -c 2-4 < %s' % fp('cr'),
    cut_bytes_oracle(fixtures['cr'], '2-4'))
add('cut_pipe_fields', 'cat %s | cut -d: -f2' % fp('fields_cr'),
    cut_fields_oracle(fixtures['fields_cr'], b':', '2'))
add('cut_dash', 'cut -d: -f1 - < %s' % fp('fields_lf'),
    cut_fields_oracle(fixtures['fields_lf'], b':', '1'))
add('cut_multifile', 'cut -d: -f1 %s %s' % (
    fp('fields_lf'), fp('fields_cr')),
    cut_fields_oracle(fixtures['fields_lf'], b':', '1') +
    cut_fields_oracle(fixtures['fields_cr'], b':', '1'))
add('cut_missing_continue', 'cut -c 1-3 %s %s %s' % (
    fp('lf'), NOFILE, fp('cr')),
    cut_bytes_oracle(fixtures['lf'], '1-3') +
    cut_bytes_oracle(fixtures['cr'], '1-3'),
    1, b'cut: fopen ' + NOFILE.encode() + b': ' + NOFILE_MSG.encode() +
    b'\n')
add('cut_missing_only', 'cut -f1 %s' % NOFILE, b'', 1,
    b'cut: fopen ' + NOFILE.encode() + b': ' + NOFILE_MSG.encode() + b'\n')
add('cut_usage', 'cut -z %s' % fp('lf'), b'', 1, CUT_USAGE)
add('cut_usage_arg', 'cut -f', b'', 1, CUT_USAGE)
add('cut_bad_list', 'cut -f0 %s' % fp('lf'), b'', 1,
    b'cut: bad list value\n')
add('cut_empty_delim', "cut -d '' -f1 %s" % fp('lf'), b'', 1,
    b'cut: empty delimiter\n')
add('cut_rc_conf', 'cut -b 1-20 /etc/rc.conf',
    cut_bytes_oracle(rc_raw, '1-20'))
add('cut_offload_env', 'WOZIX_NO_OFFLOAD=1 cut -c 2-4 %s' % fp('lf'),
    cut_bytes_oracle(fixtures['lf'], '2-4'))
add('cut_trace_env', 'WOZIX_OFFLOAD_TRACE=1 cut -d: -f1 %s' %
    fp('fields_lf'), cut_fields_oracle(fixtures['fields_lf'], b':', '1'))
add('cut_line_limit_ok', 'cut -d: -f1 %s' % fp('limit_ok_cut'),
    cut_fields_oracle(fixtures['limit_ok_cut'], b':', '1'))
add('cut_line_limit_over', 'cut -d: -f1 %s' % fp('limit_over_cut'),
    b''.join(b'L%03d\n' % i for i in range(250)), 1,
    b'cut: line too long\n')

# --- paste: parallel/serial, delimiters, shared stdin, encodings. ---
pfiles = {
    fp('paste_a'): fixtures['paste_a'],
    fp('paste_a_cr'): fixtures['paste_a_cr'],
    fp('paste_a_crlf'): fixtures['paste_a_crlf'],
    fp('paste_a_mixed'): fixtures['paste_a_mixed'],
    fp('paste_b'): fixtures['paste_b'],
    fp('paste_b_cr'): fixtures['paste_b_cr'],
    fp('paste_b_crlf'): fixtures['paste_b_crlf'],
    fp('paste_c'): fixtures['paste_c'],
    fp('paste_c_crlf'): fixtures['paste_c_crlf'],
    fp('empty'): b'',
    fp('long600'): fixtures['long600'],
    fp('long600_cr'): fixtures['long600_cr'],
    fp('lf'): fixtures['lf'],
    fp('cr'): fixtures['cr'],
    fp('split1024'): fixtures['split1024'],
    fp('limit_ok_paste'): fixtures['limit_ok_paste'],
}


def add_paste(name, operands, want, stdin_fixture=None, seq=False,
              delims=b'\t', extra_args='', want_rc=0, err_want=None,
              stress=False):
    if stdin_fixture is None:
        stdin_raw = b''
        redir = ''
    else:
        stdin_raw = fixtures[stdin_fixture]
        redir = ' < ' + fp(stdin_fixture)
    cmd = 'paste %s%s %s%s' % ('-s ' if seq else '', extra_args,
                               ' '.join(operands), redir)
    # Normalize double spaces from empty extra_args/-s formatting.
    cmd = re.sub(r' +', ' ', cmd).replace(' >', ' >')
    add(name, cmd, want, want_rc, err_want, stress)


pa, pb, pc = fp('paste_a'), fp('paste_b'), fp('paste_c')
add_paste('paste_ab', [pa, pb],
          paste_oracle([pa, pb], pfiles))
add_paste('paste_abc', [pa, pb, pc],
          paste_oracle([pa, pb, pc], pfiles))
add_paste('paste_empty', [fp('empty'), fp('empty')],
          paste_oracle([fp('empty'), fp('empty')], pfiles))
add_paste('paste_cr', [fp('paste_a_cr'), fp('paste_b_cr')],
          paste_oracle([fp('paste_a_cr'), fp('paste_b_cr')], pfiles))
add_paste('paste_crlf', [fp('paste_a_crlf'), fp('paste_b_crlf')],
          paste_oracle([fp('paste_a_crlf'), fp('paste_b_crlf')], pfiles))
add_paste('paste_mixed', [fp('paste_a_mixed'), fp('paste_c_crlf')],
          paste_oracle([fp('paste_a_mixed'), fp('paste_c_crlf')], pfiles))
add_paste('paste_serial_a', [pa],
          paste_oracle([pa], pfiles, seq=True), seq=True)
add_paste('paste_serial_cr', [fp('paste_a_cr')],
          paste_oracle([fp('paste_a_cr')], pfiles, seq=True), seq=True)
add_paste('paste_serial_crlf', [fp('paste_a_crlf')],
          paste_oracle([fp('paste_a_crlf')], pfiles, seq=True), seq=True)
add_paste('paste_serial_empty', [fp('empty')],
          paste_oracle([fp('empty')], pfiles, seq=True), seq=True)
add_paste('paste_serial_multi', [pa, fp('empty'), pb],
          paste_oracle([pa, fp('empty'), pb], pfiles, seq=True), seq=True)
add_paste('paste_dcolon', [pa, pb],
          paste_oracle([pa, pb], pfiles, delims=b':'),
          extra_args="-d ':'")
add_paste('paste_dcycle', [pa, pb, pc],
          paste_oracle([pa, pb, pc], pfiles, delims=b':,;'),
          extra_args="-d ':,;'")
add_paste('paste_dcycle2', [pa, pb, pc, pa],
          paste_oracle([pa, pb, pc, pa], pfiles, delims=b':,;'),
          extra_args="-d ':,;'")
add_paste('paste_dnul', [pa, pb],
          paste_oracle([pa, pb], pfiles, delims=b'\x00'),
          extra_args="-d '\\0'")
add_paste('paste_dtab', [pa, pb],
          paste_oracle([pa, pb], pfiles, delims=b'\t'),
          extra_args="-d '\\t'")
add_paste('paste_dnewline', [pa, pb],
          paste_oracle([pa, pb], pfiles, delims=b'\n'),
          extra_args="-d '\\n'")
add_paste('paste_pipe_pairs', ['-', '-'],
          paste_oracle(['-', '-'], pfiles, stdin_raw=fixtures['paste_a']),
          stdin_fixture='paste_a')
add_paste('paste_pipe_triples', ['-', '-', '-'],
          paste_oracle(['-', '-', '-'], pfiles,
                       stdin_raw=fixtures['paste_a']),
          stdin_fixture='paste_a')
add_paste('paste_pipe_quads', ['-', '-', '-', '-'],
          paste_oracle(['-', '-', '-', '-'], pfiles,
                       stdin_raw=fixtures['lf']),
          stdin_fixture='lf')
add_paste('paste_pipe_cr', ['-', '-'],
          paste_oracle(['-', '-'], pfiles,
                       stdin_raw=fixtures['paste_a_cr']),
          stdin_fixture='paste_a_cr')
add_paste('paste_mix_dash_file', ['-', pa],
          paste_oracle(['-', pa], pfiles,
                       stdin_raw=fixtures['paste_b']),
          stdin_fixture='paste_b')
add_paste('paste_mix_file_dash', [pa, '-'],
          paste_oracle([pa, '-'], pfiles,
                       stdin_raw=fixtures['paste_b']),
          stdin_fixture='paste_b')
add_paste('paste_serial_dash_dash', ['-', '-'],
          paste_oracle(['-', '-'], pfiles,
                       stdin_raw=fixtures['paste_a'], seq=True),
          stdin_fixture='paste_a', seq=True)
add_paste('paste_serial_dash_file', ['-', pa],
          paste_oracle(['-', pa], pfiles,
                       stdin_raw=fixtures['paste_b'], seq=True),
          stdin_fixture='paste_b', seq=True)
add('paste_cat_pairs', 'cat %s | paste - -' % pa,
    paste_oracle(['-', '-'], pfiles, stdin_raw=fixtures['paste_a']))
add('paste_cat_serial', 'cat %s | paste -s -d: -' % pa,
    paste_oracle(['-'], pfiles, stdin_raw=fixtures['paste_a'],
                 seq=True, delims=b':'))
add('paste_long600', 'paste -d: %s %s' % (fp('long600'), fp('lf')),
    paste_oracle([fp('long600'), fp('lf')], pfiles, delims=b':'))
add('paste_long600_cr', 'paste -d: %s %s' %
    (fp('long600_cr'), fp('cr')),
    paste_oracle([fp('long600_cr'), fp('cr')], pfiles, delims=b':'))
add('paste_long600_serial', 'paste -s -d: %s' % fp('long600'),
    paste_oracle([fp('long600')], pfiles, seq=True, delims=b':'))
add('paste_split1024', 'paste -d: %s %s' %
    (fp('split1024'), fp('lf')),
    paste_oracle([fp('split1024'), fp('lf')], pfiles, delims=b':'))
add('paste_rc_conf', 'paste -s -d: /etc/rc.conf',
    paste_oracle(['/etc/rc.conf'], {'/etc/rc.conf': rc_raw},
                 seq=True, delims=b':'))
add('paste_usage', 'paste', b'', 1, PASTE_USAGE)
add('paste_bad_flag', 'paste -z %s' % pa, b'', 1, PASTE_USAGE)
add('paste_empty_delim', "paste -d '' %s %s" % (pa, pb), b'', 1,
    PASTE_USAGE)
add('paste_missing', 'paste -d: %s %s' % (NOFILE, pa), b'', 1,
    b'paste: fopen ' + NOFILE.encode() + b': ' + NOFILE_MSG.encode() +
    b'\n')
add('paste_offload_env',
    'WOZIX_NO_OFFLOAD=1 WOZIX_OFFLOAD_TRACE=1 paste -s -d: %s' % pa,
    paste_oracle([pa], pfiles, seq=True, delims=b':'))
add('paste_trace_env', 'WOZIX_OFFLOAD_TRACE=1 paste -d: %s %s' % (pa, pb),
    paste_oracle([pa, pb], pfiles, delims=b':'))
add('paste_line_limit_ok', 'paste -s -d: %s' % fp('limit_ok_paste'),
    paste_oracle([fp('limit_ok_paste')], pfiles, seq=True, delims=b':'))
add('paste_line_limit_over', 'paste -s -d: %s' % fp('limit_over_paste'),
    b':'.join(b'P%03d' % i for i in range(250)), 1,
    b'paste: line too long\n')

# --- 2,000-line / >=16 KiB stress (second fresh-card boot). ---
sf_lf, sf_cr, sf_crlf = (fp('stress_lf'), fp('stress_cr'),
                         fp('stress_crlf'))
for enc, raw, p in (('lf', stress_lf, sf_lf),
                    ('cr', stress_cr, sf_cr),
                    ('crlf', stress_crlf, sf_crlf)):
    add('stress_wc_file_' + enc, 'wc -l -w -c %s' % p,
        wc_oracle(raw, ['l', 'w', 'c'], p), stress=True)
for enc, raw, p in (('lf', stress_lf, sf_lf), ('cr', stress_cr, sf_cr)):
    add('stress_wc_pipe_' + enc, 'cat %s | wc -l -w -c' % p,
        wc_oracle(raw, ['l', 'w', 'c']), stress=True)
stress_cut_f = cut_fields_oracle(stress_lf, b':', '1,3')
for enc, raw, p in (('lf', stress_lf, sf_lf),
                    ('cr', stress_cr, sf_cr),
                    ('crlf', stress_crlf, sf_crlf)):
    add('stress_cut_file_' + enc, 'cut -d: -f1,3 %s' % p,
        cut_fields_oracle(raw, b':', '1,3'), stress=True)
add('stress_cut_pipe_cr', 'cat %s | cut -d: -f1,3' % sf_cr,
    stress_cut_f, stress=True)
add('stress_cut_byte_lf', 'cut -c 1-16 %s' % sf_lf,
    cut_bytes_oracle(stress_lf, '1-16'), stress=True)
for enc, raw, p in (('lf', stress_lf, sf_lf),
                    ('cr', stress_cr, sf_cr)):
    add('stress_paste_serial_' + enc, 'paste -s -d: %s' % p,
        paste_oracle([p], {p: raw}, seq=True, delims=b':'), stress=True)
    add('stress_paste_stdin_' + enc, 'paste - - < %s' % p,
        paste_oracle(['-', '-'], {}, stdin_raw=raw), stress=True)

check(len(normal_tests) >= 130 and len(stress_tests) >= 10,
      'planned %d normal tests and %d stress tests'
      % (len(normal_tests), len(stress_tests)))


# ------------------------------------------------------------- guest boot --

def run_boot(tag, tests, fixture_names, final_marker):
    bdir = WORK / tag
    bdir.mkdir(parents=True, exist_ok=True)
    card = bdir / 'card.hdv'
    shutil.copyfile(CARD, card)

    parts = []
    cur = []
    cur_len = len('L=/root/a3092.log\ntrue >> $L\n')
    for rec in tests:
        name, cmd = rec[0], rec[1]
        err_want = rec[4]
        if err_want is not None:
            err_redir = '2> /root/e_%s' % name
        else:
            err_redir = '2>> %s' % SHARED_ERR
        line = ('%s > /root/o_%s %s; echo R:%s=$? >>$L'
                % (cmd, name, err_redir, name))
        if len(line) > 1000:
            sys.exit('guest test line too long for %s: %d B'
                     % (name, len(line)))
        if cur and cur_len + len(line) + 1 > 2700:
            parts.append(cur)
            cur = []
            cur_len = len('L=/root/a3092.log\ntrue >> $L\n')
        cur.append(line)
        cur_len += len(line) + 1
    if cur:
        parts.append(cur)
    scripts = []
    for i, lines in enumerate(parts, 1):
        body = 'L=%s\n%s\n%s\n%s\n' % (
            L, 'true > $L' if i == 1 else 'true >> $L',
            'true > %s' % SHARED_ERR if i == 1 else 'true >> %s' % SHARED_ERR,
            '\n'.join(lines))
        if len(body.encode('ascii')) > 2900:
            sys.exit('guest script too long: %d B'
                     % len(body.encode('ascii')))
        scripts.append(body)
    driver = ''.join('msh /root/a3092-%d.msh\n' % i
                     for i in range(1, len(scripts) + 1))
    check(all(len(s.encode('ascii')) <= 2900 for s in scripts) and
          len(driver.encode('ascii')) <= 2900,
          '%s: %d msh scripts <=2900 B and %d B driver'
          % (tag, len(scripts), len(driver.encode('ascii'))))

    staged = []
    for fname in fixture_names:
        raw = fixtures[fname]
        p = bdir / ('a3092-f-' + fname)
        p.write_bytes(raw)
        staged.append((p, fp(fname), '0644', raw))
    for i, body in enumerate(scripts, 1):
        p = bdir / ('a3092-%d.msh' % i)
        p.write_text(body, encoding='ascii')
        staged.append((p, '/root/a3092-%d.msh' % i, '0755',
                       body.encode('ascii')))
    dp = bdir / 'a3092-driver.msh'
    dp.write_text(driver, encoding='ascii')
    staged.append((dp, '/root/a3092-driver.msh', '0755',
                   driver.encode('ascii')))
    for host, guest, mode, want in staged:
        prc, perr = a2put(card, host, guest, mode)
        check(prc == 0, '%s: staged %s' % (tag, guest), perr)
        crc_c, got = a2cat(card, guest)
        check(crc_c == 0 and got == want,
              '%s: staged %s reads back byte-identical' % (tag, guest))
        if fails > 20:
            sys.exit('too many staging failures')

    boot = bdir / 'card.boot'
    with open(card, 'rb') as f, open(boot, 'wb') as g:
        g.write(f.read(512))
    saved = bdir / 'card-after.hdv'
    typed = 'msh /root/a3092-driver.msh; echo A""3092DONE\\r'
    check(len(typed) <= 240, '%s: typed console command is %d chars'
          % (tag, len(typed)))
    args = [SIM, str(boot), SPROM, str(card),
            '--mockingboard', '--settle', '12000000', '--max',
            '2000000000', '--save', str(saved), '--on', 'a2e0$', typed,
            '--until', 'A3092DONE']
    try:
        proc = subprocess.run(args, capture_output=True, timeout=800)
        sim_rc = proc.returncode
        sim_out = proc.stdout.decode('latin-1', 'replace')
    except subprocess.TimeoutExpired:
        check(False, '%s: sim boot completed within 800 s' % tag)
        sim_rc = -1
        sim_out = ''
    else:
        check(sim_rc == 0, '%s: sim boot exited 0 (rc=%d)' % (tag, sim_rc))
    check('A3092DONE' in sim_out,
          '%s: console reached the A3092DONE stop marker' % tag)

    log_rc, log_raw = a2cat(saved, L)
    log = guest_norm(log_raw) if log_rc == 0 else b''
    check(log_rc == 0, '%s: guest log readable' % tag)
    rcs = {}
    duplicate = False
    for line in log.decode('ascii', 'replace').splitlines():
        if line.startswith('R:') and '=' in line:
            name, val = line[2:].split('=', 1)
            name = name.strip()
            if name in rcs:
                duplicate = True
            rcs[name] = (int(val.strip()) if val.strip().isdigit()
                         else val)
    check(not duplicate, '%s: guest exit-code markers unique' % tag)
    names = set(rec[0] for rec in tests)
    missing = sorted(names - set(rcs))
    extra = sorted(set(rcs) - names)
    check(not missing and not extra,
          '%s: all %d exit-code markers present' % (tag, len(names)),
          'missing=%r extra=%r' % (missing, extra))
    check(final_marker in rcs, '%s: final marker %s present'
          % (tag, final_marker))

    shared_erc, shared_raw = a2cat(saved, SHARED_ERR)
    shared_got = guest_norm(shared_raw) if shared_erc == 0 else None
    check(shared_erc == 0 and shared_got == b'',
          '%s: shared normal-stderr file is empty' % tag,
          repr(shared_got[:160] if shared_got is not None else None))

    for rec in tests:
        name, cmd, want, want_rc, err_want = rec
        check(rcs.get(name) == want_rc, '%s exit code %d'
              % (name, want_rc), rcs.get(name))
        orc, oraw = a2cat(saved, '/root/o_' + name)
        got = guest_norm(oraw) if orc == 0 else None
        check(orc == 0 and got == want,
              '%s stdout exact (%d B)' % (name, len(want)),
              'rc=%d got=%r want=%r'
              % (orc, (got[:120] if got is not None else None),
                 want[:120]))
        if err_want is not None:
            erc, eraw = a2cat(saved, '/root/e_' + name)
            egot = guest_norm(eraw) if erc == 0 else None
            check(erc == 0 and egot == err_want,
                  '%s stderr exact' % name,
                  repr((egot if egot is not None else b'')[:160]))
    return rcs


normal_fixtures = [n for n in fixtures if not n.startswith('stress_')]
stress_fixtures = ['stress_lf', 'stress_cr', 'stress_crlf']
normal_rcs = run_boot('normal', normal_tests, normal_fixtures,
                      'paste_trace_env')
stress_rcs = run_boot('stress', stress_tests, stress_fixtures,
                      'stress_paste_stdin_cr')

for prefix, minimum in (('wc_', 30), ('cut_', 35), ('paste_', 25)):
    n = sum(1 for r in normal_tests if r[0].startswith(prefix))
    check(n >= minimum, '%d %s normal tests executed (>=%d)'
          % (n, prefix[:-1], minimum))
check(len(stress_tests) >= 10, '%d 2000-line stress tests executed'
      % len(stress_tests))
check(len(normal_tests) + len(stress_tests) >= 140,
      '%d total guest tests executed (>=140)'
      % (len(normal_tests) + len(stress_tests)))

if fails:
    print('check-a2-3092-workstation-text-sim: FAIL %d/%d'
          % (fails, checks))
else:
    print('check-a2-3092-workstation-text-sim: PASS %d/%d'
          % (checks, checks))
print('check-a2-3092-workstation-text-sim: %d checks, %d failed'
      % (checks, fails))
sys.exit(1 if fails else 0)
