#!/usr/bin/env python3
"""A2-3129: shipped /bin/{mount,umount,sync,df} option/contract coverage (HOST sim).

The oracle is the actual 65C02 binaries on the rebuilt direct-boot workstation
card (build/disks/maux-direct-workstation.hdv), booted in the deterministic
vrEmu6502 direct-boot simulator (os/maux/a2boot/test/sim.c + sp.S).  No host
GNU tools are used as a reference and no card source is modified.

Two disposable card copies are booted (serial console captured with --ssc):

  1. df/sync: every case writes only to /dev/ttya0, so the saved card's Minix
     v2 bitmaps are identical to the filesystem df reported on.  An
     independent Python Minix superblock/bitmap model computes the exact
     expected rows, percentages and -h human strings for every case.
  2. mount/umount: fstab fixtures are written to /etc/fstab in every maux text
     encoding (LF $0A, Apple II CR $8D, ASCII CRLF $0D $0A, Apple II CRLF
     $8D $0A, high-bit maux text), with a staged /etc/mtab sentinel and a
     valid writable unit-2 Minix volume.  Expected results come from an
     independent Python model of the shipped mount_tool.h parser, mount_core.h
     device grammar and the observed Bank-59 attach result.

Observed shipped-card behavior pinned by this suite (do not silently update
these oracles when binaries change; diagnose the change instead):

  * maux_mount()/maux_umount() pass a nested length-prefixed path pointer in
    the 4-byte SYS_VROOT block; the direct kernel copies ops 1/2 into
    PRC_PATHBUF and passes its Main pointer to Bank 59 (A2-3139).  A free
    fixed point attaches: `mount /dev/s7d2 /mnt` returns 0, publishes the
    `/mnt` row, and rewrites /etc/mtab; `mount -t minix2 ...` and
    `mount -a` follow the same path.  An occupied point or already-mounted
    unit is EBUSY (16); mount -a maps attach failures to ENODEV (19).  Root
    and non-point arguments are EINVAL (22).  `umount /mnt` detaches the
    point and rewrites mtab; the root guard and not-mounted diagnostics are
    unchanged.  mount list (op 6) always returns the live table.
  * Mounting unit 2 marks its superblock s_state=0 (rw_mark_dirty); umount
    flushes the data but does not write s_state=1, so the saved unit-2 image
    differs from the original only in that byte until a sync.
  * /etc/fstab is split only on LF $0A by mount -a; mnt_fstab_line() stops at
    ASCII CR $0D and LF $0A, not at Apple II CR $8D.  Thus LF and ASCII CRLF
    parse, while $8D is carried into the last field (breaking noauto) or
    turns a multi-row maux-text fstab into one malformed long row.
  * mnt_fstab_line() ignores the filesystem type field, caps point at 9
    bytes, dev at 19 bytes, rejects 5+ fields, and skips rows whose point is
    `/` or already mounted; an occupied unit on a free point is EBUSY and
    mount -a reports it as ENODEV (19).
  * mount/umount/sync/df write maux text to stdout/stderr: every byte has bit
    7 set and lines end $8D (Apple II CR), never raw LF/CR.  This suite
    asserts that exact raw polarity for every captured command segment.

Checks fail closed: missing card, card tool, local build/bin/maux-llvm
provenance target, sim sources, llvm-mos compiler, card-vs-local drift,
source-card mutation, run-card tool mutation, raw CR/LF in captures, serial
stream corruption, unexpected /etc/mtab contents, unit-2 data changes
beyond the expected s_state marker, or unexpected fsck findings all FAIL
(never SKIP; no A2_ALLOW_SKIP).

usage: python3 -I -B scripts/host-tests.d/test-a3129-cmd-sim.py
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CARD = ROOT / 'build/disks/maux-direct-workstation.hdv'
A2M = ROOT / 'build/tools/a2minix'
VR_SRC = ROOT / 'tools/vendor/vrEmu6502/src'
SIM_C = ROOT / 'os/maux/a2boot/test/sim.c'
SP_S = ROOT / 'os/maux/direct/test/sp.S'
SP_LD = ROOT / 'os/maux/direct/test/sp.ld'
MOS = ROOT / 'toolchains/.install/llvm-mos-repaired/bin/mos-common-clang'
LOCAL_BIN = ROOT / 'build/bin/maux-llvm'
TOOLS = ('mount', 'umount', 'sync', 'df')

PREAMBLE = b'\r\nWozix ttya0 -- press Return\r\n'
DF_MAGIC = 0x2478
MINIX_VALID_FS = 1
DF_USAGE = 'usage: df [-h] [-i] [image]\n'
SYNC_USAGE = 'usage: sync\n'
MOUNT_USAGE = 'usage: mount [-a] [-t minix2] <dev> <dir>\n'
UMOUNT_USAGE = 'usage: umount <dir|dev>\n'
MOUNT_ROW = '/dev/s7d1 on / type minix2 (rw)\n'
UMOUNT_ROOT = 'umount: the root volume cannot be unmounted\n'
MTAB_SENTINEL = b'STAGED-MTAB-SENTINEL\n'
RUN_D = '/root/a3129d'
RUN_M = '/root/a3129m'
FIX_D = RUN_M + '/fx'
BOOT_SLOT = 7


def sha_bytes(data):
    return hashlib.sha256(data).hexdigest()


def sha_file(path):
    return sha_bytes(Path(path).read_bytes())


def run_cmd(argv, *, check=True, timeout=900):
    r = subprocess.run([str(x) for x in argv], capture_output=True, timeout=timeout)
    if check and r.returncode != 0:
        raise RuntimeError('%s rc=%d\n%s\n%s' % (
            ' '.join(map(str, argv)), r.returncode,
            r.stdout.decode('latin-1')[-1500:],
            r.stderr.decode('latin-1')[-1500:]))
    return r


def a2m(*args):
    return run_cmd([A2M, *args])


# --- independent Minix v2 / df model -------------------------------------

def minix_stats(card_path):
    data = Path(card_path).read_bytes()
    sb = data[1024:1024 + 28]
    u16 = lambda o: sb[o] | (sb[o + 1] << 8)
    u32 = lambda o: u16(o) | (u16(o + 2) << 16)
    ninodes = u16(0)
    imap_blocks = u16(4)
    zmap_blocks = u16(6)
    firstdatazone = u16(8)
    log_zone_size = u16(10)
    magic = u16(16)
    state = u16(18)
    zones = u32(20)
    if magic != DF_MAGIC or log_zone_size != 0 or ninodes < 2 or zones == 0:
        raise RuntimeError('run card is not a valid Minix v2 superblock')
    expect_fd = (2 + imap_blocks + zmap_blocks +
                 (ninodes * 64 + 1023) // 1024)
    if firstdatazone != expect_fd or firstdatazone >= zones:
        raise RuntimeError('run card Minix geometry is inconsistent')
    imap = data[2048:2048 + imap_blocks * 1024]
    zmap = data[2048 + imap_blocks * 1024:
                2048 + (imap_blocks + zmap_blocks) * 1024]

    def zero_bits(bitmap, nvalid):
        return sum(1 for i in range(nvalid)
                   if not ((bitmap[i >> 3] >> (i & 7)) & 1))

    return {
        'ninodes': ninodes,
        'imap_blocks': imap_blocks,
        'zmap_blocks': zmap_blocks,
        'firstdatazone': firstdatazone,
        'zones': zones,
        'state': state,
        'free_zones': zero_bits(zmap, 1 + (zones - firstdatazone)),
        'free_inodes': zero_bits(imap, ninodes + 1),
    }


def df_human(kib):
    if kib < 1024:
        return str(kib)
    if kib < 1024 * 1024:
        unit, suffix = 1024, 'K'
    elif kib < 1024 * 1024 * 1024:
        unit, suffix = 1024 * 1024, 'M'
    else:
        unit, suffix = 1024 * 1024 * 1024, 'G'
    return '%d.%d%s' % (kib // unit, ((kib % unit) * 10) // unit, suffix)


def df_rows(stats, path, human=False, inodes_only=False):
    def usage(total, free_n):
        free_n = min(free_n, total)
        used = total - free_n
        pct = (used * 100 + total - 1) // total if total else 0
        return total, used, free_n, pct

    tz, uz, fz, pz = usage(stats['zones'], stats['free_zones'])
    ti, ui, fi, pi = usage(stats['ninodes'], stats['free_inodes'])
    out = ''
    if not inodes_only:
        fmt = (lambda v: df_human(v)) if human else (lambda v: str(v))
        out += ('Filesystem 1K-blocks Used Available Use% Mounted-on\n'
                f'{path} {fmt(tz)} {fmt(uz)} {fmt(fz)} {pz}% {path}\n')
    if inodes_only or not human:
        out += ('MINIX2-inodes Inodes IUsed IFree IUse%\n'
                f'{path} {ti} {ui} {fi} {pi}%\n')
    return out


def cli_help_model(args, reserved_h):
    for a in args:
        if not a.startswith('-'):
            break
        if a == '--':
            break
        if a == '--help':
            return True
        if not reserved_h and a == '-h':
            return True
    return False


DF_EXISTING = {'/', '//', '/mnt', '/mnt/', '/etc/fstab', 'etc/fstab', '/root'}


def df_cli_model(args, stats):
    """Expected rc+output of the shipped df option/path contract."""
    if cli_help_model(args, True):
        return 0, DF_USAGE
    human = inodes = False
    path = None
    ops = 0
    i = 0
    while i < len(args):
        a = args[i]
        if len(a) >= 2 and a[0] == '-' and a[1] != '-':
            for ch in a[1:]:
                if ch == 'h':
                    human = True
                elif ch == 'i':
                    inodes = True
                else:
                    return 2, DF_USAGE
            i += 1
        elif a == '--':
            i += 1
            break
        elif len(a) >= 2 and a[0] == '-':
            return 2, DF_USAGE
        else:
            if ops == 0:
                path = a
            ops += 1
            i += 1
    while i < len(args):
        if ops == 0:
            path = args[i]
        ops += 1
        i += 1
    if ops > 1:
        return 2, DF_USAGE
    if path is None:
        path = '/'                 # /mnt/MINIX absent -> fallback "/" on card
    if path not in DF_EXISTING:
        return 1, f"df: cannot stat '{path}'\n"
    return 0, df_rows(stats, path, human, inodes)


def sync_cli_model(args):
    if cli_help_model(args, False):
        return 0, SYNC_USAGE
    for a in args:
        if not (len(a) == 2 and a[0] == '-' and a[1] == '-'):
            return 2, SYNC_USAGE
    return 0, ''


def pipe_model(inner_rc, inner_out, mode):
    # A shell pipeline's exit status is the last command's: cat/wc succeed
    # even when the left side exits 1 after writing its diagnostic.
    if mode == 'cat':
        return 0, inner_out
    if mode == 'wc -c':
        return 0, '%d\n' % len(inner_out)
    if mode == 'wc -l':
        return 0, '%d\n' % inner_out.count('\n')
    raise ValueError(mode)


# --- independent mount/umount / fstab model ------------------------------

FIXED_POINTS = (b'/', b'/mnt', b'/home')
MNT_POINT_NAMES = ('/', '/mnt', '/home')


def mnt_row_model(unit, slot):
    dev = '/dev/s7d%d' % unit if unit <= 2 else '/dev/s7u%d' % unit
    return '%s on %s type minix2 (rw)\n' % (dev, MNT_POINT_NAMES[slot])


def mount_rows(state):
    return ''.join(mnt_row_model(u, i)
                   for i, u in enumerate(state['units']) if u)


def mxm_parse_dev_model(dev):
    """Return (slot, unit) or None for mount_core.h's device grammar."""
    if not isinstance(dev, bytes):
        dev = dev.encode('latin-1')
    if len(dev) != 9:
        return None
    if dev[:6] != b'/dev/s' or not (ord('1') <= dev[6] <= ord('7')):
        return None
    slot = dev[6] - ord('0')
    if dev[7] == ord('d'):
        if not (ord('1') <= dev[8] <= ord('2')):
            return None
        return slot, dev[8] - ord('0')
    if dev[7] == ord('u'):
        if not (ord('1') <= dev[8] <= ord('8')):
            return None
        return slot, dev[8] - ord('0')
    return None


