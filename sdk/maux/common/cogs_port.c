/* A2-1384: the Wozix transport for the async A2CoGS FIFO service.
 * See header cogs_port.h and the ABI in os/maux/direct/drv/cogs-abi.md.
 *
 * A2-4119/4120 repairs:
 *   F1: raw 32-bit 60 Hz tick clock, explicit COGS_AQ_CLOCK_BAD for absent
 *       or frozen timer modes.
 *   F3: slot-bound constant-address helpers (no per-byte 56-case switch and
 *       no indexed DATA access), no whole-frame SEI, and a resumable
 *       <=128-byte-per-call receive state machine.
 *   F4: PID-owned lease with kill(pid,0)/SYS_KSTAT liveness, stale-lock
 *       reclaim under <.lck>.rlk, and ownership-verified unlink.
 *
 * Not exercised on a card by this task (HOST-only): the framing, the status
 * masks and the resynchronize sequence are lifted from apps/maux/cogsctl.c,
 * which is verified against the Technical Reference and on the real Slot-6
 * CoGS, and the state machine that calls it is covered by
 * cogs_async_host_test.c and cogs_port_host_test.c. */
/* LLVM-MOS only: the port layer needs inline asm with operands (the absolute
 * DATA/STATUS accesses), which cc65 does not have. cogsctl -- the tool this
 * layer's idioms come from -- is LLVM-only for the same reason, and
 * MAUX_LLVM_ONLY_C in the Makefile keeps cogs_port.o out of maux.lib. */
#ifdef __CC65__
#error "cogs_port.c is LLVM-MOS only (Makefile: MAUX_LLVM_ONLY_C)"
#endif

#ifdef COGS_PORT_HOST_TEST
#define _POSIX_C_SOURCE 200809L
#include <limits.h>
#ifndef PATH_MAX
#define PATH_MAX 4096
#endif
#include <sys/types.h>
#endif
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include <kstat.h>
#include <cogs.h>
#include <cogs_port.h>
#ifndef COGS_PORT_HOST_TEST
#include "internal.h"
#endif

enum { DATA = 0, STATUS = 1, RXLO = 2, RXHI = 3, CONTROL = 4,
       ID = 5, VERSION = 6, SYNC = 10 };

/* STATUS bits of the Technical Reference. */
#define ST_RX   0x80
#define ST_TX   0x40

#define COGS_RX_BUDGET 128u

#ifdef COGS_PORT_HOST_TEST
unsigned char cogs_port_host_rd(unsigned char slot, unsigned char reg);
void cogs_port_host_wr(unsigned char slot, unsigned char reg, unsigned char v);
int cogs_port_host_pid_live(int pid);

/* Host-build accessors: the test supplies a modeled register window. */
#define SLOT_ACCESSORS(k, h) \
static unsigned char sst_##k(void) { return cogs_port_host_rd((unsigned char)(k), STATUS); } \
static unsigned char srxlo_##k(void) { return cogs_port_host_rd((unsigned char)(k), RXLO); } \
static unsigned char srxhi_##k(void) { return cogs_port_host_rd((unsigned char)(k), RXHI); } \
static unsigned char sdata_##k(void) { return cogs_port_host_rd((unsigned char)(k), DATA); } \
static void swdata_##k(unsigned char v) { cogs_port_host_wr((unsigned char)(k), DATA, v); }
#else
/* Every access has a constant address in its instruction: a read of DATA pops
 * the card's FIFO, so an indexed or computed access is not safe. Slot n's
 * base is $C080 + n*$10 (slot 1 $C090 ... slot 7 $C0F0); h is its hex high
 * nibble. php/plp keep the flags the compiler may be holding. Same idiom as
 * cogsctl.c. */
