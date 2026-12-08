# M7+ Phase 4: Bank-59 VFS ABI, ZP/Stack Isolation & `PMLI_*` Cutover Spec

- **Status:** normative interface definition (HOST-only). Parts of the far side
  do not exist yet: Agent 3's `spblk.s` / `blkcache_asm.s` (A2-550, accepted
  2026-12-08T05:16:27Z, still in flight) MUST be built against §2.2 of this
  document, not the reverse. Where the far side is undefined, this spec states
  the contract it must satisfy.
- Parent specs: [minix-v2-vfs.md](minix-v2-vfs.md) (on-disk format),
  [minix-v2-phase0-bank-sched-audit.md](minix-v2-phase0-bank-sched-audit.md)
  (bank map 59–63, `K_NOSWITCH` contract, 329 B flat budget).
- Measured inputs: VFS core `-Oz .text=25752 .rodata=3 .bss=0` (A2-547);
  `mx_fs_t` ≈ 4.2 KiB (4 × 1032 B cache slots + ~40 B header); flat ceiling
  `$A69F` / `PT_HOLD $A7E8` / 329 B free.

## 1. Bank-59 memory map & llvm-mos linker layout

Bank 59 is 64 KiB; with `ALTZP=0` (`$C008`) the addressable window is
`$0200–$BFFF` (**48,640 B = 47.5 KiB**). `$0000–$01FF` (ZP + hardware stack)
and Language Card stay in Main RAM.

The layout below is the **measured LTO-linked layout** from A2-555
(`os/maux/vfs/bank59.ld`, `llvm-mos -mcpu=mos65c02 -Oz -flto`, image
`build/vfs/bank59_vfs.elf`), which supersedes the earlier unlinked
`$0200–$66FF` / 28 KiB estimate (that was a `-fno-lto` per-object sum, not a
linked image). The image is bounded only by the `$B800` stack, not by a fixed
28 KiB cap. Layout (all offsets absolute):

| Range | Size | Contents |
|---|---|---|
| `$0200–$0205` | 6 B | `.bank59_entry` — pinned downcall vector (`jsr __do_init_stack` / `jmp` the C body) |
| `$0206–$78E6` | 30,433 B | `.text` — LTO-linked RO+RW Minix core + mailbox dispatcher + all 14 opcode handlers (retained, not dead-stripped) |
| `$78E7–$7921` | 59 B | `.rodata` |
| `$7922–$8A73` | 4,434 B | `.data`/`.bss`: `mx_fs_t` (4 × 1 KiB cache + ~40 B header) + open-file table (32 × 8 B, §3) + 32 B ZP save area |
| `$8A74–$8A79` | 6 B | `.noinit` → image end `__bank59_end = $8A7A` |
| `$8A7A–$B7FF` | 11,654 B | Free headroom (uncommitted, below the stack) |
| `$B800–$BFFF` | 2 KiB | LLVM-MOS C software stack (grows down; `__stack = $C000`, `rc0`/`rc1` = SP — §1.1) |

Total committed: 34,938 B (`$887A`) of the 48,640 B window (71.8%); 11,654 B
free. `.bss` is non-zero on the linked object by design — all writable state
(`mx_fs_t`, fd table, ZP save) is reviewable line-by-line in the map.

### 1.1 Zero-page & hardware-stack isolation (normative)

- llvm-mos reserves 32 imaginary ZP registers `rc0..rc31` at `$00–$1F`
  (`__rc0 = 0x00` in `sdk/maux/llvm-mos/link*.ld`); `rc0`/`rc1` double as the
  C software stack pointer. These 32 bytes live in **Main RAM** (ALTZP=0) and
  are owned by whoever was running before the downcall — the active user
  process's compiler temporaries or the kernel's own.
- **Rule: `vfs_call` saves `$00–$1F` on entry and restores on exit, no
  exceptions.** Save area: 32 B inside Bank 59 `.data` (NOT kernel ZP, NOT the
  C stack — the stack pointer itself is being saved). Cost: 32 reads + 32
  writes per crossing (~100 cycles, negligible against a 512 B SmartPort
  transfer).
- The 6502 hardware stack (`$0100–$01FF`) is Main RAM under ALTZP=0 and is
  NEVER switched: both `ca65` (`JSR`/`RTS`) and llvm-mos (return addresses;
  llvm-mos keeps locals on its software stack, not the hardware stack) share
  it safely. Requirement: downcall depth (kernel → trampoline → Bank 59) must
  stay under ~64 bytes of stack at all times; the trampoline uses fixed
  Main-RAM locals, never pushes variable frames.
