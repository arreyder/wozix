/* A2-1650 / P1-COPROC-OFFLOAD-2: zero-framing MMIO window for the
 * a2pico2-wpu (RP2350). One 16-byte slot window at $C0n0..$C0nF; there is
 * no packet framing, no command byte stream and no checksum -- a guest
 * stores operands, strobes CTRL, polls STATUS.READY and loads results.
 *
 * Register map (offset: name):
 *   $0  ID       ro   0x57 ('W') once the window is implemented
 *   $1  STATUS   ro   bit7 READY, bit0 ERR (last divmod had divisor 0)
 *   $2  CTRL     wo   START(bit7) | OP(bits2..0); readback = last OP
 *   $3  FEED     wo   one CRC byte per write (streaming, no poll needed)
 *   $4..$7 A0..A3    operand A, little-endian
 *   $8..$B B0..B3    operand B, little-endian; after a divmod completes
 *                    these read back as the REMINDER (the divisor is no
 *                    longer needed, so the space is reused, not widened)
 *   $C..$F R0..R3    result, little-endian: mul low word, quotient, or
 *                    CRC final value (CRC16 occupies R0..R1)
 *
 * OPs: 1=MUL (A*B low 32), 2=DIVMOD (unsigned; divisor 0 ->
 * R=0xFFFFFFFF, remainder=A, STATUS.ERR=1), 3=CRC16-INIT (CCITT,
 * poly 0x1021, init 0xFFFF), 4=CRC32-INIT (IEEE reflected, init
 * 0xFFFFFFFF), 5=CRC-FINAL (R = finalized state; CRC32 ^= 0xFFFFFFFF),
 * 6=CRC32-POSIX-INIT (A2-1653: MSB-first poly 0x04C11DB7 init 0, the
 * POSIX cksum CRC; the guest feeds data bytes then the octet-count
 * bytes low-first, and CRC-FINAL returns the complemented register).
 * FEED before any CRC-INIT feeds CRC32 state (power-on default).
 *
 * This header + wpu_mmio.c are the portable, HOST-testable model of the
 * window. The RP2350 firmware (wpu_firmware.c) maps the same offsets
 * onto PIO/IRQ-less polled registers; correctness is proven against
 * this model on the host and cycle counts on a2emu65 (see
 * scripts/bench-wpu-mmio.py).
 *
 * A2-1824 (GH16): this window is NOT additive to the framed protocol in
 * wpu_abi.h -- the framed map is a DIFFERENT profile at the same
 * $C0n0-$C0nF window (framed STATUS/CTRL/TX occupy offsets 4/5/6,
 * which are MMIO A0..A2).  A card is flashed with exactly one profile;
 * the guest selects it with the read-only probe in
 * sdk/maux/include/wpu_profile.h before any write, and the decoder
 * refuses writes outside the selected profile.  The MMIO register
 * macros carry the WPU_MMIO_ prefix so this header and wpu_abi.h can
 * be included together (they are, by firmware/wpu-rp2350/test/
 * test_wpu_profile.c).
 */
#ifndef WPU_MMIO_H
#define WPU_MMIO_H

#include <stdint.h>
#include "wpu_predict.h"

#define WPU_MMIO_REG_ID      0x0
#define WPU_MMIO_REG_STATUS  0x1
#define WPU_MMIO_REG_CTRL    0x2
#define WPU_MMIO_REG_FEED    0x3
#define WPU_MMIO_REG_A0      0x4
#define WPU_MMIO_REG_B0      0x8
#define WPU_MMIO_REG_R0      0xC
#define WPU_WINDOW_LEN  16

#define WPU_ID_VALUE    0x57
#define WPU_STATUS_READY 0x80
#define WPU_STATUS_ERR   0x01
#define WPU_CTRL_START   0x80

#define WPU_OP_MUL       1
#define WPU_OP_DIVMOD    2
#define WPU_OP_CRC16_INIT 3
#define WPU_OP_CRC32_INIT 4
#define WPU_OP_CRC_FINAL  5
#define WPU_OP_CRC32_POSIX_INIT 6

typedef struct {
    uint8_t  regs[WPU_WINDOW_LEN];
    uint16_t crc16;
    uint32_t crc32;
    uint32_t crcposix;
    uint8_t  last_op;
    uint8_t  crc_engine;   /* 16 or 32: engine CRC-FINAL reports */
    wpu_predict_t *predict; /* A2-1657, set ONLY via wpu_mmio_attach_predict */
    uint32_t predict_magic; /* attach tag: reset must not deref an
                               uninitialized struct's predict field */
} wpu_mmio_t;

#define WPU_PREDICT_MAGIC 0x50524544u /* 'PRED' */
void    wpu_mmio_attach_predict(wpu_mmio_t *m, wpu_predict_t *pred);
void    wpu_mmio_reset(wpu_mmio_t *m);
void    wpu_mmio_write(wpu_mmio_t *m, unsigned reg, uint8_t val);
uint8_t wpu_mmio_read(const wpu_mmio_t *m, unsigned reg);

/* Software references the MMIO results must match bit-for-bit. The
 * div0 contract (q=0xFFFFFFFF, r=a) is shared by both paths. */
uint32_t wpu_sw_mul32(uint32_t a, uint32_t b);
uint32_t wpu_sw_divmod32(uint32_t a, uint32_t b, uint32_t *rem);
uint16_t wpu_sw_crc16_update(uint16_t crc, const uint8_t *buf, unsigned len);
uint32_t wpu_sw_crc32_update(uint32_t crc, const uint8_t *buf, unsigned len);
uint32_t wpu_sw_crcposix_update(uint32_t crc, const uint8_t *buf, unsigned len);

#endif
