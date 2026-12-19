# M7+ Minix v2 Native VFS — Architecture & ProDOS Replacement Design Spec

- **Status:** draft for owner review (HOST-only design; no code, no MAME).
- **Decision baked in:** M7+ standardizes on **Minix v2** (`mkfs.minix -2 -n 30`,
  magic `0x2478`). Minix v1 and custom formats are out of scope.
- **Source pins:** maux kernel audited at **v1.0 `599db109`** (the
  `os/maux/build.sh` pinned commit; audited via the populated
  `third_party/src/maux` clone — git-ignored build artifact, read-only for this
  spec). Base tree: `integ-rc8` (`a2cacdba`). Branch:
  `docs/a2-538-m7-minix-v2-vfs-design`.
- **Conventions:** all `$`-numbers are hex. "MLI" = ProDOS 8 Machine Language
  Interface (`JSR $BF00`, call number inline, param block address inline).
  MLI numbers below are cross-checked against `inc/sc.file.equ` in the pinned
  maux source (e.g. `SYS_OPEN equ $C8 ;MLI OPEN`).

## 1. Exact ProDOS MLI audit — every call maux makes today

### 1.1 Method

Every direct MLI invocation is `jsr MLI` + inline `dfb <call>` (+ inline `da
<params>`). Grep over `src/kernel/*.s` at the pinned commit finds direct call
sites in exactly **4 files**: `procmli.s` (22 sites), `procdev.s` (2),
`mli.s` (1 boot-time), `kbye.s` (0 direct — both hits are comments citing the
`PMLI_ONLN_CL` wrapper; verified by reading the context). `procmli2.s`
(fd-dup2 factoring) and `procmli3.s` (read/write brokers) make no direct MLI
calls — they broker through the wrappers below. `process.s`, `entry.s`,
`byelaunch.s` likewise call the `PMLI_*` wrappers, never MLI directly. QUIT is
synthesized, not `jsr MLI` (see 1.3).

### 1.2 Complete call inventory

| # | ProDOS call | Wrapper(s) in `procmli.s` | Kernel callers (via wrapper) | Minix v2 VFS equivalent | Coupling flag |
|---|---|---|---|---|---|
| $C0 | CREATE | `PMLI_CRT_CALL` | file create paths (`procfd*`, spawn) | `vfs_create` (dir insert + inode alloc) | name encoding: ProDOS `BIN $06` type/auxtype → Minix `mode`+x-bit (see 1.4) |
| $C1 | DESTROY | `PML_DSTRY_CLL` | unlink paths | `vfs_unlink` (nlinks--, free @ 0) | — |
| $C2 | RENAME (same-dir only) | `PMLI_RNM_CALL` | rename paths | `vfs_rename` (same-dir fast path; cross-dir = link+unlink) | ProDOS restricts to same dir; VFS must decide: keep restriction (simpler) or full rename |
| $C3 | SET_FILE_INFO | `PMLI_SFI_CALL` | chmod/utime-ish paths | `vfs_setattr` (mode bits, mtime) | ProDOS file-type/auxtype have no Minix twin — mapping table required (1.4) |
| $C4 | GET_FILE_INFO | `PMLI_GTF_CALL`, `PMLI_GFI_CALL` (+ raw `$C4` site) | stat paths | `vfs_getattr` | same mapping table, reverse direction |
| $C5 | ON_LINE | `PMLI_ONLN_CL` (+ raw sites), `mli.s:79` boot | volume online/poll, `kbye` RAM-disk detect | **deleted** — no VFS equivalent; volume presence becomes SmartPort status (`$00`) at mount | boot-time VCB clear (`mli.s:79-83`) goes away with ProDOS |
| $C6 | SET_PREFIX | `PMLI_SPFX_CL` | cwd/prefix paths | `vfs_chdir` (per-process cwd inode, not a global prefix) | semantic shift: ProDOS has ONE global prefix per volume; Unix needs per-process cwd — fork/spawn must inherit it |
| $C7 | GET_PREFIX | `PMLI_GPFX_CL`, `PMLI_GPFX2_CL` | getcwd paths | `vfs_getcwd` (walk `..` to root) | needs `..` entries maintained at mkdir time |
| $C8 | OPEN | `PMLI_OPEN_USR`, `PMLI_OPN_CALL`, `PMLI_UNPK_CL` | all open paths | `vfs_open` (dir lookup → inode → fd table) | refnum model (below) |
| $CA | READ | `PMLI_RD_CALL` | read broker (`procmli3.s`) | `vfs_read` (zone walk + block cache) | — |
| $CB | WRITE | `PMLI_WR_CALL` | write broker (`procmli3.s`) | `vfs_write` (alloc zones on extend) | ProDOS sparse/extend semantics differ — define extend-on-write now |
| $CC | CLOSE | `PMLI_CLS_CALL` | close/dup2/close paths | `vfs_close` (drop fd, iput) | close-on-exec + dup2 refcounting already factored (`procmli2.s`) — keep |
| $CD | FLUSH | `PMLI_FLSH_CL` | fsync-ish paths | `vfs_fsync` (flush dirty cache banks for the inode) | new: Minix needs explicit dirty tracking per cache bank |
| $CE/$CF | SET_MARK/GET_MARK | `PMLI_SMARK_CL`, `PMLI_GMARK_CL` | lseek paths | file offset in the open-file description (no I/O) | trivial |
| $D0/$D1 | SET_EOF/GET_EOF | `PMLI_SEOF_CL`, `PMLI_GFI_CALL`-adjacent `$D1` site | truncate/stat paths | `vfs_truncate` / `i_size` | SET_EOF grow = zero-fill (zone alloc); shrink = zone free |
| $80/$81 | READ_BLOCK/WRITE_BLOCK | `PMLI_RDBLK_CL`, `PMLI_WRBLK_CL` (`procdev.s:505-522`) | block-device layer (`kdevblk.s`, lazyfree) | **replaced 1:1 by the SmartPort driver** (section 3) — this is the VFS bottom half | single most important coupling: every disk byte already funnels through here |
| $65 | QUIT | **none** — synthesized trampoline (`byeres.s:400-430`) | shutdown/BYE (`byelaunch.s`, `procbye.s`, `kbye.s`) | `vfs_shutdown` (sync cache → SmartPort eject/hang) — then reclaim LC (section 4) | QUIT copies `$D100-$D3FF` and never returns; the VFS replacement must preserve the never-returns contract |

