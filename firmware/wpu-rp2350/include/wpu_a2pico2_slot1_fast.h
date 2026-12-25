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
 *   $7 OP rw 1=CRC32, 2=SHA256, 3=SHA256_INIT, 4=SHA256_UPDATE,
 *          5=SHA256_FINAL, 6=CRC32_INIT, 7=CRC32_UPDATE, 8=CRC32_FINAL
 *          (A2-3684 streaming; CAPS bit4 WPU_S1F_CAP_STREAM)
 *   $8 IN_LEN lo rw        $9 IN_LEN hi rw (u16 LE staged length)
 *   $A-$D RESULT ro u32 LE scalar result (CRC32 value; SHA256 first 4)
 *   $E OUT_LEN lo ro       $F OUT_LEN hi ro (FIFO output bytes total)
 * Guest order: FIFO payload bytes, OP, IN_LEN, CTRL.START; poll
 * STATUS for DONE|ERR; drain result via $6 reads (CRC32: 4 B LE,
 * SHA256: 32 B).
 *
 * An accepted START consumes the staged input: the next payload
 * stages into the other bank at offset 0, so CTRL.CLEAR is not
 * required before restaging. A second START with nonzero IN_LEN and
 * no restaged bytes fails ERR_LENGTH instead of hashing the previous
 * bank again; FIFO appends without CLEAR start a fresh payload.
 * CLEAR still discards staged-but-unstarted input and clears
 * DONE|ERR.
 *
 * Split-core architecture (A2-3630, BUS-01/IRQ-01):
 *   - Core 1 is dedicated to the bus: register reads/writes and
 *     publication are O(1) bounded (no hashing, no 4 KiB memset).
 *     Accepted START validates and publishes BUSY, captures the staged
 *     input bank and bumps a generation number, then hands the job to
 *     Core 0 through the generation-tagged mailbox.
 *   - Core 0 runs CRC32/SHA-256 over the captured bank and writes a
 *     private result mailbox tagged with the job generation.
 *   - Core 1's poll publishes result/out_len/DONE only when the
 *     completion generation still equals the live generation. The
 *     wrapper calls poll with interrupts disabled so a reset IRQ
 *     cannot land between the generation check and publication.
 *   - The GPIO_RESET IRQ only calls the ISR-safe
 *     wpu_a2pico2_slot1_fast_irq_abort(): bump the generation and set
 *     a volatile abort flag. Core 1's poll applies the abort in the
 *     same context that publishes; no digest/DONE can be published for
 *     an aborted job.
 *   - CTRL RESET clears only the scalar control fields and bumps the
 *     generation; it never memsets in_buf (stays O(1) on the bus core).
 *   - Two input banks keep the worker's input immutable while a new
 *     job stages after an abort; a bank is not reused until the worker
 *     acknowledges release through bank_done_gen.
 *
 * While BUSY: FIFO/OP/IN_LEN writes are ignored, CTRL.START/CLEAR are
 * ignored, FIFO reads return 0, RESULT/OUT_LEN read as 0. CTRL RESET
 * and a GPIO_RESET bus release abort the job (BUSY/DONE/ERR cleared,
 * staged control state dropped) and never publish a digest for it.
 */
#ifndef WPU_A2PICO2_SLOT1_FAST_H
#define WPU_A2PICO2_SLOT1_FAST_H

#include <stddef.h>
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
#define WPU_S1F_CAP_STREAM  0x10u /* A2-3684 streaming SHA-256/CRC-32 */
#define WPU_S1F_CAPS \
    (WPU_S1F_CAP_MAILBOX | WPU_S1F_CAP_FIFO | WPU_S1F_CAP_CRC32 | \
     WPU_S1F_CAP_SHA256 | WPU_S1F_CAP_STREAM)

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
/* A2-3684 streaming ops. Each absorbs the 0..4096 B staged in the
 * FIFO bank: INIT starts a fresh stream (replacing any open one),
 * UPDATE continues it, FINAL absorbs its chunk, publishes the
 * digest (OUT_LEN 32 for SHA-256 / 4 for CRC-32) and closes the
 * stream. INIT/UPDATE publish DONE with OUT_LEN=0. UPDATE/FINAL
 * with no matching stream active fail WPU_S1F_ERR_NO_STREAM
 * without disturbing the other algorithm's stream. One-shot ops
 * 1/2 never touch stream state (independent Core-0 contexts). */