def mnt_fstab_line_model(line):
    """('skip', None), ('bad', None) or ('entry', dict) as mount_tool.h."""
    fields = []
    f = 0
    n = 0
    start = 0
    for k, c in enumerate(line):
        if c in (0x0d, 0x0a, 0x23):
            break
        if c in (0x20, 0x09):
            if n:
                if f == 4:
                    return 'bad', None
                fields.append((start, n))
                f += 1
                n = 0
            continue
        if not n:
            start = k
        n += 1
    if n:
        if f == 4:
            return 'bad', None
        fields.append((start, n))
        f += 1
    if not f:
        return 'skip', None
    if f < 2 or f > 4:
        return 'bad', None
    if fields[0][1] >= 20 or fields[1][1] >= 10:
        return 'bad', None
    dev = bytes(line[fields[0][0]:fields[0][0] + fields[0][1]])
    point = bytes(line[fields[1][0]:fields[1][0] + fields[1][1]])
    typ = b''
    if f > 2 and fields[2][1] < 8:
        typ = bytes(line[fields[2][0]:fields[2][0] + fields[2][1]])
    noauto = 0
    if f == 4:
        st, ln = fields[3]
        o = line[st:st + ln]
        for k in range(ln):
            if ((k == 0 or o[k - 1] == 0x2c) and k + 6 <= ln and
                    o[k:k + 6] == b'noauto' and
                    (k + 6 == ln or o[k + 6] == 0x2c)):
                noauto = 1
    return 'entry', {'dev': dev, 'point': point, 'type': typ,
                     'noauto': noauto}


def mount_all_model(fstab_bytes, state, missing=False):
    if missing:
        return 1, 'mount: cannot read /etc/fstab (2)\n'
    data = (fstab_bytes or b'')[:512]
    units = state['units']
    rc = 0
    out = ''
    i = 0
    n = len(data)
    while i < n:
        j = i
        while j < n and data[j] != 0x0a:
            j += 1
        kind, e = mnt_fstab_line_model(data[i:j])
        if kind == 'entry' and not e['noauto']:
            parsed = mxm_parse_dev_model(e['dev'])
            point_slot = (FIXED_POINTS.index(e['point'])
                          if e['point'] in FIXED_POINTS else -1)
            if parsed is None or point_slot < 0:
                rc = 1
            elif point_slot == 0 or units[point_slot]:
                pass
            elif parsed[1] in units:
                # An already-mounted unit on a free point is EBUSY in Bank 59;
                # mount_all() replaces errno with ENODEV 19 before printing.
                out += 'mount: cannot mount %s (19)\n' % e['point'].decode('latin-1')
                rc = 1
            elif parsed[1] == 2:
                units[point_slot] = parsed[1]
            else:
                # Only the card's unit-2 volume is attachable here.
                out += 'mount: cannot mount %s (19)\n' % e['point'].decode('latin-1')
                rc = 1
        i = j + 1
    return rc, out


def mount_cli_model(args, state, fstab_bytes, fstab_missing=False):
    if cli_help_model(args, False):
        return 0, MOUNT_USAGE
    argc = len(args) + 1
    if argc == 1:
        return 0, mount_rows(state)
    if argc == 2 and args[0] == '-a':
        return mount_all_model(fstab_bytes, state, fstab_missing)
    if argc == 3:
        dev, d = args[0], args[1]
    elif (argc == 5 and args[0] == '-t' and args[1] == 'minix2'):
        dev, d = args[2], args[3]
    else:
        return 2, MOUNT_USAGE
    parsed = mxm_parse_dev_model(dev)
    if parsed is None or parsed[0] != BOOT_SLOT:
        return 1, f'mount: not a unit of this card: {dev} (22)\n'
    # maux_mkpath canonicalises the relative/trailing path from cwd "/".
    n = d if d.startswith('/') else '/' + d
    while len(n) > 1 and n.endswith('/'):
        n = n[:-1]
    units = state['units']
    if n == '/mnt':
        slot = 1
    elif n == '/home':
        slot = 2
    else:
        return 1, f'mount: cannot mount {d} (22)\n'
    if units[slot] or parsed[1] in units:
        return 1, f'mount: cannot mount {d} (16)\n'
    if parsed[1] != 2:
        return 1, f'mount: cannot mount {d} (19)\n'
    units[slot] = parsed[1]
    return 0, ''


