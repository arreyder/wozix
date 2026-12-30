#!/usr/bin/env python3
"""A2-934: the workstation card booted from a SmartPort card in slot 5 (the A2Pico softSP
of the bench), `lsblk` showing /dev/s5d1, and `lsslot` finding the softSP and a Uthernet II.

usage: check-direct-slot5.py SIM WORKDIR IMAGE ROOT

SIM is os/maux/a2boot/test/sim.c built, IMAGE a workstation card. Each case boots a copy of
the card in the CPU harness with the SmartPort card in the slot the case names
(scripts/build-sp-card.sh: --softsp gives it the A2Pico softSP's layout, entry $Cn0A/$Cn0D
and "6ASoftSP" in the tail of its page), and, where the case says so, other cards in the
slots: a WIZnet W5100 behind four registers at $C080 + 16 * slot + 4 to + 7 (sim --w5100),
a card that only remembers what is written to it (--echo-io) or a floating bus (--ff-io).

  slot 7        the card as every other test uses it: /dev/s7d1, nothing named softSP
  slot 5        softSP in slot 5: boots (stage 1 takes the slot from X, stage 2 and the kernel
                mount the volume that was booted), lsblk /dev/s5d1 and no /dev/s7d1, lsslot
                "SmartPort (A2Pico softSP)" with its entry points ($C50A, $C50D) under -v;
                the same card without the tag (generic layout) is a SmartPort and not softSP;
                softSP in slot 7 as well
  Uthernet II   W5100 in slot 3 (the bench, $C0B4-$C0B7, under the 80-column ROM), and in
                slots 1, 4 and 6: found, with RTR=$07D0 and RCR=$08; MR and the address pair
                left as they were (from a state that is not the reset one); the probe makes
                six writes and six reads, +4 to +6 / +4 to +7 only, and an internal-ROM slot
                (slot 3) also gets A2-1477's A2CoGS sample: eight reads of +1, +5 and +6,
                sixteen of which hit the chip's registers.  A slot whose ROM is recognised
                (the softSP's slot 5) sees no access at all
  not found     slot 3 without a W5100; a card that echoes what is written to it, in slot 3
                and in slot 4; a floating bus in slot 3. Slot 4 itself is the sim's
                --mockingboard 6522 in every run, and A2-1250 has lsslot name it.
"""
import os
import re
import subprocess
import sys

SIM, W, IMAGE, ROOT = sys.argv[1:5]
PROMPT = 'a2e0$'  # A2-1814: /etc/profile PS1
fails = []
os.makedirs(W, exist_ok=True)


def check(ok, what, screen=()):
    print('  %s %s' % ('ok ' if ok else 'BAD', what))
    if not ok:
        fails.append(what)
        for line in screen:
            if line:
                print('      | ' + line)


def card(slot, soft):
    path = os.path.join(W, 'sp%d%s.bin' % (slot, 's' if soft else ''))
    subprocess.run([os.path.join(ROOT, 'scripts/build-sp-card.sh'), *(['--softsp'] if soft else []),
                    str(slot), path], check=True, cwd=ROOT)
    return path


def run(slot, soft, *args, cmds=('lsslot -v', 'lsblk')):
    """Boot IMAGE with the card in SLOT; type CMDS; the screen and the sim's IO line."""
    boot = os.path.join(W, 'slot.boot')
    img = os.path.join(W, 'slot.hdv')
    with open(IMAGE, 'rb') as f, open(boot, 'wb') as g, open(img, 'wb') as h:
        data = f.read()
        g.write(data[:512])
        h.write(data)
    steps, wait = [], PROMPT
    for i, c in enumerate(cmds, 1):
        # A2-1633: pace the marker (see check-cogs-boot.py): a long listing
        # can still be draining when the marker lands, and the wait chain
        # then stalls on a marker that rendered out of order.
        steps += ['--on', wait, c + '; sleep 1; echo E""ND%d\\r' % i]
        wait = 'END%d' % i
    steps += ['--until', wait]
    r = subprocess.run([SIM, boot, card(slot, soft), img, '--slot', str(slot), '--mockingboard',
                        '--settle', '12000000', '--max', '1500000000', *args, *steps],
                       capture_output=True, timeout=1500)
    out = r.stdout.decode('latin-1')
    if r.returncode:
        raise SystemExit('sim failed: ' + r.stderr.decode('latin-1')[-500:])
    os.unlink(img)
    sc = re.findall(r'(?m)^SCREEN +\d+\|(.*)$', out)
    io = re.search(r'(?m)^IO w47 (.*) w5100 mr=(\w\w) ar=(\w{4}) reads=(\d+) writes=(\d+)$', out)
    st = dict(re.findall(r'(\w+)=(\S+)', re.search(r'(?m)^STATE .*$', out)[0]))
    w = None
    if io:
        w = {'w47': {int(k): int(v) for k, v in (p.split(':') for p in io[1].split())},
             'mr': io[2], 'ar': io[3], 'reads': int(io[4]), 'writes': int(io[5])}
    return sc, w, st


