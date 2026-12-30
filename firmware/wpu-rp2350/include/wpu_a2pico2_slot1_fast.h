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

#include "wpu_res_store.h"
#include "wpu_sd_cache.h"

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
#define WPU_S1F_CAP_RUNTIME 0x20u /* A2-3971 dynamic runtime ABI v1 (RFC #125) */
/* A2-4161 (GH #104 Slice 2): RT_LOAD_CACHED is supported when a
 * wpu_sd_store_ops_t backend is attached AND its cached is_present()
 * reports a card. Bit 6 was reserved in ABI v1.0; older clients ignore
 * unknown CAPS bits. */
#define WPU_S1F_CAP_SD_CACHE 0x40u
/* A2-4180 (GH #102 Slice 2): persistent owner-scoped resource handles
 * (opcodes 0x1C..0x22). Bit 7 was free in ABI v1.0 (bits 0..6 used);
 * advertised together with CAPS bit5 when the dynamic runtime is
 * linked, and older clients ignore unknown CAPS bits. */
#define WPU_S1F_CAP_RES_HANDLES 0x80u
#define WPU_S1F_CAPS \
    (WPU_S1F_CAP_MAILBOX | WPU_S1F_CAP_FIFO | WPU_S1F_CAP_CRC32 | \
     WPU_S1F_CAP_SHA256 | WPU_S1F_CAP_STREAM)
#define WPU_S1F_CAPS_RUNTIME \
    (WPU_S1F_CAPS | WPU_S1F_CAP_RUNTIME | WPU_S1F_CAP_RES_HANDLES)
#define WPU_S1F_CAPS_RUNTIME_SD (WPU_S1F_CAPS_RUNTIME | WPU_S1F_CAP_SD_CACHE)

#define WPU_S1F_STATUS_DONE 0x80u
#define WPU_S1F_STATUS_BUSY 0x40u
#define WPU_S1F_STATUS_ERR  0x20u
#define WPU_S1F_STATUS_CODE_MASK 0x1Fu
/* A2-4003 FW-09: single atomic abort mailbox in abort_pending.
 * 0 = none, 1 = hardware/plain reset, 2 = busy CTRL.CANCEL.
 * Encoding kind and pending in one field removes the TOCTOU
 * between separate pending/status fields. */
#define WPU_S1F_ABORT_NONE   0u
#define WPU_S1F_ABORT_RESET  1u
#define WPU_S1F_ABORT_CANCEL 2u

#define WPU_S1F_CTRL_START 0x80u
#define WPU_S1F_CTRL_CANCEL 0x04u /* A2-3971: abort job/session, keep modules */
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
/* A2-3971 dynamic runtime error codes (RFC #125 section 3.2.2). */
#define WPU_RT_ERR_NO_MODULE    6u
#define WPU_RT_ERR_BAD_STATE    7u
#define WPU_RT_ERR_BAD_OFFSET   8u
#define WPU_RT_ERR_TRUNCATED    9u
#define WPU_RT_ERR_VERIFY       10u
#define WPU_RT_ERR_FUEL         11u
#define WPU_RT_ERR_BOUNDS       12u
#define WPU_RT_ERR_TRAP         13u
#define WPU_RT_ERR_CAP          14u
#define WPU_RT_ERR_CANCELLED    15u
#define WPU_RT_ERR_BAD_PAYLOAD  16u
#define WPU_RT_ERR_UNSUPPORTED  17u
/* A2-4161 (GH #104 Slice 2): RT_LOAD_CACHED cache errors map 1:1 from
 * wpu_sd_status_t; RESULT carries the raw wpu_sd_status_t value. */
#define WPU_RT_ERR_CACHE_NO_CARD 18u
#define WPU_RT_ERR_CACHE_MISS    19u
#define WPU_RT_ERR_CACHE_IO      20u
#define WPU_RT_ERR_CACHE_SIZE    21u
#define WPU_RT_ERR_CACHE_HASH    22u
/* A2-4180 (GH #102 Slice 2): persistent resource-handle errors. They
 * map 1:1 from wpu_res_status_t and occupy the remaining 5-bit STATUS
 * code space 23..31; RESULT carries the raw wpu_res_status_t value as
 * secondary detail. Short WPU_S1F_RT_ERR_* aliases follow. */