def umount_cli_model(args, state):
    if len(args) != 1:
        return 2, UMOUNT_USAGE
    arg = args[0]
    units = state['units']
    slot = None
    if arg.startswith('/dev/'):
        parsed = mxm_parse_dev_model(arg)
        if parsed is not None and parsed[0] == BOOT_SLOT:
            unit = parsed[1]
            for i in range(3):
                if units[i] == unit:
                    slot = i
    else:
        b = arg.encode('latin-1')
        if b in FIXED_POINTS:
            slot = FIXED_POINTS.index(b)
    if slot is None or not units[slot]:
        return 1, f'umount: not mounted: {arg}\n'
    if slot == 0:
        return 1, UMOUNT_ROOT
    units[slot] = 0
    return 0, ''


# --- fixtures ------------------------------------------------------------

def _ascii(s):
    return s.encode('ascii')


def _hb_all(s):
    return bytes((c | 0x80) for c in s.encode('ascii'))


FSTAB = {
    # Line ending variants: LF (0A), Apple II CR (8D), ASCII CRLF (0D 0A),
    # Apple II CRLF (8D 0A), and full high-bit maux text polarity.
    'lf': b'/dev/s7d2  /mnt  minix2  rw\n/dev/s7d1  /  minix2  rw\n',
    'cr8d': b'/dev/s7d2  /mnt  minix2  rw\x8d/dev/s7d1  /  minix2  rw\x8d',
    'cr8d_text': _hb_all('/dev/s7d2  /mnt  minix2  rw\r/dev/s7d1  /  minix2  rw\r'),
    'crlf': b'/dev/s7d2  /mnt  minix2  rw\r\n/dev/s7d1  /  minix2  rw\r\n',
    'crlf8d': b'/dev/s7d2  /mnt  minix2  rw\x8d\n/dev/s7d1  /  minix2  rw\x8d\n',
    'lf_noauto': b'/dev/s7d2  /mnt  minix2  rw,noauto\n',
    'lf_noauto_space': b'/dev/s7d2  /mnt  minix2  rw noauto\n',
    'lf_noauto_cr8d': b'/dev/s7d2  /mnt  minix2  rw,noauto\x8d',
    'cr8d_noauto': b'/dev/s7d2  /mnt  minix2  noauto\x8d',
    'crlf_noauto': b'/dev/s7d2  /mnt  minix2  rw,noauto\r\n',
    'crlf8d_noauto': b'/dev/s7d2  /mnt  minix2  rw,noauto\x8d\n',
    'lf_noauto_upper': b'/dev/s7d2  /mnt  minix2  rw,NOAUTO\n',
    'noauto_first': b'/dev/s7d2 /mnt minix2 noauto,rw\n',
    'noauto_mid': b'/dev/s7d2 /mnt minix2 rw,noauto,ro\n',
    'noauto_only': b'/dev/s7d2 /mnt minix2 noauto\n',
    'noauto_comma': b'/dev/s7d2 /mnt minix2 rw,noauto,\n',
    'noauto_twice': b'/dev/s7d2 /mnt minix2 noauto,noauto\n',
    'noauto_prefix': b'/dev/s7d2 /mnt minix2 rw,noautox\n',
    'noauto_suffix': b'/dev/s7d2 /mnt minix2 rw,xnoauto\n',
    'noauto_tab': b'/dev/s7d2 /mnt minix2 rw\tnoauto\n',
    'noauto_then_row': b'/dev/s7d2 /mnt minix2 rw,noauto\n/dev/s7d2 /home minix2 rw\n',
    'comment_blank': b'# comment\n\n   \n# /dev/s7d2 /mnt minix2 rw\n/dev/s7d1 / minix2 rw\n',
    'comment_indent': b'   # comment\n/dev/s7d1 / minix2 rw\n',
    'blank_crlf': b'\r\n\r\n/dev/s7d1 / minix2 rw\r\n',
    'row_two': b'/dev/s7d2 /mnt\n/dev/s7d1 / minix2 rw\n',
    'row_five': b'/dev/s7d2 /mnt minix2 rw extra\n/dev/s7d1 / minix2 rw\n',
    'row_extra': b'/dev/s7d2 /mnt minix2 rw extra\n',
    'badrow_then_row': b'x\n/dev/s7d2 /mnt minix2 rw\n',
    'highbit_lf': _hb_all('/dev/s7d2 /mnt minix2 rw\n'),
    'two_lf': b'/dev/s7d2 /mnt minix2 rw\n/dev/s7d3 /home minix2 rw\n',
    'two_cr8d': b'/dev/s7d2 /mnt minix2 rw\x8d/dev/s7d3 /home minix2 rw\x8d',
    'two_cr8d_text': _hb_all('/dev/s7d2 /mnt minix2 rw\r/dev/s7d3 /home minix2 rw\r'),
    'two_crlf': b'/dev/s7d2 /mnt minix2 rw\r\n/dev/s7d3 /home minix2 rw\r\n',
    'two_crlf8d': b'/dev/s7d2 /mnt minix2 rw\x8d\n/dev/s7d3 /home minix2 rw\x8d\n',
    'type_ext2': b'/dev/s7d2 /mnt ext2 rw\n',
    'type_minix': b'/dev/s7d2 /mnt minix rw\n',
    'type_minix2_upper': b'/dev/s7d2 /mnt MINIX2 rw\n',
    'baddev': b'dev/s7d2 /mnt minix2 rw\n',
    'dev_s5d1': b'/dev/s5d1 /mnt minix2 rw\n',
    'dev_s7d0': b'/dev/s7d0 /mnt minix2 rw\n',
    'dev_s7d9': b'/dev/s7d9 /mnt minix2 rw\n',
    'dev_s7u2': b'/dev/s7u2 /mnt minix2 rw\n',
    'rootdup': b'/dev/s7d1 / minix2 rw\n',
    'mnt_twice': b'/dev/s7d2 /mnt minix2 rw\n/dev/s7d2 /mnt minix2 rw\n',
    'mnt_twice_diff': b'/dev/s7d2 /mnt minix2 rw\n/dev/s7d3 /mnt minix2 rw\n',
    'unit_twice': b'/dev/s7d2 /mnt minix2 rw\n/dev/s7d2 /home minix2 rw\n',
    'nonpoint': b'/dev/s7d2 /etc/fstab minix2 rw\n',
    'missingpoint': b'/dev/s7d2 /nope minix2 rw\n',
    'nested': b'/dev/s7d2 /mnt/sub minix2 rw\n',
    'deep': b'/dev/s7d2 /mnt/sub/deep minix2 rw\n',
    'longpoint63': b'/dev/s7d2 /' + b'a' * 62 + b' minix2 rw\n',
    'longpoint64': b'/dev/s7d2 /' + b'a' * 63 + b' minix2 rw\n',
    'longpoint80': b'/dev/s7d2 /' + b'a' * 79 + b' minix2 rw\n',
    'longline': b'/dev/s7d2 /mnt minix2 rw' + b' ' * 200 + b'\n',
    'over512': b'#' + b'x' * 600 + b'\n/dev/s7d2 /mnt minix2 rw\n',
    'tabs': b'/dev/s7d2\t/mnt\tminix2\trw\n',
    'empty': b'',
    'onlycomment': b'# nothing\n',
}


class Case:
    __slots__ = ('desc', 'cmd', 'setup', 'rc', 'out', 'num', 'raw')

    def __init__(self, desc, cmd, setup, rc, out):
        self.desc = desc
        self.cmd = cmd
        self.setup = setup
        self.rc = rc
        self.out = out
        self.num = -1
        self.raw = b''