#define SLOT_ACCESSORS(k, h) \
static __attribute__((always_inline)) inline unsigned char sst_##k(void) { \
    unsigned char v; \
    __asm__ volatile("php\n\tlda $C0" #h "1\n\tplp" : "=a"(v) :: "memory"); \
    return v; \
} \
static __attribute__((always_inline)) inline unsigned char srxlo_##k(void) { \
    unsigned char v; \
    __asm__ volatile("php\n\tlda $C0" #h "2\n\tplp" : "=a"(v) :: "memory"); \
    return v; \
} \
static __attribute__((always_inline)) inline unsigned char srxhi_##k(void) { \
    unsigned char v; \
    __asm__ volatile("php\n\tlda $C0" #h "3\n\tplp" : "=a"(v) :: "memory"); \
    return v; \
} \
static __attribute__((always_inline)) inline unsigned char sdata_##k(void) { \
    unsigned char v; \
    __asm__ volatile("php\n\tlda $C0" #h "0\n\tplp" : "=a"(v) :: "memory"); \
    return v; \
} \
static __attribute__((always_inline)) inline void swdata_##k(unsigned char v) { \
    __asm__ volatile("sta $C0" #h "0" :: "a"(v) : "memory"); \
}
#endif

SLOT_ACCESSORS(1, 9)
SLOT_ACCESSORS(2, A)
SLOT_ACCESSORS(3, B)
SLOT_ACCESSORS(4, C)
SLOT_ACCESSORS(5, D)
SLOT_ACCESSORS(6, E)
SLOT_ACCESSORS(7, F)

#ifdef COGS_LC
/* A2-1397: a flat-constrained caller (httpget) links LC copies of this
 * engine (.lc.text at $D000, link-lc.ld) because its flat region cannot
 * hold it; noinline keeps LTO from copying an LC body into a flat caller.
 * The plain build into libmaux.a is unchanged. */
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

struct cogs_slot_ops {
    unsigned char (*status)(void);
    void (*tx_burst)(const unsigned char *src, unsigned n);
    unsigned char (*rx_burst)(unsigned char *dst, unsigned char n);
};

/* Per-slot burst helpers: one indirection per chunk/frame, not per byte. */
#define SLOT_OPS(k) \
static unsigned char st_##k(void) { return sst_##k(); } \
static void txb_##k(const unsigned char *p, unsigned nbytes) { \
    unsigned i; \
    for (i = 0; i < nbytes; ++i) \
        swdata_##k(p[i]); \
} \
static unsigned char rxb_##k(unsigned char *dst, unsigned char n) { \
    unsigned char got = 0, lo, hi, cnt; \
    if (!n || !(sst_##k() & ST_RX)) \
        return 0; \
    lo = srxlo_##k(); \
    hi = srxhi_##k(); \
    cnt = hi ? 255 : lo; \
    if (cnt > n) \
        cnt = n; \
    while (got < cnt) \
        dst[got++] = sdata_##k(); \
    return got; \
}

SLOT_OPS(1)
SLOT_OPS(2)
SLOT_OPS(3)
SLOT_OPS(4)
SLOT_OPS(5)
SLOT_OPS(6)
SLOT_OPS(7)

static const struct cogs_slot_ops slot_ops[8] = {
    { 0, 0, 0 },
    { st_1, txb_1, rxb_1 },
    { st_2, txb_2, rxb_2 },
    { st_3, txb_3, rxb_3 },
    { st_4, txb_4, rxb_4 },
    { st_5, txb_5, rxb_5 },
    { st_6, txb_6, rxb_6 },
    { st_7, txb_7, rxb_7 },
};

#ifdef COGS_PORT_HOST_TEST
static __attribute__((noinline)) unsigned char rd(unsigned char slot, unsigned char reg)
{
    return cogs_port_host_rd(slot, reg);
}

static __attribute__((noinline)) void wr(unsigned char slot, unsigned char reg, unsigned char v)
{
    cogs_port_host_wr(slot, reg, v);
}
#else
/* Every access has a constant address in its instruction: a read of DATA pops
 * the card's FIFO, so an indexed or computed access is not safe. php/plp keep
 * the flags the compiler may be holding. Same idiom as cogsctl.c. */
#define R(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define W(h) case 0x##h: __asm__ volatile("sta $C0" #h :: "a"(v) : "memory"); break;
#define SLOTR(x) R(x##1) R(x##5) R(x##6) R(x##A)
#define SLOTW(x) W(x##4)

static __attribute__((noinline)) unsigned char rd(unsigned char slot, unsigned char reg)
{
    unsigned char v = 0;
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTR(9) SLOTR(A) SLOTR(B) SLOTR(C) SLOTR(D) SLOTR(E) SLOTR(F)
    }
    return v;
}

