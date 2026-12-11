# Direct Minix boot, Phase B: maux with no ProDOS (A2-879)

`a2boot` (../a2boot) loads this kernel from `/boot/maux` on a Minix v2 volume.
No ProDOS code is on the volume or in memory.

    os/maux/build.sh patched            # once
    scripts/build-direct-minix-image.sh [--out FILE] [--cmdline "..."]
    scripts/test-direct-minix.sh        # HOST tests

**Needs:** 65C02, at least 61 RamWorks banks (4 MB in practice), a SmartPort
card, and **a mouse card or Mockingboard**: without a timer the keyboard is
never read (the boot messages say which was found). Not yet run in MAME or on
hardware.

## How it works

The maux kernel reaches storage only through the ProDOS 8 MLI. Here `$BF00`
jumps to glue at `$1000` which hands the call to `pdos.c`, an implementation
of those calls on the Minix library, in RamWorks bank 59. FDs are Minix
inodes; `lseek` is `SET_MARK`; paths are Minix paths from `/`.

| file | what |
|---|---|
| `pdos.c`, `pdos.h` | the calls, on `minix_ro`/`minix_rw` (host-testable) |
| `b59_direct.c` | the bank-59 entry |
| `direct.s` | `$BF00` glue, reboot, interrupt gap; run-once `__init` and boot messages |
| `kernel/` | maux patch, applied to a private copy of the patched tree |
| `vfs/` | fixes to the pinned Minix VFS, for this build only |

## Memory

| where | what |
|---|---|
| main `$1000-$126F` | resident glue (768 B reserved) |
| main `$1300-$1AFF` | LSEG, as before |
| main `$2000-$A4A0` | flat kernel, 33,953 B (ProDOS build: 34,811) |
| main `$A800-$B3FF` | `__init`; the io_buffer pool afterwards |
| main `$B400-$BFFF` | KSEG staging, gone after boot |
| main `$BF00-$BFFF` | the global page the kernel expects, built by `__init` |
| LC bank 2 `$D400-$DFFF` | KSEG, as before |
| LC bank 1 `$D000-$DFFF`, bank 2 `$D000-$D3FF`, `$E000-$FEFF` | ProDOS's, now **free (about 13 KB), not yet used** |
| aux bank 59 | Minix library and `pdos.c`; under 300 B free |

## Differences from the ProDOS system

- `df` prints no rows: it lists volumes under `/mnt`, and there are none.
- `ln` (hard link) is refused. `chown` has no tool.
- There is no clock: new files carry no date.
- Directory listings show names up to 15 characters.
- `SET_MARK` past end of file is allowed (POSIX).
- No block devices through `/dev/sNdM`, no loop mounts, no `cutover`.
- `console=serial` copies the boot messages to the SSC at `baud=`; the shell
  stays on the screen.
- `bye` closes files and cold-starts through the reset vector. The `bye`
  program still says "for ProDOS".
- The boot log is in `/var/log/dmesg` (`cat` it; there is no `dmesg` command).

## RTS/CTS

On while the SSC is interrupt driven (`SYS_NET` init: PPP, SLIP). RTS drops at
192 bytes in the 256-byte ring, from the interrupt handler, and rises when a
read drains it below 64. It is also dropped around each file call, which masks
interrupts. A byte sent while held raises RTS for that one character (the
6551 stops its transmitter with RTS high). XON/XOFF still applies to a polled
port.
