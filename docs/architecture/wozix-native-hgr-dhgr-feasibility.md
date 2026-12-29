# Wozix Native HGR / DHGR Feasibility Study

Status: research and architecture assessment only. No kernel, guest, firmware, or
hardware change is authorized by this document.

Base revision: `f75bb5c85b479cc537500ec71c37f68a8991adc3`.

## 0. Method, witness image, and evidence classes

This study uses the complete direct-Wozix witness build at
`~/wozix/worktrees/a2e0-flash-90bdd93a`
(`90bdd93a4cbcebf21dcc61a4d94db999756e2689`, an ancestor of the base revision).
A path-scoped `git diff 90bdd93a..f75bb5c8` over `os/maux/direct`,
`os/maux/a2boot`, `third_party/patches/maux`, the direct build scripts, and the
kernel architecture documents shows only an unrelated added document; the
kernel/boot layouts below therefore match the base revision.

Witness image facts:

- `build/direct/obj/maux.a2k`: **110,592 B (108 KiB)**, magic `A2K1`, version 3,
  9 segments, entry `$A800`.
- Flat kernel image `MAUXPLAY.SYSTEM`: **33,765 B** at **`$2000-$A3E4`**
  (sha256 `88cdbb7a5a657cfedc5ba126b0a8ac4a9ce312621876b2db678980b86b3d4d74`).
- `bank1.bin`: **3,021 B** at **`$D000-$DBCC`** (sha256
  `29b529882ef1be5d1897f3e2e63439c722ced5644789d7b7221eb3e9baeda952`).
- `bulkio.lc`: **256 B** at **`$E100-$E1FF`** (sha256
  `0657cc99811a2008e609c828dc326f9fb3cd61e993cdec0bbd270171a266eec3`).
- `copyin.lc`: **189 B** launched at **`$E000-$E0BC`**, staged as a full 256 B
  page at `$E000-$E0FF`.

Host gates run read-only on this build:

| gate | result |
|---|---|
| `check-banked-kernel-abi.py` | PASS: flat 1,027 B free (floor 512), LSEG 156 B free, LSEG2 249 B free, KSEG 72 B free, `__init` 29 B free, kernel ZP `$D0-$FF` 3 B free; LSEG2 341 instructions; bank1 1,253 instructions, 3,021 B island; B59 23,044 rows |
| `check-bank1-map.py` | PASS: island `$D000-$DBCC`, vectors/stubs/record/callers checked |
| `check-lc-map.py --obj-dir build/direct/obj` | PASS: LSEG2 `$D000-$D3FF`, KSEG `$D400-$DFFF`, COPYIN_LC `$E000` (192 B page), arena `$E200-$FEFF` 7,424 B, vectors `$FF00-$FFFF` |

All exact cycle measurements below were executed on HOST with the cycle-accurate
W65C02 emulator `a2emu65`, loading the production `bulkio.lc` and `bank1.bin`
unchanged, a 66 B driver at `$0300`, a 59-bank source pattern at
`aux59:$4000`, and a dump-verified destination. `a2emu65` models RAMRD, RAMWRT,
ALTZP, `$C073`, and Language Card banks; it **does not model 80STORE, PAGE2,
HIRES, AN3, or the video scanner**. Cycle results are therefore exact for the
copy engine's modeled state, while 80STORE/PAGE2/scanner behavior is sourced
from repository documents/tests and identified explicitly as **Trusted**
(physical silicon) or **Tested** (in-repository MAME/gate evidence) where it is
not proven by this host run.

## 1. Current memory map audit

### 1.1 Main RAM and the two hires apertures

The flat kernel has **no gaps** in `$2000-$5FFF`:

| range | bytes | contents (witness build) |
|---|---:|---|
| `$2000-$3FFF` | 8,192 | **HGR page 1 / DHGR page 1 main half** — 100% occupied by flat kernel: 6,513 B Code + 1,679 B Data |
| `$4000-$5FFF` | 8,192 | **HGR page 2 / DHGR page 2 main half** — 100% occupied by flat kernel: 7,368 B Code + 824 B Data |
| `$6000-$A3E4` | 17,381 | rest of flat kernel (total flat 30,272 B Code + 3,493 B Data = 33,765 B) |
| `$A3E5-$A7E7` | 1,027 | only gated flat headroom; `PT_HOLD = $A7E8`, floor 512 B |

Every byte of HGR page 1 and page 2 is live kernel code or data in the current
build. Page 1 includes, among other things, the scheduler/timer/process state
and the process/pipe/open-file tables:

- `$2000-$2002` `playtest.s` (3 B); `$2003-$204C` `kdisp.s` dispatch tables
  (74 B); `$204D-$204E` `K_IRQ_HOOK`; `$204F-$2060` entry globals
  `K_CALLER_SP $204F`, `K_IRQ_SP $2050`, `K_OUTBANK $2051`, `K_CALLNUM $2052`,
  `K_ISBRK $2053`, `K_PARMLO $2054`, `K_PARMHI $2055`, `K_SWITCH $2056`,
  `K_TARGETBANK $2057`, `K_TARGETSP $2058`, `K_BYE_BANK $2059`,
  `K_BYE_BANK2 $205A`, `K_BYE_VEC $205B`, `K_BRK_VEC $205D`, `K_SYS_LO $205F`.
- `$2061-$21C8` `entry.s` (356 B code); `$21C9-$2349` `entry2.s` (385 B);
  `$234A-$2449` `ffpage.s` (256 B); `$244A-$28B1` `sched.s` (1,128 B);
  `$28B2-$2AAD` `sched2.s` (508 B); `$2AAE-$2B04` `mouse.s` (87 B);
  `$2B05-$2D44` `timer.s` (576 B); `$2D45-$2F5F` `bankcopy.s` (539 B).
- `$244A` `K_TIMER_FORCE`, `$244B` `K_TIMER_MODE`, `$244C-$244F` 4-byte
  `K_VBL_TICKS`, `$2450` `K_CURPID`, `$2451` `K_CURBANK`, `$2452` `K_QUANTUM`,
  `$2453` `K_SCHD_RQ`, `$2454` `K_IDLE_PID`, `$2455` `K_PAR_SHD`,
  `$2486` `K_PAR_NCHILD`, `$24B7` `K_FD_BMAP`, `$2519` `K_NICE`,
  `$254B` `K_INTR_PEND`, `$254E` `K_STOP_PEND`, `$2551` `K_WAKE_PEND`,
  `$2552` `K_SLP_ARM`, `$2554` `K_WALKING`, `$255B` `K_NOSWITCH`,
  `$255C` `K_SW_COUNT`, `$255E` `K_SW_HI`, `$2560` `K_PCB_SCRATCH`.
- `$2F60-$33DC` `process.s` (1,149 B), `$33DD-$390B` `process2.s` (1,327 B),
  `$390C-$3B29` `procfile.s` (542 B), `$3B2A-$3BD4` `procpool.s` (171 B),
  `$3BD5-$3F54` `prockstat.s` (896 B), `$3F55-$3FFF` first part of
  `procpoll.s` (171 B of 368 B). Tables include `OFT_TYPE $2FBE`,
  `OFT_PIPE $2FCE`, `OFT_REFCNT $2FDE`, `OFT_REFNUM $2FEE`, `OFT_IOBUF $2FFE`,
  `OFT_LRU $300E`, `K_FTICK $3022`, `K_ROOWN $3025`, `K_QUAR_CNT $3029`,
  `K_PARK_CNT $302A`, `PIPE_USED $302B`, `PIPE_RDP $3034`, `PIPE_WRP $303D`,
  `PIPE_BYTES $3046`, `PIPE_RREFS $304F`, `PIPE_WREFS $3058`,
  `K_VFSBANK $32FD`.

Page 2 includes the console/TTY and cold-ish service code:

- `$4000-$40C4` remainder of `procpoll.s` (197 B); `$40C5-$4406`
  `procfile2.s` (834 B); `$4407-$48AE` `procfile3.s` (1,192 B);
  `$48AF-$49A0` `procfile5.s` (242 B); `$49A1-$4AC5` `vroot.s` (293 B);
  `$4AC6-$4AF2` `ultraterm.s` (45 B); `$4AF3-$4E17` `ultraterm2.s` (805 B);
  `$4E18-$531B` `tty.s` (1,284 B); `$531C-$56BF` `tty3.s` (932 B);
  `$56C0-$5BAE` `tty2.s` (1,263 B); `$5BAF-$5FB8` `tty4.s` code (1,017 B).
- Above `$5FFF`: `$5FB9` onward continues `tty4.s` data to `$6018`;
  `$601C-$6332` `tty5.s` (787 B); `$6334-$6704` `tty6.s` (961 B);
  `$6705-$68F2` `tty7.s` (490 B); `$68F7-$6DEA` `tty8.s` (1,261 B);
  `$6DEB-$733F` `tty9.s` (1,321 B); `$7340-$74A1` `procspawn.s` (354 B);
  `$74A7-$78AB` `procspawn3.s` (1,029 B); `$78AC-$7F74` `procspawn2.s`
  (1,573 B); `$7F75-$8035` `procsig.s`; `$8045-$84FC` `procfd.s` (1,200 B);
  `$84FD-$8BB1` `procfd2.s` (1,715 B); `$8BB2-$8F48` `procmli.s` (849 B);
  `$8F4D-$9125` `procmli3.s` (473 B); `$9126-$932B` `ser.s` (512 B);
  `$9378-$95CB` `procnet.s` (592 B); `$95CC-$9A6F` `lazyfree.s` (925 B code +
  263 B data); `$9A75-$9C1F` `procfork.s` (427 B); `$9C20-$9F93` `procdev.s`
  (747 B code + 138 B data); `$9F95-$A3E4` `playtestb.s` (1,104 B total).

Flat image main segments occupy `$2000-$A3E4` (flat), `$A800-$B3FF` (`__init`),
`$B400-$BFFF` (IBSS/IBUF staging), `$0A00-$0BFF` (KBSS initial 512 B),
`$1000-$12FF` (VRES 768 B), `$1300-$1EFF` (LSEG/staging 3,072 B). There is no
main-RAM segment in `$2000-$5FFF` other than the flat kernel.