static __attribute__((noinline)) void wr(unsigned char slot, unsigned char reg, unsigned char v)
{
    switch ((unsigned char)(0x80 + (slot << 4) + reg)) {
    SLOTW(9) SLOTW(A) SLOTW(B) SLOTW(C) SLOTW(D) SLOTW(E) SLOTW(F)
    }
}
#endif

/* CONTROL bit 3 flushes what we sent, bit 2 what the card queued; SYNC moves
 * when the parser has re-armed (registers before 4 have no SYNC). The leased
 * session is the only owner and no ISR touches the CoGS slot (cogs-abi.md),
 * so no interrupt masking is needed. */
static int flush_card(unsigned char slot)
{
    unsigned char was = rd(slot, SYNC);
    unsigned n = 0;
    wr(slot, CONTROL, 0x08);
    wr(slot, CONTROL, 0x04);
    if (rd(slot, VERSION) < 4)
        return 1;
    while (--n)
        if (rd(slot, SYNC) != was)
            return 1;
    return 0;
}

/* ---- PID-owned lease with stale-owner reclaim (A2-4120 F4) ------------- */

/* Read an owner pid from path: >0 pid, 0 empty, -1 open/read/format error.
 * Existing leases/locks with -1 are contention, never stale. */
static int cg_lease_read_pid_at(const char *path)
{
#ifdef COGS_PORT_HOST_TEST
    int fd = open(path, O_RDONLY);
    ssize_t n;
    char buf[16];
    int v = 0, i;
    if (fd < 0)
        return -1;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 0)
        return -1;
    if (n == 0)
        return 0;
    buf[n] = '\0';
    for (i = 0; buf[i] >= '0' && buf[i] <= '9'; i++) {
        if (v > (2147483647 - (buf[i] - '0')) / 10)
            return -1;
        v = v * 10 + (buf[i] - '0');
    }
    if (i == 0 || v == 0)
        return -1;
    return v;
#else
    char buf[8];
    int fd, n, i;
    unsigned char v = 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    n = (int)read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 0 || n > 4)
        return -1;
    if (n == 0)
        return 0;
    buf[n] = '\0';
    for (i = 0; i < 3; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c < '0' || c > '9')
            break;
        if (v > 25 || (v == 25 && (unsigned char)(c - '0') > 5))
            return -1;
        v = (unsigned char)(v * 10 + (unsigned char)(c - '0'));
    }
    if (i == 0 || v == 0)
        return -1;
    return (int)v;
#endif
}

static int cg_lease_write_pid(int fd, int pid)
{
    char buf[16];
    int n = 0;
#ifdef COGS_PORT_HOST_TEST
    int i;
    int rn = 0;
    if (pid <= 0)
        pid = 1;
    while (pid > 0 && rn < 8) {
        buf[8 + rn] = (char)('0' + pid % 10);
        pid /= 10;
        rn++;
    }
    for (i = rn - 1; i >= 0; i--)
        buf[n++] = buf[8 + i];
#else
    unsigned char p = (unsigned char)pid;
    unsigned char d = 0;
    if (p == 0)
        p = 1;
    if (p >= 200) {
        buf[n++] = '2';
        p = (unsigned char)(p - 200);
    } else if (p >= 100) {
        buf[n++] = '1';
        p = (unsigned char)(p - 100);
    }
    if (p >= 80) {
        d += 8;
        p = (unsigned char)(p - 80);
    }
    if (p >= 40) {
        d += 4;
        p = (unsigned char)(p - 40);
    }
    if (p >= 20) {
        d += 2;
        p = (unsigned char)(p - 20);
    }
    if (p >= 10) {
        d += 1;
        p = (unsigned char)(p - 10);
    }
    if (n != 0 || d != 0)
        buf[n++] = (char)('0' + d);
    buf[n++] = (char)('0' + p);
#endif
    buf[n++] = '\n';
    return write(fd, buf, (size_t)n) == n ? 0 : -1;
}

