/* vfs_disp.c -- Bank-59 mailbox dispatcher. See vfs_disp.h. Freestanding.
 *
 * Cross-bank design (A2-557): all guest (Main-RAM) access is by copy through
 * the state's copy_in/copy_out hooks. Paths are copied into a fixed Bank-59
 * buffer (<= 256 B + NUL); READ/WRITE move data through a fixed 512 B staging
 * block, one SmartPort-sized chunk at a time. No guest pointer is ever
 * dereferenced, and no path is fetched twice.
 */
#include "vfs_disp.h"

/* Keep the dispatcher and every opcode handler as distinct, retained symbols so
 * the Bank-59 link can prove none was dead-stripped (A2-555). */
#define MX_RETAIN __attribute__((noinline))

/* Fixed Bank-59 buffers (grow .bss; no heap). */
static char mx_path1[MX_PATH_MAX + 1];
static char mx_path2[MX_PATH_MAX + 1]; /* RENAME target, copied once */
static uint8_t mx_stage[MX_STAGE_SIZE];

static uint16_t mxm_get16(const mx_mbox_t *m, unsigned off)
{
    return (uint16_t)((uint16_t)m->b[off] | (uint16_t)((uint16_t)m->b[off + 1] << 8));
}
static void mxm_put16(mx_mbox_t *m, unsigned off, uint16_t v)
{
    m->b[off] = (uint8_t)(v & 0xFFu);
    m->b[off + 1] = (uint8_t)((v >> 8) & 0xFFu);
}
static uint32_t mxm_get32(const mx_mbox_t *m, unsigned off)
{
    return (uint32_t)m->b[off]
         | ((uint32_t)m->b[off + 1] << 8)
         | ((uint32_t)m->b[off + 2] << 16)
         | ((uint32_t)m->b[off + 3] << 24);
}
static void mxm_put32(mx_mbox_t *m, unsigned off, uint32_t v)
{
    m->b[off] = (uint8_t)(v & 0xFFu);
    m->b[off + 1] = (uint8_t)((v >> 8) & 0xFFu);
    m->b[off + 2] = (uint8_t)((v >> 16) & 0xFFu);
    m->b[off + 3] = (uint8_t)((v >> 24) & 0xFFu);
}

uint8_t mx_vfs_err(int mx_err)
{
    switch (mx_err) {
    case MX_OK:         return 0x00u;
    case MX_ENOENT:     return 0x46u; /* file not found */
    case MX_EEXIST:     return 0x47u; /* duplicate filename */
    case MX_ENOSPC:     return 0x48u; /* disk/table full */
    case MX_EIO:        return 0x27u; /* I/O error */
    case MX_ENOTDIR:    return 0xECu; /* maux-private gap (osmaperrno) */
    case MX_EISDIR:     return 0xEDu;
    case MX_ENOTEMPTY:  return 0xEEu;
    case MX_EROFS:      return 0xEFu;
    case MX_EINVAL:     return 0x53u; /* invalid parameter */
    default:            return 0x27u;
    }
}

/* guest offset base+off if it stays within 16 bits, else -1. */
static int mxm_gaddr(uint16_t base, uint32_t off, uint16_t *g)
{
    uint32_t v = (uint32_t)base + off;
    if (v > 0xFFFFu)
        return -1;
    *g = (uint16_t)v;
    return 0;
}

/* Copy a NUL-terminated guest path into a Bank-59 buffer, one byte at a time,
 * bounded to MX_PATH_MAX. No NUL within that many bytes -> MX_EINVAL. */
static int mxm_path(mx_vfs_state_t *st, uint16_t guest, char *buf)
{
    unsigned i;
    if (!st->copy_in)
        return MX_EINVAL;
    /* buf holds MX_PATH_MAX chars + NUL: a 256-char path must be accepted. */
    for (i = 0; i <= MX_PATH_MAX; ++i) {
        uint16_t g;
        uint8_t ch = 0;
        if (mxm_gaddr(guest, i, &g) != 0)
            return MX_EINVAL;
        if (st->copy_in(st->copy_ctx, &ch, g, 1u) != 0)
            return MX_EINVAL;
        buf[i] = (char)ch;
        if (ch == 0)
            return MX_OK;
    }
    return MX_EINVAL; /* 257+ chars with no NUL */
}