def slotline(sc, n):
    for l in sc:
        if l.startswith('slot %d ' % n):
            return l.strip()
    return None


def has(sc, text):
    return any(text in l for l in sc)


def sane(st, sc, what):
    check(st['rebooted'] == '0' and int(st['minsp'], 16) >= 0x80,
          '%s: no reboot, kernel stack stayed above $0180 (lowest $01%s)' % (what, st['minsp']), sc)


print('slot 7, the card as every test has it')
sc, w, st = run(7, False)
check(has(sc, '/dev/s7d1 Minix v2'), 'lsblk lists /dev/s7d1', sc)
check(not has(sc, '/dev/s5d1'), 'and no /dev/s5d1', sc)
check(slotline(sc, 7) == 'slot 7   SmartPort', 'lsslot: slot 7 is a SmartPort, not a softSP: %r' % slotline(sc, 7), sc)
check(not has(sc, 'softsp') and not has(sc, 'Uthernet'), 'no softSP line, no Uthernet II', sc)
sane(st, sc, 'slot 7')

print('slot 5, the A2Pico softSP')
sc, w, st = run(5, True, '--w5100', '3', '03', '1234')
check(has(sc, '/dev/s5d1 Minix v2'), 'lsblk lists /dev/s5d1', sc)
check(not has(sc, '/dev/s7d1'), 'and no /dev/s7d1', sc)
check(slotline(sc, 5) == 'slot 5   SmartPort (A2Pico softSP)',
      'lsslot: slot 5 is the softSP: %r' % slotline(sc, 5), sc)
check(has(sc, 'softsp   slot 5  block entry C50A, SmartPort C50D'),
      'lsslot -v: its entry points $C50A (block) and $C50D (SmartPort)', sc)
check(has(sc, 'smartport slot 5  signature 03 00 60 EA'), 'lsslot -v: the SmartPort signature bytes', sc)
check(has(sc, 'rom      C500-C5FF crc '), 'lsslot -v: the page is $C500-$C5FF', sc)
check(w is not None and w['w47'][5] == 0,
      'a slot whose ROM is recognised sees no access to +4 to +7 (the softSP, slot 5): %s'
      % (w and w['w47']), sc)
check(slotline(sc, 3) == 'slot 3   internal 80-column ROM (not scanned) + Uthernet II (W5100)',
      'lsslot: the W5100 under the slot 3 80-column ROM, found beside it: %r' % slotline(sc, 3), sc)
check(has(sc, 'w5100    slot 3  registers C0B4-C0B7  RTR=07D0 RCR=08'),
      'lsslot -v: its registers $C0B4-$C0B7, RTR=$07D0, RCR=$08', sc)
check(w is not None and w['mr'] == '03' and w['ar'] == '1234',
      'MR and the address pair put back as they were ($03, $1234): mr=%s ar=%s'
      % (w and w['mr'], w and w['ar']), sc)
# A2-1477: an internal-ROM slot also gets the A2CoGS sample -- eight reads
# of +1, +5 and +6.  +5 and +6 land in the W5100's four registers, so the
# chip's read count is lss_w5100's six plus sixteen; the writes stay six.
check(w is not None and (w['reads'], w['writes']) == (22, 6),
      'six writes, six W5100 reads + 16 A2CoGS-sample reads: %s'
      % (str(w and (w['reads'], w['writes'])),), sc)