#define WPU_S1F_OP_SHA256_INIT   3u
#define WPU_S1F_OP_SHA256_UPDATE 4u
#define WPU_S1F_OP_SHA256_FINAL  5u
#define WPU_S1F_OP_CRC32_INIT    6u
#define WPU_S1F_OP_CRC32_UPDATE  7u
#define WPU_S1F_OP_CRC32_FINAL   8u

#define WPU_S1F_ERR_OK        0u
#define WPU_S1F_ERR_NO_OP     1u
#define WPU_S1F_ERR_LENGTH    2u
#define WPU_S1F_ERR_TOO_BIG   3u
#define WPU_S1F_ERR_OVERFLOW  4u
/* 0x04 is taken by ERR_OVERFLOW (pre-A2-3684 ABI, unchanged), so
 * NO_STREAM takes the next free code. */
#define WPU_S1F_ERR_NO_STREAM 5u

#define WPU_S1F_MAX_INPUT  4096u
#define WPU_S1F_MAX_OUTPUT 32u

/*
 * Field ownership:
 *   Core 1 (bus) owns in_buf/staging/visible registers, generation,
 *   job_gen, pending_* and bank_assigned_gen/bank_op/bank_len.
 *   Core 0 (worker) owns bank_done_gen, result_gen, worker_ack_gen,
 *   work_out/work_*, and the w_* worker state.
 *   abort_pending is written by Core 1's ISR and cleared by Core 1's
 *   poll; Core 0 reads it only to stop early.
 * Shared handoff fields use __atomic load/store with acquire/release
 * ordering in wpu_a2pico2_slot1_fast.c.
 */
typedef struct {
    /* Core-1 staging and visible register state. */
    uint8_t in_buf[2][WPU_S1F_MAX_INPUT];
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
    /* Core-1 shadow of the open stream algorithm (0 none, 1 CRC32,
     * 2 SHA256): set when an INIT is accepted, cleared by FINAL,
     * CTRL.RESET, or an applied GPIO_RESET abort. Guest-visible
     * ERR_NO_STREAM is decided from this shadow in s1f_begin;
     * the authoritative context lives on Core 0 below, tagged
     * with reset_gen so an abort can never resurrect it. */
    uint8_t stream_op;
    uint32_t devsel_rd;
    uint32_t devsel_wr;
    uint32_t resets;

    /* Core-1 -> Core-0 generation-tagged job handoff. */
    volatile uint32_t generation;
    /* Bumped (atomic) only on reset/abort application, never by
     * s1f_begin: tags Core-0 stream contexts so CTRL.RESET or a
     * GPIO_RESET abort invalidates any open stream even if the
     * abort lands mid-UPDATE on the worker. */
    volatile uint32_t reset_gen;
    volatile uint32_t job_gen;
    uint8_t stage_bank;
    uint8_t pending_start;
    uint8_t pending_bank;
    uint8_t pending_op;
    uint16_t pending_len;
    volatile uint32_t bank_assigned_gen[2];
    volatile uint8_t bank_op[2];
    volatile uint16_t bank_len[2];

    /* Core-0 completion and ISR abort mailbox. */
    volatile uint32_t bank_done_gen[2];
    volatile uint32_t result_gen;
    volatile uint32_t worker_ack_gen;
    volatile uint32_t abort_pending;
    uint8_t work_out[WPU_S1F_MAX_OUTPUT];
    uint16_t work_out_len;
    uint32_t work_result;
    /* A2-3688 (FW-STREAM-01): Core-0 worker error channel. Written
     * before the result_gen release-store, read by Core-1 poll
     * after the matching acquire-load. Nonzero (a WPU_S1F_ERR_*
     * code) makes poll publish ERR|code instead of DONE, so a
     * stream job whose Core-0 context was lost can never present
     * as a clean empty completion. */
    volatile uint32_t work_err;

    /* Core-0 private worker state. */
    uint8_t w_active;
    uint8_t w_bank;
    uint8_t w_op;
    uint16_t w_len;
    uint16_t w_consumed;
    uint32_t w_gen;
    uint32_t w_crc;
    uint32_t w_sha_h[8];
    uint8_t w_sha_buf[64];
    uint8_t w_sha_used;
    uint32_t worker_seen_gen;

    /* A2-3684 Core-0 streaming contexts (independent of the
     * one-shot w_* state above). s_*_reset_gen tags the context
     * with the reset generation at INIT; UPDATE/FINAL are valid
     * only while active and the tag still matches reset_gen. */
    uint8_t w_stream_bad;
    uint8_t s_sha_active;
    uint32_t s_sha_reset_gen;
    uint32_t s_sha_h[8];
    uint8_t s_sha_buf[64];
    uint8_t s_sha_used;
    uint64_t s_sha_len;
    uint8_t s_crc_active;
    uint32_t s_crc_reset_gen;
    uint32_t s_crc;
} wpu_a2pico2_slot1_fast_t;