#define WPU_RT_ERR_RES_PARAM      23u
#define WPU_RT_ERR_RES_TOO_BIG    24u
#define WPU_RT_ERR_RES_FULL       25u
#define WPU_RT_ERR_RES_STALE      26u
#define WPU_RT_ERR_RES_OWNER      27u
#define WPU_RT_ERR_RES_BOUNDS     28u
#define WPU_RT_ERR_RES_BAD_STATE  29u
#define WPU_RT_ERR_RES_BUSY       30u
#define WPU_RT_ERR_RES_CANCELLED  31u
#define WPU_S1F_RT_ERR_PARAM       WPU_RT_ERR_RES_PARAM
#define WPU_S1F_RT_ERR_RES_PARAM   WPU_RT_ERR_RES_PARAM
#define WPU_S1F_RT_ERR_RES_TOO_BIG WPU_RT_ERR_RES_TOO_BIG
#define WPU_S1F_RT_ERR_RES_FULL    WPU_RT_ERR_RES_FULL
#define WPU_S1F_RT_ERR_RES_STALE   WPU_RT_ERR_RES_STALE
#define WPU_S1F_RT_ERR_RES_OWNER   WPU_RT_ERR_RES_OWNER
#define WPU_S1F_RT_ERR_RES_BOUNDS  WPU_RT_ERR_RES_BOUNDS
#define WPU_S1F_RT_ERR_RES_BAD_STATE WPU_RT_ERR_RES_BAD_STATE
#define WPU_S1F_RT_ERR_RES_BUSY    WPU_RT_ERR_RES_BUSY
#define WPU_S1F_RT_ERR_RES_CANCELLED WPU_RT_ERR_RES_CANCELLED

/* A2-3971 runtime opcodes (RFC #125 section 3.2.1); legacy 1..8 frozen. */
#define WPU_S1F_OP_RT_INFO        0x10u
#define WPU_S1F_OP_RT_LOAD_BEGIN  0x11u
#define WPU_S1F_OP_RT_LOAD_CHUNK  0x12u
#define WPU_S1F_OP_RT_LOAD_END    0x13u
#define WPU_S1F_OP_RT_LOAD_ABORT  0x14u
#define WPU_S1F_OP_RT_EXEC        0x15u
#define WPU_S1F_OP_RT_EXEC_BEGIN  0x16u
#define WPU_S1F_OP_RT_EXEC_CHUNK  0x17u
#define WPU_S1F_OP_RT_EXEC_END    0x18u
#define WPU_S1F_OP_RT_CANCEL      0x19u
#define WPU_S1F_OP_RT_UNLOAD      0x1Au
/* A2-4161: additive cached-load opcode. A2-4180 (GH #102 Slice 2)
 * adds the persistent resource-handle opcodes 0x1C..0x22; reserved
 * 0x23..0x2F stay fail-closed UNSUPPORTED. All payloads are LE. */
#define WPU_S1F_OP_RT_LOAD_CACHED 0x1Bu
#define WPU_S1F_OP_RES_ALLOC  0x1Cu /* [owner,size,kind] -> RESULT=handle */
#define WPU_S1F_OP_RES_WRITE  0x1Du /* [owner,handle,off,data...] -> RESULT=N */
#define WPU_S1F_OP_RES_READ   0x1Eu /* [owner,handle,off,len] -> rt_out */
#define WPU_S1F_OP_RES_FREE   0x1Fu /* [owner,handle] -> RESULT=0 */
#define WPU_S1F_OP_RES_REAP   0x20u /* [owner] -> packed RESULT + 8 B rt_out */
#define WPU_S1F_OP_RES_CANCEL 0x21u /* [owner] -> RESULT=cancelled_count */
#define WPU_S1F_OP_RES_INFO   0x22u /* [owner] -> 32 B LE stats rt_out */

/* A2-4294 (gh#118/gh#99): Slot-1 A2Pico2 GFX ABI v1 command block.
 * Contiguous 0x30..0x38; 0x23..0x2F stay reserved/fail-closed (0x23..0x26
 * remain reserved for #106 Timer) and 0x39..0x3F are reserved/fail-closed.
 * Every GFX command runs on Core 0 through wpu_a2pico2_slot1_gfx.c; Core 1
 * only stages, validates O(1) arguments, publishes BUSY and streams the
 * resulting output bytes through the existing RX FIFO port. Payloads are
 * little-endian; wire layouts and reply formats are documented in
 * include/wpu_a2pico2_slot1_gfx.h. */
