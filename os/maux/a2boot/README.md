# a2boot — Direct Minix Boot, Phase A (A2-878)

Boots a Minix v2 volume on a SmartPort card with no ProDOS.

| stage | where | size limit | what it does |
|---|---|---|---|
| 1 | boot block, run at `$0801` | 512 B | loads stage 2 by SmartPort `READ` |
| 2 | file `/boot/a2boot`, run at `$0C00` | 8.5 KiB | machine check, menu, loads a kernel |

Needs a 65C02 (stage 2 says so on a 6502) and auxiliary memory. **The
operational floor is 7 RamWorks banks (448 KiB)** — the VFS + the idle
process + a shell + a foreground program — and **8 banks (512 KiB)** add the
tmpfs; the loader itself refuses below 4 banks (256 KiB), which boot but
cannot schedule a shell, so that size is routed to Wozix-128's process
swapping (A2-1122).

## Build and install

    scripts/build-a2boot-image.sh [--out FILE] [--cmdline "cols=40 quiet"]
    scripts/a2boot_image.py install --stage1 stage1.bin --image VOLUME
    scripts/a2boot_image.py build --a2minix BIN --stage1 S1 --stage2 S2 \
        --out IMG --kernel MAUX [--old OLD] [--wozix128 SLIM] [--cmdline TEXT]

Stage 1 holds the sector numbers of `/boot/a2boot` (up to three runs).
**Replacing that file means running `install` again.** Kernels can be
replaced freely.

**Stage 2 is near its `$2F00` stack guard.** After A2-1335's `$C010`
pre-clear, `__bss_end` is `$2EB1` (the limit is 8,704 B). Before adding
call-site code or BSS buffers, check the footprint in
`build/a2boot/stage2.map`: the BSS end must stay below `$2F00`.

## On the volume

| file | use |
|---|---|
| `/boot/maux` | default kernel (four RamWorks banks and up) |
| `/boot/maux.old` | the other choice |
| `/boot/wozix128` | optional: the stock 128 KB enhanced //e image (P6.10) |
| `/boot/cmdline` | optional: one line of default boot options |

Options: `single`, `quiet`, `verbose`, `console=crt|serial`,
`baud=50..19200|115200`, `cols=80|40`, `timer=off|auto`, `nodrv=NAME` (repeatable)
and `nodrv=all`. Later recognized settings win. The original options line is
available at boot-info offset 36 for early initialization: `__init`'s driver
loader reads `nodrv=` there and does not open `/lib/drv/NAME.drv` (`all`: none of
them); a2boot only knows it is not a typo. `console=serial` and `baud=` are only
passed on; a2boot itself talks to the screen. `timer=off` prevents timer
initialization in direct maux, which also leaves its keyboard unreadable.

## Keys

Countdown (3 s): `1` or Return boots the default, `2` boots `maux.old`, any
other key opens the menu. `6` selects the Slot 6 Disk II ROM from the
countdown or menu. Menu: `1`, `2`, `6`, `o` (edit options; Return keeps, Esc
drops), `r` (reboot). The Disk II transfer restores main memory, motherboard
ROM, slot ROM, text page 1 and a clean stack before jumping to `$C600`.

**The default is machine-aware (P6.10).** One card can carry both kernels: on
a stock 128 KB enhanced //e (**one** auxiliary bank) the `1`/Return default
boots `/boot/wozix128` when that file is there and falls back to `/boot/maux`
when it is not; from four banks (256 KiB) up the default is `/boot/maux` as
before. The explicit `2` choice is never diverted. `BI_KERNEL` reports which
was booted: 0 `maux`, 1 `maux.old`, 2 `wozix128`.

## Kernel image ("A2K1")

Sector 0: `A2K1`, version 1, segment count 1–8, u16 entry; from offset 16,
8 bytes per segment: type (0 main, 1 aux), bank, u16 address, u16 length,
2 reserved. Segment data follows from sector 1, each padded to 512 bytes.
`a2boot_image.py kernel --out K --entry 0x2000 main:0x2000:FILE aux1:0x4000:FILE`

- Main segments: anywhere in `$0800-$BFFF`; together at most 46 KiB
  (the parking bank stages them from `$0800` -- see below).
- Aux segments: `$0200-$BFFF`; not in the highest bank (main segments are
  parked there until the jump).
