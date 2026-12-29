#!/usr/bin/env python3
"""Check direct-image ABI boundaries after build-direct-minix-image.sh."""
from pathlib import Path
import re
import struct
import subprocess
import sys

DIRECT = Path('build/direct')
K = DIRECT / 'maux/build'
OBJ = DIRECT / 'obj'
BUILD_HINT = ('check-banked-kernel-abi: no built direct image (%s is '
              'missing); build it first: scripts/build-direct-minix-image.sh '
              '(after os/maux/build.sh patched)')
LLVM = Path('toolchains/.install/llvm-mos-repaired/bin')


def require(ok, why):
    if not ok:
        raise SystemExit('banked ABI: FAIL ' + why)


def budget(name, free, floor):
    require(free >= floor, f'{name}: {free} free, minimum {floor}')
    print(f'  {name}: {free} B free (floor {floor})')


def headroom(sym, flat):
    for key, addr in dict(PT_HOLD=0xa7e8, KSEG_ORG=0xd400, LSEG_ORG=0x1300,
                          LSEG2_ORG=0xd000, LCBANK1_RAM=0xc083, LCBANK2_RAM=0xc08b,
                          RDLCBNK2=0xc011).items():
        require(sym[key] == addr, f'{key} moved')
    require(sym['KSEG_LOW'] == 0x2000 + len(flat), 'flat binary/listing length')
    # The socket entry arms occupy flat/LSEG space and their implementations
    # occupy LSEG2. Reserve the remaining headroom of the socket parent.
    # A2-1090 (P4.10c): the flat reserve floor is 512 B, not 63 -- the
    # recovered P4.10 headroom is a budget future features must not eat.
    budget('flat', sym['PT_HOLD'] - sym['KSEG_LOW'], 512)
    for seg, limit, floor in [('LSEG', 0x1b00, 67), ('LSEG2', 0xd400, 249),
                              ('KSEG', 0xe000, 1)]:
        start, end = sym[seg+'_ORG'], sym[seg+'_END']
        image = (K / ('MAUXPLAY_' + seg)).read_bytes()
        require(start < end and len(image) == limit-start and not any(image[end-start:]),
                f'{seg} extent/padding')
        budget(seg, limit - end, floor)
    mapping = (OBJ / 'direct.map').read_text()
    segments = {n: (int(a, 16), int(b, 16)) for n, a, b in
                re.findall(r'^(\w+) +([\dA-F]{6}) +([\dA-F]{6}) +', mapping, re.M)}
    require(segments['IHDR'][0] == 0xa800 and segments['IBSS'][0] == 0xb400,
            '__init staging')
    ends = [b for a, b in segments.values() if 0xa800 <= a < 0xb400]
    require(all(segments[n][1] in ends for n in ('ICODE', 'VFSBOOT', 'IDATA')),
            '__init missing segment')
    budget('__init', 0xb400 - 1 - max(ends), 3)


def trampoline(sym, flat):
    # Relocate only the two absolute stores into the inline patched JSR.
    pc = sym['KSEG_CALL']
    lo = (pc + 45).to_bytes(2, 'little')
    hi = (pc + 46).to_bytes(2, 'little')
    code = bytes.fromhex('68 85 d6 68 85 d7 e6 d6 d0 02 e6 d7 a0 00 b1 d6 8d')
    code += lo + bytes.fromhex('c8 b1 d6 8d') + hi
    code += bytes.fromhex('e6 d6 d0 02 e6 d7 a5 d7 48 a5 d6 48 ad 11 c0 48 '
                          'ad 83 c0 20 00 00 48 ba bd 02 01 30 03 ad 8b c0 68 7a 09 00 60')
    # KRN_EXIT and both IRQ tails restore the selected process's ZP $FF.
    require(flat.count(bytes.fromhex('a5 ff 30 05 ad 8b c0 80 03 ad 83 c0')) == 3,
            'per-process LC restore before user return')
    off = pc - 0x2000
    require(flat[off:off+len(code)] == code, 'KSEG_CALL dispatch/bank/stack sequence')


