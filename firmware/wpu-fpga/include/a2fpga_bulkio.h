/*
 * a2fpga_bulkio.h — A2FPGA slot-4 bulk-I/O / DMA engine model (v1.0).
 *
 * Clean-room, deterministic host model of the A2FPGA bulk copy/fill and
 * 80-column text-page scroll engine. The card answers the *logical* slot-4
 * I/O window ($C0C0-$C0CF) from its physical connector-7 position, exactly
 * like its virtual Mockingboard answers slot-4 `$C4xx` (see
 * docs/hardware/maux-deployment.md §3).
 *
 * The model is the executable half of docs/architecture/a2fpga-bulkio-spec.md:
 * register semantics, the byte-level transfer plan, the //e softswitch
 * choreography (RDRAMRD/RDRAMWRT/RD80STORE save -> set -> restore), the
 * overlap and clamping policy, and the arbitration cycle accounting
 * (grid below) all live here, and every constant is a named engineering
 * number the RTL must meet.
 *
 * SAFETY CONTRACT (see the spec for the full rule list):
 *   - operands live in Main/Aux RAM ($0200-$BFFF) or the LC RAM
 *     ($D000-$DFFF, bank declared, write-enable proven by the caller);
 *   - the engine never touches $C000-$C0FF, never switches the LC bank,
 *     and forces 80STORE off while it runs;
 *   - while BUSY the waiting CPU must execute from $D000-$FFFF (LC/ROM),
 *     because RAMRD/RAMWRT/80STORE are engine-owned during the command;
 *   - a burst is bounded (A2F_BULKIO_BURST_BYTES), so IRQ deferral is
 *     bounded by one burst.
 *
 * Cycle grid (one "cycle" = one PHI2 bus cycle at 1.023 MHz):
 *   START write        A2F_BULKIO_T_CMD
 *   status save        A2F_BULKIO_T_STATUS_SAVE  (3 status reads)
 *   80STORE off        1
 *   per byte           T_READ (+ T_WRITE) or T_FILL
 *   per switch change  A2F_BULKIO_T_SWITCH
 *   per 64-byte burst  A2F_BULKIO_T_BURST
 *   status restore     1 (80STORE) + 2 (RAMRD/RAMWRT, only if changed)
 *   DONE visible       A2F_BULKIO_T_DONE
 * This is the "2-4 cyc/B + setup" plan target made exact: a copy costs
 * T_READ + T_WRITE = 2 cycles/byte plus one burst overhead per 64 bytes.
 */
#ifndef A2FPGA_BULKIO_H
#define A2FPGA_BULKIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Window and identity                                                 */
/* ------------------------------------------------------------------ */

#define A2F_BULKIO_BASE     0xC0C0u /* logical slot 4 I/O window */
#define A2F_BULKIO_REGS     16u
#define A2F_BULKIO_ID       0xB1u   /* read of $C0C1: "bulk-I/O" signature */
#define A2F_BULKIO_VER      0x10u   /* v1.0: major<<4 | minor */
#define A2F_BULKIO_CAP_ALL  0x7Fu

/* CAPS bits ($C0C3 read). */
#define A2F_BULKIO_CAP_COPY   0x01u /* copy (memmove-class) */
#define A2F_BULKIO_CAP_FILL   0x02u /* fill (memset-class) */
#define A2F_BULKIO_CAP_SCROLL 0x04u /* 80-column text-page scroll */
#define A2F_BULKIO_CAP_AUX    0x08u /* Main+Aux operands */
#define A2F_BULKIO_CAP_LC     0x10u /* LC RAM operands ($D000-$DFFF) */
#define A2F_BULKIO_CAP_IRQ    0x20u /* completion IRQ */
#define A2F_BULKIO_CAP_OVL    0x40u /* overlap-safe (memmove) direction */