- File size: at most 7 + 256 KiB (one indirect block).

Main segments are staged from `$0800` in the parking bank and moved into place
just before the jump. That bank is `banks-2`; on a **one-bank** machine it is
aux bank 0. Parking from `$0800` on every bank count keeps the loader's own
80-column text page (`$0400-$07FF`) out of the parked write -- a
write-snooping card mirrors banked `$0400-$07FF` writes to the text page
(A2-1218; A2-2086/A2-2094). A version-3
image, whose VFS and tmpfs are placed top-relative, needs four banks; a
version 1/2 image boots one bank (P6.10), which is how `/boot/wozix128` runs
on a stock 128 KB enhanced //e.

## State at the kernel's entry

Interrupts off, decimal clear, `S=$FF`; main memory, ZP and stack; 80STORE
off; RamWorks bank 0; ROM at `$D000-$FFFF`; text page 1 in 40 or 80 columns.
A, X, Y undefined.

## Boot-info block at `$0300`

Copy it before using page 3. Multi-byte fields are little-endian.

| offset | size | field |
|---|---|---|
| 0 | 4 | `A2BI` |
| 4 | 1 | version, 1 |
| 5 | 1 | length, 100 |
| 6 | 1 | CPU: 1 = 65C02 |
| 7 | 1 | machine: 0 unknown, 1 //e, 2 enhanced //e |
| 8 | 1 | `01` 80-column, `02` aux memory, `04` language card, `08` memtest passed |
| 9 | 1 | 64 KiB aux banks |
| 10 | 1 | boot slot |
| 11 | 1 | SmartPort unit |
| 12 | 2 | SmartPort dispatch address; 0 when booted from a Disk II |
| 14 | 2 | ProDOS block-driver address; 0 when booted from a Disk II |
| 16 | 3 | first sector of the file system |
| 19 | 1 | columns, 40 or 80 |
| 20 | 1 | `01` single, `02` quiet, `04` verbose, `08` console=serial, `10` timer off |
| 21 | 1 | 6551 baud code |
| 22 | 4 | baud |
| 26 | 8 | slots 0–7: 0 empty/unknown, 1 SmartPort, 2 block, 3 serial, 4 mouse, 6 slot 3 (not probed) |
| 34 | 1 | kernel: 0 `maux`, 1 `maux.old` |
| 35 | 1 | memtest failure: 0, or bank + 1 (main memory also 0; see bit `08`) |
| 36 | 64 | options line, NUL-terminated |

## What the memory test is

A quick look, not a diagnostic: every 16th page of main memory and one page
(`$4000`) of each RamWorks bank, restored afterwards.

## Chain boot: `bye -u N` (A2-1294)

`bye -u N` (1..8) chain-boots the card into SmartPort unit `N` instead of
unit 1. The direct kernel's `K_BYE_CHAIN` (`src/kernel/byeunit.s`, applied by
`os/maux/direct/kernel/0036-A2-1294-bye-unit-chainboot.patch`) reads block 0
of unit `N` into `$0800` through the card's own SmartPort dispatch
(`BI_SP_ENTRY`) and enters the boot block at `$0801` with `X = slot * 16`, as
the card ROM would, after the ordinary `bye` clean shutdown (quiesce, CLOSE
every file, restore the vectors). A failed read falls back to the cold start,
so `bye -u N` on a unit that is not there is still a unit-1 reboot.

The requested unit rides a handoff in main page 3, **`$03E0`-`$03E2`**:
magic `$42 $59` (`'B' 'Y'`) and the unit. `handoff.h` documents it; stage 1
(`stage1.S`) is its only consumer -- at entry it takes the unit for every
read of that boot, records it in `BI_UNIT` (stage 2 and the kernel's root
mount follow it), and clears the magic. A Ctrl-Reset after a chain boot
therefore falls back to unit 1: the card ROM always loads block 0 of unit 1
and stage 1 finds no signature. The magic is written only after the read
succeeded, so a failed read leaves no stale request. The kernel's own mount
needs no change: `os/maux/direct/direct.s`'s `vfs_mount` already takes the
slot, the dispatch and the unit from the boot-info block.

HOST proof: `scripts/check-bye-unit.py` (the whole chain in `sim.c`, unit 2
in `--unit2-rw`), `scripts/check-bye-args.py` (the real `bye.bin`'s argument
parsing in a2emu65) and the handoff cases in `scripts/check-a2boot-emu.py`.

