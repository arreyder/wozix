# Bank-59 VFS patches


These patches apply in order with `git am` on the VFS tree at `ef320bdc` (A2-584). They produce the Bank-59 image that `scripts/build-maux-vfs.sh` pins.

1. `0001` fixes the zone cache's 8-bit LRU. `lru_tick` and the slot ages wrapped every 256 touches, so the slot just touched became the next victim and the 4-slot cache thrashed. `mx_touch` re-ranks the slots on wrap. Indirect and double-indirect zones now stay cached across READ calls (BIG.BIN with 256 B chunks: 2254 to 402 block reads, HOST).
2. `0002` flushes dirty zones in `op_mount` before a remount, because `mx_mount` invalidates the cache. This is the only invalidation point besides `mx_flush` (VFS_SYNC). Phase 3 writes go through `mx_cache_get_mut` and need no other hook.

3. `0003` adds interrupt gaps to the long Bank-59 C loops (A2-614). `mx_irq_gap()` is a zero-length COPYIN through P1_MAINCALL, about 130 cycles. Host and sim builds link a weak no-op instead. `mx_read`/`rw_write_data` now copy in pieces of at most 128 B with a gap before each piece. The 1 KiB zero fills go through `mx_zero`, and the bitmap and free loops gap every 256 bits or every entry/block.
4. `0004` fixes a latent, layout-dependent boot crash (A2-614). `__bank59_run`'s run-once flag was in `.bss`, which nothing zeroes. `bank59_body` JSRed into libinit-stack's `.init` fragment, which has no `rts` and fell through into the first `.text`. The flag is now a `volatile` `.data` byte inside the image, and the stack pointer is set inline. `test-m7-bank59-link.sh` asserts both.

5. `0005` replaces the field-by-field inode decode, which cost 3,260 masked cycles per `mx_read_inode`, with a 64-byte unrolled copy. `mx_inode_t` is the on-disk v2 inode, and both the 6502 and the hosts are little-endian; a `_Static_assert` pins the size. The same copy replaces the lookup's struct copy. Gaps now run before every inode read and before that copy.

6. `0006` inlines `mx_dir_lookup` into `mx_lookup` and `mx_dir_step`'s body into `mx_dir_scan` (A2-622). Together that is 9 B less hardware stack on the lookup → block-read chain, where a SmartPort firmware IRQ lands; the STAT/GFI entry path is 8 B deeper than OPEN.
7. `0007` adds a HOST regression test for the zone-cache LRU across the 8-bit wrap (A2-622). It makes 2,000 touches of 3 hot zones plus a cold stream. The fix takes 0 hot misses; the pre-fix code takes 732. The test does not change the image.

8. `0008` adds the Phase 3a read-write ops for the maux mount (A2-625), which maux patch 0022 drives.
   - CREATE: mode 0 becomes 0644, and gid is the MLI aux_type (A2-593).
   - CREATE, UNLINK and a writer's CLOSE all sync.
   - SEEK with flags bit 7 reports the size without moving the mark (GET_EOF).
   - `mx_set_gid` and `offsetof` asserts on `mx_inode_t` (A2-623 N-a).
   - 12 new dispatcher HOST checks.
   - The p13 mos-sim harness builds with `MX_PATH_MAX=16`, because its C stack had run into `.bss`.

9. `0009` bounds the Phase 3a write path (A2-632 prep, from the A2-625 proposal).
   - `rw_bit_alloc` skips full bytes and gaps every 64 bits (was a per-bit
     32-bit scan with a gap every 256 bits; EMU WRITE held I=1 59,168 cycles).
   - `mx_flush_slot` is always-inline: one hardware-stack frame (6 B) less on
     the evict path (static `$017E` -> `$0184`).
   - `rw_write_inode` is a 64 B little-endian copy (was a ~2,625-cycle field
     encode); `mx_copy64` is now shared.
   - `mx_create` gaps after `rw_alloc_inode` and `mx_truncate` gaps before the
     final `rw_write_inode`, splitting the CREATE/TRUNC masked stretches
     toward the 5,500-cycle window.
   - The p13 and minix-vfs-sim harnesses carry the `MX_PATH_MAX=16`
     override, and all three mos-sim harnesses fail fast unless
     `$FFF0 - __bss_end >= 600` (600 B of C stack room) from the link map.

10. `0010` adds a next-fit data-zone allocation hint in `rw_bit_alloc` (A2-669). The scan starts at the file's previous data zone + 1 and wraps once around to `s_firstdatazone`; the 0009 byte-skip and the gap every 64 bits are unchanged, so a full scan costs the same masked stretch and the Phase 3a interrupt bounds still hold. Inodes and metadata (indirect blocks, dir zones) keep first-fit. On the multi-file benchmark a 16 KiB file goes from 3 extents to 2 with a 12-zone contiguous tail (HOST; mos-sim differential images stay byte-identical, both `fsck.minix` clean). Bank-59 `.text` grows 556 B (36302 to 36858), `.bss` unchanged, image end `$A5A6` to `$A7D2` with 4094 B free below `$B7D0`. The deepest write-path frame is 78 B (`mx_write`; `<= 128 B`), and the tightest passing C-stack room is 1296 B (mos-sim differential), above `$0184`.

