# Direct Minix boot, Phase B: maux with no ProDOS (A2-879)

`a2boot` (../a2boot) loads this kernel from `/boot/maux` on a Minix v2 volume.
No ProDOS code is on the volume or in memory.

    os/maux/build.sh patched            # once
    scripts/build-direct-minix-image.sh [--out FILE] [--cmdline "..."]
    scripts/test-direct-minix.sh        # HOST tests
    scripts/build-direct-workstation-image.sh   # the card with everything
    scripts/test-direct-workstation.sh  # HOST tests of it

**Needs:** 65C02, at least 61 RamWorks banks (4 MB in practice), a SmartPort
card, and **a mouse card or Mockingboard**: without a timer the keyboard is
never read (the boot messages say which was found). Not yet run in MAME or on
hardware.

## How it works

The maux kernel reaches storage only through the ProDOS 8 MLI. Here `$BF00`
jumps to glue at `$1000` which hands the call to `pdos.c`, an implementation
of those calls on the Minix library, in RamWorks bank 59. FDs are Minix
inodes, `lseek` is `SET_MARK` and paths are Minix paths from `/`.

For raw reads, `__init` queries units 1 and 2 on each SmartPort identified by
a2boot. It publishes online readable disks in DEVLST and saves their dispatch
addresses in DEVADR. The kernel already uses that list for `SYS_DEVLIST` and
`/dev/sNdM`. The resident glue handles the kernel's `READ_BLOCK` directly,
using its fixed parameter list, then restores the root dispatch. Raw writes
remain disabled. The private MLI scratch area occupies `$BF04-$BF0F`.

| file | what |
|---|---|
| `pdos.c`, `pdos.h` | the calls, on `minix_ro`/`minix_rw` (host-testable) |
| `b59_direct.c` | the bank-59 entry |
| `direct.s` | `$BF00` glue, reboot, interrupt gap; run-once `__init` and boot messages |
| `kernel/` | maux patches, applied to a private copy of the patched tree: `0001` boot without ProDOS, `0002` `SYS_POLL` on the console keyboard, `0003` a killed process closes its pipes, `0004` `^C` stops a program that is still loading, `0005` `COPYOUT_ENTRY` copies four bytes a round, `0006` preserves block I/O status across LC bank selection |
| `vfs/` | direct-only speedups to the pinned Minix VFS, `0003` free counts a byte at a time, `0004` 128-byte bank copies, `0005` `mx_copy` in assembly, `0006` `mx_read` once a zone, `0007` directories walked in the cached zone, `0008` a write counter for `pdos.c`'s remembered path, `0009` the free count, directory scan and name copy in assembly |

Both builds use the [shared series](../vfs/b59-patches/README.md) for
the missing double-indirect zone check and the page-1 IRQ window. The
resident entry at `$101F` calls the same guard in either build.

## The workstation card (A2-882)

`build/disks/maux-direct-workstation.hdv`, 16 MiB, `play-maux.sh minix-root`:
the release tools, the 83 lab tools and the classic //e tools (168 programs),
manual pages, `/root`. It boots to `/bin/msh` (TAB completes) with
`HOME=/root`, `PATH=/bin`; `/etc/rc` clears `/tmp`, runs `service boot` from
`/etc/rc.conf` and shows `/etc/motd`. Init uses `/bin/sh` where there is no
`msh`.

The lab tools parse and write plain `LF` text; `msh` redirections and the
release tools use maux text (high bit, `CR`). So `cat` of a lab config file
(`/etc/passwd`, `rc.conf`) shows without carriage returns.

## Memory

| where | what |
|---|---|
| main `$1000-$12F9` | resident glue (768 B reserved, 6 B spare) |
| main `$1300-$1AFF` | LSEG, as before |
| main `$2000-$A5F8` | flat kernel, 34,297 B with 495 B free below `$A7E8` |
| main `$A800-$B3FF` | `__init`; the io_buffer pool afterwards |
| main `$B400-$BFFF` | KSEG staging, gone after boot |
| main `$BF00-$BFFF` | the global page the kernel expects, built by `__init` |
| LC bank 2 `$D400-$DFFF` | KSEG, as before |
| LC bank 1 `$D000-$DFFF`, bank 2 `$D000-$D3FF`, `$E000-$FEFF` | ProDOS's, now **free (about 13 KB), not yet used** |
| aux bank 59 | Minix library and `pdos.c` (own link script, `b59.ld`); the image ends `$B5C3`, 1,549 B below the fixed page at `$BBD0` |

## Speed and interrupting (A2-885)