/* Register offsets from A2F_BULKIO_BASE. Write / read meanings differ. */
enum {
    A2F_BULK_REG_CTRL     = 0x0, /* W: control; R: STATUS */
    A2F_BULK_REG_SRC_LO   = 0x1, /* W; R: ID */
    A2F_BULK_REG_SRC_HI   = 0x2, /* W; R: VER */
    A2F_BULK_REG_DST_LO   = 0x3, /* W; R: CAPS */
    A2F_BULK_REG_DST_HI   = 0x4, /* W; R: MOVED_LO */
    A2F_BULK_REG_LEN_LO   = 0x5, /* W; R: MOVED_HI */
    A2F_BULK_REG_LEN_HI   = 0x6, /* W; R: ERRCODE */
    A2F_BULK_REG_PAT      = 0x7, /* W; R: 0 */
    A2F_BULK_REG_MODE     = 0x8, /* W; R: latched MODE */
    A2F_BULK_REG_ROW      = 0x9, /* W: scroll rows-1; R: latched */
    A2F_BULK_REG_STRIDE   = 0xA, /* W: scroll row bytes; R: latched */
    A2F_BULK_REG_IRQ_ACK  = 0xB, /* W: 1 = ack IRQ; R: IRQ state */
    A2F_BULK_REG_RESV0    = 0xC,
    A2F_BULK_REG_RESV1    = 0xD,
    A2F_BULK_REG_RESV2    = 0xE,
    A2F_BULK_REG_RESV3    = 0xF
};

/* CTRL bits (write). */
#define A2F_BULK_CTRL_START   0x01u
#define A2F_BULK_CTRL_ABORT   0x02u
#define A2F_BULK_CTRL_IRQ_EN  0x04u /* raise IRQ at DONE/ERR */
#define A2F_BULK_CTRL_LC_EN   0x08u /* caller proves LC RAM writable */
#define A2F_BULK_CTRL_OVL_SAFE 0x10u /* allow overlapping ranges (memmove) */
#define A2F_BULK_CTRL_RSVD    0xE0u

/* STATUS bits (read of $C0C0). */
#define A2F_BULK_ST_BUSY    0x01u
#define A2F_BULK_ST_DONE    0x02u
#define A2F_BULK_ST_ERR     0x04u
#define A2F_BULK_ST_CLAMP   0x08u /* request was clamped to a space end */
#define A2F_BULK_ST_OVL     0x10u /* overlapping range refused */
#define A2F_BULK_ST_IRQ     0x20u /* IRQ pending (ack at $C0CB) */
#define A2F_BULK_ST_ABORTED 0x40u
#define A2F_BULK_ST_RSVD    0x80u

/* ERRCODE values (read of $C0C6). */
#define A2F_BULK_ERR_NONE    0u
#define A2F_BULK_ERR_MODE    1u /* bad op / reserved MODE bits / PAGE2 misuse */
#define A2F_BULK_ERR_LEN     2u /* copy/fill length 0 */
#define A2F_BULK_ERR_RANGE   3u /* operand outside its space */
#define A2F_BULK_ERR_LC      4u /* LC operand without LC_EN / range / bank */
#define A2F_BULK_ERR_OVL     5u /* overlap without OVL_SAFE */
#define A2F_BULK_ERR_GEOM    6u /* scroll ROW/STRIDE invalid */
#define A2F_BULK_ERR_START   7u /* START while BUSY */

/* MODE bits (write). */
#define A2F_BULK_OP_MASK   0x03u
#define A2F_BULK_OP_COPY   0x00u
#define A2F_BULK_OP_FILL   0x01u
#define A2F_BULK_OP_SCROLL 0x02u
#define A2F_BULK_SRC_AUX   0x04u
#define A2F_BULK_DST_AUX   0x08u
#define A2F_BULK_SRC_LC    0x10u
#define A2F_BULK_DST_LC    0x20u
#define A2F_BULK_LC_BANK2  0x40u /* LC operand bank: 0 = bank 1 */
#define A2F_BULK_MODE_PAGE2 0x80u /* scroll page: 0 = $0400, 1 = $0800 */
#define A2F_BULK_MODE_RSVD  0x00u /* every bit above is defined */

