/* wpu_a2pico2_slot1_fast.h - armed Slot-1 fast data plane (A2-3627).
 *
 * Portable C model of the PR #84 register-mailbox + burst-FIFO plane
 * (internal/wpuhil/fastplane.go @ c0a461fd/1d58328d) collapsed onto the
 * 16-byte Slot-1 DEVSEL window $C090-$C09F. The Go prototype's 256-byte
 * FIFO page lives at IOSEL offsets; this target is non-booting and
 * never drives IOSEL, so the burst port is the single streaming
 * register $C096: writes append input bytes, reads pop result bytes.
 * Payloads of any length (tested 64/256/1024 B, staged cap 4096 B) flow
 * through the one port; no per-byte framing on the guest side.
 *
 * Register map (offset from $C090):
 *   $0 ID0 ro 'W' (0x57)     $1 ID1 ro 'P' (0x50)     $2 SLOT ro =1
 *   $3 CAPS ro bit0 mailbox, bit1 burst FIFO, bit2 CRC32, bit3 SHA256
 *   $4 STATUS ro bit7 DONE, bit6 BUSY, bit5 ERR, bits4..0 error code
 *   $5 CTRL wo (read=last) bit7 START, bit1 CLEAR, bit0 RESET/ABORT
 *   $6 FIFO rw write=input byte, read=next output byte (0 if none)
 *   $7 OP rw 1=CRC32, 2=SHA256
 *   $8 IN_LEN lo rw        $9 IN_LEN hi rw (u16 LE staged length)
 *   $A-$D RESULT ro u32 LE scalar result (CRC32 value; SHA256 first 4)
 *   $E OUT_LEN lo ro       $F OUT_LEN hi ro (FIFO output bytes total)
 * Guest order: FIFO payload bytes, OP, IN_LEN, CTRL.START; poll
 * STATUS.DONE; drain result via $6 reads (CRC32: 4 B LE, SHA256: 32 B).
 *
 * Async compute (A2-3628 FW-01): START only validates and sets BUSY
 * (DONE/ERR cleared); hashing then advances in bounded slices via
 * wpu_a2pico2_slot1_fast_step() from the bus loop, so $C094 keeps
 * being served and the reset IRQ stays live. Results are published
 * (buffers/result/out_len) before DONE is stored, with a barrier.
 * While BUSY: FIFO/OP/IN_LEN writes are ignored, CTRL.START/CLEAR are
 * ignored, FIFO reads return 0, RESULT/OUT_LEN read as 0. CTRL RESET
 * and a GPIO_RESET bus release abort the job (BUSY/DONE/ERR cleared,
 * staged input dropped) and never publish a digest for it.
 */
#ifndef WPU_A2PICO2_SLOT1_FAST_H
#define WPU_A2PICO2_SLOT1_FAST_H

#include <stdint.h>

#define WPU_S1F_REG_ID0    0x0u
#define WPU_S1F_REG_ID1    0x1u
#define WPU_S1F_REG_SLOT   0x2u
#define WPU_S1F_REG_CAPS   0x3u
#define WPU_S1F_REG_STATUS 0x4u
#define WPU_S1F_REG_CTRL   0x5u
#define WPU_S1F_REG_FIFO   0x6u
#define WPU_S1F_REG_OP     0x7u
#define WPU_S1F_REG_LENLO  0x8u
#define WPU_S1F_REG_LENHI  0x9u
#define WPU_S1F_REG_RES0   0xAu

#define WPU_S1F_ID0   0x57u /* 'W' */
#define WPU_S1F_ID1   0x50u /* 'P' */
#define WPU_S1F_SLOT  1u

#define WPU_S1F_CAP_MAILBOX 0x01u
#define WPU_S1F_CAP_FIFO    0x02u
#define WPU_S1F_CAP_CRC32   0x04u
#define WPU_S1F_CAP_SHA256  0x08u
#define WPU_S1F_CAPS \
    (WPU_S1F_CAP_MAILBOX | WPU_S1F_CAP_FIFO | WPU_S1F_CAP_CRC32 | \
     WPU_S1F_CAP_SHA256)

#define WPU_S1F_STATUS_DONE 0x80u
#define WPU_S1F_STATUS_BUSY 0x40u
#define WPU_S1F_STATUS_ERR  0x20u
#define WPU_S1F_STATUS_CODE_MASK 0x1Fu

#define WPU_S1F_CTRL_START 0x80u
#define WPU_S1F_CTRL_CLEAR 0x02u
#define WPU_S1F_CTRL_RESET 0x01u

#define WPU_S1F_OP_NONE   0u
#define WPU_S1F_OP_CRC32  1u
#define WPU_S1F_OP_SHA256 2u

#define WPU_S1F_ERR_OK        0u
#define WPU_S1F_ERR_NO_OP     1u
#define WPU_S1F_ERR_LENGTH    2u
#define WPU_S1F_ERR_TOO_BIG   3u
#define WPU_S1F_ERR_OVERFLOW  4u

#define WPU_S1F_MAX_INPUT  4096u
#define WPU_S1F_MAX_OUTPUT 32u

typedef struct {
    uint8_t in_buf[WPU_S1F_MAX_INPUT];
    uint16_t in_staged;
    uint16_t in_len;
    uint8_t out_buf[WPU_S1F_MAX_OUTPUT];
    uint16_t out_len;
    uint16_t out_pos;
    uint32_t result;
    uint8_t last_ctrl;
    uint8_t status;
    uint8_t op;
    uint8_t computing;
    uint16_t consumed;
    uint32_t crc_state;
    uint32_t sha_h[8];
    uint8_t sha_buf[64];
    uint8_t sha_used;
    uint32_t devsel_rd;
    uint32_t devsel_wr;
    uint32_t resets;
} wpu_a2pico2_slot1_fast_t;

void wpu_a2pico2_slot1_fast_reset(wpu_a2pico2_slot1_fast_t *f);
void wpu_a2pico2_slot1_fast_write(wpu_a2pico2_slot1_fast_t *f, unsigned reg,
                                  uint8_t val);
uint8_t wpu_a2pico2_slot1_fast_read(wpu_a2pico2_slot1_fast_t *f, unsigned reg);
/* Advance an accepted job by at most budget input bytes. No-op when
 * idle. Called from the Core 1 bus loop between DEVSEL cycles. */
void wpu_a2pico2_slot1_fast_step(wpu_a2pico2_slot1_fast_t *f, uint16_t budget);
int wpu_a2pico2_slot1_fast_busy(const wpu_a2pico2_slot1_fast_t *f);
/* Abort any in-flight job (GPIO_RESET release): clears BUSY/DONE/ERR
 * and staged input, counts a reset, never publishes a result. */
void wpu_a2pico2_slot1_fast_abort(wpu_a2pico2_slot1_fast_t *f);

/* One-shot SHA-256 (FIPS 180-4) over a staged buffer; exposed for tests. */
void wpu_s1f_sha256(const uint8_t *msg, uint16_t len, uint8_t out[32]);

#endif
