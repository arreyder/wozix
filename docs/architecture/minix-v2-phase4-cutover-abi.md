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
| `$0206–$8BDB` | 35,285 B | `.text` — LTO-linked RO+RW Minix core + mailbox dispatcher + all 14 opcode handlers (retained, not dead-stripped; A2-561 measured) |
| `$8BDB–$8C16` | 59 B | `.rodata` |
| `$8C16–$A16E` | 5,464 B | `.data`/`.bss`: `mx_fs_t` (4 × 1 KiB cache + ~40 B header) + open-file table (32 × 8 B, §3) + 32 B ZP save area + ABI growth headroom |
| `$A16E–$A175` | 7 B | `.noinit` → image end `__bank59_end = $A175` |
| `$A175–$B7CF` | 5,723 B | Free headroom (uncommitted; resident image must end at or below `$B7D0` — enforced by `ASSERT`) |
| `$B7D0–$B7EF` | 32 B | `bank59_zpsave` — FIXED ABI page, `NOLOAD`, never zeroed; shared address in `bank59_abi.inc` / `bank59_abi.h` (A2-561) |
| `$B7F0–$B7FF` | 16 B | `bank59_mbox` — FIXED ABI page, `NOLOAD`, never zeroed; shared address in `bank59_abi.inc` / `bank59_abi.h` (A2-561) |
| `$B800–$BFFF` | 2 KiB | LLVM-MOS C software stack (grows down; `__stack = $C000`, `rc0`/`rc1` = SP — §1.1) |

Total committed image: `$A175` end (A2-561 measured, `bin` 35,350 B), 5,723 B
free below the fixed ABI page. `.bss` is non-zero on the linked object by
design — all writable state is reviewable line-by-line in the map. The fixed
ABI page (`$B7D0`/`$B7F0`, `NOLOAD`, pinned by explicit address in
`bank59.ld`, asserted by `__bank59_end <= $B7D0`) is the contract the ca65
trampoline (A2-559) assembles against — see `bank59_abi.inc` /
`bank59_abi.h`, which must agree value-for-value (verified identical in
A2-564).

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

## 2. Bidirectional trampoline contract (no-LC split: page-1 windows + Bank-59 stubs + Main trampoline)

### 2.1 Downcall: `ca65` kernel → Bank 59 C VFS

- **Mailbox:** the 16-byte `bank59_mbox` object lives in Bank-59 `.noinit`
  (pinned, exported symbol; address recorded in the link map). The old fixed
  Main-RAM `$BF10–$BF1F` mailbox is **retired**: under `RAMRD`/`RAMWRT` = Bank
  59 that address resolves to Aux (inside the `$B800–$BFFF` C stack region),
  so C must never dereference it. Trampoline copies Main `$BF10–$BF1F` into
  `bank59_mbox` before `JSR $0200` (split mapping: reads Main, writes Aux)
  and copies it back after `RTS`. Byte 0 = opcode (`VFS_MOUNT`/`OPEN`/`READ`/
  `WRITE`/`CLOSE`/`CREATE`/`MKDIR`/`UNLINK`/`RMDIR`/`RENAME`/`STAT`/`TRUNC`/
  `SYNC`/`SEEK`); bytes 1–15 = operands (inode numbers LE, sizes LE, buffer
  lengths — never raw guest pointers, see below). `VFS_MOUNT` carries
  `dev_blocks` (device size in 512 B blocks, `0` = unknown) in `MXM_D0`
  (`$06–$09`), set by the trampoline from the SmartPort STATUS block count;
  the dispatcher forwards it to `mx_mount`/`mx_mount_rw`, which reject
  `s_zones > dev_blocks / 2` with `MX_EINVAL` before any further I/O
  (division first, so no `uint32_t` wraparound — A2-567).