/* Scroll geometry: the //e text page is three 40-byte rows per 128-byte
 * block (row stride $28 inside a block, block stride $80), 24 rows. */
#define A2F_BULKIO_SCROLL_ROWS   24u
#define A2F_BULKIO_SCROLL_ROW_BYTES 40u
#define A2F_BULKIO_SCROLL_BLOCKS 8u
#define A2F_BULKIO_SCROLL_BLOCK_STRIDE 0x0080u
#define A2F_BULKIO_SCROLL_ROW_STRIDE   0x0028u
#define A2F_BULKIO_SCROLL_PAGE1  0x0400u
#define A2F_BULKIO_SCROLL_PAGE2  0x0800u

/* RAM operand window. The $C0xx I/O page is never an operand; $D000-$DFFF
 * is reachable only as LC RAM; $E000+ is ROM/LC-hi and out of scope. */
#define A2F_BULKIO_RAM_LO 0x0200u
#define A2F_BULKIO_RAM_HI 0xBFFFu

/* ------------------------------------------------------------------ */
/* Timing grid (cycles)                                                */
/* ------------------------------------------------------------------ */

#define A2F_BULKIO_T_CMD           10u
#define A2F_BULKIO_T_DONE           6u
#define A2F_BULKIO_T_BURST          4u /* granted-burst acquire/turnaround */
#define A2F_BULKIO_T_SWITCH         1u /* one RAMRD/RAMWRT/80STORE access */
#define A2F_BULKIO_T_READ           1u
#define A2F_BULKIO_T_WRITE          1u
#define A2F_BULKIO_T_FILL           1u
#define A2F_BULKIO_T_STATUS_SAVE    3u /* RDRAMRD + RDRAMWRT + RD80STORE */
#define A2F_BULKIO_T_STATUS_RESTORE 3u /* 80STORE + RAMRD + RAMWRT (max) */
#define A2F_BULKIO_T_ABORT          4u
#define A2F_BULKIO_BURST_BYTES     64u

/* //e softswitch addresses the engine touches. Status registers are
 * read-only (bit 7 = switch on); the $C000-$C005 triggers follow the
 * kernel's own `bulkio.s`/`bankcopy.s` choreography: RAMRD/RAMWRT and
 * 80STORE are switched by *writes* (write $C000 = 80STORE off, write
 * $C001 = 80STORE on), never by reads. */
#define A2F_BULKIO_SW_RDLCBNK2 0xC011u /* status: LC bank 2 selected */
#define A2F_BULKIO_SW_RDLCRAM  0xC012u /* status: LC RAM read enabled */
#define A2F_BULKIO_SW_RDRAMRD  0xC013u /* status: RAMRD aux */
#define A2F_BULKIO_SW_RDRAMWRT 0xC014u /* status: RAMWRT aux */
#define A2F_BULKIO_SW_RD80STORE 0xC018u /* status: 80STORE on */
#define A2F_BULKIO_SW_80STORE_OFF 0xC000u /* write: 80STORE off */
#define A2F_BULKIO_SW_80STORE_ON  0xC001u /* write: 80STORE on (restore) */
#define A2F_BULKIO_SW_RAMRD_OFF 0xC002u
#define A2F_BULKIO_SW_RAMRD_ON  0xC003u
#define A2F_BULKIO_SW_RAMWRT_OFF 0xC004u
#define A2F_BULKIO_SW_RAMWRT_ON  0xC005u

/* ------------------------------------------------------------------ */
/* Bus + memory interface                                              */
/* ------------------------------------------------------------------ */

/* One 65C02 bus cycle. The engine calls read() for its source byte and
 * write() for its destination byte, and issues softswitch cycles through
 * read() like any bus master. `ctx` is the caller's. */
typedef struct {
    void *ctx;
    uint8_t (*read)(void *ctx, uint16_t addr);
    void (*write)(void *ctx, uint16_t addr, uint8_t value);
} a2f_bulkio_bus_t;