`scripts/bench-direct-workstation.py SIM CARDROM IMAGE [--profile DIR]` times
shell commands on a cold boot in the CPU harness (`os/maux/a2boot/test/sim.c`),
from the Return key to the last output, and counts the SmartPort blocks
moved. The harness card is instant, so the disk is not in the cycle counts:
the script adds an assumed 12,000 cycles a block for an estimate. `--profile`
writes a PC histogram per command (`k` kernel, `v` bank 59, `u` user).

Most of a command's time was the file layer: a 512-byte read cost 78,000
cycles, 150 a byte, in a bit-at-a-time free count (`df`), 32-byte bank
copies, a compiled `mx_copy`, and a directory read that restarted from the
first entry for every block. Round 2 (A2-888): `mx_read` and the directory
walks did their 32-bit arithmetic and zone lookup for every 128-byte piece or
32-byte entry; a read went through a 512-byte stage; and every path lookup
(the shell's, then the kernel's three) re-read the same five zones through the
3-slot cache. `--blocks FILE` logs each block the card is asked for, to replay
against other cache sizes.

`top` reads keys with `maux_poll` on the console (`q`, `Q`, Esc, `^C` quit;
`c`, `p`, `m` sort; Space redraws). Other kernels refuse that poll and `top`
falls back to sleeping, where only `^C` quits.

`^C` signals the job the shell declared with `SYS_TCSETFG`; `msh` declares the
child it waits for, and a `^C`-killed child ends the typed line (so a loop
stops). The kernel closes a killed process's pipe ends at once, so a shell
reading `$(...)` sees EOF. A `^C` typed while a program is still loading (several
seconds on a real card) used to be lost, because the job is declared only when
the spawn returns; the loader now stops at its next chunk and the spawn fails
with `EINTR` (kernel patch `0004`; the first ~1.5 s, while `msh` parses the line
and searches `PATH`, is still unprotected). The console takes ESC and the next key for a Meta
pair, so the first key typed after Esc is dropped, here as at any prompt.

## Assembly in the VFS bank (A2-890)

`b59asm.s` holds the loops the compiler made 3-5 times too big: `mx_count_free`
(whole: it calls `mx_cache_get` and `mx_irq_gap` itself and keeps its state in
callee-saved cells it pushes and pops), `mx_dirfind` (a directory zone scan) and
`mx_namecpy`. `b59ref.h` has their C versions, which the host builds use;
`scripts/test-b59-asm.sh` runs the assembly on the 65C02 simulator (`mos-sim
--cmos`) against them and a fake cache: 1,092 checks, and each mutation tried
(a table entry, a bound, an offset) fails it. The ABI used: pointers and the
integers after the first take `rc2..` in order, the first integer takes
`A:X`, an integer result is in `A`/`A:X` and **a pointer result is in
`rc2:rc3`**. With `mx_dir_step` reading from the cached zone, `mx_read` has no
caller left here and the linker drops its 1.2 KB: the bank went from 159 B free
to 1,549 B.

`COPYOUT_ENTRY` (main to a process bank: the program load, a fork, every disk
block) patches four `lda/sta abs,y` pairs once per call and copies four bytes a
round, about 13.2 cycles a byte against 15.6; it runs in RAM and `RAMWRT` is
still main while it patches, so no Language Card is involved.
`scripts/test-copyout.py` runs the built kernel's routine under `a2emu65` for 28
lengths (0-255) at 7 alignments including page crossings, checks the guard bytes
on both sides, that `RAMRD` and `RAMWRT` are main again, and the error codes for
a target page in `$C0-$CF` and `$D0+`. `COPYIN_ENTRY` (bank to main) lives in the
63-byte page-1 slot and stays as it was.

## Differences from the ProDOS system

- The release `df` lists volumes under `/mnt`, and there are none; `df PATH`
  and the lab `df` work.
- There is no clock: new files carry no date.
- Directory listings show names up to 15 characters.
- `SET_MARK` past end of file is allowed (POSIX).
- Read-only `/dev/sNdM` for SmartPort disks present at boot. No loop mounts or `cutover`.
- `console=serial` copies the boot messages to the SSC at `baud=`; the shell
  stays on the screen.
- `bye` (and Ctrl-Reset) stops the timer, both Mockingboard VIAs and the SSC,
  closes files, puts `$03FE` and the card `$FFFE` back as the boot found them,
  and cold-starts through the reset vector. The card ROM runs with interrupts
  on, so nothing may be left armed (A2-881).
- The boot log is in `/var/log/dmesg` (the lab `dmesg` reads it).

## RTS/CTS

On while the SSC is interrupt driven (`SYS_NET` init: PPP, SLIP). RTS drops at
192 bytes in the 256-byte ring, from the interrupt handler, and rises when a
read drains it below 64. It is also dropped around each file call, which masks
interrupts. A byte sent while held raises RTS for that one character (the
6551 stops its transmitter with RTS high). XON/XOFF still applies to a polled
port.
