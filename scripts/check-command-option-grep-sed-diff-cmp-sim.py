#!/usr/bin/env python3
"""A2-3033: option-and-encoding suite for the shipped 65C02
/bin/{grep,sed,diff,cmp} on maux-direct-workstation.hdv.

Runs on the HOST: builds msh command chunks against a COPY of the
card in WORKDIR, boots os/maux/a2boot/test/sim.c (the real 65C02
guest), reads back exact stdout/stderr/exit-status/output files from
the saved card image, and compares them to pure-Python oracles and
explicit byte strings.  No MAME boot, no host GNU tool as oracle.

Encoding contract under test:
  * native maux text: high-bit ASCII, $8D line ends;
  * foreign LF ($0A), CR ($0D), CRLF/mixed input: the tools are
    expected to split logical lines and emit exact outputs without
    silent truncation;
  * blank lines, unterminated final lines, long lines (200, 201,
    255, 256, 300, 4096 bytes), file/stdin/pipe, stdout/stderr/exact
    exit codes;
  * every case uses the card's actual /bin binaries (identity is
    asserted against the running card image).

Known shipped limitations (maux 1.0) are pinned as XFAIL findings:
sed/diff keep LF-only/CRLF files as one line and diff's reader
retains CR/LF (grep is fixed by A2-3474 and now splits CR, LF and
CRLF, either polarity, emitting one $8D per matched line),
sed's 255-byte pattern-space truncation on long lines, sed $ address
not matching, grep -H in usage but refused, diff not reading stdin
via -, and
cmp reporting CRLF files as differing at the first CR.  diff's
unterminated-final-line handling has a buffer-bleed bug: the stored
line absorbs following bytes, so an unterminated 'gamma' is reported
as 'gammaalpha'; diff_noeol/diff_noeolEq want the clean '< gamma'
contract and pin the 'gammaalpha' bleed as an XFAIL gap (the bleed
is also visible in the diff_lf/diff_crlf/diff_hicrlf gap pins), and
cmp_noeolEq pins byte-prefix EOF (rc=1, 'cmp: EOF on ...') for a
shorter proper prefix.  A finding
that later gets fixed flips to a normal PASS; --strict fails on any
XFAIL so a fixed tree must update the pins.

A2-3474 adds shipped-grep LF/CR/CRLF conformance cases (mixed
polarities, blank lines, unterminated final lines, 255-byte read
boundary, grep|sed and grep>out && diff pipelines, and directory
operands refused with exit 2).
"""
import hashlib
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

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
    f'{F}/long255': hb('A' * 255) + b'\x8d' + hb('tail') + b'\x8d',
    f'{F}/long300': hb('A' * 300) + b'\x8d' + hb('tail') + b'\x8d',
    f'{F}/two': hcr(['b', 'a']),
    f'{F}/two_b': hcr(['d', 'c']),
}

FIXTURES[f'{F}/hiu2'] = hcr(['alpha','Beta','']) + hb('gamma')
FIXTURES[f'{F}/long512'] = hb('C'*512)+b'\x8d'+hb('tail')+b'\x8d'
FIXTURES[f'{F}/d1'] = hcr(['one','two','three','four','five'])
FIXTURES[f'{F}/d2'] = hcr(['one','TWO','three','four','six'])
FIXTURES[f'{F}/pat'] = hcr(['alpha','gamma'])
FIXTURES[f'{F}/same1'] = hcr(['alpha','Beta','','gamma'])
FIXTURES[f'{F}/bin1'] = bytes(range(256))*2
# A2-3474 line-ending matrix fixtures (grep).
FIXTURES[f'{F}/lfhi'] = hb('alpha\nBeta\n\ngamma\n')
FIXTURES[f'{F}/cro'] = b'alpha\rBeta\r\ralpha\r'
FIXTURES[f'{F}/cr0hi'] = hb('alpha\rBeta\r')
FIXTURES[f'{F}/mixpol'] = (hb('alpha') + b'\r\n' + b'Beta' + b'\x8d\x8a' +
                           b'\r' + b'\x8d' + hb('gamma'))
FIXTURES[f'{F}/blankmix'] = b'\n\r\n\r\r\nalpha\n\n'
FIXTURES[f'{F}/splitcrlf'] = (b'x' * 254 + b'\r\n' + b'y' * 253 +
                              b'\r\n' + b'tail\n')
FIXTURES[f'{F}/unterm_lf'] = b'one\ntwo'
FIXTURES[f'{F}/unterm_cr'] = b'one\rtwo'
FIXTURES[f'{F}/unterm_crlf'] = b'one\r\ntwo'
FIXTURES[f'{F}/alpha_cr'] = hb('alpha') + b'\x8d'
FIXTURES[f'{F}/lowalpha_cr'] = b'alpha\x8d'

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