### 1.2 Low main RAM `$0800-$1FFF`

Exact current layout:

| range | bytes | occupant |
|---|---:|---|
| `$0800-$09FF` | 512 | VFS bounce buffer (`VFS_BOUNCE`..`VFS_BNC_END`), reserved |
| `$0A00-$0FEF` | 1,520 | KBSS chain (`K_BOUNCEBUF` 256, `SER_RING` 256, `TTY_OUTBUF` 253, `TT9_RBUF` 80, `VCS_ROWBUF` 80, `UT_ROWBUF` 80, `PRC_PATHBUF` 130, `PRC_TMPPATH` 66, `K_CWD_BUF` 64, `K_WAIT_SHD` 48, `LZ_PATHBUF` 65, `LZ_OFTARM` 16, `LZ_MT0..3` 56, `LP_PATH` 65, `K_SLP_DL` 4, `K_CUTDONE` 1; chain must not pass `$0FF0`) |
| `$0FF0-$0FFF` | 16 | tenant stall stub |
| `$1000-$12FF` | 768 | VRES (`$BF00` entry and direct resume) |
| `$1300-$1AFF` | 2,048 | LSEG code window (`LSEG_ORG $1300`, `LSEG_MAXPG 8`); 156 B free |
| `$1B00-$1EFF` | 1,024 | LSEG caches/tables (`LP_MAST $1B00`, `LP_IDX0 $1C00`, `LP_SLOT $1E00`, `LSEG_TOP $2000`) |
| `$1F00-$1FFF` | 256 | not populated by the image segments; treat as unverified staging slack until audited |

`$0400-$07FF` (text/lores page 1) is a **HARD video reserve** in main memory and
is not available to a reclaimed graphics map. `$0000-$00FF` is zero page and
`$0100-$01FF` is the hardware stack; `$0200-$03FF` holds low globals/vectors and
boot-info at `$0300`.

### 1.3 Language Card and RamWorks banks

Tree bank names are inverted relative to Apple's physical names:

- `$C083` (`LCBANK1_RAM`, Apple LC bank 2) selects `$D000-$DFFF` bank containing
  **LSEG2 `$D000-$D3FF`** (1,024 B, 249 B free) and **KSEG `$D400-$DFFF`**
  (3,072 B, 72 B free). `$D000-$DFFF` in Apple LC bank 2 has only **321 B free**
  total.
- `$C08B` (`LCBANK2_RAM`, Apple LC bank 1) selects the **Bank-1 island**
  `$D000-$DBCC` (3,021 B), **1,075 B free** to `$DFFF`. It is arm's-length code:
  no `$C0xx` softswitch accesses and no IRQ entry; `check-banked-kernel-abi.py`
  audits every byte (1,253 instructions).
- `$E000-$FEFF` (7,936 B) is split as `$E000-$E0FF` COPYIN_LC page (256 B),
  `$E100-$E1FF` bulk I/O/IRQ page (256 B), and **`$E200-$FEFF` arena = 7,424 B**
  for `/lib/drv` micro-drivers (`.drv` images loaded at boot). It is not free
  kernel slack in a working system with drivers.
- `$FF00-$FFFF` (256 B) holds the main hardware vector page/LC common vectors.
- `__init` `$A800-$B3FF` (3,072 B) has 29 B free at boot only; after boot it is
  reused as the MLI I/O buffer pool and is not permanent runtime free RAM.
- **Bank 59** (`$C073=59`) is the VFS bank: `b59.bin` is **44,486 B tmpfs**
  (43,816 B plain), fixed ABI page `$BCB0-$BCDF`, 800 B soft-stack window
  `$BCE0-$BFFF` with a gated worst chain of 597 B tmpfs (599 B plain). At
  A2-3651 the static free below `$BCB0` was **2,334 B tmpfs** (2,314 B plain);
  current build gates still reserve the fixed 48 B ABI page and 800 B stack
  window. It is not contiguous with the flat or video address space.
- **Bank 0 (aux bank 0, the kernel annex)** is the only aux bank the video
  scanner reads. Current annex map:

| aux bank 0 range | bytes | occupant |
|---|---:|---|
| `$0000-$01FF` | 512 | inert (bank 0 is never scheduled) |
| `$0200-$03FF` | 512 | annex low globals |
| `$0400-$07FF` | 1,024 | 80-column text aux half / double-lores companion — **HARD video reserve** |
| `$0800-$0AFF` | 768 | PCB array (`PCB_COUNT=48`, 16 B each) |
| `$0B00-$0BFF` | 256 | not assigned by inspected annex equates |
| `$0C00-$13FF` | 2,048 | 8 pipe rings, 256 B each (`PPP_RNG_BASE $0C00`) |
| `$1400-$1FFF` | 3,072 | not assigned to a named fixed annex object in the inspected equates; must be reconciled with annex budget before reuse |
| `$2000-$2FFF` | 4,096 | virtual-console store `VCS_C0` (`VC_STR_ADDR $2000`) |
| `$3000-$3FFF` | 4,096 | virtual-console store `VCS_C1` |
| `$4000-$4FFF` | 4,096 | virtual-console store `VCS_C2` |
| `$5000-$5FFF` | 4,096 | virtual-console store `VCS_C3` — **all `$2000-$5FFF` occupied by VCS stores** |
| `$6000-$6BFF` | 3,072 | cwd table (`CWD_TBL_ADDR $6000`) |
| `$6C00-$6F8D` | 910 | 14 lazy-free path slots (`LZ_PTH_ADDR $6C00`) |
| `$7000-$74FF` | 1,280 | 4 virtual-console state slots (`VC_SLOT_ADDR $7000`) |
| `$7500-$767F` | 384 | signal table (`SIG_TBL_ADDR $7500`) |
| `$7680-$768F` | 16 | per-console foreground jobs (`VC_FGJOB_ADDR $7680`) |
| `$7700-$8600` | 3,840 | alternate-screen stores 0/1 (`VCA_STR_A $7700`) |
| `$9300-$A4FF` | 4,608 | console history rings |
| `$A500-$B400` | 3,840 | alternate-screen stores 2/3 (`VCA_STR_B $A500`) |

The annex non-video region `$6000-$BFFF` is 24,576 B; MEMMAP §2.2 quotes
**23,826 B annex slack outside the hard video reserve** for its accounted
budget. `VCS_C0..C3` are page-aligned 4,096 B stores, 4 × 4,096 = **16,384 B**
inside the DHR page-1/page-2 aux companions. They are documented as a
text-only-V1 reclaim that **must be evicted before graphics** (CONSOLE §11,
VIDMODE §3); moving them to `$6000-$BFFF` consumes 16,384 B of the 24,576 B
region and requires repacking/alignment (page-aligned stores do not simply fit
the scattered current holes).

### 1.4 Can aux bank 0 be reserved or dynamically vacated?

- **Reserve statically/always:** not on current Wozix. Aux bank 0 is the annex
  (PCB array, pipes, cwd, signal, console state/stores); `PRC_INIT` clears
  `$0800-$BEFF` once at boot (`A2-1193`/KFIX11). The video scanner always reads
  aux bank 0, so any other bank allocated as "aux" is not display memory.
- **HGR page 1 only (main `$2000-$3FFF`):** requires no aux bank 0 page-1
  vacancy. A shadow buffer can live in the owning process's RamWorks bank (or a
  dedicated shadow bank); aux bank 0 stays as annex/console stores. This is the
  only graphics option that avoids evicting `VCS_C0..C3`.
- **DHGR page 1:** requires **Main `$2000-$3FFF` and Aux Bank 0 `$2000-$3FFF`**
  simultaneously. That means removing `VCS_C0` (`$2000-$2FFF`) and the first
  half of `VCS_C1` (`$3000-$3FFF`), i.e. at least 8,192 B of the 16,384 B VCS
  store space; cleanly, all 4 stores should move together. DHGR page 2
  additionally needs aux `$4000-$5FFF` (`VCS_C2/C3`). Dynamic vacating is
  possible only as an explicit, non-transparent graphics-owner operation: stop
  console rendering to those stores, pack/move all four stores into
  `$6000-$BFFF` (or shrink/replace stores), invalidate TTY state pointing at
  them, restore on owner exit. There is no free-bank trick that makes the
  scanner read another bank.

## 2. Reclaiming `$2000-$3FFF`

### (a) Kernel relocation / split map

Moving the flat kernel from `$2000-$A3E4` to start at `$4000`:

- Flat image is **33,765 B**. `$4000-$BFFF` is **32,768 B**.
- The image is **997 B larger than the entire 32 KiB window**; with the
  enforced 512 B floor, **at least 997 + 512 = 1,509 B** must move out of main
  `$4000-$BFFF` into banked memory.
- To preserve the current 1,027 B flat headroom, **at least 2,024 B** must move:
  33,765 - 32,768 = 997 B is the raw overflow; to have 1,027 B *free inside*
  `$4000-$BFFF`, occupied bytes must be <= 32,768 - 1,027 = 31,741, so bytes
  moved = 33,765 - 31,741 = **2,024 B**. The exact contract is therefore
  **1,509 B for the 512 B floor, 2,024 B to keep 1,027 B free inside the
  relocated flat segment**.
- If both HGR pages `$2000-$5FFF` (16,384 B) are reclaimed for dual-page HGR,
  the main non-video budget is:
  - `$0800-$1FFF`: 6,144 B, of which 5,888 B is currently occupied (bounce,
    KBSS, stall, VRES, LSEG/tables), leaving at most 256 B unverified;
  - `$6000-$BFFF`: 24,576 B;
  - total available excluding `$0000-$03FF`, `$0400-$07FF`, and I/O = **24,832 B**.
  - Deficit vs 33,765 B = **8,933 B**; with 512 B floor = **9,445 B** must be
    bank-resident; keeping 1,027 B free requires **10,472 B** bank-resident.
  These figures exceed all currently gated free space outside flat, so dual-page
  HGR needs either a dedicated RamWorks bank or a larger kernel/code eviction.

