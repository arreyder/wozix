# RC1 memory-map ledger (unified post-RC1 @ `25847e4`)

One authoritative, gate-measured view of the direct (no-ProDOS) Minix
image's memory budget on the unified post-RC1 line at
`25847e439ac257471a7a8a66948f407a7302e672` (`feat/a2-1234-fold-httpd-fixes`:
the a2-1176 P2.3/P2.4 folds `0029`–`0034` plus P6.1/P6.3/P6.5/P6.8, with the
A2-1227 httpd fixes folded in, on top of RC1 `243c550`). The detailed
contracts stay in [banked-kernel-abi.md](banked-kernel-abi.md) and
`os/maux/direct/README.md`; this file is the single place to compare
budgets and pins. Re-measured by A2-1239; every budget number below is
the `25847e4` gate output, and end addresses are exclusive (the first
free byte), matching the gates.

## Reproduce

    cd ~/wozix/a2-1234
    python3 -I -B scripts/check-banked-kernel-abi.py
    python3 -I -B scripts/check-bank1-map.py
    python3 -I -B scripts/check-lc-map.py

All three PASS on the current direct build; the first prints the free-byte
budgets quoted below (`flat: 1027 B free (floor 512)`, `LSEG: 156`,
`LSEG2: 249`, `KSEG: 72`, `__init: 29`, `kernel ZP: 3`).

A2-3507 remeasured the rebased A2-2932 candidate on trunk `37497911`
(plain and `--tmpfs` direct builds, both PASS). A2-3563 remeasured the
A2-3539/A2-3552 VFS cache fixes on trunk `82d777a7` (both variants PASS).
A2-3651 remeasured the A2-3648/A2-3649 Bank-59 reclaim on the rebased
A2-3651 head `36371bd9` (both variants PASS): `check-banked-kernel-abi.py`
prints flat 1049 B free (floor 512), LSEG 124, LSEG2 249, KSEG 491,
`__init` 29 and kernel ZP 3 on both variants; `check-rc1-doc-drift.py`
prints Bank-59 `$B3A6` plain (2314 B below `$BCB0`) and `$B392` `--tmpfs`
(2334 B below `$BCB0`), matching the table below; and `check-b59-stack.py`
prints worst soft-stack chain 599 B plain and 597 B `--tmpfs` (limit 800
of the gated $BCE0-$BFFF window). A2-3676 moved the fixed ABI page from
`$BBD0-$BBFF` to `$BCB0-$BCDF` inside the 224 B below that 800 B floor
(+224 B headroom) changing only fixed-page address operands (no
instruction-size or BSS-layout change), so `pd`/`resolved`/`scratch` and
cached-zone page offsets stay identical. A2-3699 again reclaims Bank-59
headroom while keeping the cache buffers' page offsets: `b59.ld` now pins
the pdos aliases relative to `pd`, patch 0023 compiles the host-only cache
counters out and specializes the 2-slot LRU in `minix_ro.c`, and
`b59asm.s` loops the superblock copy and shares/loops `mx_zone_slot_dbl`
helpers plus trims its `.bss` pad by 19 B so `pd` keeps low byte `$F5`
plain / `$E1` `--tmpfs`; A2-3699 reclaimed 520 B on both variants, with
`check-rc1-doc-drift.py` then printing Bank-59 `$B19E` plain (2834 B below
`$BCB0`) and `$B18A` `--tmpfs` (2854 B below `$BCB0`). A2-3727 reclaims
another 771 B on both variants while keeping `pd`/cache page offsets
identical: patch 0024 makes `mx_lookup` scan path components in place
(no stack name copy), narrows the writer's path/split and write-span
types to 16-bit, and uses the bank's shared `mx_zero`/`mx_copy` helpers
for the dirent and zero-extend buffers; `b59asm.s` shrinks its `.bss`
pad by 11 B (2 plain / 38 `--tmpfs`) so `pd` keeps low byte `$F5` plain /
`$E1` `--tmpfs`. `check-rc1-doc-drift.py` prints Bank-59 `$AE9B` plain
(3605 B below `$BCB0`) and `$AE87` `--tmpfs` (3625 B below `$BCB0`),
matching the table below; the 8-phase `ls`/`ls -l` cycle check is faster
in all four cases (-0.10% to -0.18% vs A2-3699) with identical output and
SmartPort counts.
A2-3660 revalidated the same addresses, headroom and doc-drift
on the rework head after adding unconditional `drop_paths()`/`commit_path()`
path-mutator invalidation (error returns included), the patch-0022
`_Static_assert` alias bounds and the guest alias negative control: its
+39 B plain / +3 B `--tmpfs` text is offset by shrinking the per-variant
`b59asm.s` `.bss` pad from 71 B to 32/68 B, so the ledger values are
unchanged.

