/*
 * a2fpga_trace.h — A2FPGA Bus-Trace Wire/File Format v0.1 (`a2trace_v1`)
 *
 * Clean-room, host-testable model of the passive 65C02 bus tap for the
 * A2FPGA card. This header is the single source of truth shared by the
 * (future) FPGA capture core, the host capture model in src/, and the
 * replay decoder. See docs/hardware/wpu/a2fpga-bus-trace-architecture.md.
 *
 * SAFETY INVARIANT: the tap is PASSIVE ONLY. It senses A0..A15, D0..D7,
 * RW, PHI0/PHI2, SYNC, IRQ and RES and it never drives any bus line.
 * DEVSEL/IOSEL are decoded in the FPGA from the sensed address, exactly
 * as the motherboard decoder does; they are never driven by the tap.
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

/* RW line level at the sampled cycle: 1 = write, 0 = read. */
#define A2F_FLAG_WRITE   0x01u
/* SYNC asserted: this cycle is an opcode fetch. */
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

#define A2F_BUDGET_FABRIC_LUT        10000u /* device budget assumed (small FPGA) */
#define A2F_BUDGET_VIDEO_LUT          3500u /* existing HD Video core (est.) */
#define A2F_BUDGET_MOCKINGBOARD_LUT   1500u /* existing virtual Mockingboard (est.) */
#define A2F_BUDGET_CAPTURE_LUT        2500u /* this tap: decode+filter+trigger */
#define A2F_BUDGET_CAPTURE_FF         1200u
#define A2F_BUDGET_RING_RECORDS       8192u /* ring depth in records */
#define A2F_BUDGET_RING_BYTES         (A2F_BUDGET_RING_RECORDS * A2F_RECORD_SIZE) /* 64 KiB BRAM */
#define A2F_BUDGET_RING_BRAM_KIB      64u

/* Returns 1 when the summed LUT budget fits the assumed fabric. */
int a2f_budget_check(void);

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
    A2F_TRIG_WINDOW     /* a trigger match opens a window capturing the
                           next `window_events` filter-passing events
                           (the trigger event itself included) */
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