static const char *cg_reclaim_path(const char *path, char *buf, size_t cap)
{
    static const char suffix[] = ".rlk";
    size_t n = strlen(path);
    if (n + sizeof suffix > cap)
        return 0;
    memcpy(buf, path, n);
    memcpy(buf + n, suffix, sizeof suffix);
    return buf;
}

static int cg_pid_live(int pid)
{
#ifdef COGS_PORT_HOST_TEST
    if (pid <= 0)
        return 0;
    return cogs_port_host_pid_live(pid);
#else
    struct maux_kstat_mask mask;

    if (pid <= 0 || pid > 255)
        return 0;
    if (maux_kstat_mask(&mask) == 0)
        return maux_kstat_live(&mask, pid) ? 1 : 0;
    {
        unsigned char p[2];
        unsigned r;
        p[0] = (unsigned char)pid;
        p[1] = 0;
        r = maux_syscall_a(SYS_KILL, p);
        if (!(r & 0x100))
            return 1;
        return (unsigned char)r != 0xE7u;
    }
#endif
}

static int cg_unlink(const char *path)
{
    return unlink(path);
}

static int cg_pid_conflict(int pid, int self)
{
    if (pid < 0)
        return 1;
    return pid > 0 && pid != self && cg_pid_live(pid);
}

/* Reclaim lock <lease>.rlk: O_EXCL + pid write/readback. An existing lock
 * whose pid is live, unreadable or empty is contention; only a dead or
 * stale-self lock is broken. Returns the lock fd (which may be 0), -2 for
 * contention, or -1 for error. A failed pid write/readback unlinks the
 * empty/partial .rlk we just created so it is not permanent contention. */
static int cg_lock_acquire(const char *rpath, int self)
{
    int round;
    for (round = 0; round < 4; round++) {
        int rfd = open(rpath, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (rfd >= 0) {
            if (cg_lease_write_pid(rfd, self) != 0 ||
                cg_lease_read_pid_at(rpath) != self) {
                if (!errno)
                    errno = EIO;
                close(rfd);
                (void)cg_unlink(rpath);
                return -1;
            }
            return rfd;
        }
        if (errno != EEXIST)
            return -1;
        {
            int existing = cg_lease_read_pid_at(rpath);
            if (existing == 0 || cg_pid_conflict(existing, self))
                return -2;
        }
        (void)cg_unlink(rpath);
    }
    return -2;
}

static int cg_lock_release(int rfd, const char *rpath, int self)
{
    int owned;
    close(rfd);
    owned = cg_lease_read_pid_at(rpath) == self;
    if (owned)
        (void)cg_unlink(rpath);
    return owned;
}

static void cg_lease_cleanup(int fd, const char *path, int self)
{
    close(fd);
    if (cg_lease_read_pid_at(path) == self)
        (void)cg_unlink(path);
}

/* Returns 1 acquired fresh, 2 acquired by reclaiming stale/empty/self,
 * 0 live contention, -1 error. */
static int cg_lease_acquire(const char *path)
{
    int self = (int)getpid();
#ifdef COGS_PORT_HOST_TEST
    char rbuf[PATH_MAX];
#else
    char rbuf[48];
#endif
    const char *rpath = cg_reclaim_path(path, rbuf, sizeof rbuf);
    int lfd, fd, reclaimed = 0;
    if (!rpath) {
        errno = ENAMETOOLONG;
        return -1;
    }
    lfd = cg_lock_acquire(rpath, self);
    if (lfd < 0)
        return lfd == -2 ? 0 : -1;
    fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        if (errno != EEXIST) {
            (void)cg_lock_release(lfd, rpath, self);
            return -1;
        }
        if (cg_pid_conflict(cg_lease_read_pid_at(path), self)) {
            (void)cg_lock_release(lfd, rpath, self);
            return 0;
        }
        (void)cg_unlink(path);
        fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0644);
        if (fd < 0) {
            int err = errno;
            (void)cg_lock_release(lfd, rpath, self);
            errno = err;
            return err == EEXIST ? 0 : -1;
        }
        reclaimed = 1;
    }
    if (cg_lease_write_pid(fd, self) != 0 ||
        cg_lease_read_pid_at(path) != self) {
        cg_lease_cleanup(fd, path, self);
        (void)cg_lock_release(lfd, rpath, self);
        return -1;
    }
    if (!cg_lock_release(lfd, rpath, self)) {
        cg_lease_cleanup(fd, path, self);
        return -1;
    }
    close(fd);
    return reclaimed ? 2 : 1;
}