def audit_listing(sym, text):
    # Only the high kernel scratch band is budgeted. Equates can also be
    # constants, so inspect emitted ZP operands, not every two-digit equate.
    for key, addr in dict(P_PTR1=0xd0, P_TMP=0xd6, P_TMP2=0xd7, P_CHAN=0xdf,
                          K_PCB_PTR=0xe0, K_CWD_PTR=0xef, K_CWD_TMP=0xf1,
                          K_RESULT=0xf3, K_CPY_ERR=0xfc, K_LCBANK=0xff).items():
        require(sym[key] == addr, f'{key} moved')
    holes = {0xf2, 0xfd, 0xfe}
    start, end = sym['LSEG2_ORG'], sym['LSEG2_END']
    image = (K / 'MAUXPLAY_LSEG2').read_bytes()
    helpers = {sym[n] for n in ('SER_HOLD', 'SER_CMD', 'SER_TAKE', 'PCPO_PARM_LEN')}
    socket_calls = {sym[n] for n in ('PRC_SEL_CRBNK', 'COPYIN_ENTRY', 'PRC_SET_FDOBJ',
                                     'PRC_FND_FR_FD', 'OFT_SCAN', 'PRC_GET_FDOBJ')}
    driver_jump = bytes.fromhex('6c fe e0')
    driver_dispatch = False
    sched = {sym[n] for n in ('SCH_SLEEP', 'SCH_YIELD') if n in sym}
    require(sched and helpers.isdisjoint(sched),
            'scheduler alias in LSEG2 helper list')
    instructions = set()
    edges = set()
    covered = set(range(sym['SER_DLY'], sym['SER_DLY'] + 16))
    for line in text.splitlines():
        if '| Code ' not in line:
            continue
        cols = line.split('|')
        if len(cols) < 8 or ' : ' not in cols[6]:
            continue
        addr, data = cols[6].split(' : ')
        pc = int(addr.split('/')[1], 16)
        raw = bytes.fromhex(data)
        if len(raw) == 2 and raw[0] not in (0x09, 0x29, 0x49, 0x69, 0x89, 0xa0, 0xa2,
                                          0xa9, 0xc0, 0xc9, 0xe0, 0xe9, 0x80) and raw[0] & 31 != 16:
            holes.discard(raw[1])
        if not start <= pc < end:
            continue
        require(image[pc-start:pc-start+len(raw)] == raw, f'listing mismatch at {pc:04x}')
        instructions.add(pc)
        covered.update(range(pc, pc+len(raw)))
        op = raw[0]
        if op == 0x6c:
            require(pc == sym['SK_DRV'] + 5 and raw == driver_jump,
                    f'unapproved LSEG2 indirect jump at {pc:04x}')
            driver_dispatch = True
            continue
        require(op not in (0x00, 0x40, 0x58, 0x7c, 0xcb, 0xdb, 0x28, 0x9a),
                f'unsafe LSEG2 opcode at {pc:04x}')
        if op in (0x20, 0x4c):
            dest = int.from_bytes(raw[1:], 'little')
            if dest not in helpers and not (op == 0x20 and dest in socket_calls):
                edges.add(dest)
        elif op == 0x80 or op & 31 == 16 or op & 15 == 15:
            edges.add(pc + len(raw) + int.from_bytes(raw[-1:], 'little', signed=True))
        elif len(raw) == 3:
            dest = int.from_bytes(raw[1:], 'little')
            require(not (0xc080 <= dest <= 0xc08f or dest in
                         (0xc002, 0xc003, 0xc004, 0xc005, 0xc008, 0xc009, 0xc073)),
                    f'LSEG2 mapping access at {pc:04x}')
        if op not in (0x60, 0x4c, 0x80):
            edges.add(pc + len(raw))
    require(driver_dispatch, 'missing socket driver dispatch')
    budget('kernel ZP $D0-$FF', len(holes), 3)
    require(covered == set(range(start, end)), 'unreviewed LSEG2 data or listing gap')
    require(edges <= instructions, f'unapproved LSEG2 targets {edges-instructions}')
    print(f'  LSEG2: {len(instructions)} instructions, direct transfers checked')


