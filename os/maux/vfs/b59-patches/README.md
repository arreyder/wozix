# Bank-59 VFS patches (A2-609, A2-614, A2-622, A2-625)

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

To rebuild:

    git worktree add --detach ../a2-625-vfs ef320bdc
    git -C ../a2-625-vfs am os/maux/vfs/b59-patches/*.patch
    (cd ../a2-625-vfs && bash scripts/test-m7-vfs-e2e.sh --stage-only)

scripts/build-maux-vfs.sh looks for that sibling by default; set `B59WT` (or `B59_IMAGE`) to use another checkout.

Expected `build/m7e2e/bank59_vfs.bin` with all eight patches: sha256 `bf8a546483e9264c201bc4a4a48d29afd3d8ab45c23e31684cb4909d13ae9185`, 36122 B. Its end is `$A47D`, which leaves 4947 B of headroom below `$B7D0`. A2-609 had two patches: `c05024e8…`, 35509 B, 5556 B free.
