/* stat/lstat/fstat for maux programs. ProDOS GET_FILE_INFO has no byte
 * size, so stat() also opens the file for GET_EOF (find(1)'s -size does
 * the same in maux). */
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
    unsigned char e, op[6], ep[5];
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
    if (gfi[7] == 0x0F) {           /* volume directory: aux = total blocks */
        st->st_size = 0;
        return 0;
    }
    /* size: OPEN + GET_EOF + CLOSE (read intent, as maux's find -size) */
    op[0] = 0x83;
    op[1] = (unsigned char)(unsigned)maux_path;
    op[2] = (unsigned)maux_path >> 8;
    op[3] = op[4] = op[5] = 0;
    if (maux_syscall(MLI_OPEN, op) == 0) {
        ep[0] = 2;
        ep[1] = op[5];
        if (maux_syscall(MLI_GETEOF, ep) == 0)
            st->st_size = eof3(ep + 2);
        ep[0] = 1;
        maux_syscall(MLI_CLOSE, ep);
    }
    return 0;
}

int lstat(const char *path, struct stat *st)
{
    return stat(path, st);          /* ProDOS has no links */
}

/* A2-2085: lstat() without st_size -- GET_FILE_INFO only.  stat() opens
 * the file for GET_EOF, and on the Minix VFS opening a *directory*
 * synthesizes its whole ProDOS-format listing: sim.c prices
 * OPEN+GET_EOF+CLOSE of a 216-entry /bin at ~1.12 M cycles against ~39 K
 * for GET_FILE_INFO.  Callers that only need the type/mode (ls deciding
 * whether an operand is a directory) use this; st_size and st_blocks
 * are left 0 and every other field matches stat().  Kept separate from
 * stat() so no other tool's bytes change; LLVM-MOS only, since ld65 links
 * whole objects and would grow every cc65 stat() user. */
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
