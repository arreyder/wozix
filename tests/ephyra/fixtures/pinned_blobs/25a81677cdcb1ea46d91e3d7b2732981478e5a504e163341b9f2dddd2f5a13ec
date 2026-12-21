/*
 * a2fpga_replay.h — deterministic trace decoder & summary oracle.
 */
#ifndef A2FPGA_REPLAY_H
#define A2FPGA_REPLAY_H

#include <stddef.h>
#include <stdint.h>
#include "a2fpga_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t version;
    uint32_t capacity_records;
    uint64_t total_cycles;   /* sum of all record deltas */
    uint64_t recorded;       /* records in file */
    uint64_t dropped;        /* header drop counter */
    uint64_t trigger_hits;   /* header trigger counter */
} a2f_header_t;

typedef struct {
    uint64_t records;
    uint64_t total_cycles;
    uint64_t dropped;        /* from header */
    uint64_t trigger_hits;   /* from header */
    uint64_t opcode_fetches; /* SYNC-flagged records */
    uint64_t marker_records; /* FLAG_MARKER records */
    uint64_t overflow_markers;
    uint64_t c0xx_total;     /* $C000-$C0FF records */
    uint64_t softswitch_count; /* $C000-$C07F */
    uint64_t slot_io_count;    /* $C080-$C0FF */
    /* $C0xx histogram: 16 buckets of 16 bytes, bucket = (addr>>4)&0xF. */
    uint64_t c0xx_hist[16];
    uint64_t write_count;    /* FLAG_WRITE records */
    uint64_t read_count;
    uint64_t irq_events;     /* IRQ-flagged records */
    uint64_t rti_fetches;    /* SYNC records whose data byte is 0x40 (RTI) */
    /* IRQ -> RTI latency over absolute (reconstructed) cycles:
     * first IRQ-flagged record to the first RTI fetch at/after it.
     * irq_to_rti_valid is 0 when no such pair exists. */
    int      irq_to_rti_valid;
    uint64_t irq_to_rti_cycles;
    /* Widest gap (cycles) between consecutive IRQ-flagged records;
     * 0 when fewer than two IRQ records exist. */
    uint64_t max_irq_gap_cycles;
    /* Scratch for accumulate(): pending first-IRQ absolute cycle and
     * previous IRQ absolute cycle. Zeroed by decode. */
    uint64_t irq_first_cycle;
    uint64_t last_irq_cycle;
    int      irq_pending;
} a2f_replay_stats_t;

/* Decode whole buffer. On success returns 0 and fills events_out
 * (if non-NULL, at most `events_cap`) and stats (if non-NULL).
 * Rejects (-1) on: bad magic, unsupported version, header_len != 48,
 * record_size != 8, truncated header, or a payload whose length is
 * not a whole number of records. Also -1 when events_cap is smaller
 * than the record count and events_out is non-NULL. Caller storage
 * only; no allocation. */
int a2f_replay_decode(const uint8_t *buf, size_t len,
                      a2f_event_t *events_out, size_t events_cap,
                      a2f_replay_stats_t *stats);

/* Parse just the header. Same validation as decode. Returns 0/-1. */
int a2f_replay_header(const uint8_t *buf, size_t len, a2f_header_t *out);

/* Accumulate one decoded event into stats (also used by tests to build
 * the expected summary directly from source events). Absolute cycle
 * reconstruction uses a running wrapping sum kept in total_cycles. */
void a2f_replay_accumulate(a2f_replay_stats_t *stats, const a2f_event_t *ev);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_REPLAY_H */