A2-3729 added the SYS_XUNLINK change (PR #66); A2-3743 remeasured it on
`main` `85ae8ab0`, plain and `--tmpfs` direct builds: the type check in
`pdos.c` puts Bank-59 at `$AEE1` plain (+70 B over main's `$AE9B`, 3535 B
below `$BCB0`) and `$AEC7` `--tmpfs` (+64 B over `$AE87`, 3561 B below). The
same growth moves `pd`'s low byte from main's `$F5`/`$E1` to `$3B` plain /
`$21` `--tmpfs`. The
direct flat kernel ended at `$A3E5` (1027 B free on both at 85ae8ab0); A2-3765's SYS_GETDENTS net +39 B moves it to `$A40C` (988 B free on both); A2-3837 reclaims 67 B by factoring the duplicated `lda #ERR_INVAL / jmp PRC_FAIL_A` tails into `PRC_FAILINVAL` (maux patch 0052), restoring `$A3C9` (1055 B free on both, above the 1,024 B floor). A2-3860's native PD_STAT broker spends 28 B, moving the flat end to `$A3E5` (1027 B free, still above the 1,024 B floor). A2-4230's patch 0063 spends 4 B on the `PRC_BANKPROBE` KEXT-bank skip (flat end `$A3E9`, 1023 B free); A2-4266's patch 0064 reclaims 4 B with four 3-cycle `bra` tail branches, returning the flat end to `$A3E5` (1027 B free on both plain and `--tmpfs`, above the 1,024 B floor). Bank-59 is unchanged (`$B8FA` plain, 950 B below `$BCB0`; `$BBBC` `--tmpfs`, 244 B below).

The A2-3525 build adds kernel patch 0060 (`ksockctl.s` in KSEG for the
quota-aware socket control ops). A2-3695 measured it rebased onto trunk
`5290fc35` against that trunk (plain and `--tmpfs` direct builds, all PASS):
`check-banked-kernel-abi.py` prints flat 1049 B free (floor 512), LSEG 124,
LSEG2 249 and `__init` 29 on all four builds; KSEG was 491 B free on
trunk and 99 B with this patch; the bank 1 island is 2,272 B on trunk
and 2,270 B here.
A2-3738 then spent 16 B more KSEG (legacy `ACCEPT` on a claimed listener
takes the no-re-arm path): KSEG was 83 B free.  On merge-base
`85ae8ab0` (after the A2-3699 +520 B and A2-3727 +771 B Bank-59
reclaims) `check-rc1-doc-drift.py` prints Bank-59 `$AE9B` plain
(3605 B below `$BCB0`) and `$AE87` `--tmpfs` (3625 B below), and
`check-b59-stack.py` prints worst soft-stack chain 596 B (limit 800)
on the plain direct build.  A2-3749 (KERN-01) spends a further 11 B
of KSEG on the claim-time disarm in `ksockctl.s`: KSEG is 72 B free
to `$E000` (end `$DFB8`) on the exact PR #71 head (plain and
`--tmpfs` direct builds measured).
A2-3753 rebased PR #71 onto `main` `07564887`, renumbering its patch
from 0059 to 0060.  Plain and `--tmpfs` builds of the combined tree measure
the same as `07564887` for flat (1027 B free) and Bank-59 (`$AEE1` plain,
3535 B below; `$AEC7` `--tmpfs`, 3561 B below), with KSEG 72 B free; the
`$AE9B`/`$AE87` figures above are the pre-rebase base.

