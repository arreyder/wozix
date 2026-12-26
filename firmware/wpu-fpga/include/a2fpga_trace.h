/*
 * a2fpga_trace.h — A2FPGA Bus-Trace Wire/File Format v0.1 (`a2trace_v1`)
 *
 * Clean-room, host-testable model of the passive 65C02 bus tap for the
 * A2FPGA card. This header is the single source of truth shared by the
 * (future) FPGA capture core, the host capture model in src/, and the
 * replay decoder. See docs/hardware/wpu/a2fpga-bus-trace-architecture.md.
 *
 * SAFETY INVARIANT: the tap is PASSIVE ONLY. It senses A0..A15, D0..D7,
 * the raw R/W line, IOSEL/DEVSEL, IRQ, RES and the slot clocks and it
 * never drives any bus line. DEVSEL/IOSEL are decoded in the FPGA from
 * the sensed address, exactly as the motherboard decoder does; they are
 * never driven by the tap.
 *
 * TWO HARDWARE TRUTHS THIS HEADER ENCODES (GitHub #18):
 *  - the expansion-slot R/W line is HIGH for READ and LOW for WRITE
 *    (Apple IIe Reference Manual, table 7-19a). `A2F_FLAG_WRITE` is the
 *    *normalized* semantic event, not the pin level: use
 *    a2f_rw_pin_to_flags()/a2f_flags_to_rw_pin() at the edge.
 *  - slot pin 19 is VIDEO composite SYNC, not the 65C02 CPU SYNC
 *    (opcode-fetch) pin. The CPU SYNC pin is not routed to expansion
 *    slots, so an opcode fetch is never *sensed*: on silicon it must be
 *    inferred, and the HOST model fills `A2F_FLAG_SYNC` from the
 *    emulator oracle only (see the visibility matrix in
 *    docs/hardware/wpu/a2fpga-bus-trace-architecture.md §3.1).
 *
 * DECOUPLING: this header and the capture/replay core are engine-free;
 * they include no bulkio/DMA header (a2fpga_bulkio.h) and link without
 * it.  Passive observation never depends on A2-1652 active-DMA
 * feasibility.
 */
#ifndef A2FPGA_TRACE_H
#define A2FPGA_TRACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Format identity                                                     */
/* ------------------------------------------------------------------ */

/* File magic: ASCII "A2TR" stored little-endian so the u32 reads
 * 0x32525441 on a little-endian host. Serialization is always
 * little-endian and packed; it never dumps host structs. */
#define A2F_MAGIC_U32   0x32525441u
#define A2F_FORMAT_MAJOR 0u
#define A2F_FORMAT_MINOR 1u /* wire format v0.1 */
/* Header `version` field packs major/minor: (major << 8) | minor. */
#define A2F_FORMAT_VERSION ((uint16_t)((A2F_FORMAT_MAJOR << 8) | A2F_FORMAT_MINOR))

#define A2F_HEADER_SIZE 48u
#define A2F_RECORD_SIZE 8u

/* ------------------------------------------------------------------ */
/* Bus-flag bitmask (one byte per record)                              */
/* ------------------------------------------------------------------ */

/* Normalized write event: 1 = this cycle is a WRITE, 0 = READ.
 * NOT the raw electrical level: the slot's R/W pin is HIGH (1) for READ
 * and LOW (0) for WRITE (IIe RM table 7-19a), i.e. the opposite of this
 * bit. Convert at the edge with a2f_rw_pin_to_flags() /
 * a2f_flags_to_rw_pin(). */
#define A2F_FLAG_WRITE   0x01u
/* Opcode-fetch event: not a directly sensed slot pin. Slot pin 19
 * carries video composite SYNC; the 65C02 SYNC pin is not on the slot
 * connector. Silicon class: inferred from the sampled stream; HOST
 * class: emu-oracle-only (the bridge fills this bit from vrEmu6502
 * GetOpcodeCycle() == 0). It is never read from a slot pin. */
#define A2F_FLAG_SYNC    0x02u
/* IRQ line asserted (low) at the sampled cycle. */
#define A2F_FLAG_IRQ     0x04u
/* RES line asserted (low) at the sampled cycle. */
#define A2F_FLAG_RESET   0x08u
/* Address decoded into the $C000-$CFFF I/O page (IOSEL region). */
#define A2F_FLAG_IOSEL   0x10u
/* Address decoded as a device-select for this board's slot. */
#define A2F_FLAG_DEVSEL  0x20u
/* Record is an overflow/trigger marker synthesized by the capturer,
 * not a sampled bus cycle. Data byte carries the marker kind. */