#define WPU_S1F_OP_GFX_INFO         0x30u /* [] -> RESULT=ABI, 32 B info */
#define WPU_S1F_OP_GFX_MESH_CREATE  0x31u /* [owner,nv,ne,nt,...] -> RESULT=handle */
#define WPU_S1F_OP_GFX_MESH_BUILTIN 0x32u /* [owner,mesh_id,0,0,0] -> handle */
#define WPU_S1F_OP_GFX_DESTROY      0x33u /* [owner,handle] -> RESULT=0 */
#define WPU_S1F_OP_GFX_BEGIN_FRAME  0x34u /* [bg,frame] -> clear backbuffer */
#define WPU_S1F_OP_GFX_DRAW_WIRE    0x35u /* [owner,mesh,ax,ay,az,color] */
#define WPU_S1F_OP_GFX_DRAW_SOLID   0x36u /* [owner,mesh,ax,ay,az,color,mode,0] */
#define WPU_S1F_OP_GFX_FLUSH_HGR    0x37u /* [page,gap,whole,0] -> spans FIFO */
#define WPU_S1F_OP_GFX_INVALIDATE   0x38u /* [page 0|1|2(all)] */
#define WPU_S1F_OP_GFX_COMMIT       0x39u /* [page, seq u32le] -> RESULT=0 */
#define WPU_S1F_OP_GFX_FIRST        WPU_S1F_OP_GFX_INFO
#define WPU_S1F_OP_GFX_LAST         WPU_S1F_OP_GFX_COMMIT
#define WPU_S1F_OP_GFX_RESERVED_MAX 0x3Fu

/* A2-4294: reply from the Core-0 GFX bridge. `result` is published in the
 * RESULT register; when out_active is set, `out` is a static Core-0-owned
 * buffer retained until the next command/reset, and its out_len bytes are
 * published in OUT_LEN and drained through the FIFO. */
typedef struct {
    uint32_t result;
    const uint8_t *out;
    uint16_t out_len;
    uint8_t out_active;
} wpu_gfx_slot1_reply_t;

/* A2-3971 frozen INFO descriptor values (RFC #125 section 3.1.3). */
#define WPU_RT_SIGNATURE              0x54525057u
#define WPU_RT_ABI_VERSION            0x00000100u
#define WPU_RT_MAX_MODULE_BYTES       4208u
#define WPU_RT_MAX_ARENA_BYTES        65536u
#define WPU_RT_MAX_INSTRUCTION_BUDGET 1000000u
#define WPU_RT_MAX_STACK_ENTRIES      256u
#define WPU_RT_MAX_LOAD_CHUNK_BYTES   4096u
#define WPU_RT_MAX_STREAM_CHUNK_BYTES 4096u
#define WPU_RT_MAX_EXEC_ONESHOT_BYTES 4088u
#define WPU_RT_MAX_OUTPUT_BYTES       4096u
#define WPU_RT_MAX_MODULES            3u
#define WPU_RT_STREAM_WINDOW_BYTES    4096u
#define WPU_RT_FEATURE_FLAGS_V1       0x07u
#define WPU_RT_STAGE_BYTES            4096u
#define WPU_RT_WORKER_QUANTUM         64u
/* A2-4180: persistent resource pool embedded in the fast-plane state
 * (8-byte aligned, never aliases rt_arena). 16 KiB matches the default
 * per-owner/single-allocation ceilings and leaves >390 KiB of RP2350B
 * 520 KiB SRAM after the ~113 KiB fast-plane object. */
#define WPU_RT_RES_POOL_BYTES (16u * 1024u)

#define WPU_S1F_MAX_INPUT  4096u
#define WPU_S1F_MAX_OUTPUT 32u

