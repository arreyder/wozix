/*
 * a2fpga_card.h — card-level //e bus / softswitch vocabulary (A2-1827).
 *
 * The small, engine-free substrate shared by the A2FPGA active models:
 * one 65C02 bus-cycle callback typedef, the //e softswitch addresses and
 * the RAM operand window. It exists so that a consumer can speak the
 * card's bus language without pulling in an engine:
 *
 *   - the passive bus-trace core (`a2fpga_trace.h`) is built and linked
 *     with no active engine at all (GitHub #18: capture must not depend
 *     on A2-1652 active-DMA feasibility), and
 *   - the A2-1656/A2-1688 streaming reducer shares the softswitch
 *     vocabulary but no longer includes or links the A2-1652 bulkio
 *     engine (`a2fpga_bulkio.h`/`a2fpga_bulkio.c`).
 *
 * Keep this header dependency-free (stdint only) and engine-free: it is
 * the decoupling seam, not a place for behaviour.
 */
#ifndef A2FPGA_CARD_H
#define A2FPGA_CARD_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Card register window ($C0C0-$C0CF, logical slot 4)                 */
/* ------------------------------------------------------------------ */

/* The window layout is shared by the bulkio engine and the reducer
 * side-port at $C0CC-$C0CF; the address is a card-level fact, not an
 * engine dependency. */
#define A2F_CARD_WINDOW_BASE 0xC0C0u
#define A2F_CARD_WINDOW_REGS 16u

/* ------------------------------------------------------------------ */
/* RAM operand window                                                  */
/* ------------------------------------------------------------------ */

/* $C0xx I/O is never an operand; $D000-$DFFF is reachable only as LC
 * RAM; $E000+ is ROM/LC-hi and out of scope for the active engines. */
#define A2F_BUS_RAM_LO 0x0200u
#define A2F_BUS_RAM_HI 0xBFFFu

/* ------------------------------------------------------------------ */
/* //e softswitch addresses                                            */
/* ------------------------------------------------------------------ */

/* Status registers are read-only (bit 7 = switch on); the $C000-$C005
 * triggers follow the kernel's own `bulkio.s`/`bankcopy.s` choreography:
 * RAMRD/RAMWRT and 80STORE are switched by *writes* (write $C000 =
 * 80STORE off, write $C001 = 80STORE on), never by reads. */
#define A2F_BUS_SW_RDLCBNK2   0xC011u /* status: LC bank 2 selected */
#define A2F_BUS_SW_RDLCRAM    0xC012u /* status: LC RAM read enabled */
#define A2F_BUS_SW_RDRAMRD    0xC013u /* status: RAMRD aux */
#define A2F_BUS_SW_RDRAMWRT   0xC014u /* status: RAMWRT aux */
#define A2F_BUS_SW_RD80STORE  0xC018u /* status: 80STORE on */
#define A2F_BUS_SW_80STORE_OFF 0xC000u /* write: 80STORE off */
#define A2F_BUS_SW_80STORE_ON  0xC001u /* write: 80STORE on (restore) */
#define A2F_BUS_SW_RAMRD_OFF  0xC002u
#define A2F_BUS_SW_RAMRD_ON   0xC003u
#define A2F_BUS_SW_RAMWRT_OFF 0xC004u
#define A2F_BUS_SW_RAMWRT_ON  0xC005u

/* ------------------------------------------------------------------ */
/* Bus + memory interface                                              */
/* ------------------------------------------------------------------ */

/* One 65C02 bus cycle. An active engine calls read() for its source byte
 * and write() for its destination byte, and issues softswitch cycles
 * through read() like any bus master. `ctx` is the caller's. */
typedef struct {
    void *ctx;
    uint8_t (*read)(void *ctx, uint16_t addr);
    void (*write)(void *ctx, uint16_t addr, uint8_t value);
} a2f_bus_t;

/* ------------------------------------------------------------------ */
/* Fabric budget plan (card-level arithmetic, no engine)              */
/* ------------------------------------------------------------------ */

/* UNVERIFIED ENGINEERING ESTIMATES (GitHub #18): there is no synthesis
 * baseline yet; treat every LUT/FF number in this tree as a guess to be
 * replaced by a real synthesis report. */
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
 * configuration they do not ship. This proves arithmetic consistency
 * only; it is NOT evidence that a real design fits the device. */
static inline int a2f_budget_plan_check(const a2f_budget_plan_t *plan)
{
    uint32_t total;
    if (plan == NULL || plan->fabric_lut == 0u) {
        return 0;
    }
    total = plan->video_lut + plan->mockingboard_lut + plan->capture_lut +
            plan->bulkio_lut + plan->reducer_lut;
    return (total <= plan->fabric_lut) ? 1 : 0;
}

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_CARD_H */