Notably absent: no direct `GET_TIME`/`SET_TIME` (`$82`/`$83`) in kernel MLI
sites — the clock comes from elsewhere (FujiNet `APETIME` on real hardware;
see 3.4). No `SET_FILE_INFO`-adjacent ioctl surface beyond the table above.
All 22 `procmli.s` wrappers run the interrupt bracket (`cli` … `jsr MLI` …
`sei`, `K_NOSWITCH` held) — the VFS must preserve the "no scheduling inside
block I/O" contract (see 5.3, risk R3).

### 1.3 Non-obvious couplings (flagged per brief)

- **SYS_SPAWN binary loading:** `procspawn*.s` + `spawnbl.s`/`spawnpl.s` load
  `BIN ($06)` *or* `SYS ($FF)` images at the aux-derived address, checked by
  `PRC_CHK_BASE` against `LOAD_BASE $0800` (`mm.procbank.equ:20`) and
  `PRC_BRK_LIM` (`mm.procbnk2.equ:153`); anything else is `ERR_NOEXEC`.
  Minix inodes carry no file type, but they do carry the load address
  (see §1.4): the loader rule is "regular file with any execute bit, loaded
  at its `gid` exactly where today's kernel uses aux — no `0` → `$0800`
  substitution (withdrawn A2-593, see §1.4: aux 0 is refused today, so
  `gid` 0 is refused identically)" plus an optional `#!`-style magic check. The `P13` chunked cold-load preemption is orthogonal to the
  filesystem — it preempts the *loader loop*, so it survives unchanged as
  long as `vfs_read` is restartable mid-file (required: read must be
  re-entrant per fd offset).
- **Pipes/TTYs vs disk refnums:** refnums are already abstracted — `procfd.s`
  routes non-disk fds around the MLI wrappers (`FD_DEV_BASE` exemption), and
  `procmli2.s` documents the device refcount exemption. The VFS therefore only
  ever sees disk fds. Keep the exemption; do not renumber fd classes.
- **`K_NOSWITCH` + interrupt bracket:** every wrapper holds off the scheduler
  across the call. The SmartPort driver + VFS lookup path must likewise be
  non-preemptible (or preemption-safe by design) — a context switch mid-`vfs_read`
  with a half-filled cache bank is the M7 equivalent of the bug the bracket
  was built to prevent.
