/* Bank-aware memory over SYS_POOL (include/bankmem.h). */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include "../include/bankmem.h"

#define SYS_POOL 27
#define P_ALLOC 0
#define P_FREE 1
#define P_READ 2
#define P_WRITE 3
#define P_COPY 4
#define P_STAT 5
#define PAGES 190

static struct {
    unsigned char n;            /* banks; 0 = slot unused */
    unsigned char *kh;          /* kernel handles, n of them */
} tab[BM_MAX_HANDLES];
static unsigned long ncalls;

static unsigned char parm[9];

int maux_pool(unsigned char op, unsigned char h, unsigned addr, void *buf, unsigned len, unsigned char h2)
{
    unsigned r;
    parm[0] = op;
    parm[1] = h;
    parm[2] = (unsigned char)addr;
    parm[3] = addr >> 8;
    parm[4] = (unsigned char)(unsigned)buf;
    parm[5] = (unsigned)buf >> 8;
    parm[6] = (unsigned char)len;
    parm[7] = len >> 8;
    parm[8] = h2;
    ++ncalls;
    r = maux_syscall_a(SYS_POOL, parm);
    if (r & 0x100)
        return maux_fail((unsigned char)r);
    return r & 0xFF;
}

unsigned long bm_syscalls(void)
{
    return ncalls;
}

static int valid(bm_handle h)
{
    if (h < 0 || h >= BM_MAX_HANDLES || !tab[h].n) {
        errno = EINVAL;
        return 0;
    }
    return 1;
}

bm_handle bm_alloc(unsigned long size)
{
    unsigned char n, i;
    int k, h;
    unsigned long banks;
    if (size > 255UL * BM_BANK_BYTES) {
        errno = ENOMEM;
        return -1;
    }
    banks = (size + BM_BANK_BYTES - 1) / BM_BANK_BYTES;
    if (!banks)
        banks = 1;
    for (h = 0; h < BM_MAX_HANDLES && tab[h].n; ++h)
        ;
    if (h == BM_MAX_HANDLES) {
        errno = EMFILE;
        return -1;
    }
    n = (unsigned char)banks;
    if ((tab[h].kh = malloc(n)) == 0) {
        errno = ENOMEM;
        return -1;
    }
    for (i = 0; i < n; ++i) {
        if ((k = maux_pool(P_ALLOC, 0, 0, 0, 0, 0)) < 0) {
            while (i)
                maux_pool(P_FREE, tab[h].kh[--i], 0, 0, 0, 0);
            free(tab[h].kh);
            return -1;
        }
        tab[h].kh[i] = (unsigned char)k;
    }
    tab[h].n = n;
    return h;
}

int bm_free(bm_handle h)
{
    unsigned char i;
    if (!valid(h))
        return -1;
    for (i = 0; i < tab[h].n; ++i)
        maux_pool(P_FREE, tab[h].kh[i], 0, 0, 0, 0);
    free(tab[h].kh);
    tab[h].n = 0;
    return 0;
}

unsigned long bm_size(bm_handle h)
{
    return valid(h) ? tab[h].n * BM_BANK_BYTES : 0;
}

/* offset -> kernel handle, bank address, bytes left in that bank */
static int locate(bm_handle h, unsigned long off, unsigned char *kh, unsigned *addr, unsigned *left)
{
    unsigned page = (unsigned)(off >> 8);
    unsigned char b = (unsigned char)(page / PAGES), pg = (unsigned char)(page % PAGES);
    if ((off >> 8) > 0xFFFFUL || b >= tab[h].n) {
        errno = EINVAL;
        return -1;
    }
    *kh = tab[h].kh[b];
    *addr = ((unsigned)(pg + 2) << 8) | (unsigned char)off;
    *left = 0xC000 - *addr;
    return 0;
}

static int xfer(unsigned char op, bm_handle h, unsigned long off, unsigned char *buf, unsigned len)
{
    unsigned char kh;
    unsigned addr, left, n;
    if (!valid(h))
        return -1;
    if (off + len > bm_size(h) || off + len < off) {
        errno = EINVAL;
        return -1;
    }
    while (len) {
        if (locate(h, off, &kh, &addr, &left) < 0)
            return -1;
        n = len < left ? len : left;
        if (n > BM_CHUNK)
            n = BM_CHUNK;
        if (maux_pool(op, kh, addr, buf, n, 0) < 0)
            return -1;
        off += n;
        buf += n;
        len -= n;
    }
    return 0;
}

int bm_read(bm_handle h, unsigned long off, void *buf, unsigned len)
{
    return xfer(P_READ, h, off, buf, len);
}

int bm_write(bm_handle h, unsigned long off, const void *buf, unsigned len)
{
    return xfer(P_WRITE, h, off, (unsigned char *)buf, len);
}

/* pool to pool, bank to bank in the kernel (no copy through this process) */
int bm_copy(bm_handle dst, unsigned long doff, bm_handle src, unsigned long soff, unsigned long len)
{
    unsigned char dk, sk;
    unsigned da, sa, dl, sl, n;
    if (!valid(dst) || !valid(src))
        return -1;
    if (doff + len < doff || soff + len < soff ||
        doff + len > bm_size(dst) || soff + len > bm_size(src)) {
        errno = EINVAL;
        return -1;
    }
    /* memcpy semantics: chunks go forward, so an overlapping copy
     * within one allocation would read bytes it already overwrote */
    if (dst == src && len && doff < soff + len && soff < doff + len) {
        errno = EINVAL;
        return -1;
    }
    while (len) {
        if (locate(dst, doff, &dk, &da, &dl) < 0 || locate(src, soff, &sk, &sa, &sl) < 0)
            return -1;
        n = dl < sl ? dl : sl;
        if (len < n)
            n = (unsigned)len;
        if (n > BM_CHUNK)
            n = BM_CHUNK;
        if (maux_pool(P_COPY, sk, sa, (void *)da, n, dk) < 0)
            return -1;
        doff += n;
        soff += n;
        len -= n;
    }
    return 0;
}

int bm_stat(struct bm_stat *st)
{
    static unsigned char b[4];
    if (maux_pool(P_STAT, 0, 0, b, 4, 0) < 0)
        return -1;
    st->banks = b[0];
    st->free = b[1];
    st->mine = b[2];
    st->pages_per_bank = b[3];
    return 0;
}
