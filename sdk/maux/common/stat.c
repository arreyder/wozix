/* stat/lstat/fstat for maux programs. ProDOS GET_FILE_INFO has no byte
 * size, so stat() opens a *file* for GET_EOF (find(1)'s -size does the
 * same in maux).  A directory's st_size comes from the GFI block count
 * alone (A2-2119): the VFS synthesizes its whole ProDOS listing on
 * OPEN, and stat() never pays for that. */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include "internal.h"

static unsigned char gfi[18];

static void fill(struct stat *st, unsigned char access, unsigned char type,
                 unsigned char storage)
{
    mode_t m;
    st->st_access = access;
    st->st_ptype = type;
    st->st_storage = storage;
    if (type == 0x0F || storage == 0x0D || storage == 0x0F)
        m = S_IFDIR | 0111;     /* directories are searchable */
    else
        m = S_IFREG | ((type == 0x06 || type == 0xFF) ? 0111 : 0);
    if (access & 0x01)
        m |= 0444;
    if (access & 0x02)
        m |= 0222;
    st->st_mode = m;
    st->st_nlink = 1;
    st->st_blksize = 512;
}

static unsigned long eof3(const unsigned char *p)
{
    return p[0] | ((unsigned)p[1] << 8) | ((unsigned long)p[2] << 16);
}

int stat(const char *path, struct stat *st)
{
    unsigned char e, op[8];
    memset(st, 0, sizeof *st);
    if ((e = maux_mkpath(maux_path, path)) != 0)
        return maux_fail(e);
    gfi[0] = 10;
    gfi[1] = (unsigned char)(unsigned)maux_path;
    gfi[2] = (unsigned)maux_path >> 8;
    if ((e = maux_syscall(MLI_GETINFO, gfi)) != 0)
        return maux_fail(e);
    fill(st, gfi[3], gfi[4], gfi[7]);
    st->st_auxtype = gfi[5] | (gfi[6] << 8);
    st->st_blocks = gfi[8] | (gfi[9] << 8);
    st->st_mtime = st->st_atime = maux_prodos_time(gfi[10] | (gfi[11] << 8), gfi[12] | (gfi[13] << 8));
    st->st_ctime = maux_prodos_time(gfi[14] | (gfi[15] << 8), gfi[16] | (gfi[17] << 8));
    if (gfi[7] == 0x0F)             /* volume: st_size stays 0 */
        return 0;
    if (gfi[7] == 0x0D) {           /* subdirectory (A2-2119) */
        /* st_size from GET_FILE_INFO alone: `blocks` is the Minix inode
         * size rounded up to 512-byte ProDOS blocks, i.e. size << 9.
         * The 6502 is little-endian, so the block count's bits are
         * written straight into the 32-bit size.  No OPEN+GET_EOF+CLOSE:
         * that made the
         * VFS walk every entry to count the synthesized ProDOS listing
         * (1.12 M cycles for the 216-entry /bin).  Legacy ProDOS
         * OPEN+READ on a directory still synthesizes byte-for-byte. */
        unsigned blk = (unsigned)gfi[8] | ((unsigned)gfi[9] << 8);
        unsigned char *sz = (unsigned char *)&st->st_size;
        sz[1] = (unsigned char)(blk << 1);      /* st_size = blk << 9 */
        sz[2] = (unsigned char)(blk >> 7);
        sz[3] = (unsigned char)(blk >> 15);
        return 0;
    }
    /* size: OPEN + GET_EOF + CLOSE (read intent, as maux's find -size) */
    op[0] = 0x83;
    op[1] = (unsigned char)(unsigned)maux_path;
    op[2] = (unsigned)maux_path >> 8;
    op[3] = op[4] = op[5] = 0;
    if (maux_syscall(MLI_OPEN, op) == 0) {
        op[0] = 2;
        op[1] = op[5];
        if (maux_syscall(MLI_GETEOF, op) == 0)
            st->st_size = eof3(op + 2);
        op[0] = 1;
        maux_syscall(MLI_CLOSE, op);
    }
    return 0;
}

int lstat(const char *path, struct stat *st)
{
    return stat(path, st);          /* ProDOS has no links */
}

/* A2-2085: lstat() without st_size -- GET_FILE_INFO only.  stat() opens
 * a *file* for GET_EOF, and on the Minix VFS opening a file is a plain
 * inode read.  Callers that only need the type/mode (ls deciding
 * whether an operand is a directory) use this; st_size, st_blocks and
 * the times are left 0 and every other field matches stat().  Kept
 * separate from stat() so no other tool's bytes change; LLVM-MOS only,
 * since ld65 links whole objects and would grow every cc65 stat() user. */
#ifndef __CC65__
int maux_lstat_type(const char *path, struct stat *st)
{
    unsigned char e;
    memset(st, 0, sizeof *st);
    if ((e = maux_mkpath(maux_path, path)) != 0)
        return maux_fail(e);
    gfi[0] = 10;
    gfi[1] = (unsigned char)(unsigned)maux_path;
    gfi[2] = (unsigned)maux_path >> 8;
    if ((e = maux_syscall(MLI_GETINFO, gfi)) != 0)
        return maux_fail(e);
    fill(st, gfi[3], gfi[4], gfi[7]);
    st->st_auxtype = gfi[5] | (gfi[6] << 8);
    return 0;
}
#endif

int fstat(int fd, struct stat *st)
{
    int t = maux_fdstat(fd);
    unsigned char ep[5];
    memset(st, 0, sizeof *st);
    if (t < 0)
        return -1;
    st->st_nlink = 1;
    st->st_blksize = 512;
    if (t >= FD_DEV_BASE) {
        st->st_mode = S_IFCHR | 0666;
        st->st_dev = t;
    } else if (t == FDST_PIPE_R || t == FDST_PIPE_W) {
        st->st_mode = S_IFIFO | 0600;
    } else if (t == FDST_BLK) {
        st->st_mode = S_IFBLK | 0600;
    } else {
        st->st_mode = S_IFREG | 0666;
        ep[0] = 2;
        ep[1] = (unsigned char)fd;
        if (maux_syscall(MLI_GETEOF, ep) == 0)
            st->st_size = eof3(ep + 2);
        st->st_blocks = (st->st_size + 511) / 512;
    }
    return 0;
}