- **BYE/QUIT never returns:** `byeres.s` builds `JSR $BF00 / $65 / params` at
  `$0100-$0107` and jumps into it, ending in a self-`JMP`. The Phase-5 eviction
  must keep a resident shutdown stub somewhere QUIT cannot stride over (see 4.2).

### 1.4 ProDOS metadata → Minix mode mapping (normative for `cmd/a2minix import`)

| ProDOS | Minix v2 | Rule |
|---|---|---|
| file type `$06` (BIN) + aux = load addr | `0100755` (regular + x) | x-bit = executable (Unix semantics); load address goes to `gid`, see below |
| file type `$04` (TXT) | `0100644` | sequential read hint, no x |
| file type `$FF` (SYS) | `0100755`, uid 0 | system binaries; x-bit = executable, NOT a `$2000` load marker — the ProDOS SYS `$2000` convention does not transfer as a convention, because the address itself transfers in `gid` |
| directory `$0F` | `0040755` (+`..` maintenance) | — |
| locked bit | clear write bits (`0100444`-family) | reversible: re-lock on export |
| creation/mod dates | `ctime`/`mtime` (`atime` = import time) | ProDOS date format → Unix epoch at import |
| aux type | stored verbatim in `gid` (any file type) | no longer dropped; `import -v` still logs the value. Rationale in "Load addresses" below |

**Load addresses (normative, corrects the A2-583 fixed-`$0800` rule;
A2-593 removes the `gid == 0` → `$0800` substitution added in A2-585).**
`gid` ≡ the ProDOS aux, verbatim, for every file. The loader uses `gid`
exactly where today's patched kernel uses aux (`maux-patched`
`src/kernel/procspawn3.s` S9 L3b, lines 86–99: BIN `$06`/SYS `$FF`
type gate → `ERR_NOEXEC` otherwise; aux copied to `PRC_LOADADR`
verbatim, lines 92–95; `PRC_CHK_BASE`, lines 31–40, requires
`LOAD_BASE` (`$0800`) ≤ addr < `PRC_BRK_LIM`, lines 15–29 — below the
floor or at/above the ceiling → `ERR_INVAL`, lines 96–99). There is **no**
`0` → `$0800` substitution: `gid` 0 is refused with `ERR_INVAL` exactly
as aux 0 is today. (The kernel's only `$0800` fallback is when GFI
itself fails and the metadata is unreadable, lines 76–84 — "load at the
floor as every image did before L3b" — not a `gid == 0` rule.)
- On import, the aux type is stored verbatim in the inode `gid` field
  (a2-590 implements this; GFI reports it verbatim, including 0).
  Verified on the reference disk: all 121 BIN carry aux `$0800`; all
  4 SYS (`/PRODOS`, `/MAUX.SYSTEM`, `/DELTEN.SYSTEM`, `/TENANT.SYSTEM`)
  carry aux `$2000`; non-`$0800` BIN auxes also exist (`/KSEG` `$D400`,
  `/LSEG` `$1300`). Every one of these would load at the wrong address
  under a fixed-`$0800` rule, so that rule stays withdrawn.
- Concrete fail-closed example (A2-592 probe of `maux-unix.po`,
  sha256 `37d9f782…`): two BIN files carry aux 0 — `/BYERES` (768 B)
  and `/DEMO/BYTES` (36 B). Today's kernel refuses them (`PRC_LOADADR`
  0 fails the `LOAD_BASE` floor → `ERR_INVAL`); on Minix they import
  with `gid` 0 and are refused identically. A `gid == 0` → `$0800`
  substitution would start launching them — a behavior change that
  loses fail-closed, so it is withdrawn (overturns the A2-585/A2-592
  claim that the substitution was "required" for these files to load:
  they do not load today).
- Why `gid`: uid/gid are pinned to 0 per A2-538 Q3 (single-user builds),
  so the field is free; no format change; both `a2minix fsck` and real
  `fsck.minix` ignore gid values (patched test images with gid `$2000`
  pass both checkers clean). Byte-exactness is untouched — only metadata
  changes. **Correction (A2-590/A2-592, retained):** the Go mkfs already
  wrote gid 0 on fresh inodes — the `$FFFE`-looking bytes near image
  offset 2048 are the zone bitmap's set padding bits, not an inode. The
  raw root inode at offset `(2+imap+zmap)*1024` carries `gid $0000`
  (raw-byte test `TestMkfsFreshInodeGidZero`).