Exact remaining free room available for moved code (current gates/build):

| storage | free bytes | constraints |
|---|---:|---|
| LC Apple bank 1 island `$D000-$DFFF` (`$C08B`) | 1,075 | no `$C0xx` I/O/softswitch ops, no IRQ entry; must be re-entered through island vectors/thunks; 19 vectors = 57 B at `$D000-$D038` |
| LC Apple bank 2 `$D000-$DFFF` (`$C083`) | 321 total (LSEG2 249 + KSEG 72) | `$D000-$D3FF` LSEG2 and `$D400-$DFFF` KSEG are hot, gated segments; 72 B KSEG is at top; 249 B LSEG2 at top of its 1 KiB window |
| Bank 59 `$C073=59` below `$BCB0` | 2,334 tmpfs (2,314 plain) | VFS/bulkio bank; fixed ABI page `$BCB0-$BCDF` 48 B + soft-stack window `$BCE0-$BFFF` 800 B reserved; cold-only code/data reached through bank-59 windows; no direct IRQ entry |
| Bank-59 soft stack window `$BCE0-$BFFF` | 800 total; current worst chain 597 B tmpfs / 599 B plain → 203/201 B headroom | must not be used for static code |
| `__init` `$A800-$B3FF` | 29 boot-time | reclaimed after boot as MLI I/O buffer pool; not runtime free |
| LSEG `$1300-$1AFF` | 156 | hot `$1300` LSEG; floor 67 |
| ZP `$D0-$FF` | 3 | hot kernel ZP; not code storage |
| `$1F00-$1FFF` | 256 unverified | not populated by image segments; audit a2boot/staging before use |
| flat headroom `$A3E5-$A7E7` | 1,027 | disappears if kernel starts at `$4000`; migration must preserve floor and rewrite gates |

Total gated free outside flat (excluding arena and `__init` reclaim):
`156 + 249 + 72 + 29 + 3 + 1,075 + 2,334 = 3,918 B` (tmpfs). This is enough
for the **1,509 B minimum move** (leaves 2,409 B) but tight for a clean 2,024 B
preservation (leaves 1,894 B) and **not enough** for 4 KiB comfortable headroom
(5,093 B needed for floor+4 KiB, exceeding 3,918 B by 1,175 B). Moving cold
modules into banked memory also consumes those bank windows with thunks and
relocation records; the exact byte count that must move is 1,509 B minimum,
2,024 B to preserve current flat free, and 9,445 B for dual-page HGR (floor).

### (b) Dedicated kernel RamWorks bank + thin Main trampoline

What must stay in Main/LC:

- Zero page `$0000-$00FF` and hardware stack `$0100-$01FF` (with ALTZP
  discipline), low globals `$0200-$03FF`, `$03FE/$03FF` MAIN_IRQ_SHIM landing
  pad/vector handoff, and boot-info at `$0300`.
- `$0400-$07FF` text/lores page 1 (hard video reserve/console) and, for
  `MAIN_IRQ_SHIM`/disk I/O, the `$03FE` patch and the main LC `$FFFE` vector
  path.
- Main LC `$E000-$E1FF` copy/bulk IRQ pages and `$FF00-$FFFF` vectors; Bank-1
  island can stay in LC bank 1 (`$D000-$DFFF`), reachable without RamWorks.
- Any IRQ-reachable code: process `$FFxx` door stubs, IRQ entry/exit, timer
  ISR (`TIMER_ISR`, `TIMER_ISR_MB`), `SCH_TICK`, `MAIN_IRQ_SHIM`,
  `bulkio.s` IRQ wrapper, and the context-switch tail. These cannot run from a
  RamWorks bank unless the IRQ entry saves/switches banks and restores before
  RTI; switching banks in an IRQ while another bank is mapped is exactly the
  `BULK_MODE` pattern already in `bulkio.s`, but doing it for every IRQ would
  add bank-switch cycles and new hazards.
- SmartPort/ProDOS/disk I/O buffers and `PMLI_XFER_BUF` (`$B800-$B9FF`, 512 B),
  MLI I/O buffers in init region (`$A800-$B3FF` after boot), serial rings in
  KBSS `$0A00-$0FEF`, and low main scratch.

What can execute out of a dedicated bank:

- Cold syscall bodies that take no interrupts and use no main-absolute scratch
  without explicit windows: e.g. filesystem-independent utilities, partition of
  process/file helpers, `httpd`/`inetd`-adjacent network daemon code if it does
  not run from ISR context, console backend formatting, long copy/render
  helpers. Entry from Main/LC uses a thunk that saves state, selects `$C073`,
  switches RAMRD/RAMWRT and LC state, calls banked code, and restores; every
  such call must either run with I=1 or install a bank-aware IRQ shim that
  preserves/restores `$C073`, RAMRD, RAMWRT, ALTZP and LC bank.

Costs/risks:

- One dedicated 64 KiB bank (1 RamWorks bank). On a minimal 7/8-bank system this
  pushes the operational floor from 7/8 to 8/9 banks; on a sparse 48-bank
  card it is 1/47 of process pool; on a 128-bank modern card it is 1 bank.
- Bank-switch trampoline cost is small per call (about 4 cycles per `STA abs`
  softswitch write: `$C073` write 4, RAMRD/RAMWRT writes 4 each, `$C002/$C004`
  main select 8; ~20–40 cycles per call including JSR/RTS), but irrelevant if
  the banked code is hot: each call masks IRQs or pays an IRQ-shim.
- `$C073` write retriggers the paddle strobe/paddle settle behavior documented
  in `ARCHITECTURE.md`/`SCHED.md`; frequent bank switches are already a
  scheduler cost (every context switch writes `$C073`), but adding a second
  bank-switch per syscall increases it.
- `C073` is write-only and unknown at every entry; bank code cannot read it
  back and must self-identify (`$FF2E` BANK_ID convention) when needed.
- This option is useful as a **relocation substrate** if single-page HGR cannot
  fit its 1,509–2,024 B move without destabilizing hot segments, or for
  dual-page HGR/DHGR (9,445 B+ moves); it is not required for the minimal
  single-page HGR plan if cold modules fit existing LC/B59 slack.

## 3. Optional graphics-enabled kernel memory profiles

### (i) Unified single kernel (always frees `$2000-$3FFF`)

- One kernel image and one set of gates. Flat layout starts at `$4000`
  (`$4000-$BFFF` 32 KiB) with at least 1,509 B (floor) or 2,024 B (preserve
  1,027 B free) of cold code/data moved to LC island/B59 (or dedicated bank).
- Every deployment, including text-only systems, carries the relocation
  thunks/banked layout and any graphics ownership state/syscall stubs. Text-only
  footprint may grow by the new syscall stubs/state (~8 B global state + 6 B
  dispatch tables + thunk/stub bytes), which must be taken from the remaining
  1,027 B or from moved modules; the flat floor 512 B must remain.
- Image maintenance: single `maux.a2k`, single `kbind.inc`/`bank1.bin`, one
  set of `check-banked-kernel-abi`/`check-lc-map` baselines; CI/ROCK matrix
  unchanged in count, but every existing test that expects old addresses or
  code at `$2000-$3FFF` must be updated. This is the least long-term drift.

### (ii) Optional build-time/boot-time graphics profile (`maux-direct-gfx`)

- Build-time variant: text-only image keeps current flat layout (no risk, no
  extra CRT/IRQ exposure, no banked cold code); graphics image relocates flat
  kernel to `$4000-$BFFF` + banked cold modules and includes the graphics API.
- Boot-time selection requires **two distinct A2K images** because main
  segments load at fixed addresses and cannot overlap between layouts;
  `a2boot` currently has `/boot/maux` and `/boot/maux.old` and a one-line menu;
  adding a third image costs a path string plus menu branch and must respect
  the stage-2 stack guard `$2F00`. Boot-time selection cannot reuse the
  text-only image as the graphics layout unless the kernel were fully
  position-independent/relocatable at boot, which it is not.
- CI/ROCK impact: every kernel ABI/address, Bank-1 island link, host gate,
  ROCK generated case/memory model, and `a2test` image expectation must be run
  and budgeted for both layouts. That roughly doubles the kernel-layout test
  matrix and creates two `kbind.inc`/bank1 builds; repository gates must
  parameterize the flat address (currently hard-coded assumptions `$2000`,
  `PT_HOLD`, bank1 link addresses) or run twice. ROCK cases that pin exact flat
  end/addresses and bank1 instruction counts need a profile dimension.
- Image maintenance: shared source with two linker configs/defines and a
  generated `kbind` per profile; risk of profile drift is real and must be
  gated by requiring both profiles to pass the same host gates and ROCK smoke.

### Binary ABI compatibility

Can the exact same `/bin/*` userland binaries run unmodified on both?

**Yes, if the syscall ABI is preserved.** User processes enter through the
per-bank `$FF00` syscall door (`SYSCALL_ENTRY`: 20 B stub budget, 17 B used) and
receive results via registers/trapframe; they do not link kernel internal
addresses. `kbind.inc` is regenerated for the relocated kernel and the Bank-1
island/bulk I/O pages are rebuilt against it, but `/bin` binaries call syscall
numbers and `$BF00` ProDOS entry, not `K_*` addresses. The per-bank `$FFxx`
page is re-stamped by the kernel at exec/fork; `BANK_ID $FF2E` remains the same
offset. Userland headers such as `woz_dlores.h` read only `$FF2E` and use Main
page 1 `$0180-$01D7` as a private stub window under SEI; those offsets are
unchanged by kernel relocation (provided `$0100-$01FF` remains the stack page
and no new kernel claim is put in `$0180-$01D7`). New graphics syscalls are
additive; old binaries ignore them. The only ABI hazard would be a kernel
change that steals new area from the `$FFxx` page or changes syscall numbers;
neither is needed.

## 4. Kernel-managed graphics memory ownership

### Proposed object model

Add an exclusive lease object (7 B of hot cells; full 192-row bitmap is 24 B
outside hot Main/LC cells), inside the relocated kernel or a small
main/LC-resident struct:

| cell | bytes | meaning |
|---|---:|---|
| `GFX_OWNER_PID` | 1 | 0 = free; otherwise owning pid 1..48 |
| `GFX_OWNER_BANK` | 1 | owner's `$C073` bank at acquire |
| `GFX_MODE` | 1 | 0 text, 1 HGR page1, 2 HGR page2, 3 DHGR page1, 4 DHGR page2 |
| `GFX_FLAGS` | 1 | bit0: tty1 suppressed; bit1: crtblank inhibited; bit2: shadow dirty; bit3: reserve Main page1 cache |
| `GFX_SHADOW_BANK` | 1 | bank holding shadow/dirty metadata (0 = none; process bank or dedicated) |
| `GFX_DIRTY_EPOCH` | 1 | coarse dirty generation; full 192-row bitmap is **24 B** and should live in the owner's shadow bank or a per-lease annex slot, not in hot Main/LC cells |
| `GFX_GENERATION` | 1 | lease generation/ABA guard for deferred callbacks |

(The 7 hot lease cells stay in Main/LC; the full 192-row bitmap is **24 B**
and lives in the owner's shadow bank or a per-lease annex slot to avoid eating
flat headroom.)

APIs (additive; exact dispatch cost): append three entries to `kdisp.s`:
`SYS_GFX_ACQUIRE`, `SYS_GFX_RELEASE`, `SYS_GFX_IOCTL`. Current `K_DISP_LO/HI`
tables start at `$2003` and are 37 entries each (1 low byte + 1 high byte per
entry, 74 B total in the witness build; each new syscall adds **2 B** to the
tables, so three syscalls add **6 B** flat and shift following flat symbols by
6 B, consuming 6 B of headroom). Dispatch is 1-based (`entry.s` does `tax/dex`
after bounds check against `K_DISP_COUNT`); the actual entry count must be
confirmed in the patch stack before assigning numbers. Each new dispatch slot
gets a 3-byte `JMP` handler stub or a direct handler address in `K_DISP_LO/HI`
(handlers can live in relocated flat/banked code; if banked, the stub is the
Main/LC thunk).

Suggested semantics:

- `SYS_GFX_ACQUIRE(mode, flags)`:
  - Returns `0` on success, `-EBUSY` if `GFX_OWNER_PID != 0` and not self, or
    `-ENODEV`/`-EINVAL` for unavailable mode (Rev A/no AN3 for DHGR, missing
    video page, aux0 stores not evicted, unsupported profile).
  - Idempotent for the same owner pid (increments no refcount or uses owner
    generation); records `GFX_OWNER_PID`, `GFX_OWNER_BANK`, `GFX_MODE`,
    `GFX_FLAGS`.
  - Sets global video mode under `SEI`: HGR page1 requires `HIRES` (`$C057`),
    `80STORE` off (`$C000`), `PAGE2` off (`$C054`) for page 1 or on (`$C055`)
    for page 2, `TXTCLR` (`$C050`), `MIXCLR` (`$C052`) (mixed mode can be a
    flag later); DHGR additionally `SET80COL` (`$C00D`), `AN3` low (`$C05E`;
    note `$C05E` is AN3 low/`CLRAN3` in `apps/common/a2.inc` naming, and
    `dhgrtest` calls it `AN3DHGR`; `$C05F` restores AN3 high), HIRES on; page
    1/2 via `$C054/$C055`.
  - Does not select `$C073=0` globally; display scanner ignores `$C073`.
  - If `GFX_MODE` requires aux0 `$2000-$3FFF` (DHGR), acquire fails until aux0
    console stores have been relocated and verified; never silently overwrites
    VCS stores.
- `SYS_GFX_RELEASE()`:
  - Only owner (or kernel reaper) may release; clears lease, restores text mode
    in a fixed safe order under `SEI`: `STA $C000` (80STORE off), `STA $C05F`
    (AN3 high/ordinary hires), `STA $C051` (TXTSET text), `STA $C054` (page 1),
    restore 80COL to console's configured width (`$C00D` for 80-col or `$C00C`
    for 40-col), `STA $C000` again (80STORE off), restore `$C073` to
    `GFX_OWNER_BANK`/current owner bank if needed, then `CLI` if caller had
    IRQs enabled.
  - Re-enables tty1 output and crtblank; restores/redraws text console from its
    store or via backend redraw; does not assume HGR/DHGR memory is valid text.
  - If no graphics owner remains, `$2000-$3FFF` (main page 1) can be returned to
    a discardable kernel cache/scratch pool: invalidate all cache descriptors
    before reuse; never let a stale pointer survive acquire/release; simplest
    Phase-1 rule is to reserve it exclusively even when free (no general
    allocator pointers) and only later add discardable cache reuse.
- `SYS_GFX_IOCTL(cmd, arg)`:
  - `QUERY`: returns hardware profile (Rev A vs B+, AN3 presence if detectable,
    free bank count, HGR/DHGR availability, current mode/owner).
  - `SET_MODE`: change page/mode while holding lease; validates no aux0 conflict.
  - `FLUSH`: owner passes a list of dirty rows/spans in its bank (kernel
    validates pointers inside owner bank `$0800-$BFFF`/brk, not `$C0xx`), and
    kernel performs the copy from owner shadow bank to Main `$2000-$3FFF`
    (and aux0 for DHGR) using the bulk I/O engine under its existing IRQ-safe
    mapping protocol. For HGR page 1, copy target is Main page 1; with
    `BULK_MODE=$80` (read aux, write main), a single `BULK_VFS`-style call
    copies shadow→Main with IRQs enabled and `irq_return` restores
    `BULK_BANK`/RAMRD. Kernel must choose source bank explicitly, never trust
    ambient `$C073`.
  - `WAIT_VBL`: sleep until next 60 Hz tick/VBL using existing timer/scheduler
    (`K_VBL_TICKS`, `SYS_CLOCK`/sleep machinery); note Mockingboard timer is
    59.9 Hz and free-running, while `$C019` is the hardware VBL level; poll
    `$C019` (`LDA $C019` 4 cycles + `BPL` 2/3 cycles = 6–7 cycles/iteration) or
    use the timer tick for scheduling, then optionally poll `$C019` for exact
    blanking.
  - `PAGE_FLIP` (only when both pages are allocated/owned): `STA $C054` or
    `STA $C055` (4 cycles) under SEI/atomic; no copy.

### Cleanup, SIGKILL, crash, console, crtblank

