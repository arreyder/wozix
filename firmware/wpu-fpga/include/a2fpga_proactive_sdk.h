/*
 * a2fpga_proactive_sdk.h -- portable 65C02/host client for the A2FPGA
 * proactive bus-observed accelerator (GitHub #19 Phase 2, A2-1868).
 *
 * Same contract and transport style as a2fpga_sdk.h: C99/65C02-portable,
 * no allocation, and every card access goes through a caller-supplied
 * a2f_sdk_io_t byte transport.  On a maux guest the transport pokes the
 * slot-4 window; on the host it wraps the executable model; the unit
 * suite drives both paths, and the fail-closed wrapper
 *
 *   a2fpga_proactive_snapshot()
 *
 * returns a hardware result when the engine is present and READY, and
 * silently recomputes it in software (with a conservative full-range
 * dirty bitmap) when the card is absent, BUSY, INVALID (stale
 * generation, identity mismatch, FIFO overflow) or an ARM is refused --
 * so callers always get a correct answer and learn which path ran via
 * the `via_hw` out-parameter.
 *
 * A2-3689 chained multi-window continuation.  For the real Wozix file
 * read pattern (the 65C02 fills the same 512-byte buffer once per disk
 * block), a cleanly committed window can be followed by
 * a2fpga_proactive_arm_continue(): the card re-arms [base, base+len-1]
 * from offset 0 carrying the running CRC32 / multi-reducer state and the
 * 32-bit cumulative byte count (TOTAL0..3, a2f_pro_sdk_total()), while
 * per-window state (dirty bitmap, WRITTEN/MOVED) restarts.  Continuation
 * is strictly fail-closed: it succeeds only after a complete, fault-free
 * committed window with matching BANK/IDTAG; otherwise the card clears
 * VALID/LATCH and returns an error.  Because a multi-block cumulative
 * digest cannot be reconstructed from the final block alone, the
 * snapshot wrapper returns A2F_PRO_SDK_INVALID (with via_hw=0) on any
 * hardware failure after a continuation was requested -- callers must
 * recompute in software from their source or start a fresh ARM chain.
 *
 * A2-1911 sequential publication contract.  The hardware path is only
 * taken when the card reports a COMMITTED sequential publication:
 * STATUS.READY, WRITTEN == len, LATCH == 1, no BUSY, and the STATUS /
 * GEN_LAT / WRITTEN / MOVED / EPOCH registers are unchanged across the
 * multi-byte CRC+dirty readback (any mutation, re-arm or bank switch
 * interleaving the burst invalidates; EPOCH increments on every ARM, so
 * a raw re-arm that reuses GEN/WRITTEN/MOVED is still caught).  A
 * partial/duplicate/reordered/
 * post-commit-mutated stream, a bank identity change, or a buffer
 * length that does not match the ARM falls back to the software CRC,
 * which honors the seed latched at ARM (a mismatched seed can therefore
 * never produce a wrong digest).
 *
 * A2-3771 transport path.  The default build routes every side-port byte
 * through the caller-supplied a2f_sdk_io_t callbacks, which is required
 * for host harnesses and custom transports.  Firmware/maux images that
 * know the card is memory/I/O mapped at A2F_CARD_WINDOW_BASE may compile
 * this translation unit with -DA2FPGA_SDK_DIRECT_MMIO: side-port reads
 * and writes then become volatile absolute loads/stores (with the base
 * overridable via A2FPGA_SDK_DIRECT_BASE for tests) so continuation does
 * not pay two indirect calls per register byte.  The public contract and
 * fail-closed checks are identical in both modes.  a2fpga_proactive_abort()
 * gives an ownership/bank hook a fail-closed way to disarm the card and
 * prevent a later snapshot from reporting a stale chain.
 */
#ifndef A2FPGA_PROACTIVE_SDK_H
#define A2FPGA_PROACTIVE_SDK_H

#include <stdint.h>

#include "a2fpga_sdk.h" /* a2f_sdk_io_t transport */

