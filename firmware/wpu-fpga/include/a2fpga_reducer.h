/*
 * a2fpga_reducer.h — A2FPGA Proactive Streaming Reducer with configurable
 * hardware lanes (1/2/4), v1.0. See
 * docs/architecture/a2fpga-streaming-reducer-spec.md.
 *
 * The reducer shares the A2FPGA bulk-I/O window's reserved bytes
 * ($C0CC-$C0CF) as an indexed side-port, but it is *independent of the
 * A2-1652 bulkio/DMA engine* (GitHub #18): this header includes only the
 * engine-free card vocabulary (a2fpga_card.h), and the reducer builds,
 * links and runs without a2fpga_bulkio.h/a2fpga_bulkio.c.  A passive
 * bus-trace card does not need either engine (§8 of the trace doc):
 *
 *   $C0CC EXT_IDX   W: register index, bit 7 = auto-increment (R: 0x52)
 *   $C0CD EXT_DATA  R/W: indexed register access; DATA accesses bump the
 *                   index when auto-increment is set (burst readbacks)
 *   $C0CE EXT_STAT  R: status mirror (BUSY|DONE|ERR|IRQ)
 *   $C0CF reserved
 *
 * It streams a Main/Aux/LC RAM window (or, in snoop mode, bytes offered
 * to the model by a bus-snooping front end) through 1/2/4 lanes that
 * evaluate the selected reduction in parallel:
 *
 *   HIST   byte histogram (16-bit saturating bins, per lane)
 *   SUM32  byte sum, 32-bit lanes + merged total
 *   MINMAX min/max byte with first-occurrence indices
 *   MATCH  masked 1..4-byte pattern/delimiter count (wc -l, grep -c)
 *   CRC32  IEEE 802.3 reflected polynomial (serial; lane 0 only)
 *   FNV1A  FNV-1a 32-bit (serial; lane 0 only)
 *
 * SAFETY: the engine is read-only. It saves RDRAMRD/RD80STORE, forces
 * 80STORE off, sets RAMRD per burst, never touches RAMWRT or the LC
 * switches, and requires the ordinary //e operand window rules exactly
 * like the A2-1652 bulk engine (spec §4).
 */
#ifndef A2FPGA_REDUCER_H
#define A2FPGA_REDUCER_H

#include <stddef.h>
#include <stdint.h>

#include "a2fpga_card.h" /* bus typedef, softswitch addresses, budget plan */

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Side-port at the bulkio window offsets 0x0C..0x0F                   */
/* ------------------------------------------------------------------ */

#define A2F_RDC_EXT_IDX    0x0Cu
#define A2F_RDC_EXT_DATA   0x0Du
#define A2F_RDC_EXT_STAT   0x0Eu
#define A2F_RDC_EXT_RESV   0x0Fu

#define A2F_RDC_ID         0x52u /* read of EXT_IDX */
#define A2F_RDC_VER        0x10u

/* auto-increment flag in EXT_IDX */
#define A2F_RDC_IDX_AUTO   0x80u
#define A2F_RDC_IDX_MASK   0x7Fu

/* CAPS bits */
#define A2F_RDC_CAP_HIST   0x01u
#define A2F_RDC_CAP_SUM32  0x02u
#define A2F_RDC_CAP_MINMAX 0x04u
#define A2F_RDC_CAP_MATCH  0x08u
#define A2F_RDC_CAP_CRC32  0x10u
#define A2F_RDC_CAP_FNV1A  0x20u
#define A2F_RDC_CAP_SEED   0x40u /* 32-bit CRC_SEED register present (A2-1683) */
#define A2F_RDC_CAP_LANES  0x80u /* configurable lanes present */
#define A2F_RDC_CAP_ALL    0xFFu

/* CAPS2 bits (A2F_RDC_REG_CAPS2, A2-1688). */
#define A2F_RDC_CAP2_ADLER32 0x01u /* standalone + lane ADLER-32 */
#define A2F_RDC_CAP2_XOR32   0x02u /* byte-XOR 32-bit lane */
#define A2F_RDC_CAP2_DUAL    0x04u /* concurrent two-lane streaming */
#define A2F_RDC_CAP2_ALL     0x07u