check(w is not None and w['w47'][3] == 6, 'six writes to the slot 3 registers: %s' % (w and w['w47']), sc)
sane(st, sc, 'slot 5')

print('slot 5, a SmartPort card without the softSP tag; slot 7 with it')
sc, w, st = run(5, False)
check(has(sc, '/dev/s5d1 Minix v2') and not has(sc, '/dev/s7d1'), 'boots from slot 5: /dev/s5d1', sc)
check(slotline(sc, 5) == 'slot 5   SmartPort', 'lsslot: a SmartPort, not a softSP: %r' % slotline(sc, 5), sc)
check(not has(sc, 'softsp') and not has(sc, 'Uthernet'), 'no softSP line, no Uthernet II', sc)
sc, w, st = run(7, True)
check(has(sc, '/dev/s7d1 Minix v2'), 'softSP in slot 7: /dev/s7d1', sc)
check(slotline(sc, 7) == 'slot 7   SmartPort (A2Pico softSP)', 'lsslot: slot 7 is the softSP: %r' % slotline(sc, 7), sc)
check(has(sc, 'softsp   slot 7  block entry C70A, SmartPort C70D'), 'its entries are $C70A and $C70D', sc)

print('a Uthernet II in other slots, from a state that is not the reset one')
for slot, mr, ar in ((1, '13', '7FFF'), (4, '00', '0000'), (6, '01', 'C017')):
    sc, w, st = run(5, True, '--w5100', str(slot), mr, ar)
    check(slotline(sc, slot) == 'slot %d   Uthernet II (W5100)' % slot,
          'slot %d: found: %r' % (slot, slotline(sc, slot)), sc)
    base = 0xC084 + 16 * slot
    check(has(sc, 'w5100    slot %d  registers C%03X-C%03X  RTR=07D0 RCR=08' % (slot, base & 0xFFF, (base + 3) & 0xFFF)),
          'slot %d: registers $%04X-$%04X' % (slot, base, base + 3), sc)
    check(w is not None and w['mr'] == mr and w['ar'] == ar and w['w47'][slot] == 6,
          'slot %d: MR $%s and address $%s put back, six writes: %s'
          % (slot, mr, ar, str(w and (w['mr'], w['ar'], w['w47'][slot]))), sc)
    check(slotline(sc, 3) == 'slot 3   internal 80-column ROM (not scanned)'
          and slotline(sc, 5) == 'slot 5   SmartPort (A2Pico softSP)',
          'slot 3 reports no Uthernet II, slot 5 is still the softSP', sc)
    sane(st, sc, 'W5100 in slot %d' % slot)

print('not a Uthernet II')
for what, args in (('slot 3 without a W5100', ()),
                   ('a card that echoes what is written to it, slot 3', ('--echo-io', '3')),
                   ('a card that echoes what is written to it, slot 4', ('--echo-io', '4')),
                   ('a floating bus in slot 3', ('--ff-io', '3'))):
    sc, w, st = run(5, True, *args)
    check(not has(sc, 'Uthernet') and not has(sc, 'w5100'), '%s: no Uthernet II named' % what, sc)
    check(slotline(sc, 3) == 'slot 3   internal 80-column ROM (not scanned)',
          '%s: slot 3 is the 80-column ROM: %r' % (what, slotline(sc, 3)), sc)
    # A2-1250: run() always passes --mockingboard, so slot 4 is the sim's 6522
    # (at $C400, where TIMER_PRB_MB and chime.c look) and lsslot now names it.
    # What this case is about is that a card that only echoes writes is not a
    # Uthernet II -- and that the echo card in slot 4's I/O page does not stop
    # the 6522 being found.
    check(slotline(sc, 4) == 'slot 4   Mockingboard',
          '%s: slot 4 is the sim 6522, not a Uthernet II: %r' % (what, slotline(sc, 4)), sc)
    check(has(sc, 'via      slot 4  6522 T1L-L C406 echo A5/5A, IER bit 7'),
          '%s: lsslot -v names the T1L-L echo it used' % what, sc)
    sane(st, sc, what)

if fails:
    print('check-direct-slot5: %d FAILED' % len(fails))
    sys.exit(1)
print('check-direct-slot5: PASS')