#ifdef __cplusplus
extern "C" {
#endif

/* Result codes */
#define A2F_PRO_SDK_OK        0
#define A2F_PRO_SDK_ABSENT   (-1) /* card/engine not present */
#define A2F_PRO_SDK_NOTREADY (-2) /* unarmed or still draining */
#define A2F_PRO_SDK_INVALID  (-3) /* fail-closed: stale/id/overflow/err */
#define A2F_PRO_SDK_RANGE    (-4) /* ARM arguments outside the contract */
#define A2F_PRO_SDK_IO       (-5) /* transport answered nonsense */
#define A2F_PRO_SDK_LINE_OVERFLOW    (-6) /* >16 newlines: offsets fallback */
#define A2F_PRO_SDK_LINE_UNSUPPORTED (-7) /* window >512 B: offsets fallback */

#define A2F_PRO_SDK_DIRTY_REGS 32u
#define A2F_PRO_SDK_MAX_LEN    0x4000u
#define A2F_PRO_SDK_LINE_CAP 16u
#define A2F_PRO_SDK_LINE_MAX_LEN 512u
#define A2F_PRO_SDK_LINE_F_OVERFLOW    0x01u
#define A2F_PRO_SDK_LINE_F_UNSUPPORTED 0x02u
#define A2F_PRO_SDK_LINE_CAPS 0x41u

typedef struct {
    uint8_t  count; /* valid offsets (0..16) on OK */
    uint8_t  flags; /* A2F_PRO_SDK_LINE_F_* on fallback */
    uint16_t offset[A2F_PRO_SDK_LINE_CAP];
} a2f_pro_sdk_line_index_t;

typedef struct {
    const a2f_sdk_io_t *io;
    uint8_t  present; /* EXT_IDX answered A2F_PRO_SDK_ID */
    uint8_t  gen;     /* generation tag, bumped on each ARM */
    uint8_t  id;      /* identity tag (caller may set before ARM) */
    uint8_t  bank;    /* bank/ownership identity declared to the card */
    uint32_t seed;    /* CRC running seed for the NEXT ARM (A2-1911) */
    uint32_t seed_lat;/* seed latched at ARM (software fallback uses it) */
    uint16_t base;    /* window of the last ARM / continuation */
    uint16_t len;
    uint32_t total;   /* last cumulative chain byte count read (A2-3689) */
    uint8_t  chain;   /* 1 once a continuation was requested in this chain */
    uint8_t  chain_windows; /* successfully armed windows in this chain */
} a2f_pro_sdk_t;

#define A2F_PRO_SDK_ID 0x50u

/* The SDK implements the A2-1911 sequential publication contract. */
#define A2F_PRO_SDK_CONTRACT_V2 1

/* Probe EXT_IDX; always returns 0 (present may be 0). -1 on NULL.
 * Honors WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 exactly (A2-1645
 * semantics, same values as a2f_sdk_init): present is forced to 0 and
 * every entry point takes the fail-closed software path. */
int a2f_pro_sdk_probe(a2f_pro_sdk_t *s, const a2f_sdk_io_t *io);

/* Scenario entry points (the assignment names): arm a window with a
 * fresh generation tag; query the streamed CRC32 and dirty bitmap. */
int a2fpga_proactive_arm(a2f_pro_sdk_t *s, uint16_t base, uint16_t len);
/* A2-3689: continue the chain from the previous cleanly committed window.
 * Programs the next [base, base+len-1] window (same or different buffer),
 * bumps the generation tag, latches it and re-arms offset 0 with carried
 * CRC/reducer/total state and EPOCH++.  Fail-closed: returns
 * A2F_PRO_SDK_INVALID (card VALID/LATCH cleared) after any fault,
 * incomplete window, bank/identity mismatch or idle/uncommitted state;
 * A2F_PRO_SDK_IO/ABSENT/RANGE as usual. */
int a2fpga_proactive_arm_continue(a2f_pro_sdk_t *s, uint16_t base,
                                  uint16_t len);
int a2fpga_proactive_query(a2f_pro_sdk_t *s, uint32_t *crc,
                           uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS]);

/* A2-3786 production wc -l + CRC-32 retrieval.  Reads CRC0..3, NL0..3
 * (raw $0A line count) and TOTAL0..3 in one guarded sequence: the
 * STATUS + GEN_LAT/ID_LAT/FIFO/HITS/BANK/WRITTEN/LATCH/EPOCH burst and
 * MOVED0..3 are checked before and after the readback, and any
 * interleaved write, re-arm, identity/generation change, bank switch,
 * overflow or fault clears every output and returns INVALID.  `dirty`
 * is optional (NULL skips the dirty bitmap burst); `crc`, `lines` and
 * `total` are required and are zeroed on every failure.  On success
 * s->total is updated to the verified chain byte count. */
int a2fpga_proactive_query_wc_crc(a2f_pro_sdk_t *s, uint32_t *crc,
                                  uint32_t *lines, uint32_t *total,
                                  uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS]);

/* A2-3689: read the card's 32-bit cumulative byte count (TOTAL0..3)
 * across the current chain.  Returns A2F_PRO_SDK_ABSENT without a card. */
int a2f_pro_sdk_total(a2f_pro_sdk_t *s, uint32_t *total);