def b1call(sym, flat):
    """A2-1085: B1_CALL, the Apple LC bank 1 trampoline. Byte-exact: save the
    entry bank, select $C08B (Apple bank 1; the tree name is LCBANK2_RAM),
    call the inline pointer, restore the entry bank. The two inline-JSR
    operands are relocated, like KSEG_CALL's check."""
    pc = sym['B1_CALL']
    lo = (pc + 0x2D).to_bytes(2, 'little')   # the jsr's operand slot
    hi = (pc + 0x2E).to_bytes(2, 'little')
    code = bytes.fromhex('68 85 d6 68 85 d7 e6 d6 d0 02 e6 d7 a0 00 b1 d6 8d')
    code += lo + bytes.fromhex('c8 b1 d6 8d') + hi
    code += bytes.fromhex('e6 d6 d0 02 e6 d7 a5 d7 48 a5 d6 48 ad 11 c0 48 '
                          'ad 8b c0 20 00 00 48 ba bd 02 01 10 03 ad 83 c0 '
                          '68 7a 09 00 60')
    off = pc - 0x2000
    require(flat[off:off+len(code)] == code, 'B1_CALL dispatch/bank/stack sequence')


BANK1_VECTORS = ('B1_DUP2_SET', 'B1_DUP2', 'B1_FDSTAT', 'B1_PSTAT',
                 'B1_SIGNAL', 'B1_SIGPEND', 'B1_POOL_INIT', 'B1_SIG_TST',
                 'B1_SIG_ZRO', 'B1_SIG_INH', 'B1_SIG_DSP',
                 'B1_PTY_OPEN', 'B1_PTY_WRMS', 'B1_PTY_SYNC',
                 'B1_NICE', 'B1_STAT', 'B1_BULK_SETUP', 'B1_BULK_LOOP',
                 'B1_FILE_COPY')


def bank1_code_offset(vectors=BANK1_VECTORS):
    """CODE starts right after the fixed-slot jmp vector table (3 B each).
    Derived from the vector list so appending a vector (A2-1438) shifts the
    walk instead of silently misaligning every CODE row."""
    return 3 * len(vectors)


_BANK1_RES_RE = re.compile(
    r'^[0-9A-F]{6}r\s+\d+\s+'
    r'(?:(?:[0-9A-F]{2}|rr)(?: (?:[0-9A-F]{2}|rr))*\s+)?'
    r'(?:[\w@]*:\s+)?\.res\s+(\$[0-9A-Fa-f]+|\d+)\s*(?:;.*)?$')
_BANK1_BYTE_RE = re.compile(
    r'^[0-9A-F]{6}r\s+\d+\s+'
    r'((?:[0-9A-F]{2}|rr)(?: (?:[0-9A-F]{2}|rr))*)\s+'
    r'(?:[\w@]*:\s+)?\.(?:byte|word)\b')

_BANK1_INSTR_RE = re.compile(
    r'^[0-9A-F]{6}r\s+\d+\s+'
    r'(?:((?:[0-9A-F]{2}|rr)(?: (?:[0-9A-F]{2}|rr))*)\s+)?'
    r'(?:[\w@]*:\s+)?([a-z]{3}(?:@[\w]+)?)(?:\s+(.*?))?\s*$')


