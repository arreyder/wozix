# Slim Minix v2 VFS prototype (A2-1113)

Opt-in Wozix-128 (stock 128 KB //e) size-budget prototype. Nothing in the
default b59/`ws.hdv` build references this directory.

- `slim_vfs.h/.c` — thin wrappers over the existing standalone cores
  `../minix_ro.c` + `../minix_rw.c` (unchanged), exposing mount/stat/
  read/readdir and (unless `SLIM_RO_ONLY`) create/write/truncate/unlink/sync.
- Build with `-DMX_CACHE_SLOTS=1` (one cached 1 KiB zone) and link
  `--gc-sections` (`slim.ld`): mkdir/rmdir/rename drop out.
- `Makefile` — `make ro|rw|size` (LLVM-MOS `-Oz` default).
- `slim_host_test.c` — ASan host proof on a real `mkfs.minix -2` image.
- Proof runner: `scripts/test-slim-vfs.sh` (host test + `fsck.minix -f`
  + linked 65C02 sizes vs the 13,081 B A2-1107 budget).

Measured at base `0be9cb2` (LLVM-MOS `-Oz`, linked .text+.rodata+.data+.bss+.noinit):
RO-only (trimmed `slim_ro.c`) 10,123 B, RO+RW (`slim_rw.c`) 22,599 B —
resident RW stays NO-GO. Combined RO + swap128 fits at 13,035 B
(A2-1118; current script measures 12,414 B after the RO-only trim,
gate enforced in `scripts/test-slim-vfs.sh`). See
`[internal-coordination]`, `A2-1115.md`, `A2-1118.md`.

## swap128 raw process swap (A2-1117)

`swap128.h/.c` — raw 512 B SmartPort slot engine (94 blocks/slot: header
with magic/version/slot/counts/checksum/regs/ZP, stack page, then the
Aux Bank 0 image $0800-$BFFF). Zero VFS writes; swap-in verifies the
payload checksum before restoring anything. `swap128_host_test.c` is the
ASan proof; `swap128_harness.c` + `harness.ld` + `elf2flat.py` run the
engine in a2emu65 (LC-linked, Aux0 process / Aux1 disk callbacks) for
exact cycle counts. Combined RO slim VFS + swap128 links at 13,035 B after the A2-1118 trim
(shared scratch, single-pass load, u16 arithmetic, trimmed `slim_ro.c`) —
inside the 13,081 B budget by 46 B. See A2-1117/A2-1118 reports.

## Segment placement prototype (wozix.ld + placement_root.c, A2-1120/A2-1124)

`wozix.ld` links the production-correct set against the Phase-0 caps:
flat Main RAM $A9E8/1713 (kseg trampoline, .wzsmc, wz_args, the 256 B
bounce slab, mx_read_inode/mx_readdir/mx_dir_step, slot_base), KSEG
$DC00/1147 (sw128_store), LC Bank 1 $D000/2777 (mx_read, sum_bytes,
zero512, blk/aux wrappers), arena $E200/7424 (mount/lookup/load/glue,
wz_fs/wz_sw/wz_sav). `placement_root.c` is the gc root.

Measured verdict (A2-1124): **GO** — true-caps link succeeds:
flat 1,678/1,713, kseg 1,146/1,147, bank1 2,751/2,777, arena
6,760/7,424 (total 12,335/13,061). Trims that closed the A2-1120
1,044 B shortfall: 256 B slab (was 512 B), mx_read_inode via single
memcpy (900 -> 257 B), shared mx_dir_step body for readdir/scan,
noinline cache helpers, u16 SMC chunk helper, asm sub-path dedup,
slot_base table, plus segment rebalancing (dir_step and slot_base to
flat; sum_bytes/zero512/wrappers to bank1). `scripts/test-slim-vfs.sh`
prints the exact per-segment numbers each run and proves the glue in
a2emu65 (result byte $3F).
