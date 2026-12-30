# Direct Minix boot, Phase B: maux with no ProDOS (A2-879)

`a2boot` (../a2boot) loads this kernel from `/boot/maux` on a Minix v2 volume.
No ProDOS code is on the volume or in memory.

    os/maux/build.sh patched            # once
    scripts/build-direct-minix-image.sh [--out FILE] [--cmdline "..."]
    scripts/test-direct-minix.sh        # HOST tests
    scripts/build-direct-workstation-image.sh   # the card with everything
    scripts/test-direct-workstation.sh  # HOST tests of it

**A2-1191:** the image builders cache the kernel and the VFS/LC banks by a
content stamp over their sources, the patch stacks and the toolchain
binaries, and stage the `/bin` tool set with `a2minix populate` (one
deterministic tree walk). An unchanged rebuild skips the kernel `git am` +
Merlin and the LLVM-MOS/ca65 links and is **byte-identical** to a full
build; `--rebuild` (or `rm -rf build`) forces every stage.

**Needs:** 65C02, a SmartPort card, **at least 7 RamWorks banks (448 KiB)** —
8 banks (512 KiB) with the tmpfs — and **a mouse card or Mockingboard**:
without a timer the keyboard is never read (the boot messages say which was
found). The VFS, tmpfs and optional dedicated KEXT bank place themselves
from a2boot's bank probe (A2-1108/A2-4230): the VFS is the top bank (N-1,
ZP `$54`), the main segments park in banks-2, the tmpfs is banks-3 (ZP
`$53`) and a2boot v4 adds the dedicated KEXT bank at banks-4 (ZP `$55`) on
cards with at least 9 banks (`A2K_KEXT_MIN_BANKS`); the tmpfs is left out
entirely below 8 banks and the KEXT bank below 9, so the
same volume loads on 256 KiB, 512 KiB, 1 MB and 4 MB cards. 4 banks
(256 KiB) boot but cannot schedule a shell — the idle process, the shell
and a foreground program each need a pool bank — so 256 KiB is routed to
Wozix-128's process swapping (A2-1122). Every other bank 1..N-2 (except
the KEXT placement on 9+ bank cards) is a process bank; `PRC_BANKPROBE`
skips `$53`, `$54` and `$55` (patch 0063). The `a2-1114` line was
MAME-qualified by A2-1125 (2 boots,
62 + 77 checks, 64-bank split card, `ws.hdv` `bc0d5cf7…`); this merged
P5.2 line is pending re-qualification.

## How it works

The maux kernel reaches storage only through the ProDOS 8 MLI. Here `$BF00`
jumps to glue at `$1000` which hands the call to `pdos.c`, an implementation
of those calls on the Minix library, in the card's top banks (A2-1108: the
VFS bank is banks-1). FDs are Minix
inodes, `lseek` is `SET_MARK` and paths are Minix paths from `/`.

For raw reads, `__init` queries units 1 and 2 on each SmartPort identified by
a2boot. It publishes online readable disks in DEVLST and saves their dispatch
addresses in DEVADR. The kernel already uses that list for `SYS_DEVLIST` and
`/dev/sNdM`. The resident glue handles the kernel's `READ_BLOCK` directly,
using its fixed parameter list, then restores the root dispatch. Raw writes
remain disabled. The private MLI scratch area occupies `$BF04-$BF0F`.

`dos33cp -l IMAGE` lists a DOS 3.3 catalog, and `dos33cp -x IMAGE NAME OUT`
extracts a file without overwriting an existing output. IMAGE is a 140 KiB
DOS-order `.do` or `.dsk` image, or a seekable raw block device exposing those
same bytes in DOS order. Binary and BASIC files have their DOS headers removed
and are truncated to the stored payload length. Other file types retain their
sector bytes, including padding. `timer=off` disables timer setup and makes
the direct system's keyboard unavailable. `nodrv=NAME` and `nodrv=all` are read
by `__init`'s driver loader (see "Micro-drivers" below).

| file | what |
|---|---|
| `pdos.c`, `pdos.h` | the calls, on `minix_ro`/`minix_rw` (host-testable) |
| `b59_direct.c` | the bank-59 entry |
| `direct.s` | `$BF00` glue, reboot, interrupt gap; run-once `__init`, the micro-driver loader and boot messages |
| `kext.s`, `kext.cfg` | A2-4230 PR1 dedicated KEXT bank image: 6-byte leaf call gate at `$0200` (`jmp $0203` / `lda #$4B` / `rts`), staged by a2boot v4 in aux bank `banks-4` at 9+ banks; empty of cold modules in PR1 |
| `drv/` | boot-time micro-drivers (`drv.inc`, `drv.cfg`, `nsc.s`: the No-Slot Clock) loaded from `/lib/drv` into the card's free RAM at boot (A2-929) |
| `kernel/` | maux patches, applied to a private copy of the patched tree: `0001` boot without ProDOS, `0002` `SYS_POLL` on the console keyboard, `0003` a killed process closes its pipes, `0004` `^C` stops a program that is still loading, `0005` `COPYOUT_ENTRY` copies four bytes a round, `0006` a uid and gid for every process, `SYS_CRED`, and `kill` between users only for root, `0007` a session id for every process, and the x bit asked of a warm spawn, `0008` banks and file slots kept for root, and a console wake at the front of the run queue, `0009` preserves block I/O status across LC bank selection, `0010` `COPYIN_ENTRY` runs in the Language Card, `0011` and `0012` pace the serial line and add the idle receive mode, `0013` a read or write with bit 15 of its count set fails `EAGAIN` instead of waiting (`O_NONBLOCK`), `SYS_POLL` reports a pipe's room and hang-ups, and a drained pipe wakes pollers `0014` LSEG2, where the cold code of `0012`, `0013` and `SER_DETECT` live (`NB_CALLPARM`/`NB_BLCK` stay in LSEG, main RAM, so the bank 1 island can jump to them; the boot image now has the loader's maximum of 8 segments), `0015` socket descriptors on a driver's hook, `0056` a forced `SYS_KILL` closes all the victim's fds before the parent reaps, `0057` `SCH_TICK` makes at most one switch per tick (A2-775), `0058` loader 1 KiB chunks (A2-2932), `0059` type-checked unlink/rmdir in the flat kernel (A2-3678), `0060` quota-aware direct socket listeners (`ksockctl.s`, A2-3525), `0061` native `PD_STAT` (`0xDE`) broker in the LC Bank-1 island (A2-3860), `0063` excludes the ZP `$55` dedicated KEXT bank from `PRC_BANKPROBE` (A2-4230), `0064` reclaims 4 B flat headroom with 65C02 `bra` tail branches (A2-4266) |
| `vfs/` | direct-only fixes and speedups to the pinned Minix VFS: `0003` free counts a byte at a time, `0004` 128-byte bank copies, `0005` `mx_copy` in assembly, `0006` `mx_read` once a zone, `0007` directories walked in the cached zone, `0008` a write counter for `pdos.c`'s remembered path, `0009` the free count, directory scan and name copy in assembly, `0010` `mx_perm`: rwx, search, sticky and the owner of what is created, `0011` a clock for the inodes and a volume that stays dirty once mounted |

Both builds use the [shared series](../vfs/b59-patches/README.md) for
the missing double-indirect zone check and the page-1 IRQ window. The
resident entry at `$101F` calls the same guard in either build.

## The workstation card (A2-882)

`a2xterm [-d DISPLAY] [-e command]` is a preliminary remote X11
terminal. It defaults to an interactive `/bin/msh` child and supports
basic cursor controls and 24 lines of scrollback via Page Up and Page Down.
By default it uses a built-in evdev US-ASCII keymap and fixed 8x13
font metrics with no `GetKeyboardMapping`/`QueryFont` startup queries
(A2-1047); pass `-q` to query the live server keyboard map and
fixed-font metrics instead. Its HOST tests include a mock X server and
a pipe-connected child. A2-1069 exercised the zero-query and `-q` sessions
in MAME (224 B / 248 B startup wire); physical X11 remains unqualified.

The gateway receive window defaults to eight wire bytes on both sides
(`-max-credit 8` / `NET_REPLY_WINDOW=8`); both settings must agree.
Values 1 through 8 are accepted, and `A2_NETGW_CREDITS` /
`NET_REPLY_WINDOW` override the default. The guest retries with a
one-byte window after a frame timeout. The default window 8 is
EMU-qualified (A2-1069: 66/66 `httpd` replies, multi-credit bursts);
non-default larger windows and physical qualification remain open.


`build/disks/maux-direct-workstation.hdv`, 16 MiB, `play-maux.sh minix-root`:
the release tools, the playground card's 84 tools and the classic //e tools
(186 programs in `/bin`),
manual pages, `/root`. It boots to `/bin/msh` (TAB completes) with
`HOME=/root`, `PATH=/bin`; `/etc/rc` clears `/tmp`, runs `service boot` from
`/etc/rc.conf` and shows `/etc/motd`. Init uses `/bin/sh` where there is no
`msh`.

The lab tools parse and write plain `LF` text; `msh` redirections and the
release tools use maux text (high bit, `CR`). So `cat` of a lab config file
(`/etc/passwd`, `rc.conf`) shows without carriage returns.

The checkout-local `scripts/play-maux.sh minix-root` accepts `--netgw`,
`--slip` or `--ppp`. The gateway permits LAN and Internet destinations.
For SLIP, start `service netd start` at the prompt. For PPP, start
`pppnetd -b 9600 -t &`. The card keeps both daemons off by default and
provides `/var/run` for their state. The launcher uses a scratch card and
`--keep` preserves it. HOST checks cover wiring and contents. MAME
qualification: `--slip` passed A2-1069 (6/6 checks, `ping` 2/2, 0
overruns); `--ppp` remains open.

