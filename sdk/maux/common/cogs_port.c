/* A2-1384: the Wozix transport for the async A2CoGS FIFO service.
 * See header cogs_port.h and the ABI in os/maux/direct/drv/cogs-abi.md.
 *
 * Not exercised on a card by this task (HOST-only): the framing, the status
 * masks and the resynchronize sequence are lifted from apps/maux/cogsctl.c,
 * which is verified against the Technical Reference and on the real Slot-6
 * CoGS, and the state machine that calls it is covered by
 * cogs_async_host_test.c. */
/* LLVM-MOS only: the port layer needs inline asm with operands (the absolute
 * DATA/STATUS accesses and the interrupt mask), which cc65 does not have.
 * cogsctl -- the tool this layer's idioms come from -- is LLVM-only for the
 * same reason, and MAUX_LLVM_ONLY_C in the Makefile keeps cogs_port.o out of
 * maux.lib. */
#ifdef __CC65__
#error "cogs_port.c is LLVM-MOS only (Makefile: MAUX_LLVM_ONLY_C)"
#endif

#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <kstat.h>
#include <cogs.h>
#include <cogs_port.h>
#ifdef COGS_LC
/* A2-1397: a flat-constrained caller (httpget) links LC copies of this
 * engine (.lc.text at $D000, link-lc.ld) because its flat region cannot
 * hold it; noinline keeps LTO from copying an LC body into a flat caller.
 * The plain build into libmaux.a is unchanged. */
#pragma clang attribute push(__attribute__((section(".lc.text"), noinline)), apply_to = function)
#endif

enum { DATA = 0, STATUS = 1, RXLO = 2, RXHI = 3, CONTROL = 4, ID = 5, VERSION = 6, SYNC = 10 };

/* STATUS bits of the Technical Reference. */
#define ST_RX   0x80
#define ST_TX   0x40

/* Every access has a constant address in its instruction: a read of DATA pops
 * the card's FIFO, so an indexed or computed access is not safe. php/plp keep
 * the flags the compiler may be holding. Same idiom as cogsctl.c. */
#define R(h) case 0x##h: __asm__ volatile("php\n\tlda $C0" #h "\n\tplp" : "=a"(v) :: "memory"); break;
#define W(h) case 0x##h: __asm__ volatile("sta $C0" #h :: "a"(v) : "memory"); break;
#define SLOTR(x) R(x##0) R(x##1) R(x##2) R(x##3) R(x##4) R(x##5) R(x##6) R(x##A)
#define SLOTW(x) W(x##0) W(x##4)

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

/* The flags travel in a variable: nothing is left on the hardware stack
 * between statements, so a scheduler switch cannot corrupt it. */
static unsigned char irq_off(void)
{
    unsigned char flags;
    __asm__ volatile("php\n\tpla\n\tsei" : "=a"(flags) :: "cc", "memory");
    return flags;
}

static void irq_restore(unsigned char flags)
{
    __asm__ volatile("pha\n\tplp" :: "a"(flags) : "cc", "memory");
}

/* 256 STATUS polls per round, two rounds: an immediate reply always fits. */
static int wait_status(unsigned char slot, unsigned char mask)
{
    unsigned outer;
    unsigned char n;
    for (outer = 0; outer < 2; ++outer) {
        n = 0;
        do {
            if (rd(slot, STATUS) & mask)
                return 1;
        } while (--n);
    }
    return 0;
}

/* CONTROL bit 3 flushes what we sent, bit 2 what the card queued; SYNC moves
 * when the parser has re-armed (registers before 4 have no SYNC). Call with
 * interrupts masked. */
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

/* ---- the transport operations ------------------------------------------ */

static int port_acquire(void *ctx)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    const char *path = p->lease ? p->lease : COGS_PORT_LEASE;
    unsigned char i, v = 0;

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
    /* The one atomic whole operation the VFS offers: whoever creates
     * the lease file owns the FIFOs. A file, not the old mkdir lease:
     * /var/run is tmpfs on the workstation card and tmpfs cannot
     * create directories (A2-1492: mkdir("/var/run/cogs.lck") always
     * failed there, so no leased session could ever open), while
     * file creation works. O_EXCL keeps the same create-or-EBUSY
     * atomicity the directory gave on the Minix rootfs. */
    {
        int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);

        if (fd < 0) {
            if (errno == EEXIST)
                errno = EBUSY;
            return -1;
        }
        close(fd);
    }
    p->clean = 0;
    return 0;
}

static void port_release(void *ctx)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    unlink(p->lease ? p->lease : COGS_PORT_LEASE);
}

int cogs_port_break_lease(struct cogs_port *p)
{
    return unlink(p->lease ? p->lease : COGS_PORT_LEASE);
}

static int port_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    unsigned char flags, slot = p->slot;
    unsigned i;
    int rc = 0;

    if (len < 3 || (len - 3) > 0x0800) {
        errno = EINVAL;
        return -1;
    }
    flags = irq_off();
    if (!p->clean) {
        if (!flush_card(slot)) {
            rc = -1;
            errno = EIO;
            goto out;
        }
        p->clean = 1;
    }
    if (!wait_status(slot, ST_TX)) {
        rc = -1;
        errno = EBUSY;          /* the card never had room for a byte */
        p->clean = 0;
        goto out;
    }
    for (i = 0; i < len; ++i)
        wr(slot, DATA, frame[i]);
out:
    irq_restore(flags);
    return rc;
}

static int port_recv(void *ctx, unsigned char *payload, unsigned cap,
                     unsigned *len, unsigned char *op)
{
    struct cogs_port *p = (struct cogs_port *)ctx;
    unsigned char flags, slot = p->slot, h[3];
    unsigned i, n;
    int rc = 0;

    flags = irq_off();
    if (!(rd(slot, STATUS) & ST_RX)) {
        rc = 0;                 /* nothing pending: the bounded, non-blocking half */
        goto out;
    }
    for (i = 0; i < 3; ++i) {
        if (!wait_status(slot, ST_RX)) {
            errno = ETIMEDOUT;
            p->clean = 0;
            rc = -1;
            goto out;
        }
        h[i] = rd(slot, DATA);
    }
    *op = h[0];
    n = (unsigned)h[1] | (unsigned)h[2] << 8;
    *len = n;
    for (i = 0; i < n; ++i) {
        unsigned char b;
        if (!wait_status(slot, ST_RX)) {
            errno = ETIMEDOUT;
            p->clean = 0;
            rc = -1;
            goto out;
        }
        b = rd(slot, DATA);
        if (i < cap)
            payload[i] = b;     /* what does not fit is consumed */
    }
    rc = 1;
out:
    irq_restore(flags);
    return rc;
}

/* Milliseconds from the 60 Hz tick: ticks * 17 is 0.4% long, which is the
 * right trade for a deadline on a 65C02 (no division, no 32-bit multiply). */
static unsigned long port_now(void *ctx)
{
    struct maux_tickinfo t;
    (void)ctx;
    if (maux_tick(&t) != 0)
        return 0;
    return (t.ticks & 0xFFFFUL) * 17UL;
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