/* Ops (R_OP). */
enum {
    A2F_RDC_OP_HIST = 0,
    A2F_RDC_OP_SUM32,
    A2F_RDC_OP_MINMAX,
    A2F_RDC_OP_MATCH,
    A2F_RDC_OP_CRC32,
    A2F_RDC_OP_FNV1A,
    A2F_RDC_OP_ADLER32, /* A2-1688: standalone seeded Adler-32 */
    A2F_RDC_OP_LANES,   /* A2-1688: run the LANECFG lane pair in one pass */
    A2F_RDC_OP__MAX
};

/* Per-lane streaming modes (LANECFG nibbles, A2-1688).  Each lane keeps a
 * 32-bit state: CRC32 = pre-final-xor running state, ADLER32 = A | B<<16,
 * XOR32 = byte xor accumulated into 32 bits, FNV1A32 = the FNV-1a word. */
enum {
    A2F_RDC_LANE_OFF = 0,
    A2F_RDC_LANE_CRC32,
    A2F_RDC_LANE_ADLER32,
    A2F_RDC_LANE_XOR32,
    A2F_RDC_LANE_FNV1A32
};

/* LANECFG = lane 0 mode in bits 0..3, lane 1 mode in bits 4..7. */
#define A2F_RDC_LANECFG(l0, l1) \
    ((uint8_t)(((uint8_t)(l0) & 0x0Fu) | (uint8_t)(((uint8_t)(l1) & 0x0Fu) << 4)))
#define A2F_RDC_LANECFG0(cfg) ((uint8_t)((cfg) & 0x0Fu))
#define A2F_RDC_LANECFG1(cfg) ((uint8_t)(((cfg) >> 4) & 0x0Fu))

/* CTRL bits. */
#define A2F_RDC_CTRL_START  0x01u
#define A2F_RDC_CTRL_ABORT  0x02u
#define A2F_RDC_CTRL_IRQ_EN 0x04u
#define A2F_RDC_CTRL_LC_EN  0x08u
#define A2F_RDC_CTRL_SRC_AUX 0x10u

/* STATUS bits. */
#define A2F_RDC_ST_BUSY    0x01u
#define A2F_RDC_ST_DONE    0x02u
#define A2F_RDC_ST_ERR     0x04u
#define A2F_RDC_ST_CLAMP   0x08u
#define A2F_RDC_ST_IRQ     0x20u
#define A2F_RDC_ST_ABORTED 0x40u

/* ERRCODE. */
#define A2F_RDC_ERR_NONE  0u
#define A2F_RDC_ERR_OP    1u
#define A2F_RDC_ERR_LEN   2u
#define A2F_RDC_ERR_RANGE 3u
#define A2F_RDC_ERR_LC    4u
#define A2F_RDC_ERR_LANES 5u
#define A2F_RDC_ERR_GEOM  6u

/* LANES register encoding: 0 = 1 lane, 1 = 2, 2 = 4. */
#define A2F_RDC_LANES_1 0u
#define A2F_RDC_LANES_2 1u
#define A2F_RDC_LANES_4 2u

/* Indexed register file (0..0x7F). Multi-byte values are little-endian
 * over consecutive indices so AUTO bursts read them in order. */
