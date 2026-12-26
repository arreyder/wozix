/*
 * a2fpga_flight_recorder.h — A2FPGA flight recorder / hardware profiler
 * (GitHub #51), built on the GitHub #18 passive cycle-timestamped tap.
 *
 * This is the executable HOST reference model for
 * rtl/a2fpga_flight_recorder.v. It does NOT add another capture engine:
 * the event ring, overflow accounting and A2F_TRIG_PRE pre-event freeze
 * semantics are the a2f_tap_t passive tap. This layer adds:
 *
 *   - bounded hardware-style profile counters over every sampled event:
 *       bank changes      observed valid writes to RAMWorks $C073
 *       unknown banks     invalid $C073 write (bit 7 set) or accesses to
 *                         the RamWorks-capable $0200-$BFFF window while
 *                         no valid bank identity is known
 *       slot accesses     per-slot read/write counts over the slot I/O
 *                         ($C080+16*n..+15) and slot ROM ($C100+256*(n-1))
 *                         windows decoded from the sensed address
 *       repeated ranges   every access binned by 4 KiB A15..A12 region
 *       reset events      sensed RES-flagged samples
 *       instruction fetch SYNC-flagged records (HOST emulator oracle only;
 *                         never sensed on silicon, see a2fpga_trace.h)
 *   - a bounded triggerable pre-event ring through A2F_TRIG_PRE.
 *
 * PASSIVE-ONLY: the model reads raw sensed pins; it has no bus output.
 * The RTL module keeps every bus signal an `input wire` exactly like
 * a2fpga_passive_tap.v.
 *
 * RESET RETENTION LIMITS: CPU RES is observed and counted in reset_events
 * but NEVER clears the ring, counters or PRE trigger state (the ring keeps
 * the crash history across a CPU reset). Only FPGA reset_n / an explicit
 * tap clear resets the ring and counters. Hardware profile counters
 * (range/slot/bank/unknown/reset/bus) are 16-bit and wrap modulo 2^16,
 * matching the #18 16-bit stat counters; the tap's cycle/overflow counts
 * remain 32-bit. The HOST replay profile uses 64-bit counters over the
 * bounded trace file (no wrap in a trace).
 *
 * VISIBILITY / ATTRIBUTION: PC attribution requires A2F_FLAG_SYNC records
 * from an explicitly declared reliable source (emu-oracle today). PID
 * attribution requires an explicit process map; neither is ever inferred
 * from a raw address here. Hardware has no SYNC input, so the RTL profile
 * reports zero instruction-fetch counts.
 */
#ifndef A2FPGA_FLIGHT_RECORDER_H
#define A2FPGA_FLIGHT_RECORDER_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_passive_tap.h"
#include "a2fpga_trace.h"

#ifdef __cplusplus
extern "C" {
#endif

#define A2FR_RANGE_BINS 16u   /* 4 KiB regions, index = address >> 12 */
#define A2FR_RANGE_SHIFT 12u
#define A2FR_SLOT_COUNT 8u
#define A2FR_RAMWORKS_ADDR 0xC073u
#define A2FR_RAMWORKS_LO 0x0200u
#define A2FR_RAMWORKS_HI 0xBFFFu

/* Human-readable retention contract for reports / JSON. */
#define A2FR_RESET_RETENTION \
    "ring-and-counters-retained-across-cpu-res-cleared-on-fpga-reset"
#define A2FR_RESET_RETENTION_LIMITS \
    "CPU RES is recorded, never clears state; FPGA reset_n/clear clears ring and counters; hardware profile counters wrap at 2^16, tap cycle/overflow at 2^32; HOST replay counters are 64-bit"

typedef struct {
    uint64_t samples;             /* every profile_event/sample offered */
    uint64_t bus_events;          /* non-marker events */
    uint64_t marker_events;       /* synthesized MARKER records */
    uint64_t instruction_fetches; /* events carrying A2F_FLAG_SYNC */
    uint64_t range_hits[A2FR_RANGE_BINS];
    uint64_t slot_reads[A2FR_SLOT_COUNT];
    uint64_t slot_writes[A2FR_SLOT_COUNT];
    uint64_t io_page_events;      /* $C000-$CFFF bus events */
    uint64_t bank_changes;        /* valid $C073 writes changing bank */
    uint64_t unknown_bank_writes; /* $C073 writes with data bit 7 set */
    uint64_t unknown_bank_accesses; /* $0200-$BFFF events while unknown */
    uint64_t reset_events;        /* events carrying A2F_FLAG_RESET */
    uint8_t  bank_known;          /* 1 when bank holds a valid 0..127 id */
    uint8_t  bank;                /* last valid RAMWorks bank (0..127) */
} a2fr_profile_t;

typedef struct {
    a2f_tap_t       tap;     /* #18 passive ring + A2F_TRIG_PRE state */
    a2fr_profile_t  profile;
} a2fr_recorder_t;

/* Initialize a profile. `initial_bank_known` != 0 and initial_bank <= 127
 * starts with that bank known (e.g. from a MAME @S snapshot); otherwise the
 * bank starts unknown and unknown_bank_accesses counts early RAM activity. */
void a2fr_profile_init(a2fr_profile_t *p, int initial_bank_known,
                       uint8_t initial_bank);

/* Accumulate one decoded a2trace_v1 event (markers are counted but never
 * treated as bus cycles or bank writes). */
void a2fr_profile_event(a2fr_profile_t *p, const a2f_event_t *ev);

/* Accumulate one sampled bus cycle using normalized flags produced by the
 * tap (including the HOST-only oracle SYNC bit when enabled). */
void a2fr_profile_sample(a2fr_profile_t *p, uint16_t addr, uint8_t data,
                         uint8_t flags);

/* Initialize a flight recorder over caller-provided ring storage. The
 * filter uses the normal tap fields; set trigger_mode = A2F_TRIG_PRE for
 * a bounded pre-event crash ring, or any other mode for capture-only use. */
int a2fr_recorder_init(a2fr_recorder_t *r, a2f_tap_record_t *ring,
                       size_t capacity, const a2f_tap_filter_t *filter,
                       int initial_bank_known, uint8_t initial_bank);

/* Offer one sensed bus cycle: update the profile over every offered
 * sample, then offer it to the underlying tap (filter / PRE freeze / ring).
 * `oracle_sync` is honored only when a2f_tap_set_oracle_sync(&r->tap, 1)
 * was called; mirrors a2f_tap_sample. Returns A2F_TAP_CAPTURED /
 * A2F_TAP_FILTERED, or -1 on bad args. */
int a2fr_recorder_sample(a2fr_recorder_t *r, uint32_t cycle,
                         const a2f_tap_pins_t *pins, uint8_t oracle_sync);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_FLIGHT_RECORDER_H */
