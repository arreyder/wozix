/*
 * a2fpga_proactive.h -- A2FPGA proactive bus-observed accelerator
 * (GitHub #19, A2-1863).
 *
 * The passive sibling of the A2-1656 streaming reducer.  The reducer is
 * *request/response*: the CPU starts a job, the engine reads the window
 * from RAM, the CPU polls and reads the result.  The proactive engine
 * instead snoops the CPU's own writes into an armed window and keeps a
 * streaming CRC32 and a dirty-region bitmap up to date *while the CPU
 * publishes the data*, so that when the 65C02 later asks for the
 * result it is already computed.
 *
 * Fail-closed model.  A snoop cannot stall the CPU, so the design must
 * never silently return a stale or partial result.  Three invariants
 * are programmed by the caller and checked on every observed write and
 * on every query:
 *
 *   - range:    BASE/LEN ($0200-$BFFF, 1..0x4000 bytes, must not wrap)
 *   - identity: IDTAG, latched at ARM; reprogramming it invalidates
 *               (BADID) until the next ARM
 *   - generation: GEN, latched at ARM; reprogramming it invalidates
 *               (STALE) until the next ARM
 *
 * A2-1911 sequential publication contract (CAPS.SEQ).  A write-event
 * stream CRC is NOT in general the CRC of the final buffer contents:
 * duplicates, holes, reordering and post-commit overwrites all make the
 * stream digest diverge from the memory digest.  Hardware acceptance is
 * therefore restricted to exactly one observed write at each
 * consecutive expected address: base+0, base+1, ..., base+len-1, in
 * that publication order, with no further in-window write after the
 * window is complete.  Any deviation is a sticky SEQ/OVER fault (VALID
 * cleared, software fallback required).  A completed publication also
 * requires an unchanged bank/ownership identity: the observed bank tag
 * (BANK register, default pinned main RAM) is latched at ARM and any
 * **signalled** switch to another (or unverifiable) bank invalidates
 * (BANK fault).  A 16-bit address alone can never identify a RamWorks/
 * Aux bank, so a switch that is NOT signalled to the engine (no BANK
 * register write / a2f_pro_bank() call) is invisible and the stream is
 * accepted as if it were the pinned bank: an unsupported discipline.
 * Integrator rule: wire the BANK register to the real bank state, or
 * have the guest signal every softswitch bank change.  The
 * The ARM epoch (EPOCH register) increments on every successful ARM;
 * a raw multi-byte reader compares it before/after its readback so a
 * re-arm that reuses the same GEN/WRITTEN/MOVED values is still
 * detectable (the SDK does the same in a2fpga_proactive_query).
 *
 * engine freezes the committed snapshot (LATCH register): a
 * completed publication rejects further in-window writes, and any
 * mutation, re-arm or bank change clears the latch and VALID, so a
 * multi-byte readback can be re-checked by the driver.
 *
 * plus the hardware hazards: observed writes that arrive faster than
 * the snoop pipeline drains them are dropped (OVERFLOW), and a query
 * made while the queue is not drained reports BUSY.  Any drop or
 * mismatch clears STATUS.VALID: the result is then "not a snapshot" and
 * the driver must fall back to a native pass (or re-ARM and retry).
 *
 * The engine is read-only on the bus in the sense that it only
 * observes: `a2f_pro_bus_write` is called *in addition to* the store
 * that the CPU is doing, never instead of it.  The model never drives
 * a bus cycle and never writes RAM.
 *
 * Device window: the shared card side-port (`$C0CC-$C0CE`) in the
 * proactive page of the single 16-byte slot window (`$C0C0-$C0CF`);
 * write 0x01 to window offset 0xF to select that page (0x00 returns to
 * the passive tap page).  ID byte 0x50 on the EXT_IDX read so a driver
 * can tell the two engines apart.
 */
#ifndef A2FPGA_PROACTIVE_H
#define A2FPGA_PROACTIVE_H

#include <stdint.h>

#include "a2fpga_card.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Side-port ($C0CC-$C0CF), shared layout with the reducer             */
/* ------------------------------------------------------------------ */

#define A2F_PRO_EXT_IDX  0x0Cu
#define A2F_PRO_EXT_DATA 0x0Du
#define A2F_PRO_EXT_STAT 0x0Eu

