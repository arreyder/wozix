/* A2-1650 / P1-COPROC-OFFLOAD-2: capability-gated dispatch to the
 * a2pico2-wpu zero-framing MMIO window (slot window $C080 + (slot << 4),
 * 16 bytes; firmware/wpu-rp2350) for 32-bit mul/divmod and streaming
 * CRC16/CRC32, with a transparent 65C02 software fallback.  A2-1824:
 * the window is only used after sdk/maux/include/wpu_profile.h has
 * identified the MMIO_V1 profile with its read-only probe -- a framed
 * wpu_abi.h card is never written (see wpu_profile.h for the map).
 * 0 kernel bytes: the gate is
 * the SYS_KSTAT op-3 record (MAUX_CAP_WPU bit or a MAUX_HW_SLOT_WPU
 * slot entry; see kstat.h) plus the global env override.
 *
 * maux_offload_enabled() is the shared P2-TIME helper: it returns 0
 * when WOZIX_NO_OFFLOAD=1 or WOZIX_OFFLOAD=0 is in the environment,
 * so `WOZIX_NO_OFFLOAD=1 time <cmd>` A/Bs hardware vs software.
 *
 * Dispatch rules (coproc-offload-plan section 3.2/3.3): math goes
 * MMIO only for wide operands (a or b above 16 bits -- small-operand
 * helpers are at or below break-even); CRC goes MMIO only for
 * len >= 16. Everything else, and every absent-capability case,
 * runs the software path below and returns identical results,
 * including the div-by-zero contract (q=0xFFFFFFFF, r=a).
 *
 * CRC state convention matches firmware/wpu-rp2350: pass the init
 * value (0xFFFF / 0xFFFFFFFF) for a fresh stream, feed chunks, and
 * finalize with wpu_crc*_final(). */
#ifndef _MAUX_WPU_H
#define _MAUX_WPU_H

#include <stddef.h>
#include <stdint.h>

int maux_offload_enabled(void);
int maux_wpu_available(void);   /* env ok AND SYS_KSTAT proves the WPU */

/* A2-1824 (GH16): explicit offload transaction status.  The MMIO window
 * is shared and asynchronous, so a call must be able to say whether the
 * hardware really completed it instead of silently returning whatever
 * the result registers held.  The _st forms always produce a correct
 * result (hardware when the transaction completed, software otherwise)
 * and report which route ran; the classic forms below stay
 * source-compatible and are thin wrappers over them. */
typedef enum {
    WPU_OFFLOAD_OK = 0,          /* hardware completed the transaction  */
    WPU_OFFLOAD_SW = 1,          /* software path (no cap/small/op)     */
    WPU_OFFLOAD_TIMEOUT = -1,    /* READY never asserted; result is SW  */
    WPU_OFFLOAD_STALE = -2,      /* readback/offset mismatch; result SW */
    WPU_OFFLOAD_CONTENTION = -3, /* another transaction owns the window */
    WPU_OFFLOAD_NOT_MMIO = -4,   /* window is not a MMIO_V1 profile     */
    WPU_OFFLOAD_ERROR = -5       /* device reported ERR / verify failed */
} wpu_offload_status_t;

wpu_offload_status_t wpu_mul32_st(uint32_t a, uint32_t b, uint32_t *out);
wpu_offload_status_t wpu_udivmod32_st(uint32_t a, uint32_t b, uint32_t *quot,
                                      uint32_t *rem);
wpu_offload_status_t wpu_crc16_update_st(uint16_t crc, const uint8_t *buf,
                                         size_t len, uint16_t *out);
wpu_offload_status_t wpu_crc32_update_st(uint32_t crc, const uint8_t *buf,
                                         size_t len, uint32_t *out);

/* Transaction serialization over the shared window: at most one owner.
 * begin() returns WPU_OFFLOAD_CONTENTION when a transaction is already
 * open; end() always releases.  The _st helpers take and release the
 * same gate around each hardware transaction. */
wpu_offload_status_t wpu_offload_txn_begin(void);
void wpu_offload_txn_end(void);

uint32_t wpu_mul32(uint32_t a, uint32_t b);
uint32_t wpu_udivmod32(uint32_t a, uint32_t b, uint32_t *rem);
uint16_t wpu_crc16_update(uint16_t crc, const uint8_t *buf, size_t len);
uint32_t wpu_crc32_update(uint32_t crc, const uint8_t *buf, size_t len);
uint16_t wpu_crc16_final(uint16_t crc);
uint32_t wpu_crc32_final(uint32_t crc);

/* Software references (always available, always identical). */
uint32_t wpu_mul32_sw(uint32_t a, uint32_t b);
uint32_t wpu_udivmod32_sw(uint32_t a, uint32_t b, uint32_t *rem);
uint16_t wpu_crc16_update_sw(uint16_t crc, const uint8_t *buf, size_t len);
uint32_t wpu_crc32_update_sw(uint32_t crc, const uint8_t *buf, size_t len);
/* POSIX cksum CRC core (MSB-first, init 0; A2-1653): software only in
 * the SDK; the WPU window's CRC32-POSIX-INIT engine mirrors it. */
uint32_t wpu_crcposix_update_sw(uint32_t crc, const uint8_t *buf, size_t len);

/* MMIO window base for the guest build (slot window $C080 + (slot << 4)).
 * On HOST
 * tests the base is opaque: register access goes through
 * wpu_reg_read/wpu_reg_write, which the test backs with the firmware
 * model. -1/NULL base disables the MMIO path. */
void wpu_set_mmio_base(void *base);
void *wpu_mmio_base(void);
uint8_t wpu_reg_read(unsigned reg);
void wpu_reg_write(unsigned reg, uint8_t val);

#endif
