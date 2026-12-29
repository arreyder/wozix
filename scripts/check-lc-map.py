#!/usr/bin/env python3
"""A2-933: the Language Card's $E000-$FFFF has three tenants and their ranges must not meet.

  COPYIN_LC   the kernel's COPYIN_ENTRY routine (A2-909), at K_COPYIN_LC, which patches its own
              operands: __init copies one page of it (copy_lc), so it owns [K_COPYIN_LC, +$100)
  the arena   /lib/drv images (A2-929): DRV_PAGE in direct.s, DRV_BASE in drv/drv.inc, the start
              in drv/drv.cfg, up to DRV_TOP
  LSEG2       $D000-$D3FF in bank 2 (A2-964, below KSEG)
  KSEG        $D400-$DFFF in bank 2 (below $E000)

and the vectors at $FFFA and the RTS at $FF58 that __init writes are above the arena's $FF00.
When built artifacts are present, this also checks the staged COPYIN bytes,
the zero-initialized socket ABI, and the matching main-memory payload in A2K1.

  python3 -I -B scripts/check-lc-map.py
"""
import argparse
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def num(text, name, src):
    m = re.search(r'^%s\s*=\s*(\$[0-9A-Fa-f]+|\d+)' % name, text, re.M)
    if not m:
        sys.exit('check-lc-map: no %s in %s' % (name, src))
    v = m[1]
    return int(v[1:], 16) if v.startswith('$') else int(v)


def staged_lc_payload(image, stage, size):
    """Find the single main segment covering the LC staging range."""
    # Version 1 = main/aux only; version 2 may carry LC bank 1 segments
    # (A2-1085); version 3 (A2-1108) makes the aux banks top-relative;
    # version 4 (A2-4230) adds the dedicated KEXT bank.  All are ignored
    # here: this function wants the main LC staging.
    if len(image) < 512 or image[:4] != b'A2K1' or image[4] not in (1, 2, 3, 4) \
            or not 1 <= image[5] <= 12:
        raise ValueError('invalid A2K1 header')
    offset = 512
    payload = None
    for index in range(image[5]):
        kind, _, address, length = struct.unpack_from('<BBHH', image, 16 + 8 * index)
        if not length or offset + length > len(image):
            raise ValueError('truncated or empty A2K1 segment')
        if kind == 0 and address < stage + size and stage < address + length:
            if payload is not None or not address <= stage <= stage + size <= address + length:
                raise ValueError('overlapping or partial A2K1 LC staging segment')
            start = offset + stage - address
            payload = image[start:start + size]
        offset += (length + 511) & ~511
    if payload is None:
        raise ValueError('no main A2K1 segment covers LC staging')
    return payload


def audit_staged_lc(obj, stage, lc_at, lc_len):
    page = (obj / 'copyin.page').read_bytes()
    core = (obj / 'copyin.lc').read_bytes()
    bulk = (obj / 'bulkio.lc').read_bytes()
    if len(page) != 512 or not 0 < len(core) <= lc_len or not 0 < len(bulk) <= 256:
        raise ValueError('invalid COPYIN or bulk I/O staging extent')
    if not page.startswith(core) or page[256:] != bulk.ljust(256, b'\0'):
        raise ValueError('staged LC bytes disagree with the linked COPYIN or bulk I/O image')
    socket_offset = 0xE0C0 - lc_at
    if not len(core) <= socket_offset < 256:
        raise ValueError('linked COPYIN reaches the $E0C0 socket ABI')
    for offset in range(socket_offset, 256):
        if page[offset]:
            raise ValueError('staged COPYIN bytes encroach on the socket ABI at $%04X'
                             % (lc_at + offset))
    image = (obj / 'maux.a2k').read_bytes()
    if staged_lc_payload(image, stage, len(page)) != page:
        raise ValueError('A2K1 LC staging bytes disagree with copyin.page')
    tail_used = len(page[len(core):socket_offset].rstrip(b'\0'))
    print('check-lc-map: staged COPYIN tail uses %d of %d bytes; socket ABI clear'
          % (tail_used, socket_offset - len(core)))


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--obj-dir', type=Path, help='audit this built direct object directory')
args = parser.parse_args()
obj = args.obj_dir or ROOT / 'build/direct/obj'

direct = (ROOT / 'os/maux/direct/direct.s').read_text()
inc = (ROOT / 'os/maux/direct/drv/drv.inc').read_text()
cfg = (ROOT / 'os/maux/direct/drv/drv.cfg').read_text()
kbind = obj / 'kbind.inc'
copyin = (ROOT / 'os/maux/direct/copyin.cfg').read_text()

lc_at = num(kbind.read_text(), 'K_COPYIN_LC', 'kbind.inc') if kbind.exists() else \
    int(re.search(r'start = \$([0-9A-Fa-f]+)', copyin)[1], 16)
lc_cfg = int(re.search(r'start = \$([0-9A-Fa-f]+)', copyin)[1], 16)
lc_len = num(direct, 'LC_LEN', 'direct.s')
drv_page = num(direct, 'DRV_PAGE', 'direct.s') << 8
drv_base = num(inc, 'DRV_BASE', 'drv.inc')
drv_top = num(inc, 'DRV_TOP', 'drv.inc')
# drv.cfg takes the start from the command line (A2-949): the default is in the build script,
# a driver's own in its "; link: $XXXX" line, and the arena ends where the cfg says
builder = (ROOT / 'scripts/build-direct-drivers.sh').read_text()
drv_cfg = int(re.search(r'\$\{base:-([0-9A-Fa-f]{4})\}', builder)[1], 16)
m = re.search(r'start = %S, size = \$([0-9A-Fa-f]+) - %S', cfg)
if not m:
    sys.exit('check-lc-map: drv.cfg is not "start = %S, size = $XXXX - %S"')