static mx_fd_t *mxm_fd(mx_vfs_state_t *st, uint8_t ref)
{
    unsigned i;
    if (ref < MX_VFS_FD_BASE || ref > MX_VFS_FD_MAX)
        return (mx_fd_t *)0;
    i = (unsigned)(ref - MX_VFS_FD_BASE);
    if (!st->fds[i].in_use)
        return (mx_fd_t *)0;
    return &st->fds[i];
}

static int mxm_fd_alloc(mx_vfs_state_t *st)
{
    unsigned i;
    for (i = 0; i < MX_VFS_MAXFDS; ++i)
        if (!st->fds[i].in_use)
            return (int)i;
    return -1;
}

void mx_vfs_init(mx_vfs_state_t *st)
{
    unsigned i;
    if (!st)
        return;
    st->rw = 0;
    st->copy_in = (mx_copy_in_fn)0;
    st->copy_out = (mx_copy_out_fn)0;
    st->copy_ctx = (void *)0;
    for (i = 0; i < MX_VFS_MAXFDS; ++i) {
        st->fds[i].ino = 0;
        st->fds[i].pos = 0;
        st->fds[i].flags = 0;
        st->fds[i].in_use = 0;
    }
}

void mx_vfs_set_transport(mx_vfs_state_t *st, mx_read_blk512_fn rfn,
                          mx_write_blk512_fn wfn, void *ctx)
{
    if (!st)
        return;
    st->fs.read_blk512 = rfn;
    st->fs.write_blk512 = wfn;
    st->fs.ctx = ctx;
}

void mx_vfs_set_copy(mx_vfs_state_t *st, mx_copy_in_fn cin, mx_copy_out_fn cout, void *ctx)
{
    if (!st)
        return;
    st->copy_in = cin;
    st->copy_out = cout;
    st->copy_ctx = ctx;
}

static MX_RETAIN uint8_t op_mount(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_read_blk512_fn r = st->fs.read_blk512;
    mx_write_blk512_fn w = st->fs.write_blk512;
    void *ctx = st->fs.ctx;
    int want_rw = m->b[MXM_REF] ? 1 : 0;
    uint32_t dev_blocks = mxm_get32(m, MXM_D0); /* MOUNT operand: 0 = unknown */
    int e;

    if (!r)
        return 0x53u;
    if (want_rw && !w)
        return 0x53u;
    e = want_rw ? mx_mount_rw(&st->fs, r, w, ctx, dev_blocks)
                : mx_mount(&st->fs, r, ctx, dev_blocks);
    st->rw = want_rw && (e == MX_OK);
    if (e == MX_OK) {
        /* a remount must not orphan live fds onto the new image */
        unsigned i;
        for (i = 0; i < MX_VFS_MAXFDS; ++i)
            st->fds[i].in_use = 0;
    }
    return mx_vfs_err(e);
}

static MX_RETAIN uint8_t op_open(mx_vfs_state_t *st, mx_mbox_t *m)
{
    uint16_t ino = 0;
    mx_inode_t in;
    int e, idx;

    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    e = mx_lookup(&st->fs, mx_path1, &ino, &in);
    if (e != MX_OK)
        return mx_vfs_err(e);
    idx = mxm_fd_alloc(st);
    if (idx < 0)
        return 0x48u; /* open-file table full */
    st->fds[idx].ino = ino;
    st->fds[idx].pos = 0;
    st->fds[idx].flags = (uint8_t)(m->b[MXM_FLAGS] & (MX_VFS_RD | MX_VFS_WR));
    if (mx_is_dir(&in))
        st->fds[idx].flags |= MX_VFS_DIR;
    st->fds[idx].in_use = 1;
    m->b[MXM_REF] = (uint8_t)(MX_VFS_FD_BASE + (unsigned)idx);
    return 0x00u;
}