- Process teardown (`PRC_EXIT`, `SIGKILL`/signal reap, BRK/crash trap, wait
  reaper) must call an unconditional `GFX_REAP(pid)`: if `GFX_OWNER_PID == pid`,
  clear lease and restore text mode. Cleanup must be in the kernel path, not
  dependent on the dying process running userland. It must also sanitize the
  machine softswitches that a killed graphics process may have left dirty:
  force `80STORE` off (`STA $C000`), restore canonical process/kernel mapping
  (RAMRD/RAMWRT per context, `$C073=K_CURBANK`), and restore display text
  (`TXTSET`, `LOWSCR`, `AN3` high, console width). Existing `$FF00/$FF14`
  stubs force RAMRD/RAMWRT main on entry and `$FF22` forces aux on exit, but
  they do **not** save/clear 80STORE; adding `STA $C000` (3 B, 4 cycles) in
  `$FF14`/`SYSCALL_ENTRY` is recommended as defense-in-depth (SYSCALL_ENTRY
  would become 20 B, consuming its 3 B of budget slack; `$FFxx` page has 190 B
  spare for the process-bank door). Even with that, a process that writes raw
  `$C0xx` and crashes inside a `SEI` bracket leaves interrupts masked until it
  reaches kernel; Wozix has no privilege boundary against deliberate SEI/raw
  softswitch DoS (`ARCHITECTURE.md` §"any process can write $C073, flip RAMRD,
  or SEI"); the ownership contract protects cooperating applications and
  guarantees kernel cleanup at syscall/IRQ/exit boundaries, not against a
  malicious process.
- Console `tty1` suppression: while `GFX_OWNER_PID != 0` and mode is
  full-screen graphics, the TTY backend must not emit cells to the physical
  text page (`$0400-$07FF` main or aux) or to HGR/DHGR aperture bytes. Route
  tty1 writes to its logical/store buffer (for HGR page 1, aux0 VCS_C0 store is
  still available; for DHGR, VCS stores must have been evicted/moved, so use
  the relocated store or drop with a status flag) and suppress cursor painting.
  On release, redraw the text console/store to the glass. Background consoles
  (tty2-4) already render into their stores and never touch the glass; keep
  that behavior.
- `crtblank` coexistence: the base tree includes `crtblank` self-yield/inhibit
  behavior on RDTEXT graphics (A2-4188). Treat a live graphics lease as an
  inhibit condition: `crtblank` must not change display mode, blank, or write
  `$2000-$5FFF` while `GFX_OWNER_PID != 0` and must self-yield/recheck rather
  than spin; release clears the inhibit and restores text before `crtblank`
  may blank normally. If crtblank uses direct softswitches, route it through
  the same mode-ownership helper so it cannot fight the graphics owner.
- Reuse when free: main `$2000-$3FFF` (8,192 B) can become a discardable
  page/block cache or scratch pool only when `GFX_OWNER_PID == 0` and all
  HGR/DHGR pages are unowned. Acquire must flush/invalidate (no writeback
  guarantee; mark checksums/generation invalid), and release must not leave
  kernel pointers into the range. For Phase 1, keep it simply reserved/free to
  minimize risk.

## 5. Single-Page HGR (`$2000-$3FFF`) with auxiliary/RamWorks shadow buffering

### Copy engine and exact measured cost

The production LC Bank-1 unrolled copy engine (`bulkio.s` `BULK_VFS` at
`$E103`, `copy` at `$E183`, `B1_BULK_SETUP` vector `$D030`, `B1_BULK_LOOP`
vector `$D033`, island code `$DA14/$DAD1`) was measured unchanged in `a2emu65`:

| case | total cycles (`--pc` to halt) | breakdown |
|---|---:|---|
| driver, no call | 51 | driver only |
| `BULK_VFS`, count 0 | 145 | driver 86 + lchi 59 |
| `BULK_VFS`, 40 B aux59→Main | **878** | driver 86 + lchi 792; copy work beyond zero-call = **733** cycles; caller pointer setup + JSR = 35 |
| `BULK_VFS`, 8,192 B aux59→Main | **98,735** | driver 86 + lchi 143 + lcb1 98,506 |
| 8,192 B call-only (excluding driver) | **98,649** | lchi 143 + lcb1 98,506; +6 cycle caller JSR = 98,655 |

Exact 8,192 B breakdown from the profile:

- `lchi` 143 cycles: `BULK_VFS` entry `$E103` 3, `vfs_copy` `$E13A-$E15A` 42,
  `vfs_done` RTS 6, `copy` check/branch/LC-save `$E183-$E1BB` 20, mapping/window
  select `$E1BB-$E1E0` 44, `bulk_tail` restore `$E1E1-$E1F4` 34.
- `lcb1` 98,506 cycles: vectors 6 (`$D030` 3 + `$D033` 3), `b1_bulk_setup`
  393 (`$DA14-$DAD0`), `b1_bulk_loop` 98,107. Loop internals: 4 ×
  `LDA abs,x` 4 cycles × 2,048 iterations = 32,768; 4 × `STA abs,x` 5 ×
  2,048 = 40,960; 4 × `INX` 2 × 2,048 = 16,384; 32 page-final `BNE` not-taken
  savings = worst 6,143 → measured 6,112; data+index+branch subtotal 96,224;
  page tail (`DEC/BMI`, 8 `INC abs` per remaining page, `BRA`, final RTS) 1,876;
  loop entry 7.
- Effective end-to-end rate = 98,649 / 8,192 = **12.042 cycles/B**; steady
  4-byte x4 body = 47/4 = **11.75 cycles/B** (with one not-taken `BNE` per
  page reducing the average slightly). This is the single window aux→Main path:
  `BULK_MODE=$80` selects RAMRD aux/RAMWRT main, `bulkio` allows IRQs during
  the loop, and `irq_return` restores `$C073=BULK_BANK`, RAMRD via `$C003`,
  RAMWRT via `$C005` from `BULK_MODE` bits.

For comparison, `COPYIN_ENTRY` (LC `$E000`) is 12.25 cycles/B in its 4×
unrolled long path (32 B or more) and 15.5 cycles/B under 32 B (`copyin.s`), and
a naive indirect `(zp),y` copy with `LDA (zp),y` 5 + `STA (zp),y` 6 + `INY` 2 +
`BNE` 3 = 16 cycles/B is slower. BankCopy bank→bank at ~38.5 cycles/B (both
read and write windows) is not appropriate for frame blits.

40-byte row via production `BULK_VFS` when high byte is 0 uses the resident
short loop in `copy:` (`bulk_sld`/`bulk_sst`, `LDA abs,x` 4 + `STA abs,x` 5 +
`INX` 2 + `BNE` 3 = 14 cycles/B minus 1 for final non-taken branch):
`lchi = 59 wrapper + 174 short-path operand patch + (14*40 - 1 = 559) = 792
cycles`; total from driver caller = 827 cycles; copy work beyond a zero-copy
call = 733 cycles. For any span S = 1..145 B, short-path cost is
`14*S + 232` cycles inside `BULK_VFS` (`59 + 174 + 14*S - 1`).

### FPS ceilings and VBL/beam budget

NTSC Enhanced //e timing: 65 cycles per scanline, 262 scanlines/frame → 17,030
cycles/frame (1.023 MHz / 17,030 ≈ 60.07 Hz). 192 visible lines leave
262 − 192 = **70 blanking lines × 65 = 4,550 cycles** vertical blanking (the
figure used in the task). Active display is 192 × 65 = 12,480 cycles.

| blit pattern | cycles per update | max blit-only FPS at 1.023 MHz | per 60 Hz frame budget (17,030) |
|---|---:|---:|---:|
| full 8,192 B (`BULK_VFS`) | 98,649 callee (98,735 with driver) | **10.37 fps** | 5.79 frames/update |
| 10% rows = 19 rows × 40 B (production per-row call 792) | 15,048 | 67.98 fps | 0.88 frame |
| 10% rows = 20 rows | 15,840 | 64.58 fps | 0.93 frame |
| 25% rows = 48 rows × 40 B | 38,016 | 26.91 fps | 2.23 frames |
| 25% rows with caller setup 827/row | 39,696 | 25.77 fps | 2.33 frames |
| full 8,192 B via 512-byte `LDA/STA` COPYIN-style 12.25 cyc/B | ~100,352 | 10.19 fps | 5.89 frames |

The 40 B row call cost is dominated by the 14 cycles/B short loop and the 174
cycle operand-patch overhead; a dedicated kernel batch that already has source
and destination pointers and skips `vfs_copy` wrapper + driver setup would
still pay ~733 cycles/row copy work (19 rows ≈ 13,927, 48 rows ≈ 35,184), only
about 7–9% below the production measured figure. Steady span copy with x4
unroll reaches 11.75 cycles/B only once a call carries enough bytes (operand
setup ~393 cycles plus wrapper 143 cycles); for small spans the short loop is
the real cost.

VBL window: 4,550 cycles fits at most **5 full 40 B rows** through `BULK_VFS`
(5 × 792 = 3,960; 6 × 792 = 4,752 > 4,550) or **387 B** at the steady 11.75
cycles/B lower bound (4,550 / 11.75 = 387.2) before setup; a full 8,192 B copy
is 21.7× the VBL window. Therefore:

- A full-frame copy **cannot** be hidden in VBL and cannot follow the beam:
  the beam scans 40 B in 65 cycles (~1.625 cycles/B), about 7.4× faster than
  the 12 cycles/B island copy. A top-to-bottom beam-synced copy would tear
  continuously; only double-buffering/page flip gives tear-free full-screen
  updates.
- A dirty-row update of ≤5 full rows can fit in VBL if it is the only work and
  does not include render; 19–48 rows cannot fit VBL (3.3×–8.4× over).
- At 60 Hz, 10% rows already consume 88–93% of the frame budget before shadow
  rendering, syscall overhead, network daemon work, or timer IRQs; 25% rows
  need 2.2 frames and top out near 27 fps blit-only. With realistic render
  compute (existing Lo-Res 8-bit Bresenham shadow tests show roughly 114k–321k
  cycles per mesh frame for cube/icosa/torus32/mesh64 on 65C02; HGR 16-bit
  line drawing is at least comparable), single-page HGR is a **~5–15 fps**
  interactive mode when drawing and blitting share the CPU, and **~10 fps** even
  with an instantaneous renderer for full-frame updates. It is suitable for
  slow frame-buffer/wireframe demos, not 60 Hz action.
- Beam-racing only helps for very small dirty spans timed immediately after the
  beam passes a row and before the next frame visit; 40 B copy at 733–792 cycles
  spans 11–12 scanlines (beam moves ~11 rows), so even one-row updates can
  collide unless done in blanking/VBL or against an offscreen page.

### Comparison summary (single-page HGR + shadow vs dual-page HGR vs DHGR)

| option | copy/update cost | display flip | memory/aux cost | key risks |
|---|---|---|---|---|
| single-page HGR `$2000-$3FFF` + shadow in process bank | 98,649 cycles full; 792/row dirty; ≤5 rows/VBL | none (direct into displayed page → tearing during render/copy) | main page 1 only; aux0 stores untouched; shadow in process bank (0 dedicated bank) | slow full frames; tearing; need only relocate 1,509–2,024 B flat; bulkio IRQ-safe window |
| dual-page HGR `$2000-$3FFF` + `$4000-$5FFF` | 0 copy cycles; render directly; `STA $C054/$C055` **4 cycles** flip | instant page flip, tear-free | frees both main pages; requires ≥9,445 B bank-resident (10,472 B to keep 1,027 free); likely dedicated bank | large relocation/banked kernel; PAGE2 global mode must be preserved across IRQ/scheduler; no 80STORE needed |
| DHGR `$2000-$3FFF` Main + Aux0 | 2× 8,192 B = 197,298 cycles full (5.18 fps blit-only); dirty rows double (1,584 cycles/row, 19 rows 30,096, 48 rows 76,032) | page flip only if both Main+Aux pages allocated (32 KiB video total) | frees main page 1 + 8 KiB aux0; must evict 16,384 B VCS stores from aux0 `$2000-$5FFF` (4×4,096) into 24,576 B nonvideo annex with repacking; Rev B+ only | `$C073=0`/bank0 routing, 80STORE/PAGE2 coupling, AN3/80COL, IRQ/scheduler complexity; stock 128K impossible |

## 6. Video-scanner hardware fetch vs CPU memory mapping

### Why RAMRD/RAMWRT do not redirect scanout

RAMRD (`$C002` main / `$C003` aux) and RAMWRT (`$C004` main / `$C005` aux)
are CPU read/write address-mapping controls. They steer which physical memory a
**CPU** read or write at `$0200-$BFFF` reaches (with `ALTZP` governing
`$0000-$01FF` and LC `$D000-$FFFF`); they do not steer the Apple //e video
scanner, which has its own video address generator and fetches display bytes
from **Main RAM and Aux Bank 0 directly**.

Repository witnesses:

- `docs/MEMMAP.md` §2.1: "Video scanner reads aux memory only from bank 0,
  unconditionally (`learning:01KW1GTYHGXMBZNR6DMQB2F712`), which is why the
  annex has to be bank 0 and not some other bank."
- `docs/CONSOLE.md` §11: "Aux banks other than 0 have no physical display
  holes: the video scanner reads main and aux bank 0, not process banks. A
  process writing `$2000` in its own bank is just writing process RAM."
- `docs/a2/K.BANKPROBE.TXT`: library note quotes "video scanner hard-wired to
  bank 0" (`$C073` write-only, zeroed at power-up not reset, trips paddle
  strobe).