/* A2-1913 single-slot bank register: a write to 0xF selects the page of
 * the shared 16-byte window -- 0x00 = passive tap page, 0x01 = this
 * proactive side-port page.  In the tap page an 0xF store is a
 * fail-closed DATA store, so the bank store cannot alias a register. */
#define A2F_PRO_EXT_BANK     0x0Fu
#define A2F_PRO_EXT_BANK_TAP 0x00u
#define A2F_PRO_EXT_BANK_PRO 0x01u

#define A2F_PRO_ID  0x50u /* read of EXT_IDX */
#define A2F_PRO_VER 0x10u

/* CAPS bits */
#define A2F_PRO_CAP_CRC32  0x01u
#define A2F_PRO_CAP_DIRTY  0x02u
#define A2F_PRO_CAP_TAGS   0x04u
#define A2F_PRO_CAP_FIFO   0x08u
#define A2F_PRO_CAP_SEED   0x10u
#define A2F_PRO_CAP_SEQ    0x20u /* A2-1911 sequential publication */
#define A2F_PRO_CAP_MULTIREDUCE 0x40u /* A2-3586: sum/xor/nl/zero/hi in the
                                       * same drain step as CRC32 (zero extra
                                       * guest cycles per byte; the bytes are
                                       * already on the bus) */
#define A2F_PRO_CAP_LINE_INDEX 0x80u /* gh#52: bounded speculative $0A offset
                                      * index built in the same drain step */
/* gh#52 speculative line-index geometry/flags.  A bounded pending index is
 * captured for every window up to A2F_PRO_LINE_MAX_LEN bytes; it is readable
 * only after a complete, fault-free sequential publication and never on a
 * partial/faulted window.  More than A2F_PRO_LINE_CAP newlines sets OVERFLOW
 * (count reducer still exact); >LINE_MAX_LEN sets UNSUPPORTED. */
#define A2F_PRO_LINE_CAP       16u
#define A2F_PRO_LINE_MAX_LEN   512u
#define A2F_PRO_LINE_CAPS      0x41u /* version 1, log2(cap)=4 */
#define A2F_PRO_LINE_F_OVERFLOW    0x01u
#define A2F_PRO_LINE_F_UNSUPPORTED 0x02u
#define A2F_PRO_LINE_F_COMPLETE    0x04u

/* CAPS2 (A2-3689) */
#define A2F_PRO_CAP2_CHAIN 0x01u /* ARM_CONTINUE sticky-seed chaining */

/* CTRL (write-only) */
#define A2F_PRO_CTRL_ARM    0x01u /* latch tags, reset result, start snoop */
#define A2F_PRO_CTRL_DISARM 0x02u /* stop snooping, freeze result */
#define A2F_PRO_CTRL_ARM_CONTINUE 0x04u /* A2-3689: re-arm a cleanly committed
                                         * window carrying CRC/reducers/total */

/* STATUS (read-only, sticky faults) */
#define A2F_PRO_ST_ARMED    0x01u
#define A2F_PRO_ST_VALID    0x02u /* result is a consistent snapshot */
#define A2F_PRO_ST_READY    0x04u /* ARMED + VALID + queue drained */
#define A2F_PRO_ST_BUSY     0x08u /* observed writes still queued */
#define A2F_PRO_ST_OVERFLOW 0x10u /* a write was dropped (fail-closed) */
#define A2F_PRO_ST_STALE    0x20u /* GEN/window reprogrammed after ARM */
#define A2F_PRO_ST_BADID    0x40u /* IDTAG reprogrammed after ARM */
#define A2F_PRO_ST_ERR      0x80u /* last ARM rejected (see ERRCODE) */

/* ERRCODE */
#define A2F_PRO_ERR_NONE  0u
#define A2F_PRO_ERR_LEN   1u /* zero, > A2F_PRO_MAX_LEN */
#define A2F_PRO_ERR_RANGE 2u /* outside $0200-$BFFF or wraps */
#define A2F_PRO_ERR_MOVED 3u /* armed contract register rewritten without ARM */
#define A2F_PRO_ERR_SEQ   4u /* A2-1911: not the next expected address */
#define A2F_PRO_ERR_OVER  5u /* A2-1911: write after publication done */
#define A2F_PRO_ERR_BANK  6u /* A2-1911: bank unknown or switched */
#define A2F_PRO_ERR_FIFO  7u /* A2-1917: FIFO overflow dropped a write */
#define A2F_PRO_ERR_CONT  8u /* A2-3689: continuation refused (not clean or
                              * bank/id mismatch); fresh ARM required */

