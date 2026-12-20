# Wozix-128 Phase 2 Contract (Phase 2b production integration spec)

Status: spec only. Nothing here is implemented in production code yet.
Evidence base: A2-1120/A2-1124 placement (true-caps link GO) and the
A2-1129 a2emu65 single-tasking swap-exec round-trip (result $3F).
Prototype code lives in `os/maux/vfs/slim/`; this document names the
exact production hooks Phase 2b must add. 0 production files change
until Phase 2b is authorized.

Landing status (A2-2496, base `66ce6b36`): this contract, the opt-in
`os/maux/vfs/slim/` prototype, `scripts/test-slim-vfs.sh` and
`scripts/check-wozix128-map.py` are landed from the divergent line
`0fc198c1` as HOST-only artifacts. The Phase-2b guest hooks (direct.s
WOZIX-GATE/WOZIX-DISPATCH, kernel patches 0024-0032 on that line, a2boot
park/boot-info v2, builder `/boot/wozix128`) are NOT landed. Their patch
numbers collide with main's current stack and must be renumbered when
they are ported. `test-slim-vfs.sh` reports `HOST-PASS` and labels the guest gate
`BLOCKED` until they are.

## 1. Hardware selection: one `ws.hdv`, two modes

Boot already counts Aux banks. `a2boot/main.c: count_banks()` probes
RamWorks bank register $C073 (`RWBANK`): it writes each candidate bank
number into its own bank at a probe address, highest first, then counts
banks that read their number back. On a stock 128 KB //e (one Main +
one Aux bank, no RamWorks decode) the count is **1**. The count is
stored at `BI[BI_BANKS]` (boot-info offset 9, `a2boot/a2boot.h`),
inside the boot-info block at $0300.

The kernel already gates on it (`os/maux/direct/direct.s`):
`lda bi+BI_BANKS / cmp #MIN_BANKS (61) / bcc few_banks` — fewer than
61 banks is rejected today because the RamWorks VFS carve lives in
bank 59 (`RW_VFS_BANK = 59`, `os/maux/vfs/vfsp1.inc`).

Phase 2b selection rule, evaluated at that same gate:

| `BI_BANKS` | Mode | Behavior |
|---:|---|---|
| 1 | Wozix-128 single-tasking | This contract. Stock 128 KB //e. |
| 2..60 | reject (unchanged) | `few_banks` path, as today. |
| >= 61 | RamWorks multitasking | Existing path, unchanged. |

Wozix mode additionally requires `BI_HW & BIH_LC` (Language Card present):
the placement puts the VFS in LC Bank 1 and glue/state in LC-high
arena, so a bank-1 machine without LC cannot run Wozix mode and must
fall to the reject path with a clear message.

## 2. Boot-info extension (ABI v2)

`BI_VERSION` at offset 4 is currently 1 and the kernel rejects other
versions. Phase 2b bumps it to 2 and appends, after the existing
`BI_SIZE` (100):

| Offset | Field | Meaning |
|---:|---|---|
| 100 | `BI_SWAP_START` (u32 LE) | First 512 B block of the swap area on the boot SmartPort unit; 0 = no swap area reserved. |
| 104 | `BI_SWAP_SLOTS` (u8) | Reserved slots, 1..16. 0 = none. |
| 105 | `BI_SIZE` becomes 106 | New end of boot info. |

`a2boot` fills both fields from the image layout (Section 3) and zero
when absent. Old kernels keep rejecting v2 (safe: a v2 image on an old
kernel fails boot visibly instead of running degraded); the v2 kernel
accepts v1 images with `BI_SWAP_START` treated as 0.

## 3. SmartPort swap-area layout and reservation

Swap slots are raw 512 B SmartPort blocks on the boot unit
(`BI_SP_ENTRY` dispatch, `BI_UNIT` unit — both already in boot info),
managed by `swap128` (`os/maux/vfs/slim/swap128.h`):

- Slot *n* starts at block `BI_SWAP_START + n*94`, `n` in 0..15.
- Per slot (94 blocks): `+0` header block (magic `W128SWP1`, version,
  slot, block counts, 16-bit payload checksum, saved A/X/Y/P/SP, Aux
  zero page at offset 32; written **last** on store so a torn store
  never validates), `+1` Aux stack page, `+2..+93` process image
  (Aux $0800-$BFFF, 47,104 B).
