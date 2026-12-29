#!/usr/bin/env python3
"""Machine-derived direct-boot vs legacy ProDOS kernel memory ledger.

Reads the real build artifacts only (Merlin32 listings, ca65/ld65 maps,
LLVM-MOS link maps, split segment files, A2K1 container, direct micro-driver
images, and the hosted VFS glue map).  It never edits a guest byte and never
derives a number from prose.

Usage:
  scripts/check-kernel-memory-ledger.py [--root DIR]
      [--json OUT|-] [--markdown OUT|-]
  scripts/check-kernel-memory-ledger.py --self-test

Exit 0 = ledger complete and every enforced floor passes.
Exit 1 = malformed/stale artifact, missing required region, floor violation,
         or failed check-lc-map cross-check.
"""
import argparse
import collections
import hashlib
import json
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile
import shutil

SCHEMA = 'a2-kernel-memory-ledger-v1'
TOOL_ROOT = pathlib.Path(__file__).resolve().parent.parent

FLAT_ORG = 0x2000
KSEG_WINDOW = 12 * 256           # KSEG_MAXPG = 12 ($D400-$DFFF)
LSEG_WINDOW = 8 * 256            # LSEG_MAXPG = 8  ($1300-$1AFF)
LSEG2_WINDOW = 4 * 256           # LSEG2_MAXPG = 4 ($D000-$D3FF)
CSEG_MAX_WINDOW = 31 * 256       # CSEG_MAXPG = 31 ($E000-$FEFF)
DRV_HDRLEN = 24
DRV_VERSION = 1
DRVF_RESIDENT = 0x01
DRVT_RTC = 0x01
KERNEL_ZP_START = 0xD0
KERNEL_ZP_END = 0x100
PAGE1_VFS_BASE = 0x0140
PAGE1_VFS_END = 0x0180
PAGE1_VECTOR_BYTES = 8
COPYIN_SOCKET_OFFSET = 0xC0
COPYIN_SOCKET_BYTES = 0x100 - COPYIN_SOCKET_OFFSET
BOUNCE_START = 0x0800
BOUNCE_END = 0x0A00
VRES_START = 0x1000
VRES_END = 0x1300

ZERO_TYPES = ('Comment', 'Empty', 'Directive', 'Equivalence', 'Dum')
SIZED_TYPES = ('Code', 'Data')
DATA_MNEM = ('dfb', 'db', 'dw', 'da', 'dda', 'ddb', 'dd', 'asc', 'dci',
             'str', 'rev', 'hex')
PAD_COMMENT = re.compile(r'slack|align|pad|filler', re.I)
ROW_RE = re.compile(r'\s*(\d+) \|')
SYM_RE = re.compile(r'^\s*([A-Za-z0-9_]+)\s*=\s*\$([0-9A-Fa-f]+)\s*$')
CA65_SEG_RE = re.compile(
    r'^\s*([A-Za-z_][A-Za-z0-9_]*)\s+'
    r'([0-9A-Fa-f]{6})\s+([0-9A-Fa-f]{6})\s+([0-9A-Fa-f]{6})\s+\d+\s*$')
LLD_SEC_RE = re.compile(
    r'^\s*([0-9a-f]+)\s+([0-9a-f]+)\s+([0-9a-f]+)\s+(\d+)\s+'
    r'(\.[A-Za-z0-9_.]+)\s*$')
MAP_STACK_RE = re.compile(r'__stack\s*=\s*(0x[0-9a-fA-F]+|\d+)')
P1_LEN_RE = re.compile(r'\bP1_LEN\s*=\s*(\d+)')
PAGES_LINK_TOP_RE = re.compile(r'\blink\[\s*0x([0-9a-fA-F]+)\s*\]')

REQUIRED_REGIONS = (
    'flat $2000..PT_HOLD',
    'CSEG',
    'KSEG',
    'LSEG',
    'LSEG2',
    'COPYIN_LC',
    'LC Driver Arena $E200-$FEFF',
    'Bank 59 b59.bin',
    'Bank 58 tmpfs',
    'direct.res',
    'direct.init',
    'VFS Main-RAM reservations',
    'LC bank 1 island',
)


class LedgerError(Exception):
    def __init__(self, problems):
        Exception.__init__(self, '\n'.join(problems))
        self.problems = list(problems)


class Row(object):
    __slots__ = ('seq', 'fileno', 'path', 'line', 'ltype', 'size', 'addr',
                 'obj', 'label', 'mnem', 'oper', 'comment')


def where(r):
    return '%s:%d (row %d, Line Type %s)' % (r.path, r.line, r.seq, r.ltype)


def parse_row(text):
    f = text.split('|', 7)
    if len(f) < 8:
        return None
    r = Row()
    r.seq = int(f[0])
    fl = f[1].split()
    r.fileno = int(fl[0])
    r.path = fl[1] if len(fl) > 2 else '?'
    r.line = int(fl[-1])
    r.ltype = f[2].strip()
    r.size = int(f[5].strip() or 0)
    left, _, right = f[6].partition(':')
    a = left.strip()
    r.addr = int(a.split('/')[-1], 16) if '/' in a else None
    r.obj = bytearray(int(x, 16) for x in right.split())
    src = f[7][1:]
    r.label = r.mnem = r.oper = r.comment = ''
    body = src
    if src[:1] not in (' ', '\t', '*', ';', ''):
        parts = src.split(None, 1)
        r.label = parts[0]
        body = parts[1] if len(parts) > 1 else ''
    body = body.strip()
    if body and body[0] not in ';*':
        mp = body.split(None, 1)
        r.mnem = mp[0].lower()
        r.oper = (mp[1] if len(mp) > 1 else '').split(';', 1)[0].strip()
    if ';' in body:
        r.comment = body.split(';', 1)[1].strip()
    return r


def read_listing(path):
    """Return (rows, symbols) and fail on conflicting repeated symbols."""
    rows, symsets, problems = [], collections.OrderedDict(), []
    cur = None
    with open(path, encoding='ascii', errors='replace') as fh:
        for text in fh:
            text = text.rstrip('\n')
            if ROW_RE.match(text):
                cur = parse_row(text)
                if cur is None:
                    problems.append('unparseable listing line: %r' % text[:80])
                else:
                    rows.append(cur)
            elif text.startswith('      |') and cur is not None:
                f = text.split('|')
                if len(f) >= 7:
                    try:
                        cur.obj.extend(int(x, 16) for x in f[6].split())
                    except ValueError:
                        problems.append('bad continuation object bytes near row %d'
                                        % cur.seq)
            else:
                m = SYM_RE.match(text)
                if m:
                    symsets.setdefault(m.group(1), set()).add(int(m.group(2), 16))
                    cur = None
    for name, vals in symsets.items():
        if len(vals) > 1:
            problems.append('conflicting symbol values for %s: %s' % (
                name, ', '.join('$%04X' % v for v in sorted(vals))))
    syms = {k: next(iter(v)) for k, v in symsets.items() if len(v) == 1}
    if not rows:
        problems.append('%s: no listing rows' % path)
    if problems:
        raise LedgerError(problems)
    return rows, syms


def classify(r):
    if r.ltype == 'Code':
        return 'code'
    if r.ltype == 'Data':
        if r.mnem in DATA_MNEM:
            return 'data'
        if r.mnem == 'ds':
            if 'ozunid_' in r.oper or PAD_COMMENT.search(r.comment):
                return 'pad'
            return 'storage'
    return None


def ceil256(n):
    return (n + 255) // 256 * 256


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def _prodos_block(data, n):
    if n < 0 or (n + 1) * 512 > len(data):
        raise ValueError('block %d out of range' % n)
    return data[n * 512:(n + 1) * 512]


def _prodos_visit(data, key, fn):
    blk = key
    seen = set()
    first = True
    ent_len = per_block = 0
    while blk:
        if blk in seen:
            raise ValueError('directory block loop at %d' % blk)
        seen.add(blk)
        b = _prodos_block(data, blk)
        if first:
            ent_len = b[4 + 0x1f]
            per_block = b[4 + 0x20]
            if ent_len < 0x27 or per_block == 0 or 4 + ent_len * per_block > 512:
                raise ValueError('implausible directory header in block %d' % blk)
        for i in range(per_block):
            e = b[4 + i * ent_len:4 + (i + 1) * ent_len]
            fn(e, first and i == 0)
        first = False
        blk = struct.unpack_from('<H', b, 2)[0]


def prodos_read_file(data, path):
    """Extract one plain file's data fork from a ProDOS block image."""
    want = path.upper()
    found = []

    def walk(key, prefix, depth):
        if depth > 16:
            raise ValueError('directory nesting too deep')
        subs = []

        def cb(e, hdr):
            st = e[0] >> 4
            if hdr or st == 0:
                return
            n = e[0] & 0x0F
            name = e[1:1 + n].decode('latin1')
            full = prefix + '/' + name
            if full.upper() == want:
                eof = e[0x15] | e[0x16] << 8 | e[0x17] << 16
                found.append((st, struct.unpack_from('<H', e, 0x11)[0], eof))
            if st == 0x0D:
                subs.append((struct.unpack_from('<H', e, 0x11)[0], full))

        _prodos_visit(data, key, cb)
        for kb, full in subs:
            walk(kb, full, depth + 1)

    if len(data) < 3 * 512 or (_prodos_block(data, 2)[4] >> 4) != 0x0F:
        raise ValueError('not a ProDOS volume image')
    walk(2, '', 0)
    if len(found) != 1:
        raise ValueError('expected one %s, found %d' % (path, len(found)))
    st, key, eof = found[0]
    if eof > len(data):
        raise ValueError('%s: implausible EOF %d' % (path, eof))
    out = bytearray()

    def leaf(blk):
        if blk == 0:
            out.extend(b'\0' * 512)
        else:
            out.extend(_prodos_block(data, blk))

    def index(blk, each):
        if blk == 0:
            for _ in range(256):
                each(0)
            return
        b = _prodos_block(data, blk)
        for i in range(256):
            if len(out) >= eof:
                break
            each(b[i] | (b[256 + i] << 8))

    if st == 1:
        leaf(key)
    elif st == 2:
        index(key, leaf)
    elif st == 3:
        index(key, lambda sub: None if len(out) >= eof else index(sub, leaf))
    else:
        raise ValueError('%s: storage type %d is not a plain file' % (path, st))
    if len(out) < eof:
        raise ValueError('%s: %d bytes readable, EOF is %d' % (path, len(out), eof))
    return bytes(out[:eof])


def last_nonzero_offset(data):
    i = len(data)
    while i and data[i - 1] == 0:
        i -= 1
    return i - 1


def load_file(root, rel, artifacts, problems):
    p = root / rel
    if not p.is_file():
        problems.append('missing required artifact: %s' % rel)
        return None
    data = p.read_bytes()
    artifacts[rel] = {'bytes': len(data), 'sha256': sha256_bytes(data)}
    return data


def sb(v, default=0):
    return default if v is None else int(v)


def empty_breakdown():
    return {'code': 0, 'data': 0, 'storage': 0}


def region(name, *, status='present', start=None, end=None,
           window_start=None, window_end=None, window_bytes=None,
           resident_bytes=0, resident_breakdown=None,
           padding_bytes=0, padding_breakdown=None,
           runtime_reserved_bytes=0, reclaimable_bytes=0,
           protected_headroom_bytes=0, floor_bytes=0, note='',
           extra=None):
    if resident_breakdown is None:
        resident_breakdown = empty_breakdown()
    if padding_breakdown is None:
        padding_breakdown = {'internal': padding_bytes} if padding_bytes else {}
    if window_bytes is None:
        if window_start is not None and window_end is not None:
            window_bytes = window_end - window_start
        else:
            window_bytes = 0
    out = collections.OrderedDict()
    out['region'] = name
    out['status'] = status
    out['start'] = start
    out['end'] = end
    out['window_start'] = window_start
    out['window_end'] = window_end
    out['window_bytes'] = int(window_bytes)
    out['resident_bytes'] = int(resident_bytes)
    out['resident_breakdown'] = resident_breakdown
    out['padding_bytes'] = int(padding_bytes)
    out['padding_breakdown'] = padding_breakdown
    out['runtime_reserved_bytes'] = int(runtime_reserved_bytes)
    out['reclaimable_bytes'] = int(reclaimable_bytes)
    out['protected_headroom_bytes'] = int(protected_headroom_bytes)
    out['floor_bytes'] = int(floor_bytes)
    out['note'] = note
    if extra:
        for k, v in extra.items():
            out[k] = v
    return out


def absent_region(name, note):
    return region(name, status='absent', note=note,
                  resident_breakdown=empty_breakdown(),
                  padding_breakdown={})


def seg_rows_by_marker(rows, profile):
    markers = [('kseg', 'KSEG_LOW'), ('cseg', 'CSEG_LOW'),
               ('lseg', 'LSEG_LOW'), ('lseg2', 'LSEG2_LOW')]
    if profile == 'legacy':
        expected = markers[:3]
        forbidden = {'LSEG2_LOW'}
    else:
        expected = markers
        forbidden = set()
    allowed = {lab for _, lab in expected}
    seen = {}
    seg = 'flat'
    out = collections.OrderedDict([('flat', [])])
    marker_rows = {}
    order = ['flat'] + [s for s, _ in expected]
    for r in rows:
        if r.label in forbidden:
            raise LedgerError(['%s listing: unexpected %s (direct-boot-only)'
                               % (profile, r.label)])
        if r.label in allowed:
            if r.label in seen:
                raise LedgerError(['%s listing: duplicate marker %s'
                                   % (profile, r.label)])
            seg = next(s for s, lab in expected if lab == r.label)
            seen[r.label] = r
            marker_rows[r.label] = r
            out[seg] = []
        out[seg].append(r)
    missing = [lab for _, lab in expected if lab not in seen]
    if missing:
        raise LedgerError(['%s listing: missing segment marker(s): %s'
                           % (profile, ', '.join(missing))])
    return out, marker_rows, order


def analyze_segments(rows, syms, profile):
    segs, marker_rows, order = seg_rows_by_marker(rows, profile)
    result = collections.OrderedDict()
    for seg in order:
        if seg not in segs:
            continue
        emitted = bytearray()
        breakdown = empty_breakdown()
        pad_total = 0
        pads = []
        first_addr = None
        next_addr = None
        sized_rows = []
        problems = []
        for r in segs[seg]:
            if r.ltype not in ZERO_TYPES and r.ltype not in SIZED_TYPES:
                problems.append('%s: unknown Line Type: %s' % (profile, where(r)))
                continue
            if r.size != len(r.obj):
                problems.append('%s: Size %d but %d object bytes: %s'
                                % (profile, r.size, len(r.obj), where(r)))
            if r.ltype == 'Dum':
                continue
            if r.ltype in ZERO_TYPES:
                if r.size:
                    problems.append('%s: sized %s row: %s'
                                    % (profile, r.ltype, where(r)))
                continue
            kind = classify(r)
            if kind is None:
                problems.append('%s: cannot classify mnemonic %r: %s'
                                % (profile, r.mnem, where(r)))
                continue
            if r.size == 0:
                continue
            if r.addr is None:
                problems.append('%s: sized row without address: %s'
                                % (profile, where(r)))
                continue
            if first_addr is None:
                first_addr = r.addr
            if next_addr is not None and r.addr != next_addr:
                problems.append('%s: %s segment address gap: expected $%04X, got $%04X at %s'
                                % (profile, seg, next_addr, r.addr, where(r)))
            next_addr = r.addr + r.size
            if kind == 'pad':
                pad_total += r.size
                pads.append({'module': r.path, 'label': r.label or '(none)',
                             'addr': r.addr, 'bytes': r.size,
                             'comment': r.comment})
            else:
                breakdown[kind] += r.size
            emitted.extend(r.obj)
            sized_rows.append(r)
        if problems:
            raise LedgerError(problems)
        result[seg] = {
            'seg': seg,
            'emitted': bytes(emitted),
            'payload': len(emitted),
            'breakdown': breakdown,
            'internal_pad': pad_total,
            'pads': pads,
            'start': first_addr,
            'end': next_addr,
            'rows': sized_rows,
        }
    # Cross-check symbol boundaries.
    problems = []
    for seg, org_key, end_key in (
            ('kseg', 'KSEG_ORG', 'KSEG_END'),
            ('cseg', 'CSEG_ORG', 'CSEG_END'),
            ('lseg', 'LSEG_ORG', 'LSEG_END'),
            ('lseg2', 'LSEG2_ORG', 'LSEG2_END')):
        if seg not in result:
            continue
        b = result[seg]
        if org_key not in syms or end_key not in syms:
            problems.append('%s listing: missing %s/%s' % (profile, org_key, end_key))
            continue
        want_start = syms[org_key]
        want_end = syms[end_key]
        if b['start'] != want_start:
            problems.append('%s %s starts $%04X but %s=$%04X'
                            % (profile, seg.upper(), b['start'], org_key, want_start))
        if b['end'] != want_end:
            problems.append('%s %s ends $%04X but %s=$%04X'
                            % (profile, seg.upper(), b['end'], end_key, want_end))
        if b['payload'] != want_end - want_start:
            problems.append('%s %s payload %d != %s-%s (%d)'
                            % (profile, seg.upper(), b['payload'], end_key, org_key,
                               want_end - want_start))
    flat = result['flat']
    if flat['start'] != FLAT_ORG:
        problems.append('%s flat starts $%04X, not $%04X'
                        % (profile, flat['start'], FLAT_ORG))
    if 'KSEG_LOW' not in syms:
        problems.append('%s listing: missing KSEG_LOW' % profile)
    elif flat['end'] != syms['KSEG_LOW']:
        problems.append('%s flat ends $%04X but KSEG_LOW=$%04X'
                        % (profile, flat['end'], syms['KSEG_LOW']))
    # Marker rows live at the previous segment's exclusive end.
    marker_expect = [
        ('KSEG_LOW', flat['end']),
        ('CSEG_LOW', result['kseg']['end']),
        ('LSEG_LOW', result['cseg']['end']),
    ]
    if 'lseg2' in result:
        marker_expect.append(('LSEG2_LOW', result['lseg']['end']))
    for lab, want in marker_expect:
        r = marker_rows.get(lab)
        if r is None or r.addr != want:
            problems.append('%s marker %s address %s != $%04X'
                            % (profile, lab,
                               '?' if r is None or r.addr is None else '$%04X' % r.addr,
                               want))
    if problems:
        raise LedgerError(problems)
    return result, marker_rows