- **Discipline:** caller holds `K_NOSWITCH` across the downcall (extends the
  `procmli.s` bracket rule: the VFS critical section is load-bearing for the
  same reason ProDOS's was). Trampoline: save `$C073`+RAMRD/RAMWRT+`$00–$1F`
  → map Bank 59 → `JSR vfs_dispatch` → restore in reverse → `RTS` with
  carry set/clear + `A` = translated error byte (§3). The opcode table is a
  14-entry jump table at a fixed Bank-59 address (linker-pinned, now including
  `SEEK`, checked by `check-kernel-budget`-style byte accounting).
- **Paths (C-driven bounded copy-in, not a pre-dispatch trampoline copy):**
  Bank-59 C code drives all transfers through `copy_in`/`copy_out` upcalls
  into page-1 flip-window stubs (A2-559 as built; §2.2), and C is suspended
  inside each upcall while
  the stub copies with split `RAMRD`/`RAMWRT`. Path strings are copied into a
  fixed Bank-59 buffer of 256 bytes plus the NUL, one byte or small chunk at a
  time, stopping at the NUL; no NUL within 256 bytes → `EINVAL` before any
  lookup. RENAME copies twice (or re-copies after the first is consumed).
  The same guest path is never fetched twice. Safety rules carried forward
  unchanged: no Main address is ever dereferenced by C, chunks are ≤ 512 B,
  and the translator-hook (`mx_mem_xlate_fn`) pass-through form is forbidden
  on the real target (host arena use only).

### 2.2 Upcall: Bank 59 C VFS → Main/LC SmartPort driver (contract for A2-550)

When `minix_rw.c` invokes `read_blk512`/`write_blk512` (or touches LRU cache
banks 60–63), `RAMRD`/`RAMWRT` map `$0200–$BFFF` to Bank 59 — the firmware at
`$Cn00` and any Main-RAM buffer are unreachable. Agent 3's `spblk.s` MUST
satisfy this contract (it is the normative side of A2-550, stated here because
A2-550 is still in flight):

- **Upcall stub (no-LC split, A2-559 as built — normative):** the LC-resident
  plan cannot fit: main LC has about **22 B free** before the Phase-5 ProDOS
  eviction (A2-559 ISR/LC audit), so no 579+ B RWCODE fits there. Adopted
  instead (Agent 0 decision): **page-1 flip windows** (`$0100–$01FF`, which
  stay unswitched under `RAMRD` while `ALTZP=0`; reuse maux's `COPYIN`/
  `COPYOUT` entry shape), **stub logic linked into the Bank-59 image**,
  **trampoline logic in Main RAM**, and a **512 B Main-RAM bounce buffer**
  held under `K_NOSWITCH`. The stub drops `RAMRD`/`RAMWRT` to Main (saving
  the Bank-59 mapping), runs `sp_read_blk512` / `sp_write_blk512` against
  the bounce buffer, and copies chunk-wise between the buffer and Bank 59.
  `blkcache_asm.s` (cache banks 60–63 traffic) uses the same stub;
  concurrent upcalls are impossible (`K_NOSWITCH` is held for the whole
  downcall).
- **Residency rule (Agent 0 correction — normative, unchanged in force):**
  any code that executes while `RAMRD` = aux (upcall stubs, chunk pump,
  mailbox copy-out) **cannot live in flat RAM below `$C000`**, because
  instruction fetch follows `RAMRD`. Page-1 (`$0100–$01FF`) satisfies this
  exactly the way the old `$9xxx` safe zone did, with the added benefit that
  maux's own `COPYIN`/`COPYOUT` already live there. Only code that flips
  `RAMWRT` alone may run below `$C000` outside a page-1 window.
- **Interrupt policy (Agent 0 decision, A2-559 as built):** SmartPort
  firmware calls run with **interrupts enabled** (`SP_MASK_IRQ=0` default;
  `=1` retained as an option); the driver refuses ALTZP/RAMRD/RAMWRT entry
  states, and the caller holds `K_NOSWITCH` (matches A2-543 §2.2(a)).
  Aux-mapped copies stay masked (`SEI`), in **`RW_CHUNK=32`-byte chunks**
  (642 cycles measured, well under the ~1,040-cycle byte-time bound; 48 B
  would already reach ~930 + 42 interrupt-entry cycles — too close), with
  the Main mapping restored and interrupts re-enabled between chunks
  (`RW_IRQ_GAP=1` default, since maux code always runs with I=1).
  **maux's ISR does not save/restore `RAMRD`/`RAMWRT`** (A2-559 audit), so no
  aux-mapped window may run with interrupts open, full stop. Reference
  measurements (A2-550/A2-559, MAME): SmartPort 512 B ≈ 8.8 ms; 1 KiB bank
  copy ≈ 13.8 ms; worst masked window 642 cycles (latency max 684 − min 42).
- Firmware rules the stub must obey: call `$Cn00+($CnFF)+3` (measured `$C775`
  on a2sd; never bare `$Cn00` or `$CnFF`), STATUS `$00` before first READ on
  a unit (unit 0 = host, devices from unit 1 — see vfs.md §2.6 errata), never
  FORMAT/INIT; preserve `$C073` and `rc0`/`rc1` across the call (the C code
  resumes mid-expression).
- Returns to Bank 59 by restoring the saved mapping, then `RTS` into the C
  caller. Error convention: non-zero status byte → the C callback returns
  non-zero → existing `MX_EIO` paths handle it (no new error plumbing).

### 2.3 Byte budget (no-LC split; flat budget untouched)

| Item | Bytes | Where |
|---|---|---|
| Mailbox copy in/out (2 × 16 B) | ~28 | page-1 flip window (split-mapping loop) |
| Downcall stub (save/map/`JSR`/restore/`RTS`) | ≤ 40 | Main-RAM trampoline (mapping-neutral code only) |
| Upcall stub (drop/call/copy/restore) + 32 B chunk pump | per A2-559 measured RWCODE | LC **only if it fits — it does not** (see below); adopted home is split: window code in page 1, stub logic in the Bank-59 image |
| Bounded path copy (256 B scan, `EINVAL` past bound) | ~20 | page-1 flip window |
| 512 B bounce buffer | 512 | Main RAM, held under `K_NOSWITCH` |
| ZP save area (32 B) | 32 | Bank 59 `.data` |
| `bank59_mbox` (16 B) | 16 | Bank 59 `.noinit` |
| **Measured components (A2-550/A2-559)** | spblk.s 287 B code + 24 B data; RWCODE 782 B total (of which ~200 B alias self-test, now boot-only); chunk loop ~90 B of window code | — |
| **LC free space (A2-559 ISR/LC audit, normative)** | main LC ~22 B free; annex (aux bank 0) ~15.5 KiB but SEI-only; Bank-59's own 16 KiB LC visible only with ALTZP=aux (ruled out by §1.1); flat kernel 329 B free | **Conclusion: no LC home exists pre-eviction — hence the page-1 split above** |
| **Against the 329 B flat budget** | **0 B** | nothing trampoline-resident stays in flat RAM |

The `$BF10–$BF1F` Main mailbox reservation is deleted (mailbox lives in
Bank-59 `.noinit`; see §2.1). Byte figures for the page-1 split itself are
marked **pending A2-568** — the split points (window code vs Bank-59 stub
vs Main trampoline) are decided here; their exact sizes are not.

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

### 3.3 VFS-side status bytes (mailbox protocol, not file errors)

Two bytes travel outside the `MX_*` file-error table above (carry set +
`A` conventions still apply):

- `$F2` — bad downcall state. `vfs_req` emits it at `@state` (`os/maux/vfs/maux/vfsmaux.s:142`, `lda #$F2`) when the caller-side state guards fail *before* any swap or state is touched (A2-603; verified line-by-line in A2-613 §1, which also records that `K_NOSWITCH` is cleared on every exit including this one). It signals a caller/kernel bug, never a filesystem condition — the gateway must not translate it to an `errno`. (Not to be confused with the pre-A2-580 behavior of returning `$F2` for every VFS error, removed by the `jmp vfs_call` fix.)
- `$27` — remount refused. `op_mount` returns it when the previous mount was read-write and the pre-invalidate flush fails (A2-616; the walk itself is `mx_flush` over every slot, `minix_ro.c:33`). Numerically identical to `MX_EIO`'s `$27` above, but a different context (mount reply path, never a file-op error byte); a read-only previous mount cannot have dirty slots, so the guard never fires there.

## 4. Open questions for owner/Agent 3 handshake

- **Q1 (closed by A2-550 as built):** `spblk.s` entry points are
  `sp_read_blk512` / `sp_write_blk512` with the `(ctx, blk512, buf)` convention
  (§2.2 states it). No rename needed.
- **Q2 (closed — bounce buffer is Bank-59-resident):** the chunk staging
  buffer lives in Bank 59's reserved `$8000+` region (§2.2/§2.3), not Main RAM.
  No `$9xxx`/page-1 decision remains.
- **Q3 (closed by A2-557 design):** C-driven bounded copy-in (≤ 256 B, `EINVAL`
  past NUL-less bound) with `copy_in`/`copy_out` upcalls, C suspended inside
  each upcall. No pre-split needed; double-fetch forbidden by construction.
- **Q4 (open):** the 4-line `osmaperrno.c` addition needs an SDK-side owner
  (Agent 2 integration or M7 Phase 4 work order) — file it so it is not
  discovered at link time.
- **Q5 (new, from A2-550 finding 5):** integration needs either a ca65→Merlin32
  port of `spblk.s`/`blkcache_asm.s` or loading them as a separate LC blob
  (maux kernel assembles with Merlin32; these modules are ca65). Decide port
  vs blob before kernel wiring; either way keep `rw_cur_bank` equal to the
  current process bank across the call.
