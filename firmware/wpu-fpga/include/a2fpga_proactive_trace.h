/*
 * a2fpga_proactive_trace.h -- A2-1889: the A2-1885 held-out streaming
 * trace (seed 0x1885), shared by the vector generator's equivalent, the
 * bare-metal parity image and the guest tool's --counters mode.
 *
 * 4096 events: ~80% in-window writes at $4000-$7FFF (each followed by a
 * drain in the RTL tape), ~20% out-of-window ($3Fxx or $8000-$9FFF), and
 * every 700th event a 3-write burst.  The iterator serves the writes in
 * exactly the generator's order, so the CRC/counters are comparable
 * across HOST, RTL and EMU.
 */
#ifndef A2FPGA_PROACTIVE_TRACE_H
#define A2FPGA_PROACTIVE_TRACE_H

#include <stdint.h>

#define A2F_PRO_TRACE_EVENTS   4096u
#define A2F_PRO_TRACE_WIN_BASE 0x4000u
#define A2F_PRO_TRACE_WIN_LEN  0x4000u

typedef struct {
    uint32_t st;    /* LCG state */
    unsigned i;     /* event index */
    int burst;      /* writes still owed by the current burst */
} a2f_pro_trace_t;

static inline void a2f_pro_trace_begin(a2f_pro_trace_t *t)
{
    t->st = 0x1885u;
    t->i = 0u;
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
        *addr = (uint16_t)(A2F_PRO_TRACE_WIN_BASE + (r % A2F_PRO_TRACE_WIN_LEN));
        *data = (uint8_t)(r >> 16);
        return 1;
    }
    while (t->i < A2F_PRO_TRACE_EVENTS) {
        unsigned cur = t->i++;
        if (cur != 0u && (cur % 700u) == 0u) {
            t->burst = 2; /* this call serves the first of three */
            r = a2f_pro_trace_rand(t);
            *addr = (uint16_t)(A2F_PRO_TRACE_WIN_BASE +
                               (r % A2F_PRO_TRACE_WIN_LEN));
            *data = (uint8_t)(r >> 16);
            return 1;
        }
        r = a2f_pro_trace_rand(t);
        if ((r % 5u) == 0u) {
            *addr = (uint16_t)((r & 1u) ? (0x3F00u + (r % 0x100u))
                                        : (0x8000u + (r % 0x2000u)));
        } else {
            *addr = (uint16_t)(A2F_PRO_TRACE_WIN_BASE +
                               (r % A2F_PRO_TRACE_WIN_LEN));
        }
        *data = (uint8_t)(r >> 8);
        return 1;
    }
    return 0;
}

#endif /* A2FPGA_PROACTIVE_TRACE_H */