## Memory

| where | what |
|---|---|
| main `$1000-$12FC` | resident glue (768 B reserved, 3 B spare) |
| main `$1300-$1AFF` | LSEG: 156 B free (the ABI floor is 67 B) |
| main `$2000-$A3E5` | flat kernel (33,765 B, the direct kernel build; A2-4266 patch 0064 reclaims 4 B with `bra` after patch 0063's KEXT-bank skip); **1027 B free** below `$A7E8` (floor **512**; 1 KiB PR headroom policy) |
| main `$0A00-$0ABF` | `COPYIN_LC` as the image stages it (a segment of its own, A2-933): copied to the card first thing, free after |
| main `$A800-$B3FF` | `__init` (code and strings to `$B3E2`: **29 bytes free**, 3 B ABI floor); the io_buffer pool afterwards |
| main `$B400-$B7FF` | KSEG staging until `kseg` has copied it; then `__init`'s BSS (`bi`, the boot log buffer, the driver log: to `$B7C8`) until `bootmsg` has written `/var/log/dmesg` |
| main `$B800-$BBFF` | the rest of KSEG staging; then the driver loader's buffers (the directory block, a 256-byte file chunk, a path: to `$BB4B`), dead when the kernel starts |
| main `$BC00-$BFFF` | KSEG staging, gone after boot |
| main `$BF00-$BFFF` | the global page the kernel expects, built by `__init` |
| LC bank 2 `$D400-$DFFF` | KSEG: `kdevblk.s` since A2-1081, `kstmask.s` (0025) and `ksockctl.s` (0060, A2-3525 quota-aware socket control; **72 B free** to `$E000`). The hosted KSEG loader, `bye` round-trip and cutover stage are omitted from the direct build. The image is padded to the fixed 12-page window |
| LC bank 2 `$D000-$D3FF` | **LSEG2** (A2-964, `0014`, `src/kernel/lseg2.s`): cold code reached through `KSEG_CALL` (112 cycles more than a `jsr`, so nothing on the read or write path); staged at main `$1B00` and copied by `__init` with KSEG; 775 B used of 1,024 (**249 B free**, at the ABI floor) |
| LC `$E000-$E0FF` | `COPYIN_LC` (A2-909): 189 bytes of code (192 B staged, `LC_LEN`), which patches its own operands, in the card's common half. `__init` copies the whole page, staged zero-padded, so `$E0C0-$E0FF` is clear at every boot: the [socket driver ABI's page](drv/sock-abi.md) (A2-982) |
| LC `$E100-$E1FF` | Main IRQ entry (`$FFFE` → `BULK_IRQ`) and the shared VFS/file bulk copy (A2-1003). The copies run with IRQs enabled in bounded windows and service the SSC/timer ISR inside them; task switches wait for the syscall boundary, W5100 indirect-pointer access is serialized, and SmartPort firmware still runs IRQs masked with SSC flow held |
| LC `$E200-$FEFF` | the **driver arena** (7,424 B): `/lib/drv/*.drv` images, below; nothing stays there unless a driver says it is resident. `$FF00-$FFFF` is the vectors and the `RTS` at `$FF58` |
| LC bank 1 `$D000-$DFFF` | the **LC bank 1 island** (A2-1085 + A2-1090 + A2-3860): 2,710 B at `$D000-$DA96` (procmli2, procpool, procsig2 + the IRQ-clean procsig subset, PSTAT, `b1_stat` broker; 1,111 instructions), staged by a2boot's `lcb1:` record (A2K1 v2/v3); the rest free (**1,386 B** to `$E000`). Reached by `B1_CALL`, the `jmp (cell)` stubs and the SYS_PSTAT/SYS_SIGNAL/SYS_SIGPEND/SYS_DUP2/SYS_FDSTAT table slots, not `KSEG_CALL` |
| main ZP `$52`-`$55` | A2-1108/A2-4230 placement plane, written by a2boot's `jump_kernel`: `$52` the live bulk bank (swapped to the tmpfs for a Bank-58 call), `$53` the tmpfs bank (`$FF` = none, below 8 banks), `$54` the VFS bank, `$55` the dedicated KEXT bank (`$FF` = none, below 9 banks; bank `banks-4`). The kernel probe, the page-1 windows and `pdos.c` read them |
| aux bank N-1 (the VFS) | Minix library and `pdos.c` (own link script, `b59.ld`); the merged `-DA2_TMPFS=1` build ends at `$BBBC` (`.bss` + `.noinit`), 244 B below the fixed page at `$BCB0` (the plain build ends at `$B8FA`, 950 B below; A2-3860/A2-3886's native `PD_STAT` (`0xDE`) broker adds +1,220 B `--tmpfs` / +622 B plain, b59.bin 44,486 B `--tmpfs` / 43,816 B plain, bulkio.lc 253 B / 240 B, moving `pd`'s low byte to `$12` `--tmpfs` / `$50` plain; A2-3816's direct 512 B read fastpath adds +138 B loaded image and A2-3826's 16-bit vfs_copy window adds 29 B on both variants, b59.bin 43,266 B `--tmpfs` / 43,194 B plain, bulkio.lc 253 B / 240 B, moving `pd`'s low byte to `$4E` `--tmpfs` / `$E2` plain; both variants include the 64 B / 70 B `SYS_XUNLINK` type check, which moves `pd`'s low byte to `$21` `--tmpfs` / `$3B` plain; A2-3624/A2-3637/A2-3638/A2-3648/A2-3649/A2-3660/A2-3676/A2-3699/A2-3727 headroom reclaim, with `b59.ld` ASSERTs and the build's `llvm-nm` check guarding the `pdos` pool aliases; A2-3676 moved the fixed ABI page from `$BBD0-$BBFF` to `$BCB0-$BCDF` below the gate floor, changing only fixed-page address operands, no instruction-size/BSS-layout change; A2-3699 reclaimed 520 B on both variants by compiling out the host-only cache counters and specializing the 2-slot LRU (patch 0023), looping `mnt_attach`'s superblock copy and sharing/looping `mx_zone_slot_dbl` helpers in `b59asm.s`, and pinning the pdos aliases relative to `pd`, with the `.bss` pad trimmed 19 B so `pd.fs.cache` keeps its pre-reclaim page offset; A2-3727 reclaimed 771 B more on both variants by scanning `mx_lookup` components in place, narrowing the writer split/write-span types (patch 0024), and sharing `mx_zero`/`mx_copy` for dirent/zero-extend buffers, trimming the `.bss` pad 11 B so `pd.fs.cache` keeps its low-byte page offsets); the gated soft stack is `$BCE0-$BFFF` (top `$C000`), 800 B by `scripts/check-b59-stack.py` |
| aux bank N-3 (the tmpfs) | the workstation `tmpfs` backend (A2-1042): a flat 64 KiB bank holding the 32-file table and 256-byte pages for `/tmp` and `/var/run`, reached from the VFS bank through the page-one gateway; the plain direct build omits it |
| aux bank N-4 (the KEXT bank) | dedicated kernel extension RamWorks bank (A2-4230, A2K v4): on cards with at least 9 banks a2boot stages the 6-byte leaf call gate (`kext.s`/`kext.cfg`: `jmp $0203` / `lda #$4B` / `rts`) at `$0200` using ZP `$55` (`$FF` below 9 banks); PR1 is empty of cold modules and has no callers; `PRC_BANKPROBE` excludes the placement from the process free list/pool (patch 0063); the bank is a plain aux 64 KiB bank with the gate at `$0200` |

The consolidated gate-measured ledger is
[`docs/architecture/rc1-memory-map.md`](../../../docs/architecture/rc1-memory-map.md)
(`25847e4`).

## Apple Language Card bank 1: the island and `B1_CALL` (A2-1085, expanded by A2-1090)

The direct build's relocated cold clusters live in Apple bank 1
(`$D000-$DFFF`, `$C08B`, `$C011` bit 7 clear). `os/maux/direct/bank1.s`
(ca65, `bank1.cfg`, 2,710 B) holds the A2-1077 T1 clusters: `procmli2.s`
(`PRC_DUP2_SET`, `PRC_DUP2`, `PRC_FDSTAT`), `procpool.s` (the pool code;
its data stays flat) and `procsig2.s` + the IRQ-clean `procsig.s`
`PRC_SIG_TST`/`PRC_SIG_ZRO`/`PRC_SIG_INH` subset, `PRC_PSTAT`, and
A2-3860's `b1_stat` broker (`bank1_pool.inc`, `bank1_sig.inc`,
`bank1_pstat.inc`, `bank1_stat.inc`). a2boot stages the
image with the `lcb1:` record after the `has_lc` probe (A2K1 v2/v3; v3
only changes the aux bank bytes) and restores `$C082` before the jump. A
version-1 image has no LC records, and an old stage 2 rejects the LC
record, so `/boot/maux.old` rollback stays clean. The kernel reaches the island three ways:

- the `kdisp.s` slots for SYS_DUP2/SYS_FDSTAT/SYS_PSTAT/SYS_SIGNAL/
  SYS_SIGPEND hold the island's fixed vectors ($D003/$D006/$D009/$D00C/
  $D00F): a user process traps with bank 1 selected (the steady state) and
  the direct IRQ path never selects a bank, so an interrupt inside the
  island is bank-transparent;