- Round trip: `GET_FILE_INFO` reports `gid` verbatim as the aux type —
  including `gid == 0` for native-created files (A2-590 reports 0, and
  the host test asserts it). No reporter-side mapping.
  **(correction chain:** A2-592 noted the old parenthetical "(`gid == 0`
  reports `$0800`)" contradicted "verbatim"; A2-593 removes the loader-side
  default as well — neither layer substitutes.)

## 2. Exact Minix v2 (`0x2478`, `-2 -n 30`) on-disk & SmartPort mapping spec

### 2.1 Constants (normative)

Magic `0x2478` (little-endian bytes `78 24` at superblock offset 16).
`mkfs.minix -2 -n 30`: version 2, max filename 30. All multi-byte fields
little-endian.

### 2.2 Superblock (block 1, 1024 B; only the first 28 B are defined)

| Offset | Size | Field | Value / rule for our images |
|---|---|---|---|
| 0 | u16 | `s_ninodes` | set by mkfs; `fsck.minix` cross-checks |
| 2 | u16 | `s_nzones` | total zones on the volume |
| 4 | u16 | `s_imap_blocks` | inode-bitmap blocks |
| 6 | u16 | `s_zmap_blocks` | zone-bitmap blocks |
| 8 | u16 | `s_firstdatazone` | first data zone (norm: old-style 1 KiB zones) |
| 10 | u16 | `s_log_zone_size` | **0** (1 KiB zones — required; no 2/4/8 KiB zones on 8-bit) |
| 12 | u32 | `s_max_size` | max file size |
| 16 | u16 | `s_magic` | **`0x2478`** |
| 18 | u16 | `s_state` | `1` = clean (set by fsck/shutdown; `0` = mounted-dirty) |
| 20 | u32 | `s_zones` | total zones (32-bit twin of `s_nzones`) |

Zone 0 is the boot block (reserved, never allocated). Zone 1 is the superblock.
Bitmaps follow, then the inode table, then `s_firstdatazone`.

### 2.3 Inode (64 B, v2 — `uint16_t mode, nlinks, uid, gid; uint32_t size, atime, mtime, ctime, zone[10]`)

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | u16 | `mode` | file type + `rwx` bits; x-bit = executable (Unix semantics, NOT "load at $0800" — see load-address rule in §1.4) |
| 2 | u16 | `nlinks` | directories maintain (mkdir `..` bumps parent) |
| 4 | u16 | `uid` | 0 for system files; single-user builds may pin 0 |
| 6 | u16 | `gid` | load address for executables (aux verbatim on import; 0 is refused `ERR_INVAL` at spawn, exactly as aux 0 is today — no `$0800` substitution, A2-593); ignored for non-executables; never checked by fsck |
| 8 | u32 | `size` | `i_size`; truncate updates + frees zones |
| 12/16/20 | u32 | `atime/mtime/ctime` | `atime` updates are cache-writeback-batched (no per-read I/O storm) |
| 24 | u32×7 | `zone[0..6]` direct | 7 KiB covered directly |
| 52 | u32 | `zone[7]` single-indirect | 256 zones = 256 KiB |
| 56 | u32 | `zone[8]` double-indirect | 256×256 zones (never fully used on 8-bit; supported by construction) |
| 60 | u32 | `zone[9]` triple-indirect | accepted but never allocated by our mkfs (cap: flag oversize) |

Max usable file on a 4 MiB RamWorks-backed volume is volume-bounded long
before indirect depth matters; the driver implements single-indirect fully and
double-indirect structurally (shared walker, depth-parameterized).

### 2.4 Directory entry (32 B: `uint16_t ino; char name[30]`)

- `ino == 0` = free slot (compaction is NOT required; linear scan is fine at
  32 entries/zone).
- Names are NOT NUL-terminated when exactly 30 chars; compare with `memcmp` +
  stored length. The VFS must never `strcpy` a dirent name.
- Every directory contains `.` and `..` (written by `vfs_mkdir`, verified by
  `fsck.minix`); root `..` == root.

### 2.5 1 KiB zone ↔ 2×512 B SmartPort block mapping (normative)

