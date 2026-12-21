/* stat/lstat/fstat for maux programs. ProDOS GET_FILE_INFO has no byte
 * size, so stat() opens a *file* for GET_EOF (find(1)'s -size does the
 * same in maux).  A directory's st_size comes from the GFI block count
 * alone (A2-2119): the VFS synthesizes its whole ProDOS listing on
 * OPEN, and stat() never pays for that. */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include "internal.h"

/* A2-2465: 11 parameters ask the direct kernel (PRC_GFI, kernel patch
 * 0050, and pdos.c do_get_info) for a file's EOF in place of the create
 * date and time: +14..+16, with $FF at +17, an hour no ProDOS time has
 * (its create date is always the mod date).  The list stays the 18 bytes
 * of ProDOS's 10.  Any other answer (an older kernel, which reads only
 * the count's path; tmpfs; "/dev"; ProDOS) is the ordinary 10 fields, and
 * a file then takes the OPEN + GET_EOF + CLOSE path.
 *
 * A2-2800: 12 parameters ask the direct kernel for the real Minix mode
 * (pdos.c do_get_info) in +18..+19, after the same EOF at +14..+16 and
 * $FF at +17; the ProDOS fields stay byte-identical.  When the answer has
 * no $FF at +17 (tmpfs, "/dev", an older kernel, ProDOS) the mode stays
 * fill()'s access-byte synthesis. */
static unsigned char gfi[20];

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
    unsigned char e;
    memset(st, 0, sizeof *st);
    if ((e = maux_mkpath(maux_path, path)) != 0)
        return maux_fail(e);
    gfi[0] = 12;
    gfi[1] = (unsigned char)(unsigned)maux_path;
    gfi[2] = (unsigned)maux_path >> 8;
    if ((e = maux_syscall(MLI_GETINFO, gfi)) != 0)
        return maux_fail(e);
    fill(st, gfi[3], gfi[4], gfi[7]);
    st->st_auxtype = gfi[5] | (gfi[6] << 8);
    st->st_blocks = gfi[8] | (gfi[9] << 8);
    st->st_mtime = st->st_atime = maux_prodos_time(gfi[10] | (gfi[11] << 8), gfi[12] | (gfi[13] << 8));
    if (gfi[17] == 0xFF) {          /* the EOF is there */
        st->st_ctime = st->st_mtime;
        st->st_mode = (mode_t)(gfi[18] | ((unsigned)gfi[19] << 8));  /* A2-2800 */
    } else {
        st->st_ctime = maux_prodos_time(gfi[14] | (gfi[15] << 8),
                                        gfi[16] | (gfi[17] << 8));
    }
    if (gfi[7] == 0x0F)             /* volume: st_size stays 0 */
        return 0;
    if (gfi[7] == 0x0D) {           /* subdirectory (A2-2119) */
        /* st_size from GET_FILE_INFO alone: `blocks` is the Minix inode
         * size rounded up to 512-byte ProDOS blocks, i.e. size << 9.
         * A2-2510: the plain C shift keeps cc65 from emitting byte-write
         * pointer arithmetic (~130 B of MAIN in every cc65 stat() caller;
         * the shift helper is 12 B and shared).  No OPEN+GET_EOF+CLOSE:
         * that made the VFS walk every entry to count the synthesized
         * ProDOS listing (1.12 M cycles for the 216-entry /bin).  Legacy
         * ProDOS OPEN+READ on a directory still synthesizes
         * byte-for-byte. */
        unsigned blk = (unsigned)gfi[8] | ((unsigned)gfi[9] << 8);
        st->st_size = (unsigned long)blk << 9;
        return 0;
    }
    if (gfi[17] != 0xFF) {
        /* no EOF from the kernel: OPEN + GET_EOF + CLOSE (read intent,
         * as maux's find -size).  The lists reuse gfi, whose fields are
         * read by now: OPEN at +3 (ref at +8), GET_EOF and CLOSE at +12,
         * so GET_EOF leaves the EOF at +14 just where the kernel puts it
         * (0 if OPEN or GET_EOF fails, as before).  A2-2510: direct gfi
         * indexing avoids cc65 pointer-offset codegen (op[] was a second
         * pointer), and eof3() replaces a 3-byte memcpy call. */
        gfi[3] = 0x83;
        gfi[4] = gfi[1];
        gfi[5] = gfi[2];
        gfi[6] = gfi[7] = gfi[8] = 0;
        gfi[14] = gfi[15] = gfi[16] = 0;
        if (maux_syscall(MLI_OPEN, gfi + 3) == 0) {
            gfi[12] = 2;
            gfi[13] = gfi[8];
            maux_syscall(MLI_GETEOF, gfi + 12);
            gfi[12] = 1;
            maux_syscall(MLI_CLOSE, gfi + 12);
        }
    }
    st->st_size = eof3(gfi + 14);   /* the EOF, little-endian */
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
