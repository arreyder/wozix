/*
 * a2fpga_tap_guest.h — 65C02 guest-side control/drain helper for the
 * A2FPGA passive-tap MMIO wrapper (A2-1871, GitHub #18 Phase 2).
 *
 * The helper talks to the 16-byte slot window at `$C080 + (slot << 4)`
 * through a caller-provided peek/poke bus seam, so the same code runs on
 * the host (against the C register model) and on a 65C02 target (against
 * the real bus). It programs the filter, arms the capture, polls
 * status/overflow and drains timestamped records into a caller buffer.
 *
 * Fail-closed: bad slots, reserved filter encodings and oversized
 * drains are rejected before any bus access; init verifies the card ID
 * (0x54) so a missing/foreign card cannot be programmed.
 *
 * No kernel bytes, no dynamic allocation, no 64-bit arithmetic.
 */
#ifndef A2FPGA_TAP_GUEST_H
#define A2FPGA_TAP_GUEST_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_passive_tap.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    uint8_t (*peek)(void *ctx, uint16_t addr);
    void (*poke)(void *ctx, uint16_t addr, uint8_t val);
} a2f_guest_bus_t;

typedef struct {
    int      addr_en;
    uint16_t addr_lo;
    uint16_t addr_hi;
    uint8_t  rw_mode;   /* a2f_tap_rw_mode_t */
    uint8_t  slot_mode; /* a2f_tap_slot_mode_t */
    uint8_t  slot;      /* 0..7 (ignored when slot_any) */
    uint8_t  slot_any;
    uint8_t  req_mask;
    uint8_t  req_value;
    uint8_t  trig_mode; /* a2f_trigger_mode_t */
    uint8_t  trig_mask;
    uint8_t  trig_value;
    uint16_t window;
} a2f_guest_filter_t;

typedef struct {
    uint8_t  armed;
    uint8_t  overflow_sticky;
    uint8_t  have_evicted;
    uint8_t  ring_full;
    uint8_t  triggered; /* A2F_TRIG_PRE first trigger seen */
    uint8_t  frozen;    /* A2F_TRIG_PRE post window closed */
    uint16_t count;     /* records currently in the ring */
    uint16_t captured;  /* records ever captured (low 16 bits) */
    uint16_t filtered;  /* events rejected (low 16 bits) */
    uint16_t triggers;  /* trigger hits (low 16 bits) */
    uint32_t overflow;  /* ring overwrites (32-bit) */
    uint32_t cycle;     /* sample clock snapshot */
} a2f_guest_status_t;

typedef struct {
    a2f_guest_bus_t bus;
    uint16_t        base; /* $C080 + (slot << 4) */
    uint8_t         slot;
    uint8_t         armed;
} a2f_guest_t;

/* Errors (all negative). */
#define A2F_GUEST_OK           0
#define A2F_GUEST_ERR_ARG     (-1)
#define A2F_GUEST_ERR_SLOT    (-2)
#define A2F_GUEST_ERR_FILTER  (-3)
#define A2F_GUEST_ERR_CARD    (-4)
#define A2F_GUEST_ERR_BOUNDS  (-5)
#define A2F_GUEST_ERR_STATE   (-6)

/* Bind to slot 0..7 and verify the card ID. Returns A2F_GUEST_OK or an
 * error (ERR_ARG / ERR_SLOT / ERR_CARD). */
int a2f_guest_init(a2f_guest_t *g, const a2f_guest_bus_t *bus, uint8_t slot);

/* Program the filter registers. Reserved enum values are rejected
 * (ERR_FILTER) rather than silently clamped. */
int a2f_guest_set_filter(a2f_guest_t *g, const a2f_guest_filter_t *f);

/* Reset the ring/counters (disarms), then arm with the latched filter.
 * Verifies ARMED reads back (ERR_STATE on failure). */
int a2f_guest_arm(a2f_guest_t *g);
int a2f_guest_reset(a2f_guest_t *g);
int a2f_guest_clear_overflow(a2f_guest_t *g);

/* Poll status/overflow/counters. */
int a2f_guest_status(a2f_guest_t *g, a2f_guest_status_t *out);

/* Drain up to `max_records` timestamped records, oldest first.
 * Returns the record count or an error. `out` may be NULL only when the
 * ring is empty. Draining more than the ring holds is not an error. */
long a2f_guest_drain(a2f_guest_t *g, a2f_tap_record_t *out, size_t max_records);

/* Card ID byte (0x54). */
uint8_t a2f_guest_id(a2f_guest_t *g);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_TAP_GUEST_H */
