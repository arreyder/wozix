# a2boot — Direct Minix Boot, Phase A (A2-878)

Boots a Minix v2 volume on a SmartPort card with no ProDOS.

| stage | where | size limit | what it does |
|---|---|---|---|
| 1 | boot block, run at `$0801` | 512 B | loads stage 2 by SmartPort `READ` |
| 2 | file `/boot/a2boot`, run at `$0C00` | 8 KiB | machine check, menu, loads a kernel |

Needs a 65C02 (stage 2 says so on a 6502) and auxiliary memory.

## Build and install

    scripts/build-a2boot-image.sh [--out FILE] [--cmdline "cols=40 quiet"]
    scripts/a2boot_image.py install --stage1 stage1.bin --image VOLUME

Stage 1 holds the sector numbers of `/boot/a2boot` (up to three runs).
**Replacing that file means running `install` again.** Kernels can be
replaced freely.

## On the volume

| file | use |
|---|---|
| `/boot/maux` | default kernel |
| `/boot/maux.old` | the other choice |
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

Countdown (3 s): `1` or Return boots `maux`, `2` boots `maux.old`, any other
key opens the menu. `6` selects the Slot 6 Disk II ROM from the countdown or
menu. Menu: `1`, `2`, `6`, `o` (edit options; Return keeps, Esc drops),
`r` (reboot). The Disk II transfer restores main memory, motherboard ROM,
slot ROM, text page 1 and a clean stack before jumping to `$C600`.

## Kernel image ("A2K1")

Sector 0: `A2K1`, version 1, segment count 1–8, u16 entry; from offset 16,
8 bytes per segment: type (0 main, 1 aux), bank, u16 address, u16 length,
2 reserved. Segment data follows from sector 1, each padded to 512 bytes.
`a2boot_image.py kernel --out K --entry 0x2000 main:0x2000:FILE aux1:0x4000:FILE`

- Main segments: anywhere in `$0800-$BFFF`; together at most 47.5 KiB.
- Aux segments: `$0200-$BFFF`; not in the highest bank (main segments are
  parked there until the jump).
- File size: at most 7 + 256 KiB (one indirect block).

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
| 12 | 2 | SmartPort dispatch address |
| 14 | 2 | ProDOS block-driver address |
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

## Tests

`scripts/test-a2boot.sh` (HOST). Not yet run on MAME or hardware.
