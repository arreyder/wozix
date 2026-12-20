/* slim_vfs.c -- see slim_vfs.h. Thin wrappers only; all logic lives in
 * ../minix_ro.c and ../minix_rw.c (unchanged). */
#include "slim_vfs.h"

const sv_generic_fn sv_table[] = {
    (const void *)sv_mount_ro,
    (const void *)sv_stat,
    (const void *)sv_read,
    (const void *)sv_readdir,
#ifndef SLIM_RO_ONLY
    (const void *)sv_mount_rw,
    (const void *)sv_create,
    (const void *)sv_write,
    (const void *)sv_truncate,
    (const void *)sv_unlink,
    (const void *)sv_sync,
#endif
};

const uint16_t sv_table_len = sizeof(sv_table) / sizeof(sv_table[0]);

int sv_mount_ro(mx_fs_t *fs, mx_read_blk512_fn rfn, void *ctx, uint32_t dev_blocks)
{
    return mx_mount(fs, rfn, ctx, dev_blocks);
}

int sv_stat(mx_fs_t *fs, const char *path, uint16_t *ino_out, mx_inode_t *inode_out)
{
    return mx_lookup(fs, path, ino_out, inode_out);
}

int32_t sv_read(mx_fs_t *fs, const mx_inode_t *ino, uint32_t offset, void *buf, uint32_t len)
{
    return mx_read(fs, ino, offset, buf, len);
}

int sv_readdir(mx_fs_t *fs, const mx_inode_t *dir, uint32_t *pos, mx_dirent_t *out)
{
    return mx_readdir(fs, dir, pos, out);
}

#ifndef SLIM_RO_ONLY
int sv_mount_rw(mx_fs_t *fs, mx_read_blk512_fn rfn, mx_write_blk512_fn wfn, void *ctx, uint32_t dev_blocks)
{
    return mx_mount_rw(fs, rfn, wfn, ctx, dev_blocks);
}

int sv_create(mx_fs_t *fs, const char *path, uint16_t mode, uint16_t *ino_out)
{
    return mx_create(fs, path, mode, ino_out);
}

int32_t sv_write(mx_fs_t *fs, uint16_t ino, uint32_t offset, const void *buf, uint32_t len)
{
    return mx_write(fs, ino, offset, buf, len);
}

int sv_truncate(mx_fs_t *fs, uint16_t ino, uint32_t new_size)
{
    return mx_truncate(fs, ino, new_size);
}

int sv_unlink(mx_fs_t *fs, const char *path)
{
    return mx_unlink(fs, path);
}

int sv_sync(mx_fs_t *fs)
{
    return mx_sync(fs);
}
#endif