static void cg_lease_release(const char *path)
{
    int self = (int)getpid();
    if (cg_lease_read_pid_at(path) == self)
        (void)cg_unlink(path);
}

/* ---- the transport operations ------------------------------------------ */

static int port_acquire(void *ctx)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    const char *path = p->lease ? p->lease : COGS_PORT_LEASE;
    unsigned char i, v = 0;
    int lr;

    /* Read-only presence test (Technical Reference): ID must read $A2,
     * VERSION a steady value other than $00/$FF/$A2, STATUS not $FF. */
    for (i = 0; i < 4; ++i) {
        unsigned char now;
        if (rd(p->slot, ID) != 0xA2) {
            errno = ENODEV;
            return -1;
        }
        now = rd(p->slot, VERSION);
        if (i == 0)
            v = now;
        if (now != v || v == 0 || v == 0xFF || v == 0xA2 ||
            rd(p->slot, STATUS) == 0xFF) {
            errno = ENODEV;
            return -1;
        }
    }
    lr = cg_lease_acquire(path);
    if (lr <= 0) {
        if (lr == 0 || errno == EEXIST)
            errno = EBUSY;
        return -1;
    }
    p->clean = 0;
    p->rx_stage = 0;
    p->rx_have = 0;
    p->rx_off = 0;
    p->rx_len = 0;
    p->rx_cap = 0;
    return 0;
}

static void port_release(void *ctx)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    const char *path = p->lease ? p->lease : COGS_PORT_LEASE;

    p->rx_stage = 0;
    p->rx_have = 0;
    p->rx_off = 0;
    p->rx_len = 0;
    p->rx_cap = 0;
    p->clean = 0;
    cg_lease_release(path);
}

int cogs_port_break_lease(struct cogs_port *p)
{
    return cg_unlink(p->lease ? p->lease : COGS_PORT_LEASE);
}

static int port_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    const struct cogs_slot_ops *ops = p->ops;
    unsigned char slot = p->slot;

    if (len < 3 || (len - 3) > 0x0800) {
        errno = EINVAL;
        return -1;
    }
    if (!ops || !ops->tx_burst || !ops->status) {
        errno = ENODEV;
        return -1;
    }
    if (p->rx_stage == 2 || (p->rx_stage == 1 && p->rx_have)) {
        errno = EBUSY;          /* a resumable RX frame owns aq->buf */
        return -1;
    }
    if (!p->clean) {
        if (!flush_card(slot)) {
            errno = EIO;
            p->clean = 0;
            return -1;
        }
        p->clean = 1;
        p->rx_stage = 0;
        p->rx_have = 0;
        p->rx_off = 0;
        p->rx_len = 0;
    }
    if (!(ops->status() & ST_TX)) {
        errno = EBUSY;          /* the card never had room for a byte */
        p->clean = 0;
        return -1;
    }
    ops->tx_burst(frame, len);
    return 0;
}