static MX_RETAIN uint8_t op_read(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_fd_t *fd = mxm_fd(st, m->b[MXM_REF]);
    mx_inode_t in;
    uint32_t len, done = 0;
    uint16_t guest = mxm_get16(m, MXM_BUF);

    if (!fd)
        return 0x43u; /* invalid refnum */
    if (!(fd->flags & MX_VFS_RD))
        return 0x53u;
    if (!st->copy_out)
        return 0x53u;
    len = mxm_get32(m, MXM_D0);
    if (mx_read_inode(&st->fs, fd->ino, &in) != MX_OK)
        return 0x27u;
    while (done < len) {
        uint32_t chunk = len - done;
        uint16_t g;
        int32_t n;
        if (chunk > MX_STAGE_SIZE)
            chunk = MX_STAGE_SIZE;
        if (mxm_gaddr(guest, done, &g) != 0)
            break;
        n = mx_read(&st->fs, &in, fd->pos + done, mx_stage, chunk);
        if (n <= 0)
            break;
        if (st->copy_out(st->copy_ctx, g, mx_stage, (uint16_t)n) != 0)
            break;
        done += (uint32_t)n;
        if ((uint32_t)n < chunk)
            break;
    }
    fd->pos += done;
    mxm_put32(m, MXM_D0, done);
    return 0x00u;
}

static MX_RETAIN uint8_t op_write(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_fd_t *fd = mxm_fd(st, m->b[MXM_REF]);
    uint32_t len, done = 0;
    uint16_t guest = mxm_get16(m, MXM_BUF);

    if (!fd)
        return 0x43u; /* invalid refnum */
    if (fd->flags & MX_VFS_DIR)
        return 0xEDu; /* EISDIR */
    if (!(fd->flags & MX_VFS_WR))
        return 0x53u;
    if (!st->rw)
        return 0xEFu; /* EROFS */
    if (!st->copy_in)
        return 0x53u;
    len = mxm_get32(m, MXM_D0);
    while (done < len) {
        uint32_t chunk = len - done;
        uint16_t g;
        int32_t n;
        if (chunk > MX_STAGE_SIZE)
            chunk = MX_STAGE_SIZE;
        if (mxm_gaddr(guest, done, &g) != 0)
            break;
        if (st->copy_in(st->copy_ctx, mx_stage, g, (uint16_t)chunk) != 0)
            break;
        n = mx_write(&st->fs, fd->ino, fd->pos + done, mx_stage, chunk);
        if (n <= 0)
            break;
        done += (uint32_t)n;
        if ((uint32_t)n < chunk)
            break;
    }
    fd->pos += done;
    mxm_put32(m, MXM_D0, done);
    return 0x00u;
}

static MX_RETAIN uint8_t op_close(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_fd_t *fd = mxm_fd(st, m->b[MXM_REF]);
    if (!fd)
        return 0x43u;
    fd->in_use = 0;
    return 0x00u;
}

static MX_RETAIN uint8_t op_seek(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_fd_t *fd = mxm_fd(st, m->b[MXM_REF]);
    if (!fd)
        return 0x43u;
    fd->pos = mxm_get32(m, MXM_D0);
    return 0x00u;
}

static MX_RETAIN uint8_t op_create(mx_vfs_state_t *st, mx_mbox_t *m)
{
    uint16_t ino = 0;
    int e;
    if (!st->rw)
        return 0xEFu;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    e = mx_create(&st->fs, mx_path1, mxm_get16(m, MXM_MODE), &ino);
    if (e != MX_OK)
        return mx_vfs_err(e);
    mxm_put16(m, MXM_PTR2, ino);
    return 0x00u;
}

static MX_RETAIN uint8_t op_mkdir(mx_vfs_state_t *st, mx_mbox_t *m)
{
    uint16_t ino = 0;
    int e;
    if (!st->rw)
        return 0xEFu;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    e = mx_mkdir(&st->fs, mx_path1, mxm_get16(m, MXM_MODE), &ino);
    if (e != MX_OK)
        return mx_vfs_err(e);
    mxm_put16(m, MXM_PTR2, ino);
    return 0x00u;
}