# --- simulator harness ---------------------------------------------------

def build_harness(work):
    checks = []
    for label, p in (('card', CARD), ('a2minix', A2M), ('sim source', SIM_C),
                     ('vrEmu6502', VR_SRC / 'vrEmu6502.c'),
                     ('sp card source', SP_S), ('sp linker script', SP_LD),
                     ('llvm-mos compiler', MOS)):
        ok = Path(p).is_file()
        if label == 'a2minix' and ok:
            ok = os.access(p, os.X_OK)
        checks.append((ok, f'required {label}: {p}'))
    if not all(ok for ok, _ in checks):
        return None, None, checks
    try:
        sim = work / 'sim'
        run_cmd(['gcc', '-std=gnu99', '-O2', '-DVR_EMU_6502_STATIC',
                 '-I', str(VR_SRC), '-o', str(sim), str(SIM_C),
                 str(VR_SRC / 'vrEmu6502.c')], timeout=300)
        sp = work / 'sp.bin'
        run_cmd([str(MOS), '-mcpu=mos65c02', '-nostdlib', '-T', str(SP_LD),
                 '-o', str(sp), str(SP_S)], timeout=300)
        checks.append((sim.is_file() and sim.stat().st_size > 0,
                       'compiled sim.c + vrEmu6502'))
        checks.append((sp.is_file() and sp.stat().st_size > 0,
                       'compiled sp.S fixture'))
        return sim, sp, checks
    except Exception as e:
        checks.append((False, f'harness build failed: {e}'))
        return None, None, checks


def write_chunks(stage, guest_dir, cases, prefix, marker, max_chunk=1650, max_line=250):
    lines_by_chunk = []
    chunks = []
    cur = []
    cur_bytes = 0
    for c in cases:
        block = []
        if c.setup:
            block.append(c.setup)
        block.append(f'echo X{c.num:03d} > /dev/ttya0')
        block.append(f'{c.cmd} > /dev/ttya0 2>&1')
        block.append(f'echo R{c.num:03d}=$? > /dev/ttya0')
        for ln in block:
            if len(ln) > max_line:
                raise RuntimeError('msh line > %d: %r' % (max_line, ln))
        size = sum(len(ln) + 1 for ln in block)
        if cur and cur_bytes + size > max_chunk:
            chunks.append(cur)
            cur = []
            cur_bytes = 0
        cur.extend(block)
        cur_bytes += size
    if cur:
        chunks.append(cur)
    if not chunks:
        raise RuntimeError('no cases to run')
    for i, lines in enumerate(chunks):
        (stage / f'{prefix}{i}.msh').write_text('\n'.join(lines) + '\n')
    master = '\n'.join(f'msh {guest_dir}/{prefix}{i}.msh'
                       for i in range(len(chunks)))
    master += f'\nsync\necho {marker}\n'
    (stage / 'master.msh').write_text(master + '\n')
    return len(chunks)


def canonical_text_raw(out):
    """Expected raw maux text polarity for normalized output."""
    return bytes(((0x0d if ch == '\n' else ord(ch)) | 0x80)
                 for ch in out)


def parse_serial(raw, cases, label):
    """Return list of (rc, out, raw_segment) or raise on stream corruption."""
    if not raw.startswith(PREAMBLE):
        raise RuntimeError('%s: serial stream lacks ttya0 preamble: %r' %
                           (label, raw[:80]))
    raw_rem = raw[len(PREAMBLE):]
    for idx, b in enumerate(raw_rem):
        if not (b & 0x80):
            raise RuntimeError('%s: raw low-bit byte %02x at %d (raw CR/LF?)' %
                               (label, b, idx))
    norm_chars = []
    for b in raw_rem:
        lo = b & 0x7f
        if lo == 0x0d:
            norm_chars.append('\n')
        elif 0x20 <= lo <= 0x7e:
            norm_chars.append(chr(lo))
        else:
            raise RuntimeError('%s: unexpected maux control byte %02x' %
                               (label, b))
    norm = ''.join(norm_chars)
    pos = 0
    parsed = []
    for c in cases:
        xm = f'X{c.num:03d}\n'
        if not norm.startswith(xm, pos):
            raise RuntimeError('%s: expected %r at stream offset %d, got %r' %
                               (label, xm, pos, norm[pos:pos + 24]))
        out_start = pos + len(xm)
        rm = f'R{c.num:03d}='
        rpos = norm.find(rm, out_start)
        if rpos < 0:
            raise RuntimeError('%s: missing %s for case %s' %
                               (label, rm, c.desc))
        out = norm[out_start:rpos]
        nl = norm.find('\n', rpos)
        if nl < 0:
            raise RuntimeError('%s: unterminated rc marker for %s' %
                               (label, c.desc))
        rc_text = norm[rpos + len(rm):nl]
        if not rc_text.isdigit():
            raise RuntimeError('%s: bad rc %r for %s' %
                               (label, rc_text, c.desc))
        rawseg = raw_rem[out_start:rpos]
        parsed.append((int(rc_text), out, rawseg))
        pos = nl + 1
    if pos != len(norm):
        raise RuntimeError('%s: trailing unparsed serial bytes %r' %
                           (label, norm[pos:pos + 80]))
    if not all((b & 0x80) for b in raw_rem):
        raise RuntimeError('%s: low-bit data in raw stream' % label)
    return parsed


def boot_sim(sim, sp, boot, card, guest_master, until, ssc, saved,
             unit2=None, saved_unit2=None, max_cycles=30000000000, timeout=600):
    cmd = [str(sim), str(boot), str(sp), str(card), '--mockingboard',
           '--settle', '12000000', '--max', str(max_cycles),
           '--ssc', str(ssc), '--save', str(saved)]
    if unit2 is not None:
        cmd += ['--unit2-rw', str(unit2)]
    if saved_unit2 is not None:
        cmd += ['--save-unit2', str(saved_unit2)]
    cmd += ['--on', 'a2e0$', f'msh {guest_master}\r', '--until', until]
    r = run_cmd(cmd, check=False, timeout=timeout)
    out = r.stdout.decode('latin-1') + r.stderr.decode('latin-1')
    if r.returncode != 0 or until not in out:
        raise RuntimeError(f'sim {until} failed rc={r.returncode}:\n' +
                           out[-2000:])
    return r


# --- boot 1: df + sync cases ---------------------------------------------