def check_symbols(syms, names, profile):
    missing = [n for n in names if n not in syms]
    if missing:
        raise LedgerError(['%s listing: missing required symbol(s): %s'
                           % (profile, ', '.join(missing))])


def parse_ca65_map(text, label):
    segs = collections.OrderedDict()
    for line in text.splitlines():
        m = CA65_SEG_RE.match(line)
        if not m:
            continue
        name, start, end, size = m.group(1), int(m.group(2), 16), \
            int(m.group(3), 16), int(m.group(4), 16)
        if end < start or size != end - start + 1:
            raise LedgerError(['%s: inconsistent map segment %s' % (label, line.strip())])
        if name in segs:
            raise LedgerError(['%s: duplicate map segment %s' % (label, name)])
        segs[name] = {'start': start, 'end': end + 1, 'size': size,
                      'name': name}
    if not segs:
        raise LedgerError(['%s: no segments found' % label])
    return segs


def parse_lld_map(text, label):
    secs = collections.OrderedDict()
    for line in text.splitlines():
        m = LLD_SEC_RE.match(line)
        if not m:
            continue
        addr = int(m.group(1), 16)
        size = int(m.group(3), 16)
        align = int(m.group(4))
        name = m.group(5)
        if name in secs:
            raise LedgerError(['%s: duplicate section %s' % (label, name)])
        secs[name] = {'addr': addr, 'size': size, 'align': align,
                      'name': name}
    if not secs:
        raise LedgerError(['%s: no sections found' % label])
    return secs


def map_stack_top(text, label, problems):
    m = MAP_STACK_RE.search(text)
    if not m:
        problems.append('%s: missing __stack symbol' % label)
        return None
    return int(m.group(1), 0)


def sum_gaps(ordered_sections):
    """Internal alignment gaps between ascending sections; returns (gaps, min, max)."""
    ordered = sorted(ordered_sections, key=lambda s: s['addr'])
    gaps = 0
    prev_end = None
    for s in ordered:
        if prev_end is not None and s['addr'] > prev_end:
            gaps += s['addr'] - prev_end
        prev_end = max(prev_end or 0, s['addr'] + s['size'])
    return gaps, (ordered[0]['addr'] if ordered else None), (prev_end or 0)


def parse_driver_header(data, filename, problems):
    if len(data) < DRV_HDRLEN:
        problems.append('driver %s: shorter than 24-byte header' % filename)
        return None
    magic, version, flags, dtype, reserved = struct.unpack_from('<4sBBBB', data, 0)
    load, size, init, entry = struct.unpack_from('<HHHH', data, 8)
    name_raw = data[16:24]
    name = name_raw.split(b'\0', 1)[0].decode('ascii', errors='replace')
    stem = filename[:-4] if filename.endswith('.drv') else filename
    errs = []
    if magic != b'A2DV':
        errs.append('bad magic %r' % magic)
    if version != DRV_VERSION:
        errs.append('version %d != %d' % (version, DRV_VERSION))
    if reserved != 0:
        errs.append('reserved header byte %d != 0' % reserved)
    if load & 0xFF:
        errs.append('load $%04X is not page aligned' % load)
    if size != len(data):
        errs.append('header size %d != file size %d' % (size, len(data)))
    if not (load <= init < load + size):
        errs.append('init $%04X outside image $%04X-$%04X'
                    % (init, load, load + size))
    if entry and not (load <= entry < load + size):
        errs.append('entry $%04X outside image $%04X-$%04X'
                    % (entry, load, load + size))
    if name != stem:
        errs.append('header name %r != file stem %r' % (name, stem))
    if errs:
        problems.append('driver %s: %s' % (filename, '; '.join(errs)))
        return None
    pages = (size + 255) // 256
    if pages == 0:
        pages = 1
    return {
        'name': name, 'file': filename, 'bytes': len(data),
        'sha256': sha256_bytes(data), 'flags': flags,
        'resident': bool(flags & DRVF_RESIDENT), 'type': dtype,
        'load': load, 'size': size, 'init': init, 'entry': entry,
        'pages': pages, 'slot_end': load + pages * 256,
        'slot_padding': pages * 256 - size,
    }


def parse_a2k1(data, problems):
    if len(data) < 512 or data[:4] != b'A2K1':
        raise LedgerError(['maux.a2k: missing A2K1 header'])
    version = data[4]
    count = data[5]
    if version not in (2, 3, 4) or not 1 <= count <= 12:
        raise LedgerError(['maux.a2k: invalid header version=%d count=%d'
                           % (version, count)])
    offset = 512
    records = []
    for i in range(count):
        kind, bank, addr, length = struct.unpack_from('<BBHH', data, 16 + 8 * i)
        if not length or offset + length > len(data):
            raise LedgerError(['maux.a2k: truncated or empty record %d' % i])
        payload = data[offset:offset + length]
        records.append({'index': i, 'kind': kind, 'bank': bank,
                        'addr': addr, 'length': length,
                        'data': payload})
        offset += (length + 511) & ~511
    if offset > len(data) or any(data[offset:]):
        raise LedgerError(['maux.a2k: nonzero/truncated trailing bytes'])
    return {'version': version, 'count': count, 'records': records}


def emit_runtime_refs(sized_rows):
    refs = set()
    for r in sized_rows:
        oper = r.oper or ''
        for m in re.finditer(r'\$([0-9A-Fa-f]{4})\b', oper):
            refs.add(int(m.group(1), 16))
        if 'IPCELL_RW' in oper:
            refs.add('IPCELL_RW')
    return refs


def find_record(records, *, kind=None, addr=None, payload=None,
                excludes=None):
    hits = []
    for r in records:
        if kind is not None and r['kind'] != kind:
            continue
        if addr is not None and r['addr'] != addr:
            continue
        if payload is not None and r['data'] != payload:
            continue
        if excludes and r['index'] in excludes:
            continue
        hits.append(r)
    return hits


def copyin_lc_check(root, obj_dir, problems):
    script = root / 'scripts' / 'check-lc-map.py'
    if not script.is_file():
        raise LedgerError(['missing scripts/check-lc-map.py under %s' % root])
    proc = subprocess.run(
        [sys.executable, '-I', '-B', str(script), '--obj-dir', str(obj_dir)],
        cwd=str(root), capture_output=True, text=True)
    out = proc.stdout.strip().splitlines()
    err = proc.stderr.strip().splitlines()
    summary = out[-1] if out else ''
    if proc.returncode != 0 or 'check-lc-map: PASS' not in proc.stdout:
        detail = ' | '.join(out[-3:] + err[-3:])
        raise LedgerError(['check-lc-map.py failed (rc=%d): %s'
                           % (proc.returncode, detail)])
    m = re.search(
        r'check-lc-map: PASS\s+LSEG2 \$([0-9A-F]{4})-\$([0-9A-F]{4}) \| '
        r'KSEG \$([0-9A-F]{4})-\$([0-9A-F]{4}) \| '
        r'COPYIN_LC \$([0-9A-F]{4}) \((\d+) B, page to \$([0-9A-F]{4})\) \| '
        r'arena \$([0-9A-F]{4})-\$([0-9A-F]{4}) \((\d+) B\)', summary)
    if not m:
        raise LedgerError(['check-lc-map.py: cannot parse PASS summary: %r'
                           % summary])
    return {
        'returncode': proc.returncode,
        'summary': summary,
        'stdout': out,
        'parsed': {
            'lseg2_start': int(m.group(1), 16), 'lseg2_end': int(m.group(2), 16),
            'kseg_start': int(m.group(3), 16), 'kseg_end': int(m.group(4), 16),
            'copyin_lc': int(m.group(5), 16), 'copyin_len': int(m.group(6)),
            'copyin_page_end': int(m.group(7), 16),
            'arena_start': int(m.group(8), 16), 'arena_end': int(m.group(9), 16),
            'arena_bytes': int(m.group(10)),
        },
    }


def validate_segment_file(seg, profile, data, window, problems):
    """data is split file bytes; compare against listing emitted bytes."""
    payload = seg['payload']
    emitted = seg['emitted']
    base = pathlib.Path(seg.get('file', seg['seg'] + '.bin')).name
    if len(data) < payload:
        problems.append('%s: %s file %d B shorter than listing payload %d B'
                        % (profile, base, len(data), payload))
        return
    if data[:payload] != emitted:
        at = next(i for i in range(payload) if data[i] != emitted[i])
        problems.append('%s: %s listing bytes differ from file at offset %d'
                        % (profile, base, at))
    if any(data[payload:]):
        problems.append('%s: %s has nonzero bytes in padding'
                        % (profile, base))
    if seg['seg'] in ('kseg', 'lseg', 'lseg2', 'cseg'):
        if len(data) > window:
            problems.append('%s: %s file %d B exceeds %d B window'
                            % (profile, base, len(data), window))


