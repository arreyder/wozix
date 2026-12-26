/* Directory reading for maux programs: OPEN the directory, READ 512-byte
 * blocks, walk the 39-byte entries (ProDOS 8 TRM ch. B.2; maux docs/
 * SYSCALL.md item 7), PLUS synthetic directory support for "/", "/dev",
 * and "/mnt" via SYS_VROOT, SYS_DEVLIST and MLI_ONLINE (matching maux's
 * liba/readsyn.s without polling unmounted 5.25" Disk II drives). */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <dirent.h>
#include "internal.h"

#define SYN_NONE 0
#define SYN_ROOT 0x80
#define SYN_DEV  0x81
#define SYN_MNT  0x82

static const char *const dev_fixed[7] = {
    "tty", "tty0", "tty1", "tty2", "tty3", "ttya0", "null"
};

/* The 512-byte block buffer is allocated separately (only SYN_NONE
 * directories read whole blocks; SYS_DEVLIST writes at most 17 bytes
 * -- DEVLST is capped at 16 entries in the kernel -- and SYN_ROOT
 * never touches blk).  Keeping it out of the malloc'd header keeps
 * opendir("/")//dev//mnt at ~88 bytes so a heap-tight program (cc65
 * cposix2 after A2-3751) does not fail its first opendir with
 * ENOMEM where the old 544-byte header allocation did. */
#define DIR_BLK_SIZE 512
#define DIR_SYN_BLK_SIZE 32

struct maux_dir {
    int fd;
    unsigned char syn;          /* SYN_NONE or SYN_ROOT/DEV/MNT */
    unsigned char entlen, epb;  /* entry length, entries per block (or syn idx/phase) */
    unsigned fcount, seen;      /* active entries promised / returned (or devcnt) */
    unsigned char slot;         /* next entry slot in blk (0-based) */
    unsigned index;             /* entries walked, for d_ino */
    unsigned char *blk;         /* DIR_BLK_SIZE for SYN_NONE, DIR_SYN_BLK_SIZE for SYN_DEV/MNT, NULL for SYN_ROOT */
    union {
        struct maux_dirent m;
        struct dirent p;
    } ent;
};

static int readblk(struct maux_dir *d)
{
    int n;
    if (!d->blk) {
        d->blk = malloc(DIR_BLK_SIZE);
        if (!d->blk) {
            errno = ENOMEM;
            return -1;
        }
    }
    n = read(d->fd, d->blk, DIR_BLK_SIZE);
    if (n == DIR_BLK_SIZE)
        return 0;
    if (n >= 0)                 /* directories are whole blocks */
        errno = ENOTDIR;
    return -1;
}

static int start(struct maux_dir *d)
{
    if (readblk(d) < 0)
        return -1;
    if ((d->blk[4] & 0xF0) < 0xE0) {    /* $E/$F: a directory header */
        errno = ENOTDIR;
        return -1;
    }
    d->entlen = d->blk[0x23];
    d->epb = d->blk[0x24];
    d->fcount = d->blk[0x25] | (d->blk[0x26] << 8);
    d->seen = 0;
    d->slot = 1;                /* slot 0 is the header */
    d->index = 0;
    return 0;
}

/* Classify path via SYS_VROOT op 5; returns SYN_ROOT/DEV/MNT or 0. */
static unsigned char classify_syn(const char *path)
{
    unsigned char p[4];
    unsigned r;
    if (maux_mkpath(maux_path, path) != 0)
        return 0;
    p[0] = 5;
    p[1] = (unsigned char)(unsigned)maux_path;
    p[2] = (unsigned)maux_path >> 8;
    p[3] = 0;
    r = maux_syscall_a(SYS_VROOT, p);
    if (!(r & 0x100)) {
        unsigned char c = (unsigned char)(r & 0xFF);
        /* A2-3139: the direct kernel answers 0 for a successful op 5 that
         * names an ordinary path -- its / and /mnt are real Minix
         * directories (only /dev is synthetic).  Trust that answer; the
         * old code fell through to the string fallback and kept listing
         * the stale synthetic root/volume tables instead of a mount. */
        if (c >= SYN_ROOT && c <= SYN_MNT)
            return c;
        return 0;
    }
    /* Fallback for stock kernels where VROOT op 5 may return ERR_INVAL */
    if (maux_path[0] == 1 && maux_path[1] == '/')
        return SYN_ROOT;
    if (maux_path[0] == 4 && maux_path[1] == '/') {
        char a = maux_path[2] | 0x20, b = maux_path[3] | 0x20, c = maux_path[4] | 0x20;
        if (a == 'd' && b == 'e' && c == 'v')
            return SYN_DEV;
        if (a == 'm' && b == 'n' && c == 't')
            return SYN_MNT;
    }
    return 0;
}

