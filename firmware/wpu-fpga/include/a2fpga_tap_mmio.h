/*
 * a2fpga_tap_mmio.h — slot-register wrapper around the passive tap
 * (A2-1871, GitHub #18 Phase 2).
 *
 * Single-clock model of the synthesizable wrapper in
 * rtl/a2fpga_tap_mmio.v: a 16-byte register window at
 * `$C080 + (slot << 4)` (slot 4 -> $C0C0-$C0CF, the lab card's virtual
 * slot window) that programs the tap filter, arms the capture, reports
 * status/overflow/count, clears the sticky bit and drains the ring.
 *
 * PASSIVITY: the wrapper's only bus-side outputs are the readback
 * register data on its own slot window; the sensed bus pins remain
 * input-only (the tap model has no bus output at all).
 *
 * The register map is shared by the C model (this header), the guest
 * helper (a2fpga_tap_guest.h) and the RTL; test_a2fpga_tap_guest.c
 * emits golden vectors from this model and the Verilog testbench
 * replays them for C-vs-RTL parity.
 */
#ifndef A2FPGA_TAP_MMIO_H
#define A2FPGA_TAP_MMIO_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_passive_tap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Register map (16-byte window)                                       */
/* ------------------------------------------------------------------ */

#define A2F_MMIO_WINDOW_SIZE 16u
#define A2F_MMIO_SLOT_BASE   0xC080u
#define A2F_MMIO_SLOT_STRIDE 16u
#define A2F_MMIO_SLOT_ADDR(slot) \
    ((uint16_t)(A2F_MMIO_SLOT_BASE + A2F_MMIO_SLOT_STRIDE * (slot)))

#define A2F_MMIO_CTRL       0x0u /* W: ARM|STICKY_CLR|RING_RESET */
#define A2F_MMIO_STATUS     0x1u /* R: ARMED|OVERFLOW|HAVE_EVICTED|FULL|TRIG|FROZEN */
#define A2F_MMIO_ID         0x2u /* R: 0x54 */
#define A2F_MMIO_CAPS       0x3u /* R: version<<4 | log2(depth) */
#define A2F_MMIO_ADDR_LO    0x4u /* RW */
#define A2F_MMIO_ADDR_HI    0x5u /* RW */
#define A2F_MMIO_FILT       0x6u /* RW */
#define A2F_MMIO_SLOT       0x7u /* RW: slot[2:0] */
#define A2F_MMIO_REQ_MASK   0x8u /* RW */
#define A2F_MMIO_REQ_VALUE  0x9u /* RW */
#define A2F_MMIO_TRIG_MASK  0xAu /* RW */
#define A2F_MMIO_TRIG_VALUE 0xBu /* RW */
#define A2F_MMIO_WINDOW_LO  0xCu /* RW */
#define A2F_MMIO_WINDOW_HI  0xDu /* RW */
#define A2F_MMIO_IDX        0xEu /* RW: virtual index; >=0x80 = drain start */
#define A2F_MMIO_DATA       0xFu /* RW: virtual byte; reads auto-increment */

/* A2-1913 single-slot bank register (write to A2F_MMIO_BANK).  The tap
 * page and the proactive side-port page share the same 16-byte window
 * ($C0C0-$C0CF); offset 0xF selects which page is visible.  A tap DATA
 * store is otherwise fail-closed, so the bank store cannot alias a tap
 * register. */
#define A2F_MMIO_BANK       A2F_MMIO_DATA
#define A2F_MMIO_BANK_TAP   0x00u
#define A2F_MMIO_BANK_PRO   0x01u

#define A2F_MMIO_ID_VALUE 0x54u /* 'T' */
#define A2F_MMIO_VERSION  0x1u

/* CTRL bits */
#define A2F_MMIO_CTRL_ARM        0x01u
#define A2F_MMIO_CTRL_STICKY_CLR 0x02u
#define A2F_MMIO_CTRL_RING_RESET 0x04u