/* gh#52: read the bounded speculative newline-offset index for the
 * current committed window.  Guarded before/after the auto-increment
 * burst (STATUS + GEN_LAT..EPOCH): any stale/fault/re-arm interleaving
 * clears out and returns A2F_PRO_SDK_INVALID.  On A2F_PRO_SDK_OK out
 * has count offsets; on OVERFLOW/UNSUPPORTED out is cleared and
 * flags identifies the reason so the caller rescans in software.
 * Partial windows return NOTREADY; the card stays armed either way. */
int a2f_pro_sdk_line_index(a2f_pro_sdk_t *s, a2f_pro_sdk_line_index_t *out);

/* gh#52 comparison path: read the existing 4-byte NL reducer with the
 * same guarded snapshot contract.  Returns ABSENT without a card. */
int a2f_pro_sdk_newline_count(a2f_pro_sdk_t *s, uint32_t *nl);

/* Set the CRC running seed (pre-final-xor state) for the next ARM. */
int a2f_pro_sdk_set_seed(a2f_pro_sdk_t *s, uint32_t seed);

/* Declare the bank/ownership identity the card is watching (A2-1911).
 * The engine never infers a bank from a 16-bit address; the declared
 * value is latched at ARM and any **signalled** change while armed
 * invalidates.  A softswitch bank change that is not signalled here (or
 * wired to the BANK register on real hardware) is invisible to the
 * engine -- unsupported discipline.  The default is A2F_PRO_BANK_MAIN
 * (pinned main RAM); A2F_PRO_BANK_UNKNOWN is refused.  Returns
 * A2F_PRO_SDK_ABSENT without a card. */
int a2fpga_proactive_bank(a2f_pro_sdk_t *s, uint8_t bank);

/* A2-3771 fail-closed abort: selects the proactive page, writes
 * CTRL.DISARM, and marks the current chain incomplete so that a later
 * a2fpga_proactive_snapshot() can never report a stale/detached window
 * as a hardware or single-block software result.  Returns
 * A2F_PRO_SDK_ABSENT without a card. */
int a2fpga_proactive_abort(a2f_pro_sdk_t *s);

/* A2-1889: the streaming counters the card exposes (write counts since
 * ARM).  `moved` is the drained/observed count (the RTL tape's `adv`),
 * `hits` the in-window writes, `range` the out-of-window writes, `drops`
 * the overflow losses (0 = healthy) and `fifo` the queued writes at read
 * time.  RTL-sim-only metrics (stall cycles, peak occupancy) are not part
 * of the register map.  Returns A2F_PRO_SDK_ABSENT without a card. */
typedef struct {
    uint32_t moved;
    uint32_t hits;
    uint32_t range;
    uint32_t drops;
    uint8_t  fifo;
    uint8_t  status;
} a2f_pro_sdk_counters_t;

int a2f_pro_sdk_counters(a2f_pro_sdk_t *s, a2f_pro_sdk_counters_t *out);

/* Fail-closed wrapper: the caller has published `buf` (len bytes into
 * the armed window) through normal stores.  Queries the card; on any
 * non-OK result recomputes the CRC32 in software over `buf` and fills a
 * conservative full-range dirty bitmap.  Returns A2F_PRO_SDK_OK and
 * sets *via_hw to 1 (hardware) or 0 (software fallback). */
int a2fpga_proactive_snapshot(a2f_pro_sdk_t *s, const uint8_t *buf,
                              uint16_t len, uint32_t *crc,
                              uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                              uint8_t *via_hw);

/* Software primitives (also the fallback paths).  The seeded variant
 * runs `seed` (the pre-final-xor running state) through the buffer and
 * returns the digest, so a fallback can never observe a wrong CRC. */
uint32_t a2f_pro_sdk_sw_crc32(const uint8_t *buf, uint16_t len);
uint32_t a2f_pro_sdk_sw_crc32_seed(const uint8_t *buf, uint16_t len,
                                   uint32_t seed);
/* A2-3786 streaming software primitives used by the fail-closed FS
 * fallback: `state` is the pre-final-xor running value (start 0xFFFFFFFF);
 * sw_wc_l counts raw $0A bytes. */
uint32_t a2f_pro_sdk_sw_crc32_update(uint32_t state, const uint8_t *buf,
                                     uint16_t len);
uint32_t a2f_pro_sdk_sw_wc_l(const uint8_t *buf, uint16_t len);
void a2f_pro_sdk_sw_dirty(uint16_t len,
                          uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS]);

/* Bit test helper for the returned bitmap (`block` is the 64-byte index) */
int a2f_pro_sdk_dirty_test(const uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                           uint16_t block);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_PROACTIVE_SDK_H */