11. `0011` adds crash consistency via `s_state` VALID flag and strict metadata write order (A2-681). Allocate persists bitmap before the initialized inode/zone before the referencing pointer; free persists pointer removal before the bitmap clear; data persists before pointers. Full `mx_flush` barriers make every program point a consistent prefix (a cut orphans at worst a cleanable leak, never dangles). `rw_mark_dirty` clears VALID durably on the first dirty write (one superblock write); `mx_sync` restores VALID only after everything is durable. Host crash-injection oracle (CREATE/WRITE/TRUNC/UNLINK, cut after every 512 B block write, 60 cuts, `a2minix fsck` + `fsck.minix -f` on every image): zero dangling/corrupt pointers on all cuts (32 cuts show cleanable leaked inodes/zones, the accepted worst case); `s_state` VALID after clean `VFS_SYNC`. Bank-59 `.text` grows 2211 B (36858 to 39069), `.bss` 5468 B, image end `$A7D2` to `$B075` with 1883 B free below `$B7D0`. The 0011 adds no deeper call nesting (flushes at existing depths), so the deepest write-path frame stays `<= 128 B`; tightest passing C-stack room is 664 B (p13 mos-sim, 600 B gate), above `$0184`. All 7 VFS HOST/mos-sim suites + `test-host-scripts.sh` PASS (p13 30/30 byte-identical).

12. `0012` adds `VFS_SETATTR` (opcode `0x0F`: mode/uid/gid/mtime on an existing Minix v2 inode — unblocks `chmod`, `chown`, `touch`, `+x` on new binaries) and `VFS_RENAME` (strict A2-681 crash order: write new dirent, flush, remove old dirent, flush; same-dir, cross-dir file moves, and overwrite; cross-directory *directory* moves return `MX_EINVAL` — the subtree walk does not fit the `$B7D0` ceiling), and fixes the `mx_sync` spurious `EIO` wart (return code only; `s_state` VALID handling was already correct). Host crash-injection oracle (164 cuts over CREATE/WRITE/TRUNC/UNLINK/SETATTR/RENAME, `fsck.minix -f` on every image): zero corruption, 86 cuts with cleanable leaks (the accepted worst case). Bank-59 `.text` grows ~1.5 KiB vs 0011, image end `$B075` to `$B77C` with 84 B free below `$B7D0`. Linked soft-stack frames: `op_rename` 137 B, `op_setattr` 176 B — both below qualified siblings `mx_write` 179 B and `mx_read` 225 B measured the same way. Tightest passing C-stack room is 2456 B (sim differential) / 2764 B (p13), above `$0184`. All 7 VFS HOST/mos-sim suites + oracle + `test-host-scripts.sh` PASS (p13 33/33 byte-identical; e2e `--stage-only` still stops at the pre-existing loader MAIN overflow, Flash-owned).

## Shared safety guards (A2-899)

`0015` checks for a missing double-indirect master before freeing its
children. A zero zone denotes a hole. Treating it as an index would let
truncate and unlink overwrite the boot sectors. `0017` seeds both sectors
and checks for any reads or writes to them on two filesystem fixtures.

`0016` replaces the unguarded page-1 interrupt window with a call to
`$101F`. Both maux builds provide that entry in VRES and use
`os/maux/vfs/irq-gap.inc`. The guard selects the current process for
type-ahead and preserves the six copy cells. The page-1 caller reselects
bank 59 before dispatch. SmartPort upcalls stay masked. The standalone
fixture has no maux scheduler and disables the call at install time.

Rebuild B59VFS, VRES and VBOOT together. From a checkout with the lab
toolchain installed, use a fresh scratch directory.

    . scripts/lib/stage-preflight.sh
    stage_preflight_env "$PWD"
    git worktree add --detach build/b59wt ef320bdc
    git -C build/b59wt am "$PWD"/os/maux/vfs/b59-patches/*.patch
    stage_preflight_link_toolchain "$PWD/build/b59wt"
    (cd build/b59wt && bash scripts/test-minix-rw-vfs.sh && bash scripts/test-m7-bank59-link.sh)
    export B59_IMAGE="$PWD/build/b59wt/build/b59link/bank59_nolc.bin"

The raw image is 40,938 bytes and its SHA-256 is in `bank59_vfs.sha256`.
The linked end is `$B383`, leaving 1,101 bytes free before `$B7D0`.
With the patched kernel, a2disk and a Minix unit-2 fixture available,
set `MINIX_IMAGE` and run `scripts/build-maux-vfs.sh`. After building
the direct card too, run `scripts/check-b59-gap.py "$B59_IMAGE"` for
an injected IRQ in each linked image.

## Historical pins

Expected `build/m7e2e/bank59_vfs.bin` with all nine patches: sha256 `c5d41ff73bbddf07d9d82d93530397fe8bab091f09cfe1d924f7aba6da9624fc`, 35977 B. Its end is `$A3E5`, which leaves 5099 B of headroom below `$B7D0`. Eight patches: `bf8a5464…`, 36122 B, end `$A476`. A2-609 had two patches: `c05024e8…`, 35509 B, 5556 B free. With all ten patches: sha256 `2365ae2816d7cf37de2b4e12a4bd20fa3b1b83bb88f743896b6b8b537eccf0b4`, 36975 B, linked end `$A7D2`, 4094 B of headroom below `$B7D0`. With all eleven patches: sha256 `b015488fc1692cef759bd5167f3eff8154b4e5e6ff923c02557e5ecf4fb8`, 39186 B, linked end `$B075`, 1883 B of headroom below `$B7D0`. With all twelve patches: sha256 `af1130333807f37eabcc9f0c287d15bccc114a6486c6c5446e35f5b60fbe638f`, 40667 B, linked end `$B77C`, 84 B of headroom below `$B7D0`.