- Total reservation for 16 slots: 1,504 blocks (768 KiB).

Reservation rules for the image builder (`ws.hdv`):

1. The swap area sits **after** the Minix filesystem image end
   (`BI_FS_START` + fs blocks), inside the same SmartPort volume, and
   is zero-filled at build time. It is outside every fs zone, so
   fsck and the slim VFS never see it.
2. `BI_SWAP_START` must satisfy the `slot_base` bounds check at run
   time (`base + 94 <= dev_blocks`); the builder asserts the volume
   actually has the blocks.
3. Slots are a ring owned by the kernel: slot 0 is the parent shell;
   further slots are reserved for future nested exec. Single-tasking
   Phase 2 uses slot 0 only.

## 4. Kernel hooks Phase 2b must add

1. **Boot gate** (`direct.s`, at the `MIN_BANKS` compare): add the
   `banks == 1` branch *before* `few_banks`. It sets a `WOZIX_MODE`
   flag, checks `BIH_LC`, and skips the RamWorks-only init (bank-59
   VFS carve, multitask pools). `banks` 2..60 keep rejecting.
2. **VFS mount**: in Wozix mode mount the volume with the slim
   read-only core (`mx_mount` from `slim_ro.c`, `SLIM_RO_ONLY`,
   single-slot cache) instead of the bank-59 RW VFS. Writes stay
   unsupported (locked in A2-1115: resident RW is NO-GO at 23,926 B).
3. **Exec hook** (syscall boundary, interrupts masked): on spawn,
   call `sw128_store(slot)` for the parent, load the child image into
   Aux Bank 0 ($0800-$BFFF + ZP/stack entry state), and jump to the
   child entry. In the placement link the store entry is reached
   through the flat KSEG trampoline (`wz_kseg_store_trampoline`
   pattern): flat stub -> KSEG `sw128_store`.
4. **Exit/wait hook**: on child exit, `sw128_load(slot)` restores the
   parent image and registers (header `HDR_REGS_OFF`), then returns
   to the parent context. Restore-then-fail semantics apply: a
   checksum mismatch (`SW_EBADCKSUM`) returns with the restored
   image already in place, so the hook must treat it as fatal for
   the parent session, not retryable.
5. **IRQ discipline**: glue calls (`wz_aux_rd/wr` for ZP/stack/image)
   run inside ALTZP/RAMRD windows that are not IRQ-safe (the SMC copy
   patches operands; the asm copy saves Aux ZP $20-$29). Hooks 3-4
   must execute with IRQ masked across each glue call, per
   `[internal-coordination]`. No MMIO is
   touched by bank-1-resident code; all softswitch writes stay in the
   arena/flat glue.
6. **No-swap fallback**: if `BI_SWAP_START == 0`, exec replaces the
   current process without parent restore (shell must exec, not
   fork-wait), or exec of a second program is refused. Boot prints
   which behavior is active.

Placement constraints the integration must preserve (enforced by
`scripts/test-slim-vfs.sh` on every run): flat >= 32 B slack, KSEG
>= 64 B, Bank 1 >= 16 B, arena >= 256 B. Current measured slack:
flat 35, KSEG 245, Bank 1 29, arena 540.

## 5. Proven prototype behavior (A2-1129, a2emu65)

The harness (`os/maux/vfs/slim/wozix_harness.c`) runs the real
`swap128` + glue against a fake SmartPort dispatch (Aux Bank 1 disk):

```
parent sentinel state -> sw128_store(slot 0)
  -> child exec: dirties Aux ZP/image, computes a counter, exits
  -> sw128_load(slot 0) restores parent
verify: bit-exact parent Aux state, regs round-trip, 0 Main ZP/stack
corruption, halt softswitches R=M W=M ZP=M   => result byte $3F
```

Cycle counts (a2emu65, this harness family): store 7,285,780 cycles
(94 block writes), load 7,430,682 cycles (94 block reads, single
pass), full spawn->exec->exit->restore harness run 34,202,593 cycles
(incl. pattern fills/verifies). At 1.023 MHz a store or a load is
~7.2 s of wall time — acceptable for exec boundaries, not for
scheduling quanta; Phase 2 stays single-tasking for this reason.