static int syn_init(struct maux_dir *d, unsigned char mode)
{
    void *dp[1];
    unsigned r;
    d->fd = -1;
    d->syn = mode;
    d->entlen = 0;
    d->epb = 0;
    d->index = 0;
    d->fcount = 0;
    d->blk = 0;
    if (mode == SYN_DEV || mode == SYN_MNT) {
        d->blk = malloc(DIR_SYN_BLK_SIZE);
        if (!d->blk)
            return -1;
        dp[0] = d->blk;
        r = maux_syscall_a(SYS_DEVLIST, dp);
        if (!(r & 0x100)) {
            d->fcount = r & 0xFF;
            if (d->fcount > DIR_SYN_BLK_SIZE)
                d->fcount = DIR_SYN_BLK_SIZE;   /* kernel caps DEVLST at 16 */
        }
    }
    return 0;
}

MAUX_DIR *maux_opendir(const char *path)
{
    struct maux_dir *d;
    unsigned char syn;
    int err;
    if ((d = malloc(sizeof(struct maux_dir))) == 0) {
        errno = ENOMEM;
        return 0;
    }
    d->blk = 0;   /* SYN_NONE: readblk() allocates lazily; closedir frees */
    syn = classify_syn(path);
    if (syn) {
        if (syn_init(d, syn) < 0) {
            free(d);
            errno = ENOMEM;
            return 0;
        }
        return d;
    }
    d->syn = SYN_NONE;
    if ((d->fd = open(path, O_RDONLY)) < 0) {
        free(d);
        return 0;
    }
    if (start(d) < 0) {
        err = errno;
        maux_closedir(d);
        errno = err;
        return 0;
    }
    return d;
}

/* Produce next synthetic entry name and type; returns 1 if valid, 0 at EOF. */
static int syn_next(struct maux_dir *d, char *outname, unsigned char *dtype,
                    unsigned char *ptype, unsigned char *stype)
{
    unsigned char p[4], onbuf[32], n, i;
    if (d->syn == SYN_ROOT) {
        p[0] = 0;                       /* VROOT op 0: ROW */
        p[1] = (unsigned char)(unsigned)onbuf;
        p[2] = (unsigned)onbuf >> 8;
        p[3] = d->entlen++;
        if (maux_syscall(SYS_VROOT, p) != 0 || onbuf[0] == 0)
            return 0;
        n = (unsigned char)(onbuf[0] - 1);
        if (n > 15)
            n = 15;
        for (i = 0; i < n; ++i)
            outname[i] = (char)(onbuf[1 + i] & 0x7F);
        outname[n] = 0;
        *dtype = DT_DIR;
        *ptype = 0x0F;
        *stype = 0x0D;
        ++d->index;
        return 1;
    }
    if (d->syn == SYN_MNT) {
        while (d->entlen < d->fcount) {
            unsigned char u = d->blk[d->entlen++];
            if ((u & 3) == 1)
                continue;               /* unmounted Disk II: never poll */
            p[0] = 2;
            p[1] = u & 0xF0;
            p[2] = (unsigned char)(unsigned)onbuf;
            p[3] = (unsigned)onbuf >> 8;
            if (maux_syscall(MLI_ONLINE, p) != 0)
                continue;
            n = onbuf[0] & 0x0F;
            if (!n)
                continue;
            for (i = 0; i < n; ++i)
                outname[i] = (char)(onbuf[1 + i] & 0x7F);
            outname[n] = 0;
            *dtype = DT_DIR;
            *ptype = 0x0F;
            *stype = 0x0F;
            ++d->index;
            return 1;
        }
        return 0;
    }
    if (d->syn == SYN_DEV) {
        if (d->epb == 0) {
            if (d->entlen < 7) {
                strcpy(outname, dev_fixed[d->entlen++]);
                *dtype = DT_CHR;
                *ptype = 0;
                *stype = 0;
                ++d->index;
                return 1;
            }
            d->epb = 1;
            d->entlen = 0;
        }
        if (d->entlen < d->fcount) {
            unsigned char u = d->blk[d->entlen++];
            unsigned char sl = (u >> 4) & 7;
            unsigned char dr = (u & 0x80) ? 2 : 1;
            outname[0] = 's';
            outname[1] = (char)('0' + sl);
            outname[2] = 'd';
            outname[3] = (char)('0' + dr);
            outname[4] = 0;
            *dtype = DT_BLK;
            *ptype = 0;
            *stype = 0;
            ++d->index;
            return 1;
        }
        return 0;
    }
    return 0;
}