def make_df_sync_cases(stats):
    cases = []

    def add(desc, cmd, expected):
        rc, out = expected
        cases.append(Case(desc, cmd, '', rc, out))

    df_specs = [
        ('df default', 'df', []),
        ('df /', 'df /', ['/']),
        ('df /mnt', 'df /mnt', ['/mnt']),
        ('df /mnt/', 'df /mnt/', ['/mnt/']),
        ('df //', 'df //', ['//']),
        ('df /etc/fstab', 'df /etc/fstab', ['/etc/fstab']),
        ('df etc/fstab', 'df etc/fstab', ['etc/fstab']),
        ('df /root', 'df /root', ['/root']),
        ('df -h', 'df -h', ['-h']),
        ('df -i', 'df -i', ['-i']),
        ('df -hi', 'df -hi', ['-hi']),
        ('df -ih', 'df -ih', ['-ih']),
        ('df -h -i', 'df -h -i', ['-h', '-i']),
        ('df -i -h', 'df -i -h', ['-i', '-h']),
        ('df / -h', 'df / -h', ['/', '-h']),
        ('df / -i', 'df / -i', ['/', '-i']),
        ('df -h /', 'df -h /', ['-h', '/']),
        ('df -i /', 'df -i /', ['-i', '/']),
        ('df -hh', 'df -hh', ['-hh']),
        ('df -ii', 'df -ii', ['-ii']),
        ('df --', 'df --', ['--']),
        ('df -- /', 'df -- /', ['--', '/']),
        ('df -- -h', 'df -- -h', ['--', '-h']),
        ('df -- --help', 'df -- --help', ['--', '--help']),
        ('df -- -', 'df -- -', ['--', '-']),
        ('df -', 'df -', ['-']),
        ('df /nope', 'df /nope', ['/nope']),
        ('df nope', 'df nope', ['nope']),
        ('df /mnt/MINIX', 'df /mnt/MINIX', ['/mnt/MINIX']),
        ('df ""', 'df ""', ['']),
        ('df /dev/null', 'df /dev/null', ['/dev/null']),
        ('df /dev/s7d1', 'df /dev/s7d1', ['/dev/s7d1']),
        ('df -h /dev/s7d1', 'df -h /dev/s7d1', ['-h', '/dev/s7d1']),
        ('df --help', 'df --help', ['--help']),
        ('df -h --help', 'df -h --help', ['-h', '--help']),
        ('df --help /', 'df --help /', ['--help', '/']),
        ('df --help -i /nope', 'df --help -i /nope', ['--help', '-i', '/nope']),
        ('df / --help', 'df / --help', ['/', '--help']),
        ('df -x', 'df -x', ['-x']),
        ('df --human', 'df --human', ['--human']),
        ('df ---', 'df ---', ['---']),
        ('df / /', 'df / /', ['/', '/']),
        ('df /root etc', 'df /root etc', ['/root', 'etc']),
        ('df -- / -h', 'df -- / -h', ['--', '/', '-h']),
        ('df -x /', 'df -x /', ['-x', '/']),
        ('df -hx', 'df -hx', ['-hx']),
    ]
    for desc, cmd, args in df_specs:
        add(desc, cmd, df_cli_model(args, stats))

    # stdin / pipe / option combined paths
    add('df < /etc/fstab', 'df < /etc/fstab', df_cli_model([], stats))
    add('df -i < /dev/null', 'df -i < /dev/null', df_cli_model(['-i'], stats))
    add('df | wc -l', 'df | wc -l',
        pipe_model(*df_cli_model([], stats), 'wc -l'))
    add('df -i | wc -l', 'df -i | wc -l',
        pipe_model(*df_cli_model(['-i'], stats), 'wc -l'))
    add('df -h | wc -l', 'df -h | wc -l',
        pipe_model(*df_cli_model(['-h'], stats), 'wc -l'))
    add('df | wc -c', 'df | wc -c',
        pipe_model(*df_cli_model([], stats), 'wc -c'))
    add('df -h | wc -c', 'df -h | wc -c',
        pipe_model(*df_cli_model(['-h'], stats), 'wc -c'))
    add('df | cat', 'df | cat', pipe_model(*df_cli_model([], stats), 'cat'))
    add('df -i | cat', 'df -i | cat',
        pipe_model(*df_cli_model(['-i'], stats), 'cat'))

    sync_specs = [
        ('sync', 'sync', []),
        ('sync --', 'sync --', ['--']),
        ('sync -- --', 'sync -- --', ['--', '--']),
        ('sync -h', 'sync -h', ['-h']),
        ('sync --help', 'sync --help', ['--help']),
        ('sync -h x', 'sync -h x', ['-h', 'x']),
        ('sync x -h', 'sync x -h', ['x', '-h']),
        ('sync -x', 'sync -x', ['-x']),
        ('sync -', 'sync -', ['-']),
        ('sync -- -h', 'sync -- -h', ['--', '-h']),
        ('sync -- --help', 'sync -- --help', ['--', '--help']),
        ('sync x', 'sync x', ['x']),
        ('sync --help x', 'sync --help x', ['--help', 'x']),
        ('sync x --help', 'sync x --help', ['x', '--help']),
        ('sync - -h', 'sync - -h', ['-', '-h']),
        ('sync -x --help', 'sync -x --help', ['-x', '--help']),
        ('sync -h -x', 'sync -h -x', ['-h', '-x']),
        ('sync ""', 'sync ""', ['']),
    ]
    for desc, cmd, args in sync_specs:
        add(desc, cmd, sync_cli_model(args))
    add('echo x | sync', 'echo x | sync', sync_cli_model([]))
    add('sync < /etc/fstab', 'sync < /etc/fstab', sync_cli_model([]))
    add('sync | wc -c', 'sync | wc -c',
        pipe_model(*sync_cli_model([]), 'wc -c'))
    add('sync | wc -l', 'sync | wc -l',
        pipe_model(*sync_cli_model([]), 'wc -l'))
    add('sync | cat', 'sync | cat', pipe_model(*sync_cli_model([]), 'cat'))
    return cases


# --- boot 2: mount + umount cases ----------------------------------------

