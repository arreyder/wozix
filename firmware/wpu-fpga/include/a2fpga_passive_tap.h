/*
 * a2fpga_passive_tap.h — passive, cycle-timestamped bus-event tap with a
 * configurable hardware filter, for the A2FPGA (GitHub #18, A2-1862).
 *
 * This is the executable REFERENCE MODEL for the RTL in
 * rtl/a2fpga_passive_tap.v. It is deliberately shaped like hardware:
 *
 *   - the sample interface takes RAW SENSED PIN LEVELS only (address,
 *     data, the raw R/W pin, IOSEL/DEVSEL levels, IRQ/RES levels). The
 *     tap has no way to read CPU-internal state (no PC, no SYNC pin);
 *   - the ring stores 8-byte records whose first word is the absolute
 *     32-bit cycle timestamp (the RTL infers a block RAM);
 *   - one 32-bit shadow register (`evicted_cycle`) preserves the delta
 *     of the oldest surviving record across ring overwrites;
 *   - the overflow counter and sticky flag are hardware status, not
 *     in-band records (markers are a capturer/CLI concept).
 *
 * SAFETY INVARIANT (A2-1827 §2): the tap is PASSIVE ONLY. It never
 * drives a bus line; the C model has no output pin at all and the RTL
 * port list exposes every bus signal as an `input wire`. A design that
 * adds an output path to a bus pin fails review regardless of tests.
 *
 * VISIBILITY (A2-1827 §3.1): the tap records only `physical` signals.
 * `A2F_FLAG_SYNC` is `emu-oracle-only` on HOST and `inferred` on
 * silicon; it is NEVER sensed. It enters a record only when the HOST
 * caller explicitly enables the oracle path and passes the bit in
 * (a2f_tap_set_oracle_sync + the `oracle_sync` argument), which models
 * the A2-1588 bridge filling SYNC from vrEmu6502. The RTL has no such
 * input. `A2F_FLAG_MARKER` is never produced by a sampled record.
 *
 * DECOUPLING (A2-1827 §3.2): engine-free; includes no bulkio/DMA
 * header and links without src/a2fpga_bulkio.c.
 */
#ifndef A2FPGA_PASSIVE_TAP_H
#define A2FPGA_PASSIVE_TAP_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Slot decode windows (Apple //e memory map)                          */
/* ------------------------------------------------------------------ */

#define A2F_SLOT_COUNT       8u
#define A2F_SLOT_IO_BASE     0xC080u /* slot 0 I/O; slot n at +16*n       */
#define A2F_SLOT_IO_STRIDE   16u
#define A2F_SLOT_ROM_BASE    0xC100u /* slot 1 ROM; slot n at +256*(n-1)  */
#define A2F_SLOT_ROM_STRIDE  256u

/* Slot 0 I/O: $C080-$C08F. Slots 1-7: $C090-$C0FF. */
int a2f_slot_io_lo(uint8_t slot, uint16_t *lo, uint16_t *hi);
/* Slot ROM: slot n (1..7) at $Cn00-$CnFF. Slot 0 has no $C100+ window. */
int a2f_slot_rom_lo(uint8_t slot, uint16_t *lo, uint16_t *hi);
int a2f_addr_is_slot_io(uint16_t addr, uint8_t slot);
int a2f_addr_is_slot_rom(uint16_t addr, uint8_t slot);

/* ------------------------------------------------------------------ */
/* Raw sensed pins (inputs only)                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t addr;     /* A0..A15 */
    uint8_t  data;     /* D0..D7 */
    uint8_t  rw_pin;   /* raw slot R/W: A2F_RW_PIN_READ / A2F_RW_PIN_WRITE */
    uint8_t  ioselect; /* IOSEL level (sensed pin or in-FPGA replica decode) */
    uint8_t  devsel;   /* DEVSEL level for the selected slot */
    uint8_t  irq;      /* IRQ level (asserted high here) */
    uint8_t  res;      /* RES level (asserted high here) */
} a2f_tap_pins_t;

/* ------------------------------------------------------------------ */
/* Hardware filter                                                     */
/* ------------------------------------------------------------------ */

/* Normalized R/W selection (uses A2F_FLAG_WRITE, never the raw pin). */
typedef enum {
    A2F_TAP_RW_ANY = 0,
    A2F_TAP_RW_READ_ONLY,
    A2F_TAP_RW_WRITE_ONLY
} a2f_tap_rw_mode_t;

/* Slot window selection. `slot` in the filter is 0..7; 0xFF means
 * "any slot". A2F_TAP_SLOT_IO matches $C080+16*slot..+15;
 * A2F_TAP_SLOT_ROM matches $C100+256*(slot-1)..+255 (slot 0: none). */