/*
 * Field ownership:
 *   Core 1 (bus) owns in_buf/staging/visible registers, generation,
 *   job_gen, pending_* and bank_assigned_gen/bank_op/bank_len.
 *   Core 0 (worker) owns bank_done_gen, result_gen, worker_ack_gen,
 *   work_out/work_*, and the w_* worker state.
 *   abort_pending is the single atomic abort mailbox (FW-09):
 *   written by Core 1's ISR / CTRL paths, exchanged to 0 once by
 *   Core 1's poll; Core 0 reads it only to stop early.
 * Shared handoff fields use __atomic load/store with acquire/release
 * ordering in wpu_a2pico2_slot1_fast.c.
 */
/* A2-3971: one published dynamic-runtime module slot (RAM-only,
 * generation-tagged; image storage is firmware-owned, never guest RAM). */
typedef struct {
    uint32_t module_id;
    uint32_t generation; /* rt_gen at publish; stale != live rt_gen */
    uint32_t len;
    uint32_t mem_ceiling;
    uint32_t fuel_budget;
    uint32_t caps;
    uint8_t loaded;
    uint8_t image[WPU_RT_MAX_MODULE_BYTES];
} wpu_rt_slot_t;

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
    /* A2-4003 FW-08: per-bank RT abort-generation snapshots,
     * written by Core 1 alongside bank_op/bank_len at handoff and
     * copied to the Core-0-private w_rt_* fields at worker pickup,
     * so a later bank's handoff can never overwrite an in-flight
     * job's snapshot. */
    volatile uint32_t bank_rt_reset_gen[2];
    volatile uint32_t bank_rt_cancel_gen[2];
    /* A2-4299 (CONC-01, FW-08 GFX parity): monotonic GFX reset
     * generations. Core 1 bumps gfx_reset_gen in the O(1) reset/abort
     * paths and snapshots it into bank_gfx_reset_gen[bank] at handoff
     * before the job_gen release-store. Core 0 copies the snapshot
     * into its private w_gfx_reset_gen at pickup before any
     * worker_ack_gen and reconciles the GFX arena strictly up to that
     * snapshot (never the live counter) before executing the job. */
    volatile uint32_t gfx_reset_gen;
    volatile uint32_t bank_gfx_reset_gen[2];
    /* A2-4305: monotonic pending-GFX-flush invalidation generations.
     * Core 1 bumps gfx_invalidate_gen on CTRL.CANCEL/CTRL.CLEAR, foreign
     * non-GFX START, and GFX command transitions that abandon uncommitted
     * flush output; s1f_try_handoff snapshots it per bank before job_gen
     * release. Core 0 reconciles strictly up to the snapshot via
     * wpu_gfx_slot1_abort_pending_gen(), clearing pending output and
     * invalidating only its pending page shadow. */
    volatile uint32_t gfx_invalidate_gen;
    volatile uint32_t bank_gfx_invalidate_gen[2];

    /* Core-0 completion and ISR abort mailbox. */
    volatile uint32_t bank_done_gen[2];
    volatile uint32_t result_gen;
    volatile uint32_t worker_ack_gen;
    volatile uint32_t abort_pending;
    uint8_t work_out[WPU_S1F_MAX_OUTPUT];
    uint16_t work_out_len;
    uint32_t work_result;
    /* A2-4294: Core-0-staged GFX output, copied to gfx_* by Core-1 poll()
     * only when result_gen matches the live generation. */
    const uint8_t *work_gfx_out;
    uint16_t work_gfx_out_len;
    uint8_t work_gfx_out_active;
    /* Core-1-visible published GFX output (points to the static bridge
     * buffer while gfx_out_active != 0). */
    const uint8_t *gfx_out;
    uint16_t gfx_out_len;
    uint16_t gfx_out_pos;
    uint8_t gfx_out_active;
    /* Core-1 tracking of an uncommitted GFX_FLUSH_HGR batch whose output
     * is pending/undrained (cleared on successful GFX_COMMIT or abort). */
    uint8_t gfx_flush_open;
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

    /* A2-3971 dynamic runtime state (RFC #125). Core-1 owns the
     * scalar control fields between jobs; the Core-0 worker mutates
     * load/session/output state only while executing an RT job
     * through the generation-tagged bank handoff (w_rt marks the
     * in-flight worker job as a runtime command). Reset/cancel
     * invalidation is scalar + generation-tag only: slot images,
     * staging and arena bytes are lazily overwritten, never memset
     * on the bus path. The abort kind lives in abort_pending
     * (WPU_S1F_ABORT_*), consumed by s1f_apply_abort. */
    uint8_t w_rt;
    /* A2-4294: Core-0-private flag marking the handed-off job as GFX ABI.
     * Strong bridge hooks replace the weak stubs in wpu_a2pico2_slot1_fast.c
     * when wpu_a2pico2_slot1_gfx.c is linked. */
    uint8_t w_gfx;
    /* A2-4002/A2-4003 FW-08: Core-0-private copies of this job's
     * per-bank snapshots (bank_rt_*_gen[bank]), copied at worker
     * pickup before any worker_ack_gen acknowledgement. Core 0
     * reconciles rt_seen_* strictly against these values, never
     * against the live counters or another bank's slot, so an
     * abort of the in-flight job itself is never swallowed by its
     * own rt_reconcile_gens() pass. */
    volatile uint32_t w_rt_reset_gen;
    volatile uint32_t w_rt_cancel_gen;
    /* A2-4299: Core-0-private GFX reset snapshot for the in-flight job
     * and highest generation reconciled so far (FW-08 parity). */
    volatile uint32_t w_gfx_reset_gen;
    uint32_t gfx_seen_reset_gen;
    volatile uint32_t w_gfx_invalidate_gen;
    uint32_t gfx_seen_invalidate_gen;
    uint32_t rt_gen;
    wpu_rt_slot_t rt_slots[WPU_RT_MAX_MODULES];
    uint32_t rt_evict_cursor;
    uint8_t rt_load_active;
    uint32_t rt_load_id;
    uint32_t rt_load_total;
    uint32_t rt_load_received;
    uint8_t rt_load_image[WPU_RT_MAX_MODULE_BYTES];
    uint8_t rt_exec_active;
    int8_t rt_exec_slot;
    uint32_t rt_exec_max_out;
    uint32_t rt_exec_fuel_left;
    uint32_t rt_total_in;
    uint32_t rt_chunk_count;
    uint8_t rt_arena[WPU_RT_MAX_ARENA_BYTES];
    /* Core-1-visible published output (FIFO reads drain rt_out only
     * while rt_out_active). Written solely by Core-1 poll() from the
     * Core-0 staged work_rt_out_* pair gated by result_gen, or
     * cleared by Core-1 control paths -- never by Core 0 (A2-4001
     * FW-02). */
    uint8_t rt_out[WPU_RT_MAX_OUTPUT_BYTES];
    uint16_t rt_out_len;
    uint16_t rt_out_pos;
    uint8_t rt_out_active;
    /* A2-4001 FW-02: monotonic abort generations bumped atomically
     * by Core 1 (plain RESET/IRQ vs CANCEL/CLEAR-idle); reconciled
     * by Core 0 at the start of the next RT job (rt_seen_* are
     * Core-0 private). Core 1 never mutates the rt_load or
     * rt_exec fields again, so an in-flight job cannot be torn. */
    volatile uint32_t rt_reset_gen;
    volatile uint32_t rt_cancel_gen;
    uint32_t rt_seen_reset_gen;
    uint32_t rt_seen_cancel_gen;
    /* Core-0 staged per-job output publish (FW-02/FW-03): reset at
     * every RT job start, set only by a successful EXEC/EXEC_END,
     * copied to rt_out_* by poll() on a matching result_gen. */
    uint16_t work_rt_out_len;
    uint8_t work_rt_out_active;
    /* A2-4161 (GH #104 Slice 2): attached Core-0 SD store backend and
     * cached card presence for the Core-1-read CAPS bit. Core 0 writes
     * these at attach/refresh and runs all store callbacks; Core 1 only
     * atomic-loads sd_present and never invokes SD/FatFs I/O. */
    const wpu_sd_store_ops_t *sd_store;
    volatile uint8_t sd_present;
    /* A2-4180 (GH #102 Slice 2): Core-0 persistent owner-scoped
     * resource store with its own static backing pool. Never aliases
     * rt_arena; only Core 0 initializes, mutates and scrubs it.
     * res_reset_epoch_hint carries the previous store epoch across a
     * full struct reset so the next Core-0 init continues the monotonic
     * epoch instead of reviving stale handles. */
    uint32_t res_reset_epoch_hint;
    wpu_res_store_t res_store;
    _Alignas(WPU_RES_POOL_ALIGN) uint8_t res_pool[WPU_RT_RES_POOL_BYTES];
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
/* A2-4294: weak GFX bridge hooks (strong definitions in
 * wpu_a2pico2_slot1_gfx.c). Fast-plane-only builds keep the weak stubs so
 * GFX opcodes fail closed with ERR|UNSUPPORTED and reset hooks are no-ops. */
