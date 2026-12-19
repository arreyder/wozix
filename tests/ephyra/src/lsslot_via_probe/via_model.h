/* A2-1268 ROCK-37 (lsslot_via_probe): the 6522 VIA / empty-bus model the
 * lss_via() probe is driven against, and the access log the safety contract
 * is read from.
 *
 * Four bus models, the ones apps/maux/lsslot_host_test.c (A2-1250) already
 * uses for its unit tests:
 *
 *   0  a full 6522: T1L-L ($06) is a latch and echoes what is written, the
 *      IER ($0E) reads its enabled bits with bit 7 set (a 6522 always does),
 *      and T1C-L ($04) is a live counter that ticks once per read;
 *   1  a card whose IER reads without bit 7 -- the second half of the
 *      signature must reject it;
 *   2  a bus stuck at $A5: it passes the first echo and must fail the second;
 *   3  floating zeros: it fails the very first echo.
 *
 * Every access is logged, because the contract is about what the probe must
 * NOT touch: T1C-L ($04) is never READ (that is the kernel's 60 Hz IRQ ack,
 * TIMER_ISR_MB, and a probe reading it would steal a tick) and T1C-H ($05)
 * is never WRITTEN (that write transfers the latches into the counter and
 * restarts T1 in free-run mode). The only legal reads are $06 and $0E, and
 * the only legal write is $06, ending with the captured latch written back.
 *
 * This header is test code: mutations never patch it.
 */
#ifndef LVP_VIA_MODEL_H
#define LVP_VIA_MODEL_H

#include <string.h>

enum {
    LVP_DEV_VIA = 0,
    LVP_DEV_NO_IER = 1,
    LVP_DEV_STUCK_A5 = 2,
    LVP_DEV_ZERO = 3
};

struct lvp_bus {
    unsigned kind;
    unsigned char latch;                /* the $06 register */
    unsigned char ier;                  /* the IER's enabled bits */
    unsigned char t1;                   /* T1C-L as a counter */
    unsigned rd_mask;                   /* bit 1<<off per read */
    unsigned wr_mask;                   /* bit 1<<off per write */
    unsigned nrd6, nrd14, nwr6;         /* reads of $06/$0E, writes of $06 */
    unsigned t1r, t1w, t1ch;            /* forbidden accesses, if any */
    unsigned char first6;               /* the first $06 read (the latch) */
    unsigned char last6;                /* the last $06 write */
};

static struct lvp_bus lvp_bus;

static void lvp_reset(unsigned kind, unsigned char latch, unsigned char ier,
                      unsigned char t1)
{
    memset(&lvp_bus, 0, sizeof lvp_bus);
    lvp_bus.kind = kind;
    lvp_bus.latch = (kind == LVP_DEV_STUCK_A5) ? 0xA5 : latch;
    lvp_bus.ier = ier;
    lvp_bus.t1 = t1;
}

static unsigned char lvp_rd(unsigned off)
{
    struct lvp_bus *b = &lvp_bus;
    unsigned char v;

    switch (b->kind) {
    case LVP_DEV_VIA:
        v = off == 0x0E ? (unsigned char)(b->ier | 0x80)
                        : (off == 0x04 ? b->t1 : b->latch);
        break;
    case LVP_DEV_NO_IER:
        v = off == 0x0E ? (unsigned char)(b->ier & 0x7F)
                        : (off == 0x04 ? b->t1 : b->latch);
        break;
    case LVP_DEV_STUCK_A5:
        v = 0xA5;
        break;
    default:
        v = 0x00;
        break;
    }
    if (off == 0x04)
        b->t1 = (unsigned char)(b->t1 - 1);     /* the counter ticks */
    b->rd_mask |= 1u << (off & 0x0Fu);
    switch (off) {
    case 0x06:
        if (!b->nrd6)
            b->first6 = v;                      /* what the bus returned */
        b->nrd6++;
        break;
    case 0x0E:
        b->nrd14++;
        break;
    case 0x04:
        b->t1r++;
        break;
    default:
        break;
    }
    return v;
}

static void lvp_wr(unsigned off, unsigned char v)
{
    struct lvp_bus *b = &lvp_bus;

    b->wr_mask |= 1u << (off & 0x0Fu);
    if (off == 0x06) {
        b->nwr6++;
        b->last6 = v;
        if (b->kind == LVP_DEV_VIA || b->kind == LVP_DEV_NO_IER)
            b->latch = v;
        if (b->kind == LVP_DEV_STUCK_A5)
            b->latch = 0xA5;
    } else if (off == 0x04) {
        b->t1w++;
        b->t1 = v;
    } else if (off == 0x05) {
        b->t1ch++;
    }
}

#endif
