/* woz_hgr_pg.h -- Production clean-room 65C02 HGR PG (RUN + PAIRS) decoder.
 *
 * A2-4319 (gh#118/#110).  Implements the owner-frozen PG wire contract
 * (matching the A2-4318 RP2350 producer byte-for-byte):
 *
 *   group header (1 byte):
 *     bit7 set (canonical 0x80) -> end-of-frame sentinel, clean OK return
 *     bits0-4 page_idx (0..31 -> 256 B page $2000..$3F00 or $4000..$5F00)
 *     bit6 bank: HGR-only PG MUST reject (1 = Aux-0 reserved for DHGR)
 *     bit5 reserved: MUST be 0 (reject if set)
 *   ops until 0x00 end-group:
 *     0x00             end current page group; next byte is next header
 *     0x01..0x18       RUN k (1..24): y_start (1 B) + k payload bytes
 *     0x81..0x90       PAIRS n (1..16): n pairs of (y, value)
 *     any other cmd    malformed -> clean abort with EINVAL status
 *
 * Production module: apps/maux/woz_hgr_pg.s, ca65 65C02, zero SMC, zero
 * tables other than the 25-entry RUN jump table (index 0 unused), no row
 * LUT.  Linked at aux $0200 for the KEXT (SYS_GFX_HGR).  Each op is
 * written inside a `php / sei / sta $C004 ... sta $C005 / plp` Main-RAM
 * bracket; RUN is capped at 24 B so the conservative trace-measured
 * SEI->PLP IRQ mask window is <= 350 cycles (19,200 bps SSC char = 533).
 *
 * Caller contract (zero page; same low-page working area as woz_hgr_span.s):
 *   $F2-$F3 DSTP     scratch destination pointer (module initializes DSTP=0)
 *   $F4-$F5 MAX_OPS  caller-supplied 16-bit op budget; decremented once per
 *                    op cmd (including 0x00 end-group; the EOF header is
 *                    not counted).  Decoder never spins on a wedged FIFO:
 *                    when the budget is 0 before the next op it aborts
 *                    cleanly with WOZ_HGR_PG_EBUDGET (nonzero status).
 *   $F6     PAGE     scratch current group header (clobbered)
 *   $F7     STATUS   result byte (0=OK, 1=EINVAL, 2=EBUDGET)
 *   $F9     PAGEHI   caller sets $20 (HGR page 1) or $40 (HGR page 2).
 *
 * The module confines every destination write to the selected 8 KiB HGR
 * page via `and #$1F / ora PAGEHI / sta DSTP+1` with DSTP=0, so no stream
 * byte can escape $2000-$3FFF / $4000-$5FFF.  Header bit6/bit5 and bad
 * commands are rejected before any bracket opens.  Producer precondition:
 * y_start/y are visible row offsets (no screen-hole bytes) and a RUN does
 * not cross a screen-hole band; the host qualifier verifies this and the
 * page/budget confinement for malformed/random streams.
 *
 * Entry: `jsr woz_hgr_pg_decode` (exports woz_hgr_pg_decode == pg_start).
 * Returns with A = STATUS; clobbers A, X, Y and ZP $F2-$F7.  FIFO source
 * is the Slot-1 WPU data register $C096 (`lda $C096` per wire byte).
 */
#ifndef WOZ_HGR_PG_H
#define WOZ_HGR_PG_H

#include <stdint.h>

#define WOZ_HGR_PG_MAX_RUN      24u
#define WOZ_HGR_PG_MAX_PAIRS    16u
#define WOZ_HGR_PG_RUN_MIN      9u
#define WOZ_HGR_PG_FIFO         0xC096u

#define WOZ_HGR_PG_PAGE1_HI     0x20u
#define WOZ_HGR_PG_PAGE2_HI     0x40u

#define WOZ_HGR_PG_OK           0u
#define WOZ_HGR_PG_EINVAL       1u
#define WOZ_HGR_PG_EBUDGET      2u

#define WOZ_HGR_PG_ZP_DSTP      0x00F2u
#define WOZ_HGR_PG_ZP_MAX_OPS   0x00F4u
#define WOZ_HGR_PG_ZP_PAGE      0x00F6u
#define WOZ_HGR_PG_ZP_STATUS    0x00F7u
#define WOZ_HGR_PG_ZP_PAGEHI    0x00F9u

#endif /* WOZ_HGR_PG_H */