/* STATUS bits */
#define A2F_MMIO_ST_ARMED       0x01u
#define A2F_MMIO_ST_OVERFLOW    0x02u /* sticky */
#define A2F_MMIO_ST_HAVE_EVICTED 0x04u
#define A2F_MMIO_ST_RING_FULL   0x08u
#define A2F_MMIO_ST_TRIGGERED  0x10u /* A2F_TRIG_PRE first trigger seen */
#define A2F_MMIO_ST_FROZEN     0x20u /* A2F_TRIG_PRE post window closed */

/* FILT fields */
#define A2F_MMIO_FILT_RW_SHIFT   0u
#define A2F_MMIO_FILT_SLOT_SHIFT 2u
#define A2F_MMIO_FILT_ADDR_EN    0x10u
#define A2F_MMIO_FILT_SLOT_ANY   0x20u
#define A2F_MMIO_FILT_TRIG_SHIFT 6u
#define A2F_MMIO_FILT_RW_MASK    0x03u
#define A2F_MMIO_FILT_SLOT_MASK  0x0Cu
#define A2F_MMIO_FILT_TRIG_MASK  0xC0u

/* IDX: >= this value loads the drain pointer (index = value & 0x7F). */
#define A2F_MMIO_DRAIN_START 0x80u
#define A2F_MMIO_DRAIN_INDEX_MASK 0x7Fu

/* Virtual registers (IDX < 0x80). DATA reads auto-increment IDX. */
#define A2F_MMIO_VR_COUNT    0x00u /* u16 LE */
#define A2F_MMIO_VR_OVERFLOW 0x02u /* u32 LE */
#define A2F_MMIO_VR_CYCLE    0x06u /* u32 LE snapshot */
#define A2F_MMIO_VR_CAPTURED 0x0Au /* u16 LE */
#define A2F_MMIO_VR_FILTERED 0x0Cu /* u16 LE */
#define A2F_MMIO_VR_TRIGGERS 0x0Eu /* u16 LE */
#define A2F_MMIO_VR_MAX      0x10u

/* ------------------------------------------------------------------ */
/* C model                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
    a2f_tap_t         tap;
    a2f_tap_record_t *ring;     /* caller storage, `capacity` records */
    size_t            capacity;
    uint32_t          cycle;    /* sample timestamp counter (wraps) */
    int               armed;
    /* filter shadow (latched on ARM) */
    uint8_t  addr_en;
    uint16_t addr_lo;
    uint16_t addr_hi;
    uint8_t  rw_mode;
    uint8_t  slot_mode;
    uint8_t  slot;
    uint8_t  slot_any;
    uint8_t  req_mask;
    uint8_t  req_value;
    uint8_t  trig_mode;
    uint8_t  trig_mask;
    uint8_t  trig_value;
    uint16_t window;
    /* virtual register access */
    uint8_t  idx;
    uint8_t  drain_active;
    uint16_t drain_index; /* 0..capacity-1; IDX start is 8-bit */
    uint8_t  drain_phase;
} a2f_mmio_t;

/* Initialize over caller ring storage. Returns 0/-1. */
int a2f_mmio_init(a2f_mmio_t *m, a2f_tap_record_t *ring, size_t capacity);

/* Register read/write (off is 0..15). */
uint8_t a2f_mmio_read(a2f_mmio_t *m, uint8_t off);
void a2f_mmio_write(a2f_mmio_t *m, uint8_t off, uint8_t val);

/* Offer one sensed bus cycle; only counted/captured while armed. */
int a2f_mmio_sample(a2f_mmio_t *m, const a2f_tap_pins_t *pins, uint8_t oracle);

/* Test/introspection helpers. */
const a2f_tap_t *a2f_mmio_tap(const a2f_mmio_t *m);
int a2f_mmio_armed(const a2f_mmio_t *m);
size_t a2f_mmio_count(const a2f_mmio_t *m);
uint64_t a2f_mmio_overflow(const a2f_mmio_t *m);
int a2f_mmio_drain(const a2f_mmio_t *m, a2f_event_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_TAP_MMIO_H */
