/*
 * a2fpga_proactive_trace.h -- A2-1889: the held-out streaming trace
 * (seed 0x1885), shared by the vector generator's equivalent, the
 * bare-metal parity image and the guest tool's --counters mode.
 *
 * A2-1911: the tape is a SEQUENTIAL publication of a 3287-byte window
 * at $4000 -- one in-window store at each consecutive address, ~20%
 * out-of-window noise ($3Fxx/$8xxx, tracked but never accepted) and
 * five 3-write bursts that leave the snoop pipeline occupancy > 1.
 * The iterator serves exactly the generator's write order, so the
 * CRC/counters are comparable across HOST, RTL and EMU.  (The pre-
 * contract tape wrote random in-window addresses; under the A2-1911
 * sequential contract that is an unsupported sequence, so the held-out
 * tape deliberately publishes in order and the negative cases live in
 * test/test_a2fpga_proactive_seq.c.)
 */
#ifndef A2FPGA_PROACTIVE_TRACE_H
#define A2FPGA_PROACTIVE_TRACE_H

#include <stdint.h>

#define A2F_PRO_TRACE_EVENTS   4096u
#define A2F_PRO_TRACE_WIN_BASE 0x4000u
#define A2F_PRO_TRACE_WIN_LEN  3287u /* in-window sequential stores */

typedef struct {
    uint32_t st;    /* LCG state */
    unsigned i;     /* event index */
    unsigned off;   /* sequential in-window offset served next */
    int burst;      /* writes still owed by the current burst */
} a2f_pro_trace_t;

static inline void a2f_pro_trace_begin(a2f_pro_trace_t *t)
{
    t->st = 0x1885u;
    t->i = 0u;
    t->off = 0u;
    t->burst = 0;
}

static inline uint32_t a2f_pro_trace_rand(a2f_pro_trace_t *t)
{
    t->st = t->st * 1103515245u + 12345u;
    return t->st >> 8;
}

/* Returns 1 and one write (addr/data) while the trace lasts, else 0. */
static inline int a2f_pro_trace_next(a2f_pro_trace_t *t, uint16_t *addr,
                                     uint8_t *data)
{
    uint32_t r;

    if (t->burst > 0) {
        t->burst--;
        r = a2f_pro_trace_rand(t);
        *addr = (uint16_t)(A2F_PRO_TRACE_WIN_BASE + t->off);
        t->off++;
        *data = (uint8_t)(r >> 8);
        return 1;
    }
    while (t->i < A2F_PRO_TRACE_EVENTS) {
        unsigned cur = t->i++;
        if ((cur % 5u) == 4u) {
            r = a2f_pro_trace_rand(t);
            *addr = (uint16_t)((r & 1u) ? (0x3F00u + (r % 0x100u))
                                        : (0x8000u + (r % 0x2000u)));
            *data = (uint8_t)(r >> 8);
            return 1;
        }
        r = a2f_pro_trace_rand(t);
        *addr = (uint16_t)(A2F_PRO_TRACE_WIN_BASE + t->off);
        t->off++;
        *data = (uint8_t)(r >> 8);
        if ((cur % 700u) == 650u) {
            t->burst = 2; /* two more sequential writes queued */
        }
        return 1;
    }
    return 0;
}

#endif /* A2FPGA_PROACTIVE_TRACE_H */