drv_size = int(m[1], 16) - drv_cfg
links = {p.stem: int(x, 16) for p in sorted((ROOT / 'os/maux/direct/drv').glob('*.s'))
         for x in re.findall(r'(?m)^; link: \$([0-9A-Fa-f]{4})$', p.read_text())}
kseg_dest = num(direct, 'KSEG_DEST', 'direct.s')
kseg_pages = num(direct, 'KSEG_PAGES', 'direct.s')
direct_top = re.search(r'^DRV_TOP\s*=\s*\$([0-9A-Fa-f]+)', direct, re.M)

errs = []
if lc_at != lc_cfg:
    errs.append('copyin.cfg starts at $%04X, the kernel says COPYIN_LC is $%04X' % (lc_cfg, lc_at))
bulk_inc = (ROOT / 'os/maux/direct/bulkio.inc').read_text()
bulk_cfg = (ROOT / 'os/maux/direct/bulkio.cfg').read_text()
bulk_at = int(re.search(r'start = \$([0-9A-Fa-f]+)', bulk_cfg)[1], 16)
if bulk_at != lc_at + 0x100 or num(bulk_inc, 'BULK_IRQ', 'bulkio.inc') != bulk_at:
    errs.append('bulk I/O does not start at the second staged LC page')
if num(bulk_inc, 'BULK_VFS', 'bulkio.inc') != bulk_at + 3:
    errs.append('bulk VFS entry is not the second jump in the bulk I/O page')
copyin_end = bulk_at + 0x100               # __init copies the whole page
if not 0 < lc_len <= 0x100:
    errs.append('LC_LEN %d does not fit the page copy_lc moves' % lc_len)
if drv_page != drv_base or drv_cfg != drv_base:
    errs.append('the arena starts at $%04X in direct.s, $%04X in drv.inc, $%04X in drv.cfg'
                % (drv_page, drv_base, drv_cfg))
if drv_cfg + drv_size != drv_top:
    errs.append('drv.cfg ends at $%04X, drv.inc says the arena ends at $%04X' % (drv_cfg + drv_size, drv_top))
for name, at in links.items():
    if at & 0xFF or not drv_base <= at < drv_top:
        errs.append('%s.s links at $%04X: not a page of the arena' % (name, at))
if drv_base < copyin_end:
    errs.append('the driver arena ($%04X) starts inside COPYIN_LC\'s page (to $%04X)' % (drv_base, copyin_end))
if drv_top > 0xFF00:
    errs.append('the arena ($%04X) runs into the vectors at $FF00' % drv_top)
# A2-964: LSEG2 sits below KSEG in the same bank. Its staging is above LSEG ($1300-$1AFF) and
# below the flat kernel ($2000); the kernel was assembled for the address __init copies it to.
l2_stage = num(direct, 'LSEG2_STAGE', 'direct.s')
l2_dest = num(direct, 'LSEG2_DEST', 'direct.s')
l2_pages = num(direct, 'LSEG2_PAGES', 'direct.s')
if l2_dest != 0xD000:
    errs.append('LSEG2 goes to $%04X, not the start of the bank' % l2_dest)
if l2_dest + l2_pages * 256 > kseg_dest:
    errs.append('LSEG2 ($%04X + %d pages) reaches KSEG ($%04X)' % (l2_dest, l2_pages, kseg_dest))
if l2_stage < 0x1B00 or l2_stage + l2_pages * 256 > 0x2000:
    errs.append('LSEG2 is staged at $%04X + %d pages: not between LSEG and the kernel' % (l2_stage, l2_pages))
hw = ROOT / 'build/direct/maux/inc/mm.hw.equ'
if hw.exists():
    org = int(re.search(r'^LSEG2_ORG\s+equ\s+\$([0-9A-Fa-f]+)', hw.read_text(), re.M)[1], 16)
    if org != l2_dest:
        errs.append('the kernel is assembled for LSEG2 at $%04X, __init copies it to $%04X' % (org, l2_dest))
if kseg_dest + kseg_pages * 256 > lc_at:
    errs.append('KSEG ($%04X + %d pages) reaches COPYIN_LC ($%04X)' % (kseg_dest, kseg_pages, lc_at))
if args.obj_dir or any((obj / name).exists() for name in
                       ('copyin.page', 'copyin.lc', 'bulkio.lc', 'maux.a2k')):
    try:
        audit_staged_lc(obj, num(direct, 'LC_STAGE', 'direct.s'), lc_at, lc_len)
    except (OSError, ValueError) as exc:
        errs.append(str(exc))
else:
    print('check-lc-map: layout only (direct LC staging artifacts absent)')
if errs:
    print('check-lc-map: FAIL')
    for e in errs:
        print('  ' + e)
    sys.exit(1)
print('check-lc-map: PASS  LSEG2 $%04X-$%04X | KSEG $%04X-$%04X | COPYIN_LC $%04X (%d B, page to $%04X) | arena $%04X-$%04X (%d B) | vectors $FF00-$FFFF'
      % (l2_dest, l2_dest + l2_pages * 256 - 1, kseg_dest, kseg_dest + kseg_pages * 256 - 1, lc_at, lc_len, copyin_end - 1, drv_base, drv_top - 1,
         drv_top - drv_base))