int wpu_gfx_slot1_available(void);
uint8_t wpu_gfx_slot1_valid_args(uint8_t op, const uint8_t *payload,
                                 uint32_t len);
uint8_t wpu_gfx_slot1_exec(uint8_t op, const uint8_t *payload, uint32_t len,
                          wpu_gfx_slot1_reply_t *reply);
void wpu_gfx_slot1_request_reset(void);
int wpu_gfx_slot1_reconcile(void);
int wpu_gfx_slot1_reconcile_gen(uint32_t reset_gen);
int wpu_gfx_slot1_abort_pending_gen(uint32_t invalidate_gen);
void wpu_gfx_slot1_on_reset(void);
/* Core 0 worker: advance the generation-tagged job by at most budget
 * input bytes (0 defaults to 64), or finalize/release it when done or
 * aborted. Returns nonzero when it did work or owns an active job. */
int wpu_a2pico2_slot1_fast_worker_step(wpu_a2pico2_slot1_fast_t *f,
                                       uint16_t budget);

/* A2-3971 dynamic runtime (src/wpu_rt_fast.c). All four are linked
 * into every SRCS build; strong definitions there reference the
 * wpu-runtime verifier/VM through weak symbols, so a binary that
 * does not link wpu_verify/wpu_vm_exec_fuel reports unavailable and
 * fails every RT command closed with WPU_RT_ERR_UNSUPPORTED.
 * wpu_rt_fast_exec runs on the Core-0 worker path over the handed-off
 * staged bank, sets work_result/rt_out_* and returns the STATUS
 * error code to publish (WPU_S1F_ERR_OK for DONE). */