/* Bank/ownership identity: 0 is the pinned, exclusively owned main RAM
 * that the ARM contract accepts.  Anything else is another bank the
 * engine cannot verify from a 16-bit address; 0xFF is UNKNOWN and is
 * refused at ARM (or invalidates immediately if observed while armed). */
#define A2F_PRO_BANK_MAIN    0x00u
#define A2F_PRO_BANK_UNKNOWN 0xFFu

/* bus_event flags: bit 0 = write (mirrors A2F_FLAG_WRITE) */
#define A2F_PRO_FLAG_WRITE 0x01u

/* a2f_pro_bus_write() codes */
#define A2F_PRO_EV_ACCEPTED 0u
#define A2F_PRO_EV_IGNORED  1u /* not armed / not valid / not a write */
#define A2F_PRO_EV_RANGE    2u /* outside the armed window (legal, tracked) */
#define A2F_PRO_EV_DROPPED  3u /* queue full: invalidated (fail-closed) */
#define A2F_PRO_EV_FAULT    4u /* A2-1911: sequence/overwrite/bank fault */

/* a2f_pro_query() codes */
#define A2F_PRO_Q_NOTREADY 0u
#define A2F_PRO_Q_READY    1u
#define A2F_PRO_Q_BUSY     2u
#define A2F_PRO_Q_INVALID  3u
#define A2F_PRO_Q_OVERFLOW 4u /* line index saturated: rescan for offsets */
#define A2F_PRO_Q_UNSUPPORTED 5u /* window > A2F_PRO_LINE_MAX_LEN */

/* Indexed register file (0..0x7F, little-endian over consecutive
 * indices so AUTO bursts walk them in order). */
