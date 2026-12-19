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
    /* Adjacent softswitch records whose address differs: a coarse
     * "switch sequence" counter over the $C000-$C07F subsequence. */
    uint64_t softswitch_transitions;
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
    /* All completed IRQ->RTI pairs (A2-1593): count/min/max/sum; the
     * mean is irq_rti_sum_cycles / irq_rti_count. irq_rti_min_cycles is
     * 0 when count is 0. */
    uint64_t irq_rti_count;
    uint64_t irq_rti_min_cycles;
    uint64_t irq_rti_max_cycles;
    uint64_t irq_rti_sum_cycles;
    /* Widest gap (cycles) between consecutive IRQ-flagged records;
     * 0 when fewer than two IRQ records exist. */
    uint64_t max_irq_gap_cycles;
    /* Scratch for accumulate(): pending first-IRQ absolute cycle and
     * previous IRQ absolute cycle. Zeroed by decode. */
    uint64_t irq_first_cycle;
    uint64_t last_irq_cycle;
    int      irq_pending;
    /* Scratch for softswitch_transitions. Zeroed by decode/check. */
    uint16_t last_softswitch_addr;
    int      have_last_softswitch;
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

/* Parse just the header. Same header-level validation as decode. */
int a2f_replay_header(const uint8_t *buf, size_t len, a2f_header_t *out);

/* ------------------------------------------------------------------ */
/* Strict integrity verdicts (a2f_trace_check)                         */
/* ------------------------------------------------------------------ */

/* A2F_CHECK_* is the first failure found by a2f_trace_check, scanned
 * in this order: trunc-header, magic, version, header-len, record-size,
 * reserved, trunc-record, count-mismatch, bad-capacity, then per-record
 * bad-flags / bad-marker, then total-mismatch. a2f_replay_decode()
 * remains the permissive structural decoder; a2f_trace_check() adds
 * the reserved-byte, capacity, flag/address-consistency and marker
 * rules the CLI `verify` gate and the mutation fuzzer assert. */
typedef enum {
    A2F_CHECK_OK = 0,
    A2F_CHECK_TRUNC_HEADER,
    A2F_CHECK_BAD_MAGIC,
    A2F_CHECK_BAD_VERSION,
    A2F_CHECK_BAD_HEADER_LEN,
    A2F_CHECK_BAD_RECORD_SIZE,
    A2F_CHECK_BAD_RESERVED,
    A2F_CHECK_TRUNC_RECORD,
    A2F_CHECK_COUNT_MISMATCH,
    A2F_CHECK_BAD_CAPACITY,
    A2F_CHECK_BAD_FLAGS,
    A2F_CHECK_BAD_MARKER,
    A2F_CHECK_TOTAL_MISMATCH
} a2f_check_t;

typedef struct {
    a2f_check_t code;
    uint64_t    record_index; /* first offending record (0-based) */
    uint16_t    address;      /* offending record fields, when known */
    uint8_t     data;
    uint8_t     flags;
} a2f_check_result_t;

/* Stable lowercase name for a verdict ("ok", "bad-magic", ...). */
const char *a2f_check_name(a2f_check_t code);

/* Strict whole-buffer integrity scan. On A2F_CHECK_OK the optional
 * header/stats outputs are filled exactly as a2f_replay_decode would;
 * on any failure both are zeroed and the result carries the verdict
 * and (for record-level failures) the first offending record. */
a2f_check_result_t a2f_trace_check(const uint8_t *buf, size_t len,
                                   a2f_header_t *hdr_out,
                                   a2f_replay_stats_t *stats_out);

/* Accumulate one decoded event into stats (also used by tests to build
 * the expected summary directly from source events). Absolute cycle
 * reconstruction uses a running wrapping sum kept in total_cycles. */
void a2f_replay_accumulate(a2f_replay_stats_t *stats, const a2f_event_t *ev);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_REPLAY_H */