def walk_bank1_listing(listing, start, code_offset):
    """Walk a ca65 -l listing for the bank-1 island.

    Returns [(pc, raw, op, toks), ...] for instructions and
    [(pc, None, '.res', count), ...] for storage rows.  Handles `.res`
    rows (advance pc by the reserved count; an unparsable count is a hard
    failure, never a silent skip) and ca65 `bne@label` mnemonic forms
    (normalized to the plain mnemonic)."""
    entries = []
    pc = start
    for line in listing.splitlines():
        if line.startswith('.segment "CODE"'):
            pc = start + code_offset
            continue
        m = _BANK1_RES_RE.match(line)
        if m:
            tok = m.group(1)
            count = int(tok[1:], 16) if tok.startswith('$') else int(tok)
            entries.append((pc, None, '.res', count))
            pc += count
            continue
        if '.res' in line and re.match(r'^[0-9A-F]{6}r\s+\d+\s+', line):
            raise SystemExit('bank1: unparsable .res row: %r' % line)
        m = _BANK1_BYTE_RE.match(line)
        if m:
            toks = m.group(1).split()
            raw = bytes.fromhex(''.join(t if t != 'rr' else '00' for t in toks))
            entries.append((pc, raw, '.byte', toks))
            pc += len(raw)
            continue
        if (re.match(r'^[0-9A-F]{6}r\s+\d+\s+', line)
                and re.search(r'(?:^|\s)\.(?:byte|word)\b', line.split(';')[0])):
            raise SystemExit('bank1: unparsable .byte row: %r' % line)
        m = _BANK1_INSTR_RE.match(line)
        if not m or not m.group(1):
            continue
        toks = m.group(1).split()
        raw = bytes.fromhex(''.join(t if t != 'rr' else '00' for t in toks))
        op = m.group(2).split('@')[0]
        entries.append((pc, raw, op, toks))
        pc += len(raw)
    return entries


def bank1(sym, image, listing):
    """A2-1085: the Apple LC bank 1 island. Vectors, extent, an instruction
    walk bound to the linked bytes, no I/O or KSEG-tail operands, no IRQ
    opcodes, and every byte reviewed."""
    start = 0xD000
    require(0 < len(image) <= 0x1000, 'bank1 island size')
    end = start + len(image)
    require(end <= 0xE000, 'bank1 island past $DFFF')
    require(end <= 0xDFFB, 'bank1 island uses the KSEG $DFFB-$DFFF cells')
    vectors = BANK1_VECTORS
    for i, name in enumerate(vectors):
        require(sym[name] == start + 3 * i, 'bank1 vector ' + name)
        require(image[3 * i] == 0x4C, 'bank1 vector opcode ' + name)
    covered = set()
    instructions = 0
    for pc, raw, op, toks in walk_bank1_listing(
            listing, start, bank1_code_offset(vectors)):
        if op == '.res':
            covered.update(range(pc, pc + toks))
            continue
        got = image[pc - start:pc - start + len(raw)]
        for i, t in enumerate(toks):
            if t != 'rr':
                require(got[i] == raw[i],
                        'bank1 listing mismatch at $%04X' % (pc + i))
        instructions += 1
        covered.update(range(pc, pc + len(raw)))
        require(op not in ('sei', 'cli', 'rti', 'brk', 'wai', 'stp'),
                'bank1 IRQ opcode %s at $%04X' % (op, pc))
        if len(raw) == 3 and 'rr' not in toks[1:]:
            target = int.from_bytes(raw[1:3], 'little')
            require(not 0xC000 <= target < 0xC100,
                    'bank1 I/O operand at $%04X' % pc)
            require(not 0xDFF0 <= target <= 0xDFFF,
                    'bank1 KSEG-tail operand at $%04X' % pc)
            require(target < start or start <= target < end or target >= 0xE000,
                    'bank1 operand $%04X leaves flat/island at $%04X' % (target, pc))
    require(covered == set(range(start, end)), 'bank1 unreviewed byte')
    print('  bank1: %d instructions, %d B island, no I/O/IRQ ops' %
          (instructions, len(image)))