enum {
    A2F_PRO_REG_ID = 0x00,       /* RO 0x50 */
    A2F_PRO_REG_VER = 0x01,      /* RO 0x10 */
    A2F_PRO_REG_CAPS = 0x02,     /* RO */
    A2F_PRO_REG_CTRL = 0x03,     /* W */
    A2F_PRO_REG_STATUS = 0x04,   /* RO */
    A2F_PRO_REG_ERRCODE = 0x05,  /* RO */
    A2F_PRO_REG_BASE_LO = 0x06,  /* W */
    A2F_PRO_REG_BASE_HI = 0x07,  /* W */
    A2F_PRO_REG_LEN_LO = 0x08,   /* W */
    A2F_PRO_REG_LEN_HI = 0x09,   /* W */
    A2F_PRO_REG_GEN = 0x0A,      /* W: live generation tag */
    A2F_PRO_REG_IDTAG = 0x0B,    /* W: live identity tag */
    A2F_PRO_REG_CRC0 = 0x0C,     /* RO 4: final digest, little-endian */
    A2F_PRO_REG_CRC1 = 0x0D,
    A2F_PRO_REG_CRC2 = 0x0E,
    A2F_PRO_REG_CRC3 = 0x0F,
    A2F_PRO_REG_DIRTY0 = 0x10,   /* RO 32: 256 bits, bit b = 64-byte block b */
    A2F_PRO_REG_DIRTY31 = 0x2F,
    A2F_PRO_REG_MOVED0 = 0x30,   /* RO 4: observed writes consumed */
    A2F_PRO_REG_MOVED1 = 0x31,
    A2F_PRO_REG_MOVED2 = 0x32,
    A2F_PRO_REG_MOVED3 = 0x33,
    A2F_PRO_REG_DROPS0 = 0x34,   /* RO 4: dropped writes (saturating) */
    A2F_PRO_REG_DROPS1 = 0x35,
    A2F_PRO_REG_DROPS2 = 0x36,
    A2F_PRO_REG_DROPS3 = 0x37,
    A2F_PRO_REG_RANGE0 = 0x38,   /* RO 4: out-of-window writes seen */
    A2F_PRO_REG_RANGE1 = 0x39,
    A2F_PRO_REG_RANGE2 = 0x3A,
    A2F_PRO_REG_RANGE3 = 0x3B,
    A2F_PRO_REG_SEED0 = 0x3C,    /* RW 4: CRC running state before xor */
    A2F_PRO_REG_SEED1 = 0x3D,
    A2F_PRO_REG_SEED2 = 0x3E,
    A2F_PRO_REG_SEED3 = 0x3F,
    A2F_PRO_REG_GEN_LAT = 0x40,  /* RO: latched generation tag */
    A2F_PRO_REG_ID_LAT = 0x41,   /* RO: latched identity tag */
    A2F_PRO_REG_FIFO = 0x42,     /* RO: queued observed writes */
    A2F_PRO_REG_HITS0 = 0x43,    /* RO 4: in-window writes accepted */
    A2F_PRO_REG_HITS1 = 0x44,
    A2F_PRO_REG_HITS2 = 0x45,
    A2F_PRO_REG_HITS3 = 0x46,
    A2F_PRO_REG_BANK = 0x47,     /* RW: live bank identity (latch at ARM) */
    A2F_PRO_REG_WRITTEN0 = 0x48, /* RO 2: sequential bytes accepted (A2-1911) */
    A2F_PRO_REG_WRITTEN1 = 0x49,
    A2F_PRO_REG_LATCH = 0x4A,    /* RO: committed digest frozen (0/1) */
    A2F_PRO_REG_EPOCH = 0x4B,    /* RO: ARM epoch (A2-1917) */
    /* A2-3586 multi-reducer results: all reset on a successful ARM and
     * updated in the same drain step as CRC32.  Valid only under the
     * same READY contract as CRC (latched, drained, no fault); a
     * conflicting write faults exactly as CRC does and clears VALID. */
    A2F_PRO_REG_SUM0 = 0x4C,     /* RO 4: byte sum (mod 2^32) */
    A2F_PRO_REG_SUM1 = 0x4D,
    A2F_PRO_REG_SUM2 = 0x4E,
    A2F_PRO_REG_SUM3 = 0x4F,
    A2F_PRO_REG_XOR = 0x50,      /* RO: byte XOR */
    A2F_PRO_REG_NL0 = 0x51,      /* RO 4: count of $0A (Unix LF, wc lines) */
    A2F_PRO_REG_NL1 = 0x52,
    A2F_PRO_REG_NL2 = 0x53,
    A2F_PRO_REG_NL3 = 0x54,
    A2F_PRO_REG_ZERO0 = 0x55,    /* RO 4: count of $00 bytes */
    A2F_PRO_REG_ZERO1 = 0x56,
    A2F_PRO_REG_ZERO2 = 0x57,
    A2F_PRO_REG_ZERO3 = 0x58,
    A2F_PRO_REG_HI0 = 0x59,      /* RO 4: count of bytes with bit7 set */
    A2F_PRO_REG_HI1 = 0x5A,
    A2F_PRO_REG_HI2 = 0x5B,
    A2F_PRO_REG_HI3 = 0x5C,
    /* A2-3689 chained multi-window continuation.  TOTAL is the
     * cumulative drained byte count across every window of the current
     * chain (resets on ARM, carries across ARM_CONTINUE, wraps like a
     * uint32_t).  CAPS2 advertises the sticky-seed continuation. */
    A2F_PRO_REG_TOTAL0 = 0x5D,   /* RO 4: cumulative chain bytes */
    A2F_PRO_REG_TOTAL1 = 0x5E,
    A2F_PRO_REG_TOTAL2 = 0x5F,
    A2F_PRO_REG_TOTAL3 = 0x60,
    A2F_PRO_REG_CAPS2 = 0x61,    /* RO: A2F_PRO_CAP2_* bits */
    /* gh#52 speculative newline-offset index.  The stream is contiguous
     * from LINE_FLAGS through LINE_HI1 so one auto-increment burst reads
     * the whole bounded index.  LINE_COUNT/LO/HI read as zero unless the
     * published window is complete, fault-free and supported. */
    A2F_PRO_REG_LINE_CAPS = 0x62, /* RO: A2F_PRO_LINE_CAPS */
    A2F_PRO_REG_LINE_FLAGS = 0x63, /* RO: OVERFLOW|UNSUPPORTED|COMPLETE */
    A2F_PRO_REG_LINE_COUNT = 0x64, /* RO: captured offsets (0..16) */
    A2F_PRO_REG_LINE_LO0 = 0x65,   /* RO 16: offset low bytes */
    A2F_PRO_REG_LINE_LO15 = 0x74,
    A2F_PRO_REG_LINE_HI0 = 0x75,   /* RO: offset bit8 for entries 0..7 */
    A2F_PRO_REG_LINE_HI1 = 0x76    /* RO: offset bit8 for entries 8..15 */
};

