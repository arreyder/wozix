# Bank-59 VFS patches (A2-609, A2-614)

These patches apply in order with `git am` on the VFS tree at `ef320bdc` (A2-584). They produce the Bank-59 image that `scripts/build-maux-vfs.sh` pins.

1. `0001` fixes the zone cache's 8-bit LRU. `lru_tick` and the slot ages wrapped every 256 touches, so the slot just touched became the next victim and the 4-slot cache thrashed. `mx_touch` re-ranks the slots on wrap. Indirect and double-indirect zones now stay cached across READ calls (BIG.BIN with 256 B chunks: 2254 to 402 block reads, HOST).
2. `0002` flushes dirty zones in `op_mount` before a remount, because `mx_mount` invalidates the cache. This is the only invalidation point besides `mx_flush` (VFS_SYNC). Phase 3 writes go through `mx_cache_get_mut` and need no other hook.

3. `0003` adds interrupt gaps to the long Bank-59 C loops (A2-614). `mx_irq_gap()` is a zero-length COPYIN through P1_MAINCALL, about 130 cycles. Host and sim builds link a weak no-op instead. `mx_read`/`rw_write_data` now copy in pieces of at most 128 B with a gap before each piece. The 1 KiB zero fills go through `mx_zero`, and the bitmap and free loops gap every 256 bits or every entry/block.
4. `0004` fixes a latent, layout-dependent boot crash (A2-614). `__bank59_run`'s run-once flag was in `.bss`, which nothing zeroes. `bank59_body` JSRed into libinit-stack's `.init` fragment, which has no `rts` and fell through into the first `.text`. The flag is now a `volatile` `.data` byte inside the image, and the stack pointer is set inline. `test-m7-bank59-link.sh` asserts both.

To rebuild:

    git worktree add --detach ../a2-609-vfs ef320bdc
    git -C ../a2-609-vfs am os/maux/vfs/b59-patches/*.patch
    (cd ../a2-609-vfs && bash scripts/test-m7-vfs-e2e.sh --stage-only)

Expected `build/m7e2e/bank59_vfs.bin` with all four patches: sha256 `c532a9e79857d44f651c21c47c5afbe81c8b9490f63fb26c5324b4570dc77ab0`, 35704 B. Its end is `$A2DB`, which leaves 5365 B of headroom below `$B7D0`. A2-609 had two patches: `c05024e8…`, 35509 B, 5556 B free.