void wpu_a2pico2_slot1_fast_reset(wpu_a2pico2_slot1_fast_t *f);
void wpu_a2pico2_slot1_fast_write(wpu_a2pico2_slot1_fast_t *f, unsigned reg,
                                  uint8_t val);
uint8_t wpu_a2pico2_slot1_fast_read(wpu_a2pico2_slot1_fast_t *f, unsigned reg);
/* Core 1 maintenance, called with interrupts disabled (or at least not
 * concurrently with irq_abort on the same core): apply a pending
 * reset-abort in the publishing context, hand a pending START to the
 * worker when its input bank is free, and publish DONE/result only if
 * the worker completion generation still matches the live generation. */
void wpu_a2pico2_slot1_fast_poll(wpu_a2pico2_slot1_fast_t *f);
/* Cheap pending-work predicate for the Core-1 hot path (A2-3643):
 * 1 exactly when fast_poll() could change state -- a reset abort is
 * pending, a START awaits handoff to Core 0, or the worker result for
 * the live generation is ready to publish. The bus loop peeks the
 * addr FIFO first and calls poll only when this is set (or the FIFO
 * is empty), keeping the DEVSEL read path free of poll overhead. */
static inline int wpu_a2pico2_slot1_fast_poll_pending(
    const wpu_a2pico2_slot1_fast_t *f)
{
    if (f == NULL)
        return 0;
    if (f->abort_pending != 0u || f->pending_start != 0u)
        return 1;
    return f->computing != 0u && f->status == WPU_S1F_STATUS_BUSY &&
           f->result_gen == f->generation && f->job_gen == f->generation;
}
int wpu_a2pico2_slot1_fast_busy(const wpu_a2pico2_slot1_fast_t *f);
/* ISR-safe reset abort: only bumps the generation and sets the volatile
 * abort flag. Core 1's poll applies the abort; never touches in_buf. */
void wpu_a2pico2_slot1_fast_irq_abort(wpu_a2pico2_slot1_fast_t *f);
/* Core 0 worker: advance the generation-tagged job by at most budget
 * input bytes (0 defaults to 64), or finalize/release it when done or
 * aborted. Returns nonzero when it did work or owns an active job. */
int wpu_a2pico2_slot1_fast_worker_step(wpu_a2pico2_slot1_fast_t *f,
                                       uint16_t budget);

/* One-shot SHA-256 (FIPS 180-4) over a staged buffer; exposed for tests. */
void wpu_s1f_sha256(const uint8_t *msg, uint16_t len, uint8_t out[32]);

#endif