case('grep_alpha', 'grep', 'grep alpha /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_i', 'grep', 'grep -i alpha /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_v', 'grep', 'grep -v alpha /root/f/hi', b'\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('grep_c', 'grep', 'grep -c alpha /root/f/hi', b'\xb1\x8d', 0, b'')
case('grep_n', 'grep', 'grep -n alpha /root/f/hi', b'\xb1\xba\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_x', 'grep', 'grep -x alpha /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_xa', 'grep', 'grep -x alph /root/f/hi', b'', 1, b'')
case('grep_q', 'grep', 'grep -q alpha /root/f/hi', b'', 0, b'')
case('grep_qmiss', 'grep', 'grep -q zzz /root/f/hi', b'', 1, b'')
case('grep_nomatch', 'grep', 'grep zzz /root/f/hi', b'', 1, b'')
case('grep_l', 'grep', 'grep -l alpha /root/f/hi', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\x8d', 0, b'')
case('grep_F', 'grep', 'grep -F apha /root/f/hi', b'', 1, b'')
case('grep_e', 'grep', 'grep -e alpha /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_e2', 'grep', 'grep -e alpha -e Beta /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d', 0, b'')
case('grep_2pat', 'grep', 'grep alpha Beta /root/f/hi', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xba\xe1\xec\xf0\xe8\xe1\x8d', 2, b'\xe7\xf2\xe5\xf0\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xc2\xe5\xf4\xe1\x8d')
case('grep_f', 'grep', 'grep -f /root/f/pat /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('grep_s', 'grep', 'grep -s alpha /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_H', 'grep', 'grep -H alpha /root/f/hi', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xba\xe1\xec\xf0\xe8\xe1\x8d', 0, b'',
     gap=gap(2, b'', b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe7\xf2\xe5\xf0\xa0\xdb\xad\xe3\xc6\xe9\xec\xee\xf1\xf3\xf6\xf8\xdd\xdb\xad\xe5\xa0\xd2\xc5\xdd\xdb\xad\xe6\xa0\xc6\xdd\xa0\xd2\xc5\xae\xae\x8d'))
case('grep_missing', 'grep', 'grep alpha /root/f/missing', b'', 2, b'\xe7\xf2\xe5\xf0\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\x8d')
case('grep_badopt', 'grep', 'grep -z alpha /root/f/hi', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe7\xf2\xe5\xf0\xa0\xdb\xad\xe3\xc6\xe9\xec\xee\xf1\xf3\xf6\xf8\xdd\xdb\xad\xe5\xa0\xd2\xc5\xdd\xdb\xad\xe6\xa0\xc6\xdd\xa0\xd2\xc5\xae\xae\x8d')
case('grep_e_miss', 'grep', 'grep -e', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe7\xf2\xe5\xf0\xa0\xdb\xad\xe3\xc6\xe9\xec\xee\xf1\xf3\xf6\xf8\xdd\xdb\xad\xe5\xa0\xd2\xc5\xdd\xdb\xad\xe6\xa0\xc6\xdd\xa0\xd2\xc5\xae\xae\x8d')
case('grep_stdin', 'grep', 'grep alpha < /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_pipe', 'grep', 'cat /root/f/hi | grep alpha', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_multi', 'grep', 'grep alpha /root/f/hi /root/f/hi2', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xba\xe1\xec\xf0\xe8\xe1\x8d\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xb2\xba\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_lf', 'grep', 'grep alpha /root/f/lfc', b'alpha\x8d', 0, b'')
case('grep_crlf', 'grep', 'grep alpha /root/f/crlf', b'alpha\x8d', 0, b'')
case('grep_hicrlf', 'grep', 'grep alpha /root/f/hicrlf', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_mix', 'grep', 'grep alpha /root/f/mix', b'\xe1\xec\xf0\xe8\xe1\x8d', 0, b'')
case('grep_noeol', 'grep', 'grep gamma /root/f/hiu', b'\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('grep_empty', 'grep', 'grep alpha /root/f/empty', b'', 1, b'')
case('grep_blankline', 'grep', 'grep -c ^ /root/f/blanks', b'\xb4\x8d', 0, b'')
case('grep_long255', 'grep', 'grep AAAA /root/f/long255', b'\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\x8d', 0, b'')
case('grep_long300', 'grep', 'grep -c A /root/f/long300', b'\xb1\x8d', 0, b'')
case('grep_long512', 'grep', 'grep tail /root/f/long512', b'\xf4\xe1\xe9\xec\x8d', 0, b'')
case('grep_onecr', 'grep', 'grep -c x /root/f/onecr', b'\xb0\x8d', 1, b'')
# A2-3474 shipped-grep CR/LF/CRLF conformance and native pipeline cases.
case('grep_lf_all', 'grep', 'grep -n -e alpha -e gamma /root/f/lfc',
     b'\xb1\xbaalpha\x8d\xb4\xbagamma\x8d', 0, b'')
case('grep_lf_v', 'grep', 'grep -v alpha /root/f/lfc',
     b'Beta\x8d\x8dgamma\x8d', 0, b'')
case('grep_lf_ic', 'grep', 'grep -ic beta /root/f/lfc', b'\xb1\x8d', 0, b'')
case('grep_lf_hi', 'grep', 'grep -n gamma /root/f/lfhi',
     b'\xb4\xba' + hb('gamma') + b'\x8d', 0, b'')
case('grep_lf_hic', 'grep', 'grep -c "" /root/f/lfhi', b'\xb4\x8d', 0, b'')
case('grep_cr_only', 'grep', 'grep alpha /root/f/cro',
     b'alpha\x8dalpha\x8d', 0, b'')
case('grep_cr_onlyc', 'grep', 'grep -c alpha /root/f/cro', b'\xb2\x8d', 0, b'')
case('grep_cr0hi', 'grep', 'grep Beta /root/f/cr0hi',
     hb('Beta') + b'\x8d', 0, b'')
case('grep_hicrlf_n', 'grep', 'grep -n alpha /root/f/hicrlf',
     b'\xb1\xba' + hb('alpha') + b'\x8d', 0, b'')
case('grep_mixpol', 'grep', 'grep -n alpha /root/f/mixpol',
     b'\xb1\xba' + hb('alpha') + b'\x8d', 0, b'')
case('grep_mixpol_c', 'grep', 'grep -c "" /root/f/mixpol', b'\xb5\x8d', 0, b'')
case('grep_mixpol_u', 'grep', 'grep gamma /root/f/mixpol',
     hb('gamma') + b'\x8d', 0, b'')
case('grep_blankmix', 'grep', 'grep -c ^ /root/f/blankmix', b'\xb6\x8d', 0, b'')
case('grep_blankx', 'grep', 'grep -x "" /root/f/blankmix',
     b'\x8d' * 5, 0, b'')
case('grep_unterm_lf', 'grep', 'grep two /root/f/unterm_lf',
     b'two\x8d', 0, b'')
case('grep_unterm_cr', 'grep', 'grep one /root/f/unterm_cr',
     b'one\x8d', 0, b'')
case('grep_unterm_crlf', 'grep', 'grep -n two /root/f/unterm_crlf',
     b'\xb2\xbatwo\x8d', 0, b'')
case('grep_splitcrlf', 'grep', 'grep tail /root/f/splitcrlf',
     b'tail\x8d', 0, b'')
case('grep_splitcrlfx', 'grep', 'grep -c x /root/f/splitcrlf', b'\xb1\x8d', 0, b'')
case('grep_splitcrlfy', 'grep', 'grep -c y /root/f/splitcrlf', b'\xb1\x8d', 0, b'')
case('grep_multilf', 'grep',
     'grep -n gamma /root/f/lfc /root/f/crlf',
     hb('/root/f/lfc:4:') + b'gamma\x8d' + hb('/root/f/crlf:4:') + b'gamma\x8d',
     0, b'')
case('grep_pipe_sed', 'grep',
     'grep alpha /root/f/lfhi | /bin/sed "s/alpha/beta/"',
     hb('beta') + b'\x8d', 0, b'')
# Low-bit content does not match sed's high-bit argv pattern, but the
# native grep emits one $8D-terminated line, so sed passes exactly that
# line through (no raw LF or whole-file bleed).
case('grep_pipe_sedl', 'grep',
     'grep alpha /root/f/lfc | /bin/sed "s/alpha/beta/"',
     b'alpha\x8d', 0, b'')
case('grep_diff_pipe', 'grep',
     'grep alpha /root/f/lfhi > /root/o/gout && /bin/diff /root/o/gout /root/f/alpha_cr',
     b'', 0, b'')
case('grep_diff_pipel', 'grep',
     'grep alpha /root/f/lfc > /root/o/goutl && /bin/diff /root/o/goutl /root/f/lowalpha_cr',
     b'', 0, b'')
case('grep_dir', 'grep', 'grep alpha /root', b'', 2,
     hb('grep: /root: Is a directory') + b'\x8d')
case('grep_sdir', 'grep', 'grep -s alpha /root', b'', 2, b'')
case('grep_fdir', 'grep', 'grep -f /root /root/f/hi', b'', 2,
     hb('grep: /root: Is a directory') + b'\x8d')
case('grep_dir_mix', 'grep', 'grep alpha /root /root/f/hi',
     hb('/root/f/hi') + b'\xba' + hb('alpha') + b'\x8d', 2,
     hb('grep: /root: Is a directory') + b'\x8d')
case('sed_sub', 'sed', 'sed "s/alpha/beta/" /root/f/hi', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_subg', 'sed', 'sed "s/a/X/g" /root/f/hi', b'\xd8\xec\xf0\xe8\xd8\x8d\xc2\xe5\xf4\xd8\x8d\x8d\xe7\xd8\xed\xed\xd8\x8d', 0, b'')
case('sed_sub2', 'sed', 'sed "s/l/L/2" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_amp', 'sed', 'sed "s/alpha/[&]/" /root/f/hi', b'\xdb\xe1\xec\xf0\xe8\xe1\xdd\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_np', 'sed', 'sed -n "/ell/p" /root/f/hi', b'', 0, b'')
case('sed_d', 'sed', 'sed "/Beta/d" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_23d', 'sed', 'sed "2,3d" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_dold', 'sed', 'sed "$d" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d', 0, b'',
     gap=gap(0, b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', b''))
case('sed_2d', 'sed', 'sed "2d" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_p2', 'sed', 'sed -n "2p" /root/f/hi', b'\xc2\xe5\xf4\xe1\x8d', 0, b'')
case('sed_q', 'sed', 'sed "2q" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d', 0, b'')
case('sed_y', 'sed', 'sed "y/abc/ABC/" /root/f/hi', b'\xc1\xec\xf0\xe8\xc1\x8d\xc2\xe5\xf4\xc1\x8d\x8d\xe7\xc1\xed\xed\xc1\x8d', 0, b'')
case('sed_2cmd', 'sed', 'sed "s/alpha/beta/;s/gamma/delta/" /root/f/hi', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe4\xe5\xec\xf4\xe1\x8d', 0, b'')
case('sed_multi', 'sed', 'sed "s/a/X/" /root/f/two /root/f/two_b', b'\xe2\x8d\xd8\x8d\xe4\x8d\xe3\x8d', 0, b'')
case('sed_missing', 'sed', 'sed "s/a/X/" /root/f/missing', b'', 2, b'\xf3\xe5\xe4\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\x8d')
case('sed_badk', 'sed', 'sed "k" /root/f/hi', b'', 2, b'\xf3\xe5\xe4\xba\xa0\xf5\xee\xeb\xee\xef\xf7\xee\xa0\xe3\xef\xed\xed\xe1\xee\xe4\xa0\xee\xe5\xe1\xf2\xa0\xe3\xe8\xe1\xf2\xa0\xb0\x8d')
case('sed_badsub', 'sed', 'sed "s/alpha" /root/f/hi', b'', 2, b'\xf3\xe5\xe4\xba\xa0\xf5\xee\xf4\xe5\xf2\xed\xe9\xee\xe1\xf4\xe5\xe4\xa0\xf3\xac\xa0\xf9\xa0\xef\xf2\xa0\xe1\xe4\xe4\xf2\xe5\xf3\xf3\xa0\xee\xe5\xe1\xf2\xa0\xe3\xe8\xe1\xf2\xa0\xb8\x8d')
case('sed_badopt', 'sed', 'sed -z "s/a/X/" /root/f/hi', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xf3\xe5\xe4\xa0\xdb\xad\xee\xdd\xa0\xf3\xe3\xf2\xe9\xf0\xf4\xa0\xdb\xe6\xe9\xec\xe5\xae\xae\xae\xdd\x8d\xa0\xa0\xa0\xa0\xa0\xa0\xa0\xf3\xe5\xe4\xa0\xdb\xad\xee\xdd\xa0\xdb\xad\xe5\xa0\xf3\xe3\xf2\xe9\xf0\xf4\xdd\xae\xae\xae\xa0\xdb\xad\xe6\xa0\xf3\xe6\xe9\xec\xe5\xdd\xae\xae\xae\xa0\xdb\xe6\xe9\xec\xe5\xae\xae\xae\xdd\x8d')
case('sed_emptyscr', 'sed', 'sed "" /root/f/hi', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_stdin', 'sed', 'sed "s/alpha/beta/" < /root/f/hi', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_pipe', 'sed', 'cat /root/f/hi | sed "s/alpha/beta/"', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'')
case('sed_lf', 'sed', 'sed "s/alpha/beta/" /root/f/lfc', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'',
     gap=gap(0, b'alpha\nBeta\n\ngamma\n\x8d', b''))
case('sed_crlf', 'sed', 'sed "s/alpha/beta/" /root/f/crlf', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'',
     gap=gap(0, b'alpha\x8d\nBeta\x8d\n\x8d\ngamma\x8d\n\x8d', b''))
case('sed_hicrlf', 'sed', 'sed "s/alpha/beta/" /root/f/hicrlf', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\x8d\xe7\xe1\xed\xed\xe1\x8d', 0, b'',
     gap=gap(0, b'\xe2\xe5\xf4\xe1\x8d\x8a\xc2\xe5\xf4\xe1\x8d\x8a\x8d\x8a\xe7\xe1\xed\xed\xe1\x8d\x8a\x8d', b''))
case('sed_mix', 'sed', 'sed "s/alpha/beta/" /root/f/mix', b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\x8d\xe7\xe1\xed\xed\xe1\x8d\xe4\xe5\xec\xf4\xe1\x8d', 0, b'',
     gap=gap(0, b'\xe2\xe5\xf4\xe1\x8d\xc2\xe5\xf4\xe1\n\xe7\xe1\xed\xed\xe1\x8d\x8a\xe4\xe5\xec\xf4\xe1\x8d', b''))
case('sed_noeol', 'sed', 'sed "s/gamma/delta/" /root/f/hiu', b'\xe1\xec\xf0\xe8\xe1\x8d\xc2\xe5\xf4\xe1\x8d\xe4\xe5\xec\xf4\xe1\x8d', 0, b'')
case('sed_empty', 'sed', 'sed "s/a/X/" /root/f/empty', b'', 0, b'')
case('sed_long300', 'sed', 'sed "s/AAA/B/" /root/f/long300', hb('B' + 'A' * 297) + b'\x8d' + hb('tail') + b'\x8d', 0, b'',
     gap=gap(0, b'\xc2\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\xc1\x8d\xf4\xe1\xe9\xec\x8d', b''))
case('sed_long512', 'sed', 'sed "s/tail/end/" /root/f/long512', hb('C' * 512) + b'\x8d' + hb('end') + b'\x8d', 0, b'',
     gap=gap(0, b'\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\xc3\x8d\xe5\xee\xe4\x8d', b''))
case('sed_onecr', 'sed', 'sed "s/a/X/" /root/f/onecr', b'\x8d', 0, b'')
case('sed_nlast', 'sed', 'sed -n "$p" /root/f/hi /root/f/two', b'\xe1\x8d', 0, b'',
     gap=gap(0, b'', b''))
case('diff_same', 'diff', 'diff /root/f/same1 /root/f/hi', b'', 0, b'')
case('diff_norm', 'diff', 'diff /root/f/d1 /root/f/d2', b'\xb2\xe3\xb2\x8d\xbc\xa0\xf4\xf7\xef\x8d\xad\xad\xad\x8d\xbe\xa0\xd4\xd7\xcf\x8d\xb5\xe3\xb5\x8d\xbc\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\x8d\xbe\xa0\xf3\xe9\xf8\x8d', 1, b'')
case('diff_u', 'diff', 'diff -u /root/f/d1 /root/f/d2', b'\xad\xad\xad\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\x8d\xab\xab\xab\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\x8d\xc0\xc0\xa0\xad\xb1\xac\xb5\xa0\xab\xb1\xac\xb5\xa0\xc0\xc0\x8d\xa0\xef\xee\xe5\x8d\xad\xf4\xf7\xef\x8d\xab\xd4\xd7\xcf\x8d\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xe6\xef\xf5\xf2\x8d\xad\xe6\xe9\xf6\xe5\x8d\xab\xf3\xe9\xf8\x8d', 1, b'')
case('diff_c', 'diff', 'diff -c /root/f/d1 /root/f/d2', b'\xaa\xaa\xaa\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\x8d\xad\xad\xad\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\x8d\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\x8d\xaa\xaa\xaa\xa0\xb1\xac\xb5\xa0\xaa\xaa\xaa\xaa\x8d\xa0\xa0\xef\xee\xe5\x8d\xa1\xa0\xf4\xf7\xef\x8d\xa0\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xa0\xe6\xef\xf5\xf2\x8d\xa1\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\xa0\xb1\xac\xb5\xa0\xad\xad\xad\xad\x8d\xa0\xa0\xef\xee\xe5\x8d\xa1\xa0\xd4\xd7\xcf\x8d\xa0\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xa0\xe6\xef\xf5\xf2\x8d\xa1\xa0\xf3\xe9\xf8\x8d', 1, b'')
case('diff_U1', 'diff', 'diff -U 1 /root/f/d1 /root/f/d2', b'\xad\xad\xad\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\x8d\xab\xab\xab\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\x8d\xc0\xc0\xa0\xad\xb1\xac\xb5\xa0\xab\xb1\xac\xb5\xa0\xc0\xc0\x8d\xa0\xef\xee\xe5\x8d\xad\xf4\xf7\xef\x8d\xab\xd4\xd7\xcf\x8d\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xe6\xef\xf5\xf2\x8d\xad\xe6\xe9\xf6\xe5\x8d\xab\xf3\xe9\xf8\x8d', 1, b'')
case('diff_C1', 'diff', 'diff -C 1 /root/f/d1 /root/f/d2', b'\xaa\xaa\xaa\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\x8d\xad\xad\xad\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\x8d\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\xaa\x8d\xaa\xaa\xaa\xa0\xb1\xac\xb5\xa0\xaa\xaa\xaa\xaa\x8d\xa0\xa0\xef\xee\xe5\x8d\xa1\xa0\xf4\xf7\xef\x8d\xa0\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xa0\xe6\xef\xf5\xf2\x8d\xa1\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\xa0\xb1\xac\xb5\xa0\xad\xad\xad\xad\x8d\xa0\xa0\xef\xee\xe5\x8d\xa1\xa0\xd4\xd7\xcf\x8d\xa0\xa0\xf4\xe8\xf2\xe5\xe5\x8d\xa0\xa0\xe6\xef\xf5\xf2\x8d\xa1\xa0\xf3\xe9\xf8\x8d', 1, b'')
case('diff_e', 'diff', 'diff -e /root/f/d1 /root/f/d2', b'\xb5\xe3\x8d\xf3\xe9\xf8\x8d\xae\x8d\xb2\xe3\x8d\xd4\xd7\xcf\x8d\xae\x8d', 1, b'')
case('diff_b', 'diff', 'diff -b /root/f/d1 /root/f/d2', b'\xb2\xe3\xb2\x8d\xbc\xa0\xf4\xf7\xef\x8d\xad\xad\xad\x8d\xbe\xa0\xd4\xd7\xcf\x8d\xb5\xe3\xb5\x8d\xbc\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\x8d\xbe\xa0\xf3\xe9\xf8\x8d', 1, b'')
case('diff_r', 'diff', 'diff -r /root/f/d1 /root/f/d2', b'\xb2\xe3\xb2\x8d\xbc\xa0\xf4\xf7\xef\x8d\xad\xad\xad\x8d\xbe\xa0\xd4\xd7\xcf\x8d\xb5\xe3\xb5\x8d\xbc\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\x8d\xbe\xa0\xf3\xe9\xf8\x8d', 1, b'')
case('diff_missing1', 'diff', 'diff /root/f/missing /root/f/d2', b'', 2, b'\xe4\xe9\xe6\xe6\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\x8d')
case('diff_missing2', 'diff', 'diff /root/f/d1 /root/f/missing', b'', 2, b'\xe4\xe9\xe6\xe6\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\x8d')
case('diff_badopt', 'diff', 'diff -z /root/f/d1 /root/f/d2', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe4\xe9\xe6\xe6\xa0\xdb\xad\xf2\xe2\xdd\xa0\xdb\xad\xe5\xfc\xad\xf5\xfc\xad\xe3\xdd\xa0\xdb\xad\xd5\xa0\xee\xdd\xa0\xdb\xad\xc3\xa0\xee\xdd\xa0\xe6\xb1\xa0\xe6\xb2\x8d')
case('diff_onefile', 'diff', 'diff /root/f/d1', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe4\xe9\xe6\xe6\xa0\xdb\xad\xf2\xe2\xdd\xa0\xdb\xad\xe5\xfc\xad\xf5\xfc\xad\xe3\xdd\xa0\xdb\xad\xd5\xa0\xee\xdd\xa0\xdb\xad\xc3\xa0\xee\xdd\xa0\xe6\xb1\xa0\xe6\xb2\x8d')
case('diff_lf', 'diff', 'diff /root/f/lfc /root/f/hi', b'', 0, b'',
     gap=gap(1, b'\xb1\xe3\xb1\xac\xb4\x8d\xbc\xa0alpha\nBeta\n\ngamma\n\xe1\xec\xf0\xe8\xe1\x8d\xad\xad\xad\x8d\xbe\xa0\xe1\xec\xf0\xe8\xe1\x8d\xbe\xa0\xc2\xe5\xf4\xe1\x8d\xbe\xa0\x8d\xbe\xa0\xe7\xe1\xed\xed\xe1\x8d', b''))
case('diff_crlf', 'diff', 'diff /root/f/crlf /root/f/hi', b'', 0, b'',
     gap=gap(1, b'\xb1\xe3\xb1\xac\xb4\x8d\xbc\xa0alpha\r\nBeta\r\n\r\ngamma\r\n\xe1\xec\xf0\xe8\xe1\x8d\xad\xad\xad\x8d\xbe\xa0\xe1\xec\xf0\xe8\xe1\x8d\xbe\xa0\xc2\xe5\xf4\xe1\x8d\xbe\xa0\x8d\xbe\xa0\xe7\xe1\xed\xed\xe1\x8d', b''))
case('diff_hicrlf', 'diff', 'diff /root/f/hicrlf /root/f/hi', b'', 0, b'',
     gap=gap(1, b'\xb2\xac\xb5\xe3\xb2\xac\xb4\x8d\xbc\xa0\x8a\xc2\xe5\xf4\xe1\x8d\xbc\xa0\x8a\x8d\xbc\xa0\x8a\xe7\xe1\xed\xed\xe1\x8d\xbc\xa0\x8a\xe1\xec\xf0\xe8\xe1\x8d\xad\xad\xad\x8d\xbe\xa0\xc2\xe5\xf4\xe1\x8d\xbe\xa0\x8d\xbe\xa0\xe7\xe1\xed\xed\xe1\x8d', b''))
case('diff_mixsame', 'diff', 'diff /root/f/mix /root/f/mix', b'', 0, b'')
case('diff_noeol', 'diff', 'diff /root/f/hiu /root/f/hi',
     G('3c3,4\n< gamma\n---\n> \n> gamma\n'), 1, b'',
     gap=gap(1, G('3c3,4\n< gammaalpha\n---\n> \n> gamma\n'), b''))
case('diff_empty', 'diff', 'diff /root/f/empty /root/f/empty', b'', 0, b'')
case('diff_emptyhi', 'diff', 'diff /root/f/empty /root/f/hi', b'\xb0\xe1\xb1\xac\xb4\x8d\xbe\xa0\xe1\xec\xf0\xe8\xe1\x8d\xbe\xa0\xc2\xe5\xf4\xe1\x8d\xbe\xa0\x8d\xbe\xa0\xe7\xe1\xed\xed\xe1\x8d', 1, b'')
case('diff_long', 'diff', 'diff /root/f/long300 /root/f/long300', b'', 0, b'')
case('diff_longdiff', 'diff', 'diff /root/f/long300 /root/f/long512', G('1c1\n< ') + hb('A' * 300) + b'\x8d' + G('---\n> ') + hb('C' * 512) + b'\x8d', 1, b'')
case('diff_stdin', 'diff', 'diff /root/f/d1 - < /root/f/d2', b'\xb2\xe3\xb2\x8d\xbc\xa0\xf4\xf7\xef\x8d\xad\xad\xad\x8d\xbe\xa0\xd4\xd7\xcf\x8d\xb5\xe3\xb5\x8d\xbc\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\x8d\xbe\xa0\xf3\xe9\xf8\x8d', 1, b'',
     gap=gap(2, b'', b'\xe4\xe9\xe6\xe6\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xad\x8d'))
case('diff_dash2', 'diff', 'diff - /root/f/d2 < /root/f/d1', b'\xb2\xe3\xb2\x8d\xbc\xa0\xf4\xf7\xef\x8d\xad\xad\xad\x8d\xbe\xa0\xd4\xd7\xcf\x8d\xb5\xe3\xb5\x8d\xbc\xa0\xe6\xe9\xf6\xe5\x8d\xad\xad\xad\x8d\xbe\xa0\xf3\xe9\xf8\x8d', 1, b'',
     gap=gap(2, b'', b'\xe4\xe9\xe6\xe6\xba\xa0\xe3\xe1\xee\xee\xef\xf4\xa0\xef\xf0\xe5\xee\xa0\xad\x8d'))
case('cmp_same', 'cmp', 'cmp /root/f/same1 /root/f/hi', b'', 0, b'')
case('cmp_diff', 'cmp', 'cmp /root/f/d1 /root/f/d2', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb5\xac\xa0\xec\xe9\xee\xe5\xa0\xb2\x8d', 1, b'')
case('cmp_l', 'cmp', 'cmp -l /root/f/d1 /root/f/d2', b'\xb5\xa0\xb1\xb6\xb4\xa0\xb1\xb2\xb4\x8d\xb6\xa0\xb1\xb6\xb7\xa0\xb1\xb2\xb7\x8d\xb7\xa0\xb1\xb5\xb7\xa0\xb1\xb1\xb7\x8d\xb2\xb0\xa0\xb1\xb4\xb6\xa0\xb1\xb6\xb3\x8d\xb2\xb2\xa0\xb1\xb6\xb6\xa0\xb1\xb7\xb0\x8d\xb2\xb3\xa0\xb1\xb4\xb5\xa0\xb1\xb2\x8d', 1, b'\xe3\xed\xf0\xba\xa0\xc5\xcf\xc6\xa0\xef\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\x8d')
case('cmp_s', 'cmp', 'cmp -s /root/f/d1 /root/f/d2', b'', 1, b'')
case('cmp_ls', 'cmp', 'cmp -l -s /root/f/d1 /root/f/d2', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe3\xed\xf0\xa0\xdb\xad\xec\xa0\xfc\xa0\xad\xf3\xdd\xa0\xe6\xe9\xec\xe5\xb1\xa0\xe6\xe9\xec\xe5\xb2\x8d')
case('cmp_missing1', 'cmp', 'cmp /root/f/missing /root/f/d2', b'', 2, b'\xe3\xed\xf0\xba\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\xba\xa0\xce\xef\xa0\xf3\xf5\xe3\xe8\xa0\xe6\xe9\xec\xe5\xa0\xef\xf2\xa0\xe4\xe9\xf2\xe5\xe3\xf4\xef\xf2\xf9\x8d')
case('cmp_missing2', 'cmp', 'cmp /root/f/d1 /root/f/missing', b'', 2, b'\xe3\xed\xf0\xba\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xed\xe9\xf3\xf3\xe9\xee\xe7\xba\xa0\xce\xef\xa0\xf3\xf5\xe3\xe8\xa0\xe6\xe9\xec\xe5\xa0\xef\xf2\xa0\xe4\xe9\xf2\xe5\xe3\xf4\xef\xf2\xf9\x8d')
case('cmp_badopt', 'cmp', 'cmp -z /root/f/d1 /root/f/d2', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe3\xed\xf0\xa0\xdb\xad\xec\xa0\xfc\xa0\xad\xf3\xdd\xa0\xe6\xe9\xec\xe5\xb1\xa0\xe6\xe9\xec\xe5\xb2\x8d')
case('cmp_onefile', 'cmp', 'cmp /root/f/d1', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe3\xed\xf0\xa0\xdb\xad\xec\xa0\xfc\xa0\xad\xf3\xdd\xa0\xe6\xe9\xec\xe5\xb1\xa0\xe6\xe9\xec\xe5\xb2\x8d')
case('cmp_three', 'cmp', 'cmp /root/f/d1 /root/f/d2 /root/f/hi', b'', 2, b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe3\xed\xf0\xa0\xdb\xad\xec\xa0\xfc\xa0\xad\xf3\xdd\xa0\xe6\xe9\xec\xe5\xb1\xa0\xe6\xe9\xec\xe5\xb2\x8d')
case('cmp_lf', 'cmp', 'cmp /root/f/lfc /root/f/hi', b'', 0, b'')
case('cmp_crlf', 'cmp', 'cmp /root/f/crlf /root/f/hi', b'', 0, b'',
     gap=gap(1, b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe3\xf2\xec\xe6\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb7\xac\xa0\xec\xe9\xee\xe5\xa0\xb2\x8d', b''))
case('cmp_hicrlf', 'cmp', 'cmp /root/f/hicrlf /root/f/hi', b'', 0, b'',
     gap=gap(1, b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xe3\xf2\xec\xe6\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb7\xac\xa0\xec\xe9\xee\xe5\xa0\xb2\x8d', b''))
case('cmp_mix', 'cmp', 'cmp /root/f/mix /root/f/mix', b'', 0, b'')
case('cmp_eof1', 'cmp', 'cmp /root/f/empty /root/f/hi', b'', 1, b'\xe3\xed\xf0\xba\xa0\xc5\xcf\xc6\xa0\xef\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe5\xed\xf0\xf4\xf9\x8d')
case('cmp_eof2', 'cmp', 'cmp /root/f/hi /root/f/empty', b'', 1, b'\xe3\xed\xf0\xba\xa0\xc5\xcf\xc6\xa0\xef\xee\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe5\xed\xf0\xf4\xf9\x8d')
case('cmp_noeol', 'cmp', 'cmp /root/f/hiu /root/f/hi', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xf5\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe8\xe9\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb1\xb2\xac\xa0\xec\xe9\xee\xe5\xa0\xb3\x8d', 1, b'')
case('cmp_empty', 'cmp', 'cmp /root/f/empty /root/f/empty', b'', 0, b'')
case('cmp_long', 'cmp', 'cmp /root/f/long300 /root/f/long300', b'', 0, b'')
case('cmp_longdiff', 'cmp', 'cmp /root/f/long300 /root/f/long512', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xec\xef\xee\xe7\xb3\xb0\xb0\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xec\xef\xee\xe7\xb5\xb1\xb2\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb1\xac\xa0\xec\xe9\xee\xe5\xa0\xb1\x8d', 1, b'')
case('cmp_bindiff1', 'cmp', 'cmp /root/f/bin1 /root/f/bin1', b'', 0, b'')
case('cmp_stdin', 'cmp', 'cmp /root/f/d1 - < /root/f/d2', b'\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb1\xa0\xbc\xf3\xf4\xe4\xe9\xee\xbe\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb5\xac\xa0\xec\xe9\xee\xe5\xa0\xb2\x8d', 1, b'')
case('cmp_dash1', 'cmp', 'cmp - /root/f/d2 < /root/f/d1', b'\xbc\xf3\xf4\xe4\xe9\xee\xbe\xa0\xaf\xf2\xef\xef\xf4\xaf\xe6\xaf\xe4\xb2\xa0\xe4\xe9\xe6\xe6\xe5\xf2\xba\xa0\xe2\xf9\xf4\xe5\xa0\xb5\xac\xa0\xec\xe9\xee\xe5\xa0\xb2\x8d', 1, b'')
case('cmp_helpflag', 'cmp', 'cmp -h /root/f/d1 /root/f/d2', b'\xf5\xf3\xe1\xe7\xe5\xba\xa0\xe3\xed\xf0\xa0\xdb\xad\xec\xa0\xfc\xa0\xad\xf3\xdd\xa0\xe6\xe9\xec\xe5\xb1\xa0\xe6\xe9\xec\xe5\xb2\x8d', 0, b'')
case('grep_iBETA', 'grep', f'grep -i BETA {F}/hi', hb('Beta') + b'\x8d', 0)
case('grep_long512c', 'grep', f'grep -c C {F}/long512', G('1\n'), 0)
case('diff_noeolEq', 'diff', f'diff {F}/hiu2 {F}/hi',
     G('4c4\n< gamma\n---\n> gamma\n'), 1, b'',
     gap=gap(1, G('4c4\n< gammaalpha\n---\n> gamma\n'), b''))
case('cmp_noeolEq', 'cmp', f'cmp {F}/hiu2 {F}/hi', b'', 1,
     G('cmp: EOF on /root/f/hiu2\n'))
case('sed_noeolEq', 'sed', f'sed "s/gamma/delta/" {F}/hiu2', hcr(['alpha','Beta','','delta']), 0)

# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    strict = '--strict' in sys.argv[1:]
    if len(args) != 5:
        print('usage: check-command-option-sort-uniq-nl-fold-sim.py '
              'SIM SPROM WORKDIR CARD ROOT [--strict]', file=sys.stderr)
        return 2
    sim, sprom, workdir, card_path, root = (Path(args[0]).resolve(),
                                            Path(args[1]).resolve(),
                                            Path(args[2]).resolve(),
                                            Path(args[3]).resolve(),
                                            Path(args[4]).resolve())
    workdir.mkdir(parents=True, exist_ok=True)
    a2minix = root / 'build/tools/a2minix'
    passed = failed = xfailed = 0

    def check(ok, name, detail=''):
        nonlocal passed, failed
        if ok:
            passed += 1
            print(f'ok   {name}')
        else:
            failed += 1
            print(f'FAIL {name}' + (f': {detail}' if detail else ''))

    for p in (sim, sprom, a2minix, card_path):
        if not p.is_file():
            print(f'setup: missing {p}', file=sys.stderr)
            return 2
    if not os.access(sim, os.X_OK):
        print(f'setup: not executable {sim}', file=sys.stderr)
        return 2

    # ---- wiring check -----------------------------------------------------
    dw = root / 'scripts/test-direct-workstation.sh'
    dw_text = dw.read_text() if dw.is_file() else ''
    check('scripts/check-command-option-grep-sed-diff-cmp-sim.py' in dw_text and
          '"$W/grepsed"' in dw_text,
          'suite is wired into scripts/test-direct-workstation.sh stage_boot')

    # ---- copy card and stage fixtures ------------------------------------
    card = workdir / 'grepsed.hdv'
    if card.exists():
        card.unlink()
    shutil.copyfile(card_path, card)
    src_sha = hashlib.sha256(card_path.read_bytes()).hexdigest()
    check(hashlib.sha256(card.read_bytes()).hexdigest() == src_sha,
          'card copy matches source image')

    def a2(args_in):
        return subprocess.run([str(a2minix)] + [str(x) for x in args_in],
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
            print(f'setup: a2minix put {guest}: {r.stderr.decode(errors="replace")}',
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
    # card binary presence/identity is checked by test-direct-workstation;
    # here ensure tools exist for the command driver.
    r = a2(['ls', card, '/bin'])
    binlist = r.stdout
    missing = [t for t in ('grep','sed','diff','cmp')
               if t.encode() not in binlist]
    check(not missing, 'card /bin contains grep/sed/diff/cmp', ','.join(missing))

    # ---- build msh command chunks and driver -----------------------------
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
            cmdline = f'/bin/{c["tool"]}' + (f' {rest}' if rest else '')
        line = (f"{cmdline} "
                f"> {O}/{c['name']} 2> {O}/{c['name']}.e; "
                f"echo $? > {O}/{c['name']}.r\n")
        # command text length guard: keep each msh file well under 2600 B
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
        r = a2(['put', card, host, f'/root/s{idx}.msh', '--mode', '0644'])
        if r.returncode != 0:
            print(f'setup: put chunk {idx}: {r.stderr.decode(errors="replace")}',
                  file=sys.stderr)
            return 2
    driver = ''.join(f'msh /root/s{i}.msh\n' for i in range(len(chunks)))
    driver += f'echo DONE > {O}/done\nsync\n'
    dh = workdir / 'driver.msh'
    dh.write_text(driver)
    r = a2(['put', card, dh, '/root/driver.msh', '--mode', '0644'])
    if r.returncode != 0:
        print('setup: put driver failed', file=sys.stderr)
        return 2

    # ---- boot guest simulator ---------------------------------------------
    boot = workdir / 'grepsed.boot'
    boot.write_bytes(card.read_bytes()[:512])
    saved = workdir / 'grepsed-after.hdv'
    if saved.exists():
        saved.unlink()
    cmd = [str(sim), str(boot), str(sprom), str(card), '--mockingboard',
           '--settle', '12000000', '--max', '4000000000', '--save', str(saved),
           '--on', 'a2e0$',
           'msh /root/driver.msh; echo A""3033DONE\\r',
           '--until', 'A3033DONE']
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
    after = workdir / 'grepsed-after.hdv'

    def read_guest(path, optional=False):
        r = a2(['cat', after, path])
        if r.returncode != 0:
            if optional:
                return None
            return b'<a2cat error>'
        return r.stdout

    done = read_guest(f'{O}/done')
    check(done == G('DONE\n'), 'all driver chunks completed (DONE marker)',
          repr(done))

    # ---- evaluate cases ---------------------------------------------------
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
            return (rc == want_rc and out == want_out and err == want_err)
        if matches(c['want_out'], c['want_rc'], c['want_err']):
            passed += 1
            print(f'ok   {name}')
        elif c['gap'] is not None and matches(c['gap']['out'], c['gap']['rc'],
                                              c['gap']['err']):
            xfailed += 1
            print(f'XFAIL {name} (pinned known limitation: '
                  f'contract rc={c["want_rc"]} out={len(c["want_out"])}B '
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


    # ---- explicit no-silent-truncation preservation checks ----------------
    def result(name):
        return read_guest(f'{O}/{name}')
    check(result('grep_long255') == hb('A' * 255) + b'\x8d',
          'grep long255 preserves every source byte')
    check(result('grep_long512') == hb('tail') + b'\x8d',
          'grep long512 finds tail after 512-byte line')
    check(read_guest(f'{O}/gout') == hb('alpha') + b'\x8d',
          'grep > out writes native $8D line for high-bit LF input')
    check(read_guest(f'{O}/goutl') == b'alpha\x8d',
          'grep > out writes native $8D line for low-bit LF input')

    # ---- summary ----------------------------------------------------------
    print(f'SUMMARY: {passed} passed, {xfailed} xfail, {failed} failed '
          f'({len(CASES)} cases)')
    if failed:
        return 1
    if strict and xfailed:
        print(f'STRICT: {xfailed} known limitations still present')
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
