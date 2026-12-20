/* slim_vfs.h -- Wozix-128 slim Minix v2 VFS surface (A2-1113, P5.3-P1a).
 *
 * Opt-in prototype for a stock 128 KB //e: the smallest API over the
 * existing standalone cores (../minix_ro.c, ../minix_rw.c) that covers
 * mount/open/stat/read/readdir plus create/write/truncate/unlink.
 * Compile the cores with -DMX_CACHE_SLOTS=1 (one cached 1 KiB zone, no
 * multi-slot LRU) and link --gc-sections: mkdir/rmdir/rename and the
 * unused cache helpers drop out. Compile with -DSLIM_RO_ONLY to exclude
 * the write core entirely (RO-only cutline measurement).
 *
 * Default builds (production b59, ws.hdv) do not include this file or
 * link slim_vfs.c; it changes no default image.
 */
#ifndef MAUX_SLIM_VFS_H
#define MAUX_SLIM_VFS_H

#include "minix_ro.h"

typedef const void *sv_generic_fn;  /* entry address, never called through this type */
/* Entry-point table (defined in slim_vfs.c): keeping every sv_* address
 * in one rodata table is how the size harness pulls exactly the slim
 * surface under --gc-sections without per-call harness overhead. */
extern const sv_generic_fn sv_table[];
extern const uint16_t sv_table_len;

int sv_mount_ro(mx_fs_t *fs, mx_read_blk512_fn rfn, void *ctx, uint32_t dev_blocks);
int sv_stat(mx_fs_t *fs, const char *path, uint16_t *ino_out, mx_inode_t *inode_out);
int32_t sv_read(mx_fs_t *fs, const mx_inode_t *ino, uint32_t offset, void *buf, uint32_t len);
int sv_readdir(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, mx_dirent_t *out);

#ifndef SLIM_RO_ONLY
#include "minix_rw.h"

#ifndef MX_EFBIG
#define MX_EFBIG (-27) /* slim_rw.c: beyond direct+single-indirect */
#endif
#define SLIM_MAX_FILE ((MX_DIRECT_ZONES + MX_INDIRECT_PER) * MX_ZONE_SIZE)

int sv_mount_rw(mx_fs_t *fs, mx_read_blk512_fn rfn, mx_write_blk512_fn wfn, void *ctx, uint32_t dev_blocks);
int sv_create(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out);
int32_t sv_write(mx_fs_t *fs, uint16_t ino, uint32_t offset, const void *buf, uint32_t len);
int sv_truncate(mx_fs_t *fs, uint16_t ino, uint32_t new_size);
int sv_unlink(mx_fs_t *fs, const char *path);
int sv_sync(mx_fs_t *fs);
#endif

#endif /* MAUX_SLIM_VFS_H */