/* ------------------------------------------------------------------ */
/* Geometry and the cycle model (1 cycle = 1 PHI2 at 1.023 MHz)        */
/* ------------------------------------------------------------------ */

#define A2F_PRO_MAX_LEN    0x4000u /* 256 dirty bits at 64 bytes each */
#define A2F_PRO_DIRTY_GRAIN 64u
#define A2F_PRO_DIRTY_REGS  32u
#define A2F_PRO_FIFO_DEPTH  16u

/* Fabric-side costs.  These are engineering estimates for the RTL
 * (the reducer's grid is the anchor: 1 cyc/B bus-bound lane stage); the
 * HOST model uses them for accounting only, never for correctness. */
#define A2F_PRO_T_ARM   12u /* ARM start -> snoop live */
#define A2F_PRO_T_DRAIN  1u /* per observed write: CRC byte + dirty bit */
#define A2F_PRO_T_QUERY  1u /* result latch -> readable */

typedef struct {
    const a2f_bus_t *bus;

    uint8_t base_lo;
    uint8_t base_hi;
    uint8_t len_lo;
    uint8_t len_hi;
    uint16_t base;
    uint16_t len;

    uint8_t gen;     /* live generation tag */
    uint8_t idtag;   /* live identity tag */
    uint8_t gen_lat; /* latched at ARM */
    uint8_t id_lat;

    uint8_t status;
    uint8_t errcode;
    uint8_t reg_idx; /* EXT_IDX latch (bit 7 = auto-increment) */

    uint32_t seed;      /* running state the next ARM starts from */
    uint32_t crc_state; /* running state since ARM */
    uint8_t dirty[A2F_PRO_DIRTY_REGS];

    uint16_t fifo_addr[A2F_PRO_FIFO_DEPTH];
    uint8_t fifo_data[A2F_PRO_FIFO_DEPTH];
    uint8_t fifo_head;
    uint8_t fifo_len;

    uint32_t moved;        /* consumed observed writes */
    uint32_t hits;         /* accepted in-window observed writes */
    uint32_t range;        /* out-of-window writes seen while armed */
    uint32_t drops;        /* dropped writes (saturating) */
    uint32_t ignored;      /* events outside any armed window */
    uint32_t query_count;  /* model instrumentation */

    /* A2-1911 sequential publication state */
    uint16_t written;      /* consecutive bytes accepted (base + written) */
    uint8_t  bank;         /* live bank identity (BANK register) */
    uint8_t  bank_lat;     /* bank identity latched at ARM */
    uint8_t  latched;      /* 1 once a complete publication is frozen */
    uint8_t  epoch;        /* successful ARM count (A2-1917) */

    /* A2-3586 multi-reducer accumulators (same drain step as CRC) */
    uint32_t sum;          /* byte sum, mod 2^32 */
    uint8_t  xor8;         /* byte XOR */
    uint32_t nl_count;     /* $0A bytes */
    uint32_t zero_count;   /* $00 bytes */
    uint32_t hi_count;     /* bytes with bit 7 set */

    /* A2-3689 chained multi-window continuation: cumulative bytes
     * across every window of the current chain (0 on ARM, carried by
     * ARM_CONTINUE) */
    uint32_t total;

    /* gh#52 speculative newline-offset index for the current window */
    uint8_t  line_lo[A2F_PRO_LINE_CAP];
    uint16_t line_hi;       /* bit i = offset bit8 for entry i */
    uint8_t  line_count;    /* captured entries, 0..LINE_CAP */
    uint8_t  line_overflow; /* >LINE_CAP newlines: offset query rejected */
    uint8_t  line_unsupported; /* window longer than LINE_MAX_LEN */
    uint8_t  line_complete; /* set only at the clean final latch */
} a2f_proactive_t;