def build_direct_profile(root):
    rels = [
        'build/direct/maux/build/MAUXPLAY.SYSTEM',
        'build/direct/maux/build/MAUXPLAY_KSEG',
        'build/direct/maux/build/MAUXPLAY_CSEG',
        'build/direct/maux/build/MAUXPLAY_LSEG',
        'build/direct/maux/build/MAUXPLAY_LSEG2',
        'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt',
        'build/direct/obj/direct.map',
        'build/direct/obj/direct.lbl',
        'build/direct/obj/direct.res',
        'build/direct/obj/direct.init',
        'build/direct/obj/b59.map',
        'build/direct/obj/b59.bin',
        'build/direct/obj/b58.map',
        'build/direct/obj/b58.bin',
        'build/direct/obj/bank1.map',
        'build/direct/obj/bank1.bin',
        'build/direct/obj/copyin.lc',
        'build/direct/obj/copyin.page',
        'build/direct/obj/bulkio.lc',
        'build/direct/obj/p1code.bin',
        'build/direct/obj/maux.a2k',
        'os/maux/direct/tmpfs/pages.inc',
    ]
    artifacts = collections.OrderedDict()
    blobs = {}
    problems = []
    for rel in rels:
        data = load_file(root, rel, artifacts, problems)
        if data is not None:
            blobs[rel] = data
    # A2-4230: optional dedicated KEXT bank artifact (version-4 direct image).
    kext_rel = 'build/direct/obj/kext.bin'
    if (root / kext_rel).exists():
        data = load_file(root, kext_rel, artifacts, problems)
        if data is not None:
            blobs[kext_rel] = data
    # Drivers are discovered from the driver directory.
    drv_dir = root / 'build/direct/drv'
    if not drv_dir.is_dir():
        problems.append('missing required directory: build/direct/drv')
    else:
        drv_paths = sorted(drv_dir.glob('*.drv'))
        if not drv_paths:
            problems.append('build/direct/drv: no .drv files')
        for p in drv_paths:
            rel = p.relative_to(root).as_posix()
            data = load_file(root, rel, artifacts, problems)
            if data is not None:
                blobs[rel] = data
    if problems:
        raise LedgerError(problems)

    listing_rel = 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt'
    rows, syms = read_listing(root / listing_rel)
    check_symbols(syms, (
        'PT_HOLD', 'KSEG_LOW', 'KSEG_ORG', 'KSEG_END', 'CSEG_ORG', 'CSEG_END',
        'LSEG_ORG', 'LSEG_END', 'LSEG2_ORG', 'LSEG2_END', 'LSEG2_LOW',
        'COPYIN_LC', 'P1_VFS_BASE', 'P1_VFS_END', 'VFS_BOUNCE',
        'VFS_BNC_END', 'KBSS', 'IPCELL_RW'), 'direct')
    segs, _ = analyze_segments(rows, syms, 'direct')
    problems = []

    # Segment payload / disk correspondence.
    system = blobs['build/direct/maux/build/MAUXPLAY.SYSTEM']
    kseg_file = blobs['build/direct/maux/build/MAUXPLAY_KSEG']
    cseg_file = blobs['build/direct/maux/build/MAUXPLAY_CSEG']
    lseg_file = blobs['build/direct/maux/build/MAUXPLAY_LSEG']
    lseg2_file = blobs['build/direct/maux/build/MAUXPLAY_LSEG2']
    res_file = blobs['build/direct/obj/direct.res']
    init_file = blobs['build/direct/obj/direct.init']
    copyin_lc = blobs['build/direct/obj/copyin.lc']
    copyin_page = blobs['build/direct/obj/copyin.page']
    bulkio_lc = blobs['build/direct/obj/bulkio.lc']
    p1code = blobs['build/direct/obj/p1code.bin']
    a2k = parse_a2k1(blobs['build/direct/obj/maux.a2k'], problems)

    kseg_window = syms['COPYIN_LC'] - syms['KSEG_ORG']
    lseg2_window = syms['KSEG_ORG'] - syms['LSEG2_ORG']
    lseg_window = LSEG_WINDOW
    if kseg_window != KSEG_WINDOW:
        problems.append('direct: KSEG window %d != %d' % (kseg_window, KSEG_WINDOW))
    if lseg2_window != LSEG2_WINDOW:
        problems.append('direct: LSEG2 window %d != %d' % (lseg2_window, LSEG2_WINDOW))
    if segs['flat']['payload'] != len(system):
        problems.append('direct: flat listing %d != MAUXPLAY.SYSTEM %d'
                        % (segs['flat']['payload'], len(system)))
    elif system != segs['flat']['emitted']:
        at = next(i for i in range(len(system)) if system[i] != segs['flat']['emitted'][i])
        problems.append('direct: flat listing differs from MAUXPLAY.SYSTEM at %d' % at)
    expected_files = {
        'kseg': (kseg_file, kseg_window),
        'cseg': (cseg_file, CSEG_MAX_WINDOW),
        'lseg': (lseg_file, lseg_window),
        'lseg2': (lseg2_file, lseg2_window),
    }
    for name, (data, win) in expected_files.items():
        validate_segment_file(dict(segs[name], file=('MAUXPLAY_%s' % name.upper())), 'direct', data, win, problems)
    if len(kseg_file) != kseg_window:
        problems.append('direct: MAUXPLAY_KSEG is %d B, window is %d B'
                        % (len(kseg_file), kseg_window))
    if len(lseg_file) != lseg_window:
        problems.append('direct: MAUXPLAY_LSEG is %d B, window is %d B'
                        % (len(lseg_file), lseg_window))
    if len(lseg2_file) != lseg2_window:
        problems.append('direct: MAUXPLAY_LSEG2 is %d B, window is %d B'
                        % (len(lseg2_file), lseg2_window))
    if len(cseg_file) != ceil256(segs['cseg']['payload']):
        problems.append('direct: MAUXPLAY_CSEG is %d B, expected ceil256(%d)=%d'
                        % (len(cseg_file), segs['cseg']['payload'],
                           ceil256(segs['cseg']['payload'])))

    # A2K1 records must contain exactly the staged direct images.
    expected_records = [
        ('flat', 0, 0, 0x2000, system),
        ('lseg+lseg2', 0, 0, syms['LSEG_ORG'], lseg_file + lseg2_file),
        ('direct.res', 0, 0, 0x1000, res_file),
        ('direct.init', 0, 0, 0xA800, init_file),
        ('kseg', 0, 0, 0xB400, kseg_file),
        ('copyin.page', 0, 0, 0x0A00, copyin_page),
        ('b59', 1, 1, 0x0200, blobs['build/direct/obj/b59.bin']),
        ('bank1', 2, 0, 0xD000, blobs['build/direct/obj/bank1.bin']),
        ('b58', 1, 2, 0x0200, blobs['build/direct/obj/b58.bin']),
    ]
    if 'build/direct/obj/kext.bin' in blobs:
        expected_records.append(
            ('kext', 1, 3, 0x0200, blobs['build/direct/obj/kext.bin']))
    used = set()
    for label, kind, bank, addr, payload in expected_records:
        hits = find_record(a2k['records'], kind=kind, addr=addr,
                           payload=payload, excludes=used)
        if len(hits) != 1:
            problems.append('direct: maux.a2k missing/duplicate record for %s'
                            % label)
            continue
        rec = hits[0]
        used.add(rec['index'])
        if rec['kind'] != kind:
            problems.append('direct: maux.a2k record %s kind %d != %d'
                            % (label, rec['kind'], kind))
        if rec['bank'] != bank:
            problems.append('direct: maux.a2k record %s bank %d != %d'
                            % (label, rec['bank'], bank))
    if len(used) != len(a2k['records']):
        problems.append('direct: maux.a2k has %d unaccounted record(s)'
                        % (len(a2k['records']) - len(used)))
    # No A2K1 record may cover the CSEG LC-common range: it is not staged.
    cseg_staged = any(
        r['addr'] < 0xE300 and r['addr'] + r['length'] > 0xE000
        for r in a2k['records'])
    if cseg_staged:
        problems.append('direct: maux.a2k stages a record over CSEG $E000-$E2FF')
    lseg2_stage = syms['LSEG_ORG'] + len(lseg_file)

    # direct.res / direct.init from direct.map and files.
    dmap = parse_ca65_map(blobs['build/direct/obj/direct.map'].decode('ascii', 'replace'),
                          'direct.map')
    for need in ('VHDR', 'CODE', 'DATA', 'IHDR', 'ICODE', 'VFSBOOT', 'IDATA',
                 'IBSS', 'IBUF', 'SPBOOT'):
        if need not in dmap:
            problems.append('direct.map: missing segment %s' % need)
    res_names = ('VHDR', 'CODE', 'DATA')
    init_names = ('IHDR', 'ICODE', 'VFSBOOT', 'IDATA')
    res_break = empty_breakdown()
    res_resident = 0
    if all(n in dmap for n in res_names):
        res_break['code'] = sum(dmap[n]['size'] for n in res_names if n in ('CODE',))
        res_break['data'] = sum(dmap[n]['size'] for n in res_names if n in ('VHDR', 'DATA'))
        res_resident = sum(dmap[n]['size'] for n in res_names)
    init_break = empty_breakdown()
    init_resident = 0
    if all(n in dmap for n in init_names):
        init_break['code'] = sum(dmap[n]['size'] for n in init_names if n in ('ICODE', 'VFSBOOT'))
        init_break['data'] = sum(dmap[n]['size'] for n in init_names if n in ('IHDR', 'IDATA'))
        init_resident = sum(dmap[n]['size'] for n in init_names)
    res_window = syms['LSEG_ORG'] - VRES_START
    if res_window != VRES_END - VRES_START:
        problems.append('direct: direct.res window %d != 768' % res_window)
    if len(res_file) != res_window:
        problems.append('direct: direct.res file %d B != window %d B'
                        % (len(res_file), res_window))
    if any(res_file[res_resident:]):
        problems.append('direct: direct.res has nonzero bytes after resident %d'
                        % res_resident)
    kseg_stage_addr = next((r['addr'] for r in a2k['records']
                            if r['addr'] == 0xB400), None)
    init_window = (kseg_stage_addr - 0xA800) if kseg_stage_addr is not None else 0
    if init_window != 3072:
        problems.append('direct: direct.init window %d != 3072' % init_window)
    if len(init_file) != init_window:
        problems.append('direct: direct.init file %d B != window %d B'
                        % (len(init_file), init_window))
    if any(init_file[init_resident:]):
        problems.append('direct: direct.init has nonzero bytes after resident %d'
                        % init_resident)

    # copyin / bulk IO / p1code.
    if len(copyin_page) != 512:
        problems.append('direct: copyin.page is %d B, expected 512' % len(copyin_page))
    elif (not copyin_page.startswith(copyin_lc)
          or copyin_page[256:] != bulkio_lc.ljust(256, b'\0')):
        problems.append('direct: copyin.page disagrees with copyin.lc/bulkio.lc')
    if not (0 < len(copyin_lc) <= 192):
        problems.append('direct: copyin.lc size %d out of range' % len(copyin_lc))
    if len(bulkio_lc) != 255:
        problems.append('direct: bulkio.lc is %d B, expected 255' % len(bulkio_lc))
    if not p1code:
        problems.append('direct: p1code.bin is empty')

    # Drivers.
    driver_list = []
    for rel in sorted(k for k in blobs if k.startswith('build/direct/drv/')
                      and k.endswith('.drv')):
        h = parse_driver_header(blobs[rel], pathlib.Path(rel).name, problems)
        if h:
            driver_list.append(h)
    if not driver_list:
        problems.append('direct: no valid micro-driver headers')
    # Loader order: ascending load, non-resident before resident at same load,
    # then name (scripts/build-direct-minix-image.sh manifest key).
    driver_list.sort(key=lambda d: (d['load'], 1 if d['resident'] else 0, d['name']))
    dnext = 0xE200
    for d in driver_list:
        if d['load'] < dnext:
            problems.append('direct driver %s: load $%04X below dnext $%04X'
                            % (d['name'], d['load'], dnext))
        if d['resident']:
            dnext = d['slot_end']
    if dnext > 0xFF00:
        problems.append('direct drivers: dnext $%04X exceeds DRV_TOP $FF00' % dnext)
    resident_drivers = [d for d in driver_list if d['resident']]
    driver_resident = sum(d['size'] for d in resident_drivers)
    driver_pad = sum(d['slot_padding'] for d in resident_drivers)
    driver_headroom = 0xFF00 - dnext

    # b59 map / binary / p1 template.
    b59map = parse_lld_map(blobs['build/direct/obj/b59.map'].decode('ascii', 'replace'),
                           'b59.map')
    b59bin = blobs['build/direct/obj/b59.bin']
    b59_zp = b59map.get('.zp.bss', {'addr': 0xA0, 'size': 0})
    b59_fixed = [b59map[n] for n in ('.bank59_zpsave', '.bank59_mbox') if n in b59map]
    b59_primary = [s for n, s in b59map.items()
                   if not n.startswith('.zp') and s['size'] > 0
                   and s['addr'] >= 0x0200
                   and (not b59_fixed or s['addr'] < min(x['addr'] for x in b59_fixed))]
    b59_primary.sort(key=lambda s: s['addr'])
    b59_padding, b59_first, b59_end = sum_gaps(b59_primary)
    if b59_first != 0x0200:
        problems.append('b59.bin: first RAM section at $%04X, expected $0200' % b59_first)
    if not b59_fixed:
        problems.append('b59.map: missing fixed ABI page sections')
        b59_fixed_start = b59_fixed_end = 0
    else:
        b59_fixed_start = min(s['addr'] for s in b59_fixed)
        b59_fixed_end = max(s['addr'] + s['size'] for s in b59_fixed)
    b59_resident = sum(s['size'] for s in b59_primary)
    b59_break = empty_breakdown()
    for s in b59_primary:
        if s['name'] in ('.text', '.bank59_entry'):
            b59_break['code'] += s['size']
        elif s['name'] in ('.rodata', '.data', '.bank59_p1tpl'):
            b59_break['data'] += s['size']
        else:
            b59_break['storage'] += s['size']
    b59_load_end = max((s['addr'] + s['size'] for s in b59_primary
                        if s['name'] not in ('.bss', '.noinit')), default=0)
    if len(b59bin) != b59_load_end - 0x0200:
        problems.append('b59.bin: file %d B != loadable span %d B ($0200-$%04X)'
                        % (len(b59bin), b59_load_end - 0x0200, b59_load_end))
    p1tpl = b59map.get('.bank59_p1tpl')
    if p1tpl is None:
        problems.append('b59.map: missing .bank59_p1tpl')
    else:
        off = p1tpl['addr'] - 0x0200
        if p1tpl['size'] != len(p1code):
            problems.append('b59 .bank59_p1tpl %d B != p1code.bin %d B'
                            % (p1tpl['size'], len(p1code)))
        elif b59bin[off:off + len(p1code)] != p1code:
            problems.append('b59 image page-1 template disagrees with p1code.bin')
    b59_window_end = b59_fixed_start if b59_fixed_start else 0xBCB0
    b59_window = b59_window_end - 0x0200
    b59_headroom = b59_window_end - b59_end
    b59_zp_res = b59_zp['size']
    b59_zp_window = KERNEL_ZP_START - b59_zp['addr']
    b59_zp_headroom = b59_zp_window - b59_zp_res
    b59_stack_start = b59_fixed_end
    b59_stack_top = map_stack_top(
        blobs['build/direct/obj/b59.map'].decode('ascii', 'replace'),
        'b59.map', problems)
    if b59_stack_top is None:
        b59_stack_top = b59_stack_start
    b59_stack_window = b59_stack_top - b59_stack_start
    if b59_stack_window <= 0:
        problems.append('b59.map: __stack $%04X is not above the fixed ABI page end $%04X'
                        % (b59_stack_top, b59_stack_start))
        b59_stack_window = 0

    # b58 map / binary / page pool.
    b58map = parse_lld_map(blobs['build/direct/obj/b58.map'].decode('ascii', 'replace'),
                           'b58.map')
    b58bin = blobs['build/direct/obj/b58.bin']
    b58_fixed = []
    b58_primary = [s for n, s in b58map.items()
                   if not n.startswith('.zp') and s['size'] > 0
                   and s['addr'] >= 0x0200]
    b58_primary.sort(key=lambda s: s['addr'])
    b58_padding, b58_first, b58_end = sum_gaps(b58_primary)
    if b58_first != 0x0200:
        problems.append('b58.bin: first RAM section at $%04X, expected $0200' % b58_first)
    b58_resident = sum(s['size'] for s in b58_primary)
    b58_break = empty_breakdown()
    for s in b58_primary:
        if s['name'] in ('.text', '.entry'):
            b58_break['code'] += s['size']
        elif s['name'] in ('.rodata', '.data'):
            b58_break['data'] += s['size']
        else:
            b58_break['storage'] += s['size']
    if len(b58bin) != b58_end - 0x0200:
        problems.append('b58.bin: file %d B != image span %d B ($0200-$%04X)'
                        % (len(b58bin), b58_end - 0x0200, b58_end))
    arena_start = (b58_end + 255) & ~255
    pages_text = blobs['os/maux/direct/tmpfs/pages.inc'].decode('ascii', 'replace')
    mtop = PAGES_LINK_TOP_RE.search(pages_text)
    if not mtop:
        problems.append('os/maux/direct/tmpfs/pages.inc: no link[0xBC] top page found')
        arena_top = 0xBC00
    else:
        arena_top = int(mtop.group(1), 16) << 8
    b58_stack_start = arena_top
    b58_stack_top = map_stack_top(
        blobs['build/direct/obj/b58.map'].decode('ascii', 'replace'),
        'b58.map', problems)
    if b58_stack_top is None:
        b58_stack_top = b58_stack_start
    b58_stack_window = b58_stack_top - b58_stack_start
    if b58_stack_window <= 0:
        problems.append('b58.map: __stack $%04X is not above the tmpfs page pool top $%04X'
                        % (b58_stack_top, b58_stack_start))
        b58_stack_window = 0
    arena_bytes = arena_top - arena_start
    b58_pad = arena_start - b58_end
    b58_headroom = arena_bytes
    b58_window = arena_top - 0x0200

    # bank1 map / binary.
    b1map = parse_ca65_map(blobs['build/direct/obj/bank1.map'].decode('ascii', 'replace'),
                           'bank1.map')
    b1bin = blobs['build/direct/obj/bank1.bin']
    b1_resident = sum(s['size'] for s in b1map.values())
    b1_start = min(s['start'] for s in b1map.values())
    b1_end = max(s['end'] for s in b1map.values())
    if b1_start != 0xD000:
        problems.append('bank1 map starts $%04X, expected $D000' % b1_start)
    if len(b1bin) != b1_resident or len(b1bin) != b1_end - b1_start:
        problems.append('bank1.bin %d B != map span %d B'
                        % (len(b1bin), b1_resident))
    b1_break = {'code': b1_resident, 'data': 0, 'storage': 0}
    b1_window = 0xE000 - 0xD000
    b1_headroom = b1_window - b1_resident

    # p1code runtime page + VFS reservation facts.
    p1_total = PAGE1_VECTOR_BYTES + len(p1code)
    if p1_total != syms['P1_VFS_END'] - syms['P1_VFS_BASE']:
        problems.append('direct: page-1 template %d B != reserved window %d B'
                        % (p1_total, syms['P1_VFS_END'] - syms['P1_VFS_BASE']))

    # check-lc-map cross-check and parsed windows.
    lc_check = copyin_lc_check(root, root / 'build/direct/obj', problems)
    lc_parsed = lc_check['parsed']
    expected_lc = {
        'lseg2_start': syms['LSEG2_ORG'],
        'lseg2_end': syms['LSEG2_ORG'] + lseg2_window - 1,
        'kseg_start': syms['KSEG_ORG'],
        'kseg_end': syms['KSEG_ORG'] + kseg_window - 1,
        'copyin_lc': syms['COPYIN_LC'],
        'copyin_len': 192,
        'copyin_page_end': syms['COPYIN_LC'] + 0x1FF,
        'arena_start': 0xE200,
        'arena_end': 0xFEFF,
        'arena_bytes': 7424,
    }
    for k, want in expected_lc.items():
        if lc_parsed.get(k) != want:
            problems.append('direct: check-lc-map %s=$%04X disagrees with ledger $%04X'
                            % (k, lc_parsed.get(k, 0), want))
    if problems:
        raise LedgerError(problems)

    # Runtime IPCELL_RW reference analysis: direct CSEG is an artifact only.
    refs = set()
    for s in ('flat', 'kseg', 'lseg', 'lseg2'):
        refs |= emit_runtime_refs(segs[s]['rows'])
    kseg_tail = syms['KSEG_ORG'] + kseg_window - 1
    ipcell_rw = syms.get('IPCELL_RW')
    direct_tail_protected = (ipcell_rw == kseg_tail and (ipcell_rw in refs or kseg_tail in refs))
    # CSEG is not staged; any refs inside it do not occupy KSEG tail.
    spboot = dmap['SPBOOT']
    init_start = dmap['IHDR']['start']
    init_window_end = init_start + init_window
    init_end_incl = init_start + init_resident - 1
    kseg_stage_end_incl = kseg_stage_addr + len(kseg_file) - 1

    # Build regions in a stable order.
    regions = []
    flat_window = syms['PT_HOLD'] - FLAT_ORG
    flat_payload = segs['flat']['payload']
    flat_headroom = flat_window - flat_payload
    flat_break = dict(segs['flat']['breakdown'])
    flat_break.pop('pad', None)
    regions.append(region(
        'flat $2000..PT_HOLD', start=FLAT_ORG, end=segs['flat']['end'],
        window_start=FLAT_ORG, window_end=syms['PT_HOLD'],
        resident_bytes=sum(flat_break.values()), resident_breakdown=flat_break,
        padding_bytes=segs['flat']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['flat']['internal_pad'],
                           'pads': segs['flat']['pads']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=flat_headroom, floor_bytes=512,
        note='flat resident is code+data+storage; the %d B internal listing pad is fixed alignment, not free; headroom %d B below PT_HOLD $%04X (floor %d)' % (segs['flat']['internal_pad'], flat_headroom, syms['PT_HOLD'], 512),
        extra={'artifact': 'build/direct/maux/build/MAUXPLAY.SYSTEM'}))

    cseg_payload = segs['cseg']['payload']
    cseg_break = dict(segs['cseg']['breakdown']); cseg_break.pop('pad', None)
    regions.append(region(
        'CSEG', status='artifact_only', start=syms['CSEG_ORG'],
        end=syms['CSEG_ORG'] + len(cseg_file),
        window_start=syms['CSEG_ORG'], window_end=syms['CSEG_ORG'] + len(cseg_file),
        window_bytes=len(cseg_file),
        resident_bytes=0, resident_breakdown=empty_breakdown(),
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=len(cseg_file),
        protected_headroom_bytes=0, floor_bytes=0,
        note='hosted-only cutover artifact assembled by shared manifest/split_kseg; NOT staged in maux.a2k; %d B CSEG file (listing payload %d B: code %d, data %d) is reclaimable from the direct link artifact, 0 B resident RAM; the $%04X-$%04X range is direct COPYIN_LC/bulkio/driver arena' % (len(cseg_file), cseg_payload, cseg_break['code'], cseg_break['data'], syms['CSEG_ORG'], syms['CSEG_ORG'] + len(cseg_file) - 1),
        extra={'linked_bytes': len(cseg_file), 'linked_breakdown': cseg_break,
               'staged': False, 'reclaimable_scope': 'link_artifact'}))

    kseg_payload = segs['kseg']['payload']
    kseg_break = dict(segs['kseg']['breakdown']); kseg_break.pop('pad', None)
    kseg_runtime = 1 if direct_tail_protected else 0
    kseg_headroom = kseg_window - kseg_payload - kseg_runtime
    regions.append(region(
        'KSEG', start=syms['KSEG_ORG'], end=syms['KSEG_ORG'] + kseg_payload,
        window_start=syms['KSEG_ORG'], window_end=syms['COPYIN_LC'],
        resident_bytes=sum(kseg_break.values()), resident_breakdown=kseg_break,
        padding_bytes=segs['kseg']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['kseg']['internal_pad']},
        runtime_reserved_bytes=kseg_runtime, reclaimable_bytes=0,
        protected_headroom_bytes=kseg_headroom, floor_bytes=1,
        note='LC bank 2 fixed %d-page window $%04X-$%04X; file padded to the window; direct cutover/bye code omitted; headroom %d B (floor %d)' % (kseg_window // 256, syms['KSEG_ORG'], syms['COPYIN_LC'] - 1, kseg_headroom, 1),
        extra={'artifact': 'build/direct/maux/build/MAUXPLAY_KSEG'}))

    lseg_payload = segs['lseg']['payload']
    lseg_break = dict(segs['lseg']['breakdown']); lseg_break.pop('pad', None)
    lseg_headroom = lseg_window - lseg_payload
    regions.append(region(
        'LSEG', start=syms['LSEG_ORG'], end=syms['LSEG_ORG'] + lseg_payload,
        window_start=syms['LSEG_ORG'], window_end=syms['LSEG_ORG'] + lseg_window,
        resident_bytes=sum(lseg_break.values()), resident_breakdown=lseg_break,
        padding_bytes=segs['lseg']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['lseg']['internal_pad']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=lseg_headroom, floor_bytes=67,
        note='main low RAM $%04X-$%04X; file padded to %d so LSEG2 stages at $%04X; headroom %d B (floor %d)' % (syms['LSEG_ORG'], syms['LSEG_ORG'] + lseg_window - 1, lseg_window, lseg2_stage, lseg_headroom, 67),
        extra={'artifact': 'build/direct/maux/build/MAUXPLAY_LSEG'}))

    l2_payload = segs['lseg2']['payload']
    l2_break = dict(segs['lseg2']['breakdown']); l2_break.pop('pad', None)
    l2_headroom = lseg2_window - l2_payload
    regions.append(region(
        'LSEG2', start=syms['LSEG2_ORG'], end=syms['LSEG2_ORG'] + l2_payload,
        window_start=syms['LSEG2_ORG'], window_end=syms['KSEG_ORG'],
        resident_bytes=sum(l2_break.values()), resident_breakdown=l2_break,
        padding_bytes=segs['lseg2']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['lseg2']['internal_pad']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=l2_headroom, floor_bytes=249,
        note='LC bank 2 low window $%04X-$%04X; staged from main $%04X (merged A2K1 record $%04X+%d) then copied by __init; headroom %d B (floor %d)' % (syms['LSEG2_ORG'], syms['KSEG_ORG'] - 1, lseg2_stage, syms['LSEG_ORG'], len(lseg_file) + len(lseg2_file), l2_headroom, 249),
        extra={'artifact': 'build/direct/maux/build/MAUXPLAY_LSEG2',
               'stage_start': lseg2_stage}))

    copyin_pad = COPYIN_SOCKET_OFFSET - len(copyin_lc)
    copyin_socket_start = syms['COPYIN_LC'] + COPYIN_SOCKET_OFFSET
    regions.append(region(
        'COPYIN_LC', start=syms['COPYIN_LC'], end=syms['COPYIN_LC'] + 0x100,
        window_start=syms['COPYIN_LC'], window_end=syms['COPYIN_LC'] + 0x100,
        resident_bytes=len(copyin_lc),
        resident_breakdown={'code': len(copyin_lc), 'data': 0, 'storage': 0},
        padding_bytes=copyin_pad,
        padding_breakdown={'tail_zero_to_page': copyin_pad},
        runtime_reserved_bytes=COPYIN_SOCKET_BYTES, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='LC common $%04X-$%04X; %d B code, %d B tail zero, $%04X-$%04X (%d B) socket-ABI page kept clear; staged at $%04X; headroom 0' % (
            syms['COPYIN_LC'], syms['COPYIN_LC'] + 0xFF, len(copyin_lc),
            copyin_pad, copyin_socket_start, syms['COPYIN_LC'] + 0xFF,
            COPYIN_SOCKET_BYTES, syms['LSEG_ORG'] + lseg_window),
        extra={'artifact': 'build/direct/obj/copyin.lc',
               'socket_abi_bytes': COPYIN_SOCKET_BYTES}))
    bulkio_pad = 0x100 - len(bulkio_lc)
    regions.append(region(
        'COPYIN bulk I/O', start=0xE100, end=0xE200,
        window_start=0xE100, window_end=0xE200,
        resident_bytes=len(bulkio_lc),
        resident_breakdown={'code': len(bulkio_lc), 'data': 0, 'storage': 0},
        padding_bytes=bulkio_pad,
        padding_breakdown={'slot_byte_to_page': bulkio_pad},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='LC common second staged page $%04X-$%04X (bulk copy/IRQ entry); %d B linked, %d B page-tail fill; headroom 0' % (
            0xE100, 0xE1FF, len(bulkio_lc), bulkio_pad),
        extra={'artifact': 'build/direct/obj/bulkio.lc'}))

    drv_arena_start, drv_arena_end = 0xE200, 0xFF00
    arena_window = drv_arena_end - drv_arena_start
    regions.append(region(
        'LC Driver Arena $E200-$FEFF', start=drv_arena_start, end=dnext,
        window_start=drv_arena_start, window_end=drv_arena_end,
        resident_bytes=driver_resident,
        resident_breakdown={'code': sum(d['size'] - DRV_HDRLEN for d in resident_drivers),
                            'data': DRV_HDRLEN * len(resident_drivers),
                            'storage': 0},
        padding_bytes=driver_pad,
        padding_breakdown={'page_slot_rounding': driver_pad},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=driver_headroom, floor_bytes=0,
        note='resident drivers: %s; dnext=$%04X; %d B page-slot padding; %d B free to $%04X; nonresident driver(s) transient/init-only: %s' % (
            ', '.join('%s %d B @$%04X' % (d['name'], d['size'], d['load']) for d in resident_drivers),
            dnext, driver_pad, driver_headroom, drv_arena_end,
            ', '.join('%s %d B @$%04X' % (d['name'], d['size'], d['load']) for d in driver_list if not d['resident']) or 'none'),
        extra={'dnext': dnext, 'drv_top': 0xFF00,
               'drivers': driver_list}))

    b59_zp_entry = region(
        'Bank 59 ZP', start=b59_zp['addr'], end=b59_zp['addr'] + b59_zp_res,
        window_start=b59_zp['addr'], window_end=KERNEL_ZP_START,
        window_bytes=b59_zp_window, resident_bytes=b59_zp_res,
        resident_breakdown={'code': 0, 'data': 0, 'storage': b59_zp_res},
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=b59_zp_headroom, floor_bytes=0,
        note='b59.map .zp.bss uses $%02X-$%02X (%d B); kernel high ZP $%02X-$FF is protected, leaving %d B below $%02X' % (b59_zp['addr'], b59_zp['addr'] + b59_zp_res - 1, b59_zp_res, KERNEL_ZP_START, b59_zp_headroom, KERNEL_ZP_START))
    b59_fixed_res = sum(s['size'] for s in b59_fixed)
    b59_fixed_entry = region(
        'Bank 59 fixed ABI page', start=b59_fixed_start, end=b59_fixed_end,
        window_start=b59_fixed_start, window_end=b59_fixed_end,
        resident_bytes=b59_fixed_res,
        resident_breakdown={'code': 0, 'data': b59_fixed_res, 'storage': 0},
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='fixed page $%04X-$%04X: %s; ABI pinned, headroom 0' % (
            b59_fixed_start, b59_fixed_end - 1,
            ', '.join('%s %d B @$%04X' % (s['name'], s['size'], s['addr'])
                      for s in sorted(b59_fixed, key=lambda s: s['addr']))))
    b59_stack = region(
        'Bank 59 soft stack', start=b59_stack_start, end=b59_stack_top,
        window_start=b59_stack_start, window_end=b59_stack_top,
        window_bytes=b59_stack_window, resident_bytes=0,
        resident_breakdown=empty_breakdown(),
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=b59_stack_window, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='fixed %d B C software stack $%04X-$%04X ($__stack=$%04X); call-graph gate limit 800 B (scripts/check-b59-stack.py); dynamic, not persistent code/data' % (
            b59_stack_window, b59_stack_start, b59_stack_top - 1, b59_stack_top),
        extra={'stack_bytes': b59_stack_window, 'gate_limit_bytes': 800})
    regions.append(region(
        'Bank 59 b59.bin', start=0x0200, end=b59_end,
        window_start=0x0200, window_end=b59_window_end,
        resident_bytes=b59_resident, resident_breakdown=b59_break,
        padding_bytes=b59_padding,
        padding_breakdown={'internal_alignment_gap': b59_padding},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=b59_headroom, floor_bytes=16,
        note='VFS aux bank N-1; file is %d B loadable through .data ($0200-$%04X); BSS/.noinit zero-filled in bank bring resident to %d B ($0200-$%04X); %d B gap below fixed page $%04X (floor %d); stack %d B separate' % (
            len(b59bin), (b59_load_end - 1) if b59_load_end else 0,
            b59_resident, b59_end - 1, b59_headroom, b59_window_end, 16,
            b59_stack_window),
        extra={'artifact': 'build/direct/obj/b59.bin',
               'loadable_file_bytes': len(b59bin),
               'loadable_end': b59_load_end,
               'image_end': b59_end,
               'fixed_page_start': b59_window_end,
               'details': [b59_zp_entry, b59_fixed_entry, b59_stack]}))

    b58_stack = region(
        'Bank 58 soft stack', start=b58_stack_start, end=b58_stack_top,
        window_start=b58_stack_start, window_end=b58_stack_top,
        window_bytes=b58_stack_window, resident_bytes=0,
        resident_breakdown=empty_breakdown(),
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=b58_stack_window, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='fixed %d B C software stack $%04X-$%04X ($__stack=$%04X); dynamic' % (
            b58_stack_window, b58_stack_start, b58_stack_top - 1, b58_stack_top))
    regions.append(region(
        'Bank 58 tmpfs', start=0x0200, end=arena_start,
        window_start=0x0200, window_end=arena_top,
        resident_bytes=b58_resident, resident_breakdown=b58_break,
        padding_bytes=b58_pad,
        padding_breakdown={'page_alignment_slot': b58_pad},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=b58_headroom, floor_bytes=0,
        note='tmpfs backend aux bank N-3; image %d B through .noinit ($0200-$%04X); __file_pages aligns to $%04X (%d B align pad); %d B page pool ($%04X-$%04X, %d x 256 B pages); stack %d B separate' % (
            len(b58bin), b58_end - 1, arena_start, b58_pad, arena_bytes,
            arena_start, arena_top - 1, arena_bytes // 256, b58_stack_window),
        extra={'artifact': 'build/direct/obj/b58.bin',
               'image_end': b58_end,
               'page_pool_start': arena_start,
               'page_pool_end': arena_top,
               'page_pool_pages': arena_bytes // 256,
               'details': [b58_stack]}))

    res_last_nz = last_nonzero_offset(res_file)
    regions.append(region(
        'direct.res', start=VRES_START, end=VRES_START + res_resident,
        window_start=VRES_START, window_end=VRES_END,
        resident_bytes=res_resident, resident_breakdown=res_break,
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=res_window - res_resident, floor_bytes=0,
        note='resident glue/VRES $1000-$12FF: VHDR %d + CODE %d + DATA %d = %d B (last resident byte $%04X); %d B file tail $%04X-$%04X is protected headroom; file last nonzero byte $%04X' % (
            dmap['VHDR']['size'], dmap['CODE']['size'], dmap['DATA']['size'],
            res_resident, VRES_START + res_resident - 1,
            res_window - res_resident,
            VRES_START + res_resident, VRES_END - 1,
            VRES_START + res_last_nz),
        extra={'artifact': 'build/direct/obj/direct.res',
               'map': 'build/direct/obj/direct.map',
               'last_nonzero_offset': res_last_nz,
               'trailing_zero_bytes_total': len(res_file) - 1 - res_last_nz}))

    init_last_nz = last_nonzero_offset(init_file)
    regions.append(region(
        'direct.init', start=init_start, end=init_start + init_resident,
        window_start=init_start, window_end=init_window_end,
        resident_bytes=init_resident, resident_breakdown=init_break,
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=init_window - init_resident, floor_bytes=3,
        note='run-once __init $%04X-$%04X: IHDR %d + ICODE %d + VFSBOOT %d + IDATA %d = %d B; %d B free to $%04X (floor %d); region becomes kernel io_buffer pool after boot; IBSS %d B @$%04X-$%04X and IBUF %d B @$%04X-$%04X are transient boot BSS/driver-loader buffers overlapping KSEG staging $%04X-$%04X; file last nonzero byte $%04X; zero bytes inside IDATA through $%04X are allocated resident storage (p_gfi .res 15), not padding/headroom' % (
            init_start, init_window_end - 1,
            dmap['IHDR']['size'], dmap['ICODE']['size'], dmap['VFSBOOT']['size'],
            dmap['IDATA']['size'], init_resident, init_window - init_resident,
            init_window_end, 3,
            dmap['IBSS']['size'], dmap['IBSS']['start'], dmap['IBSS']['end'] - 1,
            dmap['IBUF']['size'], dmap['IBUF']['start'], dmap['IBUF']['end'] - 1,
            kseg_stage_addr, kseg_stage_end_incl,
            init_start + init_last_nz, init_end_incl),
        extra={'artifact': 'build/direct/obj/direct.init',
               'map': 'build/direct/obj/direct.map',
               'ibss_bytes': dmap['IBSS']['size'],
               'ibuf_bytes': dmap['IBUF']['size'],
               'last_nonzero_offset': init_last_nz,
               'trailing_zero_bytes_total': len(init_file) - 1 - init_last_nz}))

    # LC bank 1 island.
    regions.append(region(
        'LC bank 1 island', start=b1_start, end=b1_end,
        window_start=0xD000, window_end=0xE000,
        resident_bytes=b1_resident, resident_breakdown=b1_break,
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=b1_headroom, floor_bytes=0,
        note='Apple LC bank 1 ($C08B) island: VEC %d B + CODE %d B = %d B; %d B free to $E000; staged by a2boot lcb1 record (not KSEG)' % (
            b1map['VEC']['size'], b1map['CODE']['size'], b1_resident, b1_headroom),
        extra={'artifact': 'build/direct/obj/bank1.bin',
               'map': 'build/direct/obj/bank1.map'}))

    # VFS Main-RAM reservations.
    page1 = region(
        'Page-1 VFS window $0140-$017F', start=PAGE1_VFS_BASE, end=PAGE1_VFS_END,
        window_start=PAGE1_VFS_BASE, window_end=PAGE1_VFS_END,
        resident_bytes=p1_total,
        resident_breakdown={'code': len(p1code), 'data': PAGE1_VECTOR_BYTES, 'storage': 0},
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='%d B vector table $%04X-$%04X + %d B page-1 template $%04X-$%04X (copied from Bank-59 .bank59_p1tpl; direct patched vfsp1.inc counts template code P1_CODE_LEN=%d plus vector table separately); full %d B window, stack floor $%04X' % (
            PAGE1_VECTOR_BYTES, PAGE1_VFS_BASE,
            PAGE1_VFS_BASE + PAGE1_VECTOR_BYTES - 1,
            len(p1code), PAGE1_VFS_BASE + PAGE1_VECTOR_BYTES,
            PAGE1_VFS_BASE + PAGE1_VECTOR_BYTES + len(p1code) - 1,
            len(p1code), PAGE1_VFS_END - PAGE1_VFS_BASE, PAGE1_VFS_END))
    bounce_len = BOUNCE_END - BOUNCE_START
    bounce = region(
        'VFS bounce/boot window $0800-$09FF', start=BOUNCE_START, end=BOUNCE_END,
        window_start=BOUNCE_START, window_end=BOUNCE_END,
        resident_bytes=0, resident_breakdown=empty_breakdown(),
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=bounce_len, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='%d B Main SmartPort bounce buffer (SP_BOUNCE $%04X); transient block data, no persistent code/data' % (
            bounce_len, BOUNCE_START))
    vres = region(
        'VFS resident glue VRES $1000-$12FF', start=VRES_START,
        end=VRES_START + res_resident,
        window_start=VRES_START, window_end=VRES_END,
        resident_bytes=res_resident, resident_breakdown=res_break,
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=res_window - res_resident, floor_bytes=0,
        note='same resident glue artifact as direct.res; %d B window, %d B free' % (
            res_window, res_window - res_resident))
    vfs_window = (PAGE1_VFS_END - PAGE1_VFS_BASE) + bounce_len + (VRES_END - VRES_START)
    vfs_resident = p1_total + 0 + res_resident
    vfs_runtime = bounce_len
    vfs_headroom = (res_window - res_resident)
    regions.append(region(
        'VFS Main-RAM reservations', start=PAGE1_VFS_BASE, end=VRES_END,
        window_start=PAGE1_VFS_BASE, window_end=VRES_END,
        window_bytes=vfs_window, resident_bytes=vfs_resident,
        resident_breakdown={'code': len(p1code) + res_break['code'],
                            'data': PAGE1_VECTOR_BYTES + res_break['data'], 'storage': 0},
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=vfs_runtime, reclaimable_bytes=0,
        protected_headroom_bytes=vfs_headroom, floor_bytes=0,
        note='aggregate of the three Main-RAM VFS reservations: page-1 $%04X-$%04X, bounce $%04X-$%04X, VRES $%04X-$%04X; not additive across address windows' % (
            PAGE1_VFS_BASE, PAGE1_VFS_END - 1, BOUNCE_START, BOUNCE_END - 1,
            VRES_START, VRES_END - 1),
        extra={'details': [page1, bounce, vres]}))

    profile = collections.OrderedDict()
    profile['name'] = 'Direct-Boot Wozix'
    profile['variant'] = 'direct-minix --tmpfs card'
    profile['build_root'] = 'build/direct'
    profile['artifacts'] = artifacts
    profile['regions'] = regions
    profile['checks'] = {
        'check_lc_map': lc_check,
        'a2k1': {'version': a2k['version'], 'records': a2k['count'],
                 'bytes': len(blobs['build/direct/obj/maux.a2k']),
                 'sha256': artifacts['build/direct/obj/maux.a2k']['sha256'],
                 'lseg2_stage': lseg2_stage,
                 'cseg_staged': cseg_staged,
                 'manifest': [{'index': r['index'], 'kind': r['kind'],
                               'bank': r['bank'], 'addr': r['addr'],
                               'length': r['length']}
                              for r in a2k['records']]},
    }
    profile['notes'] = [
        'Variant: direct-minix --tmpfs card (includes the Bank 58 tmpfs page pool); plain-card flat/Bank-59 headroom without tmpfs and externally pinned Bank-59 VFS image contents are outside this ledger.',
        'SPBOOT ($%04X-$%04X, %d B, direct.map) is not in direct.res, direct.init, or maux.a2k; excluded from resident RAM.' % (
            spboot['start'], spboot['end'] - 1, spboot['size']),
        'The $%04X-$%04X direct init/staging overlap is transient: direct.init is $%04X-$%04X (%d B free), KSEG is staged across $%04X-$%04X, then IBSS/IBUF/global-page reuse it. Only direct.init and its %d B headroom are protected as the init ceiling.' % (
            init_start, kseg_stage_end_incl, init_start, init_end_incl,
            init_window - init_resident, kseg_stage_addr, kseg_stage_end_incl,
            init_window - init_resident),
        'Direct CSEG file ($%04X-$%04X artifact) is assembled by the shared manifest but not staged; its %d B are reclaimable from the direct link/split output, not resident RAM.' % (
            syms['CSEG_ORG'], syms['CSEG_ORG'] + len(cseg_file) - 1, len(cseg_file)),
        'Direct Bank 59 resident extends through zero-initialized .bss/.noinit to $%04X; file bytes and A2K1 payload stop at .data end $%04X.' % (
            b59_end - 1, (b59_load_end - 1) if b59_load_end else 0),
        'Direct Bank 58 tmpfs page pool ($%04X-$%04X, %d pages) is protected storage capacity, shown as headroom rather than kernel flat growth.' % (
            arena_start, arena_top - 1, arena_bytes // 256),
        'Kernel high ZP $%02X-$%02X is protected by check-banked-kernel-abi.py; Bank-59 ZP uses $%02X-$%02X (%d B) with %d B usable below $%02X.' % (
            KERNEL_ZP_START, KERNEL_ZP_END - 1, b59_zp['addr'],
            b59_zp['addr'] + b59_zp_res - 1, b59_zp_res, b59_zp_headroom,
            KERNEL_ZP_START),
    ]
    return profile


def build_legacy_profile(root):
    maux = 'third_party/src/maux-patched'
    rels = [
        maux + '/build/MAUXPLAY.SYSTEM',
        maux + '/build/MAUXPLAY_KSEG',
        maux + '/build/MAUXPLAY_CSEG',
        maux + '/build/MAUXPLAY_LSEG',
        maux + '/build/MAUXPLAY.SYSTEM_Output.txt',
        maux + '/build/play.po',
        'os/maux/vfs/b59-patches/bank59_vfs.sha256',
        'build/maux-vfs/vfsmaux.map',
        'build/maux-vfs/vfsmaux.lst',
        'build/maux-vfs/VRES',
        'build/maux-vfs/VBOOT',
    ]
    artifacts = collections.OrderedDict()
    blobs = {}
    problems = []
    for rel in rels:
        data = load_file(root, rel, artifacts, problems)
        if data is not None:
            blobs[rel] = data
    if problems:
        raise LedgerError(problems)

    listing_rel = maux + '/build/MAUXPLAY.SYSTEM_Output.txt'
    rows, syms = read_listing(root / listing_rel)
    check_symbols(syms, (
        'PT_HOLD', 'KSEG_LOW', 'KSEG_ORG', 'KSEG_END', 'CSEG_ORG', 'CSEG_END',
        'LSEG_ORG', 'LSEG_END', 'P1_VFS_BASE', 'P1_VFS_END', 'VFS_BOUNCE',
        'VFS_BNC_END', 'KBSS', 'IPCELL_RW'), 'legacy')
    segs, _ = analyze_segments(rows, syms, 'legacy')
    problems = []
    vfs_sha_rel = 'os/maux/vfs/b59-patches/bank59_vfs.sha256'
    vfs_sha = blobs[vfs_sha_rel].decode('ascii', 'replace').strip()
    if not re.fullmatch(r'[0-9a-f]{64}', vfs_sha):
        problems.append('legacy: %s does not contain a 64-hex sha256' % vfs_sha_rel)

    system = blobs[maux + '/build/MAUXPLAY.SYSTEM']
    kseg_file = blobs[maux + '/build/MAUXPLAY_KSEG']
    cseg_file = blobs[maux + '/build/MAUXPLAY_CSEG']
    lseg_file = blobs[maux + '/build/MAUXPLAY_LSEG']
    kseg_window = 12 * 256
    lseg_window = 8 * 256
    cseg_window = CSEG_MAX_WINDOW
    if segs['flat']['payload'] != len(system):
        problems.append('legacy: flat listing %d != MAUXPLAY.SYSTEM %d'
                        % (segs['flat']['payload'], len(system)))
    elif system != segs['flat']['emitted']:
        at = next(i for i in range(len(system)) if system[i] != segs['flat']['emitted'][i])
        problems.append('legacy: flat listing differs from MAUXPLAY.SYSTEM at %d' % at)
    validate_segment_file(dict(segs['kseg'], file='MAUXPLAY_KSEG'), 'legacy', kseg_file, kseg_window, problems)
    validate_segment_file(dict(segs['cseg'], file='MAUXPLAY_CSEG'), 'legacy', cseg_file, cseg_window, problems)
    validate_segment_file(dict(segs['lseg'], file='MAUXPLAY_LSEG'), 'legacy', lseg_file, lseg_window, problems)
    if len(kseg_file) != ceil256(segs['kseg']['payload']):
        problems.append('legacy: MAUXPLAY_KSEG is %d B, expected ceil256(%d)=%d'
                        % (len(kseg_file), segs['kseg']['payload'],
                           ceil256(segs['kseg']['payload'])))
    if len(cseg_file) != ceil256(segs['cseg']['payload']):
        problems.append('legacy: MAUXPLAY_CSEG is %d B, expected ceil256(%d)=%d'
                        % (len(cseg_file), segs['cseg']['payload'],
                           ceil256(segs['cseg']['payload'])))
    if len(lseg_file) != ceil256(segs['lseg']['payload']):
        problems.append('legacy: MAUXPLAY_LSEG is %d B, expected ceil256(%d)=%d'
                        % (len(lseg_file), segs['lseg']['payload'],
                           ceil256(segs['lseg']['payload'])))
    play_po = blobs[maux + '/build/play.po']
    try:
        play_system = prodos_read_file(play_po, '/MAUX.SYSTEM')
    except ValueError as exc:
        problems.append('legacy: play.po /MAUX.SYSTEM extraction failed: %s' % exc)
    else:
        if play_system != system:
            problems.append('legacy: play.po /MAUX.SYSTEM (%d B) differs from MAUXPLAY.SYSTEM (%d B)'
                            % (len(play_system), len(system)))

    # Hosted VFS glue map / files.
    vfsmap = parse_ca65_map(
        blobs['build/maux-vfs/vfsmaux.map'].decode('ascii', 'replace'),
        'vfsmaux.map')
    vres_names = ('VHDR', 'CODE', 'DATA')
    vboot_names = ('VBOOT', 'SPBOOT', 'VFSBOOT')
    for n in vres_names + vboot_names:
        if n not in vfsmap:
            problems.append('vfsmaux.map: missing segment %s' % n)
    vres_file = blobs['build/maux-vfs/VRES']
    vboot_file = blobs['build/maux-vfs/VBOOT']
    vres_resident = sum(vfsmap[n]['size'] for n in vres_names if n in vfsmap)
    vboot_resident = sum(vfsmap[n]['size'] for n in vboot_names if n in vfsmap)
    if len(vres_file) != 768:
        problems.append('legacy: VRES is %d B, expected 768' % len(vres_file))
    if len(vboot_file) != 512:
        problems.append('legacy: VBOOT is %d B, expected 512' % len(vboot_file))
    if any(vres_file[vres_resident:]):
        problems.append('legacy: VRES has nonzero bytes after resident %d' % vres_resident)
    if any(vboot_file[vboot_resident:]):
        problems.append('legacy: VBOOT has nonzero bytes after resident %d' % vboot_resident)
    vres_break = {
        'code': sum(vfsmap[n]['size'] for n in ('VHDR', 'CODE') if n in vfsmap),
        'data': vfsmap['DATA']['size'] if 'DATA' in vfsmap else 0,
        'storage': 0,
    }
    vboot_break = {'code': vboot_resident, 'data': 0, 'storage': 0}
    lst_text = blobs['build/maux-vfs/vfsmaux.lst'].decode('ascii', 'replace')
    m_p1 = P1_LEN_RE.search(lst_text)
    if not m_p1:
        problems.append('vfsmaux.lst: P1_LEN not found')
        p1_len = 0
    else:
        p1_len = int(m_p1.group(1))
    page1_window = syms['P1_VFS_END'] - syms['P1_VFS_BASE']
    if not (PAGE1_VECTOR_BYTES <= p1_len <= page1_window):
        problems.append('legacy: P1_LEN=%d outside %d..%d page-1 window'
                        % (p1_len, PAGE1_VECTOR_BYTES, page1_window))
    bounce_window = syms['VFS_BNC_END'] - syms['VFS_BOUNCE']
    vres_window = 768
    if bounce_window != 512:
        problems.append('legacy: VFS bounce reservation %d != 512' % bounce_window)

    if problems:
        raise LedgerError(problems)

    # Runtime ref analysis: all legacy segments are resident (CSEG is loaded on
    # first SYS_CUTOVER and later executes from LC common).
    refs = set()
    for s in ('flat', 'kseg', 'cseg', 'lseg'):
        refs |= emit_runtime_refs(segs[s]['rows'])
    kseg_tail = syms['KSEG_ORG'] + kseg_window - 1
    ipcell_rw = syms.get('IPCELL_RW')
    legacy_tail_protected = (ipcell_rw == kseg_tail and (ipcell_rw in refs or kseg_tail in refs))

    regions = []
    flat_window = syms['PT_HOLD'] - FLAT_ORG
    flat_payload = segs['flat']['payload']
    flat_headroom = flat_window - flat_payload
    flat_break = dict(segs['flat']['breakdown']); flat_break.pop('pad', None)
    regions.append(region(
        'flat $2000..PT_HOLD', start=FLAT_ORG, end=segs['flat']['end'],
        window_start=FLAT_ORG, window_end=syms['PT_HOLD'],
        resident_bytes=sum(flat_break.values()), resident_breakdown=flat_break,
        padding_bytes=segs['flat']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['flat']['internal_pad'],
                           'pads': segs['flat']['pads']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=flat_headroom, floor_bytes=0,
        note='legacy ProDOS play.po flat kernel; ends $%04X, PT_HOLD $%04X, %d B free (no enforced floor; critical tight); %d B internal listing pad is fixed alignment and not reclaimable; no dead-code/ProDOS-only bytes claimed reclaimable by this ledger' % (
            segs['flat']['end'], syms['PT_HOLD'], flat_headroom,
            segs['flat']['internal_pad']),
        extra={'artifact': maux + '/build/MAUXPLAY.SYSTEM'}))

    cseg_payload = segs['cseg']['payload']
    cseg_break = dict(segs['cseg']['breakdown']); cseg_break.pop('pad', None)
    cseg_headroom = cseg_window - cseg_payload
    cseg_end = syms['CSEG_ORG'] + cseg_window
    regions.append(region(
        'CSEG', start=syms['CSEG_ORG'], end=syms['CSEG_ORG'] + cseg_payload,
        window_start=syms['CSEG_ORG'], window_end=cseg_end,
        window_bytes=cseg_window,
        resident_bytes=sum(cseg_break.values()), resident_breakdown=cseg_break,
        padding_bytes=segs['cseg']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['cseg']['internal_pad']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=cseg_headroom, floor_bytes=0,
        note='LC common cutover segment $%04X-$%04X cap (CSEG_MAXPG=%d pages, %d B); %d B linked; lazy allocation on first SYS_CUTOVER, resident only after cutover and not at boot; %d B expansion room below $%04X; code must obey CSEG common rules and cannot run pre-cutover' % (
            syms['CSEG_ORG'], cseg_end - 1, cseg_window // 256, cseg_window,
            cseg_payload, cseg_headroom, cseg_end),
        extra={'artifact': maux + '/build/MAUXPLAY_CSEG',
               'loaded': 'lazy on first SYS_CUTOVER',
               'resident_scope': 'after first SYS_CUTOVER, not at boot',
               'cseg_max_pages': cseg_window // 256}))

    kseg_payload = segs['kseg']['payload']
    kseg_break = dict(segs['kseg']['breakdown']); kseg_break.pop('pad', None)
    kseg_runtime = 1 if legacy_tail_protected else 0
    kseg_headroom = kseg_window - kseg_payload - kseg_runtime
    regions.append(region(
        'KSEG', start=syms['KSEG_ORG'], end=syms['KSEG_ORG'] + kseg_payload,
        window_start=syms['KSEG_ORG'], window_end=syms['CSEG_ORG'],
        resident_bytes=sum(kseg_break.values()), resident_breakdown=kseg_break,
        padding_bytes=segs['kseg']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['kseg']['internal_pad']},
        runtime_reserved_bytes=kseg_runtime, reclaimable_bytes=0,
        protected_headroom_bytes=kseg_headroom, floor_bytes=0,
        note=('LC bank 2 fixed %d-page window $%04X-$%04X; file %d B; tail byte $%04X is runtime IPCELL_RW snapshot cell referenced by resident CSEG cutseg code, so protected headroom is %d B despite the %d B file slot fill' % (
            kseg_window // 256, syms['KSEG_ORG'], syms['CSEG_ORG'] - 1,
            len(kseg_file), kseg_tail, kseg_headroom,
            kseg_window - kseg_payload)) if legacy_tail_protected else
        ('LC bank 2 fixed %d-page window $%04X-$%04X; file %d B; %d B protected headroom' % (
            kseg_window // 256, syms['KSEG_ORG'], syms['CSEG_ORG'] - 1,
            len(kseg_file), kseg_headroom)),
        extra={'artifact': maux + '/build/MAUXPLAY_KSEG'}))

    lseg_payload = segs['lseg']['payload']
    lseg_break = dict(segs['lseg']['breakdown']); lseg_break.pop('pad', None)
    lseg_headroom = lseg_window - lseg_payload
    regions.append(region(
        'LSEG', start=syms['LSEG_ORG'], end=syms['LSEG_ORG'] + lseg_payload,
        window_start=syms['LSEG_ORG'], window_end=syms['LSEG_ORG'] + lseg_window,
        resident_bytes=sum(lseg_break.values()), resident_breakdown=lseg_break,
        padding_bytes=segs['lseg']['internal_pad'],
        padding_breakdown={'internal_listing_pad': segs['lseg']['internal_pad']},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=lseg_headroom, floor_bytes=0,
        note='main low RAM $%04X-$%04X (%d-page LSEG_MAXPG); %d B protected headroom; hosted split has no LSEG2' % (
            syms['LSEG_ORG'], syms['LSEG_ORG'] + lseg_window - 1,
            lseg_window // 256, lseg_headroom),
        extra={'artifact': maux + '/build/MAUXPLAY_LSEG'}))

    regions.append(absent_region(
        'LSEG2',
        'absent: hosted third_party/src/maux-patched/scripts/split_kseg.py has no LSEG2 segment; LSEG2 is direct-boot-only LC bank 2 low window'))
    regions.append(absent_region(
        'COPYIN_LC',
        'absent: legacy hosted kernel uses page-1 COPYIN_ENTRY $0100; LC common $%04X+ belongs to CSEG/ProDOS until cutover' % syms['CSEG_ORG']))
    regions.append(absent_region(
        'COPYIN bulk I/O',
        'absent: direct LC common $E100 bulk-copy page is not used by the hosted legacy play image'))
    regions.append(absent_region(
        'LC Driver Arena $E200-$FEFF',
        'absent: direct-only micro-driver loader arena; hosted legacy play.po uses ProDOS MLI/VFS and has no resident driver arena'))
    regions.append(absent_region(
        'Bank 59 b59.bin',
        'absent: legacy play.po tree has no b59.bin/b59.map; hosted VFS Bank-59 image is externally pinned (%s = %s) and uses its own external bank59.ld page/stack layout, not rebuilt here' % (
            vfs_sha_rel, vfs_sha)))
    regions.append(absent_region(
        'Bank 58 tmpfs',
        'absent: tmpfs backend is direct-boot-only (--tmpfs); hosted legacy play.po has no b58.bin/tmpfs bank'))
    regions.append(absent_region(
        'direct.res',
        'absent: hosted legacy has no direct.res artifact; its VFS resident glue is VRES built under build/maux-vfs (see VFS Main-RAM reservations)'))
    regions.append(absent_region(
        'direct.init',
        'absent: ProDOS boots the hosted legacy play.po image; there is no direct-boot __init segment'))
    regions.append(absent_region(
        'LC bank 1 island',
        'absent: LC bank 1 relocated island is direct-boot-only; hosted legacy uses KSEG/LSEG/CSEG'))

    page1 = region(
        'Page-1 VFS window $0140-$017F', start=PAGE1_VFS_BASE, end=PAGE1_VFS_END,
        window_start=PAGE1_VFS_BASE, window_end=PAGE1_VFS_END,
        resident_bytes=p1_len,
        resident_breakdown={'code': p1_len - 8, 'data': 8, 'storage': 0},
        padding_bytes=page1_window - p1_len,
        padding_breakdown={'reserved_window_spare': page1_window - p1_len},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='%d B vector table $%04X-$%04X + %d B page-1 template $%04X-$%04X (P1_LEN=%d total including vector table per vfsp1.inc); %d B $%04X-$%04X spare inside reserved window; kernel stack floor $%04X' % (
            PAGE1_VECTOR_BYTES, PAGE1_VFS_BASE,
            PAGE1_VFS_BASE + PAGE1_VECTOR_BYTES - 1,
            p1_len - PAGE1_VECTOR_BYTES,
            PAGE1_VFS_BASE + PAGE1_VECTOR_BYTES, PAGE1_VFS_BASE + p1_len - 1,
            p1_len, page1_window - p1_len,
            PAGE1_VFS_BASE + p1_len, PAGE1_VFS_END - 1, PAGE1_VFS_END))
    bounce = region(
        'VFS bounce/boot window $0800-$09FF', start=BOUNCE_START, end=BOUNCE_END,
        window_start=BOUNCE_START, window_end=BOUNCE_END,
        resident_bytes=0, resident_breakdown=empty_breakdown(),
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=bounce_window, reclaimable_bytes=0,
        protected_headroom_bytes=0, floor_bytes=0,
        note='VBOOT boot-only image (VBOOT %d + SPBOOT %d + VFSBOOT %d = %d B, $%04X-$%04X); after boot the window is the %d B SmartPort bounce buffer. Boot-only bytes are counted as runtime-reserved bounce window, not resident runtime, matching the direct profile; %d B image spare stays inside the reserved window' % (
            vfsmap['VBOOT']['size'], vfsmap['SPBOOT']['size'], vfsmap['VFSBOOT']['size'],
            vboot_resident, BOUNCE_START, BOUNCE_START + vboot_resident - 1,
            bounce_window, bounce_window - vboot_resident),
        extra={'boot_only': True, 'boot_image_bytes': vboot_resident,
               'resident_runtime_bytes': 0})
    vres = region(
        'VFS resident glue VRES $1000-$12FF', start=VRES_START,
        end=VRES_START + vres_resident,
        window_start=VRES_START, window_end=VRES_END,
        resident_bytes=vres_resident, resident_breakdown=vres_break,
        padding_bytes=0, padding_breakdown={},
        runtime_reserved_bytes=0, reclaimable_bytes=0,
        protected_headroom_bytes=vres_window - vres_resident, floor_bytes=0,
        note='resident VFS glue VHDR %d + CODE %d + DATA %d = %d B; %d B free below $%04X (last byte $%04X)' % (
            vfsmap['VHDR']['size'], vfsmap['CODE']['size'], vfsmap['DATA']['size'],
            vres_resident, vres_window - vres_resident, VRES_END,
            VRES_START + vres_resident - 1))
    vfs_window = page1_window + bounce_window + vres_window
    vfs_resident = p1_len + vres_resident
    vfs_padding = page1_window - p1_len
    vfs_runtime = bounce_window
    vfs_headroom = vres_window - vres_resident
    regions.append(region(
        'VFS Main-RAM reservations', start=PAGE1_VFS_BASE, end=VRES_END,
        window_start=PAGE1_VFS_BASE, window_end=VRES_END,
        window_bytes=vfs_window, resident_bytes=vfs_resident,
        resident_breakdown={'code': (p1_len - PAGE1_VECTOR_BYTES) + vres_break['code'],
                            'data': PAGE1_VECTOR_BYTES + vres_break['data'], 'storage': 0},
        padding_bytes=vfs_padding,
        padding_breakdown={'page1_spare': vfs_padding},
        runtime_reserved_bytes=vfs_runtime, reclaimable_bytes=0,
        protected_headroom_bytes=vfs_headroom, floor_bytes=0,
        note='aggregate of page-1 $%04X-$%04X (%d B + %d B spare), boot-only VBOOT window $%04X-$%04X (%d B image counted as %d B runtime-reserved bounce window), and resident VRES $%04X-$%04X (%d B + %d B free); boot-only bytes follow the same runtime-reserved rule as direct' % (
            PAGE1_VFS_BASE, PAGE1_VFS_END - 1, p1_len, page1_window - p1_len,
            BOUNCE_START, BOUNCE_END - 1, vboot_resident, bounce_window,
            VRES_START, VRES_END - 1, vres_resident,
            vres_window - vres_resident),
        extra={'details': [page1, bounce, vres]}))

    profile = collections.OrderedDict()
    profile['name'] = 'Legacy ProDOS play.po'
    profile['variant'] = 'legacy ProDOS play.po (hosted VFS glue)'
    profile['build_root'] = maux
    profile['artifacts'] = artifacts
    profile['regions'] = regions
    profile['checks'] = {
        'hosted_vfs_map': {'path': 'build/maux-vfs/vfsmaux.map',
                           'vres_start': VRES_START,
                           'vres_end': VRES_END,
                           'vres_resident': vres_resident,
                           'vbo_resident': vboot_resident},
        'play_po': {'path': maux + '/build/play.po',
                    'bytes': len(blobs[maux + '/build/play.po']),
                    'sha256': artifacts[maux + '/build/play.po']['sha256']},
    }
    profile['notes'] = [
        'Variant: legacy ProDOS play.po (hosted VFS glue); it does not use direct-only LSEG2/COPYIN_LC/driver arena/Bank 58 tmpfs.',
        'Legacy flat has %d B free below PT_HOLD $%04X and no enforced headroom floor; check-kernel-budget.py is the only end-bound gate.' % (
            flat_headroom, syms['PT_HOLD']),
        ('Legacy KSEG is full: the trailing file byte $%04X is the runtime IPCELL_RW snapshot cell referenced by resident CSEG cutseg code, so it has %d B protected headroom.' % (
            kseg_tail, kseg_headroom)) if legacy_tail_protected else
        ('Legacy KSEG has %d B protected headroom.' % kseg_headroom),
        'Legacy CSEG has %d B expansion room to $%04X (%d-page cap) but is lazy-loaded on first SYS_CUTOVER: its %d B are resident only after cutover, not at boot; code moved there must obey CSEG common rules and cannot be called pre-cutover.' % (
            cseg_headroom, cseg_end, cseg_window // 256, cseg_payload),
        'Legacy absent rows are deliberate: direct-boot-only regions (CSEG staging artifact aside, LSEG2, COPYIN_LC, driver arena, direct.res/init, Bank 1 island, Bank 58 tmpfs) and the externally pinned hosted VFS Bank-59 image are not built from third_party/src/maux-patched.',
        'Legacy page-1 P1_LEN includes the vector table (vfsp1.inc: "vector table + code"); the direct profile counts template code plus the %d B vector table separately. Both profiles count boot-only/transient bounce-window bytes as runtime-reserved, not resident runtime.' % PAGE1_VECTOR_BYTES,
        'play.po bytes/hash are recorded as the legacy release image; its /MAUX.SYSTEM member is extracted and compared byte-for-byte with build/MAUXPLAY.SYSTEM, and flat/segments are attributed from that system file and its listing.',
    ]
    return profile


def validate_profile(profile, problems):
    names = [r['region'] for r in profile['regions']]
    for need in REQUIRED_REGIONS:
        if need not in names:
            problems.append('%s: missing required region %r' % (profile['name'], need))
    for r in profile['regions']:
        for k in ('window_bytes', 'resident_bytes', 'padding_bytes',
                  'runtime_reserved_bytes', 'reclaimable_bytes',
                  'protected_headroom_bytes', 'floor_bytes'):
            if r[k] < 0:
                problems.append('%s/%s: negative %s' % (profile['name'], r['region'], k))
        if r['status'] == 'absent':
            continue
        # resident_breakdown must sum to resident_bytes.
        bsum = sum(r['resident_breakdown'].values())
        if bsum != r['resident_bytes']:
            problems.append('%s/%s: resident breakdown %d != resident_bytes %d'
                            % (profile['name'], r['region'], bsum, r['resident_bytes']))
        conserved = (r['resident_bytes'] + r['padding_bytes'] +
                     r['runtime_reserved_bytes'] + r['reclaimable_bytes'] +
                     r['protected_headroom_bytes'])
        if conserved != r['window_bytes']:
            problems.append('%s/%s: conservation %d != window_bytes %d'
                            % (profile['name'], r['region'], conserved,
                               r['window_bytes']))
        if r['floor_bytes'] and r['protected_headroom_bytes'] < r['floor_bytes']:
            problems.append('%s/%s: floor violation: protected headroom %d B < floor %d B'
                            % (profile['name'], r['region'],
                               r['protected_headroom_bytes'], r['floor_bytes']))
        if (r['start'] is not None and r['end'] is not None
                and r['end'] < r['start']):
            problems.append('%s/%s: end < start' % (profile['name'], r['region']))
        if (r['window_start'] is not None and r['window_end'] is not None
                and r['start'] is not None and r['end'] is not None
                and r['status'] != 'artifact_only'):
            if r['start'] < r['window_start'] or r['end'] > r['window_end']:
                problems.append('%s/%s: payload $%04X-$%04X outside window $%04X-$%04X'
                                % (profile['name'], r['region'], r['start'],
                                   r['end'], r['window_start'], r['window_end']))


def build_ledger(root):
    root = pathlib.Path(root).resolve()
    problems = []
    profiles = collections.OrderedDict()
    for key, fn in (('direct_boot', build_direct_profile),
                    ('legacy_prodos', build_legacy_profile)):
        try:
            profiles[key] = fn(root)
        except LedgerError as exc:
            problems.extend(exc.problems)
        except OSError as exc:
            problems.append('%s: %s' % (key, exc))
    if problems:
        raise LedgerError(problems)
    for p in profiles.values():
        validate_profile(p, problems)
    if problems:
        raise LedgerError(problems)
    ledger = collections.OrderedDict()
    ledger['schema'] = SCHEMA
    ledger['description'] = ('Machine-derived memory ledger for direct-boot Wozix vs '
                             'legacy ProDOS play.po; '
                             'resident/padding/runtime-reserved/reclaimable/headroom '
                             'are separate fields. End addresses are exclusive; '
                             'headroom is protected free bytes below the ceiling/floor.')
    ledger['profiles'] = profiles
    return ledger


def fmt_range(r):
    if r['status'] == 'absent' or r['start'] is None:
        return '-'
    return '$%04X..$%04X' % (r['start'], r['end'])


def render_markdown(ledger):
    lines = []
    lines.append('# Kernel Memory Ledger (machine-derived)')
    lines.append('')
    lines.append('Schema `%s`. End addresses are exclusive. '
                 'Resident = code+data+storage; Padding = fixed alignment/slot fill; '
                 'Runtime-reserved = fixed ABI/scratch bytes carved from headroom; '
                 'Reclaimable = proven unused host/build/artifact bytes; '
                 'Protected headroom = hard free bytes below ceiling/floor.'
                 % ledger['schema'])
    lines.append('')
    for key in ('direct_boot', 'legacy_prodos'):
        p = ledger['profiles'][key]
        lines.append('## %s (`%s`)' % (p['name'], p['build_root']))
        lines.append('')
        if p.get('variant'):
            lines.append('Variant: %s' % p['variant'])
            lines.append('')
        lines.append('| Region | Range | Window | Resident (code/data/storage) | Padding | Runtime-reserved | Reclaimable | Protected headroom | Floor | Status |')
        lines.append('|---|---|---:|---|---:|---:|---:|---:|---:|---|')
        for r in p['regions']:
            b = r['resident_breakdown']
            rb = ('%d (%d/%d/%d)' % (r['resident_bytes'], b.get('code', 0),
                                     b.get('data', 0), b.get('storage', 0))
                  if r['status'] != 'absent' else '-')
            lines.append('| %s | %s | %d | %s | %d | %d | %d | %d | %d | %s |' % (
                r['region'], fmt_range(r), r['window_bytes'], rb,
                r['padding_bytes'], r['runtime_reserved_bytes'],
                r['reclaimable_bytes'], r['protected_headroom_bytes'],
                r['floor_bytes'], r['status']))
        lines.append('')
        lines.append('### Notes')
        lines.append('')
        for n in p['notes']:
            lines.append('- %s' % n)
        lines.append('')
        lines.append('### Source artifacts')
        lines.append('')
        lines.append('| Artifact | Bytes | SHA-256 |')
        lines.append('|---|---:|---|')
        for rel, meta in p['artifacts'].items():
            lines.append('| `%s` | %d | `%s` |' % (rel, meta['bytes'], meta['sha256']))
        lines.append('')
    return '\n'.join(lines)


def write_output(path, text):
    if path == '-':
        sys.stdout.write(text)
        if text and not text.endswith('\n'):
            sys.stdout.write('\n')
        return
    p = pathlib.Path(path)
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_text(text, encoding='utf-8')


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--root', default=str(TOOL_ROOT),
                    help='checkout root containing build/direct and third_party/src/maux-patched')
    ap.add_argument('--json', metavar='OUT', help='write JSON ledger to OUT (or - for stdout)')
    ap.add_argument('--markdown', metavar='OUT', help='write Markdown ledger to OUT (or - for stdout)')
    ap.add_argument('--self-test', action='store_true', help='run internal fixture unit tests')
    args = ap.parse_args(argv)
    if args.self_test:
        return self_test()
    try:
        ledger = build_ledger(args.root)
    except LedgerError as exc:
        for p in exc.problems:
            print('check-kernel-memory-ledger: FAIL: %s' % p, file=sys.stderr)
        print('check-kernel-memory-ledger: FAIL', file=sys.stderr)
        return 1
    json_text = json.dumps(ledger, indent=2, sort_keys=False) + '\n'
    md_text = render_markdown(ledger) + '\n'
    wrote = False
    if args.json:
        write_output(args.json, json_text)
        wrote = True
    if args.markdown:
        write_output(args.markdown, md_text)
        wrote = True
    if not wrote:
        sys.stdout.write(md_text)
    return 0


def self_test():
    """Build a synthetic checkout fixture and test the ledger + failure modes."""
    checks = 0

    def eq(got, want, label):
        nonlocal checks
        if got != want:
            raise AssertionError('%s: got %r, want %r' % (label, got, want))
        checks += 1

    def has(text, needle, label):
        nonlocal checks
        if needle not in text:
            raise AssertionError('%s: missing %r in %r' % (label, needle, text[:300]))
        checks += 1

    def put(root, rel, data):
        p = pathlib.Path(root) / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        if isinstance(data, str):
            data = data.encode('utf-8')
        p.write_bytes(data)

    def row(seq, ltype, size, addr, obj, src, path='playtest.s', line=None):
        if line is None:
            line = seq
        objhex = ' '.join('%02X' % b for b in obj)
        return '%5d | %2d %20s %4d | %-11s | 11 |         | %2d | 00/%04X : %s | %s' % (
            seq, 1, path, line, ltype, size, addr, objhex, src)

    def marker(seq, addr, label):
        return row(seq, 'Empty', 0, addr, b'', label)

    def dir_map(segs):
        out = ['Segment list:', 'Name                   Start     End    Size  Align']
        for name, start, end in segs:
            out.append('%-20s  %06X  %06X  %06X  00001' % (
                name, start, end, end - start + 1))
        return '\n'.join(out) + '\n'

    def lld_map(sections, stack='0xc000'):
        out = []
        for name, addr, size in sections:
            out.append('    %x    %x    %x     1 %s' % (addr, addr, size, name))
        out.append('    bc00    bc00        0     1 __stack = %s' % stack)
        return '\n'.join(out) + '\n'

    def build_a2k(records):
        hdr = bytearray(512)
        hdr[:4] = b'A2K1'
        hdr[4] = 3
        hdr[5] = len(records)
        payload = bytearray()
        for i, (kind, bank, addr, data) in enumerate(records):
            struct.pack_into('<BBHH', hdr, 16 + 8 * i, kind, bank, addr, len(data))
            payload.extend(data)
            pad = ((len(data) + 511) // 512) * 512 - len(data)
            payload.extend(b'\0' * pad)
        return bytes(hdr + payload)

    def driver(name, load, size, flags, dtype, init, entry):
        hdr = struct.pack('<4sBBBBHHHH8s', b'A2DV', 1, flags, dtype, 0,
                          load, size, init, entry,
                          name.encode('ascii').ljust(8, b'\0'))
        body = bytes((i * 7 + 3) & 0xFF for i in range(size - len(hdr)))
        return hdr + body

    flat_emit = bytes(range(10)) + b'\0\0\0'
    lmaux = 'third_party/src/maux-patched'

    def prodos_image(name, payload):
        img = bytearray(4 * 512)
        b2 = bytearray(512)
        struct.pack_into('<HH', b2, 0, 0, 0)
        b2[4] = 0xF0 | len('TEST')
        b2[5:9] = b'TEST'
        b2[4 + 0x1f] = 39
        b2[4 + 0x20] = 13
        off = 4 + 39
        e = b2[off:off + 39]
        e[0] = 0x10 | len(name)
        e[1:1 + len(name)] = name.encode('ascii')
        e[0x10] = 0x06
        struct.pack_into('<H', e, 0x11, 3)
        struct.pack_into('<H', e, 0x13, 1)
        eof = len(payload)
        e[0x15] = eof & 0xFF
        e[0x16] = (eof >> 8) & 0xFF
        e[0x17] = (eof >> 16) & 0xFF
        b2[off:off + 39] = e
        img[1024:1536] = b2
        struct.pack_into('<HH', img, 3 * 512, 2, 0)
        img[3 * 512:3 * 512 + len(payload)] = payload
        return bytes(img)

    def make_fixture(root, copyin_len=189):
        # Common fixture bytes.
        seg10 = bytes(range(10))
        p1code = bytes(range(56))
        copyin = bytes((0xA0 + i) & 0xFF for i in range(copyin_len))
        bulkio = bytes((i % 251) for i in range(255))
        copyin_page = copyin + b'\0' * (256 - len(copyin)) + bulkio + b'\0'
        eq(len(copyin_page), 512, 'fixture copyin.page size')

        # Fake check-lc-map.py with the real PASS shape.
        put(root, 'scripts/check-lc-map.py',
            'import sys\n'
            'print("check-lc-map: PASS  LSEG2 $D000-$D3FF | KSEG $D400-$DFFF | "'
            '"COPYIN_LC $E000 (192 B, page to $E1FF) | arena $E200-$FEFF (7424 B) | '
            'vectors $FF00-$FFFF")\n')

        # --- Direct-boot fixture ---
        dls = []
        seq = 1
        dls.append(row(seq, 'Code', 10, 0x2000, bytes(range(10)), '      lda #$00')); seq += 1
        dls.append(row(seq, 'Data', 3, 0x200A, b'\0\0\0', 'PADX    ds 3 ; align')); seq += 1
        dls.append(marker(seq, 0x200D, 'KSEG_LOW')); seq += 1
        dls.append(row(seq, 'Code', 10, 0xD400, seg10, '      lda #$00')); seq += 1
        dls.append(marker(seq, 0xD40A, 'CSEG_LOW')); seq += 1
        dls.append(row(seq, 'Code', 10, 0xE000, seg10,
                       '      lda #$00 ; IPCELL_RW $DFFF')); seq += 1
        dls.append(marker(seq, 0xE00A, 'LSEG_LOW')); seq += 1
        dls.append(row(seq, 'Code', 10, 0x1300, seg10, '      lda #$00')); seq += 1
        dls.append(marker(seq, 0x130A, 'LSEG2_LOW')); seq += 1
        dls.append(row(seq, 'Code', 10, 0xD000, seg10, '      lda #$00')); seq += 1
        dsyms = {
            'PT_HOLD': 0xA7E8, 'KSEG_LOW': 0x200D,
            'KSEG_ORG': 0xD400, 'KSEG_END': 0xD40A,
            'CSEG_ORG': 0xE000, 'CSEG_END': 0xE00A,
            'LSEG_ORG': 0x1300, 'LSEG_END': 0x130A,
            'LSEG2_ORG': 0xD000, 'LSEG2_END': 0xD00A,
            'LSEG2_LOW': 0x130A, 'COPYIN_LC': 0xE000,
            'P1_VFS_BASE': 0x0140, 'P1_VFS_END': 0x0180,
            'VFS_BOUNCE': 0x0800, 'VFS_BNC_END': 0x0A00,
            'KBSS': 0x0A00, 'IPCELL_RW': 0xDFFF,
        }
        dtext = '\n'.join(dls) + '\n' + '\n'.join(
            '%s = $%04X' % (k, v) for k, v in dsyms.items()) + '\n'
        put(root, 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt', dtext)
        put(root, 'build/direct/maux/build/MAUXPLAY.SYSTEM', flat_emit)
        put(root, 'build/direct/maux/build/MAUXPLAY_KSEG', seg10 + b'\0' * (3072 - 10))
        put(root, 'build/direct/maux/build/MAUXPLAY_CSEG', seg10 + b'\0' * (256 - 10))
        put(root, 'build/direct/maux/build/MAUXPLAY_LSEG', seg10 + b'\0' * (2048 - 10))
        put(root, 'build/direct/maux/build/MAUXPLAY_LSEG2', seg10 + b'\0' * (1024 - 10))
        put(root, 'build/direct/obj/direct.lbl', 'KSEG_LOW 200D\n')
        put(root, 'build/direct/obj/direct.map', dir_map([
            ('VHDR', 0x1000, 0x1005), ('CODE', 0x1006, 0x1009),
            ('DATA', 0x100A, 0x100B), ('SPBOOT', 0x7000, 0x7003),
            ('IHDR', 0xA800, 0xA803), ('ICODE', 0xA804, 0xA809),
            ('VFSBOOT', 0xA80A, 0xA80B), ('IDATA', 0xA80C, 0xA80D),
            ('IBSS', 0xB400, 0xB40F), ('IBUF', 0xB800, 0xB80F),
        ]))
        res_data = b'\x11' * 12 + b'\0' * (768 - 12)
        init_data = b'\x22' * 14 + b'\0' * (3072 - 14)
        put(root, 'build/direct/obj/direct.res', res_data)
        put(root, 'build/direct/obj/direct.init', init_data)
        put(root, 'build/direct/obj/copyin.lc', copyin)
        put(root, 'build/direct/obj/copyin.page', copyin_page)
        put(root, 'build/direct/obj/bulkio.lc', bulkio)
        put(root, 'build/direct/obj/p1code.bin', p1code)
        put(root, 'build/direct/obj/b59.map', lld_map([
            ('.bank59_entry', 0x200, 3), ('.bank59_p1tpl', 0x208, 56),
            ('.zp.data', 0xA0, 0), ('.zp.bss', 0xA0, 0x2A),
            ('.text', 0x240, 0x100), ('.rodata', 0x340, 0x20),
            ('.data', 0x360, 0), ('.bss', 0x360, 0x40),
            ('.noinit', 0x3A0, 8),
            ('.bank59_zpsave', 0xBCB0, 0x20), ('.bank59_mbox', 0xBCD0, 0x10),
        ]))
        b59data = bytearray(0x360 - 0x200)
        b59data[8:8 + 56] = p1code
        put(root, 'build/direct/obj/b59.bin', bytes(b59data))
        put(root, 'build/direct/obj/b58.map', lld_map([
            ('.entry', 0x200, 0x2C), ('.zp.data', 0x60, 0),
            ('.zp.bss', 0x60, 0), ('.text', 0x22C, 0x100),
            ('.rodata', 0x32C, 0x10), ('.data', 0x33C, 0x10),
            ('.bss', 0x34C, 0x40), ('.noinit', 0x38C, 8),
        ]))
        put(root, 'build/direct/obj/b58.bin', bytes(0x394 - 0x200))
        put(root, 'os/maux/direct/tmpfs/pages.inc',
            'static const uint8_t link[0xbc] = {0};\n')
        put(root, 'build/direct/obj/bank1.map', dir_map([
            ('VEC', 0xD000, 0xD005), ('CODE', 0xD006, 0xD00F),
        ]))
        put(root, 'build/direct/obj/bank1.bin', b'\x33' * 16)
        a2k = build_a2k([
            (0, 0, 0x2000, flat_emit),
            (0, 0, 0x1300, (seg10 + b'\0' * (2048 - 10)) + (seg10 + b'\0' * (1024 - 10))),
            (0, 0, 0x1000, res_data),
            (0, 0, 0xA800, init_data),
            (0, 0, 0xB400, seg10 + b'\0' * (3072 - 10)),
            (0, 0, 0x0A00, copyin_page),
            (1, 1, 0x0200, bytes(b59data)),
            (2, 0, 0xD000, b'\x33' * 16),
            (1, 2, 0x0200, bytes(0x394 - 0x200)),
        ])
        put(root, 'build/direct/obj/maux.a2k', a2k)
        put(root, 'build/direct/drv/cogs.drv',
            driver('cogs', 0xE200, 40, 1, 0, 0xE218, 0xE21C))
        put(root, 'build/direct/drv/rtc.drv',
            driver('rtc', 0xE200, 32, 0, 1, 0xE218, 0))

        # --- Legacy ProDOS fixture ---
        lls = []
        seq = 1
        lls.append(row(seq, 'Code', 10, 0x2000, bytes(range(10)), '      lda #$00')); seq += 1
        lls.append(row(seq, 'Data', 3, 0x200A, b'\0\0\0', 'PADX    ds 3 ; align')); seq += 1
        lls.append(marker(seq, 0x200D, 'KSEG_LOW')); seq += 1
        kseg_legacy = b'\xEA' * 3071
        lls.append(row(seq, 'Code', 3071, 0xD400, kseg_legacy, '      lda #$00')); seq += 1
        lls.append(marker(seq, 0xDFFF, 'CSEG_LOW')); seq += 1
        lls.append(row(seq, 'Code', 10, 0xE000, seg10,
                       '      lda $DFFF')); seq += 1
        lls.append(marker(seq, 0xE00A, 'LSEG_LOW')); seq += 1
        lls.append(row(seq, 'Code', 10, 0x1300, seg10, '      lda #$00')); seq += 1
        lsyms = {
            'PT_HOLD': 0x200E, 'KSEG_LOW': 0x200D,
            'KSEG_ORG': 0xD400, 'KSEG_END': 0xDFFF,
            'CSEG_ORG': 0xE000, 'CSEG_END': 0xE00A,
            'LSEG_ORG': 0x1300, 'LSEG_END': 0x130A,
            'P1_VFS_BASE': 0x0140, 'P1_VFS_END': 0x0180,
            'VFS_BOUNCE': 0x0800, 'VFS_BNC_END': 0x0A00,
            'KBSS': 0x0A00, 'IPCELL_RW': 0xDFFF,
        }
        ltext = '\n'.join(lls) + '\n' + '\n'.join(
            '%s = $%04X' % (k, v) for k, v in lsyms.items()) + '\n'
        put(root, lmaux + '/build/MAUXPLAY.SYSTEM_Output.txt', ltext)
        put(root, lmaux + '/build/MAUXPLAY.SYSTEM', flat_emit)
        put(root, lmaux + '/build/MAUXPLAY_KSEG', kseg_legacy + b'\0')
        put(root, lmaux + '/build/MAUXPLAY_CSEG', seg10 + b'\0' * (256 - 10))
        put(root, lmaux + '/build/MAUXPLAY_LSEG', seg10 + b'\0' * (256 - 10))
        put(root, 'os/maux/vfs/b59-patches/bank59_vfs.sha256', ('ab' * 32) + '\n')
        put(root, lmaux + '/build/play.po', prodos_image('MAUX.SYSTEM', flat_emit))
        put(root, 'build/maux-vfs/vfsmaux.map', dir_map([
            ('VBOOT', 0x800, 0x809), ('SPBOOT', 0x80A, 0x813),
            ('VFSBOOT', 0x814, 0x823), ('VHDR', 0x1000, 0x100F),
            ('CODE', 0x1010, 0x102F), ('DATA', 0x1030, 0x1037),
        ]))
        put(root, 'build/maux-vfs/vfsmaux.lst', 'P1_LEN = 56\n')
        put(root, 'build/maux-vfs/VBOOT', b'\x44' * 36 + b'\0' * (512 - 36))
        put(root, 'build/maux-vfs/VRES', b'\x55' * 56 + b'\0' * (768 - 56))

    root = pathlib.Path(tempfile.mkdtemp(prefix='a2-kmemledger-selftest-'))
    try:
        make_fixture(root)
        ledger = build_ledger(root)
        eq(ledger['schema'], SCHEMA, 'schema')
        d = ledger['profiles']['direct_boot']
        l = ledger['profiles']['legacy_prodos']
        dr = {r['region']: r for r in d['regions']}
        lr = {r['region']: r for r in l['regions']}
        for need in REQUIRED_REGIONS:
            has(list(dr), need, 'direct required region')
            has(list(lr), need, 'legacy required region')

        # Direct fixture arithmetic.
        eq(dr['flat $2000..PT_HOLD']['resident_bytes'], 10, 'direct flat resident')
        eq(dr['flat $2000..PT_HOLD']['padding_bytes'], 3, 'direct flat padding')
        eq(dr['flat $2000..PT_HOLD']['protected_headroom_bytes'],
           0xA7E8 - 0x2000 - 13, 'direct flat headroom')
        eq(dr['flat $2000..PT_HOLD']['floor_bytes'], 512, 'direct flat floor')
        eq(dr['flat $2000..PT_HOLD']['padding_breakdown']['pads'][0]['label'],
           'PADX', 'direct pad label')
        eq(dr['KSEG']['resident_bytes'], 10, 'direct kseg resident')
        eq(dr['KSEG']['protected_headroom_bytes'], 3062, 'direct kseg headroom')
        eq(dr['KSEG']['runtime_reserved_bytes'], 0, 'direct kseg runtime')
        eq(dr['LSEG']['protected_headroom_bytes'], 2038, 'direct lseg headroom')
        eq(dr['LSEG2']['protected_headroom_bytes'], 1014, 'direct lseg2 headroom')
        eq(dr['CSEG']['status'], 'artifact_only', 'direct cseg status')
        eq(dr['CSEG']['resident_bytes'], 0, 'direct cseg resident')
        eq(dr['CSEG']['reclaimable_bytes'], 256, 'direct cseg reclaimable')
        eq(d['variant'], 'direct-minix --tmpfs card', 'direct variant')
        eq(l['variant'], 'legacy ProDOS play.po (hosted VFS glue)', 'legacy variant')
        eq(dr['COPYIN_LC']['resident_bytes'], 189, 'direct copyin resident')
        eq(dr['COPYIN_LC']['padding_bytes'], 3, 'direct copyin padding')
        eq(dr['COPYIN_LC']['runtime_reserved_bytes'], 64, 'direct copyin socket')
        has(dr['COPYIN_LC']['note'], '3 B tail zero', 'direct copyin note')
        b59_details = {r['region']: r for r in dr['Bank 59 b59.bin']['details']}
        has(b59_details['Bank 59 fixed ABI page']['note'], '$BCB0-$BCDF',
            'b59 fixed note')
        has(b59_details['Bank 59 fixed ABI page']['note'],
            '.bank59_zpsave 32 B @$BCB0', 'b59 fixed zpsave')
        has(b59_details['Bank 59 soft stack']['note'],
            'fixed 800 B C software stack $BCE0-$BFFF ($__stack=$C000)',
            'b59 stack from map')
        has(dr['VFS Main-RAM reservations']['note'], 'not additive',
            'vfs note no unverified reference claim')
        eq(dr['LC Driver Arena $E200-$FEFF']['resident_bytes'], 40,
           'direct driver resident')
        eq(dr['LC Driver Arena $E200-$FEFF']['padding_bytes'], 216,
           'direct driver pad')
        eq(dr['LC Driver Arena $E200-$FEFF']['protected_headroom_bytes'], 7168,
           'direct driver headroom')
        eq(dr['Bank 59 b59.bin']['resident_bytes'], 419, 'b59 resident')
        eq(dr['Bank 59 b59.bin']['padding_bytes'], 5, 'b59 pad')
        eq(dr['Bank 59 b59.bin']['protected_headroom_bytes'], 0xBCB0 - 0x3A8,
           'b59 headroom')
        eq(dr['Bank 58 tmpfs']['resident_bytes'], 404, 'b58 resident')
        eq(dr['Bank 58 tmpfs']['padding_bytes'], 0x6C, 'b58 alignment pad')
        eq(dr['Bank 58 tmpfs']['protected_headroom_bytes'], 0xBC00 - 0x400,
           'b58 pool headroom')
        eq(dr['direct.res']['resident_bytes'], 12, 'direct.res resident')
        eq(dr['direct.res']['protected_headroom_bytes'], 756, 'direct.res headroom')
        eq(dr['direct.init']['resident_bytes'], 14, 'direct.init resident')
        eq(dr['direct.init']['protected_headroom_bytes'], 3058, 'direct.init headroom')
        eq(dr['LC bank 1 island']['resident_bytes'], 16, 'bank1 resident')
        eq(dr['LC bank 1 island']['protected_headroom_bytes'], 4080, 'bank1 headroom')
        eq(dr['VFS Main-RAM reservations']['resident_bytes'], 76, 'direct vfs resident')
        eq(dr['VFS Main-RAM reservations']['runtime_reserved_bytes'], 512,
           'direct vfs runtime')
        eq(dr['VFS Main-RAM reservations']['protected_headroom_bytes'], 756,
           'direct vfs headroom')
        d_details = {r['region']: r
                     for r in dr['VFS Main-RAM reservations']['details']}
        l_details = {r['region']: r
                     for r in lr['VFS Main-RAM reservations']['details']}
        for label, prof in (('direct', d_details), ('legacy', l_details)):
            br = prof['VFS bounce/boot window $0800-$09FF']
            eq(br['resident_bytes'], 0, label + ' bounce resident')
            eq(br['runtime_reserved_bytes'], 512, label + ' bounce runtime')
            eq(br['protected_headroom_bytes'], 0, label + ' bounce headroom')
        has(d_details['Page-1 VFS window $0140-$017F']['note'],
            'counts template code P1_CODE_LEN=56 plus vector table separately',
            'direct page1 P1_LEN rule')
        has(l_details['Page-1 VFS window $0140-$017F']['note'],
            'P1_LEN=56 total including vector table', 'legacy page1 P1_LEN rule')
        eq(d['checks']['a2k1']['records'], 9, 'a2k record count')
        eq(d['checks']['a2k1']['cseg_staged'], False, 'cseg not staged')

        # Legacy fixture arithmetic.
        eq(lr['flat $2000..PT_HOLD']['resident_bytes'], 10, 'legacy flat resident')
        eq(lr['flat $2000..PT_HOLD']['padding_bytes'], 3, 'legacy flat padding')
        eq(lr['flat $2000..PT_HOLD']['protected_headroom_bytes'], 1,
           'legacy flat headroom')
        eq(lr['CSEG']['resident_bytes'], 10, 'legacy cseg resident')
        eq(lr['CSEG']['protected_headroom_bytes'], 7936 - 10,
           'legacy cseg headroom')
        eq(lr['KSEG']['resident_bytes'], 3071, 'legacy kseg resident')
        eq(lr['KSEG']['runtime_reserved_bytes'], 1, 'legacy kseg IPCELL_RW')
        eq(lr['KSEG']['protected_headroom_bytes'], 0, 'legacy kseg headroom')
        eq(lr['LSEG']['resident_bytes'], 10, 'legacy lseg resident')
        eq(lr['LSEG']['protected_headroom_bytes'], 2038, 'legacy lseg headroom')
        eq(lr['LSEG2']['status'], 'absent', 'legacy lseg2 absent')
        eq(lr['COPYIN_LC']['status'], 'absent', 'legacy copyin absent')
        eq(lr['LC Driver Arena $E200-$FEFF']['status'], 'absent',
           'legacy arena absent')
        eq(lr['Bank 59 b59.bin']['status'], 'absent', 'legacy b59 absent')
        has(lr['Bank 59 b59.bin']['note'], 'ab' * 32, 'legacy b59 hash from file')
        eq(lr['Bank 58 tmpfs']['status'], 'absent', 'legacy b58 absent')
        has(lr['CSEG']['note'], 'resident only after cutover', 'legacy cseg lazy note')
        eq(lr['direct.res']['status'], 'absent', 'legacy direct.res absent')
        eq(lr['direct.init']['status'], 'absent', 'legacy direct.init absent')
        eq(lr['LC bank 1 island']['status'], 'absent', 'legacy bank1 absent')
        eq(lr['VFS Main-RAM reservations']['resident_bytes'], 56 + 56,
           'legacy vfs resident')
        eq(lr['VFS Main-RAM reservations']['padding_bytes'], 8,
           'legacy vfs padding')
        eq(lr['VFS Main-RAM reservations']['runtime_reserved_bytes'], 512,
           'legacy vfs runtime')
        eq(lr['VFS Main-RAM reservations']['protected_headroom_bytes'],
           768 - 56, 'legacy vfs headroom')

        # CLI + deterministic output.
        tool = str(pathlib.Path(__file__).resolve())
        out1, out2 = root / 'out1.json', root / 'out2.json'
        md1, md2 = root / 'out1.md', root / 'out2.md'
        for out, md in ((out1, md1), (out2, md2)):
            cp = subprocess.run([sys.executable, '-I', '-B', tool,
                                 '--root', str(root), '--json', str(out),
                                 '--markdown', str(md)],
                                capture_output=True, text=True)
            eq(cp.returncode, 0, 'CLI rc')
        eq(out1.read_bytes(), out2.read_bytes(), 'deterministic JSON')
        eq(md1.read_bytes(), md2.read_bytes(), 'deterministic Markdown')
        parsed = json.loads(out1.read_text(encoding='utf-8'))
        eq(parsed['schema'], SCHEMA, 'CLI schema')
        md = md1.read_text(encoding='utf-8')
        has(md, 'Direct-Boot Wozix', 'markdown direct heading')
        has(md, 'Legacy ProDOS play.po', 'markdown legacy heading')
        has(md, 'Variant: direct-minix --tmpfs card', 'markdown direct variant')
        has(md, 'Variant: legacy ProDOS play.po (hosted VFS glue)', 'markdown legacy variant')
        if '0 kernel references' in md:
            raise AssertionError('markdown still contains unverified reference claim')
        checks += 1
        has(md, 'VFS Main-RAM reservations', 'markdown region')
        has(md, 'a2-kernel-memory-ledger-v1', 'markdown schema')

        # Failure-mode mutations. Each copies the fixture and expects a
        # specific fail-closed diagnostic.
        def expect_fail(label, mutate, needle):
            nonlocal checks
            tmp = pathlib.Path(tempfile.mkdtemp(prefix='a2-kmemledger-bad-'))
            try:
                dst = tmp / 'r'
                shutil.copytree(root, dst)
                mutate(dst)
                try:
                    build_ledger(dst)
                except LedgerError as exc:
                    if needle not in str(exc):
                        raise AssertionError('%s: expected %r, got %r'
                                             % (label, needle, str(exc)[:300]))
                    checks += 1
                    return
                raise AssertionError('%s: build_ledger unexpectedly passed' % label)
            finally:
                shutil.rmtree(tmp, ignore_errors=True)

        listing = 'build/direct/maux/build/MAUXPLAY.SYSTEM_Output.txt'

        def flush_floor(dst):
            p = dst / listing
            txt = p.read_text()
            txt = txt.replace('PT_HOLD = $A7E8', 'PT_HOLD = $2200')
            p.write_text(txt)
        expect_fail('floor violation', flush_floor, 'floor violation')

        def nonzero_pad(dst):
            p = dst / 'build/direct/maux/build/MAUXPLAY_KSEG'
            data = bytearray(p.read_bytes())
            data[200] = 1
            p.write_bytes(bytes(data))
        expect_fail('nonzero segment padding', nonzero_pad, 'nonzero bytes in padding')

        def missing_marker(dst):
            p = dst / listing
            lines = [ln for ln in p.read_text().splitlines()
                     if not (ln.rstrip().endswith('| KSEG_LOW'))]
            p.write_text('\n'.join(lines) + '\n')
        expect_fail('missing marker', missing_marker, 'missing segment marker')

        def conflict_symbol(dst):
            p = dst / listing
            p.write_text(p.read_text() + 'KSEG_LOW = $1234\n')
        expect_fail('conflicting symbol', conflict_symbol, 'conflicting symbol')

        def bad_lc(dst):
            (dst / 'scripts/check-lc-map.py').write_text('import sys\nprint("FAIL")\nsys.exit(2)\n')
        expect_fail('check-lc failure', bad_lc, 'check-lc-map.py failed')

        def missing_file(dst):
            (dst / 'build/direct/obj/copyin.lc').unlink()
        expect_fail('missing artifact', missing_file, 'missing required artifact')

        def wrong_a2k(dst):
            p = dst / 'build/direct/obj/maux.a2k'
            data = bytearray(p.read_bytes())
            # Flip bank byte of record 0 to 1.
            data[16 + 1] = 1
            p.write_bytes(bytes(data))
        expect_fail('a2k bank mismatch', wrong_a2k, 'maux.a2k record flat bank')

        def stale_play_po(dst):
            p = dst / (lmaux + '/build/play.po')
            p.write_bytes(prodos_image('MAUX.SYSTEM', flat_emit + b'\x00'))
        expect_fail('stale play.po member', stale_play_po, 'play.po /MAUX.SYSTEM')

        # Conservation check must reject an unbalanced row.
        bad_profile = json.loads(json.dumps(d))
        for r in bad_profile['regions']:
            if r['region'] == 'COPYIN_LC':
                r['padding_bytes'] += 1
        vprobs = []
        validate_profile(bad_profile, vprobs)
        if not any('conservation' in x for x in vprobs):
            raise AssertionError('conservation check did not fire: %r' % vprobs)
        checks += 1

        # Comments mentioning IPCELL_RW / $DFFF must not reserve KSEG tail.
        tmp = pathlib.Path(tempfile.mkdtemp(prefix='a2-kmemledger-neg-'))
        try:
            dst = tmp / 'r'
            shutil.copytree(root, dst)
            p = dst / (lmaux + '/build/MAUXPLAY.SYSTEM_Output.txt')
            p.write_text(p.read_text().replace(
                '      lda $DFFF', '      lda #$00 ; IPCELL_RW $DFFF'))
            neg = build_ledger(dst)
            nlr = {r['region']: r for r in neg['profiles']['legacy_prodos']['regions']}
            eq(nlr['KSEG']['runtime_reserved_bytes'], 0,
               'comment-only ref not reserved')
            eq(nlr['KSEG']['protected_headroom_bytes'], 1,
               'comment-only ref headroom')
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

        # A second COPYIN_LC size proves padding/runtime are computed, not fixed.
        tmp = pathlib.Path(tempfile.mkdtemp(prefix='a2-kmemledger-copyin-'))
        try:
            root2 = tmp / 'r'
            make_fixture(root2, copyin_len=128)
            led2 = build_ledger(root2)
            dr2 = {r['region']: r
                   for r in led2['profiles']['direct_boot']['regions']}
            eq(dr2['COPYIN_LC']['resident_bytes'], 128, 'copyin128 resident')
            eq(dr2['COPYIN_LC']['padding_bytes'], 64, 'copyin128 padding')
            eq(dr2['COPYIN_LC']['runtime_reserved_bytes'], 64,
               'copyin128 socket')
            eq(dr2['COPYIN_LC']['window_bytes'], 256, 'copyin128 window')
            has(dr2['COPYIN_LC']['note'], '64 B tail zero', 'copyin128 note')
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

        print('check-kernel-memory-ledger: self-test PASS (%d checks)' % checks)
        return 0
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    sys.exit(main())