static int port_recv(void *ctx, unsigned char *payload, unsigned cap,
                     unsigned *len, unsigned char *op)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    const struct cogs_slot_ops *ops = p->ops;
    unsigned budget = COGS_RX_BUDGET;
    int ret = 0;

    if (!ops || !ops->rx_burst) {
        errno = ENODEV;
        return -1;
    }
    *len = 0;
    if (p->rx_stage == 0) {
        p->rx_have = 0;
        p->rx_off = 0;
        p->rx_len = 0;
        p->rx_cap = cap;
        p->rx_stage = 1;
    }
    while (budget > 0) {
        if (p->rx_stage == 1) {
            unsigned want = 3u - p->rx_have;
            unsigned char got;
            if (want > budget)
                want = budget;
            got = ops->rx_burst(&p->rx_hdr[p->rx_have], (unsigned char)want);
            if (!got)
                break;
            p->rx_have += got;
            budget -= got;
            if (p->rx_have < 3u)
                break;
            p->rx_op = p->rx_hdr[0];
            p->rx_len = (unsigned)p->rx_hdr[1] |
                        ((unsigned)p->rx_hdr[2] << 8);
            p->rx_off = 0;
            p->rx_stage = 2;
            if (p->rx_len == 0) {
                *op = p->rx_op;
                *len = 0;
                p->rx_stage = 0;
                ret = 1;
                break;
            }
        }
        if (p->rx_stage == 2) {
            unsigned remain = p->rx_len - p->rx_off;
            unsigned limit = p->rx_cap < cap ? p->rx_cap : cap;
            unsigned take = remain < budget ? remain : budget;
            unsigned char *dst;
            unsigned char got;
            if (!take)
                break;
            if (p->rx_off < limit) {
                unsigned store = limit - p->rx_off;
                if (take > store)
                    take = store;
                dst = payload + p->rx_off;
                got = ops->rx_burst(dst, (unsigned char)take);
            } else {
                unsigned char discard[16];
                if (take > sizeof discard)
                    take = sizeof discard;
                got = ops->rx_burst(discard, (unsigned char)take);
            }
            if (!got)
                break;
            p->rx_off += got;
            budget -= got;
            if (p->rx_off == p->rx_len) {
                *op = p->rx_op;
                *len = p->rx_len;
                p->rx_stage = 0;
                ret = 1;
                break;
            }
            continue;
        }
    }
    if (!ret)
        *len = p->rx_len ? p->rx_len : p->rx_have;
    return ret;
}

/* Raw 32-bit 60 Hz ticks. Modes 1 (mouse VBL) and 2 (Mockingboard VIA) tick;
 * 0 (unprobed) and 3 (cooperative) are frozen, so report COGS_AQ_CLOCK_BAD. */
static unsigned long port_now(void *ctx)
{
    struct maux_tickinfo t;
    (void)ctx;
    if (maux_tick(&t) != 0)
        return COGS_AQ_CLOCK_BAD;
    if (t.mode != 1 && t.mode != 2)
        return COGS_AQ_CLOCK_BAD;
    {
        uint32_t ticks = (uint32_t)t.ticks;
        if (ticks == 0xFFFFFFFFUL)
            ticks = 0xFFFFFFFEUL;       /* reserve BAD for errors/frozen */
        return (unsigned long)ticks;
    }
}

int cogs_port_bind(struct cogs_port *p, unsigned char slot)
{
    unsigned char i, v = 0;

    if (!p || slot < 1 || slot > 7) {
        errno = EINVAL;
        return -1;
    }
    p->slot = slot;
    p->clean = 0;
    p->ops = &slot_ops[slot];
    p->rx_stage = 0;
    p->rx_have = 0;
    p->rx_off = 0;
    p->rx_len = 0;
    p->rx_cap = 0;
    for (i = 0; i < 4; ++i) {
        unsigned char now;
        if (rd(slot, ID) != 0xA2) {
            errno = ENODEV;
            return -1;
        }
        now = rd(slot, VERSION);
        if (i == 0)
            v = now;
        if (now != v || v == 0 || v == 0xFF || v == 0xA2 ||
            rd(slot, STATUS) == 0xFF) {
            errno = ENODEV;
            return -1;
        }
    }
    return 0;
}

/* A2-1499: the one xport whose lifetime is the whole program. The port
 * operations are static to this file, so the stable instance lives here.
 * cogs_aq_open() stores the pointer it is handed; cogs_open_default()
 * and cogsfetch used to hand it the address of a stack copy, which
 * dangled into the popped frame (ASan stack-use-after-return; the next
 * poll/close read freed stack). */
static const struct cogs_aq_xport default_xport = {
    port_acquire, port_release, port_send, port_recv, port_now
};

const struct cogs_aq_xport *cogs_port_xport_default(void)
{
    return &default_xport;
}

int cogs_port_xport(struct cogs_aq_xport *x, struct cogs_port *p)
{
    if (!x || !p) {
        errno = EINVAL;
        return -1;
    }
    *x = default_xport;
    return 0;
}

#ifdef COGS_LC
#pragma clang attribute pop
#endif