def make_mount_cases():
    cases = []
    state = {'fixture': 'lf', 'missing': False, 'units': [1, 0, 0]}

    def add(desc, cmd, rc, out, setup=None):
        cases.append(Case(desc, cmd, setup or '', rc, out))

    def add_fstab(desc, fixture, cmd='mount -a'):
        if fixture == '__missing__':
            setup = f'rm /etc/fstab >/tmp/setup 2>&1'
            state['fixture'] = None
            state['missing'] = True
        else:
            setup = f'cp {FIX_D}/{fixture} /etc/fstab >/tmp/setup 2>&1'
            state['fixture'] = fixture
            state['missing'] = False
        rc, out = mount_cli_model(['-a'], state, FSTAB.get(fixture),
                                  state['missing'])
        add(desc, cmd, rc, out, setup)

    fstab_order = [
        'lf', 'cr8d', 'cr8d_text', 'crlf', 'crlf8d',
        'lf_noauto', 'lf_noauto_space', 'lf_noauto_cr8d', 'cr8d_noauto',
        'crlf_noauto', 'crlf8d_noauto', 'lf_noauto_upper',
        'noauto_first', 'noauto_mid', 'noauto_only', 'noauto_comma',
        'noauto_twice', 'noauto_prefix', 'noauto_suffix', 'noauto_tab',
        'noauto_then_row', 'comment_blank', 'comment_indent', 'blank_crlf',
        'row_two', 'row_five', 'row_extra', 'badrow_then_row', 'highbit_lf',
        'two_lf', 'two_cr8d', 'two_cr8d_text', 'two_crlf', 'two_crlf8d',
        'type_ext2', 'type_minix', 'type_minix2_upper', 'baddev',
        'dev_s5d1', 'dev_s7d0', 'dev_s7d9', 'dev_s7u2', 'rootdup',
        'mnt_twice', 'mnt_twice_diff', 'unit_twice', 'nonpoint',
        'missingpoint', 'nested', 'deep', 'longpoint63', 'longpoint64',
        'longpoint80', 'longline', 'over512', 'tabs', 'empty', 'onlycomment',
    ]
    for fx in fstab_order:
        add_fstab('mount -a ' + fx, fx)
    add_fstab('mount -a missing fstab', '__missing__')
    add_fstab('mount -a restore lf', 'lf')
    # A second lf pass as the final fstab setup keeps /etc/fstab deterministic.
    add_fstab('mount -a final lf', 'lf')

    # stdin & pipe forms against a known fstab
    add_fstab('mount -a stdin ignored lf', 'lf')
    add('mount stdin ignored', 'mount < /etc/fstab',
        *mount_cli_model([], state, FSTAB[state['fixture']]))
    add('mount -a stdin ignored', 'mount -a < /root/a3129m/fx/lf',
        *mount_cli_model(['-a'], state, FSTAB[state['fixture']]))
    add('mount -a devnull stdin', 'mount -a < /dev/null',
        *mount_cli_model(['-a'], state, FSTAB[state['fixture']]))
    add('echo / | mount -a', 'echo / | mount -a',
        *mount_cli_model(['-a'], state, FSTAB[state['fixture']]))
    add('mount | cat', 'mount | cat',
        *pipe_model(*mount_cli_model([], state, FSTAB[state['fixture']]), 'cat'))
    add('mount | wc -c', 'mount | wc -c',
        *pipe_model(*mount_cli_model([], state, FSTAB[state['fixture']]), 'wc -c'))
    add('mount | wc -l', 'mount | wc -l',
        *pipe_model(*mount_cli_model([], state, FSTAB[state['fixture']]), 'wc -l'))

    mount_cli_specs = [
        ('mount no args', 'mount', []),
        ('mount -h', 'mount -h', ['-h']),
        ('mount --help', 'mount --help', ['--help']),
        ('mount -h extra', 'mount -h x y', ['-h', 'x', 'y']),
        ('mount x -h', 'mount x -h', ['x', '-h']),
        ('mount / --help', 'mount / --help', ['/', '--help']),
        ('mount --help /', 'mount --help /', ['--help', '/']),
        ('mount -t minix2 no args', 'mount -t minix2', ['-t', 'minix2']),
        ('mount -t minix2 dev', 'mount -t minix2 /dev/s7d2',
         ['-t', 'minix2', '/dev/s7d2']),
        ('mount dev dir', 'mount /dev/s7d2 /mnt', ['/dev/s7d2', '/mnt']),
        ('mount dev dir slash', 'mount /dev/s7d2 /mnt/', ['/dev/s7d2', '/mnt/']),
        ('mount dev dir rel', 'mount /dev/s7d2 mnt', ['/dev/s7d2', 'mnt']),
        ('mount dev dir missing', 'mount /dev/s7d2 /nope', ['/dev/s7d2', '/nope']),
        ('mount dev dir file', 'mount /dev/s7d2 /etc/fstab',
         ['/dev/s7d2', '/etc/fstab']),
        ('mount dev dir nested', 'mount /dev/s7d2 /mnt/sub',
         ['/dev/s7d2', '/mnt/sub']),
        ('mount dev root', 'mount /dev/s7d2 /', ['/dev/s7d2', '/']),
        ('mount dev home', 'mount /dev/s7d2 /home', ['/dev/s7d2', '/home']),
        ('mount dev s7u2', 'mount /dev/s7u2 /mnt', ['/dev/s7u2', '/mnt']),
        ('mount dev s7u8', 'mount /dev/s7u8 /mnt', ['/dev/s7u8', '/mnt']),
        ('mount dev s7d1', 'mount /dev/s7d1 /mnt', ['/dev/s7d1', '/mnt']),
        ('mount dev s5d1', 'mount /dev/s5d1 /mnt', ['/dev/s5d1', '/mnt']),
        ('mount dev s7d0', 'mount /dev/s7d0 /mnt', ['/dev/s7d0', '/mnt']),
        ('mount dev s7d9', 'mount /dev/s7d9 /mnt', ['/dev/s7d9', '/mnt']),
        ('mount dev s7u9', 'mount /dev/s7u9 /mnt', ['/dev/s7u9', '/mnt']),
        ('mount dev bad', 'mount s7d2 /mnt', ['s7d2', '/mnt']),
        ('mount dev devb', 'mount /dev/bogus /mnt', ['/dev/bogus', '/mnt']),
        ('mount dev nodir', 'mount /dev/s7d2', ['/dev/s7d2']),
        ('mount extra argv', 'mount /dev/s7d2 /mnt extra',
         ['/dev/s7d2', '/mnt', 'extra']),
        ('mount -x dev dir', 'mount -x /dev/s7d2 /mnt',
         ['-x', '/dev/s7d2', '/mnt']),
        ('mount -t only', 'mount -t', ['-t']),
        ('mount -t ext2', 'mount -t ext2 /dev/s7d2 /mnt',
         ['-t', 'ext2', '/dev/s7d2', '/mnt']),
        ('mount -t ext2 -a', 'mount -t ext2 -a', ['-t', 'ext2', '-a']),
        ('mount -a -t minix2', 'mount -a -t minix2', ['-a', '-t', 'minix2']),
        ('mount -t minix2 -a', 'mount -t minix2 -a', ['-t', 'minix2', '-a']),
        ('mount -a -a', 'mount -a -a', ['-a', '-a']),
        ('mount -a dev dir', 'mount -a /dev/s7d2 /mnt',
         ['-a', '/dev/s7d2', '/mnt']),
        ('mount --', 'mount --', ['--']),
        ('mount -- dev dir', 'mount -- /dev/s7d2 /mnt',
         ['--', '/dev/s7d2', '/mnt']),
        ('mount -', 'mount -', ['-']),
        ('mount -a extra', 'mount -a x', ['-a', 'x']),
        ('mount --help x', 'mount --help x', ['--help', 'x']),
        ('mount -t minix2 dev dir', 'mount -t minix2 /dev/s7d2 /mnt',
         ['-t', 'minix2', '/dev/s7d2', '/mnt']),
    ]
    for desc, cmd, args in mount_cli_specs:
        add(desc, cmd, *mount_cli_model(args, state, FSTAB[state['fixture']]))

    umount_specs = [
        ('umount', 'umount', []),
        ('umount -h', 'umount -h', ['-h']),
        ('umount --help', 'umount --help', ['--help']),
        ('umount -x', 'umount -x', ['-x']),
        ('umount --', 'umount --', ['--']),
        ('umount /', 'umount /', ['/']),
        ('umount /dev/s7d1', 'umount /dev/s7d1', ['/dev/s7d1']),
        ('umount /dev/s7u1', 'umount /dev/s7u1', ['/dev/s7u1']),
        ('umount /dev/s5d1', 'umount /dev/s5d1', ['/dev/s5d1']),
        ('umount /mnt', 'umount /mnt', ['/mnt']),
        ('umount /mnt/', 'umount /mnt/', ['/mnt/']),
        ('umount //mnt', 'umount //mnt', ['//mnt']),
        ('umount mnt', 'umount mnt', ['mnt']),
        ('umount /mnt/.', 'umount /mnt/.', ['/mnt/.']),
        ('umount /mnt/..', 'umount /mnt/..', ['/mnt/..']),
        ('umount /home', 'umount /home', ['/home']),
        ('umount /home/', 'umount /home/', ['/home/']),
        ('umount /mnt/sub', 'umount /mnt/sub', ['/mnt/sub']),
        ('umount /etc/fstab', 'umount /etc/fstab', ['/etc/fstab']),
        ('umount /dev/s7d2', 'umount /dev/s7d2', ['/dev/s7d2']),
        ('umount /dev/s7d3', 'umount /dev/s7d3', ['/dev/s7d3']),
        ('umount /dev/s7u2', 'umount /dev/s7u2', ['/dev/s7u2']),
        ('umount /dev/s7d0', 'umount /dev/s7d0', ['/dev/s7d0']),
        ('umount /dev/s7d9', 'umount /dev/s7d9', ['/dev/s7d9']),
        ('umount /dev/s7u9', 'umount /dev/s7u9', ['/dev/s7u9']),
        ('umount /dev/s7d2/', 'umount /dev/s7d2/', ['/dev/s7d2/']),
        ('umount /dev/bogus', 'umount /dev/bogus', ['/dev/bogus']),
        ('umount /dev/', 'umount /dev/', ['/dev/']),
        ('umount s7d2', 'umount s7d2', ['s7d2']),
        ('umount extra', 'umount /dev/s7d2 extra',
         ['/dev/s7d2', 'extra']),
        ('umount empty', 'umount ""', ['']),
        ('umount -', 'umount -', ['-']),
        ('umount /mnt x', 'umount /mnt x', ['/mnt', 'x']),
        ('umount /dev/s7d2 extra', 'umount /dev/s7d2 extra',
         ['/dev/s7d2', 'extra']),
    ]
    for desc, cmd, args in umount_specs:
        add(desc, cmd, *umount_cli_model(args, state))

    add('umount stdin ignored', 'umount < /etc/fstab',
        *umount_cli_model([], state))
    add('echo /mnt | umount', 'echo /mnt | umount',
        *umount_cli_model([], state))
    add('umount /mnt 2>&1 | wc -c', 'umount /mnt 2>&1 | wc -c',
        *pipe_model(*umount_cli_model(['/mnt'], state), 'wc -c'))
    add('umount / 2>&1 | wc -c', 'umount / 2>&1 | wc -c',
        *pipe_model(*umount_cli_model(['/'], state), 'wc -c'))
    add('umount /dev/s7d1 2>&1 | wc -c', 'umount /dev/s7d1 2>&1 | wc -c',
        *pipe_model(*umount_cli_model(['/dev/s7d1'], state), 'wc -c'))
    add('umount /mnt 2>&1 | cat', 'umount /mnt 2>&1 | cat',
        *pipe_model(*umount_cli_model(['/mnt'], state), 'cat'))
    add('umount / 2>&1 | cat', 'umount / 2>&1 | cat',
        *pipe_model(*umount_cli_model(['/'], state), 'cat'))
    return cases, state