typedef enum {
    A2F_TAP_SLOT_OFF = 0,
    A2F_TAP_SLOT_IO,
    A2F_TAP_SLOT_ROM,
    A2F_TAP_SLOT_IO_OR_ROM
} a2f_tap_slot_mode_t;

typedef struct {
    int                addr_filter_en; /* 0: ignore addr_lo/addr_hi */
    uint16_t           addr_lo;        /* inclusive */
    uint16_t           addr_hi;        /* inclusive */
    a2f_tap_rw_mode_t  rw_mode;
    a2f_tap_slot_mode_t slot_mode;
    uint8_t            slot;           /* 0..7, or 0xFF for any */
    uint8_t            required_mask;  /* (flags & mask) == value */
    uint8_t            required_value;
    a2f_trigger_mode_t trigger_mode;
    uint8_t            trigger_mask;
    uint8_t            trigger_value;
    /* A2F_TRIG_WINDOW: total events including trigger.
     * A2F_TRIG_PRE: post-trigger events after the trigger record. */
    uint32_t           window_events;
} a2f_tap_filter_t;

/* ------------------------------------------------------------------ */
/* Timestamped ring record (the RTL's 8-byte BRAM word)               */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t cycle;   /* absolute wrapping 32-bit sample timestamp */
    uint16_t address; /* A0..A15 */
    uint8_t  data;    /* D0..D7 */
    uint8_t  flags;   /* A2F_FLAG_* (physical; SYNC only if oracle on) */
} a2f_tap_record_t;

typedef struct {
    a2f_tap_record_t *storage; /* caller-provided ring, `capacity` records */
    size_t            capacity;
    size_t            head; /* index of oldest valid record */
    size_t            count;
    a2f_tap_filter_t  filter;
    uint32_t          last_captured_cycle;
    int               have_last_cycle;
    uint32_t          window_remaining;
    /* Shadow of the last evicted record's timestamp: lets the oldest
     * survivor keep its original delta across overwrites. */
    uint32_t          evicted_cycle;
    int               have_evicted;
    uint64_t          seen;          /* every sample offered */
    uint64_t          filtered_out;  /* rejected by filter/trigger */
    uint64_t          captured;      /* records ever written */
    uint64_t          trigger_hits;
    uint64_t          overflow_count; /* oldest records overwritten */
    int               overflow_sticky; /* set on first overwrite */
    int               oracle_sync_en;  /* HOST-only; default 0 */
    uint64_t          oracle_sync_used;
    /* A2F_TRIG_PRE state (GitHub #51). CPU RES does not clear these;
     * only a2f_tap_init / FPGA reset does. */
    int               pre_triggered;   /* first trigger seen */
    int               pre_frozen;      /* post-trigger bound reached */
    uint32_t          post_remaining;  /* post-trigger events left */
} a2f_tap_t;

/* Initialize over caller storage (no dynamic allocation anywhere).
 * Returns 0 on success, -1 on bad args (NULL storage or capacity 0). */
int a2f_tap_init(a2f_tap_t *tap, a2f_tap_record_t *storage, size_t capacity,
                 const a2f_tap_filter_t *filter);

/* HOST-only oracle path (models the A2-1588 bridge's vrEmu6502 SYNC).
 * Disabled by default: a sampled record can never carry A2F_FLAG_SYNC
 * unless this is explicitly enabled. The RTL has no counterpart. */
void a2f_tap_set_oracle_sync(a2f_tap_t *tap, int enable);

/* Payload kinds returned by a2f_tap_sample (same values as the
 * capturer's A2F_PUSH_*; the tap does not include a2fpga_capture.h). */
enum {
    A2F_TAP_FILTERED = 0,
    A2F_TAP_CAPTURED = 1
};

/* Offer one sensed bus cycle. `oracle_sync` is honored only when the
 * oracle path is enabled; otherwise it is ignored (not counted).
 * Returns A2F_TAP_CAPTURED / A2F_TAP_FILTERED, or -1 on NULL args. */
int a2f_tap_sample(a2f_tap_t *tap, uint32_t cycle,
                   const a2f_tap_pins_t *pins, uint8_t oracle_sync);

/* 1 when every flag bit in `flags` is observable by the tap (physical,
 * plus SYNC when the HOST oracle path is enabled). MARKER and RESERVED
 * are never observable in a sampled record. */
int a2f_tap_flags_observable(uint8_t flags, int oracle_sync_en);

/* Build the normalized flag byte from raw sensed pins (no SYNC). */
uint8_t a2f_tap_pins_to_flags(const a2f_tap_pins_t *pins);

size_t a2f_tap_count(const a2f_tap_t *tap);
int a2f_tap_get(const a2f_tap_t *tap, size_t index, a2f_tap_record_t *out);
uint64_t a2f_tap_overflow_count(const a2f_tap_t *tap);
int a2f_tap_overflow_sticky(const a2f_tap_t *tap);
/* A2F_TRIG_PRE status: 1 after the first trigger / after the bounded
 * post-trigger window closed. Zero for other trigger modes. */