- Zone `z` (1 KiB) = SmartPort blocks `2z` and `2z+1` (512 B each), low half first.
- The driver NEVER issues a 1 KiB transfer: two 512 B SmartPort `READ` (`$01`)
  calls to fetch, two `WRITE` (`$02`) calls to store. (The `$80`/`$81` codes are
  the *ProDOS MLI* block calls being replaced, not SmartPort numbers.)
- Atomicity rule: a zone write completes only after BOTH halves verify; on
  failure of the second half the zone is marked suspect and the VFS retries the
  pair (higher layers see either old or new zone, never a half — enforced by
  write-ordering, not by hardware).
- Block bounds rule (A2-550 finding 4 — normative): the VFS MUST bound every
  block number by the superblock (`s_zones`) before issuing I/O. Firmware does
  not enforce the device size (MAME-confirmed: a2sd accepted block 65,535 on a
  65,535-block image). `mx_zone_at` and every `read_blk512`/`write_blk512`
  call site clamps or rejects `zone >= s_zones`; the bitmap allocator never
  hands out out-of-range zones by construction, and the check is the backstop
  for hostile images.

### 2.6 SmartPort entry protocol (normative for the driver)

- Entry: the SmartPort entry point is `$Cn00 + ($CnFF) + 3`, where `n` =
  slot+8 (A2-550 MAME-confirmed: a2sd resolves to `$C775`; the 3-byte dispatch
  header at `$Cn00` jumps past the `$CnFF` Pascal entry — do NOT `JSR $Cn00`
  directly). The driver passes the standard SmartPort parameter block (call
  number, unit number, buffer pointer, block number).
- Call numbers used: `STATUS $00`, `READ $01`, `WRITE $02`. `FORMAT`/`INIT`/
  `CONTROL` are never issued by the VFS.
- Unit numbering: unit 0 is the SmartPort **host** (STATUS reports the device
  count); **devices start at unit 1** (A2-550 MAME-confirmed). The driver takes
  the unit from the mount table (Phase 0: unit 1 of slot 7 = Minix v2 root;
  multi-unit in Phase 2). Corrects the earlier "unit 0 = first drive" wording.
- Compatibility set (must-boot on all): **A2SD, A2Pico, A2FPGA, CFFA3000, Floppy
  Emu (SmartPort mode), FujiNet**. Common denominator: STATUS/READ/WRITE with
  512 B blocks; FORMAT/INIT are never issued by the VFS (provisioning is a host
  task via `cmd/a2minix` + `acx`).
- FujiNet specifics: Unit 1 = ProDOS `CONFIG`/boot volume (unchanged through
  Phase 4); Unit 2 = Minix v2 root. Clock: FujiNet `APETIME` seeds the VFS epoch
  at mount (no kernel GET_TIME MLI site exists to preserve — verified absent in
  1.2, so no caller breaks when time comes from the mount path instead).

## 3. RamWorks 64-bank memory budget & Language Card reclaim plan

### 3.1 Budget (normative ceilings)

Physical limit: **64 banks = 4 MiB** (RamWorks IIII). The VFS venture gets:

| Banks | Use | Size |
|---|---|---|
| 1 | VFS code + inode table + fd table (resident) | 64 KiB |
| 2–4 | LRU block cache (2 banks min, 4 max) | 128–256 KiB |
| 0 | SYS_POOL, 47 process banks, kernel segments | untouched, zero conflict |

Rules: the cache never exceeds 4 banks even under pressure (evict, don't
grow); the inode table lives in the VFS bank (never in cache banks, so `iput`
never deadlocks against eviction); `SYS_POOL` boundaries are not moved by any
phase. Total VFS footprint: **192–320 KiB** (4.7–7.8% of 4 MiB).

### 3.2 Bank indices

Exact RamWorks bank numbers for the VFS bank + cache banks are a **Phase 0
measurement**: they must be chosen against the live `SYS_POOL`/process-bank map
on the bench (a wrong pick collides with process banks — silent corruption, no
clean failure). Phase 0 deliverable: a printed bank map + a boot self-test that
halts with the colliding bank number if the map drifts.

### 3.3 Language Card reclaim (Phase 5)

ProDOS 8 occupies Language Card RAM today (kernel + `$BF00-$BFFF` global page
semantics the whole tree assumes). After Phase-4 cutover nothing calls MLI, so
Phase 5 evicts ProDOS and reclaims **~10–12 KiB** of LC RAM for VFS use (exact
figure: measured at eviction time against the live map, recorded in the Phase 5
report — this spec does not hard-code it because the maux LC layout is
version-pinned, not architectural).

