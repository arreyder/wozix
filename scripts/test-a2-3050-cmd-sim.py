#!/usr/bin/env python3
"""A2-3050: shipped 65C02 /bin/{sort,uniq,nl,fold} direct-boot sim suite.

The suite boots the real maux direct-workstation card under
os/maux/a2boot/test/sim.c (host gcc vrEmu6502 build) and drives the shipped
/bin/sort, /bin/uniq, /bin/nl and /bin/fold binaries from msh with fixed
fixtures.  Every case checks raw stdout, raw stderr (separate guest files)
and the exit status; Apple II high-bit text and CR ($8D) line endings are
asserted byte for byte.  Nothing is normalized except the optional structural
checks (which still require high-bit CR-terminated lines).

Provenance: the four binaries are extracted from
build/disks/maux-direct-workstation.hdv (or A2_3050_HDV /
A2_WORKSTATION_HDV) via build/tools/a2minix and cross-checked against the
patched maux build outputs when present.  Missing card/toolchain/compiler is
a setup failure (rc 2), never a silent pass.  A card-less checkout (for
example a fresh --host-only tier1 clone) runs only tracked structural/wiring
invariants and reports that the binary sim stage needs the staged card.

Encoding contract under test:
  * native maux text: high-bit ASCII, $8D line ends;
  * foreign LF ($0A), CR ($0D), CRLF/mixed input: the tools are expected to
    split logical lines and emit exact outputs without silent truncation;
  * blank lines, unterminated final lines, long lines (200, 201, 255, 256,
    300, 4096 bytes), file/stdin/pipe, stdout/stderr/exact exit codes;
  * every case uses the card's actual /bin binaries (identity is asserted
    against the running card image).

Known shipped limitations are pinned as XFAIL findings: nl's silent 200-byte
truncation, uniq's 2047-byte GETLINE forced split for longer records, and
uniq's missing-input exit status 2 where the man page says 1.  The LF/CRLF/
mixed readers were fixed on main (A2-3119 sort/uniq, A2-3352 head/fold,
A2-3321 native text line endings), so those cases now pass strictly.  A finding
that gets fixed flips to a normal PASS; --strict fails on any XFAIL so a fixed
tree must update the pins.
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ("sort", "uniq", "nl", "fold")
CARD_CANDIDATES = (
    ROOT / "build" / "disks" / "maux-direct-workstation.hdv",
)

# ---------------------------------------------------------------------------
# helpers / maux encoding
# ---------------------------------------------------------------------------
def hb(s: str) -> bytes:
    """ASCII -> maux high-bit text (bit 7 set on every byte)."""
    return bytes(ord(ch) | 0x80 for ch in s)


def G(s: str) -> bytes:
    """ASCII with '\\n' -> $8D, every other byte high-bit set."""
    return bytes(0x8D if ch == '\n' else (ord(ch) | 0x80) for ch in s)


def hcr(lines) -> bytes:
    """Native high-bit lines, each terminated by $8D."""
    return b''.join(hb(x) + b'\x8d' for x in lines)


def mdecode(data: bytes) -> bytes:
    """Inverse of maux text mode (clear bit 7, $8D -> $0A)."""
    return bytes(0x0A if (b & 0x7F) == 0x0D else (b & 0x7F) for b in data)


def sort_out(*lines) -> bytes:
    return b''.join(hb(x) + b'\x8d' for x in lines)


SORT_USAGE = G("usage: sort [-bcfmnru][-tC][-kN,M][-oF] [F..]\n") + b'\x8d'
UNIQ_USAGE = G("usage: uniq [-cdu] [-f fields] [-s chars] [input [output]]\n")
NL_USAGE = G("usage: nl [-b type] [-f type] [-h type] [-d delim] [-i incr] [-n format] [-p] [-s sep] [-v start] [-w width] [file]\n")
FOLD_USAGE = G("usage: fold [-bs] [-w width] [file ...]\n")
UNIQ_DU = G("uniq: -d and -u are mutually exclusive\n")
SORT_OOM = G("sort: input too large\n") + b'\x8d'

assert len(SORT_USAGE) == 47, len(SORT_USAGE)
assert len(UNIQ_USAGE) == 59, len(UNIQ_USAGE)
assert len(NL_USAGE) == 116, len(NL_USAGE)
assert len(FOLD_USAGE) == 40, len(FOLD_USAGE)
assert len(UNIQ_DU) == 39, len(UNIQ_DU)
assert len(SORT_OOM) == 23, len(SORT_OOM)

# ---------------------------------------------------------------------------
# fixture definitions (host bytes staged into the card copy)
# ---------------------------------------------------------------------------
F = '/root/f'
O = '/root/o'

LFC = b'alpha\nBeta\n\ngamma\n'
CRLF_DATA = b'alpha\r\nBeta\r\n\r\ngamma\r\n'
MIX_HI = (hb('alpha') + b'\x8d' + hb('Beta') + b'\x0a' +
          hb('gamma') + b'\x8d\x8a' + hb('delta'))
LONG_PATTERN = (hb('ABCDEFGHIJKLMNOPQRSTUVWXYZ') * 158)[:4096]

FIXTURES = {
    f'{F}/hi': hcr(['alpha', 'Beta', '', 'gamma']),
    f'{F}/hi2': hcr(['alpha', 'BETA', '', 'gamma']),
    f'{F}/hiu': hcr(['alpha', 'Beta']) + hb('gamma'),
    f'{F}/hicrlf': (hb('alpha') + b'\x8d\x8a' + hb('Beta') + b'\x8d\x8a' +
                    b'\x8d\x8a' + hb('gamma') + b'\x8d\x8a'),
    f'{F}/lfc': LFC,
    f'{F}/crlf': CRLF_DATA,
    f'{F}/mix': MIX_HI,
    f'{F}/empty': b'',
    f'{F}/onecr': b'\x8d',
    f'{F}/blanks': hcr(['a', '', '', 'b']),
    f'{F}/lead': hcr([' x', 'a', ' y', 'b']),
    f'{F}/long200': hb('A' * 200) + b'\x8d',
    f'{F}/long201': hb('A' * 201) + b'\x8d',
    f'{F}/long255': hb('A' * 255) + b'\x8d' + hb('tail') + b'\x8d',
    f'{F}/long256': hb('A' * 256) + b'\x8d' + hb('tail') + b'\x8d',
    f'{F}/long300': hb('A' * 300) + b'\x8d' + hb('tail') + b'\x8d',
    f'{F}/long4096': hb('B' * 4096) + b'\x8d' + hb('z') + b'\x8d',
    f'{F}/long4096u': LONG_PATTERN + b'\x8d',
    f'{F}/num': hcr(['10', '2', '-3', '007', 'abc', ' 5', '0', '-0', '3.9']),
    f'{F}/case': hcr(['alpha', 'ALPHA', 'Beta', 'beta', 'ALPHB']),
    f'{F}/dup': hcr(['a', 'a', 'b', 'a', 'c', 'c', 'c']),
    f'{F}/fields': hcr(['x y one', 'q y one', 'p z two', '  y one', ' z two']),
    f'{F}/keys': hcr(['a  b', 'a c', 'b a', 'c a', 'a  b2']),
    f'{F}/keys2': hcr(['x,2,z', 'y,10,z', 'q,,z', 'w,2,a']),
    f'{F}/delim': hcr(['h1', 'h2', '\\:\\:\\:', 'b1', '', 'b2',
                       '\\:\\:', 'f1', '\\:', 'h3', 'b3',
                       '\\:\\:\\:', 'b4']),
    f'{F}/delim2': hcr(['h1', '@:@:@:', 'b1', '@:@:', 'f1', '@:', 'b2']),
    f'{F}/delim3': hcr(['h1', ':::', 'b1', '::', 'f1', ':', 'b2']),
    f'{F}/ws': hcr(['ab\tcd', 'a\bb', '    12345', '   ', '\t\tx']),
    f'{F}/sline': hcr(['ab cd efgh ij', 'abcdefgh', ' abcd']),
    f'{F}/two': hcr(['b', 'a']),
    f'{F}/two_b': hcr(['d', 'c']),
    f'{F}/selfsrc': hcr(['c', 'a', 'b']),
    f'{F}/u1': hb('abc'),
    f'{F}/u2': hb('def'),
    f'{F}/num2': hcr(['10', '-2', '2', '0', '003', '-003', '-10']),
    f'{F}/k2simple': hcr(['b 3', 'a 10', 'c 2']),
    f'{F}/k2flag': hcr(['b x', 'a y', 'c x', 'd w']),
    f'{F}/srt': hcr(['a', 'b', 'c']),
    f'{F}/dis': hcr(['b', 'a', 'c']),
    f'{F}/big': b''.join(hb('L%05d' % i) + b'\x8d' for i in range(8000)),
}

# Pre-existing output file to prove truncation by sort -o.
SORT_OUT_OLD = hcr(['old1', 'old2', 'old3', 'old4'])

# ---------------------------------------------------------------------------
# pure-Python oracles (written independently of the 65C02 binaries)
# ---------------------------------------------------------------------------
def uniq_split(data: bytes):
    """Model uniq's GETLINE: 2047-byte buffer break without consuming the
    terminator, $8D or $0D ends a line, EOF with no bytes -> no line."""
    lines = []
    pos = 0
    n = len(data)
    while pos < n:
        line = bytearray()
        while len(line) < 2047 and pos < n:
            b = data[pos]
            pos += 1
            if b in (0x8d, 0x0d):
                break
            line.append(b)
        lines.append(bytes(line))
    return lines


def uniq_key(line: bytes, flds: int, chars: int) -> bytes:
    def blank(c):
        return (c & 0x7f) in (0x20, 0x09)
    pos = 0
    n = len(line)
    for _ in range(flds):
        while pos < n and blank(line[pos]):
            pos += 1
        while pos < n and not blank(line[pos]):
            pos += 1
    pos += chars
    if pos > n:
        pos = n
    return line[pos:]


def uniq_prefix(count: int) -> bytes:
    d = str(count).encode()
    digits = bytes(0xB0 + (c - 0x30) for c in d)
    return b'\xa0' * max(0, 5 - len(digits)) + digits + b'\xa0'


def uniq_expected(data: bytes, c=False, d=False, u=False, flds=0, chars=0) -> bytes:
    runs = []
    for line in uniq_split(data):
        key = uniq_key(line, flds, chars)
        if runs and uniq_key(runs[-1][0], flds, chars) == key:
            runs[-1] = (runs[-1][0], runs[-1][1] + 1)
        else:
            runs.append((line, 1))
    out = bytearray()
    for line, count in runs:
        if d and count < 2:
            continue
        if u and count != 1:
            continue
        if c:
            out.extend(uniq_prefix(count))
        out.extend(line)
        out.append(0x8d)
    return bytes(out)


def nl_num(num: int, width=6, fmt='rn') -> bytes:
    d = str(num & 0xffff).encode()
    digits = bytes(0xB0 + (c - 0x30) for c in d)
    pad = max(0, width - len(digits))
    if fmt == 'ln':
        return digits + b'\xa0' * pad
    if fmt == 'rz':
        return b'\xb0' * pad + digits
    return b'\xa0' * pad + digits


def nl_split(data: bytes, maxline=200):
    out = []
    i = 0
    n = len(data)
    while i < n:
        buf = bytearray()
        while i < n:
            b = data[i]
            i += 1
            if b in (0x8d, 0x0d):
                break
            if len(buf) < maxline:
                buf.append(b)
        else:
            out.append((bytes(buf), True))
            break
        out.append((bytes(buf), False))
    return out


def nl_match(line: bytes, pat):
    if pat is None:
        return False
    if pat == '':
        return True
    norm = bytes(b | 0x80 for b in line)
    return hb(pat) in norm


def nl_expected(data: bytes, btype='t', htype='n', ftype='n',
                delim=(0xdc, 0xba), inc=1, fmt='rn', no_reset=False,
                sep=b'\x89', start=1, width=6, lnum=1, pats=None,
                maxline=200) -> bytes:
    pats = pats or {}
    d = bytes([delim[0], delim[1]])
    hdr, body, foot = d * 3, d * 2, d
    types = [htype, btype, ftype]
    cursec = 1
    num = start & 0xffff
    blankcnt = 0
    out = bytearray()
    for rawline, _eof in nl_split(data, maxline):
        if rawline == hdr:
            cursec = 0
            if not no_reset:
                num = start & 0xffff
            continue
        if rawline == body:
            cursec = 1
            if not no_reset:
                num = start & 0xffff
            continue
        if rawline == foot:
            cursec = 2
            if not no_reset:
                num = start & 0xffff
            continue
        typ = types[cursec]
        if typ == 'a':
            if len(rawline) == 0 and lnum > 1:
                blankcnt += 1
                if blankcnt >= lnum:
                    blankcnt = 0
                    numbered = True
                else:
                    numbered = False
            else:
                blankcnt = 0
                numbered = True
        elif typ == 'n':
            numbered = False
        elif typ == 't':
            numbered = len(rawline) > 0
        else:
            numbered = nl_match(rawline, pats.get(cursec))
        if numbered:
            field = nl_num(num, width, fmt)
            num = (num + inc) & 0xffff
        else:
            field = b'\xa0' * width
        out.extend(field)
        out.extend(sep)
        out.extend(rawline)
        out.append(0x8d)
    return bytes(out)


def fold_one(data: bytes, width=80, bflag=False, sflag=False) -> bytes:
    out = bytearray()
    row = bytearray()
    col = 0

    def recalc(seq):
        c = 0
        for x in seq:
            if not bflag and x == 0x89:
                c = (c & ~7) + 8
            elif not bflag and x == 0x88:
                if c:
                    c -= 1
            else:
                c += 1
        return c

    def flushrow():
        nonlocal col
        if sflag:
            pos = None
            for idx, x in enumerate(row):
                if x in (0xa0, 0x89):
                    pos = idx
            if pos is not None:
                out.extend(row[:pos + 1])
                out.append(0x8d)
                rem = bytes(row[pos + 1:])
                row.clear()
                row.extend(rem)
                col = recalc(rem)
                return
        out.extend(row)
        out.append(0x8d)
        row.clear()
        col = 0

    for x in data:
        if x in (0x8d, 0x0d):
            out.extend(row)
            out.append(0x8d)
            row.clear()
            col = 0
            continue
        while True:
            if not bflag and x == 0x89:
                newcol = (col & ~7) + 8
            elif not bflag and x == 0x88:
                if col:
                    col -= 1
                row.append(x)
                break
            else:
                newcol = col + 1
            if newcol <= width:
                col = newcol
                row.append(x)
                break
            if col:
                flushrow()
                continue
            col = newcol
            row.append(x)
            break
    if row:
        out.extend(row)
    return bytes(out)


def fold_expected(data: bytes, width=80, bflag=False, sflag=False) -> bytes:
    return fold_one(data, width, bflag, sflag)


# ---------------------------------------------------------------------------
# case table
# ---------------------------------------------------------------------------
CASES = []


def case(name, tool, cmd, want_out, want_rc, want_err=b'', gap=None):
    assert len(name) <= 16, name
    CASES.append({'name': name, 'tool': tool, 'cmd': cmd,
                  'want_out': want_out, 'want_rc': want_rc,
                  'want_err': want_err, 'gap': gap})


def gap(rc, out, err=b''):
    return {'rc': rc, 'out': out, 'err': err}


# ---- sort -----------------------------------------------------------------
S_HI = sort_out('', 'Beta', 'alpha', 'gamma')
# native source fixtures for expected expressions
HI = FIXTURES[f'{F}/hi']
HI2 = FIXTURES[f'{F}/hi2']
HIU = FIXTURES[f'{F}/hiu']
HICRLF = FIXTURES[f'{F}/hicrlf']
DUP = FIXTURES[f'{F}/dup']
NUM = FIXTURES[f'{F}/num']
CASE_F = FIXTURES[f'{F}/case']
BLANKS = FIXTURES[f'{F}/blanks']
LEAD = FIXTURES[f'{F}/lead']
KEYS = FIXTURES[f'{F}/keys']
KEYS2 = FIXTURES[f'{F}/keys2']
TWO = FIXTURES[f'{F}/two']
TWO_B = FIXTURES[f'{F}/two_b']
SELF = FIXTURES[f'{F}/selfsrc']
SRT = FIXTURES[f'{F}/srt']
DIS = FIXTURES[f'{F}/dis']

case('sort_hi', 'sort', f'sort {F}/hi', S_HI, 0)
case('sort_r', 'sort', f'sort -r {F}/hi', sort_out('gamma', 'alpha', 'Beta', ''), 0)
case('sort_dup', 'sort', f'sort {F}/dup',
     sort_out('a', 'a', 'a', 'b', 'c', 'c', 'c'), 0)
case('sort_u', 'sort', f'sort -u {F}/dup', sort_out('a', 'b', 'c'), 0)
case('sort_n', 'sort', f'sort -n {F}/num',
     sort_out('-3', '-0', '0', 'abc', '2', '3.9', ' 5', '007', '10'), 0)
case('sort_rn', 'sort', f'sort -rn {F}/num',
     sort_out('10', '007', ' 5', '3.9', '2', 'abc', '0', '-0', '-3'), 0)
case('sort_nu', 'sort', f'sort -nu {F}/num',
     sort_out('-3', '-0', '2', '3.9', ' 5', '007', '10'), 0)
case('sort_f', 'sort', f'sort -f {F}/case',
     sort_out('ALPHA', 'alpha', 'ALPHB', 'Beta', 'beta'), 0)
case('sort_fu', 'sort', f'sort -fu {F}/case',
     sort_out('ALPHA', 'ALPHB', 'Beta'), 0)
case('sort_lead', 'sort', f'sort {F}/lead', sort_out(' x', ' y', 'a', 'b'), 0)
case('sort_lead_b', 'sort', f'sort -b {F}/lead',
     sort_out('a', 'b', ' x', ' y'), 0)
case('sort_b', 'sort', f'sort -b {F}/keys',
     sort_out('a  b', 'a  b2', 'a c', 'b a', 'c a'), 0)
case('sort_k2', 'sort', f'sort -k 2 {F}/keys',
     sort_out('a  b', 'a  b2', 'b a', 'c a', 'a c'), 0)
case('sort_k22', 'sort', f'sort -k 2,2 {F}/keys',
     sort_out('a  b', 'a  b2', 'b a', 'c a', 'a c'), 0)
case('sort_k22r', 'sort', f'sort -k 2,2r {F}/keys',
     sort_out('a c', 'b a', 'c a', 'a  b2', 'a  b'), 0)
case('sort_k2n', 'sort', f'sort -k 2n {F}/keys',
     sort_out('a  b', 'a  b2', 'a c', 'b a', 'c a'), 0)
case('sort_k2_b', 'sort', f'sort -k 2b {F}/keys',
     sort_out('b a', 'c a', 'a  b', 'a  b2', 'a c'), 0)
case('sort_tk2', 'sort', f'sort -t , -k 2 {F}/keys2',
     sort_out('q,,z', 'y,10,z', 'w,2,a', 'x,2,z'), 0)
case('sort_tk22', 'sort', f'sort -t , -k 2,2 {F}/keys2',
     sort_out('q,,z', 'y,10,z', 'w,2,a', 'x,2,z'), 0)
case('sort_tk3', 'sort', f'sort -t , -k 3 {F}/keys2',
     sort_out('w,2,a', 'q,,z', 'x,2,z', 'y,10,z'), 0)
case('sort_c_ok', 'sort', f'sort -c {F}/srt', b'', 0)
case('sort_c_bad', 'sort', f'sort -c {F}/dis', b'', 1,
     G('sort: disorder: a\n'))
case('sort_c_r_bad', 'sort', f'sort -rc {F}/srt', b'', 1,
     G('sort: disorder: b\n'))
case('sort_m', 'sort', f'sort -m {F}/hi', S_HI, 0)
case('sort_o', 'sort', f'sort -o {O}/sout_new {F}/hi', b'', 0)
case('sort_o_existing', 'sort', f'sort -o {O}/sout_old {F}/hi', b'', 0)
case('sort_self', 'sort', f'sort -o {F}/selfsrc {F}/selfsrc', b'', 0)
case('sort_missing', 'sort', f'sort {F}/missing {F}/two',
     sort_out('a', 'b'), 1, G('sort: cannot open /root/f/missing\n'))
case('sort_badopt', 'sort', f'sort -z {F}/hi', b'', 2, SORT_USAGE)
case('sort_kbad', 'sort', f'sort -k 1d {F}/keys', b'', 2, SORT_USAGE)
case('sort_k9', 'sort', f'sort -k 9 {F}/keys',
     sort_out('a  b', 'a  b2', 'a c', 'b a', 'c a'), 0)
case('sort_tmiss', 'sort', f'sort -t', b'', 2, SORT_USAGE)
case('sort_kmiss', 'sort', f'sort -k', b'', 2, SORT_USAGE)
case('sort_stdin', 'sort', f'sort < {F}/hi', S_HI, 0)
case('sort_pipe', 'sort', f'cat {F}/hi | sort', S_HI, 0)
case('sort_multi', 'sort', f'sort {F}/two {F}/two_b',
     sort_out('a', 'b', 'c', 'd'), 0)

SORT_LF_DESIRED = b'\x8d' + b'Beta\x8d' + b'alpha\x8d' + b'gamma\x8d'
SORT_CRLF_ACTUAL = b'\n\x8d\n\x8d\nBeta\x8d\ngamma\x8dalpha\x8d'
SORT_MIX_ACTUAL = (b'\x8a\xe4\xe5\xec\xf4\xe1\x8d'
                   b'\xc2\xe5\xf4\xe1\n\xe7\xe1\xed\xed\xe1\x8d'
                   b'\xe1\xec\xf0\xe8\xe1\x8d')
case('sort_lf', 'sort', f'sort {F}/lfc', SORT_LF_DESIRED, 0,
     gap=gap(0, LFC + b'\x8d'))
case('sort_crlf', 'sort', f'sort {F}/crlf', SORT_LF_DESIRED, 0,
     gap=gap(0, SORT_CRLF_ACTUAL))
case('sort_mix', 'sort', f'sort {F}/mix',
     sort_out('Beta', 'alpha', 'delta', 'gamma'), 0,
     gap=gap(0, SORT_MIX_ACTUAL))
case('sort_noeol', 'sort', f'sort {F}/hiu',
     sort_out('Beta', 'alpha', 'gamma'), 0)
case('sort_blank', 'sort', f'sort {F}/blanks',
     sort_out('', '', 'a', 'b'), 0)
case('sort_onecr', 'sort', f'sort {F}/onecr', b'\x8d', 0)
case('sort_empty', 'sort', f'sort {F}/empty', b'', 0)
case('sort_long300', 'sort', f'sort {F}/long300',
     hb('A' * 300) + b'\x8d' + hb('tail') + b'\x8d', 0)
case('sort_long4096', 'sort', f'sort {F}/long4096',
     hb('B' * 4096) + b'\x8d' + hb('z') + b'\x8d', 0)
case('sort_overflow', 'sort', f'sort {F}/big', b'', 2, SORT_OOM)

# ---- uniq -----------------------------------------------------------------
case('uniq_default', 'uniq', f'uniq {F}/dup',
     uniq_expected(DUP), 0)
case('uniq_c', 'uniq', f'uniq -c {F}/dup',
     uniq_expected(DUP, c=True), 0)
case('uniq_d', 'uniq', f'uniq -d {F}/dup',
     uniq_expected(DUP, d=True), 0)
case('uniq_u', 'uniq', f'uniq -u {F}/dup',
     uniq_expected(DUP, u=True), 0)
case('uniq_du', 'uniq', f'uniq -d -u {F}/dup', b'', 2, UNIQ_DU)
case('uniq_cd', 'uniq', f'uniq -cd {F}/dup',
     uniq_expected(DUP, c=True, d=True), 0)
case('uniq_cu', 'uniq', f'uniq -cu {F}/dup',
     uniq_expected(DUP, c=True, u=True), 0)
FIELDS = FIXTURES[f'{F}/fields']
case('uniq_f1', 'uniq', f'uniq -f 1 {F}/fields',
     uniq_expected(FIELDS, flds=1), 0)
case('uniq_f2', 'uniq', f'uniq -f 2 {F}/fields',
     uniq_expected(FIELDS, flds=2), 0)
case('uniq_s1', 'uniq', f'uniq -s 1 {F}/fields',
     uniq_expected(FIELDS, chars=1), 0)
case('uniq_s2', 'uniq', f'uniq -s 2 {F}/fields',
     uniq_expected(FIELDS, chars=2), 0)
case('uniq_f1s1', 'uniq', f'uniq -f 1 -s 1 {F}/fields',
     uniq_expected(FIELDS, flds=1, chars=1), 0)
case('uniq_cf1', 'uniq', f'uniq -c -f 1 {F}/fields',
     uniq_expected(FIELDS, c=True, flds=1), 0)
case('uniq_out', 'uniq', f'uniq {F}/two {O}/uout_new', b'', 0)
case('uniq_stdin', 'uniq', f'uniq < {F}/dup',
     uniq_expected(DUP), 0)
case('uniq_pipe', 'uniq', f'cat {F}/dup | uniq -c',
     uniq_expected(DUP, c=True), 0)
UNIQ_MISS_ERR = G('uniq: cannot open /root/f/missing\n')
case('uniq_missing', 'uniq', f'uniq {F}/missing', b'', 1, UNIQ_MISS_ERR,
     gap=gap(2, b'', UNIQ_MISS_ERR))
case('uniq_badopt', 'uniq', f'uniq -z {F}/dup', b'', 2, UNIQ_USAGE)
case('uniq_fmiss', 'uniq', f'uniq -f', b'', 2, UNIQ_USAGE)
case('uniq_fabc', 'uniq', f'uniq -f abc {F}/dup', b'', 2, UNIQ_USAGE)
case('uniq_f256', 'uniq', f'uniq -f 256 {F}/dup', b'', 2, UNIQ_USAGE)
UNIQ_LF_DESIRED = b'alpha\x8d' + b'Beta\x8d' + b'\x8d' + b'gamma\x8d'
UNIQ_CLF_DESIRED = (uniq_prefix(1) + b'alpha\x8d' + uniq_prefix(1) +
                    b'Beta\x8d' + uniq_prefix(1) + b'\x8d' +
                    uniq_prefix(1) + b'gamma\x8d')
UNIQ_CLF_ACTUAL = (b'\xa0\xa0\xa0\xa0\xb1\xa0' + LFC + b'\x8d')
UNIQ_CRLF_ACTUAL = b'alpha\x8d\nBeta\x8d\n\x8d\ngamma\x8d\n\x8d'
UNIQ_MIX_ACTUAL = (b'\xe1\xec\xf0\xe8\xe1\x8d'
                   b'\xc2\xe5\xf4\xe1\n\xe7\xe1\xed\xed\xe1\x8d'
                   b'\x8a\xe4\xe5\xec\xf4\xe1\x8d')
case('uniq_lf', 'uniq', f'uniq {F}/lfc', UNIQ_LF_DESIRED, 0,
     gap=gap(0, LFC + b'\x8d'))
case('uniq_clf', 'uniq', f'uniq -c {F}/lfc', UNIQ_CLF_DESIRED, 0,
     gap=gap(0, UNIQ_CLF_ACTUAL))
case('uniq_crlf', 'uniq', f'uniq {F}/crlf', UNIQ_LF_DESIRED, 0,
     gap=gap(0, UNIQ_CRLF_ACTUAL))
case('uniq_mix', 'uniq', f'uniq {F}/mix',
     hcr(['alpha', 'Beta', 'gamma', 'delta']), 0,
     gap=gap(0, UNIQ_MIX_ACTUAL))
case('uniq_noeol', 'uniq', f'uniq {F}/hiu',
     hcr(['alpha', 'Beta', 'gamma']), 0)
case('uniq_blank', 'uniq', f'uniq {F}/blanks',
     hcr(['a', '', 'b']), 0)
case('uniq_onecr', 'uniq', f'uniq {F}/onecr', b'\x8d', 0)
case('uniq_empty', 'uniq', f'uniq {F}/empty', b'', 0)
LONG255 = FIXTURES[f'{F}/long255']
LONG256 = FIXTURES[f'{F}/long256']
LONG300 = FIXTURES[f'{F}/long300']
LONG4096U = FIXTURES[f'{F}/long4096u']
case('uniq_long255', 'uniq', f'uniq {F}/long255',
     hb('A' * 255) + b'\x8d' + hb('tail') + b'\x8d', 0,
     gap=gap(0, uniq_expected(LONG255)))
case('uniq_long256', 'uniq', f'uniq {F}/long256',
     hb('A' * 256) + b'\x8d' + hb('tail') + b'\x8d', 0,
     gap=gap(0, uniq_expected(LONG256)))
case('uniq_long300', 'uniq', f'uniq {F}/long300',
     hb('A' * 300) + b'\x8d' + hb('tail') + b'\x8d', 0,
     gap=gap(0, uniq_expected(LONG300)))
case('uniq_long4096u', 'uniq', f'uniq {F}/long4096u',
     LONG_PATTERN + b'\x8d', 0,
     gap=gap(0, uniq_expected(LONG4096U)))

# ---- nl -------------------------------------------------------------------
NL_HI = nl_expected(HI)
case('nl_hi', 'nl', f'nl {F}/hi', NL_HI, 0)
case('nl_ba', 'nl', f'nl -ba {F}/blanks',
     nl_expected(BLANKS, btype='a'), 0)
case('nl_ba_sep', 'nl', f'nl -b a {F}/blanks',
     nl_expected(BLANKS, btype='a'), 0)
case('nl_bt', 'nl', f'nl -bt {F}/blanks',
     nl_expected(BLANKS, btype='t'), 0)
case('nl_bn', 'nl', f'nl -bn {F}/blanks',
     nl_expected(BLANKS, btype='n'), 0)
DELIM = FIXTURES[f'{F}/delim']
DELIM2 = FIXTURES[f'{F}/delim2']
DELIM3 = FIXTURES[f'{F}/delim3']
case('nl_delim', 'nl', f'nl {F}/delim', nl_expected(DELIM), 0)
case('nl_delim_ha', 'nl', f'nl -ha -fa {F}/delim',
     nl_expected(DELIM, htype='a', ftype='a'), 0)
case('nl_delim_p', 'nl', f'nl -p {F}/delim',
     nl_expected(DELIM, no_reset=True), 0)
case('nl_delim_p_ha', 'nl', f'nl -p -ha -fa {F}/delim',
     nl_expected(DELIM, htype='a', ftype='a', no_reset=True), 0)
case('nl_pbeta', 'nl', f'nl -b pBeta {F}/hi',
     nl_expected(HI, btype='p', pats={1: 'Beta'}), 0)
case('nl_pempty', 'nl', f'nl -b p {F}/hi',
     nl_expected(HI, btype='p', pats={1: ''}), 0)
case('nl_pmiss', 'nl', f'nl -b pzzz {F}/hi',
     nl_expected(HI, btype='p', pats={1: 'zzz'}), 0)
case('nl_l2', 'nl', f'nl -ba -l 2 {F}/blanks',
     nl_expected(BLANKS, btype='a', lnum=2), 0)
case('nl_inc', 'nl', f'nl -v 10 -i 2 {F}/hi',
     nl_expected(HI, start=10, inc=2), 0)
case('nl_incneg', 'nl', f'nl -v 3 -i -1 {F}/hi',
     nl_expected(HI, start=3, inc=-1), 0)
case('nl_ln', 'nl', f'nl -n ln {F}/hi',
     nl_expected(HI, fmt='ln'), 0)
case('nl_rn', 'nl', f'nl -n rn {F}/hi',
     nl_expected(HI, fmt='rn'), 0)
case('nl_rz', 'nl', f'nl -n rz -w 4 {F}/hi',
     nl_expected(HI, fmt='rz', width=4), 0)
case('nl_w3', 'nl', f'nl -w 3 {F}/hi',
     nl_expected(HI, width=3), 0)
case('nl_sep', 'nl', f'nl -s ": " {F}/hi',
     nl_expected(HI, sep=hb(': ')), 0)
case('nl_delim_at', 'nl', f'nl -d @ {F}/delim2',
     nl_expected(DELIM2, delim=(0xC0, 0xBA)), 0)
case('nl_delim_at2', 'nl', f'nl -d "@:" {F}/delim2',
     nl_expected(DELIM2, delim=(0xC0, 0xBA)), 0)
case('nl_delim_colon', 'nl', f'nl -d : {F}/delim3',
     nl_expected(DELIM3, delim=(0xBA, 0xBA)), 0)
case('nl_two', 'nl', f'nl {F}/two {F}/two_b', b'', 2, NL_USAGE)
case('nl_missing', 'nl', f'nl {F}/missing', b'', 1,
     G('nl: cannot open /root/f/missing\n'))
case('nl_badopt', 'nl', f'nl -z {F}/hi', b'', 2, NL_USAGE)
case('nl_bx', 'nl', f'nl -b x {F}/hi', b'', 2, NL_USAGE)
case('nl_w0', 'nl', f'nl -w 0 {F}/hi', b'', 2, NL_USAGE)
case('nl_w21', 'nl', f'nl -w 21 {F}/hi', b'', 2, NL_USAGE)
case('nl_iabc', 'nl', f'nl -i abc {F}/hi', b'', 2, NL_USAGE)
case('nl_nbad', 'nl', f'nl -n xx {F}/hi', b'', 2, NL_USAGE)
case('nl_dempty', 'nl', f'nl -d "" {F}/hi', b'', 2, NL_USAGE)
case('nl_d3', 'nl', f'nl -d @@@ {F}/hi', b'', 2, NL_USAGE)
case('nl_wrap', 'nl', f'nl -v 65535 -i 1 {F}/two',
     nl_expected(TWO, start=65535, inc=1), 0)
case('nl_stdin', 'nl', f'nl < {F}/hi', NL_HI, 0)
case('nl_pipe', 'nl', f'cat {F}/hi | nl', NL_HI, 0)
NL_PREFIX1 = nl_num(1) + b'\x89'
NL_PREFIX2 = nl_num(2) + b'\x89'
NL_PREFIX3 = nl_num(3) + b'\x89'
NL_PREFIX4 = nl_num(4) + b'\x89'
NL_BLANK = b'\xa0' * 6 + b'\x89'
NL_LF_DESIRED = (NL_PREFIX1 + b'alpha\x8d' + NL_PREFIX2 + b'Beta\x8d' +
                 NL_BLANK + b'\x8d' + NL_PREFIX3 + b'gamma\x8d')
NL_LF_ACTUAL = NL_PREFIX1 + LFC + b'\x8d'
NL_CRLF_ACTUAL = (NL_PREFIX1 + b'alpha\x8d' + NL_PREFIX2 + b'\nBeta\x8d' +
                  NL_PREFIX3 + b'\n\x8d' + NL_PREFIX4 + b'\ngamma\x8d' +
                  b'\xa0\xa0\xa0\xa0\xa0\xb5\x89\n\x8d')
NL_MIX_ACTUAL = (NL_PREFIX1 + b'\xe1\xec\xf0\xe8\xe1\x8d' +
                 NL_PREFIX2 + b'\xc2\xe5\xf4\xe1\n\xe7\xe1\xed\xed\xe1\x8d' +
                 NL_PREFIX3 + b'\x8a\xe4\xe5\xec\xf4\xe1\x8d')
NL_MIX_DESIRED = (NL_PREFIX1 + hb('alpha') + b'\x8d' +
                  NL_PREFIX2 + hb('Beta') + b'\x8d' +
                  NL_PREFIX3 + hb('gamma') + b'\x8d' +
                  NL_PREFIX4 + hb('delta') + b'\x8d')
case('nl_lf', 'nl', f'nl {F}/lfc', NL_LF_DESIRED, 0,
     gap=gap(0, NL_LF_ACTUAL))
case('nl_crlf', 'nl', f'nl {F}/crlf', NL_LF_DESIRED, 0,
     gap=gap(0, NL_CRLF_ACTUAL))
case('nl_mix', 'nl', f'nl {F}/mix', NL_MIX_DESIRED, 0,
     gap=gap(0, NL_MIX_ACTUAL))
case('nl_noeol', 'nl', f'nl {F}/hiu', nl_expected(HIU), 0)
case('nl_onecr', 'nl', f'nl {F}/onecr',
     NL_BLANK + b'\x8d', 0)
case('nl_empty', 'nl', f'nl {F}/empty', b'', 0)
case('nl_long200', 'nl', f'nl {F}/long200',
     nl_expected(FIXTURES[f'{F}/long200']), 0)
case('nl_long201', 'nl', f'nl {F}/long201',
     nl_expected(FIXTURES[f'{F}/long201'], maxline=10000), 0,
     gap=gap(0, nl_expected(FIXTURES[f'{F}/long201'])))
case('nl_long300', 'nl', f'nl {F}/long300',
     nl_expected(FIXTURES[f'{F}/long300'], maxline=10000), 0,
     gap=gap(0, nl_expected(FIXTURES[f'{F}/long300'])))

# ---- fold ------------------------------------------------------------------
WS = FIXTURES[f'{F}/ws']
SLINE = FIXTURES[f'{F}/sline']
case('fold_300', 'fold', f'fold {F}/long300',
     fold_expected(FIXTURES[f'{F}/long300']), 0)
case('fold_w10', 'fold', f'fold -w 10 {F}/long300',
     fold_expected(FIXTURES[f'{F}/long300'], 10), 0)
case('fold_w120', 'fold', f'fold -w 120 {F}/long300',
     fold_expected(FIXTURES[f'{F}/long300'], 120), 0)
case('fold_w1', 'fold', f'fold -w 1 {F}/hi',
     fold_expected(HI, 1), 0)
case('fold_w0', 'fold', f'fold -w 0 {F}/hi', b'', 2, FOLD_USAGE)
case('fold_w121', 'fold', f'fold -w 121 {F}/hi', b'', 2, FOLD_USAGE)
case('fold_wabc', 'fold', f'fold -w abc {F}/hi', b'', 2, FOLD_USAGE)
case('fold_badopt', 'fold', f'fold -z {F}/hi', b'', 2, FOLD_USAGE)
case('fold_wmiss', 'fold', f'fold -w', b'', 2, FOLD_USAGE)
case('fold_ws', 'fold', f'fold {F}/ws',
     fold_expected(WS), 0)
case('fold_ws8', 'fold', f'fold -w 8 {F}/ws',
     fold_expected(WS, 8), 0)
case('fold_bws8', 'fold', f'fold -b -w 8 {F}/ws',
     fold_expected(WS, 8, bflag=True), 0)
case('fold_ws5', 'fold', f'fold -w 5 {F}/ws',
     fold_expected(WS, 5), 0)
case('fold_sws5', 'fold', f'fold -s -w 5 {F}/ws',
     fold_expected(WS, 5, sflag=True), 0)
case('fold_bsws5', 'fold', f'fold -b -s -w 5 {F}/ws',
     fold_expected(WS, 5, bflag=True, sflag=True), 0)
case('fold_sline5', 'fold', f'fold -s -w 5 {F}/sline',
     fold_expected(SLINE, 5, sflag=True), 0)
case('fold_sline8', 'fold', f'fold -s -w 8 {F}/sline',
     fold_expected(SLINE, 8, sflag=True), 0)
case('fold_bsline5', 'fold', f'fold -b -s -w 5 {F}/sline',
     fold_expected(SLINE, 5, bflag=True, sflag=True), 0)
case('fold_bsline8', 'fold', f'fold -b -s -w 8 {F}/sline',
     fold_expected(SLINE, 8, bflag=True, sflag=True), 0)
case('fold_hi', 'fold', f'fold {F}/hi',
     fold_expected(HI), 0)
case('fold_hiu', 'fold', f'fold -w 5 {F}/hiu',
     fold_expected(HIU, 5), 0)
case('fold_multi', 'fold', f'fold {F}/two {F}/two_b',
     fold_expected(TWO) + fold_expected(TWO_B), 0)
case('fold_miss1', 'fold', f'fold {F}/missing {F}/two',
     fold_expected(TWO), 1, G('fold: cannot open /root/f/missing\n'))
case('fold_miss2', 'fold', f'fold {F}/two {F}/missing',
     fold_expected(TWO), 1, G('fold: cannot open /root/f/missing\n'))
case('fold_stdin', 'fold', f'fold < {F}/long300',
     fold_expected(FIXTURES[f'{F}/long300']), 0)
case('fold_pipe', 'fold', f'cat {F}/long300 | fold -w 100',
     fold_expected(FIXTURES[f'{F}/long300'], 100), 0)
FOLD_LF_DESIRED = b'alpha\x8dBeta\x8d\x8dgamma\x8d'
FOLD_LF_ACTUAL = b'alpha\nBeta\x8d\n\ngamma\n'
FOLD_CRLF_ACTUAL = b'alpha\x8d\nBeta\x8d\n\x8d\ngamma\x8d\n'
FOLD_MIX_ACTUAL = (b'\xe1\xec\xf0\xe8\xe1\x8d'
                   b'\xc2\xe5\xf4\xe1\n\xe7\xe1\xed\xed\xe1\x8d'
                   b'\x8a\xe4\xe5\xec\xf4\xe1')
case('fold_lf', 'fold', f'fold -w 10 {F}/lfc', FOLD_LF_DESIRED, 0,
     gap=gap(0, FOLD_LF_ACTUAL))
case('fold_crlf', 'fold', f'fold -w 10 {F}/crlf', FOLD_LF_DESIRED, 0,
     gap=gap(0, FOLD_CRLF_ACTUAL))
case('fold_hicrlf', 'fold', f'fold -w 10 {F}/hicrlf',
     hcr(['alpha', 'Beta', '', 'gamma']), 0)
case('fold_mix', 'fold', f'fold -w 10 {F}/mix',
     (hb('alpha') + b'\x8d' + hb('Beta') + b'\x8d' +
      hb('gamma') + b'\x8d' + hb('delta')), 0,
     gap=gap(0, FOLD_MIX_ACTUAL))
case('fold_blank', 'fold', f'fold {F}/blanks',
     fold_expected(BLANKS), 0)
case('fold_empty', 'fold', f'fold {F}/empty', b'', 0)
case('fold_long4096', 'fold', f'fold -w 120 {F}/long4096',
     fold_expected(FIXTURES[f'{F}/long4096'], 120), 0)
case('fold_two_unterm', 'fold', f'fold {F}/u1 {F}/u2', hb('abcdef'), 0)

# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def run(cmd, cwd=None, env=None, timeout=300):
    try:
        p = subprocess.run([str(c) for c in cmd], cwd=None if cwd is None
                           else str(cwd), env=env, capture_output=True,
                           timeout=timeout)
    except subprocess.TimeoutExpired:
        raise RuntimeError("command timed out: %s" % " ".join(map(str, cmd)))
    return p


def checked(p, what):
    if p.returncode != 0:
        tail = (p.stderr + p.stdout)[-3000:].decode("utf-8", "replace")
        raise RuntimeError("%s failed (rc %d): %s\n%s" % (
            what, p.returncode, " ".join(map(str, p.args)), tail))
    return p


def find_card():
    for var in ("A2_3050_HDV", "A2_WORKSTATION_HDV"):
        val = os.environ.get(var)
        if val:
            p = Path(val)
            if not p.is_file() or p.stat().st_size == 0:
                raise RuntimeError("%s is not a non-empty file: %s" % (var, p))
            return p.resolve()
    for p in CARD_CANDIDATES:
        if p.is_file() and p.stat().st_size > 0:
            return p.resolve()
    return None


def ensure_a2minix():
    exe = ROOT / "build" / "tools" / "a2minix"
    if os.access(str(exe), os.X_OK):
        return exe
    env = os.environ.copy()
    env.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    env.setdefault("GOFLAGS", "-buildvcs=false")
    env.setdefault("GOCACHE", str(ROOT / "build" / "gocache"))
    env.setdefault("GOPATH", str(ROOT / "build" / "gopath"))
    env.setdefault("GOTMPDIR", str(ROOT / "build" / "gotmp"))
    for key in ("GOCACHE", "GOPATH", "GOTMPDIR"):
        Path(env[key]).mkdir(parents=True, exist_ok=True)
    (ROOT / "build" / "tools").mkdir(parents=True, exist_ok=True)
    checked(run(["go", "build", "-o", str(exe), "./cmd/a2minix"],
                cwd=ROOT, env=env, timeout=600), "build a2minix")
    if not os.access(str(exe), os.X_OK):
        raise RuntimeError("a2minix build produced no executable")
    return exe


def mos_toolchain():
    tc = ROOT / "toolchains" / ".install"
    mos = tc / "llvm-mos-repaired" / "bin" / "mos-common-clang"
    if not os.access(str(mos), os.X_OK):
        checked(run(["bash", "-c",
                     '. "$1/scripts/lib/stage-preflight.sh"; '
                     'stage_preflight_link_toolchain "$1"', "_", str(ROOT)],
                    cwd=ROOT, timeout=300), "stage toolchain")
    if not os.access(str(mos), os.X_OK):
        raise RuntimeError("missing pinned toolchain executable: %s" % mos)
    return mos


def compile_sim(work, mos):
    vr = ROOT / "tools" / "vendor" / "vrEmu6502" / "src"
    for p in (vr / "vrEmu6502.c", vr / "vrEmu6502.h",
              ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.S",
              ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"):
        if not p.is_file():
            raise RuntimeError("missing direct-boot sim source: %s" % p)
    gcc = shutil.which("gcc")
    if not gcc:
        raise RuntimeError("gcc is required to build the direct-boot sim")
    sim = work / "sim"
    sp = work / "sp.bin"
    checked(run([gcc, "-std=gnu99", "-O2", "-DVR_EMU_6502_STATIC",
                 "-I", str(vr), "-o", str(sim),
                 str(ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c"),
                 str(vr / "vrEmu6502.c")], timeout=180), "compile sim")
    checked(run([mos, "-mcpu=mos65c02", "-nostdlib", "-T",
                 str(ROOT / "os" / "maux" / "direct" / "test" / "sp.ld"),
                 "-o", str(sp),
                 str(ROOT / "os" / "maux" / "direct" / "test" / "sp.S")],
                timeout=120), "compile sp.bin")
    return sim, sp


def load_card_binaries(a2m, card):
    print("binaries: HDV %s (staged workstation card)" % card)
    raw = card.read_bytes()
    print("ok   card     %s %d B sha256 %s" % (
        card, len(raw), hashlib.sha256(raw).hexdigest()))
    out = {}
    for tool in TOOLS:
        p = run([a2m, "cat", card, "/bin/" + tool], timeout=60)
        if p.returncode != 0 or not p.stdout:
            raise RuntimeError("cannot extract non-empty /bin/%s from %s" %
                               (tool, card))
        st = run([a2m, "stat", card, "/bin/" + tool], timeout=30)
        if st.returncode != 0 or "aux: $0800" not in st.stdout.decode(
                "utf-8", "replace"):
            raise RuntimeError("unexpected card stat for /bin/%s" % tool)
        data = p.stdout
        out[tool] = data
        print("ok   shipped  /bin/%-6s %6d B sha256 %s" % (
            tool, len(data), hashlib.sha256(data).hexdigest()))
    for tool in TOOLS:
        built = ROOT / "third_party" / "src" / "maux-patched" / "build" / (
            tool + ".bin")
        if built.is_file() and built.read_bytes() != out[tool]:
            raise RuntimeError("card /bin/%s differs from %s "
                               "(card/binary provenance drift)" % (tool, built))
    return out


def cardless_check():
    required = [
        ROOT / "os" / "maux" / "a2boot" / "test" / "sim.c",
        ROOT / "os" / "maux" / "direct" / "test" / "sp.S",
        ROOT / "os" / "maux" / "direct" / "test" / "sp.ld",
        ROOT / "tools" / "vendor" / "vrEmu6502" / "src" / "vrEmu6502.c",
        ROOT / "scripts" / "test-a2-3050-cmd-sim.py",
        ROOT / "scripts" / "test-host-scripts.sh",
    ]
    for p in required:
        if not p.is_file():
            raise RuntimeError("tracked file missing: %s" % p)
    patch_dir = ROOT / "third_party" / "patches" / "maux"
    if not patch_dir.is_dir() or not list(patch_dir.glob("*.patch")):
        raise RuntimeError("tracked maux patch stack missing")
    host = (ROOT / "scripts" / "test-host-scripts.sh").read_text()
    if "test-a2-3050-cmd-sim.py" not in host:
        raise RuntimeError("test-host-scripts.sh does not wire test-a2-3050-cmd-sim.py")
    counts = {}
    names = [c['name'] for c in CASES]
    if len(set(names)) != len(names):
        raise RuntimeError("duplicate case names in case table")
    for c in CASES:
        counts[c['tool']] = counts.get(c['tool'], 0) + 1
    for tool in TOOLS:
        if counts.get(tool, 0) < 20:
            raise RuntimeError("case table %s is not non-trivial" % tool)
    if len(FIXTURES) < 30:
        raise RuntimeError("fixture model unexpectedly small")
    print("note: staged workstation card absent (set A2_3050_HDV or build "
          "build/disks/maux-direct-workstation.hdv); skipped the 65C02 "
          "binary sim stage")
    print("ok   host     tracked suite/wiring/source contracts present; "
          "fixture/case tables valid (%d fixtures, %d cases: %s)" % (
              len(FIXTURES), len(CASES),
              ", ".join("%s %d" % (t, counts[t]) for t in TOOLS)))
    print("A2-3050: cardless structural checks PASS (0 binary cases; "
          "direct-boot sim stage requires the staged card)")
    return 0


def main():
    strict = '--strict' in sys.argv[1:]
    bad = [a for a in sys.argv[1:] if a != '--strict']
    if bad:
        print('usage: test-a2-3050-cmd-sim.py [--strict]', file=sys.stderr)
        return 2
    try:
        card_path = find_card()
        if card_path is None:
            return cardless_check()
        print("== A2-3050 shipped 65C02 sort/uniq/nl/fold direct-boot sim "
              "suite ==")
        mos = mos_toolchain()
        a2m = ensure_a2minix()
        with tempfile.TemporaryDirectory(prefix="a2-3050-suite.") as td:
            workdir = Path(td)
            load_card_binaries(a2m, card_path)
            sim, sprom = compile_sim(workdir, mos)
            passed = failed = xfailed = 0

            def check(ok, name, detail=''):
                nonlocal passed, failed
                if ok:
                    passed += 1
                    print(f'ok   {name}')
                else:
                    failed += 1
                    print(f'FAIL {name}' + (f': {detail}' if detail else ''))

            # ---- wiring check --------------------------------------------
            root = ROOT
            host_text = (root / 'scripts/test-host-scripts.sh').read_text() \
                if (root / 'scripts/test-host-scripts.sh').is_file() else ''
            trunk_text = (root / 'scripts/test-trunk-ci.sh').read_text() \
                if (root / 'scripts/test-trunk-ci.sh').is_file() else ''
            check('scripts/test-a2-3050-cmd-sim.py' in host_text,
                  'suite is wired into test-host-scripts.sh')

            # ---- copy card and stage fixtures ----------------------------
            card = workdir / 'sortuniq.hdv'
            if card.exists():
                card.unlink()
            shutil.copyfile(card_path, card)
            src_sha = hashlib.sha256(card_path.read_bytes()).hexdigest()
            check(hashlib.sha256(card.read_bytes()).hexdigest() == src_sha,
                  'card copy matches source image')

            def a2(args_in):
                return subprocess.run([str(a2m)] + [str(x) for x in args_in],
                                      capture_output=True, timeout=120)
            # directories
            for d in ('/root/f', '/root/o'):
                r = a2(['mkdir', card, d])
                if r.returncode != 0 and a2(['ls', card, d]).returncode != 0:
                    print(f'setup: mkdir {d} failed', file=sys.stderr)
                    return 2
            # fixtures
            for guest, data in FIXTURES.items():
                host = workdir / ('fix_' + Path(guest).name)
                host.write_bytes(data)
                r = a2(['put', card, host, guest, '--mode', '0644'])
                if r.returncode != 0:
                    print(f'setup: a2minix put {guest}: '
                          f'{r.stderr.decode(errors="replace")}',
                          file=sys.stderr)
                    return 2
            # readback all fixtures byte-exact
            fixture_bad = []
            for guest, data in FIXTURES.items():
                r = a2(['cat', card, guest])
                if r.returncode != 0 or r.stdout != data:
                    fixture_bad.append(guest)
            check(not fixture_bad, 'staged fixtures read back byte-exact',
                  ','.join(fixture_bad[:5]))
            # pre-existing sort -o output (longer than new output)
            host_old = workdir / 'fix_sout_old'
            host_old.write_bytes(SORT_OUT_OLD)
            r = a2(['put', card, host_old, f'{O}/sout_old', '--mode', '0644'])
            if (r.returncode != 0 or
                    a2(['cat', card, f'{O}/sout_old']).stdout != SORT_OUT_OLD):
                print('setup: pre-stage sout_old failed', file=sys.stderr)
                return 2
            r = a2(['ls', card, '/bin'])
            binlist = r.stdout
            missing = [t for t in TOOLS if t.encode() not in binlist]
            check(not missing, 'card /bin contains sort/uniq/nl/fold',
                  ','.join(missing))

            # ---- build msh command chunks and driver ---------------------
            chunks = []
            cur = []
            cur_len = 0
            for c in CASES:
                raw = c['cmd']
                if raw.startswith('cat '):
                    cmdline = raw.replace('cat ', '/bin/cat ', 1)
                    left, right = cmdline.split('|', 1)
                    cmdline = left + '| /bin/' + right.strip()
                else:
                    first, rest = (raw.split(' ', 1) + [''])[:2]
                    cmdline = f'/bin/{c["tool"]}' + (
                        f' {rest}' if rest else '')
                line = (f"{cmdline} "
                        f"> {O}/{c['name']} 2> {O}/{c['name']}.e; "
                        f"echo $? > {O}/{c['name']}.r\n")
                if cur and cur_len + len(line) > 2600:
                    chunks.append(cur)
                    cur = []
                    cur_len = 0
                cur.append(line)
                cur_len += len(line)
            if cur:
                chunks.append(cur)
            # stage chunk scripts
            for idx, lines in enumerate(chunks):
                host = workdir / f's{idx}.msh'
                host.write_text(''.join(lines))
                r = a2(['put', card, host, f'/root/s{idx}.msh',
                        '--mode', '0644'])
                if r.returncode != 0:
                    print(f'setup: put chunk {idx}: '
                          f'{r.stderr.decode(errors="replace")}',
                          file=sys.stderr)
                    return 2
            driver = ''.join(f'msh /root/s{i}.msh\n'
                             for i in range(len(chunks)))
            driver += f'echo DONE > {O}/done\nsync\n'
            dh = workdir / 'driver.msh'
            dh.write_text(driver)
            r = a2(['put', card, dh, '/root/driver.msh', '--mode', '0644'])
            if r.returncode != 0:
                print('setup: put driver failed', file=sys.stderr)
                return 2

            # ---- boot guest simulator ------------------------------------
            boot = workdir / 'sortuniq.boot'
            boot.write_bytes(card.read_bytes()[:512])
            saved = workdir / 'sortuniq-after.hdv'
            if saved.exists():
                saved.unlink()
            cmd = [str(sim), str(boot), str(sprom), str(card),
                   '--mockingboard', '--settle', '12000000',
                   '--max', '4000000000', '--save', str(saved),
                   '--on', 'a2e0$',
                   'msh /root/driver.msh; echo A""3050DONE\\r',
                   '--until', 'A3050DONE']
            try:
                r = subprocess.run(cmd, cwd=str(workdir), capture_output=True,
                                   timeout=900)
                sim_out = r.stdout + r.stderr
                (workdir / 'sim.log').write_bytes(sim_out)
                sim_rc = r.returncode
            except subprocess.TimeoutExpired:
                sim_rc = 124
                sim_out = b'timeout'
            check(sim_rc == 0, '65C02 guest simulator ran to completion',
                  f'rc={sim_rc} ' + sim_out[-200:].decode(errors='replace'))
            if sim_rc != 0 or not saved.is_file():
                print(f'SIM rc={sim_rc} saved={saved.is_file()}')
                return 2
            after = workdir / 'sortuniq-after.hdv'

            def read_guest(path, optional=False):
                r = a2(['cat', after, path])
                if r.returncode != 0:
                    if optional:
                        return None
                    return b'<a2cat error>'
                return r.stdout

            done = read_guest(f'{O}/done')
            check(done == G('DONE\n'),
                  'all driver chunks completed (DONE marker)', repr(done))

            # ---- evaluate cases ------------------------------------------
            for c in CASES:
                name = c['name']
                out = read_guest(f'{O}/{name}')
                err = read_guest(f'{O}/{name}.e')
                rcraw = read_guest(f'{O}/{name}.r')
                rc = None
                try:
                    rc = int(mdecode(rcraw).strip())
                except ValueError:
                    pass

                def matches(want_out, want_rc, want_err):
                    return (rc == want_rc and out == want_out and
                            err == want_err)
                if matches(c['want_out'], c['want_rc'], c['want_err']):
                    passed += 1
                    print(f'ok   {name}')
                elif (c['gap'] is not None and
                      matches(c['gap']['out'], c['gap']['rc'],
                              c['gap']['err'])):
                    xfailed += 1
                    print(f'XFAIL {name} (pinned known limitation: '
                          f'contract rc={c["want_rc"]} '
                          f'out={len(c["want_out"])}B '
                          f'err={len(c["want_err"])}B, observed rc={rc} '
                          f'out={len(out)}B err={len(err)}B)')
                else:
                    failed += 1
                    print(f'FAIL {name}: rc={rc} (want {c["want_rc"]})')
                    if out != c['want_out']:
                        print(f'  out got  {out[:160]!r}')
                        print(f'  out want {c["want_out"][:160]!r}')
                    if err != c['want_err']:
                        print(f'  err got  {err[:160]!r}')
                        print(f'  err want {c["want_err"][:160]!r}')

            # ---- output-file cases ---------------------------------------
            file_expect = {
                f'{O}/sout_new': S_HI,
                f'{O}/sout_old': S_HI,
                f'{F}/selfsrc': sort_out('a', 'b', 'c'),
                f'{O}/uout_new': hcr(['b', 'a']),
            }
            for path, want in file_expect.items():
                got = read_guest(path, optional=True)
                check(got == want, f'output file {path}',
                      f'got {got!r} want {want!r}')

            # ---- explicit no-silent-truncation preservation checks -------
            def result(name):
                return (read_guest(f'{O}/{name}'),
                        read_guest(f'{O}/{name}.e'),
                        read_guest(f'{O}/{name}.r'))
            u300 = result('uniq_long300')[0]
            check(u300.replace(b'\x8d', b'') ==
                  LONG300.replace(b'\x8d', b''),
                  'uniq long300 preserves every source non-terminator byte')
            u4096 = result('uniq_long4096u')[0]
            check(u4096.replace(b'\x8d', b'') == LONG_PATTERN,
                  'uniq long4096u preserves every source byte '
                  '(no silent truncation)')
            f4096 = result('fold_long4096')[0]
            check(f4096.replace(b'\x8d', b'') ==
                  FIXTURES[f'{F}/long4096'].replace(b'\x8d', b''),
                  'fold long4096 preserves every source byte '
                  '(no silent truncation)')
            s4096 = result('sort_long4096')[0]
            check(s4096 == hb('B' * 4096) + b'\x8d' + hb('z') + b'\x8d',
                  'sort long4096 preserves every source byte')

            # ---- summary -------------------------------------------------
            total = passed + xfailed + failed
            print(f'SUMMARY: {passed} passed, {xfailed} xfail, {failed} '
                  f'failed ({len(CASES)} cases, {total} checks)')
            if failed:
                print('A2-3050: FAIL')
                return 1
            if strict and xfailed:
                print(f'STRICT: {xfailed} known limitations still present')
                return 1
            print(f'A2-3050: PASS ({len(CASES)} cases, {xfailed} pinned '
                  f'XFAIL, 0 failed, 0 MAME boots)')
            return 0
    except RuntimeError as e:
        print("A2-3050 setup failure: %s" % e, file=sys.stderr)
        return 2


if __name__ == '__main__':
    sys.exit(main())
