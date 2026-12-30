/* woz_dhgr_ps.h -- Production clean-room 65C02 flat-Main DHGR PS decoder.
 *
 * A2-4319 (gh#118/#110).  Same frozen PG wire contract as woz_hgr_pg.h:
 *
 *   group header (1 byte):
 *     bit7 set (canonical 0x80) -> end-of-frame sentinel, clean OK return
 *     bits0-4 page_idx (0..31 -> destination $2000..$3F00, low byte 0)
 *     bit6 bank: 0 = Main RAM page, 1 = Aux Bank 0 page (DHGR Main/Aux-0)
 *     bit5 reserved: MUST be 0 (reject if set)
 *   ops until 0x00 end-group:
 *     0x00             end current page group; next byte is next header
 *     0x01..0x18       RUN k (1..24): y_start (1 B) + k payload bytes
 *     0x81..0x90       PAIRS n (1..16): n pairs of (y, value) -> n bytes
 *     any other cmd    malformed -> clean abort with nonzero status
 *
 * Production module: apps/maux/woz_dhgr_ps.s, ca65 65C02, zero SMC, zero
 * tables, loaded in flat Main at $6000 (Profile-1 headroom so `$C073=0`
 * never swaps code out from under PC).  Every bracket writes at most 16
 * output bytes: RUN is chunked into <=16 B slices; PAIRS n<=16 writes n<=16
 * bytes in one slice.  Each slice is a `php / sei / ... / plp` bracket
 * whose conservative trace-measured SEI->PLP window is <= 400 cycles
 * (19,200 bps SSC character time = 533 cycles; >=130 cycles margin).
 *
 * Caller contract (zero page; same working area as woz_hgr_pg.s):
 *   $F2-$F3 DSTP     scratch destination pointer (module initializes DSTP=0)
 *   $F4-$F5 MAX_OPS  caller-supplied 16-bit op budget; decremented once per
 *                    op cmd (including 0x00 end-group).  When it reaches 0
 *                    before the next op the decoder returns nonzero
 *                    WOZ_DHGR_PS_ERR (malformed/budget-exceeded) bounded.
 *   $F6     PAGE     scratch current group header (clobbered)
 *   $F8     COUNT    scratch remaining bytes/pairs (clobbered)
 *
 * Caller precondition: HIRES=1 (DHGR display active) and canonical
 * 80STORE=0/PAGE2=0.  The decoder sets `$C073=0` (Aux Bank 0) and
 * `SET80STORE` ($C001) inside each slice bracket, selects Main (PAGE2=0,
 * $C054) or Aux-0 (PAGE2=1, $C055), and restores `PAGE2=0` + `CLR80STORE`
 * ($C000) before `plp`.  All normal and error exits therefore leave
 * 80STORE=0, PAGE2=0 and return with A = status (0 OK, 1 malformed or
 * budget-exceeded); HIRES is untouched and `$C073` remains 0 for the caller
 * to restore its process bank / display mode per DHGR Phase-1 ABI.  Error
 * checks occur only outside opened brackets, so no switch state leaks on
 * abort.
 * Destination writes are confined to $2000-$3FFF (never $6000 code):
 * `and #$1F / ora #$20 / sta DSTP+1` with DSTP=0; header bit6 selects
 * Main vs Aux-0 only through the PAGE2 aperture.  Producer precondition:
 * visible y offsets, no screen-hole writes, RUN does not cross a hole band.
 *
 * Entry: `jsr woz_dhgr_ps_decode` (== ps_start).  Returns A = status;
 * clobbers A, X, Y and ZP $F2-$F6,$F8.  FIFO source is $C096.
 */
#ifndef WOZ_DHGR_PS_H
#define WOZ_DHGR_PS_H

#include <stdint.h>

#define WOZ_DHGR_PS_MAX_RUN       24u
#define WOZ_DHGR_PS_MAX_PAIRS     16u
#define WOZ_DHGR_PS_SLICE_BYTES   16u
#define WOZ_DHGR_PS_RUN_MIN       9u
#define WOZ_DHGR_PS_FIFO          0xC096u

#define WOZ_DHGR_PS_MAIN          0u
#define WOZ_DHGR_PS_AUX0          1u

#define WOZ_DHGR_PS_OK            0u
#define WOZ_DHGR_PS_ERR           1u
#define WOZ_DHGR_PS_EINVAL        WOZ_DHGR_PS_ERR
#define WOZ_DHGR_PS_EBUDGET       WOZ_DHGR_PS_ERR

#define WOZ_DHGR_PS_ZP_DSTP       0x00F2u
#define WOZ_DHGR_PS_ZP_MAX_OPS    0x00F4u
#define WOZ_DHGR_PS_ZP_PAGE       0x00F6u
#define WOZ_DHGR_PS_ZP_COUNT      0x00F8u

#endif /* WOZ_DHGR_PS_H */