#define A2F_FLAG_MARKER  0x40u
#define A2F_FLAG_RESERVED 0x80u

#define A2F_MARKER_OVERFLOW 0x01u /* data byte when FLAG_MARKER set */
#define A2F_MARKER_TRIGGER  0x02u

/* ------------------------------------------------------------------ */
/* In-memory event (NOT the wire layout; encode/decode goes through   */
/* a2f_capture_serialize / a2f_replay_decode byte by byte).            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t delta_cycles; /* cycles since previous captured record */
    uint16_t address;      /* A0..A15 */
    uint8_t  data;         /* D0..D7 */
    uint8_t  flags;        /* A2F_FLAG_* bitmask */
} a2f_event_t;

/* ------------------------------------------------------------------ */
/* File header (the 48-byte wire header, minus the magic/size fields  */
/* the encoder always writes canonically).                            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint16_t version;        /* A2F_FORMAT_VERSION in v0.1 files */
    uint32_t capacity_records; /* ring depth the capture ran with */
    uint64_t total_cycles;   /* sum of all record deltas */
    uint64_t recorded;       /* records in the file (payload count) */
    uint64_t dropped;        /* ring-overwrite drop counter */
    uint64_t trigger_hits;   /* trigger matches during capture */
} a2f_header_t;

/* Canonical encoder: writes the 48-byte header plus `count` records
 * from `events` (oldest first). The encoder always writes the magic,
 * the v0.1 version, header_len 48, record_size 8 and reserved 0; the
 * caller-supplied header fields are validated first: `hdr->recorded`
 * must equal `count` and `hdr->total_cycles` must equal the sum of the
 * event deltas. Returns 0 on success, -1 on bad args / short buffer
 * (nothing is written past out_cap; *out_len receives the required
 * length either way when non-NULL). */
int a2f_trace_encode(const a2f_header_t *hdr, const a2f_event_t *events,
                     size_t count, uint8_t *out, size_t out_cap,
                     size_t *out_len);

/* CRC-32 (IEEE 802.3, reflected polynomial 0xEDB88320, init/xorout
 * 0xFFFFFFFF) seeded with `seed` (0 starts a fresh digest). A2trace_v1
 * stores no CRC field: the CLI reports computed digests so two files
 * can be compared bit-for-bit. Returns `seed` for NULL buf. */
uint32_t a2f_crc32(uint32_t seed, const uint8_t *buf, size_t len);

/* ------------------------------------------------------------------ */
/* Fabric budget (Slot-7 A2FPGA: HD Video + virtual Mockingboard      */
/* already resident; this tap must fit beside them). Numbers are the  */
/* v0.1 engineering budget the RTL must meet, enforced by             */
/* a2f_budget_check() in tests and by synthesis reports later.        */
/* ------------------------------------------------------------------ */

/* UNVERIFIED v0.1 ESTIMATES (GitHub #18): no synthesis run exists and
 * no part has been fitted. The 10,000-LUT device class, the per-core
 * LUT/FF numbers and the 64 KiB BRAM ring are engineering guesses to be
 * replaced by a real synthesis baseline (§7 of the architecture doc).
 * `A2F_BUDGET_VERIFIED == 0` marks that state for tests and docs. */
#define A2F_BUDGET_VERIFIED          0
#define A2F_BUDGET_FABRIC_LUT        10000u /* device budget assumed (small FPGA) */
#define A2F_BUDGET_VIDEO_LUT          3500u /* existing HD Video core (est.) */
#define A2F_BUDGET_MOCKINGBOARD_LUT   1500u /* existing virtual Mockingboard (est.) */
#define A2F_BUDGET_CAPTURE_LUT        2500u /* this tap: decode+filter+trigger */
#define A2F_BUDGET_CAPTURE_FF         1200u
#define A2F_BUDGET_RING_RECORDS       8192u /* ring depth in records */
#define A2F_BUDGET_RING_BYTES         (A2F_BUDGET_RING_RECORDS * A2F_RECORD_SIZE) /* 64 KiB BRAM */
#define A2F_BUDGET_RING_BRAM_KIB      64u

/* Returns 1 when the summed LUT budget fits the assumed fabric.  This
 * proves the arithmetic, NOT that the design fits real silicon. */
int a2f_budget_check(void);

/* ------------------------------------------------------------------ */
/* Raw R/W polarity vs normalized events (GitHub #18)                */
/* ------------------------------------------------------------------ */

