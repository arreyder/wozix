/* minix_rw.h -- read-write Minix v2 VFS core for M7+ Phase 3a (A2-547).
 *
 * Builds on the read-only core (minix_ro.h): a shared dirty LRU zone cache and
 * the write callback let create/mkdir/write/truncate/unlink/rmdir/rename/sync
 * keep imap/zmap/inode-table/nlinks/dirents fsck.minix-consistent. Freestanding,
 * zero-malloc, 16-bit-safe.
 */
#ifndef MAUX_MINIX_RW_H
#define MAUX_MINIX_RW_H

#include "minix_ro.h"

/* Mount read-write: mx_mount plus the 512 B write callback. */
int mx_mount_rw(mx_fs_t *fs, mx_read_blk512_fn rfn, mx_write_blk512_fn wfn, void *ctx, uint32_t dev_blocks);

/* Create an empty regular file. Rejects duplicate / missing|non-dir parent /
 * over-long name / "." / "..". */
int mx_create(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out);

/* Create a directory with "." and "..", nlinks=2, and bump the parent nlinks. */
int mx_mkdir(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out);

/* Write len bytes at offset (allocate direct + single-indirect zones on
 * demand, overwrite or append, grow size). Returns bytes written or < 0. */
int32_t mx_write(mx_fs_t *fs, uint16_t ino, uint32_t offset, const void *buf, uint32_t len);

/* Resize a regular file, freeing reclaimed zones (and the indirect block when
 * the new size needs no single-indirect zone). */
int mx_truncate(mx_fs_t *fs, uint16_t ino, uint32_t new_size);

/* Remove a regular file (EISDIR for a directory); frees zones+inode at nlinks 0. */
int mx_unlink(mx_fs_t *fs, const char *path);

/* Remove an empty directory (EISDIR for a file, EINVAL for root, ENOTEMPTY if
 * it still has entries). */
int mx_rmdir(mx_fs_t *fs, const char *path);

/* Rename within one directory; rejects an existing target with EEXIST. */
int mx_rename_samedir(mx_fs_t *fs, const char *old_path, const char *new_path);

/* Flush every dirty zone and mark the superblock clean (s_state = 1). */
int mx_sync(mx_fs_t *fs);

#endif /* MAUX_MINIX_RW_H */
