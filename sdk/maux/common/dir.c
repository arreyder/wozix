/* Directory reading for maux programs: OPEN the directory, READ 512-byte
 * blocks, walk the 39-byte entries (ProDOS 8 TRM ch. B.2; maux docs/
 * SYSCALL.md item 7). Same walk as maux's src/liba/readdir.s, including
 * the case decoding. Each open directory is a malloc'd struct holding one
 * fd (maux allows 8 per process) and one block. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include "../include/maux.h"

struct maux_dir {
    int fd;
    unsigned char entlen, epb;  /* entry length, entries per block */
    unsigned fcount, seen;      /* active entries promised / returned */
    unsigned char slot;         /* next entry slot in blk (0-based) */
    unsigned index;             /* entries walked, for d_ino */
    unsigned char blk[512];
    union {
        struct maux_dirent m;
        struct dirent p;
    } ent;
};

static int readblk(struct maux_dir *d)
{
    int n = read(d->fd, d->blk, sizeof d->blk);
    if (n == sizeof d->blk)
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

MAUX_DIR *maux_opendir(const char *path)
{
    struct maux_dir *d;
    int err;
    /* (cc65 rejects sizeof *d in d's own initializer) */
    if ((d = malloc(sizeof(struct maux_dir))) == 0) {
        errno = ENOMEM;
        return 0;
    }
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

static void name(char *dst, const unsigned char *e)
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
    dst[len] = 0;
}

#define BLOCKS(e) ((e)[0x13] | ((e)[0x14] << 8))
#define SIZE(e) ((e)[0x15] | ((unsigned)(e)[0x16] << 8) | ((unsigned long)(e)[0x17] << 16))
#define AUX(e) ((e)[0x1F] | ((e)[0x20] << 8))

struct maux_dirent *maux_readdir(MAUX_DIR *d)
{
    unsigned char *e = next(d);
    if (!e)
        return 0;
    name(d->ent.m.d_name, e);
    d->ent.m.d_storage = e[0] >> 4;
    d->ent.m.d_type = e[0x10];
    d->ent.m.d_blocks = BLOCKS(e);
    d->ent.m.d_size = SIZE(e);
    d->ent.m.d_aux = AUX(e);
    return &d->ent.m;
}

int maux_closedir(MAUX_DIR *d)
{
    int r = close(d->fd);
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
    unsigned char *e = next(d);
    if (!e)
        return 0;
    name(d->ent.p.d_name, e);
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
    lseek(d->fd, 0, SEEK_SET);
    start(d);
}