- the register-passing flat entries (`POOL_INIT`, `PRC_SIG_TST`,
  `PRC_SIG_ZRO`, `PRC_SIG_INH`, `PRC_SIG_DSP`) keep their old addresses as
  5-byte `jmp (cell)` stubs whose cell holds the island vector. The stub
  preserves A/X/Y, so the callers and the argument ABI are unchanged (the
  `B1_CALL` contract clobbers X/Y, which is why those entries are not
  reached through it);
- flat callers with no argument registers use **`B1_CALL`** (procdev.s),
  the `KSEG_CALL` contract with the bank select swapped: `jsr B1_CALL` +
  `da <island entry>` saves RDLCBNK2, selects $C08B, calls, restores the
  entry bank and returns past the inline pointer.

`inc/direct.equ` pins all sixteen vectors (B1_DUP2_SET/B1_DUP2/B1_FDSTAT
= $D000/$D003/$D006 through B1_STAT = $D02D, after B1_SIG_DSP $D01E); the island must not
select an LC bank of its own ($C08B stays in B1_CALL/the stubs), so
`KSEG_CALL` from it composes. The IRQ-reachable `procsig.s` helpers
(PRC_SIGROW/PRC_SIGBIT/PRC_SIG_RD/PRC_SIGWRB/PRC_SIG_SND) stay flat, and
PSTAT's annex bank select and PRC_SIG_ZRO's write-bracket close go through
the flat `PCB_BANK0`/`PCB_ANX_OFF` helpers so the island carries no $C0xx
operand. `check-bank1-map.py` checks the extent, the sixteen vectors, the
`jmp (cell)` stubs, the A2K1 record, the callers and the probe order (with
negative controls); `check-banked-kernel-abi.py` checks `B1_CALL`'s bytes
and audits the island (no $C0xx operand, no $DFF0-$DFFF, no IRQ opcodes,
every byte reviewed) and enforces the **512 B** flat reserve floor;
`check-direct-bank1.py` (a2emu65) drives POOL_INIT, the five stubs, the
PSTAT/SIGNAL/SIGPEND vectors and `B1_CALL` from both banks against
annex/SIG/PCB state and sweeps interrupt injection across the expanded
entry points.

## Speed and interrupting (A2-885)

`scripts/bench-direct-workstation.py SIM CARDROM IMAGE [--profile DIR]` times
shell commands on a cold boot in the CPU harness (`os/maux/a2boot/test/sim.c`),
from the Return key to the last output, and counts the SmartPort blocks
moved. The harness card is instant, so the disk is not in the cycle counts:
the script adds an assumed 12,000 cycles a block for an estimate. `--profile`
writes a PC histogram per command (`k` kernel, `v` the VFS bank, `u` user).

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
reading `$(...)` sees EOF; a kill through `SYS_KILL` also closes the victim's
files and sockets in the syscall, before the parent reaps (tick-context `^C`/BRK
deaths leave those for the reap). A `^C` typed while a program is still loading (several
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
to 1,549 B (pre-tmpfs).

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
- There is no clock until `settime` or `timesync -s` sets one (A2-902); files made before it carry no date.
- Directory listings show names up to 15 characters.
- `SET_MARK` past end of file is allowed (POSIX).
- Read-only `/dev/sNdM` for SmartPort disks present at boot. No loop mounts or `cutover`.
- `console=serial` copies the boot messages to the SSC at `baud=`; the shell
  stays on the screen.
- `bye` (and Ctrl-Reset) stops the timer, both Mockingboard VIAs and the SSC,
  closes files, puts `$03FE` and the card `$FFFE` back as the boot found them,
  and cold-starts through the reset vector. The card ROM runs with interrupts
  on, so nothing may be left armed (A2-881).
- `bye -u N` (1..8, A2-1294) is the same clean shutdown, but chain-boots
  SmartPort unit `N` instead of unit 1: the kernel reads that unit's block 0
  and enters its boot block, and the handoff in main `$03E0-$03E2`
  (`os/maux/a2boot/handoff.h`) tells stage 1 which unit to follow, so stage 2
  and the root mount come from it too. An absent or bad unit is the usage
  error (exit 2); a read that fails is the ordinary cold start.
- The boot log is in `/var/log/dmesg` (the lab `dmesg` reads it).

## RTS/CTS

With `SYS_NET` enabled the direct kernel pauses the sender on syscall
entry and before a timer tick. Filesystem calls keep the enclosing hold.
The return to user code releases RTS when fewer than 16 bytes remain in
the 256-byte ring. That is the default, and a program that writes the 6551
itself (the gateway client) needs it: with RTS high the chip does not send.
The polled terminal path keeps its 192/64 XOFF/XON thresholds.

The transmit path must never hold RTS against itself: `SER_TXBYTE` asserts
COMMAND `$09` (transmitter on, RTS low) before its TDRE wait, and nothing
between that write and the data may write `$01`. The A2-1132 `--slip` wedge
was exactly this: patch 0026 (A2-1123) wrote `$01` per byte, the first
`netd` write spun in `SER_TXWAIT` forever, and the card sent nothing.
`scripts/check-direct-ssc-tx-enable.py` boots with a silent peer and fails
if a write stops its own transmitter (`--ssc-txc` models the card).

**Idle mode (A2-960): `netd` and `pppnetd`.** With the SSC's IRQ jumper off a
byte is taken only when the kernel looks, the 6551 holds one, and a daemon is
busy or asleep far longer than a character time. A daemon that passes 16 as
`SYS_NET INIT`'s third parameter byte keeps RTS high except while the kernel
is reading the line: in a read or a poll that found the ring empty, and every
eighth tick once a reader has waited (that serves a blocking read with no
deadline). A window ends when about three character times bring nothing or 48
bytes are queued; it raises RTS and reads three more, for what was on the way.
`SYS_NET` avail only looks at the ring. The next `INIT` without the 16 puts the
default back. The code is in LSEG2 (`src/kernel/lseg2.s`), its data in LSEG
(`serlseg.s`).

TX stays enabled across a write and samples RX while waiting for TDRE and, for
about 1.2 characters, the last byte. So a peer can send while we do: the ring
takes it. A STATUS read acknowledges IRQ, so `irqs` in the serial statistics
stays 0 on a line the kernel polls. On the SSC, netd processes up to 128 bytes
between polls and uses the rest of its existing buffer to absorb input during
replies. With buffered input pending it polls against the current tick.

`pppnetd` (A2-977) reads up to 255 bytes at once and, while a poll that does
not sleep finds more (16 reads at most), goes on reading before it serves
requests, runs its timers and writes its status. It used to read 32 bytes a
round, so queued segments waited seconds and `nc` to ports 7 and 13 gave up. A
TCP request's deadline now moves while bytes move (18 s with nothing new, 28 s
in all), and after data that filled the window the daemon waits 6 s, not 2, for
the rest. The kernel's 48 is unchanged: 128 and 208 were tried, and lost
replies, because less of the ring was left for what arrives while the daemon
transmits.

`scripts/check-direct-serial.py` exercises the linked routines in a2emu65.
The workstation suite runs `scripts/check-direct-ssc-burst.py` against
netd and pppnetd with a one-byte receiver and an RTS-aware 9600 8N1 peer,
with the card's IRQ jumper off (the peer may finish two characters after a
pause, and in one posture takes two character times to start again) and on,
and a blocking read in each. It checks loss counters, the sequenced,
checksummed replies, and that RTS is never low and unread for a character
time. Limits: a peer that streams without waiting for replies gets ahead of
the daemon and overflows the ring (230 frames back to back: ring drops, no
overruns; 60: none). After the daemons stop, idle mode and its tick windows
stay until the next `INIT` (up to about 10% of the CPU if nothing reads).
The model assumes the peer honors RTS; it does not model physical adapters or
MAME's timing.

`scripts/check-direct-ppp.py` runs `pppnetd`, `httpget` and `nc` against the
real `a2slipd` over a live socket (`sim --ssc-peer`, held to 1.02 MHz of real
time; about a minute). A 255-byte echo, `nc`'s whole request, is not in it: it
takes 27 to 29 s of the 30 `nc` waits.

## Users and permissions (A2-893)

