/* wozix_glue.h -- Wozix-128 ALTZP/SmartPort callback glue (A2-1120).
 *
 * Production-shaped glue over the swap128 callback surface:
 *  - wz_aux_rd/wr: copy to/from the Aux Bank 0 window ($0000-$BFFF as
 *    seen via ALTZP for $0000-$01FF and RAMRD/RAMWRT above), preserving
 *    the caller's softswitch state (ALTZP restored from RDALTZP $C016,
 *    RAMRD/RAMWRT returned to main, BANKSEL restored to ctx->bank).
 *    The ALTZP window is bracketed: no outbound call happens while
 *    ALTZP is on except the internal memcpy, whose pushes/pops stay
 *    balanced inside the Aux page-1 view; ALTZP is restored before
 *    return so the caller's stack/zero-page view is Main again.
 *  - wz_blk_rd/wr: build a SmartPort-style parameter block and call
 *    ctx->sp_dispatch (the card entry trampoline in production; a fake
 *    SmartPort in tests). Parameter block layout (prototype-local,
 *    mirrors the SmartPort read/write param block):
 *      +0 cmd (1=read, 2=write), +1 unit, +2..3 buf addr (LE),
 *      +4..5 block number (LE), +6..7 block count (LE, always 1).
 *    Dispatch returns 0 on success.
 * Signatures match sw_blk_*_fn / sw_mem_*_fn in swap128.h.
 */
#ifndef MAUX_WOZIX_GLUE_H
#define MAUX_WOZIX_GLUE_H

#include <stdint.h>

#include "swap128.h"

#define WZ_SP_READ  1u
#define WZ_SP_WRITE 2u

typedef int (*wz_sp_dispatch_fn)(void *ctx, uint8_t *param);

typedef struct {
    wz_sp_dispatch_fn sp_dispatch;
    void *sp_ctx;
    uint8_t bank;        /* BANKSEL value for the Aux window (0 = process bank) */
    uint8_t unit;        /* SmartPort unit number */
    uint8_t param[8];
} wz_dev_t;

int wz_blk_rd(void *ctx, uint16_t blk512, uint8_t *buf512);
int wz_blk_wr(void *ctx, uint16_t blk512, const uint8_t *buf512);
void wz_aux_rd(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len);
extern void (*wz_copy_fn)(void); /* asm copy entry; default wz_copy_aux */
void wz_aux_wr(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len);
void wz_boot_register(void); /* A2-1155: publish $BFEC/$BFEE/$BFF0 entries */
/* A2-1157: B1_CALL-style trampolines (Main-RAM resident) and production
 * swap wiring. sw128_store (LC bank 2) must never call the raw bank-1
 * glue above directly. */
int wz_blk_rd_b1(void *ctx, uint16_t blk512, uint8_t *buf512);
int wz_blk_wr_b1(void *ctx, uint16_t blk512, const uint8_t *buf512);
void wz_aux_rd_b1(void *ctx, uint16_t addr, uint8_t *buf, uint32_t len);
void wz_aux_wr_b1(void *ctx, uint16_t addr, const uint8_t *buf, uint32_t len);
void wz_boot_init_sw(void);
int wz_mount(void); /* A2-1159: production $BFEC entry (BI-driven) */
int wz_swap_blk_rd(void *ctx, uint16_t blk512, uint8_t *buf512);
int wz_swap_blk_wr(void *ctx, uint16_t blk512, const uint8_t *buf512);

#endif /* MAUX_WOZIX_GLUE_H */