/* Next active entry, or 0 (errno 0 at the end). */
static unsigned char *next(struct maux_dir *d)
{
    unsigned char *e;
    for (;;) {
        if (d->seen >= d->fcount) {
            errno = 0;
            return 0;
        }
        if (d->slot >= d->epb) {
            if (readblk(d) < 0)
                return 0;
            d->slot = 0;
        }
        e = d->blk + 4 + d->slot * d->entlen;
        ++d->slot;
        ++d->index;
        if ((e[0] & 0x0F) != 0 && (e[0] & 0xF0) != 0)
            break;              /* active (storage type 0 = deleted) */
    }
    ++d->seen;
    return e;
}

/* Case-decode an entry name into dst (31 bytes).  The entry stride decides
 * whether the A2-1920 wide continuation exists: a direct-boot Minix
 * directory holding a name longer than 15 characters is synthesized with
 * 56-byte entries whose e[39] is the full length (16..30) and e[40..54] the
 * characters after the standard 15.  Standard 39-byte ProDOS entries (a
 * real ProDOS volume, or a direct directory of short names) have no
 * continuation and behave exactly as before. */
static void name(char *dst, const unsigned char *e, unsigned char entlen)
{
    unsigned char len = e[0] & 0x0F, i;
    unsigned flags = e[0x1C] | (e[0x1D] << 8);
    if (!(flags & 0x8000))
        flags = 0;
    for (i = 0; i < len; ++i) {
        char c = e[1 + i] & 0x7F;
        flags <<= 1;
        if ((flags & 0x8000) && c >= 'A' && c <= 'Z')
            c |= 0x20;
        dst[i] = c;
    }
    if (entlen >= 40 && e[39] > 15) {
        unsigned char full = e[39];
        if (full > 30)
            full = 30;
        for (i = 15; i < full; ++i)
            dst[i] = (char)(e[40 + i - 15] & 0x7F);
        len = full;
    }
    dst[len] = 0;
}

#define BLOCKS(e) ((e)[0x13] | ((e)[0x14] << 8))
#define SIZE(e) ((e)[0x15] | ((unsigned)(e)[0x16] << 8) | ((unsigned long)(e)[0x17] << 16))
#define AUX(e) ((e)[0x1F] | ((e)[0x20] << 8))

struct maux_dirent *maux_readdir(MAUX_DIR *d)
{
    unsigned char *e;
    if (d->syn) {
        unsigned char dt, pt, st;
        if (!syn_next(d, d->ent.m.d_name, &dt, &pt, &st))
            return 0;
        d->ent.m.d_type = pt;
        d->ent.m.d_storage = st;
        d->ent.m.d_aux = 0;
        d->ent.m.d_size = 0;
        d->ent.m.d_blocks = 0;
        return &d->ent.m;
    }
    e = next(d);
    if (!e)
        return 0;
    name(d->ent.m.d_name, e, d->entlen);
    d->ent.m.d_storage = e[0] >> 4;
    d->ent.m.d_type = e[0x10];
    d->ent.m.d_blocks = BLOCKS(e);
    d->ent.m.d_size = SIZE(e);
    d->ent.m.d_aux = AUX(e);
    return &d->ent.m;
}

int maux_closedir(MAUX_DIR *d)
{
    int r = d->syn ? 0 : close(d->fd);
    free(d->blk);
    free(d);
    return r;
}

/* ---- POSIX ---------------------------------------------------------------- */
DIR *opendir(const char *path)
{
    return maux_opendir(path);
}

struct dirent *readdir(DIR *d)
{
    unsigned char *e;
    if (d->syn) {
        unsigned char dt, pt, st;
        if (!syn_next(d, d->ent.p.d_name, &dt, &pt, &st))
            return 0;
        d->ent.p.d_ino = d->index;
        d->ent.p.d_type = dt;
        d->ent.p.d_ptype = pt;
        d->ent.p.d_storage = st;
        d->ent.p.d_blocks = 0;
        d->ent.p.d_size = 0;
        d->ent.p.d_auxtype = 0;
        return &d->ent.p;
    }
    e = next(d);
    if (!e)
        return 0;
    name(d->ent.p.d_name, e, d->entlen);
    d->ent.p.d_ino = d->index;
    d->ent.p.d_storage = e[0] >> 4;
    d->ent.p.d_ptype = e[0x10];
    d->ent.p.d_type = (d->ent.p.d_storage == 0x0D || d->ent.p.d_ptype == 0x0F) ? DT_DIR : DT_REG;
    d->ent.p.d_blocks = BLOCKS(e);
    d->ent.p.d_size = SIZE(e);
    d->ent.p.d_auxtype = AUX(e);
    return &d->ent.p;
}

int closedir(DIR *d)
{
    return maux_closedir(d);
}

void rewinddir(DIR *d)
{
    if (d->syn) {
        d->entlen = 0;
        d->epb = 0;
        d->index = 0;
        return;
    }
    lseek(d->fd, 0, SEEK_SET);
    start(d);
}