The console still boots straight to **root's `msh`**. Users are there when asked
for: `login` (root's, mode 0700) starts a session as a user, `su` and `passwd`
(set-user-ID root, mode 4755) and `chpasswd` (root's) manage them. The card has
**root** (password `root`) and **apple**, uid 1000 gid 100 (password `apple`);
change them with `passwd`, or as root `chpasswd apple newpw`.

**Kernel (patch 0006).** Every process has a uid (16 bits, as a Minix inode) and
a gid, in three 48-byte tables in the flat image (`K_UID_LO`, `K_UID_HI`,
`K_GID`), copied from the parent by spawn and by fork; pid 1 is 0/0.
`SYS_CRED` (36): ops 0-2 read the uid's low byte, high byte and the gid into A,
3 sets the uid, 4 the gid; root may set anything, anyone else only what they
have (`ERR_PERM` $F1, `EPERM`). The SDK has `getuid`, `geteuid`, `getgid`,
`getegid`, `setuid`, `setgid` over it (on a kernel without the call the first
four are 0, as before). A process has **one** uid: there is no real/effective
pair. A program whose file mode has the set-user-ID bit gets its owner's uid
when it is spawned (`K_SUID`, written by the VFS bank while the loader opens
it, cleared at the start of every spawn). `kill` needs the caller to be root or
the target's user. Flat kernel: 34,303 B before, 34,673 B after (limit
`$A7E8`: 489 B spare before, 119 after).

**File checks (library patch 0010, `pdos.c`).** The glue sends the caller's pid,
uid and gid in mailbox bytes 4-7 (`pd_who`); `mx_perm` takes the owner, group
or other bits (root passes). Searching a directory needs x on it (`mx_dir_scan`:
every path walk); adding or removing an entry needs w and x on the directory
(`rw_prep_parent`, `rw_dir_remove`, both parents of a rename); a sticky directory
(01000, `/tmp` is 1777) lets only its owner or the entry's owner (or root)
remove or rename an entry, including when a rename would replace it. A file or
directory is created owned by the caller. `open`: the kernel's own program load
asks for x (and read needs no r); a read-only open needs r; append, w; any other
is for either (ProDOS has no write-only) and each `read` and `write` is checked
again. `chdir` needs x, `chmod` and set-file-info the owner, `chown` (the uid)
root. Bank 59: 1,549 B free before, **358 B after** (the image ends at `$BA6A`;
the glue `$1000` grew 35 B, 35 B free).

**Files.** `/etc/passwd` is `name:hash:uid:gid:gecos:dir:shell`; the hash is `$`,
a 4-character salt and 11 characters of an XTEA Davies-Meyer function stretched
16 rounds (`apps/maux/pwhash.h`, `scripts/a2pw.py` is the same in Python and
seeds the card; 0.8 s to check 12 characters on the 65C02, 1.7 s for 24). `*` locks an account; empty is no
password. `passwd` and `chpasswd` write the file under `/etc/passwd.lock` (made
with O_EXCL, five tries a second apart), a whole new file `/etc/passwd.new`, and
`rename` it over the old: a reader never sees half a file. `login` notes the
session in `/var/run/utmp` for `who` and `w`; `getty -l` runs `login` on the
serial line. `credtest` runs the permission matrix on the card as three users.

**What it does not do.**
- `su` and `passwd` cannot tell root from anyone else (one uid per process), so
  they always ask for the account's password. Root resets a lost one with
  `chpasswd`, which only root can run (mode 0700, the loader checks x).
- A file's gid is also its ProDOS aux type (a program's load address), so
  **set-group-ID is not honoured**, and a file's owner may set its gid; only
  the primary gid is used (no supplementary groups, though `id` lists them).
- `stat`, `ls -l` and `lsx` show the real permission bits (the 12-parameter
  GET_FILE_INFO, A2-2800) but not the owner or group: owner and group read 0
  from the ProDOS file info, and `/tmp` (tmpfs) still has only the access-byte
  synthesis. `a2minix stat` and `credtest` show and enforce the real owner
  and group.
- The hash is in the world-readable `/etc/passwd`, so a short password can be
  guessed offline; there is no `/etc/shadow`.
- The kernel shares an open file between processes that open it read-only
  (`PRC_OPEN`, the `:join` path) without asking the VFS, so a file one process
  already has open can be opened read-only by anyone while it is.
- Device files (`/dev`), the console, the serial port and the system calls
  `SYS_HALT` and `SYS_BYE` have no owner or mode: `bye`, `shutdown`, `mount`,
  `umount` and `fsck` are mode 0700 on the card, but a program can call the
  kernel itself. Per-terminal ownership is Phase 2.
- `login` reads a pipe a byte at a time (the libc line buffer would take the
  shell's input), and cannot hide the password on a terminal that echoes
  locally, as `getty` presents the line.
- The `rename` over `/etc/passwd` removes the old name before the new one
  appears (library `mx_rename`): a power cut in that instant leaves no
  `/etc/passwd`, with `/etc/passwd.new` complete.

## Terminals, sessions, hangup, write and wall (A2-896)

**Per-terminal `^C`.** The kernel already kept a foreground job per console
(`VC_FGJOB[console]`, `SYS_TCSETFG`): `^C` typed on one of `tty1`-`tty4` stops
that console's job and no other. A2-896 tests it (a shell on `tty2` started with
`msh -i </dev/tty2 >/dev/tty2`, a `sleep` on each console, `^C` on each in turn).
A serial line has no console and no `SYS_TCSETFG`, so **getty** does it: it asks
for a **session** (below), and a `^C` (0x03) from the line is SIGINT to the
session's jobs (every member but getty and the shells that read the line: msh,
or login and the user's shell). `^C` on the console touches nothing of a getty
session and the reverse. Background jobs die with a `^C` (there is no job
table to ask); an interrupted half-typed line stays in the shell; no `^Z`.

**Sessions (kernel patch 0007).** The spare byte 6 of each pid's signal row
(`SIG_TBL`) holds a session id, the pid of the process that started it: spawn
and fork copy it, `SYS_CRED` op 5 (`setsid()`) starts one with the caller as
leader, op 6 (`getsid(pid)`) reads any pid's. A process init adopts keeps it,
so a leader that has exited, or a shell that `exit`ed with a job running,
does not hide the rest. getty leads a session of its own; login leads one
unless getty started it.

**`SIGHUP` on disconnect.** When a getty session ends -- the shell exits, `^D`,
getty is signalled, or with `-h` the 6551's DCD (status bit 5) shows the carrier
gone -- everything left in the session gets SIGHUP, a few seconds to go, then
SIGKILL; init reaps them (it already adopts and reaps), so no process, bank or
slot is left. The session also ends when the shell has gone but a background
job still holds its output pipe (getty looks every second). login does the same
at logout for what the user's shell left running. `sesstest` runs it on the card:
fork and spawn children, an orphan found by its session after init adopted it,
SIGHUP, and no slot of the session left, zombies included.

**`write`, `wall`, `mesg`.** `write user [tty]` sends what is typed on standard
input to the user's terminal; `wall [message]` to every live session in
`/var/run/utmp` and to each console with no session on it; `mesg [y|n]` turns
messages off for the caller's own session, in the record's byte 30 (so `mesg`
is set-user-ID root, mode 4755, and finds its record by the caller's session).
A session with messages off is skipped, unless root writes. Root's boot
console has no login record: `write root tty1` names it. login now records the
console it is typed at (`tty1`-`tty4`; SYS_FDSTAT says which) and its session
id; `who` and `w` show them.

**A hole this found in A2-893: the warm spawn.** The kernel keeps a freed bank
tagged with the program it held and gives it to the next spawn of the same
program, with no OPEN (`lazyfree.s`). The freshness probe was a GET_FILE_INFO
and nothing else, so **neither x nor set-user-ID was ever asked** of a warm
hit: anyone could run a root-only program (`chpasswd`, mode 0700) that someone
had run a moment before, and a second `mesg` or `su` lost its set-user-ID. The
loader's GET_FILE_INFO and the probe now go through `PMLI_GFI_EXEC`, which sets
`K_XGFI`; the VFS bank asks for x and notes set-user-ID for those. The same
reuse leaves a freed bank's memory uncleared: login, su, passwd and chpasswd wipe
their password buffers (and the hash function its key) before they return.

**What it does not do.**
- The line's `^C` cannot tell a foreground job from a background one, and does
  not clear a half-typed line.
- `-h` needs a cable that carries DCD; without `-h` a dropped line is noticed
  only when the shell or getty ends.
- Writing to a terminal is courtesy: a device has no owner or mode, so any
  program may open `/dev/ttyN` itself; the kernel `SYS_HALT`, `SYS_BYE` and the
  console are still anyone's.
- A freed bank's memory is not cleared by the kernel (a 46 KB wipe costs 1.8 M
  cycles); only what these tools hold is wiped.
- The CPU harness checks the line with a modelled 6551 (`sim.c --ssc-in`:
  bytes in, carrier drop); a real adapter's DCD and break are MAME or hardware.

## Root's way in, the keyboard first, the clock, the volume's state (A2-902)

**Banks and file slots kept for root.** The kernel leaves `ROOT_RESV` (3) process
banks free to uid 0: any other user is refused (`ENOMEM`) when the free list is
that low, though it may still reclaim a bank a freed program holds. The top
three of the 16 open-file slots (`OFT_COUNT-ROOT_RESV` and up) go to root alone
(`ENFILE`). One routine, `PRC_RESV`, says what the caller may not take; one
scan, `OFT_SCAN`, serves both slot allocators (it replaced two copies). The
caller is `K_CURPID`'s uid, so a set-user-ID program counts as root. `resvtest`
(root) starts a copy of itself that drops to uid 1000 and takes every bank and
slot it is allowed (39 processes on the 64-bank harness), then, with all of it
held, root spawns three processes, opens three files and makes a pipe. With
`ROOT_RESV` 0 the same test fails on all three, and the user gets 42 processes.

**A console wake runs first.** A process woken from a console or serial read
(`TTY_RD_CHAN`..`SER_RD_CHAN`) is put at the *front* of the run queue
(`RUNQ_PUSHF`), not behind every CPU hog; the wake-preempt that already ran it
"next tick" then really does. `lattest` starts N processes that never block and
times a typed line: with 6 hogs it is answered in 8,464 cycles (alone: 11,796);
without the boost it was 144,180 for 3 hogs and 348,465 for 6, a quantum
(about 66 ms) per hog.