- Archived MAME qualification A2-4150 (gh#191) states: "On both real Enhanced
  //e + RamWorks III hardware and MAME ramworks3, video scanout always reads
  Aux Bank 0, whereas ALL CPU Aux writes (including 80STORE+PAGE2) are routed
  by `$C073` to proc_bank." That report is **Tested in MAME** for the
  ramworks3 model; real-silicon behavior is **Trusted** (not directly measured
  in this task).
- `docs/CONSOLE.md` §14.2 native 80-column N8 backend: "force `$C073` to bank
  0, `SET80STORE`, `PAGE2ON`, access, `PAGE2OFF`, `CLR80STORE`, restore the
  process bank ... removing the force makes the shell prompt vanish the moment
  processes run, because even-column writes land in the current process's
  bank." `tty4.s` stores are `VCS_C0..C3` in aux bank 0 `$2000-$5FFF`;
  `apps/ramworks/bankprobe.s` states "80STORE on + PAGE2 maps `$0400-$07FF` to
  the *aux* bank selected by the RAMWorks bank register (`$C073`, write-only)".

### `80STORE` + `HIRES` + `PAGE2` behavior (and a correction to the premise)

On an Enhanced //e with `80STORE=1` (`$C001` set, `$C000` clear):

- `PAGE2` (`$C054` page 1/low, `$C055` page 2/high) selects Main when 0 and
  Aux when 1 for the display apertures; **RAMRD/RAMWRT are ignored** for
  `$0400-$07FF`; with `HIRES` (`$C057`) also set, the same `PAGE2` selection
  applies to `$2000-$3FFF`. With `HIRES=0`, `$2000-$3FFF` remains under
  RAMRD/RAMWRT.
- `80STORE` does not redirect code fetch at `$4000-$BFFF`, nor alter zero
  page/stack/LC; it only affects those display apertures. `80STORE` off is the
  kernel's canonical steady state (MEMMAP §4); display backends may bracket it
  only with IRQs masked and must clear it before returning to scheduler/process.
- **RamWorks qualifier (critical):** on a RamWorks machine, the 80STORE+PAGE2
  "aux" path accesses the **selected `$C073` bank**, not unconditionally
  physical aux bank 0 (`CONSOLE.md` §14.2, `bankprobe.s`, A2-4150). In a Wozix
  process bank (`$C073=proc_bank != 0`), `80STORE+HIRES+PAGE2` writes land in
  `aux[proc_bank]:$2000-$3FFF`, **not** the displayed aux bank 0. To reach
  displayed aux bank 0 via 80STORE+PAGE2 you must also write `$C073=0`, and
  because `$C073` changes the aux view of the process's own ZP/stack/LC/data,
  the code must execute from Main/LC (or a Main page-1 stub, as `woz_dlores.h`
  does with an 88-byte `$0180-$01D7` save/restore and `BANK_ID $FF2E`), under
  `SEI`. `CONSOLE.md` §14.2's "force `$C073` to 0" is the existing proof of
  this requirement.
- **Display-page coupling:** `PAGE2` is also the video scanner page select.
  Setting `80STORE+HIRES+PAGE2=1` to write aux page 1 (`$2000-$3FFF`) also
  switches the scanner to page 2; setting `PAGE2=0` to write Main page 1
  switches the scanner to page 1. You cannot use 80STORE+PAGE2 to write the
  hidden aux half of the displayed page without flipping the displayed page (or
  using a valid/blank alternate page and a VBL/short bracket). Thus the
  premise that 80STORE+HIRES+PAGE2 is a general IRQ-safe way to write aux bank 0
  without flipping RAMWRT is **not true on RamWorks/Wozix**: it requires
  `$C073=0`, Main/LC execution, SEI, and it changes the displayed page; it also
  routes `$0400-$07FF` (console/text page) to the selected bank while active.
  `woz_dlores.h` explicitly avoids 80STORE+PAGE2 for this reason and uses a
  Main page-1 stub with `$C073=0` plus RAMWRT aux.
- Exact softswitch cost (65C02, each absolute store/load = 4 cycles):
  `STA $C073` 4; `STZ $C073` 4; `STA $C002/$C003/$C004/$C005` 4 each;
  `STA $C000/$C001` 4; `STA $C050/$C051/$C052/$C053/$C054/$C055/$C056/$C057`
  4; `STA $C00C/$C00D` 4; `STA $C05E/$C05F` 4; `LDA $C018/$C01C/$C01D`
  (read status) 4; `LDA $C019` (VBL) 4; `LDA $C011` (RDLCBNK2) 4;
  `BIT $C083/$C08B` (LC select read/write-enable) 4 each, double-read = 8
  cycles; `SEI` 2, `CLI` 2. A minimal 80STORE+HIRES+PAGE2 aux-write bracket
  with known canonical display state is e.g. `SEI` 2 + `STA HIRES` 4 +
  `STA SET80STORE` 4 + `STA HISCR` 4 + `STZ $C073` 4 = **18 cycles in**; exit
  `STA LOWSCR` 4 + `STA CLR80STORE` 4 + `LDA K_CURBANK` 4 + `STA $C073` 4 +
  `CLI` 2 = **18 cycles out**, total **36 cycles** overhead per bracket, before
  saving/restoring PAGE2/HIRES status bits. Copying one 40 B aux row under that
  bracket (RAMRD aux source read 4 + STA Main 5 + index 2 per byte) costs
  roughly 40 × 9–11 = 360–440 cycles plus 36–100 bracket/status overhead; at
  478 cycles the scanner spends ~7.3 scanlines showing the PAGE2-selected page,
  so a visible glitch occurs unless page 2 is valid or the bracket is confined
  to VBL.

### DHGR hardware rules and Rev A/B floor

- DHGR page 1 uses Main `$2000-$3FFF` + Aux Bank 0 `$2000-$3FFF`; page 2 uses
  Main `$4000-$5FFF` + Aux Bank 0 `$4000-$5FFF`. Each page is **16,384 B**
  across the two banks: 192 rows × 80 B = 15,360 visible bytes (40 main + 40
  aux per row, interleaved in four-byte groups by the scanner), plus 1,024
  screen-hole bytes; 560×192 mono = 107,520 pixels / 13,440 B at 7 bits per
  byte, or 140×192 16-colour = 26,880 pixels × 4 bpp = 107,520 bits = 13,440 B
  of pixel data. Row addressing follows the HGR row formula with both banks
  supplying 40 bytes per row at the same HGR row offset.
- `docs/hardware/dhgr-rev-a-b.md`: swap 8 KiB halves and interleave
  `4g+0 aux, 4g+1 main, 4g+2 aux, 4g+3 main`; 7 MHz pixel clock gated by AN3
  (`$C05E` = AN3 low). **Rev A Enhanced //e has no DHGR** (no AN3/7-MHz path;
  aux half not interleaved; 16-colour bars collapse to B/W; aux-verify flag
  still 1; software cannot fix). Rev B+/IIc/Enhanced with AN3 has DHGR; a
  RamWorks card is not a video generator and cannot fix Rev A. `docs/VIDMODE.md`
  also notes mixed graphics+80-col text is a motherboard-only feature; an
  UltraTerm card replaces the whole picture and cannot composite with DHGR
  without VIDSEL pass-through; DHGR mixed text is 80 columns by hardware (no
  40-col text under double-hires).
- `$C019` VBL status: read 4 cycles; polling `LDA $C019` + `BPL` is 6–7 cycles
  per iteration (4 + 2 not-taken/3 taken); polling the 4,550-cycle VBL window
  costs ~650–758 loop cycles if fully polled. Timer tick `K_VBL_TICKS` at
  `$244C` is advanced by the 60 Hz Mockingboard/mouse ISR; `TIMER_MD_COOP` arms
  no hardware timer and freezes `K_VBL_TICKS`.

## 7. IRQ-safe bank switching and multitasking coexistence

### IRQ path trace

1. **Process syscall/IRQ doors:** each process bank has `$FF00` `SYSCALL_ENTRY`
   (20 B budget, 17 B used: `PHP/SEI/CLD/PHA/TXA/PHA/TYA/PHA` + `STA $C002` +
   `STA $C004` + `JMP` kernel entry), `$FF14` `IRQ_ENTRY` (14 B: push A/X/Y +
   `STA $C002` + `STA $C004` + `JMP`), `$FF22` `EXIT_TAIL` (12 B: `STA $C003` +
   `STA $C005` + register pops + `RTI`), `$FF2E` BANK_ID, etc. They force
   RAMRD/RAMWRT main on entry and aux on exit; they do **not** save/clear
   80STORE, PAGE2, HIRES, or AN3, and they do not write `$C073`.
2. **Timer IRQ (`timer.s`):** three sites increment `K_VBL_TICKS`: mouse PIA
   `TIMER_ISR` (`TMR_MD_MOUSE=1`), Mockingboard 6522 T1 `TIMER_ISR_MB`
   (`TIMER_MODE_MB=2`), and the main `$03FE` landing pad (`MAIN_IRQ_SHIM`)
   hosted path; cooperative mode (`TIMER_MD_COOP=0`) arms no hardware source
   and `K_VBL_TICKS` never advances. Timer tail increments the 4-byte tick
   (3-byte increment + carry), `JSR SCH_TICK`, returns. `QUANTUM_TICKS=4` gives
   a 4-tick default quantum (~66.7 ms at 60 Hz; ~15 Hz scheduler decisions,
   with wake preemption capable of switching earlier; scheduler.md measured
   pipe round-trip under CPU load = 66,668 µs, one 4-tick quantum). The timer
   ISR runs with hardware I=1; kernel service must not touch video/console
   apertures with 80STORE left set.