# --- suite driver --------------------------------------------------------

def main():
    failures = []
    checks = 0
    cmd_cases = 0
    chunks = 0
    artifacts = 0

    def ok(desc):
        nonlocal checks
        checks += 1
        print('ok   [case] %s' % desc)

    def bad(desc, detail=''):
        nonlocal checks
        checks += 1
        failures.append(desc)
        print('FAIL [case] %s%s' % (desc, (' :: ' + detail) if detail else ''))

    def art_ok(desc):
        nonlocal checks, artifacts
        checks += 1
        artifacts += 1
        print('ok   [artifact] %s' % desc)

    def art_bad(desc, detail=''):
        nonlocal checks, artifacts
        checks += 1
        artifacts += 1
        failures.append(desc)
        print('FAIL [artifact] %s%s' % (
            desc, (' :: ' + detail) if detail else ''))

    with tempfile.TemporaryDirectory(prefix='a2-3129-') as td:
        work = Path(td)
        if not CARD.is_file():
            print('FAIL: missing card %s (build the workstation image first)' % CARD)
            return 1
        if not A2M.is_file() or not os.access(A2M, os.X_OK):
            print('FAIL: missing executable a2minix %s' % A2M)
            return 1

        card_before = sha_file(CARD)
        card_bytes = CARD.stat().st_size
        print(f'card: {CARD} ({card_bytes} B, sha256 {card_before})')

        # Required shipped binaries and local provenance targets.
        card_tools = {}
        for tool in TOOLS:
            r = subprocess.run([str(A2M), 'cat', str(CARD), '/bin/' + tool],
                               capture_output=True)
            local = LOCAL_BIN / (tool + '.bin')
            if r.returncode != 0 or not r.stdout:
                art_bad(f'shipped /bin/{tool} present on card',
                        f'a2minix cat rc={r.returncode}')
                continue
            data = r.stdout
            card_tools[tool] = data
            local_ok = local.is_file()
            local_data = local.read_bytes() if local_ok else b''
            card_sha = sha_bytes(data)
            local_sha = sha_bytes(local_data) if local_ok else '(missing)'
            if not local_ok:
                art_bad(f'/bin/{tool} provenance target {local}',
                        'missing local target')
            elif card_sha != local_sha:
                art_bad(f'/bin/{tool} card == local target',
                        f'card {card_sha} != local {local_sha}')
            else:
                art_ok(f'/bin/{tool} present {len(data)} B sha256 {card_sha} '
                       f'(matches local target)')

        if len(card_tools) != len(TOOLS):
            print('FAIL: required shipped tools missing from card: %s' %
                  sorted(set(TOOLS) - set(card_tools)))
            return 1

        sim, sp, hchecks = build_harness(work)
        for good, desc in hchecks:
            if good:
                art_ok(desc)
            else:
                art_bad(desc)
        if sim is None or sp is None:
            print('A2-3129: FAIL (harness build failed)')
            return 1

        try:
            fsck0 = subprocess.run([str(A2M), 'fsck', str(CARD)],
                                   capture_output=True, text=True)
            if fsck0.returncode == 0 and 'clean' in fsck0.stdout.lower():
                art_ok('source card a2minix fsck clean')
            else:
                art_bad('source card a2minix fsck clean',
                        f'rc={fsck0.returncode} {fsck0.stdout!r}')
        except Exception as e:
            art_bad('source card a2minix fsck clean', str(e))

        boot = work / 'boot.bin'
        boot.write_bytes(CARD.read_bytes()[:512])

        # ---------------- boot 1: df + sync ----------------
        run_d = work / 'df-run.hdv'
        shutil.copyfile(CARD, run_d)
        stage_d = work / 'stage-d'
        stage_d.mkdir()

        # Need saved card model before building df expectations; the stage
        # scripts are written first, then run, then the model is read from
        # the saved card, then expectations are checked against captured
        # output.  Build cases with a placeholder stats first to get num ids.
        placeholder = {'zones': 16384, 'free_zones': 12320,
                       'ninodes': 1024, 'free_inodes': 600}
        df_cases = make_df_sync_cases(placeholder)
        for i, c in enumerate(df_cases):
            c.num = i
        d_chunks = write_chunks(stage_d, RUN_D, df_cases, 'd', 'A2D3129DONE', max_chunk=1650)
        a2m('populate', run_d, stage_d, '--dest', RUN_D,
            '--mode', '0755', '--exec-aux', '0x0800')
        ssc_d = work / 'df-serial.bin'
        saved_d = work / 'df-saved.hdv'
        boot_sim(sim, sp, boot, run_d, RUN_D + '/master.msh',
                 'A2D3129DONE', ssc_d, saved_d, max_cycles=20000000000,
                 timeout=600)
        stats = minix_stats(saved_d)
        print(f'df card model: zones={stats["zones"]} free_zones={stats["free_zones"]} '
              f'used_zones={stats["zones"] - stats["free_zones"]} '
              f'ninodes={stats["ninodes"]} free_inodes={stats["free_inodes"]} '
              f'used_inodes={stats["ninodes"] - stats["free_inodes"]} '
              f'state={stats["state"]}')
        df_cases = make_df_sync_cases(stats)
        for i, c in enumerate(df_cases):
            c.num = i
        if d_chunks != len(
                [ln for ln in (stage_d / 'master.msh').read_text().splitlines()
                 if ln.startswith('msh ')]):
            raise RuntimeError('internal df chunk count mismatch')
        parsed_d = parse_serial(ssc_d.read_bytes(), df_cases, 'df/sync')
        for c, (rc, out, rawseg) in zip(df_cases, parsed_d):
            want_raw = canonical_text_raw(out)
            detail = ''
            if rc != c.rc:
                detail = f'rc got {rc} want {c.rc}'
            elif out != c.out:
                detail = f'out got {out!r} want {c.out!r}'
            elif rawseg != want_raw:
                detail = (f'raw polarity got {rawseg[:80]!r} '
                          f'want {want_raw[:80]!r}')
            if detail:
                bad(c.desc, detail)
            else:
                ok(c.desc)
            c.raw = rawseg
            cmd_cases += 1
        chunks += d_chunks
        art_ok('df/sync serial stream consumed exactly '
               f'({len(parsed_d)} cases, raw bit7/$8D text polarity)')

        # saved df card checks
        try:
            fsck_d = subprocess.run([str(A2M), 'fsck', str(saved_d)],
                                    capture_output=True, text=True)
            if fsck_d.returncode == 0 and 'clean' in fsck_d.stdout.lower():
                art_ok('df/sync saved run card a2minix fsck clean')
            else:
                art_bad('df/sync saved run card a2minix fsck clean',
                        f'rc={fsck_d.returncode} {fsck_d.stdout!r}')
        except Exception as e:
            art_bad('df/sync saved run card a2minix fsck clean', str(e))
        if stats['state'] == MINIX_VALID_FS:
            art_ok('df/sync final sync leaves MINIX_VALID_FS state')
        else:
            art_bad('df/sync final sync leaves MINIX_VALID_FS state',
                    f'state={stats["state"]}')

        # ---------------- unit-2 volume + boot 2 ----------------
        u2 = work / 'u2.minix'
        a2m('mkfs', '-2', '-n', '30', '-i', '256', '-z', '4096', u2)
        btxt = work / 'b.txt'
        btxt.write_bytes(b'second volume\n')
        a2m('put', u2, btxt, '/b.txt', '--mode', '0644')
        a2m('mkdir', u2, '/sub', '--mode', '0755')
        stxt = work / 's.txt'
        stxt.write_bytes(b'subfile\n')
        a2m('put', u2, stxt, '/sub/s.txt', '--mode', '0644')
        u2_before = sha_file(u2)
        u2_before_bytes = u2.read_bytes()

        run_m = work / 'mount-run.hdv'
        shutil.copyfile(CARD, run_m)
        stage_m = work / 'stage-m'
        stage_m.mkdir()
        fxdir = stage_m / 'fx'
        fxdir.mkdir()
        for name, data in FSTAB.items():
            (fxdir / name).write_bytes(data)
        mount_cases, final_state = make_mount_cases()
        for i, c in enumerate(mount_cases):
            c.num = i
        m_chunks = write_chunks(stage_m, RUN_M, mount_cases, 'm', 'A2M3129DONE', max_chunk=1650)
        a2m('populate', run_m, stage_m, '--dest', RUN_M,
            '--mode', '0755', '--exec-aux', '0x0800')
        sent = work / 'mtab-sentinel'
        sent.write_bytes(MTAB_SENTINEL)
        a2m('put', run_m, sent, '/etc/mtab', '--mode', '0644')

        ssc_m = work / 'mount-serial.bin'
        saved_m = work / 'mount-saved.hdv'
        saved_u2 = work / 'u2-saved.minix'
        boot_sim(sim, sp, boot, run_m, RUN_M + '/master.msh',
                 'A2M3129DONE', ssc_m, saved_m, unit2=u2,
                 saved_unit2=saved_u2, max_cycles=30000000000, timeout=600)
        parsed_m = parse_serial(ssc_m.read_bytes(), mount_cases, 'mount/umount')
        for c, (rc, out, rawseg) in zip(mount_cases, parsed_m):
            want_raw = canonical_text_raw(out)
            detail = ''
            if rc != c.rc:
                detail = f'rc got {rc} want {c.rc}'
            elif out != c.out:
                detail = f'out got {out!r} want {c.out!r}'
            elif rawseg != want_raw:
                detail = (f'raw polarity got {rawseg[:80]!r} '
                          f'want {want_raw[:80]!r}')
            if detail:
                bad(c.desc, detail)
            else:
                ok(c.desc)
            c.raw = rawseg
            cmd_cases += 1
        chunks += m_chunks
        art_ok('mount/umount serial stream consumed exactly '
               f'({len(parsed_m)} cases, raw bit7/$8D text polarity)')

        # saved mount card + unit2 checks
        try:
            fsck_m = subprocess.run([str(A2M), 'fsck', str(saved_m)],
                                    capture_output=True, text=True)
            if fsck_m.returncode == 0 and 'clean' in fsck_m.stdout.lower():
                art_ok('mount/umount saved run card a2minix fsck clean')
            else:
                art_bad('mount/umount saved run card a2minix fsck clean',
                        f'rc={fsck_m.returncode} {fsck_m.stdout!r}')
        except Exception as e:
            art_bad('mount/umount saved run card a2minix fsck clean', str(e))
        try:
            mstats = minix_stats(saved_m)
            if mstats['state'] == MINIX_VALID_FS:
                art_ok('mount/umount final sync leaves MINIX_VALID_FS state')
            else:
                art_bad('mount/umount final sync leaves MINIX_VALID_FS state',
                        f'state={mstats["state"]}')
        except Exception as e:
            art_bad('mount/umount final sync leaves MINIX_VALID_FS state', str(e))
        try:
            r_mtab = subprocess.run([str(A2M), 'cat', str(saved_m), '/etc/mtab'],
                                    capture_output=True)
            want_mtab = MOUNT_ROW.encode('ascii')
            if r_mtab.returncode == 0 and r_mtab.stdout == want_mtab:
                art_ok('/etc/mtab rewritten to the root-only row after mount/umount')
            else:
                art_bad('/etc/mtab rewritten to the root-only row after mount/umount',
                        f'rc={r_mtab.returncode} got={r_mtab.stdout!r}')
        except Exception as e:
            art_bad('/etc/mtab rewritten to the root-only row after mount/umount',
                    str(e))
        want_fstab = FSTAB[final_state['fixture']]
        try:
            r_fstab = subprocess.run([str(A2M), 'cat', str(saved_m), '/etc/fstab'],
                                     capture_output=True)
            if r_fstab.returncode == 0 and r_fstab.stdout == want_fstab:
                art_ok('/etc/fstab final fixture unchanged by mount/umount')
            else:
                art_bad('/etc/fstab final fixture unchanged by mount/umount',
                        f'rc={r_fstab.returncode} got={r_fstab.stdout[:80]!r}')
        except Exception as e:
            art_bad('/etc/fstab final fixture unchanged by mount/umount', str(e))
        try:
            saved_u2_bytes = saved_u2.read_bytes() if saved_u2.is_file() else b''
            fsck_u = subprocess.run([str(A2M), 'fsck', str(saved_u2)],
                                    capture_output=True, text=True)
            fsck_text = fsck_u.stdout + fsck_u.stderr
            state_off = 1024 + 18            # Minix v2 superblock s_state
            same_rest = (len(saved_u2_bytes) == len(u2_before_bytes) and
                         saved_u2_bytes[:state_off] == u2_before_bytes[:state_off] and
                         saved_u2_bytes[state_off + 2:] == u2_before_bytes[state_off + 2:])
            dirty_only = (u2_before_bytes[state_off:state_off + 2] == b'\x01\x00' and
                          saved_u2_bytes[state_off:state_off + 2] == b'\x00\x00' and
                          fsck_u.returncode == 1 and
                          'found 1 problem(s)' in fsck_text and
                          's_state=0' in fsck_text)
            clean_copy = work / 'u2-state-clean.minix'
            clean_copy.write_bytes(saved_u2_bytes[:state_off] +
                                   u2_before_bytes[state_off:state_off + 2] +
                                   saved_u2_bytes[state_off + 2:])
            fsck_c = subprocess.run([str(A2M), 'fsck', str(clean_copy)],
                                    capture_output=True, text=True)
            clean_ok = (fsck_c.returncode == 0 and
                        'clean' in fsck_c.stdout.lower())
            if same_rest and dirty_only and clean_ok:
                art_ok('unit-2 data unchanged; only the mounted s_state=0 '
                       'dirty marker remains (clean after restoring s_state=1)')
            else:
                art_bad('unit-2 data unchanged; only the mounted s_state=0 '
                        'dirty marker remains (clean after restoring s_state=1)',
                        f'rc={fsck_u.returncode} same_rest={same_rest} '
                        f'dirty_only={dirty_only} clean_ok={clean_ok} '
                        f'got={fsck_text!r}')
        except Exception as e:
            art_bad('unit-2 data unchanged; only the mounted s_state=0 '
                    'dirty marker remains (clean after restoring s_state=1)',
                    str(e))

        # run-card tool bytes unchanged in both copies
        for label, saved in (('df/sync', saved_d), ('mount', saved_m)):
            for tool in TOOLS:
                r = subprocess.run([str(A2M), 'cat', str(saved), '/bin/' + tool],
                                   capture_output=True)
                if r.returncode == 0 and r.stdout == card_tools[tool]:
                    art_ok(f'{label} run-card /bin/{tool} bytes unchanged')
                else:
                    art_bad(f'{label} run-card /bin/{tool} bytes unchanged',
                            f'rc={r.returncode} size={len(r.stdout)}')

        # source card immutable
        card_after = sha_file(CARD)
        if card_after == card_before:
            art_ok('source card sha256 unchanged by both boots')
        else:
            art_bad('source card sha256 unchanged by both boots',
                    f'{card_before} -> {card_after}')

    print(f'command cases: {cmd_cases}, chunks: {chunks}, '
          f'artifact checks: {artifacts}, total checks: {checks}, '
          f'failures: {len(failures)}')
    if failures:
        for f in failures:
            print('FAILED: ' + f)
        print(f'A2-3129: FAIL ({len(failures)} failed of {checks} checks)')
        return 1
    print(f'A2-3129: PASS ({checks} checks: {cmd_cases} command cases in '
          f'{chunks} msh chunks + {artifacts} artifact checks; shipped '
          f'/bin/mount,umount,sync,df on {CARD.name})')
    return 0


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except Exception as e:
        print(f'A2-3129: ERROR: {e}', file=sys.stderr)
        raise