enum {
    A2F_RDC_REG_ID = 0x00,       /* RO 0x52 */
    A2F_RDC_REG_VER = 0x01,      /* RO 0x10 */
    A2F_RDC_REG_CAPS = 0x02,     /* RO */
    A2F_RDC_REG_CTRL = 0x03,     /* W */
    A2F_RDC_REG_STATUS = 0x04,   /* RO */
    A2F_RDC_REG_ERRCODE = 0x05,  /* RO */
    A2F_RDC_REG_OP = 0x06,       /* W */
    A2F_RDC_REG_LANES = 0x07,    /* W */
    A2F_RDC_REG_SRC_LO = 0x08,   /* W */
    A2F_RDC_REG_SRC_HI = 0x09,   /* W */
    A2F_RDC_REG_LEN_LO = 0x0A,   /* W */
    A2F_RDC_REG_LEN_HI = 0x0B,   /* W */
    A2F_RDC_REG_PATLEN = 0x0C,   /* W 1..4 */
    A2F_RDC_REG_PAT0 = 0x0D,     /* W */
    A2F_RDC_REG_PAT1 = 0x0E,
    A2F_RDC_REG_PAT2 = 0x0F,
    A2F_RDC_REG_PAT3 = 0x10,
    A2F_RDC_REG_MASK0 = 0x11,    /* W: 0xFF exact, 0x00 wildcard */
    A2F_RDC_REG_MASK1 = 0x12,
    A2F_RDC_REG_MASK2 = 0x13,
    A2F_RDC_REG_MASK3 = 0x14,
    A2F_RDC_REG_LANE_SEL = 0x15, /* W */
    A2F_RDC_REG_MOVED_LO = 0x16, /* RO */
    A2F_RDC_REG_MOVED_HI = 0x17, /* RO */
    A2F_RDC_REG_HIST_IDX = 0x18, /* W: bin 0..255 for the selected lane */
    A2F_RDC_REG_HIST_LO = 0x19,  /* RO */
    A2F_RDC_REG_HIST_HI = 0x1A,  /* RO */
    A2F_RDC_REG_LANE_SUM = 0x1B, /* RO 4 bytes */
    A2F_RDC_REG_LANE_MIN = 0x1F, /* RO */
    A2F_RDC_REG_LANE_MAX = 0x20, /* RO */
    A2F_RDC_REG_LANE_MINIDX = 0x21, /* RO 4 */
    A2F_RDC_REG_LANE_MAXIDX = 0x25, /* RO 4 */
    A2F_RDC_REG_LANE_MATCH = 0x29,  /* RO 4 */
    A2F_RDC_REG_LANE_HASH = 0x2D,   /* RO 4 (lane 0) */
    A2F_RDC_REG_TOTAL_SUM = 0x31,   /* RO 4 */
    A2F_RDC_REG_TOTAL_MIN = 0x35,   /* RO */
    A2F_RDC_REG_TOTAL_MAX = 0x36,   /* RO */
    A2F_RDC_REG_TOTAL_MINIDX = 0x37,/* RO 4 */
    A2F_RDC_REG_TOTAL_MAXIDX = 0x3B,/* RO 4 */
    A2F_RDC_REG_TOTAL_MATCH = 0x3F, /* RO 4 */
    A2F_RDC_REG_IRQ_ACK = 0x43,     /* W: write 1 clears STATUS.IRQ */
    A2F_RDC_REG_CRC_SEED = 0x44,    /* W/R 4 bytes: lane-0 running state */
    A2F_RDC_REG_CRC_SEED_3 = 0x47,  /* 0x44..0x47, little-endian */
    A2F_RDC_REG_LANECFG = 0x48,     /* W: lane 0/1 streaming modes (A2-1688) */
    A2F_RDC_REG_CAPS2 = 0x49,       /* RO: ADLER32/XOR32/DUAL (A2-1688) */
    A2F_RDC_REG_LANE1_SEED = 0x4A,  /* W/R 4 bytes: lane-1 seed */
    A2F_RDC_REG_LANE1_SEED_3 = 0x4D,
    A2F_RDC_REG_LANE1_HASH = 0x4E,  /* RO 4 bytes: lane-1 result */
    A2F_RDC_REG_LANE1_HASH_3 = 0x51
};

/* ------------------------------------------------------------------ */
/* Timing grid (cycles, 1.023 MHz PHI2)                                */
/* ------------------------------------------------------------------ */

#define A2F_RDC_T_CMD            12u /* START -> first stream action */
#define A2F_RDC_T_DONE            6u
#define A2F_RDC_T_BURST           4u /* per granted 64-byte burst */
#define A2F_RDC_T_READ            1u
#define A2F_RDC_T_SWITCH          1u
#define A2F_RDC_T_STATUS_SAVE     2u /* RDRAMRD + RD80STORE */
#define A2F_RDC_T_STATUS_RESTORE  2u
#define A2F_RDC_BURST_BYTES      64u

/* Lane work per byte (the pipeline stage behind the stream FIFO). */
#define A2F_RDC_LANE_COST_HIST    3u /* saturating BRAM read-modify-write */
#define A2F_RDC_LANE_COST_SUM     1u
#define A2F_RDC_LANE_COST_MINMAX  2u /* compare + index update */
#define A2F_RDC_LANE_COST_MATCH   2u /* window/mask compare + count */
#define A2F_RDC_LANE_COST_HASH    1u
#define A2F_RDC_LANE_COST_ADLER   2u /* add + two modulo reductions (A2-1688) */