## Tests

`scripts/test-a2boot.sh` (HOST). Not yet run on MAME or hardware.

## Booting from a Disk II floppy (A2-932)

`scripts/build-a2boot-floppy.sh` makes a 140 KB `.dsk` (DOS order; also the `.nib` the CPU
harness reads) that a slot 6 Disk II boots on a //e: its ROM reads track 0 sector 0 to `$0800` and
enters it with X = `$60`; that and what follows load stage 2 to `$0C00` and enter it at `$0C04`
as stage 1 does. No ProDOS, no SmartPort: the sectors are read by the code here.

| piece | where | size |
|---|---|---|
| `floppy/boot0.s` | track 0, physical sector 0, `$0800` | **249 of 256 B** (7 free): the whole GCR 6-and-2 decoder (the decode table built the way the ROM builds it, address and data fields, the 4-and-4 and 6-and-2 checksums, the two-bit pieces put back), and the reading of boot1; `rdsec` and `nib` are what boot1 calls |
| `floppy/boot1.s` | physical sectors 2 and 4, `$0900` | **280 of 512 B** (232 free): the load of stage 2 a sector at a time, the stepper seek, the retries, the error message, the check of stage 2's mark, the boot info and the entry |
| stage 2 | the rest, 8,682 B now (of 8,704) | 34 pages: track 0 physical sectors 6 8 10 12 14 1 3 5 7 9 11 13 15, then tracks 1 and 2 in the order 0 2 4 6 8 10 12 14 1 3 5 7 9 11 13 15 |

Every sector wanted is two sectors after the last, not the next: the decoder is still
busy after a data field when the next address field goes by, so a sector read straight after
another waits a turn of the disk (about 210 ms). Measured in the harness on a 27-page stage 2: 0.99 s
in this order, 6.03 s in the order of the sectors. The whole of stage 2 was 32 pages when that was measured: 1.32 s
(1,349,342 cycles); it is 34 pages now. `scripts/a2floppy.py plan N` prints where the pages are. Unused sectors are
zero.

**Reading.** `rdsec` looks for D5 AA 96, checks the address field's four 4-and-4 values against
each other (volume xor track xor sector must be the fourth) and against the track and sector it
wants, then for D5 AA AD, reads 86 + 256 nibbles with a running xor, takes the checksum nibble, and
puts the two-bit pieces into the low bits. It gives up (carry set) after 48 address fields that are
not the one (three turns), and on a checksum that does not come out, and boot1 tries a sector 6
times before it prints `A2BOOT: DISK II READ ERROR` and stops. boot0 reads boot1's two sectors
without limit, as the ROM does: a disk without them has nothing to say. The nibble loops are the
Disk II ROM's: 28 cycles from one nibble to the next, and one comes every 32.

**Seeking** is a half-track at a time: the next phase on, 12 ms, the old one off, 12 ms
(`seek` in `boot1.s`; two half-tracks a track). The ROM leaves the head on track 0, so that is
where boot1 starts; stage 2 at 8,682 B ends on track 2, and the head stays there with the motor on.

**Boot info at the handoff** (`$0300`, which stage 2 completes): BI_SLOT 6, BI_UNIT 1 (drive 1),
BI_SP_ENTRY, BI_BLK_ENTRY and BI_FS_START all 0, X = `$60`. A zero SmartPort entry is how stage 2
knows it was loaded from a Disk II: it says so (`Disk II boot: slot 6 drive 1`) and
stops. It has no reader for a file system on a floppy yet; this is the loader, not the volume.

**Limits.** 16-sector (P6) Disk II formats only, drive 1, the 35-track 140 KB medium; stage 2 is
at most 34 pages (8,704 B). boot0 and boot1 run on a plain 6502 (the CPU check is stage 2's). Not verified on
a real drive: the sector timing and the stepper delays are those of the ROM and of DOS 3.3's, but the
only Disk II here is `sim.c --disk2`, a model with nibble timing, a one-shot data latch and a
four-phase stepper. `scripts/test-a2boot-floppy.sh` builds the floppy twice, checks that its nibbles
are CiderPress II's byte for byte, and boots it in the harness: the load, a try for every sector, the
seek, retries, a missing sector, the handoff.
