/*
 * a2fpga_capture.h — bounded ring-buffer passive bus-event capturer.
 * No dynamic allocation anywhere: storage is caller-provided.
 */
#ifndef A2FPGA_CAPTURE_H
#define A2FPGA_CAPTURE_H

#include <stddef.h>
#include <stdint.h>
#include "a2fpga_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    a2f_event_t *storage;   /* caller-provided ring, `capacity` records */
    size_t       capacity;
    size_t       head;      /* index of oldest valid record */
    size_t       count;     /* valid records (<= capacity) */
    a2f_filter_t filter;
    uint32_t     last_captured_cycle; /* wrapping 32-bit cycle counter */
    int          have_last_cycle;
    uint32_t     window_remaining;    /* TRIG_WINDOW countdown */
    uint64_t     seen;          /* every event offered */
    uint64_t     filtered_out;  /* events rejected by filter/trigger */
    uint64_t     dropped;       /* oldest records overwritten on wrap */
    uint64_t     captured;      /* records ever written */
    uint64_t     trigger_hits;  /* trigger matches */
} a2f_capture_t;

/* Payload kinds returned by a2f_capture_push. */
enum {
    A2F_PUSH_FILTERED = 0,
    A2F_PUSH_CAPTURED = 1
};

/* Initialize over caller storage. Returns 0 on success, -1 on bad args
 * (NULL storage or capacity 0). `filter` is copied. */
int a2f_capture_init(a2f_capture_t *cap, a2f_event_t *storage,
                     size_t capacity, const a2f_filter_t *filter);

/* Offer one sampled bus cycle at wrapping 32-bit `cycle`.
 * Returns A2F_PUSH_CAPTURED/FILTERED, or -1 on NULL cap.
 * Captured delta = cycle - previous captured cycle (wrapping);
 * the first captured record carries delta 0.
 * Overwriting the oldest record increments `dropped` by one. */
int a2f_capture_push(a2f_capture_t *cap, uint32_t cycle,
                     uint16_t address, uint8_t data, uint8_t flags);

/* Number of records currently valid in the ring. */
size_t a2f_capture_count(const a2f_capture_t *cap);

/* Read record `index` (0 = oldest) without disturbing the ring.
 * Returns 0 on success, -1 on bad args / out of range. */
int a2f_capture_get(const a2f_capture_t *cap, size_t index, a2f_event_t *out);

/* Encode one event into its 8-byte little-endian `a2trace_v1` record
 * form (delta u32, address u16, data u8, flags u8). */
void a2f_event_encode(const a2f_event_t *ev, uint8_t out[A2F_RECORD_SIZE]);

/* Fill the `a2trace_v1` header fields for the ring's current contents:
 * version, capacity_records, total_cycles (sum of deltas), recorded
 * (ring count), dropped and trigger_hits. This is the same header that
 * a2f_capture_serialize() writes, exposed for chunked/streamed drains
 * that cannot hold the whole file. */
void a2f_capture_header(const a2f_capture_t *cap, a2f_header_t *out);

/* Serialize header + records (oldest first) in `a2trace_v1` format.
 * Returns 0 on success; -1 if out_cap is too small (nothing written
 * past out_cap); *out_len receives the required length either way
 * when out_len is non-NULL. Deterministic for a given ring state. */
int a2f_capture_serialize(const a2f_capture_t *cap, uint8_t *out,
                          size_t out_cap, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_CAPTURE_H */