def bank59(sym):
    # Bind the disassembly to the loaded image. Keep the only mapping
    # transitions in the separately reviewed page-one template. A read-only
    # BIT $C012 status probe is allowed (same RDLCRAM test as p1_dispatch);
    # every other $C0xx operand is rejected.
    image = (OBJ / 'b59.bin').read_bytes()
    template = bytes.fromhex('8d02c0 8d04c0 201f10 a454 8c73c0 207801 a452 8c73c0 '
                             '8d03c0 8d05c0 60 7c4001 8d03c0 8d05c0 200002 8d02c0 8d04c0 60 2c12c0 10e8 4c03e1')
    require(image[8:64] == template == (OBJ / 'p1code.bin').read_bytes(), 'page-one bank flips')
    res = (OBJ / 'direct.res').read_bytes()
    labels = {n: int(a, 16) for a, n in re.findall(r'al (\w+) \.(\w+)', (OBJ / 'direct.lbl').read_text())}
    pc = labels['vfs_call'] - 0x1000
    cur = labels['vfs_cur_bank'].to_bytes(2, 'little')
    require(res[pc+41:pc+49] == bytes.fromhex('a554 8d73c0 206801') and
            res[pc+52:pc+58] == b'\xad' + cur + bytes.fromhex('8d73c0'), 'VFS bank select/restore')
    gap = labels['vfs_irq_gap']
    require(res[0x1f:0x22] == b'\x4c' + gap.to_bytes(2, 'little'), 'IRQ gap vector')
    code = bytes.fromhex('48 a005 b9f700 99e0bf 88 10f7 ac') + sym['K_CURBANK'].to_bytes(2, 'little')
    code += bytes.fromhex('8c73c0 58 ea 78 a005 b9e0bf 99f700 88 10f7 68 60')
    require(res[gap-0x1000:gap-0x1000+len(code)] == code, 'IRQ gap copy cells/bank/IRQ mask')
    dis = subprocess.check_output([LLVM / 'llvm-objdump', '-d', OBJ / 'b59.bin.elf'], text=True)
    # Bank 59 has its own address space: a numeric flat scheduler address
    # can be unrelated code here. Check names and the page-one escape route.
    require(not re.search(r'\b(?:SCH_SLEEP|SCH_YIELD|KSEG_CALL)\b', dis, re.I),
            'B59 references a flat scheduler or LC trampoline')
    count = 0
    tmpfs_entry = re.search(r'^([0-9a-f]+) <tmpfs_execute>:$', dis, re.M)
    read_lc_status = int(tmpfs_entry[1], 16) if tmpfs_entry else None
    if read_lc_status is not None:
        off = read_lc_status - 512
        require(image[off:off+8] == bytes.fromhex('2c12c03003a90160'),
                'Bank 58 guard must return to Minix while LC reads ROM')
    targets = set()
    pcs = set()
    for line in dis.splitlines():
        m = re.match(r'^\s*([0-9a-f]+): ((?:[0-9a-f]{2} )+)\s*(\S+)', line)
        if not m:
            continue
        pc, raw, op = int(m[1], 16), bytes.fromhex(m[2]), m[3]
        count += 1
        pcs.add(pc)
        require(image[pc-512:pc-512+len(raw)] == raw, f'B59 binary mismatch at {pc:04x}')
        require(op not in ('rti', 'cli', 'wai', 'stp'), f'B59 {line}')
        if len(raw) == 3:
            addr = int.from_bytes(raw[1:], 'little')
            require(not 0xc000 <= addr < 0xc100 or
                    raw == bytes.fromhex('2c12c0'),
                    f'B59 direct I/O {line}')
            if raw[0] in (0x20, 0x4c):
                targets.add(addr)
    require(0x200 in pcs and 0x148 in targets, 'missing B59 entry or upcall')
    require(targets <= pcs | {0x148}, f'B59 outside transfer {targets-pcs-{0x148}}')
    print(f'  B59: {count} disassembly rows, page-one switches and resident IRQ gap checked')