**The clock.** There was none: `pdos` returned no time, so every inode had time
0. Now `settime YYYY-MM-DD[ HH:MM:SS]` (or Unix seconds; root only) and
`timesync -s HOST` (RFC 868) set it. It is carried to the file layer as a
SETATTR whose whole mask is `PD_SA_CLOCK` (0x80; the path is not looked at),
which the kernel already passes through, so the kernel needed no new call.
`pdos` keeps `clk_base = time - uptime` and adds the kernel's 60 Hz tick
counter (`K_VBL_TICKS`) divided by 60 on every call but READ; the library's
`mx_now` then stamps a new file or directory (atime, mtime, ctime), a write or
truncate (mtime, ctime; a directory's with each entry added or removed), and a
chmod or chown (ctime). `GET_TIME`, `CLOSE` and `FLUSH` refresh the Global Page
at `$BF90` as ProDOS does, which is where `date` and `time()` read: `date`,
`ls -l` and `stat` show the time of the last such call, to the minute. The
clock is not kept across a boot (set it from `/etc/rc` with `timesync -s`).

**The volume's state.** The mount marks the volume dirty (`s_state` 0) and it
stays so: a call no longer marks it clean when it finishes. `sync` (the SDK's
`sync()`, which was a no-op: a SETATTR with `PD_SA_SYNC`, 0x40, as its whole mask,
for anyone), `bye` and `shutdown` (a CLOSE or FLUSH of all files) flush and
write VALID back; the next
change clears it again, once (`rw_mark_dirty` now does nothing on a volume that
is already dirty, as its comment said it did, so a change costs one
superblock write fewer than before). A volume left mounted - power off - is dirty at the next
boot, which says `WARNING: / was not unmounted cleanly` under the `Mounted /`
line (PD_MOUNT answers `E_DIRTY`, 0xDD, "mounted, but not clean"). Nothing
repairs it: run `fsck`. a2minix's `fsck` reports the state; the host checks of
a guest-written volume now accept that one finding.

**What it does not do.**
- The reserve is by uid 0, not a privilege: a set-user-ID program or a `su` to
  root (A2-893's single uid) is root for it. The process table (48 slots) has no
  reserve of its own: on a machine with more than 48 free banks a user can fill
  the table; the harness's 64 banks run out first.
- `touch`, `date` and `ls -l` have the minute the Global Page has; the library
  stamps whole seconds (`a2minix stat` shows them). Times before 1970-07-14 are
  taken to mean "no clock".
- The kernel is no longer full: 1027 B spare under `$A7E8` with the
  P2.3 + P2.4 folds (2,190 B at `8af099c`; the gate floor is 512 B) less
  A2-3473's 8 B force-kill fd close and A2-775's 2 B SCH_TICK fix, plus
  A2-2932's net 5 B loader change and A2-3765's net 39 B `SYS_GETDENTS` cost,
  less A2-3837's 67 B `PRC_FAILINVAL` factoring reclaim (patch 0052), which
  restores the >=1,024 B flat headroom A2-3765 had dropped to 988 B.
  A2-3860's native `PD_STAT` (`0xDE`) broker spends 28 B (above) and adds
  1,220 B `--tmpfs` / 622 B plain in Bank 59: the merged `--tmpfs` image ends
  at `$BBBC`, 244 B below the fixed `$BCB0` page (the plain build ends at
  `$B8FA`, 950 B below; b59.bin 44,486 B `--tmpfs` / 43,816 B plain,
  bulkio.lc 253 B / 240 B, moving `pd`'s low byte to `$12` `--tmpfs` / `$50`
  plain; A2-3886 packed the wire reply and restored legacy ProDOS error
  codes for the non-PD_STAT native opcodes). Before it, A2-3816's direct 512 B read fastpath adds +138 B loaded
  image over A2-3697 and A2-3826's 16-bit vfs_copy window adds 29 B on both
  variants, b59.bin 43,266 B `--tmpfs` / 43,194 B plain, bulkio.lc 253 B /
  240 B, moving `pd`'s low byte to `$4E` `--tmpfs` / `$E2` plain; A2-3697's
  PD_GETDENTS accounts for +1927 / +1790 B. Before it, both variants include the 64 B / 70 B `SYS_XUNLINK` type check, which moves `pd`'s low byte to `$21` `--tmpfs` / `$3B` plain; A2-3699
  reclaimed 520 B on both variants by compiling the host-only cache
  counters out and specializing the 2-slot LRU (patch 0023), looping
  `mnt_attach`'s superblock copy and sharing/looping `mx_zone_slot_dbl`
  helpers in `b59asm.s`, and pinning the pdos aliases relative to `pd` in
  `b59.ld`; the `.bss` pad was trimmed 19 B so `pd.fs.cache` keeps its
  pre-reclaim page offset (`pd` low byte `$F5` plain / `$E1` `--tmpfs`),
  and the 8-phase `ls`/`ls -l` cycle check is -1.5% to -2.1% with identical
  output and SmartPort counts; A2-3727 reclaimed another 771 B on both
  variants by scanning `mx_lookup` components in place, narrowing the
  writer split/write-span types (patch 0024), and sharing
  `mx_zero`/`mx_copy` for dirent/zero-extend buffers, with the `.bss` pad
  trimmed 11 B to keep the same `pd` low bytes and a faster cycle check
  in all four cases; A2-3676 moved
  the fixed ABI page from `$BBD0-$BBFF` to `$BCB0-$BCDF` inside the 224 B
  below the 800 B gated stack window (`$BCE0-$BFFF`, top `$C000`) for +224 B,
  changing only fixed-page address operands (no instruction-size/BSS-layout
  change), leaving `pd`/`resolved`/`scratch` and cached-zone page offsets
  identical; A2-3624
  reclaimed 1,033 B tmpfs / 1,061 B plain by outlining cold VFS writers,
  sharing disjoint rename scratch, splitting the zone-map double-indirect
  tail, and replacing `__udivsi3`/`__mulhi3` with compact helpers; A2-3637
  moved `mx_zone_slot_dbl` to 65C02 assembly with its non-ZP scratch in
  the bank's `.bss` for another +795 B, keeping Bank-59 `.zp.bss` at
  `$A0-$CF` below kernel high ZP `$D0-$FF`; A2-3638 spent 27 B of that
  gain on a `.bss` alignment pad that restores the pre-reclaim cached-zone
  page offsets for the kernel bulk-copy loops, removing the `ls` cycle
  regression for a net +768 B over A2-3624; A2-3648/A2-3649 then shared
  the Minix writer path scratch with the pdos `scratch`/`resolved` pools
  on `__mos__` and replaced the 64 B `ref_inode` copy with a 12 B child
  metadata cache reusing `node`, while growing that pad so the cached-zone
  page offsets stay put; A2-3660 adds unconditional `drop_paths()` on
  every path-mutator entry and `commit_path()` on every exit (including
  error returns), patch-0022 `_Static_assert` alias bounds, and shrinks
  the pad to 32 B plain / 68 B tmpfs to offset its +39 B / +3 B text, so
  the same addresses and headroom stay put; `b59.ld` ASSERTs and the
  build's `llvm-nm` check guard the pool aliases). A2-3646 caps `b59.ld`'s
  ZP region at `$A0-$CF` and asserts `.zp.bss` ends at or below `$D0`; it
  also pins `mx_zone_slot_dbl`'s structure offsets with `asm_test_layout.c`
  and adds rename/link scratch-alias coverage in `pdos_test.c`.
- The VFS bank's soft stack ($BC00-$BFFF) is nearly all used: `rm -r` reached
  $BC0F (1,009 of 1,024 bytes) on this card, and the static worst case of the
  call graph (`__bank59_run` 464, `mx_rmdir` 427, `rw_dir_remove` 78,
  `rw_dir_write_ent` 40, `mx_write` 78 ...) is 1,183. This task added no frame
  to that chain; it is a risk from A2-882 that is written down here.

## One card: A2-900 and A2-902 together, and the bank's stack (A2-906)

`a2-900` (`lsslot` reading the motherboard ROM safely, `/dev/sNdM` and `lsblk`,
`lsx` past 255 entries, `xsysmon` batching, `halt` and `reboot` as links, the
shared Bank-59 safety series, the hosted console checksum below `PT_HOLD`) and
`a2-902` (users, sessions, the clock, root's reserve) were built apart from the
same base (`61eb087`) and are merged here. Both patch series keep their numbers
(kernel `0009` is a2-900's block status, which was `0006` there and touches only
`procdev.s`). The hosted ProDOS kernel is a2-900's: `MAUXPLAY.SYSTEM`
`bd0c8ddd`, `play.po` `cc14a86a`, with its 8 spare bytes below `PT_HOLD`.

**Space, and where the glue's bytes went.** a2-900 had 6 bytes free in the
resident glue (`$1000-$12FF`); the identity of the caller (A2-893) and the
eight-byte mailbox cost 24 more. They are paid for by one routine, `dv_swap`,
that exchanges the request with the device vectors the mailbox overlays and is
run again to put them back (it replaces two loops and the 8-byte save area), and
by the cells that need no initial value or one byte of it - the interrupt-gap
copy, the saved vectors, the CLOSE-all list - which live at `$BFE0-$BFEB`, the
top of the global page, where nothing of ProDOS's interrupt code is. The glue
now ends exactly at `$12FF` (0 bytes free). The init code has 42 free below
`$B400`; `ok` is a call instead of two (63 bytes).

**The bank's soft stack.** The 1 KiB below `$C000` is shared by the longest
call chain; `__bank59_run -> mx_rmdir -> rw_dir_remove -> rw_dir_write_ent ->
mx_write -> ...` came to 1,183 bytes by the call graph and `rm -r` had touched
1,009, with the register save and the mailbox at `$BBD0` just below. The five
operations that split a path (create, mkdir, link, unlink, rmdir) carried a
256-byte parent path and a 31-byte name each; they now share one pair of 130 and
31 bytes (pdos's paths are at most 129; `mx_rename` already had its own, and
calls unlink and rmdir, so it is separate). The worst chain is **607** bytes, and
the same workload (a ten-deep tree, a 600 KB file, `mv` of directories and
files across directories, `rm -rf`) now touches **576**. The bank has 518 bytes
free (was 128) because the frames and the 256-byte path buffer went.

## COPYIN_ENTRY in the Language Card (A2-909)

`COPYIN_ENTRY` (a process's aux memory to Main: every file read, every syscall
buffer) must run with RAMRD on, and RAMRD governs the fetch of every instruction
in `$0200-$BFFF`, so its code can only be in page 1 or in the Language Card; page 1
has 64 bytes for it. The entry stays at `$0100` (50 bytes, kernel patch `0010`):
if the card reads RAM (`RDLCRAM`) it jumps to `COPYIN_LC` (`copyin.s`, 189 bytes
at `$E000`, the card's common half, which both `$D000` banks show), and with the
card on ROM (`__init`, the SmartPort windows: 0.4% of the bytes) it does a plain
loop itself. `COPYIN_LC` does the whole call: under 32 bytes the 2x `(zp),y` loop
it replaces, from 32 four `lda abs,y` / `sta abs,y` pairs with the two addresses
patched in (as `COPYOUT_ENTRY` has done since A2-890), 12.46 cycles a byte against
15.47 on a 128-255 byte call; the 0-3 past the groups go through the pointers.

`__init` copies it first, before anything can call with the card on RAM. The 189
bytes travel in a segment of the `/boot/maux` image of their own, at `$0A00`
(`build-direct-minix-image.sh`; in A2-909 they were zeros in `direct.init`'s text
buffer, which the driver loader's BSS of A2-929 moved out of the file: A2-933), and
`__init` copies them with the routine that copies KSEG (`copy_lc`). The kernel
gains 11 bytes of room (17 spare, was 6).

**Why it is safe to patch the card.** The card must be write-enabled, and it is
whenever it reads RAM: the only maux code that selects RAM is `$C083` / `$C08B`,
each of which write-enables (`check-lc` bans the rest), and the glue's ROM windows
read ROM. `sim.c` (instrumented) saw 338,000 calls and none with the card reading
RAM and write-protected. `test-copyin.py` runs the real entry and routine under
`a2emu65`: 5,771 checks over 29 lengths (0, 1, 2, 3, 4, 5, 15, 16, 31-36, 63-65,
127-129, 200, 252-257, 510, 512 in chunks of 255, as the bank stubs call), 7 source
and target alignments including page crossings, both banks of the card on RAM and
ROM, an IRQ injected mid-copy (held off by I), refused source pages, RAMRD, RAMWRT,
ALTZP, the card's state and the copy cells afterwards. `sim.c` has `--dumplc FILE`
(the card's `$E000-$FFFF`), and the workstation check finds the routine there after
a boot.

**What it buys.** The instrumented harness spends 13.6% of a boot and `true` in the
COPYIN code. The calls are small (121,000 with 1.86 MB in a boot and six commands;
13,000 are 64 bytes or more), so the gain is in the long ones: 12.46 against 15.47
cycles a byte on 128-255 (-17% of a 255-byte call), +13 cycles on a short one
(the jump). End to end: `cat /bin/[a-m]* >/dev/null` -1.8%, `wc -c` of four
programs -0.6%, `ls -l /bin` -0.2%, `true` -0.2%.

**What it does not do.** The page-1 loop with the card on ROM is 1x (18 cycles a
byte). `K_CPY_LEN` is one byte, so 256-byte copies are two calls. The init has 16
bytes free.
## msh: line editing, and 800 bytes found (A2-915)

`msh` reads its line in raw mode and edits it itself. Keys, as the keyboard and a
VT100 send them:

| key | does |
|---|---|
| `ESC [ D` / `ESC [ C` | cursor left / right in the line; typing inserts there, backspace deletes before it |
| `ESC [ A` / `ESC [ B`, and `$0B` (the //e's Up arrow) | history up / down: the 8 latest lines, a line equal to the one before is not kept twice; a history line can be edited; down past the newest is an empty line |
| `^A` / `^E`, Home / End: `ESC [ H` / `ESC [ F`, `ESC [ 1 ~` / `ESC [ 4 ~`, `ESC O H` / `ESC O F` | start / end of the line |
| Delete: `ESC [ 3 ~` | delete the character at the cursor |
| `$08` or `$7F` | delete before the cursor |
| `^U` | kill the line |
| `$0D` or `$0A` | enter (whatever the cursor is at) |
| TAB | complete the word (with the cursor at the end of the line) |
| any other `ESC [ ... final` or `ESC O x` | swallowed whole (Insert, Page Up/Down, F1-F12, `ESC [ 1 ; 5 C` is a right): the line is as it was; a modifier on an arrow does not change it |
| `^C` | abandon the line; `^D` on an empty line ends the shell |

Only the text, BS (to go left) and the text again (to go right) go to the terminal,
so the //e's 40 and 80 columns and a VT100 show the same. `$08`, `$0A` and `$15`
are both what the //e's Left, Down and Right arrows send and Backspace, Enter and
`^U`, and the editor cannot tell them apart: **the //e's Left, Down and Right
arrows are not keys** (use `^A`/`^E`, or a terminal that sends ANSI); and `^K` is
the //e's Up arrow, so there is no kill-to-end. `scripts/test-msh-tab.py` types
every one of these at a host build of msh through a pty and also feeds what msh
sends to a small model of a terminal, checking the line it *shows* and the cursor
column before the line is entered; `check-direct-workstation.py` does the same keys
on the real kernel.

**Where the room came from.** The editor is +667 bytes and `msh` had 167 free, so
two earlier tries ended 694 and 228 bytes over `$BE00`. llvm-mos links five libgcc
routines for a 16-bit `/` or `%` (`__udivmodhi4`, `__udivhi3`, `__umodhi3`,
`__divhi3`, `__modhi3`: **802 bytes**), and msh divides in exactly two places, the
decimal output of `int_str` and `$(( a / b ))`. `int_str` now subtracts powers of
ten; the arithmetic uses one shift-and-subtract `udm` and a signed wrapper `sdm`
(toward zero, as C), in the Language Card section: 263 bytes together, all in the
card. 802 + the old `int_str` out, 622 bytes net. The result is `msh.bin` 46,470
bytes (was 46,425; limit 46,592), loaded end `$BD86`, 122 bytes free, and 289 more
bytes of heap than before (the code in the card is not in the low copy the heap
overlays): the window `check-msh-alloc.py` replays its churn in is 9,750 bytes, was
9,461. `test-msh-tab.py` checks 341 divisions, remainders and decimal outputs against C (every
sign combination, the edges of 16 bits), and the workstation check 48 more on the
16-bit target, as compiled.

**Home, End and Delete (A2-919)** are the VT100, xterm and rxvt-less set above;
the parameters of `ESC [ n ; m ~` are read to the final byte, and only `n` 1, 3 and 4
mean anything. `msh.bin` is **46,443 bytes, `$BD6B`, 149 free** (A2-915 had 122): the
new keys cost 21 bytes, and 165 came from `memmove`. The editor's insert and delete
called libc's `memmove` (162 bytes of the map, linked for the first time by them);
two byte loops over `line_buf` (`u8` indexes, `lda abs,y / sta abs,y`) do the same in
a few bytes. The heap window `check-msh-alloc.py` replays its churn in is 9,822.

## Bulk I/O and the SSC

Direct file buffers must fit in `$0200-$BFFF`. The file layer stages at
most 512 bytes per call through the main disk buffer. Bank-59 copies use
the same Language Card loop in pieces of up to 32 bytes. The W5100 driver
streams to or from the caller's auxiliary bank while it owns the chip's
indirect address register. The Main IRQ path services the SSC and timer
while deferring task switches to the syscall boundary. It restores the
transfer bank and mapping before resuming the interrupted copy.

A SmartPort ROM command still runs with IRQs masked and SSC receive flow
held. The masked-TX receiver sampler (`SER_SAMPLE`, ser.s) takes the byte
the ACIA's RDRF holds and the character in flight, twice per sample (a
third read would return the stale byte), and never writes `SER_HOLD`:
A2-1141 retired the hold that patched `COMMAND $01` from inside the write
path, which on this card stops the kernel's own transmitter and wedges
`SER_TXWAIT` with a byte pending (the A2-1132 `--slip` wedge). One take
per TDRE wait also let a 176 B burst overrun the ACIA six times; the
take's own 255 limit is the ring backstop. The IRQ-enabled copies start after the firmware has handed off its
bounce buffer, or finish before firmware consumes it. CoGS exposes its
diagnostic FIFO interface with the caller's IRQ policy. Its socket hook
returns `ENOSYS`.

## Micro-drivers: `/lib/drv/*.drv`, and the No-Slot Clock (A2-929)

Hardware the kernel does not need to know about is a **driver**: a file in
`/lib/drv` that `__init` copies into the Language Card's free RAM and calls once,
before the kernel runs. The flat kernel, the glue and bank 59 are unchanged
byte for byte (`MAUXPLAY.SYSTEM`, `KSEG`, `LSEG`, `b59.bin` and `direct.res`
hash the same as before); what grew is `__init`, which is thrown away after boot.

**Loading** (`drvload` in `direct.s`). After the root is mounted, `__init` opens
`/lib/drv` (no such directory: nothing happens, nothing is said), reads its first
block through the MLI (**12 files**; a later one is not looked at) and takes each
file named `NAME.drv` (lowercase; anything else is ignored; a directory of that
name is opened, found to have no header and refused). A file named by the command
line is not opened: `nodrv=NAME` once per driver, or `nodrv=all`
(`/boot/cmdline`, or `o` at the a2boot menu). The match is the text `nodrv=NAME`
followed by a blank or the end of the line, anywhere in the line, so `nodrv=ns`
does not stop `nsc` and `nodrv=nscx` does not either. a2boot passes the whole
line in the boot-info block and does not call a `nodrv=` word a typo. The file is
read 256 bytes at a time, its header checked, and the image copied a page at a
time to its link address with the card write-enabled (`bit $C083` twice, as
`kseg` does; `bit $C082` after: the card read-protected, ROM visible).

| header | |
|---|---|
| +0 | `A2DV` |
| +4 | version, 1 |
| +5 | flags: `1` resident (the image stays; the next driver goes above it). Otherwise its pages are free again for the next file |
| +6 | type: 0 generic, 1 RTC |
| +8 | u16 **load**: where byte 0 of the file is linked; a page boundary in `$E200-$FEFF` |
| +10 | u16 size of the file, header included (the pages copied are `ceil(size / 256)`) |
| +12 | u16 **init**, inside the image |
| +14 | u16 entry, or 0: for the driver's own later use, never called by the loader |
| +16 | name, 8 bytes NUL padded (informational: the file name decides) |

`drv/drv.inc` has the header as a ca65 macro; `scripts/build-direct-drivers.sh`
assembles every `drv/NAME.s` at `$E200` (`drv.cfg`) into `NAME.drv`, and
`scripts/build-direct-minix-image.sh --drv DIR` installs a directory of them as
`/lib/drv/` (mode 0644). **Refused** (nothing is run; the line is `[FAIL] Driver
NAME: rejected, code N`, and the next file is still tried): 2 not a header (under
24 bytes, wrong magic or version, a load not on a page boundary, no pages, an
init outside the pages); 1 no room (below the first free page, above `$FF00`, or
more pages than are left); 3 the file ends before the pages do; 4 it cannot be
read or opened (an empty file). Files are loaded in directory order (creation
order), so a driver at the arena's start that is resident leaves later ones
above it, and one that overlaps it is refused.

**Link addresses and order.** A driver links at `$E200` unless its source says
`; link: $XXXX` (`build-direct-drivers.sh`). A resident driver refuses every
later one linked below its end, so the image builder creates `/lib/drv` by load
address, a non-resident driver before the resident one at the same address:
`nsc.drv` (`$E200`), `w5100.drv` (`$E200`, resident), then `cogs.drv` (`$F000`).
A driver added to a running system goes at the end of the directory, so it must
be linked above everything resident.

**init**: called with `JSR`, interrupts masked, decimal clear, main memory, zero
page and stack, the card's RAM readable and writable. It may use A, X, Y, ten or
so bytes of stack and its own image (variables in it are fine: the card is
writable). It may read the a2boot information block at `$0300` but must not
write other memory or call the MLI (the card's read state is not restored by it).
It returns with `RTS`: **A:X** the address of a result
record in its image, **C clear** it did its job (including "no hardware here"),
**C set** it failed. The record is a NUL-ended text, preceded for type 1 by the
Unix seconds (4 bytes, little-endian; a top byte of 0 means "no clock"). The
loader logs `[ OK ] Driver NAME: text` (`[FAIL]` if C was set) into `/var/log/dmesg`
(at most 200 bytes of it), and for an RTC driver whose seconds are set it makes
the call `settime` makes (`PD_SETATTR` whose mask is `PD_SA_CLOCK`), before the kernel's tick counter has started, so the clock reads
the chip's time plus the uptime. A later RTC driver overrides an earlier one.
Zero page `$48/$49` are `dv_mli`'s: the loader keeps what it needs in its BSS
across calls and so should a driver.

**`/lib/drv/nsc.drv`** (`drv/nsc.s`, 956 bytes): the No-Slot Clock (Dallas
DS1216E "SmartWatch"), the chip that sits between a //e's CD ROM and its socket
and answers on D0 to what is read at `$C300`: a read of `$C304` resets it, 64
reads of `$C300`/`$C301` spell `$5CA33AC55CA33AC5` (LSB first, A0 the bit), and 64
reads of `$C300` return hundredths, seconds, minutes, hours, day of week, date,
month and year in BCD, LSB first. The driver forces slot 3's ROM off for those
reads (`$C017` read, `$C00A`, `$C00B` after) and masks interrupts for the 129
reads only (2,896 cycles); the card is not touched (it runs from card RAM). What it
read is checked (BCD digits, seconds and minutes under 60, hours 0-23 or 1-12 with
AM/PM, a day of the week, the month, the days that month has in that year); a
machine without the chip reads the ROM's own bit 64 times, which is not a time:
`[ OK ] Driver nsc: no clock found`, the clock stays unset. The time is taken as
UTC (as `settime` does; the chip has no zone) and two-digit years 70-99 are
1970-1999, 00-69 are 2000-2069. `date`, `ls -l` and the times files get are as
after `settime`: the boot log has `[ OK ] Driver nsc: No-Slot Clock 2026-12-12
14:03:05`, `date` shows the minute, a file made at boot carries the second.
`nodrv=nsc` leaves the chip alone (not one read).

**Not verified on hardware.** The access protocol is from the DS1216E data sheet
and the drivers Apple II users have long run, and is modelled in the CPU
harness (`sim.c --nsc`, `test/drv_test.c`); it has not run on a real chip.
It assumes the chip is under the CD ROM, which is where it sits in a //e and an
enhanced //e; one under the EF ROM would need reads at `$F8xx` with the card
read-protected, from a copy of the sequence in main RAM. Reading `$C3xx` with
slot 3's ROM off also sets the //e's INTC8ROM, as its 80-column firmware does.

**Space.** The arena is `$E200-$FEFF`, 7,424 bytes. `nsc.drv` is not resident:
it asks nothing of the card once it has run (its image is overwritten by the next
file or left to be). `__init` has **29 bytes free** below `$B400`: its code and
strings are 3,043 of 3,072 bytes, after the BSS moved out into the io_buffer
above (`direct.cfg`). `direct.s` is read before the kernel runs, so an ordinary
bug in it is a boot failure: `scripts/check-direct-drv.py` boots 27 cards.

`w5100.drv` is resident and probes the Uthernet II's indirect registers,
starting with slot 3 without accessing `$C300`. It configures the documented
bench IP, mask, gateway and MAC. `nodrv=w5100` skips it. The driver provides a
serialized kernel-call interface for socket 0 TCP and UDP: a transfer sets the
chip's address once per ring stretch and streams through the data port (5,100
cycles for 255 bytes, 7 times faster than addressing each byte), a refused call
says why in the mailbox, and operation 7 discards a datagram that can never be
received. No userland syscall exposes that mailbox; programs use the kernel's
sockets (next section). `/bin/w5100ctl` reads the selected slot from the
boot log, accepts an explicit `--slot` override, and requires root for changes. The
[driver ABI and probe limitations](drv/w5100-abi.md) describe the mailbox,
buffer bounds, interrupt behavior and the risk of probing unrecognized ROM-less
cards. `__init` now restores the destination page after every MLI read, so a
driver longer than 1 KiB is copied correctly across the file boundary.

`cogs.drv` (A2-949) is resident too, at `$F000`. It finds an A2CoGS by reading
three of its registers (slot 3 and SmartPort slots only, nothing written), asks
its firmware version and offers a kernel-call interface for the card's frame
protocol: a command and its reply, a pending event, resynchronize. The kernel's
AppleMouse probe writes to `$C0D0`, which on a CoGS in slot 5 is its DATA port,
so the driver and `/bin/cogsctl` resynchronize before their first command.
`nodrv=cogs` skips it. `/bin/cogsctl` shows registers, PING and status and sends
one command. See [the ABI](drv/cogs-abi.md). It takes the kernel's socket hook
if no W5100 did, and answers `ENOSYS`: it has no socket operations yet (A2-986).
No CoGS has been on the bench.

**Tests (HOST).** `test/drv_test.c` runs `nsc.drv` on the vrEmu6502 W65C02 against a
DS1216E model, 6,528 checks: every month's first and last day of 1970-2069, leap
days, 12-hour mode around noon and midnight, 4,000 random times, each against
`timegm(3)`; the stack pointer, I flag and SLOTC3ROM as they were; no byte
changed outside the image and the stack; only `$C017`, `$C00A/B` and `$C300-$C304`
touched; interrupts masked at every access; 23 kinds of bad register and a chip
that is absent, answers zeros or ones. `scripts/check-direct-drv.py` boots the
card (`sim.c --nsc`, `--lc`): the clock in 24- and 12-hour mode, without a chip,
after `bye`; `nodrv=` in eight spellings; thirteen bad files; one-shot and resident
drivers, overlap, a failing init, an RTC driver of another kind, names that are
not drivers, the 12 entries, and no `/lib/drv`.

## Kernel sockets on the chip (A2-982)

`<ksock.h>`: `ksock_open(KSOCK_TCP or KSOCK_UDP, addr, port, lport)` returns a
descriptor. `read`, `write`, `close`, `poll` and `O_NONBLOCK` work on it, and
the socket is given back when its last descriptor closes, at `exit` included.
The bytes go straight between the chip and the caller's memory: no daemon, no
extra copy. `netd` remains the control plane (addresses, names, the serial
fallback). The driver does the work, through the hook of
[`drv/sock-abi.md`](drv/sock-abi.md); the kernel holds the descriptors, sleeps
and cleans up (`0015`, `src/kernel/lseg2.s`).

- Four sockets (the chip's). `open` does not wait for the connection: `poll`
  for `POLLOUT`, or write. A refused or timed-out connection is `EIO`;
  `ksock_status` says which.
- A call moves at most 512 bytes (TCP), about 11 ms with interrupts off. A UDP write
  is one datagram of up to 2048 bytes with `w5100.drv` (A2-1296); a longer one received
  is cut, and a write after a read replies to the datagram's sender.
- A blocking call retries on a timer (1 to 16 ticks, doubling while nothing
  happens). It needs a tick source (Mockingboard or mouse card). No interrupt
  handler touches the chip.
- `ksock_listen(port)` and `ksock_accept(fd)` make a server: `poll` reports
  `POLLIN` on the listener when a connection waits; `accept` waits for one, or
  answers `EAGAIN` with `O_NONBLOCK`. The chip has no accept queue, so each
  connection takes a socket and the listener takes another: with a listener, the
  fourth connection leaves none to listen on, and clients are refused until one
  closes. A client also meets a refusal in the moment between `accept` finding no
  free socket and a later `poll` or `accept` getting one.
- No BSD `socket()`, `bind()` or `listen()`: those names are the serial
  gateway's.
- A CoGS has no `listen`, and its driver has no socket operations yet: with only
  a CoGS, opening says `ENOSYS`. With both cards, the W5100 has the hook.
- A socket on descriptor 0-2 is treated as text by the SDK; call
  `maux_set_binary(fd, 1)` first.

**Measured (HOST, `sim.c`'s socket model: the chip and network are instant).**

| 16 KiB | cycles/byte | kB/s at 1.02 MHz |
|---|---|---|
| direct receive / send | 21.2 / 21.4 | 48.2 / 47.8 |
| through a broker process and a pipe | 140 / 130 | 7.3 / 7.9 |

About 3,600 cycles of each call are overhead: a 1,024-byte bound reads 17.7
cycles/byte and 2,048 reads 15.6, but hold interrupts off past a 60 Hz tick.

`scripts/check-direct-ksock.py` (in the workstation suite) boots the card with
`sim.c --w5100-net` and runs `test/ksockt.c`: 55 client checks (connect, data
both ways, `poll`, `EAGAIN`, refusal and timeout, UDP, the four-socket limit, a
shared descriptor, reclaim at exit and after a kill), 42 server checks against
scripted clients (`--w5100-clients`: accept blocking and not, three and four
held, listening again, a failed handshake, a client gone before `accept`,
listener reclaim, `80STORE` on across a read and a write), and who owns the
hook: no card, a CoGS, both. `--bench N` prints the table. Not run in MAME or on
either card.

### `httpd` on them (A2-989)

`httpd -p PORT` serves on the chip's sockets when there are any, else on the
serial gateway as before (`ksock_listen` says `ENODEV`, `ENOSYS` or `EINVAL`).
`--direct` and `--netd` force one; `--netd` is the gateway (`netd` has no server
calls). `-r DIR` also serves the files under `DIR`; `-n COUNT` exits after that
many connections. Both the chip and gateway use the three-slot slab and a shared
nonblocking `poll()` loop. On the chip the listener and three clients can
occupy all four sockets. The chip idle timeout is 10 seconds and the
gateway idle timeout is 15 seconds. Both have a 45-second request lifetime
limit. The gateway drains queued output before closing. The table below
records the A2-989 parent measurements.

| one 8 KiB file (HOST) | cycles/byte | kB/s | first byte |
|---|---|---|---|
| chip sockets | 152 | 6.7 | 320 ms |
| serial gateway, 9600 | 2,526 | 0.40 | 960 ms |

Reading the file from disk is 87 of the 152, the socket about 21. The first
byte waits for the listener's timer: its retry backs off to 16 ticks (267 ms)
while nothing happens. `scripts/check-direct-httpd.py` (in the workstation
suite; the gateway half needs `go`) checks both paths against scripted clients
and `scripts/pollgw` on a paced line.

### `httpget` and `nc` on them (A2-992)

To a dotted IPv4 host, both go straight to the chip when it can be used
(`ksock_open` does not say `ENODEV`, `ENOSYS` or `EINVAL`); names, and `--netd`,
take the old path (netd, else the gateway). `--direct` fails where the chip
cannot be used. With a W5100 present the chip is preferred even if netd could
reach the host by serial: say `--netd` then. `nc` sends stdin while it reads,
and once stdin ends leaves when the peer closes, or after 3 s of quiet (30 s if
nothing came).

| 8 KiB received, to `/dev/null` (HOST) | command, cycles | connection open |
|---|---|---|
| `httpget`, chip / gateway 9600 | 4.7 M / 85 M | 98 cyc/B |
| `nc`, chip / gateway 9600 | 4.7 M / 85 M | 92 cyc/B |

A command's time includes the shell starting it, and a first run adds about
5 M cycles to load it from disk. Write large output with `write()`: the full
stdio writes stdout one byte a system call (`httpget` did; it cost 540 cycles a
byte). `scripts/check-direct-clients.py` (in the workstation suite; `--bench`
prints the table) checks both paths.

## Booting from slot 5, the softSP and the Uthernet II in `lsslot` (A2-934)

**The bench's boot device is the A2Pico softSP in slot 5.** Nothing in the OS is tied to slot 7:
stage 1 takes the slot from X (or `$43`), stage 2 and the kernel mount the card they were
booted from (`BI_SLOT`/`BI_UNIT`), and `lsblk` lists every SmartPort unit as `/dev/sNdM`. What
was tied to slot 7 was the test harness, so it no longer is: `sim.c --slot N` puts the SmartPort
card in slot N (ROM at `$CN00`, I/O at `$C080 + 16 * N`, boot with X = `16 * N`),
`scripts/build-sp-card.sh [--softsp] N OUT` builds that card from `test/sp.S` (`--softsp`: the
softSP's layout, entry `$CN0A`, SmartPort `$CN0D`, `"6ASoftSP"` in the page's tail; slot 7
without it is byte for byte the card of every earlier test). `scripts/check-direct-slot5.py`
boots the workstation card from slot 5 (`/dev/s5d1`, no `/dev/s7d1`) and from slot 7.

**`lsslot`.** A SmartPort card whose page carries `SoftSP` is named `SmartPort (A2Pico softSP)`;
`-v` adds its entry points (`$CnFF` is the low byte of the block entry). The tag is read only
after the `$20 $00 $03 $00` signature matched. *The tag's position in the real card's page was
not available to this work; any place from `$08` to `$FF` counts, which is the bench card's
`6ASoftSP` and is to be confirmed on it.*

A slot whose ROM is not recognised is probed for a **Uthernet II** (a WIZnet W5100: no ROM, four
registers at `$C080 + 16 * slot + 4` to `+ 7`: MR, the indirect address pair, the data port),
slot 3 included, where the //e's 80-column ROM hides the card. The probe reads MR and the address
pair, sets MR to `$03` (indirect, auto-increment), reads RTR (`$0017-$0018`, `$07D0` after a reset)
and RCR (`$0019`, `$08`), and puts MR and the address back: six writes to `+4` to `+6`, six reads,
never the data port, never MR's reset bit. A bus that floats, reads zero or only remembers what
was written is not a W5100; a W5100 whose driver changed RTR or RCR is not found either (the
registers it read are shown by `-v` only for a card that was found). **It does write to a slot
that holds an unrecognised card:** the bench's SSC (slot 2) and the softSP (slot 5) are
recognised and never touched, and a Mockingboard does not decode `$C0n4-$C0n7`, but a card
with unknown registers there would see those six writes. Running `lsslot` on the bench is
therefore the first poke of `$C0B4-$C0B7` the runbook asks to wait for.

### Workstation temporary storage

The direct workstation build reserves the bank below the VFS (A2-1108:
the top-of-RAM tmpfs bank, banks-3; bank 58 of a 64-bank card) for the flat
`/tmp` and `/var/run` mounts. Their root ownership is UID/GID 0, with
modes 01777 and 0755. The file table holds up to 32 regular files across
the two mounts. The backend allocates 256-byte pages from the ordinary
auxiliary aperture above its linked state and below its software stack.
Closing a file releases its reference. Unlink or truncate returns its
pages. Moving a file within one mount preserves its data and ownership.
The mount trees are flat and supply synthetic directory records through
the existing ProDOS-style interface.

A flat mount has no subdirectories. A `$C0 CREATE` that carries a
directory type (file type `$0F` or storage type `$0D`) is refused with
`ACCESS` (`$4E`), and a `/` inside a name is `MISSING` (`$46`) rather
than a walk. On a card with the tmpfs, `mkdir /tmp/a2t` therefore fails
with `mkdir: cannot create /tmp/a2t` (exit 1) while `mkdir /a2t_m` on
the Minix volume succeeds -- keep `/tmp` and `/var/run` names flat.
`scripts/test-tmpfs-flat.sh` runs the real backend on the host and pins
this contract (A2-1251).

The VFS bank keeps its Minix cache and sends named requests to the tmpfs
bank using the direct VFS page-one gateway; `$53` is `$FF` on a card with
fewer than 8 banks (never 0, which is an aux-bank/vector index) and the
tmpfs is left out. The backend returns an unclaimed path
to Minix. Bank 58 uses its own reference range and temporarily selects
its bank for nested bulk transfers. ROM-mapped calls use Minix because
the page-one firmware vector table only has the four original entries.

The hosted and ordinary direct-Minix builds omit the RAM backend.
The direct loader still requires a separate VFS bank and the top staging
bank, so a 1-bank stock machine uses the hosted Minix path (A2-1107's
Wozix-128 work explores that, not this build). The on-disk mount
directories remain present for Minix fallback.
