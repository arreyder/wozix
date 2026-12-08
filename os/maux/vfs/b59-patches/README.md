# Bank-59 VFS patches (A2-609)

These patches apply with `git am` on the VFS tree at `ef320bdc` (A2-584). They produce the Bank-59 image that `scripts/build-maux-vfs.sh` pins.

1. `0001` fixes the zone cache's 8-bit LRU. `lru_tick` and the slot ages wrapped every 256 touches, so the slot just touched became the next victim and the 4-slot cache thrashed. `mx_touch` re-ranks the slots on wrap. Indirect and double-indirect zones now stay cached across READ calls (BIG.BIN with 256 B chunks: 2254 to 402 block reads, HOST).
2. `0002` flushes dirty zones in `op_mount` before a remount, because `mx_mount` invalidates the cache. This is the only invalidation point besides `mx_flush` (VFS_SYNC). Phase 3 writes go through `mx_cache_get_mut` and need no other hook.

To rebuild:

    git worktree add --detach ../a2-609-vfs ef320bdc
    git -C ../a2-609-vfs am os/maux/vfs/b59-patches/*.patch
    (cd ../a2-609-vfs && bash scripts/test-m7-vfs-e2e.sh --stage-only)

Expected `build/m7e2e/bank59_vfs.bin`: sha256 `c05024e87eeec493a836d9ef7a962aa1b3bedcc02a8a0b1ce59dc294f31a446e`, 35509 B. Its end is `$A21C`, which leaves 5556 B of headroom below `$B7D0`.