static MX_RETAIN uint8_t op_unlink(mx_vfs_state_t *st, mx_mbox_t *m)
{
    if (!st->rw)
        return 0xEFu;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    return mx_vfs_err(mx_unlink(&st->fs, mx_path1));
}

static MX_RETAIN uint8_t op_rmdir(mx_vfs_state_t *st, mx_mbox_t *m)
{
    if (!st->rw)
        return 0xEFu;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    return mx_vfs_err(mx_rmdir(&st->fs, mx_path1));
}

static MX_RETAIN uint8_t op_rename(mx_vfs_state_t *st, mx_mbox_t *m)
{
    if (!st->rw)
        return 0xEFu;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    if (mxm_path(st, mxm_get16(m, MXM_PTR2), mx_path2) != MX_OK)
        return 0x53u;
    return mx_vfs_err(mx_rename_samedir(&st->fs, mx_path1, mx_path2));
}

static MX_RETAIN uint8_t op_stat(mx_vfs_state_t *st, mx_mbox_t *m)
{
    uint16_t ino = 0;
    mx_inode_t in;
    int e;
    if (mxm_path(st, mxm_get16(m, MXM_PTR1), mx_path1) != MX_OK)
        return 0x53u;
    e = mx_lookup(&st->fs, mx_path1, &ino, &in);
    if (e != MX_OK)
        return mx_vfs_err(e);
    mxm_put32(m, MXM_D0, in.size);
    mxm_put16(m, MXM_MODE, in.mode);
    mxm_put16(m, MXM_PTR2, ino);
    /* A2-590: the inode gid carries the ProDOS aux type / load address; STAT
     * returns it in MXM_BUF, which READ/WRITE do not use on the reply path.
     * Verbatim, including 0 (A2-593: no 0 -> $0800 substitution). */
    mxm_put16(m, MXM_BUF, in.gid);
    m->b[MXM_NLINK] = (uint8_t)in.nlinks;
    m->b[MXM_REF] = mx_is_dir(&in) ? 1u : 0u;
    return 0x00u;
}

static MX_RETAIN uint8_t op_trunc(mx_vfs_state_t *st, mx_mbox_t *m)
{
    mx_fd_t *fd = mxm_fd(st, m->b[MXM_REF]);
    uint32_t size;
    int e;
    if (!fd)
        return 0x43u;
    if (fd->flags & MX_VFS_DIR)
        return 0xEDu;
    if (!st->rw)
        return 0xEFu;
    size = mxm_get32(m, MXM_D0);
    e = mx_truncate(&st->fs, fd->ino, size);
    if (e != MX_OK)
        return mx_vfs_err(e);
    if (fd->pos > size)
        fd->pos = size;
    return 0x00u;
}

static MX_RETAIN uint8_t op_sync(mx_vfs_state_t *st, mx_mbox_t *m)
{
    (void)m;
    if (!st->rw)
        return 0xEFu;
    return mx_vfs_err(mx_sync(&st->fs));
}

MX_RETAIN uint8_t mx_vfs_dispatch(mx_vfs_state_t *st, mx_mbox_t *m)
{
    if (!st || !m)
        return 0x53u;
    switch (m->b[MXM_OP]) {
    case VFS_MOUNT:  return op_mount(st, m);
    case VFS_OPEN:   return op_open(st, m);
    case VFS_READ:   return op_read(st, m);
    case VFS_WRITE:  return op_write(st, m);
    case VFS_CLOSE:  return op_close(st, m);
    case VFS_CREATE: return op_create(st, m);
    case VFS_MKDIR:  return op_mkdir(st, m);
    case VFS_UNLINK: return op_unlink(st, m);
    case VFS_RMDIR:  return op_rmdir(st, m);
    case VFS_RENAME: return op_rename(st, m);
    case VFS_STAT:   return op_stat(st, m);
    case VFS_TRUNC:  return op_trunc(st, m);
    case VFS_SYNC:   return op_sync(st, m);
    case VFS_SEEK:   return op_seek(st, m);
    default:         return 0x53u;
    }
}