/* Bounded line-index result copied by a2f_pro_query_line_index() on
 * A2F_PRO_Q_READY.  Offsets are byte offsets within the window. */
typedef struct {
    uint8_t  count;
    uint16_t offset[A2F_PRO_LINE_CAP];
} a2f_pro_line_index_t;

/* ------------------------------------------------------------------ */
/* Model API                                                           */
/* ------------------------------------------------------------------ */

/* Reset to power-on defaults: unarmed, seed 0xFFFFFFFF (fresh CRC). */
int a2f_pro_init(a2f_proactive_t *p, const a2f_bus_t *bus);

/* Indexed side-port access (EXT_IDX / EXT_DATA / EXT_STAT), the same
 * shape as a2f_reducer_port_*.  Returns 0 on success, -1 on a bad
 * offset. */
int a2f_pro_port_write(a2f_proactive_t *p, uint8_t ext_off, uint8_t v);
int a2f_pro_port_read(a2f_proactive_t *p, uint8_t ext_off, uint8_t *out);

/* Passive tap: offer one observed bus write to the engine.  Called in
 * addition to the real store; returns an A2F_PRO_EV_* code.  Under the
 * A2-1911 contract only the next expected address (base+written) is
 * accepted; anything else faults closed (A2F_PRO_EV_FAULT). */
int a2f_pro_bus_write(a2f_proactive_t *p, uint16_t addr, uint8_t data,
                      uint8_t flags);

/* Observed bank/ownership change (equivalent to a BANK register write).
 * While armed, any value other than the latched identity (or UNKNOWN)
 * invalidates the result: the engine cannot verify a bank from a 16-bit
 * address.  Returns 0, or -1 on NULL. */
int a2f_pro_bank(a2f_proactive_t *p, uint8_t bank);

/* Fabric cycle: drain one queued write (CRC + dirty update).  Returns
 * 1 when work was done, 0 when idle. */
int a2f_pro_cycle(a2f_proactive_t *p);

/* Busy while observed writes are queued (the harness ticks us then). */
int a2f_pro_busy(const a2f_proactive_t *p);

/* Result query: READY copies the digest and the dirty bytes; BUSY means
 * the queue is still draining; INVALID carries the sticky reason bits
 * in *reason; NOTREADY means the engine was never armed. */
int a2f_pro_query(const a2f_proactive_t *p, uint32_t *crc,
                  uint8_t dirty[A2F_PRO_DIRTY_REGS], uint8_t *reason);

/* gh#52: bounded speculative line-index query.  READY copies the offsets
 * (never more than A2F_PRO_LINE_CAP); any other code copies nothing.
 * OVERFLOW means the count reducer is still exact but offsets must be
 * obtained by a software rescan; UNSUPPORTED means len > 512. */
int a2f_pro_query_line_index(const a2f_proactive_t *p,
                             a2f_pro_line_index_t *out, uint8_t *reason);

/* A2-3586: multi-reducer query under the identical READY contract.
 * Returns A2F_PRO_Q_READY only for a latched, drained, fault-free
 * publication; on READY all out-params (non-NULL) receive the frozen
 * accumulators.  Any other code copies nothing. */
int a2f_pro_query_reducers(const a2f_proactive_t *p, uint32_t *sum,
                           uint8_t *xor8, uint32_t *nl_count,
                           uint32_t *zero_count, uint32_t *hi_count);

/* CRC32 running-state update (IEEE 802.3, reflected; the same core the
 * reducer uses).  Digest = state ^ 0xFFFFFFFF, fresh state 0xFFFFFFFF. */
uint32_t a2f_pro_crc32_update(uint32_t state, uint8_t b);

/* Convenience: one-shot CRC32 of a buffer with an independent
 * byte loop (used by tests and the bench oracle). */
uint32_t a2f_pro_crc32(const uint8_t *buf, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_PROACTIVE_H */