LC reclaim preconditions (all must hold):
1. `vfs_shutdown` (sync + Superblock `s_state=1`) proven on every boot path,
   including the BYE path that previously issued bare QUIT.
2. A resident shutdown stub lives OUTSIDE the reclaimed region (the QUIT
   never-returns contract from 1.3 is preserved: the stub syncs, marks clean,
   and hangs — it must not live in memory that is itself being reclaimed).
3. No MLI-shaped call remains reachable: re-run the 1.1 grep (`jsr MLI` +
   `dfb $65` synthesis) over the tree and require zero hits outside the stub.

### 3.4 `pdcp` — post-eviction ProDOS reader

After eviction, secondary ProDOS `.po` volumes (data interchange, legacy tools)
are still readable via the **`pdcp`** userland tool: read-only ProDOS directory
walk + file extract, speaking raw SmartPort STATUS/READ against any unit (it
reuses the 2.6 driver, never MLI). Write support is explicitly out of scope for
M7 (prevents split-brain between the Minix root and legacy volumes).

## 4. Phase plan 0–5

- **Phase 0 — measurement & contract (HOST-only, Flash):** bank map + LC map
  measured on the bench; `cmd/a2minix` CLI + Go package contract frozen (4.1);
  `fsck.minix` oracle wired into CI. No 6502 code.
- **Phase 1 — host VFS core (HOST-only):** `cmd/a2minix mkfs/import/ls/cat/stat`
  + in-Go Minix reader used by `import -v` to verify its own output; every image
  `fsck.minix`-clean.
- **Phase 2 — 6502 read path:** SmartPort driver (2.6) + read-only
  `vfs_open/read/close/getattr` against host-built images; MAME-gated by
  byte-compare vs `cmd/a2minix cat`.
- **Phase 3 — 6502 write path:** `create/unlink/write/truncate/mkdir`, dirty
  cache writeback, `vfs_fsync`; MAME-gated by round-trip + `fsck.minix`-clean.
- **Phase 4 — cutover:** ProDOS MLI call sites flipped to VFS one family at a
  time (file ops → dir ops → block layer last); dual-mount CI (same workload on
  ProDOS and Minix, diffed).
- **Phase 5 — eviction:** LC reclaim + `pdcp`, gated by the three preconditions
  in 3.3.

### 4.1 `cmd/a2minix` contract (normative for Flash)

```
a2minix mkfs   -2 -n 30 -i <inodes> [-z <zones>] <image>   # images/mkfs only
a2minix import [-v] <manifest> <image>                    # ProDOS→Minix per 1.4 table
a2minix ls     [-l] <image> <path>
a2minix cat    <image> <path>
a2minix stat   <image> <path>
a2minix fsck   <image>                                    # MUST agree with fsck.minix
```

Go package: `internal/a2minix` exposes `Mkfs`, `Import`, `Open(image) (fs, err)`,
`fs.Ls/Cat/Stat`, `fs.Fsck() error`. Rules: `Fsck()` runs the same checklist as
`fsck.minix` (magic, bitmaps vs allocation, `..`/nlinks, dirent hygiene) and the
CI gate fails the build if `a2minix fsck` and `fsck.minix` disagree on ANY
fixture image. `import -v` logs every aux-type value as it stores it in `gid`
(1.4) — silent metadata loss is a defect. Manifest `import` of a file with
any execute bit and no `aux_type` field MUST fail the import with the line
number (A2-593 tool policy, recommended over defaulting to `$0800`):
an executable without a stated load address is a manifest bug, and every
other layer here fails closed (loader `ERR_INVAL` on `gid` 0; SET_FILE_INFO
`$53` until `VFS_SETATTR` exists) — the tool must not be the one place that
guesses. Verified breakage-free: the only in-repo exec manifest line
(`test-minix-ro-vfs.sh`, `/bin/hello 0755`) already carries explicit
`0x2000`; the P13 and E2E manifests use non-exec modes and are unaffected.
`$0800` remains the conventional value for authors to write explicitly.

## 5. Risks & open questions (owner review)

- **R1 — 204 B-class headroom pressure:** `msh.bin` sits 204 B under `$BE00`
  (A2-530). The VFS grows the kernel side; any growth must be measured against
  that ceiling in Phase 2, not discovered at link time.