- `RAMRD`/`RAMWRT` (`$C002–$C005`) switch `$0200–$BFFF` only; `$C073`
  (RamWorks bank) selects Bank 59. Entry sequence saves `$C073` + RAMRD/RAMWRT
  state, exit sequence restores all three — a VFS call must never leak a bank
  setting into the caller (the silent-corruption class).

## 2. Bidirectional trampoline contract (≤ 160 B resident)

### 2.1 Downcall: `ca65` kernel → Bank 59 C VFS

- **Mailbox** (16 B, fixed Main-RAM address `$BF10–$BF1F`, inside the ProDOS
  global page region the kernel already treats as resident-but-neutral):
  byte 0 = opcode (`VFS_MOUNT`/`OPEN`/`READ`/`WRITE`/`CLOSE`/`CREATE`/`MKDIR`/
  `UNLINK`/`RMDIR`/`RENAME`/`STAT`/`TRUNC`/`SYNC`), bytes 1–15 = operands
  (inode numbers LE, sizes LE, path pointer into a caller-owned buffer —
  never into Bank 59, which the caller cannot see).
- **Discipline:** caller holds `K_NOSWITCH` across the downcall (extends the
  `procmli.s` bracket rule: the VFS critical section is load-bearing for the
  same reason ProDOS's was). Trampoline: save `$C073`+RAMRD/RAMWRT+`$00–$1F`
  → map Bank 59 → `JSR vfs_dispatch` → restore in reverse → `RTS` with
  carry set/clear + `A` = translated error byte (§3). The opcode table is a
  13-entry jump table at a fixed Bank-59 address (linker-pinned, checked by
  `check-kernel-budget`-style byte accounting).
- Path arguments: resolved by the *caller* (`mx_lookup` lives in Bank 59, but
  the path string lives in caller RAM — the C code reads it through the Main
  window before switching, or the caller passes a pre-split parent/name pair;
  exact split is a Phase-4 implementation choice, but double-fetch of the path
  across the switch is forbidden).

### 2.2 Upcall: Bank 59 C VFS → Main/LC SmartPort driver (contract for A2-550)

When `minix_rw.c` invokes `read_blk512`/`write_blk512` (or touches LRU cache
banks 60–63), `RAMRD`/`RAMWRT` map `$0200–$BFFF` to Bank 59 — the firmware at
`$Cn00` and any Main-RAM buffer are unreachable. Agent 3's `spblk.s` MUST
satisfy this contract (it is the normative side of A2-550, stated here because
A2-550 is still in flight):

- **Upcall stub** (resident, Main RAM or LC ≥ `$D000`, NOT in `$0200–$BFFF`):
  drops `RAMRD`/`RAMWRT` to Main (saving the Bank-59 mapping), runs
  `sp_read_blk512` / `sp_write_blk512` against the 512 B bounce buffer at
  `$8000–$81FF` in Bank 59's reserved region... — no: the bounce buffer must
  be addressable while mapped to Main. Correction: the 512 B bounce buffer
  lives in **Main RAM** (fixed, e.g. the `$9xxx` safe zone); the stub copies
  Bank-59 → bounce before the call and bounce → Bank-59 after (1024
  copy-loop bytes per zone, ~2 ms — acceptable against SmartPort latency).
  `blkcache_asm.s` (cache banks 60–63 traffic) uses the same bounce buffer
  under the same stub; concurrent upcalls are impossible (`K_NOSWITCH` is
  held for the whole downcall).
- Firmware rules the stub must obey: call `$Cn00` (never `$CnFF`), STATUS
  `$00` before first READ on a unit, never FORMAT/INIT; preserve `$C073` and
  `rc0`/`rc1` across the call (the C code resumes mid-expression).
- Returns to Bank 59 by restoring the saved mapping, then `RTS` into the C
  caller. Error convention: non-zero status byte → the C callback returns
  non-zero → existing `MX_EIO` paths handle it (no new error plumbing).

### 2.3 Byte budget (proving ≤ 160 B resident + mailbox vs the 329 B ceiling)

| Item | Bytes | Where |
|---|---|---|
| Mailbox (`$BF10–$BF1F`) | 16 | ProDOS global page (neutral) |
| Downcall stub (save/map/`JSR`/restore/`RTS`) | ≤ 64 | Main RAM (flat kernel) |
| Upcall stub (drop/call/copy/restore) | ≤ 48 | Main RAM or LC ≥ `$D000` |
| Bounce buffer (512 B) | 512 | Main RAM `$9xxx` safe zone (NOT against the 329 B — outside flat image) |
| ZP save area (32 B) | 32 | Bank 59 `.data` (NOT against the 329 B) |
| **Against the 329 B flat budget** | **≤ 128** | mailbox + downcall stub (upcall stub goes to LC when available) |

128 B < 329 B with ~200 B to spare — and after Phase-5 LC reclaim the whole
trampoline can migrate out of flat RAM entirely.

## 3. Open-file / refnum table & error translation (zero ABI break)

### 3.1 Refnum coexistence (normative)

- maux user fds: `0/1/2` reserved tty (indirection, never raw refnums);
  `3..$7F` disk files; `≥ $80` devices (`FD_DEV_BASE`, `sc.devfd.equ`).
  The kernel maps user fds → MLI refnums via a per-process fd table in the
  PCB (`sc.fd.equ`); MLI refnums start at 1.
- VFS fds occupy the **same `3..$7F` disk-file range** — no new fd class, no
  userland-visible change. Each PCB fd-table entry gains a backend tag bit
  (ProDOS refnum vs VFS open-file index; exact bit position is a Phase-4
  implementation choice constrained to keep entry size unchanged).
- The VFS open-file table (Bank 59 `.data`, 32 × 8 B: inode number + position
  + flags + refcount) is indexed by the tag; `0/1/2` and `≥ $80` paths are
  untouched. Dual-mount Phase 4: the SAME fd number space serves ProDOS files
  (old entries) and Minix files (tagged entries) with no userland difference.

### 3.2 Error translation (exact, no SDK changes)

maux file-call errors are RAW ProDOS MLI bytes (carry set + code in `A`;
`errno.krn.equ`: MLI's own codes are all ≤ `$5A`, maux-private codes live at
`$E0+`). The SDK's `__osmaperrno` (`sdk/maux/common/osmaperrno.c`) already maps
ProDOS bytes → `errno`, so the VFS returns bytes chosen to land correctly with
**zero SDK edits**:

| `MX_*` | ProDOS byte emitted | `__osmaperrno` result | Exact? |
|---|---|---|---|
| `MX_OK` | `$00` | 0 | yes |
| `MX_ENOENT` | `$46` (file not found) | `ENOENT` | yes |
| `MX_EEXIST` | `$47` (duplicate filename) | `EEXIST` | yes |
| `MX_ENOSPC` | `$48` (disk full) | `ENOSPC` | yes |
| `MX_EINVAL` | `$4D` (position out of range) / `$53` | `EINVAL` | yes |
| `MX_EIO` | `$27` (I/O error) | `EIO` | yes |
| `MX_ENOTDIR` | `$EC` (new, maux-private range) | *requires 1-line `osmaperrno.c` addition* | see below |
| `MX_EISDIR` | `$ED` (new) | *same* | see below |
| `MX_ENOTEMPTY` | `$EE` (new) | *same* | see below |
| `MX_EROFS` | `$EF` (new) | *same* | see below |

The four gap codes have no ProDOS equivalent that maps to the right `errno`
(the closest bytes, e.g. `$4B`, map to `EINVAL` in the existing table — reusing
them would be a silent mistranslation). The change is exactly four `case`
lines in `osmaperrno.c` mapping `$EC→ENOTDIR`, `$ED→EISDIR`, `$EE→ENOTEMPTY`,
`$EF→EROFS` (bytes chosen from the documented-free `$E0+` private range;
`$E0–$E5,$E7–$E9,$EB` are taken). Four added lines, zero changed lines: no
existing caller can observe any difference — that is the zero-ABI-break
argument, stated as a diff bound rather than a hope.

## 4. Open questions for owner/Agent 3 handshake

- **Q1:** Confirm A2-550's `spblk.s` entry points will be named
  `sp_read_blk512`/`sp_write_blk512` with the `(ctx, blk512, buf512)` C-callable
  convention, or rename §2.2 accordingly — one name must change, decide which.
- **Q2:** Bounce buffer exact Main-RAM address (`$9xxx` safe zone vs page-1
  `$0100` style): pick once the BankProbe-adjacent layout is frozen.
- **Q3:** Pre-split parent/name vs in-Bank-59 `mx_lookup` on caller buffers
  (§2.1): recommend pre-split (no double-fetch hazard), confirm.
- **Q4:** The 4-line `osmaperrno.c` addition needs an SDK-side owner (Agent 2
  integration or M7 Phase 4 work order) — file it so it is not discovered at
  link time.
