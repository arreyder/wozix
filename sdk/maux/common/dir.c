/* Directory reading for maux programs: OPEN the directory, READ 512-byte
 * blocks, walk the 39-byte entries (ProDOS 8 TRM ch. B.2; maux docs/
 * SYSCALL.md item 7). Same walk as maux's src/liba/readdir.s, including
 * the case decoding. */
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include "../include/maux.h"

struct maux_dir {
    int fd;
    unsigned char entlen, epb;  /* entry length, entries per block */
    unsigned fcount, seen;      /* active entries promised / returned */
    unsigned char slot;         /* next entry slot in blk (0-based) */
    unsigned char blk[512];
    struct maux_dirent ent;
};

static struct maux_dir dir;

static int readblk(void)
{
    int n = read(dir.fd, dir.blk, sizeof dir.blk);
    if (n == sizeof dir.blk)
        return 0;
    if (n >= 0)
        errno = EIO;            /* a short directory block */
    return -1;
}

MAUX_DIR *maux_opendir(const char *path)
{
    if (dir.fd) {
        errno = EMFILE;
        return 0;
    }
    if ((dir.fd = open(path, O_RDONLY)) < 0) {
        dir.fd = 0;
        return 0;
    }
    if (readblk() < 0) {
        int err = errno;
        maux_closedir(&dir);
        errno = err;
        return 0;
    }
    if ((dir.blk[4] & 0xF0) < 0xE0) {   /* $E/$F: a directory header */
        maux_closedir(&dir);
        errno = ENOENT;
        return 0;
    }
    dir.entlen = dir.blk[0x23];
    dir.epb = dir.blk[0x24];
    dir.fcount = dir.blk[0x25] | (dir.blk[0x26] << 8);
    dir.seen = 0;
    dir.slot = 1;               /* slot 0 is the header */
    return &dir;
}

struct maux_dirent *maux_readdir(MAUX_DIR *d)
{
    unsigned char *e, len, i;
    unsigned flags;
    for (;;) {
        if (d->seen >= d->fcount) {
            errno = 0;
            return 0;
        }
        if (d->slot >= d->epb) {
            if (readblk() < 0)
                return 0;
            d->slot = 0;
        }
        e = d->blk + 4 + d->slot * d->entlen;
        ++d->slot;
        if ((len = e[0] & 0x0F) != 0 && (e[0] & 0xF0) != 0)
            break;              /* active (storage type 0 = deleted) */
    }
    ++d->seen;
    flags = e[0x1C] | (e[0x1D] << 8);
    if (!(flags & 0x8000))
        flags = 0;
    for (i = 0; i < len; ++i) {
        char c = e[1 + i] & 0x7F;
        flags <<= 1;
        if ((flags & 0x8000) && c >= 'A' && c <= 'Z')
            c |= 0x20;
        d->ent.d_name[i] = c;
    }
    d->ent.d_name[len] = 0;
    d->ent.d_storage = e[0] >> 4;
    d->ent.d_type = e[0x10];
    d->ent.d_blocks = e[0x13] | (e[0x14] << 8);
    d->ent.d_size = e[0x15] | ((unsigned)e[0x16] << 8) | ((unsigned long)e[0x17] << 16);
    d->ent.d_aux = e[0x1F] | (e[0x20] << 8);
    return &d->ent;
}

int maux_closedir(MAUX_DIR *d)
{
    int r = close(d->fd);
    d->fd = 0;
    return r;
}