def kext(image, a2k):
    """A2-4230: the dedicated KEXT bank substrate. PR1 carries only the
    reviewed 6-byte call gate at $0200 (JMP ping, LDA #$4B, RTS), no I/O or
    IRQ opcodes, and the image ends with exactly one version-4 kext record
    (type 1, top-relative code 3, bank N-4)."""
    require(image == bytes.fromhex('4c0302 a94b 60'), 'kext call-gate bytes')
    require(len(image) <= 0x20, 'kext PR1 stub extent')
    if len(a2k) < 512 or a2k[:4] != b'A2K1' or a2k[4] != 4:
        raise SystemExit('banked ABI: FAIL KEXT image is not A2K1 version 4')
    recs = []
    offset = 512
    for i in range(a2k[5]):
        kind, bank, addr, length = struct.unpack_from('<BBHH', a2k, 16 + 8 * i)
        require(length and offset + length <= len(a2k),
                'truncated A2K1 record %d' % i)
        recs.append((kind, bank, addr, length, a2k[offset:offset + length]))
        offset += (length + 511) & ~511
    krecs = [r for r in recs if r[0] == 1 and r[1] == 3]
    require(len(krecs) == 1, 'exactly one KEXT record')
    kind, bank, addr, length, blob = krecs[0]
    require(addr == 0x0200 and blob == image, 'KEXT record address/bytes')
    require(recs[-1] is krecs[0] or recs[-1] == krecs[0],
            'KEXT record must be last')
    print('  KEXT: %d B call gate at $0200 (JMP $0203 / LDA #$4B / RTS), '
          'bank N-4 record last' % len(image))


def self_test_synthetic():
    """A2-1438 synthetic controls (no build artifacts needed): the CODE
    offset follows the vector count, `.res` rows advance the walk, and
    ca65 `bne@label` forms parse as the plain mnemonic."""
    def expect_fail(fn, label):
        try:
            fn()
        except SystemExit:
            return
        raise SystemExit('banked ABI: self-test %s did not fail' % label)

    require(bank1_code_offset() == 3 * len(BANK1_VECTORS), 'default vector offset')
    require(bank1_code_offset(('A', 'B', 'C')) == 9, '3-vector offset')
    # A2-1526: a bare worktree must get an actionable build hint, not a
    # FileNotFoundError traceback.
    require('build it first' in BUILD_HINT
            and 'build-direct-minix-image.sh' in BUILD_HINT,
            'missing-build hint')
    start = 0xD000
    sym = {n: start + 3 * i for i, n in enumerate(BANK1_VECTORS)}
    code_off = bank1_code_offset()
    body = bytes.fromhex('A9 00') + bytes(3) + bytes.fromhex('D0 05')
    image = b''.join(b'\x4c\x21\xd0' for _ in BANK1_VECTORS) + body
    # The vector jmps appear in the VEC segment; CODE rows then use the
    # derived offset. `.res 3` reserves the 3 zero bytes; `bne@L1` is the
    # ca65 attached-label mnemonic form.
    listing = '\n'.join(
        ['00D000r  1  4C 21 D0  jmp $D021'] +
        ['00D003r  1  4C 21 D0  jmp $D021'] * (len(BANK1_VECTORS) - 1) +
        ['.segment "CODE"',
         '00D021r  2  A9 00     lda #$00',
         '00D023r  1  .res 3',
         '00D026r  2  D0 05     bne@L1',
         ''])
    entries = walk_bank1_listing(listing, start, code_off)
    require(entries[-1][2] == 'bne', 'bne@label not normalized: %r' % (entries[-1],))
    require(any(e[2] == '.res' and e[3] == 3 for e in entries), '.res row lost')
    bank1(sym, image, listing)
    bad_listing = listing.replace('.res 3', '.res $ZZ')
    expect_fail(lambda: walk_bank1_listing(bad_listing, start, code_off),
                'unparsable .res count')
    expect_fail(lambda: bank1(sym, image, listing.replace('D0 05', 'D0 06')),
                'synthetic listing mismatch')
    # A 3-vector synthetic island walks cleanly at the derived offset 9.
    sym3 = {'B1_DUP2_SET': start, 'B1_DUP2': start + 3, 'B1_FDSTAT': start + 6}
    img3 = b'\x4c\x09\xd0' * 3 + bytes.fromhex('A9 00 60')
    lst3 = '\n'.join(['00D000r  1  4C 09 D0  jmp $D009'] * 3 +
                     ['.segment "CODE"', '00D009r  2  A9 00  lda #$00',
                      '00D00Br  1  60     rts', ''])
    entries3 = walk_bank1_listing(lst3, start, bank1_code_offset(tuple(sym3)))
    require(entries3[3][0] == start + 9, '3-vector CODE pc $%04X' % entries3[3][0])
    # `.byte` storage rows advance the walk by their emitted bytes; one the
    # walker cannot parse is a hard failure, never a silent skip.
    lst_b = lst3.replace('00D00Br  1  60     rts',
                         '00D00Br  1  01 02  cells: .byte 1, 2\n'
                         '00D00Dr  1  60     rts')
    entries_b = walk_bank1_listing(lst_b, start, 9)
    require([e[2] for e in entries_b[-2:]] == ['.byte', 'rts']
            and entries_b[-1][0] == start + 13, '.byte row lost')
    expect_fail(lambda: walk_bank1_listing(lst_b.replace('01 02  cells', '01 ??  cells'),
                                           start, 9), 'unparsable .byte row')
    print('  self-test synthetic: vector-derived offset, .res, .byte, bne@label PASS')