3. **`MAIN_IRQ_SHIM` / disk/ProDOS:** main LC `$FFFE` vectors through the
   installed main vector to `BULK_IRQ $E100`; `bulkio.s irq` (`$E10C`):
   `PHA; LDA BULK_MODE; BEQ @main; STA $C002; STA $C004; LDA K_CURBANK; STA
   $C073; @main: PLA; JMP K_MAIN_IRQ_SHIM`. `MAIN_IRQ_SHIM` owns `$03FE`,
   acknowledges/counts the timer, restores A from `$45` (ProDOS/ROM high-byte
   convention), RTIs, and performs **no SCH_TICK** (quantum stretches during
   disk I/O). `bulkio.s irq_return` (`$E122`) restores `BULK_BANK` (`$C073`),
   then `BULK_MODE` bits: if bit7 (`$80`, read aux) set writes `$C003` RAMRD
   aux; `ASL` then if bit7 of shifted value set writes `$C005` RAMWRT aux;
   pops Y/X/A/RTI. `BULK_MODE=0` leaves both main. This is the existing
   IRQ-safe save/restore precedent for a bulk window.
4. **`bulkio` file/VFS copy windows:** `file_copy` saves `$C011` (LC bank2
   read/write state), selects LC bank 1 with `BIT $C08B` twice, calls
   `B1_FILE_COPY` in the island (no softswitch), selects `$C073`, saves/clears
   80STORE (`LDA $C018; PHA; STA $C000`), runs `copy` with IRQs enabled,
   restores 80STORE only if saved bit7 was set, and restores LC bank via
   `PHA/PLA` of `$C011` plus `$C083` twice if entry bank was 2. `vfs_copy`
   similarly uses `BULK_MODE=$80`/`$40`, `STA $C003`/`$C005`, `CLI`, island
   setup/loop, `SEI`, `STA $C002/$C004`, clears `BULK_MODE`; zero-count returns
   before LC bank select. SmartPort firmware keeps I=1; the copy engine allows
   IRQs mid-loop and uses `BULK_MODE` so the IRQ handler/return can restore the
   window. `BULK_MODE` lives at `$E0F9`, `BULK_BANK` at `$E0F8`, `BULK_VFS`
   `$E103`, `BULK_IRQ` `$E100`, `BULK_OUT` `$E1EB`.
5. **Context switch (`sched.s` / KRN exit):** timer tick can set `K_SWITCH`,
   `K_TARGETBANK` (incoming `$C073`), `K_TARGETSP`; `KRN_IRQ_SW`/exit writes
   `K_TARGETBANK` to `BANKSEL` (`$C073`) and `ALTZPAUX`, then executes the
   critical section with **no pushes** between bank/ALTZP select and `TXS`,
   reads incoming `$FF` `K_LCBANK` from the incoming bank; normal exit writes
   `K_CURBANK` then `BANKSEL`. The kernel already documents a prior
   `K_SW_INSP`-before-`ALTZPAUX` bug class (fourth instance); graphics work
   must not add pushes or variable reads in this window. Context switch does
   **not** save/restore RAMRD/RAMWRT/80STORE/PAGE2/HIRES/AN3; it relies on the
   `$FF22` exit tail forcing RAMRD/RAMWRT aux. It does not preserve video mode
   per process because video mode is machine-global.
6. **Serial/NET/disk IRQs:** `ser.s`/`procnet.s`/LC `.drv` drivers and
   SmartPort run with the main-context IRQ vector; their buffers (`SER_RING`
   at `$0D00`, `K_BOUNCEBUF $0A00`, `TTY_OUTBUF`, MLI buffers in `$A800-$B3FF`
   after boot, `PMLI_XFER_BUF $B800-$B9FF`) must not be inside reclaimed video
   memory. `sock-abi.md` requires drivers to preserve `$C073`, RAMRD, RAMWRT
   and 80STORE (leave 80STORE off); graphics work must keep those ABI
   contracts and move any helper that currently resides in `$2000-$5FFF`.

### Required save/restore/guard for graphics coexist

For preemptive 60 Hz background daemons (`httpd`, `inetd`, `msh`, telnet)
while HGR/DHGR remains visible:

- **Canonical process state at any IRQ-enabled point:** `80STORE=0`, RAMRD/RAMWRT
  aux (process bank), `ALTZP=0` (main) in kernel / `ALTZP=1` in process,
  `$C073=K_CURBANK`; PAGE2/HIRES/AN3/80COL may be set globally by the graphics
  owner (video mode is global and must survive context switches), but no
  process may leave 80STORE set across CLI/context switch/syscall exit. All
  mode/mapping mutations are under `SEI` and bracket the minimum instruction
  count; never span a context switch.
- **IRQ shim / entry additions:** add `STA $C000` (clear 80STORE, 4 cycles) to
  `$FF14`/`SYSCALL_ENTRY` or explicitly require graphics API windows to be
  SEI-masked and restore 80STORE before CLI. Do not let the IRQ shim change
  PAGE2/HIRES/AN3/80COL (display mode must remain); do not read `$C073` as
  saved state (write-only) — save it software-side (`BULK_BANK`, `K_CURBANK`,
  or an owner field). If a graphics flush uses `bulkio` with `BULK_MODE=$80`
  (read aux shadow, write Main page 1), `bulkio irq` forces RAMRD/RAMWRT main
  and `$C073=K_CURBANK`, and `irq_return` restores `$C073=BULK_BANK` and
  `RAMRD=aux`, leaving `RAMWRT=main` for the write half; this is safe for
  Main page 1 blits and does not need 80STORE.
- **Aux0/DHGR path:** never use `80STORE+HIRES+PAGE2` with `$C073 != 0` from a
  process bank; if using it, enter from Main/LC with `SEI`, save 80STORE/PAGE2/
  HIRES/AN3 bits (`LDA $C018/$C01C/$C01D` 4 cycles each), force `$C073=0` (or
  use the Main page-1 stub pattern while preserving `$0180-$01D7` 88 B and
  `$FF2E` BANK_ID), restore `$C073`, display PAGE2, HIRES, AN3, 80STORE before
  `CLI`; accept that PAGE2 flips the displayed page while set. Prefer a
  bulkio-style bank0 copy under IRQs with explicit `$C073=0`/restore if writing
  aux0 without display-page flip (`RAMWRT` aux / `RAMRD` aux with `$C073=0`
  while executing from Main/LC or a Main page-1 stub).
- **Context switch:** preserve global display mode (PAGE2/HIRES/AN3/80COL) and
  only write `$C073`/ALTZP in the existing critical order; background
  processes run in their own banks, so their normal `$2000-$3FFF` writes land
  in their own bank and do not reach Main HGR page 1. Kernel buffers/copies
  must not target Main `$2000-$3FFF` while a graphics lease owns it; validate
  that `COPYIN/COPYOUT`, `BankCopy`, fork/exec, MLI/disk buffers, and driver
  buffers stay outside Main page 1/2 (currently `$A800-$B3FF`, `$B800-$B9FF`,
  KBSS `$0A00-$0FEF`, LC arena `$E200-$FEFF`). `BankCopy` uses `K_BOUNCEBUF`
  `$0A00`, not `$2000-$3FFF`, for bank-to-bank fork; fork/exec user-visible
  `$2000-$3FFF` copies are within process banks, not Main display RAM.
- **Console/ISR output:** while graphics is full-screen, any tty1/serial echo
  path that writes text page `$0400-$07FF` must be suppressed or redirected to
  the console store; otherwise IRQ-context tty output would either be invisible
  or, under 80STORE+PAGE2, corrupt aux text. Background daemons writing to
  their ttys must use stored consoles; their `$2000-$3FFF` process buffers are
  bank-local and safe. On owner SIGKILL/crash, reaper restores text mode and
  releases tty1/crtblank inhibit before any further output.

## 8. Costs, trade-off matrix, and phased recommendation

### Matrix

| option | 65C02 cycles / FPS (blit-only) | resident kernel bytes | RamWorks bank cost | userland ABI | stock 128K | IRQ/scheduler risk | complexity (PRs) |
|---|---|---|---|---|---|---|---|
| Text-only status quo | 0 graphics | 33,765 flat + current banks | 0 dedicated | unchanged | not supported by current multitasking direct kernel (1-bank limit) | low | 0 |
| Single-page HGR `$2000-$3FFF` + shadow in process bank | full 8K 98,649 cyc = **10.37 fps** max; 19 rows 15,048 = 67.98 fps blit-only; 48 rows 38,016 = 26.91 fps; VBL fits 5 rows only | flat must move ≥1,509 B (floor 512) / 2,024 B (keep 1,027 free) into LC island 1,075 B + B59 2,334 B + existing spans; new lease state ≥5–8 B + 24 B bitmap if in kernel + 6 B dispatch + stubs; flat floor 512 | 0 dedicated (shadow in owner bank); B59/LC consumed | same `/bin/*` unmodified; additive syscalls | impossible (direct multitasking needs 7/8 RamWorks banks; Wozix-128 spec only, aux0 occupied) | medium: bulkio IRQ window already proven; must move all `$2000-$3FFF` timer/sched/process state, sanitize 80STORE, preserve global video mode, suppress tty1 | 4–6 |
| Dual-page HGR `$2000`+`$4000` | 0 copy cycles; flip `STA $C054/$C055` = **4 cyc**; render-bound (60 Hz easy) | free both pages: main capacity 24,832 B → move ≥8,933 B zero-free, ≥9,445 B with floor 512, ≥10,472 B with 1,027 free; likely dedicated bank | 1 dedicated 64 KiB bank (process pool −1) or reclaim other storage | same `/bin/*`; internal banked relocations/trampolines | impossible | medium-high: large banked kernel, PAGE2 global flip preserved across IRQ/switch, no 80STORE needed | 8–12 |
| DHGR `$2000-$3FFF` Main+Aux0 (16-colour 140×192 / 560×192 mono) | 16,384 B = 2×8,192 = ~197,298 cyc = **5.18 fps** full; dirty rows ~1,584 cyc/row (19 rows 30,096 = 34.0 fps; 48 rows 76,032 = 13.5 fps); VBL fits 2 rows | same Main page 1 relocation ≥1,509/2,024 B + aux0 `$2000-$3FFF` freed by evicting VCS_C0/C1 (16,384 B stores total from `$2000-$5FFF` into 24,576 B nonvideo annex, repack/page alignment; 1,282 B left after 16,384 B of 17,666 B accounted slack) + DHGR API/state/validation | 0 mandatory dedicated; shadow/process bank; if dual DHGR pages, main+aux0 `$4000-$5FFF` also freed (32 KiB video) | same `/bin/*` if syscall ABI preserved; console store relocation internal | impossible; stock 128K has one aux bank, no RamWorks, aux0 is annex/process image | high: `$C073=0` Main/LC path, 80STORE/PAGE2 display coupling, AN3/80COL Rev B+, ISR/tty console, test matrix | 12–20 |
| Dedicated kernel RamWorks bank + Main trampoline (substrate) | cold calls ~20–40 cyc overhead; not for IRQ/hot paths; frees flexible main bytes | moves arbitrary cold code up to ~60 KiB/bank (minus stub), Main keeps stack/ZP/vectors/IRQ/buffers | 1 dedicated bank (64 KiB); floor 7/8 → 8/9 banks | same `/bin/*`; internal kbind rebuild | stock 128K no | medium-high: IRQ masked across bank code or bank-aware shim; `$C073` write strobe cost; no `$C073` readback | 2–4 plus relocations |
| Optional profile `maux-direct-gfx` | same as chosen HGR/DHGR row | two layouts: text-only 33,765 flat vs graphics relocated; both gated | same | same `/bin/*`; image must be chosen at boot/build | stock unchanged (no graphics) | medium (text-only users avoid graphics/relocation risk; profile drift risk) | +2–4 CI/image PRs |