/* ------------------------------------------------------------------ */
/* Model                                                               */
/* ------------------------------------------------------------------ */

#define A2F_RDC_MAX_LANES 4u

typedef struct {
    /* latched descriptor */
    uint8_t  ctrl;
    uint8_t  op;
    uint8_t  lanes_cfg;   /* 0/1/2 encoding */
    uint16_t src;
    uint16_t len;
    uint8_t  patlen;
    uint8_t  pat[4];
    uint8_t  mask[4];
    uint8_t  lane_sel;
    uint8_t  hist_idx;
    /* A2-1683: CRC-32 running state (pre-final-xor).  Reset/start default
     * 0xFFFFFFFF = a fresh digest; a caller streams windows by writing the
     * previous window's LANE_HASH ^ 0xFFFFFFFF before each START. */
    uint32_t crc_seed;
    /* A2-1688: configurable two-lane streaming. */
    uint8_t  lane_cfg;    /* A2F_RDC_LANECFG(lane0, lane1) */
    uint32_t lane1_seed;  /* lane 1 seed/state input */
    uint32_t lane1_hash;  /* lane 1 result */
    /* indexed port state */
    uint8_t  ext_idx;
    uint8_t  ext_auto;
    /* visible state */
    uint8_t  status;
    uint8_t  errcode;
    uint16_t moved;
    uint32_t cycles;
    uint32_t last_cycles;
    uint32_t planned_cycles;
    /* stream/space */
    uint8_t  src_space;   /* 0 main, 1 aux, 2 LC1, 3 LC2 */
    uint16_t eff;
    /* engine internals */
    const a2f_bus_t *bus;
    uint8_t  st;
    uint16_t pre;
    uint16_t burst_left;
    uint16_t done_left;
    uint8_t  save_idx;
    uint8_t  aborted;
    uint8_t  cur_ramrd;
    uint8_t  saved_ramrd;
    uint8_t  saved_store80;
    uint8_t  saved_lcbnk2;
    uint32_t pos;         /* next stream byte index */
    uint16_t burst_reads;
    uint16_t burst_idle;
    uint8_t  window[4];   /* rolling pattern window (newest last) */
    uint8_t  window_len;
    /* per-lane results */
    uint16_t hist[A2F_RDC_MAX_LANES][256];
    uint32_t sum[A2F_RDC_MAX_LANES];
    uint8_t  min_b[A2F_RDC_MAX_LANES];
    uint8_t  max_b[A2F_RDC_MAX_LANES];
    uint32_t min_idx[A2F_RDC_MAX_LANES];
    uint32_t max_idx[A2F_RDC_MAX_LANES];
    uint32_t match[A2F_RDC_MAX_LANES];
    uint32_t hash[A2F_RDC_MAX_LANES];
    uint8_t  min_seen[A2F_RDC_MAX_LANES];
    uint8_t  max_seen[A2F_RDC_MAX_LANES];
    /* merged totals (computed at DONE) */
    uint32_t total_sum;
    uint8_t  total_min;
    uint8_t  total_max;
    uint32_t total_minidx;
    uint32_t total_maxidx;
    uint32_t total_match;
    /* last served byte for a HIST readback (0 = LO, 1 = HI) */
    uint8_t  hist_phase;
} a2f_reducer_t;

/* Engine phases (telemetry; distinct from the STATUS bits above). */
enum {
    A2F_RDC_PH_IDLE = 0,
    A2F_RDC_PH_PRE,
    A2F_RDC_PH_SAVE,
    A2F_RDC_PH_CLEAR80,
    A2F_RDC_PH_SWITCH,
    A2F_RDC_PH_BURST,
    A2F_RDC_PH_READ,
    A2F_RDC_PH_IDLE_LANE,
    A2F_RDC_PH_RESTORE,
    A2F_RDC_PH_DONE
};

int a2f_reducer_init(a2f_reducer_t *r, const a2f_bus_t *bus);