A2-3697 adds `PD_GETDENTS` (ProDOS-layer command `0xDC`, gh#33); A2-3756
rebased it onto `main` `af272147` and measured both variants. Bank-59 ends
at `$B5DF` plain (+1790 B over `$AEE1`, 1745 B below `$BCB0`) and `$B64E`
`--tmpfs` (+1927 B over `$AEC7`, 1634 B below); the worst soft-stack chain
is 595 B (limit 800). The cost is `do_getdents`, the 16 B child cache with
uid/nlinks (loaded only for the plus flag), the `mx_readdir` noinline
patch 0025 and `clear()` through `mx_zero`. `pd`'s low byte moves to `$35`
plain / `$A4` `--tmpfs`; the `.bss` pad is left at 2/38 B because
phase-averaged `ls`/`ls -l` cycles stay between -3.5% and +0.9% of
`af272147` with identical output. The flat kernel binary is byte-identical,
so flat (1027 B), KSEG (72 B), LSEG and LSEG2 headroom are unchanged. A2-3816 (PR #136) then extends the Bank-59 `pd_zone_src` direct path to ordinary full 512 B block reads: measured on rebased head `0ef27ecf` over `bf8adad3` (plain and `--tmpfs` direct builds), Bank-59 ends at `$B66F` plain (1601 B below `$BCB0`) and `$B6DB` `--tmpfs` (1493 B below), `pd`'s low byte moves to `$C5` plain / `$31` `--tmpfs`, and `check-b59-stack.py` worst soft-stack chain is 595 B on both variants (limit 800). The flat kernel is unchanged, so flat (1027 B), KSEG (72 B), LSEG and LSEG2 headroom are unchanged; A2-3816's guest sim measurement saved 18,885 cycles per 512 B block. In
Bank 58 the `0xDC` path adds 1526 B of text; A2-3826 then adds 29 B
through `b59stub.s`, so `.noinit` ended at `$40D4` and the tmpfs file pages
started at `$4100` instead of `$3B00` (1.5 KiB less `/tmp` and `/var/run`
storage). A2-3860's `PD_STAT` (`0xDE`) path adds the stat record and
helpers: on the current `--tmpfs` build `b58.bin` is 17,656 B, `.entry`
`$0200` to `.noinit` `$46F0` (`__heap_start` end `$46F8`) and
`__file_pages` is `$4700`.

A2-3826 adds the 16-bit `vfs_copy` batching window to `b59stub.s`; on the
rework head rebased onto main `1998a05d` (with A2-3816), both variants grow
29 B in Bank 59 over the A2-3816 endpoints. Built-tree measurements via
`check-rc1-doc-drift.py`: Bank-59 ends at `$B6F8` `--tmpfs` (1,464 B below
`$BCB0`, `b59.bin` 43,266 B) and `$B68C` plain (1,572 B below, `b59.bin`
43,194 B), moving `pd`'s low byte to `$4E` `--tmpfs` / `$E2` plain;
`bulkio.lc` is 253 B `--tmpfs` / 240 B plain. `check-rc1-doc-drift.py` PASS
on both plain and `--tmpfs` builds.

A2-3860 adds native `PD_STAT` (`0xDE`) in Bank-59 `pdos.c` and tmpfs
`dispatch.c` plus the Bank-1 `b1_stat` broker and the direct kernel
`PMLI_ST_CALL` door; A2-3886 reworks the wire reply with a packed struct,
restores legacy ProDOS error codes for the non-PD_STAT native opcodes, and
adds the broker's fd high-byte EBADF guard. Current measurements:
Bank-59 ends `$BBBC` `--tmpfs` (**244 B** below `$BCB0`, `b59.bin`
44,486 B, `pd` low byte `$12`) and `$B8FA` plain (**950 B** below,
`b59.bin` 43,816 B, `pd` low byte `$50`), `bulkio.lc` 253 B / 240 B;
Bank-1 island is 2,710 B (`$D000-$DA95`, 1,111 instructions, 1,386 B free to
`$E000`); soft stack worst chain is 594 B (limit 800).

## Main RAM

| Region | Range | Budget |
|---|---|---|
| Zero page / stack / vectors | `$0000-$0FFF` | page-one vectors `$0140-$0177`; `COPYIN_LC` staging `$0A00-$0ABF` |
| Resident glue | `$1000-$12FC` | 768 B reserved, 3 B spare |
| LSEG | `$1300-$1A64` | **156 B free** to `$1B00` (floor 67); ordinary main RAM, callable with JSR/RTS |
| LSEG2 staging | `$1B00` | copied to LC Bank 2 by `__init`, then reused |
| Flat kernel | `$2000-$A3E5` | 33,765 B (`KSEG_LOW`; the direct kernel build, A2-4266 patch 0064 reclaims 4 B after patch 0063's KEXT-bank skip); **1027 B free** to `PT_HOLD` `$A7E8` |
| Flat reserve | `$A3E5-$A7E7` | the **≥512 B** flat reserve gate's protected headroom (1027 B now) |
| `__init` | `$A800-$B3E2` | **29 B free** to `$B400` (floor 3) |
| Kernel staging + global page | `$B400-$BFFF` | `$B400-$B7FF` KSEG staging then `__init` BSS (`$B7C8`); `$B800-$BBFF` staging then driver-loader buffers (`$BB4B`); `$BC00-$BFFF` staging, `$BF00-$BFFF` the global page |
| Kernel high ZP | `$D0-$100` | **3 B free** (`$F2`, `$FD`, `$FE`); process `$D0-$DF`, scheduler `$E0-$EE`, cwd `$EF-$F1`, calls `$F3-$FC` |

## Language Card windows

| Window | Range | Budget |
|---|---|---|
| Bank 2 LSEG2 | `$D000-$D307` | 775 B used of 1,024; **249 B free** to `$D400` (floor 249) |
| Bank 2 KSEG | `$D400-$DFB8` | **72 B free** to `$E000` (floor 1; `kdevblk.s` + `kstmask.s` since 0025, `ksockctl.s` since 0060); image padded to the fixed 12-page window |
| Bank 1 island | `$D000-$DA96` | 2,710 B loaded (`bank1.bin`, 1,111 instructions; `B1_CALL` + stubs + vectors + `PD_STAT` broker); **1,386 B free** to `$E000` |
| `COPYIN_LC` | `$E000-$E100` | 192 B staged (189 B code, `LC_LEN`); socket-ABI page `$E0C0-$E0FF` clear at boot |
| IRQ entry + bulk copy | `$E100-$E200` | main IRQ entry (`$FFFE` → `BULK_IRQ`) and the shared VFS/file copy |
| Driver arena | `$E200-$FF00` | 7,424 B of `/lib/drv/*.drv`; `$FF00-$FFFF` vectors and the `RTS` at `$FF58` |

`check-lc-map.py` proves LSEG2 / KSEG / `COPYIN_LC` / arena do not meet.
`check-bank1-map.py` proves the Bank-1 extent, the sixteen vectors, the
`jmp (cell)` stubs, the A2K1 `lcb1:` record, the callers and the probe
order. `check-banked-kernel-abi.py` byte-checks `B1_CALL`, audits every
island byte (no `$C0xx` operand, no `$DFF0-$DFFF`, no IRQ opcodes), and
enforces every floor in the tables above. The Bank-1 island must not
select an LC bank of its own; `KSEG_CALL` from it composes.

## RamWorks banks

a2boot places the card banks from its boot probe (A2-1108/A2-4230): the
VFS is the top bank (`banks-1`, main ZP `$54`), main segments park in
`banks-2`, the tmpfs is `banks-3` (`$53`; `$FF` = none, below 8 banks),
and the dedicated KEXT bank is `banks-4` (`$55`; `$FF` = none, below 9
banks / `A2K_KEXT_MIN_BANKS`). The A2K1 image is **version 4**: the
aux-bank bytes are top-relative (1 = VFS, 2 = tmpfs, 3 = KEXT), and
version-1/2 images keep their literal banks; an older stage 2 refuses
version 4, so `/boot/maux.old` rollback stays clean. The operational
floor is **7 banks (448 KiB)** — the VFS,
the idle process, a shell and a foreground program; 8 banks add the
tmpfs. **4 banks (256 KiB)** is the structural floor: it loads and boots
but cannot schedule a shell, and the boot ends with the Minix volume
`unclean` (`s_state=0`) because it never reaches a clean shutdown
(A2-1122/A2-1144); 256 KiB is routed to Wozix-128.

| Bank | Role | Layout at `aa6dfd30` |
|---|---|---|
| N-1 | VFS / `pdos.c` Minix library | linked image (`.bss` + `.noinit`, merged `--tmpfs`) ends `$BBBC`, **244 B** below the fixed page `$BCB0` (A2-3860/A2-3886 PD_STAT `0xDE` adds +1,220 B `--tmpfs` / +622 B plain over the A2-3826 `$B6F8`/`$B68C` endpoint: `b59.bin` 44,486 B `--tmpfs` / 43,816 B plain, `bulkio.lc` 253 B / 240 B, `pd` low byte `$12` `--tmpfs` / `$50` plain; A2-3886 packed the wire reply and restored legacy error codes for the other native opcodes; A2-3697 PD_GETDENTS, +1927 B; A2-1568 negative-entry cache; A2-1820 tmpfs `cd`; A2-1920 wide 56-byte entries; A2-1977 restored dircur resume, +100 B; A2-2031 cached inode-zone field batching; A2-2800 12-parameter GET_FILE_INFO mode reply, settled with unconditional scratch staging; A2-3539/A2-3552 lookup cache + per-pid cursor reset; A2-3624 headroom reclaim: noinline cold `mx_rename`/`mx_link`, shared rename scratch, out-of-line double-indirect zone slot, compact `pd_div60`/`pd_div86400` replacing `__udivsi3`, `rc_off` table replacing `__mulhi3`, gpage reuses `arg`; A2-3637: `mx_zone_slot_dbl` in 65C02 assembly (+795 B), scratch moved out of main ZP so Bank-59 `.zp.bss` stays `$A0-$CF` below kernel high ZP; A2-3638: 27 B `.bss` alignment pad restores the pre-reclaim cached-zone page offsets so kernel bulk-copy `LDA abs,X` loops keep their cycle count, net +768 B over A2-3624; A2-3646 caps the `b59.ld` ZP region at `$A0-$CF` with a link ASSERT ending at or below `$D0`; A2-3648/A2-3649: Minix writer path scratch aliases the pdos `scratch`/`resolved` pools on `__mos__` (+192 B), the 64 B `ref_inode` copy is replaced by a 12 B child metadata cache reusing `node` (+52 B plain/+53 B tmpfs), and the text shrink grows the `.bss` alignment pad so `pd`/`resolved`/`scratch` keep their page offsets; A2-3660 adds unconditional `drop_paths()`/`commit_path()` invalidation on every path mutator (including error returns), patch-0022 `_Static_assert` bounds, and shrinks the per-variant pad to 32/68 B to offset its +39 B/+3 B text, preserving the same addresses and headroom; A2-3676 moves the fixed ABI page from `$BBD0-$BBFF` to `$BCB0-$BCDF` inside the 224 B below the 800 B gate floor (+224 B), changing only fixed-page address operands (no instruction-size/BSS-layout change), leaving `pd`/`resolved`/`scratch` and cached-zone page offsets unchanged; A2-3699 compiles the host-only cache counters out and specializes the 2-slot LRU (patch 0023), loops the `mnt_attach` superblock copy and shares/loops `mx_zone_slot_dbl` helpers in `b59asm.s`, and pins the pdos aliases relative to `pd` (+520 B on both variants), trimming the `.bss` pad 19 B so `pd.fs.cache` keeps its pre-reclaim page offset (`pd` low byte `$F5` plain / `$E1` tmpfs); A2-3727 shrinks text 757 B by scanning `mx_lookup` components in place, narrowing the writer split/write-span types (patch 0024), and sharing `mx_zero`/`mx_copy` for dirent/zero-extend buffers, then trims the `.bss` pad 11 B to keep the same `pd` low bytes (+771 B on both variants); `b59.ld` ASSERTs and the build's `llvm-nm` check guard the aliases); the plain build ends `$B8FA` (950 B below), A2-3697 +1790 B; both variants include the 64 B / 70 B `SYS_XUNLINK` type check, which moves `pd`'s low byte to `$21` `--tmpfs` / `$3B` plain; A2-3816 extends the `pd_zone_src` direct path from the loader's 1 KB zone read to ordinary full 512 B block reads (new `tb_want`/`tb_mode` storage, +138 B loaded image), moving the ends to `$B6DB` `--tmpfs` / `$B66F` plain and `pd`'s low byte to `$31` `--tmpfs` / `$C5` plain, with guest sim cycles saving 18,885 cyc per 512 B block (A2-3816 measurement); A2-3826 adds the 16-bit `vfs_copy` batching window (+29 B on both variants; `b59.bin` 43,266 B `--tmpfs` / 43,194 B plain, `bulkio.lc` 253 B `--tmpfs` / 240 B plain), moving the ends to `$B6F8` `--tmpfs` / `$B68C` plain and `pd`'s low byte to `$4E` `--tmpfs` / `$E2` plain before A2-3860; ZP save `$BCB0`, mailbox `$BCD0`; soft stack `$BCE0-$BFFF` (top `$C000`) gated at 800 B by `scripts/check-b59-stack.py` |
| N-2 | main-segment parking | a2boot's `$0200-$BFFF` staging for the segments it moves before the jump |
| N-3 | `tmpfs` backend (`--tmpfs` only) | 17,656 B image (`b58.bin`, `.entry` `$0200` → `.noinit` `$46F0`, end `$46F8`, `__file_pages` `$4700`; A2-3697 adds the `0xDC` path, A2-3826 adds 29 B via `b59stub.s`, A2-3860 adds the `PD_STAT` `0xDE` path); flat 64 KiB bank with the 32-file table and 256-byte pages for `/tmp` and `/var/run`; the plain direct build omits it |
| N-4 | dedicated KEXT bank (A2-4230, A2K v4) | a2boot's aux record 3 stages the 6-byte leaf call gate (`kext.s`/`kext.cfg`: `jmp $0203` / `lda #$4B` / `rts`) at `$0200` on cards with at least 9 banks (`$55`; `$FF` below, bank not reserved); PR1 is empty of cold modules and has no callers; `PRC_BANKPROBE` skips the placement (patch 0063), keeping the bank out of the free list/pool; the flat kernel remains `$A3E5` (1,027 B free) after patch 0064's 4 B `bra` reclaim |

## Qualification and known limits

| Item | Evidence |
|---|---|
| Card | `build/workstation-test/ws.hdv` `104ff255810f7cfed6756197c7edfd74e23402f2108c10fc71c0db305bed4b6b` (A2-1234, `25847e4`, HOST-built; the last MAME-qualified card is A2-1233's `30ebfe0` `fdf33186…`) |
| MAME qualification (A2-1144, `47e63f2` card) | 64-bank and 8-bank PASS — probe-driven placement 63/61 and 7/5, full userland suite, `top`/`ps` live-count cross-check, `service runlevel` 2, tmpfs probes, clean sync+shutdown, dual `fsck` 0/0 (113 checks); the 4-bank run is the structural floor above. A2-1151 MAME-qualified the A2-1141 `--slip` fix on its own card; this merged card's MAME re-qualification is pending |
| `--slip` (A2-1136 → A2-1141) | **Fixed**: A2-1141 retired patch `0026` (its `$01` write stopped the card's own transmitter and wedged `SER_TXWAIT`) and added the two-take soak as kernel patch `0028`; MAME PASS in A2-1151 (`frames>0`, ping 2/2, 0 OVRN). `A2SLIPD_TRACE=1` triages a "SLIP dead" symptom in one boot |

## Pins (hosted invariance)

The direct-only kernel/VFS patch series (`os/maux/direct/kernel/0001..0028`,
`0026` retired by A2-1141; `os/maux/direct/vfs/`) is applied to a private
clone. It does not rebuild the hosted ProDOS kernel; the hosted pin is
invariant across the direct work.

| Pin | SHA-256 (prefix) | Provenance |
|---|---|---|
| hosted `MAUXPLAY.SYSTEM` | `bd0c8ddd…` | `third_party/src/maux-patched/build/MAUXPLAY.SYSTEM` (invariant since A2-1139) |
| direct `MAUXPLAY.SYSTEM` | `955ea45b…` | `build/direct/maux/build/MAUXPLAY.SYSTEM` (33,274 B) |
| Card `ws.hdv` (A2-1234) | `104ff255…` | `build/workstation-test/ws.hdv` (HOST-built at `25847e4`) |