int wpu_rt_fast_available(void);
uint32_t wpu_rt_fast_info(uint32_t selector);
uint8_t wpu_rt_fast_exec(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                         const uint8_t *payload, uint32_t len);
void wpu_rt_fast_on_reset(wpu_a2pico2_slot1_fast_t *f);
void wpu_rt_fast_idle_cleanup(wpu_a2pico2_slot1_fast_t *f);
/* A2-4161 (GH #104 Slice 2): attach/detach a Core-0 SD store backend
 * (NULL detaches), refresh the cached card-presence on Core 0, and the
 * live state-aware CAPS value (safe on Core 1: reads cached sd_present,
 * never calls store callbacks). */
void wpu_rt_fast_attach_sd(wpu_a2pico2_slot1_fast_t *f,
                           const wpu_sd_store_ops_t *ops);
int wpu_rt_fast_sd_present_refresh(wpu_a2pico2_slot1_fast_t *f);
uint8_t wpu_rt_fast_caps(const wpu_a2pico2_slot1_fast_t *f);
/* Live CAPS value: bit5+bit7 only when the runtime is actually linked. */
static inline uint8_t wpu_a2pico2_slot1_fast_caps(void)
{
    return (uint8_t)(WPU_S1F_CAPS |
                     (wpu_rt_fast_available()
                          ? (WPU_S1F_CAP_RUNTIME |
                             WPU_S1F_CAP_RES_HANDLES)
                          : 0u));
}
/* State-aware live CAPS: adds bit6 only when the runtime is linked, a
 * backend is attached, cached card presence is 1, and sd_cache linked. */
static inline uint8_t wpu_a2pico2_slot1_fast_caps_for(
    const wpu_a2pico2_slot1_fast_t *f)
{
    return wpu_rt_fast_caps(f);
}

/* One-shot SHA-256 (FIPS 180-4) over a staged buffer; exposed for tests. */
void wpu_s1f_sha256(const uint8_t *msg, uint16_t len, uint8_t out[32]);

#endif