/* Side-port access (`ext_off` = A2F_RDC_EXT_*). Returns 0 on success. */
int a2f_reducer_port_write(a2f_reducer_t *r, uint8_t ext_off, uint8_t v);
int a2f_reducer_port_read(a2f_reducer_t *r, uint8_t ext_off,
                          uint8_t *out);

/* One engine cycle / run to completion / BUSY test. */
int a2f_reducer_cycle(a2f_reducer_t *r);
uint32_t a2f_reducer_run(a2f_reducer_t *r);
int a2f_reducer_busy(const a2f_reducer_t *r);
uint32_t a2f_reducer_predict(const a2f_reducer_t *r);

/* Active lanes for the latched config and op (hash ops are serial). */
uint8_t a2f_reducer_active_lanes(const a2f_reducer_t *r);

/* Number of cycles a byte costs with `lanes` lanes for `op`. */
uint8_t a2f_reducer_lane_cost(uint8_t op);
uint32_t a2f_reducer_byte_cycles(uint8_t op, uint8_t lanes);

/* Discovery/fallback: the same policy as the bulk engine. */
int a2f_reducer_enabled(int present, int no_offload);

/* ------------------------------------------------------------------ */
/* Fabric budget (extends a2f_budget_plan_check)                       */
/* ------------------------------------------------------------------ */

#define A2F_BUDGET_REDUCER_BASE_LUT 900u
#define A2F_BUDGET_REDUCER_LANE_LUT 550u
#define A2F_BUDGET_REDUCER_BASE_FF  300u
#define A2F_BUDGET_REDUCER_LANE_FF   64u

/* LUT/FF cost of a reducer configured for `lanes` (1, 2 or 4). */
uint32_t a2f_reducer_lut_for_lanes(unsigned lanes);
uint32_t a2f_reducer_ff_for_lanes(unsigned lanes);

/* Fill a plan with the reducer at `lanes` and check it; convenience for
 * the budget matrix in the unit tests and the spec table. */
int a2f_reducer_budget_check(uint32_t fabric_lut, uint32_t video_lut,
                             uint32_t mb_lut, uint32_t bulkio_lanes,
                             unsigned reducer_lanes);

/* ------------------------------------------------------------------ */
/* Software oracles (65C02 fallback semantics)                         */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t sum;
    uint8_t  min;
    uint8_t  max;
    uint32_t min_idx;
    uint32_t max_idx;
    uint32_t match;
    uint32_t crc;
    uint32_t fnv;
    uint32_t adler;  /* A2-1688: A | B<<16 */
    uint32_t lane1;  /* A2-1688: second lane result (LANES op) */
    uint16_t hist[256];
} a2f_reducer_result_t;

/* Whole-stream oracle: computes the merged result the engine must
 * produce. `lanes` only matters for per-lane oracles; lanes = 1.
 * mask[k] == 0xFF matches exactly, 0x00 is a wildcard, other values are
 * bit masks: (b & mask) == (pat & mask). */
void a2f_reducer_sw_run(uint8_t op, const uint8_t *buf, uint16_t len,
                        const uint8_t pat[4], const uint8_t mask[4],
                        uint8_t patlen, a2f_reducer_result_t *out);

/* One lane's view of the interleaved stream (positions p == lane mod
 * lanes). Histogram bins are only meaningful for op HIST. */
void a2f_reducer_sw_lane_run(uint8_t op, const uint8_t *buf, uint16_t len,
                             uint8_t lane, uint8_t lanes,
                             const uint8_t pat[4], const uint8_t mask[4],
                             uint8_t patlen, a2f_reducer_result_t *out);

/* A2-1688: the two configurable streaming lanes over a whole buffer.
 * seed0/seed1 are the pre-xor CRC32 seeds or the A|B<<16 Adler states;
 * the two results (lane 0 CRC32 is post-xor). */
void a2f_reducer_sw_lanes_run(uint8_t lane_cfg, const uint8_t *buf,
                              uint16_t len, uint32_t seed0, uint32_t seed1,
                              uint32_t *out0, uint32_t *out1);

/* Per-byte engine cost of a LANECFG pair (the slower of the two modes). */
uint32_t a2f_reducer_lanecfg_byte_cycles(uint8_t lane_cfg, uint8_t lanes);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_REDUCER_H */
