# maux-side glue for the read-only Minix mount (A2-587)

- `../spblk.s`, `../spblk.inc`, `../vfsp1_asm.s`, `../vfsp1.inc`: verbatim from the
  VFS integration line `a2-584` @ `ef320bdc` (A2-568/A2-579/A2-580 no-LC pieces).
- `vfsmaux.s` + `vfsmaux.cfg`: VRES ($1000-$12FF, resident) and VBOOT ($0800, boot
  only), loaded by maux patch 0018's `VFS_BOOT`. `vfs_path` binds to kernel symbols
  through `kbind.inc`, generated from the patched kernel listing by
  `scripts/build-maux-vfs.sh`; VBOOT refuses to mount on a `VFS_END` mismatch.
- The Bank-59 C VFS image itself is built from the integration line
  (`scripts/test-m7-vfs-e2e.sh --stage-only`) and pinned by sha256 in
  `scripts/build-maux-vfs.sh`.
- Run: `os/maux/build.sh patched && scripts/build-maux-vfs.sh && build/tools/a2test emu -only maux-minix`.