/* ------------------------------------------------------------------ */
/* Model state                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    /* latched descriptor */
    uint8_t  ctrl;
    uint16_t src;
    uint16_t dst;
    uint16_t len;
    uint8_t  pat;
    uint8_t  mode;
    uint8_t  row;
    uint8_t  stride;
    /* visible state */
    uint8_t  status;
    uint8_t  errcode;
    uint16_t moved;      /* destination bytes written (COUNT readback) */
    uint32_t cycles;     /* engine cycles consumed by the active command */
    uint32_t last_cycles; /* cycles of the most recently finished command */
    /* validated command */
    uint8_t  src_space;  /* 0 main, 1 aux, 2 LC bank 1, 3 LC bank 2 */
    uint8_t  dst_space;
    uint8_t  cls;        /* 0 copy, 1 fill, 2 scroll (mode op) */
    uint8_t  reverse;    /* overlap-safe back-to-front copy */
    uint16_t eff;        /* effective byte operations after clamping */
    uint32_t op_total;   /* byte operations in this command */
    uint32_t planned_cycles; /* exact engine cost, set once the switch
                                state is latched (predict()) */

    /* engine internals (not part of the register file) */
    const a2f_bulkio_bus_t *bus;
    uint32_t op_index;   /* next byte operation */
    uint32_t cur_ramrd;  /* 1 = engine reads aux right now */
    uint32_t cur_ramwrt; /* 1 = engine writes aux right now */
    uint8_t  saved_ramrd;
    uint8_t  saved_ramwrt;
    uint8_t  saved_store80;
    uint8_t  saved_lcbnk2;
    uint8_t  st;         /* engine state (A2F_BULKIO_ST_*) */
    uint16_t pre;        /* preamble cycles left */
    uint16_t burst_left; /* burst overhead cycles left */
    uint16_t done_left;  /* DONE-latency cycles left */
    uint8_t  save_idx;   /* status-save progress */
    uint8_t  aborted;    /* ABORT observed; finish with ABORTED */
    uint8_t  rd_needed;  /* current op has a source read */
    uint8_t  pending_val; /* value read for the pending write */
    uint8_t  have_val;
} a2f_bulkio_t;

/* Engine internal states (exposed only for tests/telemetry). */
enum {
    A2F_BULKIO_ST_IDLE = 0,
    A2F_BULKIO_ST_PRE,     /* T_CMD latency */
    A2F_BULKIO_ST_SAVE,    /* status-switch saves */
    A2F_BULKIO_ST_CLEAR80, /* force 80STORE off */
    A2F_BULKIO_ST_BURST,   /* granted-burst overhead */
    A2F_BULKIO_ST_SW_R,    /* a read-space switch cycle */
    A2F_BULKIO_ST_READ,    /* a source-read cycle */
    A2F_BULKIO_ST_SW_W,    /* a write-space switch cycle */
    A2F_BULKIO_ST_WRITE,   /* a destination-write cycle */
    A2F_BULKIO_ST_RESTORE, /* switch restore cycles */
    A2F_BULKIO_ST_DONE     /* DONE-latency cycles */
};

/* Initialize the model. `bus` must stay valid for the engine's lifetime.
 * Returns 0 on success, -1 on NULL args. Reset state = IDLE/clock 0. */
int a2f_bulkio_init(a2f_bulkio_t *b, const a2f_bulkio_bus_t *bus);

/* CPU register access, `reg` = A2F_BULK_REG_*. Writes return 0 on
 * success, -1 on bad args/offset. START latches the command; its
 * validation verdict is visible immediately (ERR + ERRCODE, no partial
 * transfer). Reads return 0 and store the byte. */
int a2f_bulkio_write(a2f_bulkio_t *b, uint8_t reg, uint8_t value);
int a2f_bulkio_read(const a2f_bulkio_t *b, uint8_t reg, uint8_t *out);