- **R2 — Scheduler interaction (K_NOSWITCH):** the 1.2 bracket exists because a
  switch mid-ProDOS-call corrupts it. The VFS+driver must define its own
  non-preemption points; audit `sched*.s`/`sched.equ` in Phase 0 (not covered by
  this MLI-scoped spec).
- **R3 — Write-ordering without hardware atomicity:** the 2.5 pair-write rule
  is ordering, not atomicity; a power cut between halves leaves a torn zone.
  Acceptable for M7 (same exposure class as ProDOS today) — but `import` must
  fsck-verify, and Phase 4 needs the torn-zone story written down.
- **Q1 — Cross-directory rename:** keep the ProDOS same-dir restriction or
  implement full rename? (Recommendation: keep the restriction through M7;
  revisit post-eviction.)
- **Q2 — `atime` granularity:** writeback-batched (spec) vs disabled entirely?
  (Recommendation: batched; revisit if cache pressure shows atime writes
  dominating.)
- **Q3 — Single-user uid/gid:** pin 0/0 in Phase 1–3, or model users from the
  start? (Recommendation: pin; multi-user is out of M7 scope.)
- **Q4 — `pdcp` write support:** confirmed out of scope — ratify.
- **Q5 — Exact VFS/cache bank numbers:** Phase 0 bench measurement (3.2) —
  confirm the bench slot for this work.

## Host tool: `a2minix` write/export/diff (A2-630)

Beyond `mkfs`, `import`, `import-po`, `ls`, `cat`, `stat` and `fsck`, the host
tool now covers the operations Phase 3 verification needs:

```
a2minix export <image> <dir> [--manifest out]   extract the tree (+ import-format manifest)
a2minix diff   <imageA> <imageB|manifest>       tree diff; exit 1 on any difference
a2minix put    <image> <hostfile> <path> [--mode M] [--uid U] [--gid G]
a2minix mkdir  <image> <path> [--mode M]
a2minix rm     <image> <path>                   regular files and symlinks
a2minix rmdir  <image> <path>                   empty directories only
a2minix chmod  <image> <path> <mode>
a2minix chown  <image> <path> <uid> <gid>       gid is the ProDOS aux/load addr (A2-590)
a2minix ln     -s <image> <target> <path>
a2minix truncate <image> <path> <size>
```

Every write op refuses **before** it mutates when the image has too few free
zones or inodes, so a refused write cannot leak an allocated zone (a
post-op `fsck` stays clean), and every op runs `Fsck` before it exits.

`a2minix populate <image> <dir> [--dest D] [--mode M] [--exec-aux H]
[--aux H] [--uid U] [--mtime N] [--replace] [-v]` (A2-1191) stages a host
directory tree in one deterministic pass: the nodes are collected, then
written in lexicographic **image-path** order, so inode and block allocation
do not depend on the host directory order, mtimes or ownership. Regular
files keep their permission bits (setuid/setgid/sticky included) or take
`--mode`; their `gid` is `--aux`, or `--exec-aux` when they have an execute
bit (A2-590), and an executable with neither given is refused like `import`
(A2-593). Directories are created with the tree's own mode, an existing
directory is reused, an existing file or symlink is refused unless
`--replace`, symlinks are staged as symlinks, and any other file type (fifo,
device, socket) is refused by name. Every node gets `--uid`/`--mtime` (0 by
default) and the image is fsck'd once at the end. The direct-image builders
use it for `/bin`; the import format still carries the release files'
per-file aux types.

`export` writes an import-format manifest (one line per regular file:
`host_path dest_path octal_mode aux`). `mkfs` + `import` of that manifest
rebuilds the **file set** (paths, contents, sizes, modes and gids) byte for
byte; the import format has no uid or mtime field, so those are not carried;
directories and symlinks are recorded
as `# dir` / `# symlink` comments because the import format cannot express
them. `diff` compares two images, or an image against such a manifest.

Symlinks are Minix v2 `S_IFLNK` inodes whose data is the target. `fsck`
accepts them (the checker previously faulted on any non-regular, non-directory
mode); the Bank-59 C VFS has no link resolution today, so a link read there
returns the target bytes as file data. Whether Phase 3 needs real link
semantics is a target-side question, not an on-disk-format one.
