/* maux SDK: bank-aware memory over the kernel's data pool (SYS_POOL, local
 * maux patch 0004). The pool is the RamWorks banks the kernel's boot probe
 * found beyond its process free list (none on cards under 48 banks; 16
 * banks, 760 KiB, on a 4 MiB RamWorks; 80 on MAME's 128-bank model).
 *
 * An allocation is a whole number of pool banks, each holding BM_BANK_BYTES
 * ($0200-$BFFF), addressed by a 32-bit byte offset. The library splits
 * transfers at bank boundaries and into BM_CHUNK-byte system calls (each
 * copy runs with interrupts masked in the kernel; small chunks keep the
 * scheduler tick and ^C responsive).
 *
 * Ownership is checked by the kernel (only the allocating process may use
 * a bank) and banks are returned when the process exits. This is a software
 * convention: maux has no memory protection, and native code can switch
 * banks itself. Not usable across fork(): the child does not own them.
 *
 * Errors return -1 with errno (ENOMEM: pool exhausted; EINVAL: bad handle,
 * range or ownership; ENOSYS: kernel without SYS_POOL). */
#ifndef MAUX_BANKMEM_H
#define MAUX_BANKMEM_H

#define BM_BANK_BYTES 48640UL       /* 190 pages: $0200-$BFFF */
#define BM_CHUNK 1024               /* = the kernel's per-call cap (POOL_XMAX) */
#define BM_MAX_HANDLES 16

typedef int bm_handle;

struct bm_stat {
    unsigned char banks;        /* pool banks in the machine */
    unsigned char free;         /* not lent to anyone */
    unsigned char mine;         /* lent to this process */
    unsigned char pages_per_bank;
};

bm_handle bm_alloc(unsigned long size);     /* size rounded up to whole banks */
int bm_free(bm_handle h);
unsigned long bm_size(bm_handle h);         /* capacity in bytes */
int bm_read(bm_handle h, unsigned long off, void *buf, unsigned len);
int bm_write(bm_handle h, unsigned long off, const void *buf, unsigned len);
int bm_copy(bm_handle dst, unsigned long doff, bm_handle src, unsigned long soff, unsigned long len);
int bm_stat(struct bm_stat *st);
unsigned long bm_syscalls(void);            /* SYS_POOL calls made (for measurements) */

/* raw kernel interface (one pool bank per kernel handle) */
int maux_pool(unsigned char op, unsigned char h, unsigned addr, void *buf, unsigned len, unsigned char h2);
#endif