/* Raw electrical levels on the //e expansion-slot connector (IIe RM
 * table 7-19a): the R/W line is HIGH for READ and LOW for WRITE. */
#define A2F_RW_PIN_READ  1u
#define A2F_RW_PIN_WRITE 0u

/* Normalized semantic predicates over a record's A2F_FLAG_* byte. */
#define A2F_EV_IS_WRITE(flags) (((flags) & A2F_FLAG_WRITE) != 0u)
#define A2F_EV_IS_READ(flags)  (((flags) & A2F_FLAG_WRITE) == 0u)

/* Edge conversion, both directions.  READ (pin HIGH) clears the
 * normalized WRITE bit; WRITE (pin LOW) sets it.  The functions are
 * total: only the polarity bits are considered, so other bits in
 * `flags`/`rw_pin` are ignored. */
static inline uint8_t a2f_rw_pin_to_flags(uint8_t rw_pin)
{
    return ((rw_pin & A2F_RW_PIN_READ) != 0u) ? 0u : A2F_FLAG_WRITE;
}
static inline uint8_t a2f_flags_to_rw_pin(uint8_t flags)
{
    return A2F_EV_IS_WRITE(flags) ? A2F_RW_PIN_WRITE : A2F_RW_PIN_READ;
}

/* ------------------------------------------------------------------ */
/* Visibility classes (GitHub #18: what the card can actually know)   */
/* ------------------------------------------------------------------ */

typedef enum {
    A2F_VIS_PHYSICAL = 0,   /* sensed directly on the slot connector */
    A2F_VIS_INFERRED = 1,   /* derived in-FPGA from physical signals */
    A2F_VIS_EMU_ORACLE = 2, /* HOST-only emulator oracle; no silicon path */
    A2F_VIS_HOST_SYNTH = 3, /* synthesized marker, not an observation */
    A2F_VIS_UNKNOWN = 4     /* not a defined flag bit */
} a2f_visibility_t;

/* Visibility class of one A2F_FLAG_* bit (a single bit, not a set),
 * for the HOST capture path: WRITE/IOSEL/DEVSEL/IRQ/RESET are physical;
 * SYNC is emu-oracle-only here (silicon would have to infer it, §3.1);
 * MARKER is host-synthesized. */
a2f_visibility_t a2f_flag_visibility(uint8_t flag_bit);
const char *a2f_visibility_name(a2f_visibility_t vis);

/* ------------------------------------------------------------------ */
/* Trigger / filter configuration                                      */
/* ------------------------------------------------------------------ */

typedef enum {
    A2F_IO_ANY = 0,    /* no $C0xx restriction */
    A2F_IO_ONLY_C0XX,  /* only $C000-$C0FF */
    A2F_IO_EXCLUDE_C0XX /* everything except $C000-$C0FF */
} a2f_io_mode_t;

typedef enum {
    A2F_TRIG_OFF = 0,   /* filter alone decides capture */
    A2F_TRIG_ONLY,      /* capture only events matching the trigger */
    A2F_TRIG_WINDOW,    /* a trigger match opens a window capturing the
                           next `window_events` filter-passing events
                           (the trigger event itself included) */
    A2F_TRIG_PRE        /* rolling pre-event ring (GitHub #51): capture
                           every filter-passing event until the first
                           trigger; then capture the trigger plus up to
                           `window_events` following filter-passing events
                           and freeze. `window_events` counts events AFTER
                           the trigger (0 = freeze on trigger). Only the
                           a2f_tap_t model/RTL implement this mode. */
} a2f_trigger_mode_t;

typedef struct {
    int              addr_filter_en; /* 0: ignore addr_lo/addr_hi */
    uint16_t         addr_lo;        /* inclusive */
    uint16_t         addr_hi;        /* inclusive */
    a2f_io_mode_t    io_mode;
    uint8_t          required_mask;  /* (flags & mask) must equal value */
    uint8_t          required_value;
    a2f_trigger_mode_t trigger_mode;
    uint8_t          trigger_mask;   /* (flags & mask) == trigger_value */
    uint8_t          trigger_value;
    uint32_t         window_events;  /* used by A2F_TRIG_WINDOW */
} a2f_filter_t;

/* 1 when `flags` satisfies (flags & mask) == value. */
int a2f_flags_match(uint8_t flags, uint8_t mask, uint8_t value);
/* 1 when `addr` is in the $C0xx page. */
int a2f_addr_is_c0xx(uint16_t addr);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_TRACE_H */