/* One engine bus cycle. When the command is BUSY the engine performs its
 * next bus action (or consumes an overhead cycle) and returns; callers
 * drive it once per wall cycle while BUSY. Returns 1 while BUSY, 0 when
 * idle or on the cycle that completes the command. */
int a2f_bulkio_cycle(a2f_bulkio_t *b);

/* Run the active command to completion (bounded; returns cycles used). */
uint32_t a2f_bulkio_run(a2f_bulkio_t *b);

/* Exact engine cycle count for a validated command, without executing it.
 * Mirrors the model's plan so the bench and tests can predict/cross-check
 * the measured cycles. Returns 0 on NULL. */
uint32_t a2f_bulkio_predict(const a2f_bulkio_t *b);

/* 1 when the engine may use hardware offload: present (ID/CAPS) and not
 * disabled by the environment switch. `present` is the caller's probe
 * (ID byte, or a SYS_KSTAT capability bit); `no_offload` is
 * WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0. */
int a2f_bulkio_enabled(int present, int no_offload);

/* 1 when the waiting CPU region is safe while the engine owns the
 * switches: the poll loop must live in $D000-$FFFF (LC/ROM). */
int a2f_bulkio_wait_region_ok(uint16_t lo, uint16_t hi);

/* Address of row r, byte c of the //e 80-column text page (base $0400 or
 * $0800; c 0..39). Exposed so the SW oracle and the model agree. */
uint16_t a2f_bulkio_text_addr(uint16_t base, uint8_t row, uint8_t c);

/* ------------------------------------------------------------------ */
/* Fabric budget                                                       */
/* ------------------------------------------------------------------ */

#define A2F_BUDGET_BULKIO_LUT 2900u /* DMA engine: decoders, two
                                       address generators, switch FSM,
                                       overlap comparator */
#define A2F_BUDGET_BULKIO_FF  2100u /* 64x8 FIFO + control/status */

typedef struct {
    uint32_t fabric_lut;   /* device budget */
    uint32_t video_lut;    /* existing HD Video core */
    uint32_t mockingboard_lut;
    uint32_t capture_lut;  /* passive tap (0 when not built) */
    uint32_t bulkio_lut;
    uint32_t bulkio_ff;
    uint32_t reducer_lut;  /* streaming reducer (A2-1656); 0 when absent */
    uint32_t reducer_ff;
} a2f_budget_plan_t;

/* Config-guarded budget check: returns 1 when the summed LUTs fit
 * `plan.fabric_lut`. Callers set capture_lut/bulkio_lut to 0 for the
 * configuration they do not ship. */
int a2f_budget_plan_check(const a2f_budget_plan_t *plan);

/* ------------------------------------------------------------------ */
/* Software fallback oracle (the stock-hardware path)                  */
/* ------------------------------------------------------------------ */

/* Reference implementations with the engine's exact semantics, used as
 * the equivalence oracle when the card is absent or the switch disables
 * it. Main/Aux are 64 KiB; lc1/lc2 are 4 KiB at $D000-$DFFF. Returns the
 * number of bytes written, or 0 on invalid args. */
size_t a2f_bulkio_sw_copy(uint8_t *main_ram, uint8_t *aux_ram,
                          uint8_t *lc1, uint8_t *lc2,
                          uint16_t src, uint8_t src_aux, uint8_t src_lc,
                          uint16_t dst, uint8_t dst_aux, uint8_t dst_lc,
                          uint16_t len, uint8_t lc_bank2, uint8_t ovl_safe);
size_t a2f_bulkio_sw_fill(uint8_t *main_ram, uint8_t *aux_ram,
                          uint8_t *lc1, uint8_t *lc2,
                          uint16_t dst, uint8_t dst_aux, uint8_t dst_lc,
                          uint16_t len, uint8_t lc_bank2, uint8_t pat);
size_t a2f_bulkio_sw_scroll(uint8_t *main_ram, uint8_t *aux_ram,
                            uint16_t base, uint8_t pat);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_BULKIO_H */