int a2f_tap_pre_triggered(const a2f_tap_t *tap);
int a2f_tap_pre_frozen(const a2f_tap_t *tap);

/* Drain the ring oldest-first into wire events (delta_cycles recomputed
 * exactly as a2f_capture_push would have stored them). Returns the
 * number of records written, or -1 on bad args / out_cap too small. */
long a2f_tap_drain(const a2f_tap_t *tap, a2f_event_t *out, size_t out_cap);

/* Fill the a2trace_v1 header fields for the current ring contents
 * (dropped = overflow_count). */
void a2f_tap_header(const a2f_tap_t *tap, a2f_header_t *out);

/* Serialize header + records in a2trace_v1 format, oldest first. The
 * output is byte-identical to a2f_capture_serialize() for the same
 * accepted event stream (proven by the cross-validation test). */
int a2f_tap_serialize(const a2f_tap_t *tap, uint8_t *out, size_t out_cap,
                      size_t *out_len);

/* ------------------------------------------------------------------ */
/* Device headroom: VERIFIED production-part baseline (A2-1862)       */
/* ------------------------------------------------------------------ */
/*
 * Source: a2fpga_core `boards/a2n20v2/impl/pnr/a2n20v2.rpt.txt`
 * (Gowin V1.9.12.01, PnR 2026-08-08, part GW2AR-LV18QN88C8/I7): the
 * classic production core (HDMI + virtual Mockingboard) uses
 * 8,560/20,736 Logic, 4,227/15,750 Register, 40/46 BSRAM, 14/24 DSP.
 * This is a real synthesis report of the existing firmware baseline —
 * NOT of this tap. A2F_BUDGET_VERIFIED stays 0 until the tap itself is
 * synthesized; these constants bound what the tap may consume.
 */
#define A2F_DEVICE_PART "GW2AR-LV18QN88C8/I7"
#define A2F_DEVICE_BASELINE_SOURCE \
    "a2fpga_core a2n20v2 PnR report, Gowin V1.9.12.01, 2026-08-08"
#define A2F_DEVICE_BASELINE_VERIFIED 1
#define A2F_DEVICE_LOGIC_TOTAL   20736u /* LUT4 */
#define A2F_DEVICE_REG_TOTAL     15750u
#define A2F_DEVICE_BSRAM_BLOCKS  46u
#define A2F_DEVICE_BSRAM_BLOCK_BYTES 2304u /* 18 Kbit */
#define A2F_DEVICE_DSP_TOTAL     24u
#define A2F_DEVICE_BASELINE_LOGIC 8560u
#define A2F_DEVICE_BASELINE_REG   4227u
#define A2F_DEVICE_BASELINE_BSRAM 40u
#define A2F_DEVICE_BASELINE_DSP   14u
#define A2F_TAP_FREE_LOGIC       (A2F_DEVICE_LOGIC_TOTAL - A2F_DEVICE_BASELINE_LOGIC)
#define A2F_TAP_FREE_REG         (A2F_DEVICE_REG_TOTAL - A2F_DEVICE_BASELINE_REG)
#define A2F_TAP_FREE_BSRAM_BLOCKS (A2F_DEVICE_BSRAM_BLOCKS - A2F_DEVICE_BASELINE_BSRAM)
#define A2F_TAP_FREE_BSRAM_BYTES (A2F_TAP_FREE_BSRAM_BLOCKS * A2F_DEVICE_BSRAM_BLOCK_BYTES) /* 13824 */
/* Largest 8-byte-record ring the free production BSRAM can hold: 1,728. */
#define A2F_TAP_RING_RECORDS_MAX (A2F_TAP_FREE_BSRAM_BYTES / A2F_RECORD_SIZE)

/* Open-source P&R/timing baseline (A2-1886): nextpnr-himbaechel-gowin
 * 0.9-3 (+ the GW2A-18C chipdb) placed/routed rtl/tap_pnr_top.v for
 * GW2A-LV18QN88C8/I7 at 156.18 MHz against the 54 MHz clk_logic
 * constraint, with BSRAM 4/46, DFF 404 and LUT4 874. The production
 * bitstream still requires the vendor Gowin EDA flow, so
 * A2F_BUDGET_VERIFIED stays 0 (its v0.1 64 KiB ring is infeasible). */
#define A2F_TAP_PAR_VERIFIED 1
#define A2F_TAP_PAR_FMAX_MHZ 156

/* Proves the headroom arithmetic and that the v0.1 ring estimate
 * (A2F_BUDGET_RING_RECORDS = 8,192) does NOT fit the measured free
 * BSRAM, while A2F_TAP_RING_RECORDS_MAX does. Returns 1 on success. */
int a2f_device_headroom_check(void);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_PASSIVE_TAP_H */