### Phased recommendation

1. **Phase 0 — decision/gates (no guest changes in this task):** accept that
   HGR page 1 is the only affordable first target; keep DHGR behind an explicit
   Rev B+ hardware gate and console-store-eviction milestone. Record the RamWorks
   80STORE/PAGE2 correction and the display-PAGE2 coupling in MEMMAP/CONSOLE
   (documentation-only follow-up).
2. **Phase 1 — single-page HGR + ownership API (4–6 PRs):**
   - Relocate flat kernel to `$4000-$BFFF`, moving at least 1,509 B (target
    ≥2,024 B to preserve 1,027 B free, plus headroom for the new API bytes).
    Move cold, non-IRQ, non-I/O modules first to
     LC bank 1 island (1,075 B) and Bank 59 below `$BCB0` (2,334 B tmpfs) with
     explicit thunks/relocation records; leave LC bank 2's 321 B untouched
     unless necessary. If the move cannot preserve ≥512 B flat floor cleanly,
     stop and evaluate the dedicated-bank substrate before coding graphics.
   - Add `SYS_GFX_ACQUIRE/RELEASE/IOCTL` (6 B dispatch tables) and 5–8 B lease
     state; implement `GFX_REAP` in exit/SIGKILL/BRK paths; sanitize 80STORE at
     syscall/IRQ entry; restore text mode in fixed order; suppress tty1/crtblank
     while owned; keep Aux0 VCS stores untouched (HGR shadow lives in owner
     bank or a dedicated shadow bank).
   - Implement HGR shadow rendering in owner bank and `GFX_IOCTL_FLUSH` using
     the existing `BULK_VFS` engine (`BULK_MODE=$80` aux→Main) with dirty-row/
     span lists; expose VBL wait (`$C019` poll/timer tick) and document exact
     98,649-cycle full / 792-cycle row costs. Use SEI only around softswitch
     mode changes; let bulkio's IRQ protocol handle copy windows. Do not offer
     full-frame 60 Hz or tearing-free page-1 updates in Phase 1.
   - Add host gates for relocated ABI, ownership cleanup, softswitch sanitize,
     and an a2emu65/MAME (separate Agent 6 qualification) test matrix; delay
     merged PR until agent 6 qualifies multi-bank HGR visibility with
     background daemons.
   - Choose **unified kernel** if relocation preserves gates and cold modules
     fit existing bank slack; otherwise keep current image as text-only default
     and add a build-time `maux-direct-gfx` profile with duplicate gate/ROCK
     matrix (do not do boot-time selection within one image).
3. **Phase 2 — decide animation target before DHGR:**
   - If applications need tear-free >15–20 fps HGR, implement dual-page HGR
     (`$2000`+`$4000`, 4-cycle `$C054/$C055` flip) using the dedicated-bank
     substrate for the ≥9,445–10,472 B relocation; this is simpler and more
     useful than DHGR for most apps.
   - DHGR only after Phase 1 is qualified and console stores are successfully
     evicted/re-packed into nonvideo annex: implement Rev B+/AN3 probe, aux0
     page-1 reservation (`$2000-$3FFF`), bank0 copy path (no 80STORE+PAGE2 from
     process banks), DHGR palette/mode API, and tests; add dual-DHGR-page flip
     only if 32 KiB video allocation and console-store relocation both fit.
4. **Phase 3 — stock 128K / Wozix-128:** out of scope for this effort. Current
   direct Wozix is RamWorks multitasking (a2boot operational floor 7 banks/8
   with tmpfs; Wozix-128 Phase 2b is spec-only and keeps the process image in
   aux0 `$0800-$BFFF` while VCS/annex occupy aux0 `$2000-$5FFF`). Revisit only
   after a single-tasking Wozix-128 kernel and a non-aux0 process/store layout
   exist.

## 9. Proven / Tested / Trusted / Out of Scope

### Proven (host/source/gates in this task)

- Flat `MAUXPLAY.SYSTEM` is **33,765 B** at `$2000-$A3E4`; `$2000-$3FFF` and
  `$4000-$5FFF` are fully occupied by flat kernel (8,192 B each); flat free is
  1,027 B below `$A7E8`.
- `maux.a2k` is 110,592 B, 9 segments; LSEG/LSEG2/KSEG/`__init`/ZP free counts:
  156 B, 249 B, 72 B, 29 B, 3 B (gates above); LC island 3,021 B / 1,075 B
  free; B59 free 2,334 B tmpfs (2,314 plain), fixed ABI page 48 B, stack window
  800 B with 597 B worst chain.
- Aux bank 0 currently has 4×4,096 B VCS stores occupying `$2000-$5FFF`;
  console `tty4.s` store addresses `VCS_C0=$2000`, `C1=$3000`, `C2=$4000`,
  `C3=$5000`; other annex objects have exact addresses in §1.3.
- Moving the flat kernel to `$4000-$BFFF` overflows 32 KiB by 997 B; needs
  ≥1,509 B moved for 512 B floor, ≥2,024 B to preserve 1,027 B free; dual-page
  HGR needs ≥8,933/9,445/10,472 B moved for zero/floor/1,027 free.
- Exact bulkio island cycles measured on `a2emu65`: 8,192 B aux→Main =
  **98,649 cycles callee** (98,735 total with driver), 40 B = **792 cycles
  callee** (827 driver, 733 copy work beyond zero-call), steady x4 = 11.75
  cycles/B; breakdown and FPS ceilings above.
- NTSC frame budgets: 17,030 cycles/frame, 4,550-cycle VBL, 12,480 active
  cycles; full 8,192 B copy = 10.37 fps max, 21.7× VBL; ≤5 full 40 B rows fit
  VBL.
- All symbols/addresses cited from `kbind.h/inc`, `direct.map`, `direct.lbl`,
  `b59.map`, `bank1.lbl`, `mm.annex.equ`, `tty4.s`, `sched.s`, `timer.s`,
  `entry2.s`, `bulkio.s`, `bank1_bulk.inc`, `hgrrow.inc` are from the witness
  build at `90bdd93a`; kernel/boot paths match base `f75bb5c8`.

### Tested (in-repository evidence, not rerun here)

- MAME/qualification reports A2-4150 (gh#191) and A2-4142/A2-4149: RamWorks
  `$C073` routes CPU aux writes (including 80STORE+PAGE2) to selected bank,
  scanner reads aux bank 0; 80-col N8 gate would lose prompt without `$C073=0`
  forcing; `woz_dlores` uses Main page-1 stub + BANK_ID, avoids 80STORE+PAGE2.
- Existing host/emulator gates: `check-play80n` tests 80STORE bracket and N8
  aux writes; `check-fork` sabotages 80STORE bracket; `check-lc-map`,
  `check-bank1-map`, `check-banked-kernel-abi` pass on the witness build;
  `a2emu65` copy-engine microbench (this task) verifies exact bytes and
  deterministic cycles.
- `dhgrtest.s`/`dhgr.s`/`dhgr-rev-a-b.md` documented Rev A/B behavior, page-1/
  page-2 DHGR switch sequences, 16-colour bars; `dhgr.s` uses page 2 Main+Aux
  `$4000-$5FFF`, `RAMWRTOFF/ON`, `CLR80STORE`, `SETAN3`.

### Trusted (hardware behavior not directly measured in this task)

- Real Enhanced //e silicon video scanner always reads Aux Bank 0 and Main,
  independent of `$C073`/RAMRD/RAMWRT/80STORE; RamWorks III/4M implements
  `$C073` selected-bank routing for 80STORE+PAGE2 and hard-wires scanner to
  bank 0. Marked Trusted for physical hardware; MAME ramworks3 evidence is
  Tested.
- Rev A //e cannot generate DHGR (no AN3/7-MHz gating); Rev B+/IIc/enhanced
  AN3 behavior and exact 16-colour palette/scanout timing are per hardware
  documentation/`dhgr-rev-a-b.md` and `dhgr.s` backlog E7; no physical
  calibration was performed here.
- `$C019` VBL timing (65 cycles/line, 262 lines, 70 blanking lines = 4,550
  cycles) and 60 Hz/59.9 Hz timer relationship are standard NTSC/Apple IIe
  assumptions; no MAME/hardware run was performed in this task.
- Real RamWorks power-up pattern/annex clearing and stock 128K aliasing are
  documented in KFIX11/A2-1193; no hardware was touched.

### Out of Scope

- Any kernel/guest/firmware/RTL code change, image build, flashing, MAME run,
  hardware access, git-host PR, or commit beyond this documentation file.
- Implementing the graphics API, relocating the kernel, evicting VCS stores,
  stock-128K Wozix-128 implementation, WPU offload acceleration of blits, or
  physical display/colour calibration. Those require separate authorized tasks
  and Agent 6/10 qualification.