def self_test(sym, flat, image, listing, kext_image, a2k):
    """A2-1085 negative controls: each mutation must fail its gate."""
    def expect_fail(fn, label):
        try:
            fn()
        except SystemExit:
            return
        raise SystemExit('banked ABI: self-test %s did not fail' % label)

    bad = bytearray(kext_image)
    bad[0] = 0xEA                                   # call gate -> nop
    expect_fail(lambda: kext(bytes(bad), a2k), 'kext call gate')
    bad = bytearray(flat)
    bad[sym['B1_CALL'] - 0x2000 + 0x2A] ^= 0xFF     # the $C08B select
    expect_fail(lambda: b1call(sym, bytes(bad)), 'B1_CALL bank select')
    bad = bytearray(flat)
    bad[sym['B1_CALL'] - 0x2000 + 0x3A] ^= 0x80     # bpl -> bmi
    expect_fail(lambda: b1call(sym, bytes(bad)), 'B1_CALL restore branch')
    bad = bytearray(image)
    bad[0] = 0x60                                   # vector -> rts
    expect_fail(lambda: bank1(sym, bytes(bad), listing), 'bank1 vector')
    bad = bytearray(image)
    bad[0x30] = 0xAD                                # lda $C08B
    bad[0x31] = 0x8B
    bad[0x32] = 0xC0
    expect_fail(lambda: bank1(sym, bytes(bad), listing), 'bank1 I/O operand')
    expect_fail(lambda: bank1(dict(sym, B1_FDSTAT=0xD009), image, listing),
                'bank1 constant')
    print('  self-test: 5 negative controls rejected')
    self_test_synthetic()


def main():
    listing = K / 'MAUXPLAY.SYSTEM_Output.txt'
    if not listing.exists():
        if '--self-test' in sys.argv:
            # Bare tree (no build artifacts): the synthetic controls are the
            # self-test; the full gate needs a built direct image.
            self_test_synthetic()
            print('check-banked-kernel-abi: PASS (self-test only, no build artifacts)')
            return 0
        # A2-1526: a fresh worktree has no build/direct; say how to make it
        # instead of the raw read_text() traceback.
        print(BUILD_HINT % listing, file=sys.stderr)
        print('check-banked-kernel-abi: FAIL (no build artifacts)', file=sys.stderr)
        return 2
    text = listing.read_text()
    sym = {n: int(x, 16) for n, x in re.findall(r'^ *(\w+) += +\$([0-9A-F]+) *$', text, re.M)}
    flat = (K / 'MAUXPLAY.SYSTEM').read_bytes()
    headroom(sym, flat)
    trampoline(sym, flat)
    b1call(sym, flat)
    audit_listing(sym, text)
    bank1(sym, (OBJ / 'bank1.bin').read_bytes(), (OBJ / 'bank1.lst').read_text())
    bank59(sym)
    kext_image = (OBJ / 'kext.bin').read_bytes()
    a2k = (OBJ / 'maux.a2k').read_bytes()
    kext(kext_image, a2k)
    if '--self-test' in sys.argv:
        self_test(sym, flat, (OBJ / 'bank1.bin').read_bytes(),
                  (OBJ / 'bank1.lst').read_text(), kext_image, a2k)
    print('check-banked-kernel-abi: PASS')


if __name__ == '__main__':
    sys.exit(main())
