/*
 * a2fpga_proactive_fs.h -- production sequential FS read-buffer snoop
 * session for the A2FPGA proactive engine (A2-3771 prototype, A2-3786
 * production wc -l + CRC-32).
 *
 * The Wozix read path fills one 512-byte RAM buffer once per disk block
 * and hands that buffer to a consumer.  The passive engine already knows
 * how to chain those windows (A2-3689 ARM_CONTINUE), carrying CRC32 and
 * the 32-bit TOTAL byte count while restarting the per-window dirty
 * bitmap and WRITTEN/MOVED counters.  This layer adds the three pieces
 * the filesystem boundary must make explicit:
 *
 *   1. Ownership.  Every session names a non-zero 16-bit owner token
 *      (e.g. pid/fd/lease packed by the kernel).  The session derives the
 *      card IDTAG from owner+generation and refuses continue/finish from
 *      any other owner; a mismatch aborts (DISARM) the card rather than
 *      letting a late writer complete someone else's chain.
 *
 *   2. Generation.  Every session names a non-zero generation tag.  A
 *      reused owner with a new generation gets a new IDTAG, so an old
 *      caller cannot continue or finish the new session.  The engine's
 *      own EPOCH/ARM_CONTINUE checks remain the hardware backstop.
 *
 *   3. Bank coherence.  The session pins an explicit A2F_PRO_BANK_* value
 *      (never UNKNOWN) and programs it through the SDK before ARM.  The
 *      kernel's signalled bank-switch hook calls
 *      a2f_pro_fs_snoop_bank_hook(): a different bank during an active
 *      session aborts fail-closed; an unsignalled softswitch change is
 *      still the documented hazard the engine cannot infer from a 16-bit
 *      address.
 *
 * The layer is transport-agnostic: it links against the real SDK and
 * host model in test/test_a2fpga_proactive_fs.c and drives the same SDK
 * entry points an eventual maux/kernel caller would use.  It never
 * writes the snooped buffer or any card register other than the existing
 * ownership/ARM controls.
 *
 * A2-3786 production additions:
 *
 *   4. Production wc -l + CRC-32: a2f_pro_fs_snoop_begin_ex() can
 *      accept an absent/disabled card or an ARM refusal and arm a
 *      software-fallback session (allow_sw != 0).  a2f_pro_fs_snoop_observe()
 *      streams each completed window into the fallback CRC-32/NL state in
 *      that mode and is a zero-cost no-op on the hardware path.
 *      a2f_pro_fs_snoop_finish_wc_crc() retrieves CRC32, raw $0A line
 *      count and cumulative bytes under the guarded multi-reducer readback
 *      and verifies TOTAL/window count before returning; any hardware
 *      fault zeroes the output and returns A2F_PRO_FS_ERR_FALLBACK so the
 *      caller can rerun the same source through the software path.
 *
 *   5. IRQ safety: a2f_pro_fs_snoop_set_irq_guard() installs optional
 *      critical-section callbacks around every card-register sequence
 *      (never across the snooped window stores).  Even without callbacks
 *      the guarded readback detects an ISR that mutates the window, bank
 *      or card between readback bytes; an ISR bank switch must still call
 *      the signalled bank hook.
 */
#ifndef A2FPGA_PROACTIVE_FS_H
#define A2FPGA_PROACTIVE_FS_H

#include <stdint.h>

#include "a2fpga_proactive_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Result codes (0 = OK). */
#define A2F_PRO_FS_OK          0
#define A2F_PRO_FS_ERR_ARG    (-1)
#define A2F_PRO_FS_ERR_STATE  (-2)
#define A2F_PRO_FS_ERR_OWNER  (-3)
#define A2F_PRO_FS_ERR_GEN    (-4)
#define A2F_PRO_FS_ERR_BANK   (-5)
#define A2F_PRO_FS_ERR_SDK    (-6)
#define A2F_PRO_FS_ERR_VERIFY (-7)
#define A2F_PRO_FS_ERR_FALLBACK (-8) /* HW phase failed: rerun in SW mode */
/* gh#52 line-index outcomes that are fallbacks, not session faults: the
 * count reducer remains valid and the caller rescans the buffer. */
#define A2F_PRO_FS_LINE_OVERFLOW    1
#define A2F_PRO_FS_LINE_UNSUPPORTED 2

typedef void (*a2f_pro_fs_irq_lock_fn)(void *ctx);
typedef void (*a2f_pro_fs_irq_unlock_fn)(void *ctx);

typedef struct {
    uint32_t crc32;          /* IEEE CRC-32 final digest */
    uint32_t lines;          /* count of raw $0A bytes (wc -l) */
    uint32_t bytes;          /* cumulative bytes across all windows */
    uint16_t windows;        /* windows accepted in this chain */
    uint8_t  via_hw;         /* 1 = hardware, 0 = fail-closed SW fallback */
    uint8_t  reserved;
} a2f_pro_fs_wc_crc_t;

typedef struct {
    a2f_pro_sdk_t *pro;      /* card client this session owns */
    uint16_t owner;          /* explicit exclusive owner token (non-zero) */
    uint8_t  generation;     /* explicit session generation (non-zero) */
    uint8_t  idtag;          /* derived card identity tag for owner+gen */
    uint8_t  bank;           /* declared bank identity (not UNKNOWN) */
    uint16_t base;           /* current window base */
    uint16_t len;            /* current window length */
    uint32_t expected;       /* cumulative bytes accepted across windows */
    uint16_t windows;        /* successfully armed windows in this chain */
    uint8_t  active;         /* 1 between begin() and finish()/failure */
    uint8_t  failed;         /* sticky fail-closed marker */
    uint8_t  sw_mode;        /* 1 = software fallback owns this session */
    uint16_t sw_observed;    /* windows streamed through observe() in SW */
    uint8_t  lock_depth;     /* IRQ guard nesting depth */
    int      last_sdk;       /* last SDK result code for diagnostics */
    uint32_t sw_crc;         /* running pre-final-xor software CRC state */
    uint32_t sw_lines;       /* fallback raw $0A count */
    uint32_t sw_bytes;       /* fallback cumulative bytes observed */
    a2f_pro_fs_irq_lock_fn irq_lock;
    a2f_pro_fs_irq_unlock_fn irq_unlock;
    void *irq_ctx;
    /* gh#52 line-index telemetry for this session */
    uint32_t line_hits;         /* windows with a returned offset index */
    uint32_t line_overflows;    /* windows whose >16 newlines fell back */
    uint32_t line_unsupported;  /* windows >512 B that fell back */
    uint32_t offsets_returned;  /* offsets returned to the consumer */
    uint32_t line_slots_unused; /* unused capacity slots on hits */
} a2f_pro_fs_snoop_t;

/* Zero-initialize a session object before its first begin(). */
void a2f_pro_fs_snoop_reset(a2f_pro_fs_snoop_t *ss);

/* Arm the first read-buffer window [base, base+len-1] for `owner`/
 * `generation` in `bank`.  Programs the bank identity and IDTAG before
 * ARM.  Returns A2F_PRO_FS_ERR_ARG for zero/unknown identity or an
 * out-of-contract window; A2F_PRO_FS_ERR_SDK (with last_sdk set) when
 * the card is absent or refuses the arm. */
int a2f_pro_fs_snoop_begin(a2f_pro_fs_snoop_t *ss, a2f_pro_sdk_t *pro,
                           uint16_t owner, uint8_t generation, uint8_t bank,
                           uint16_t base, uint16_t len);

/* A2-3786 production begin with explicit fail-closed software fallback.
 * allow_sw == 0 is identical to a2f_pro_fs_snoop_begin (strict hardware).
 * allow_sw != 0 enters sw_mode when the card is absent/offload-disabled or
 * the first ARM is refused; the caller then fills each window normally
 * and calls a2f_pro_fs_snoop_observe() after each fill. */
int a2f_pro_fs_snoop_begin_ex(a2f_pro_fs_snoop_t *ss, a2f_pro_sdk_t *pro,
                              uint16_t owner, uint8_t generation,
                              uint8_t bank, uint16_t base, uint16_t len,
                              uint8_t allow_sw);

/* Install/clear optional IRQ critical-section callbacks (both NULL clears).
 * Callbacks bracket every card-register sequence, never the window fills.
 * Returns ERR_ARG if only one callback is supplied or ss is NULL. */
int a2f_pro_fs_snoop_set_irq_guard(a2f_pro_fs_snoop_t *ss,
                                   a2f_pro_fs_irq_lock_fn lock,
                                   a2f_pro_fs_irq_unlock_fn unlock,
                                   void *ctx);

/* Stream one completed window buffer into the software-fallback state
 * (CRC32 + raw $0A count + bytes).  In hardware mode this is a no-op with
 * no buffer read (the passive engine already snooped the stores). */
int a2f_pro_fs_snoop_observe(a2f_pro_fs_snoop_t *ss, const uint8_t *buf,
                             uint16_t len);

/* Continue the chain into the next read-buffer window.  The caller must
 * pass the same owner and generation; the live SDK bank must still equal
 * the session's declared bank.  Any mismatch or SDK refusal aborts the
 * session fail-closed. */
int a2f_pro_fs_snoop_continue(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                              uint8_t generation, uint16_t base,
                              uint16_t len);

/* Kernel signalled-bank-switch hook.  While a session is active a
 * different bank aborts it (ERR_BANK); when idle it updates the SDK's
 * declared bank for the next begin(). */
int a2f_pro_fs_snoop_bank_hook(a2f_pro_fs_snoop_t *ss, uint8_t new_bank);

/* Finish the chain, query the cumulative hardware digest/dirty bitmap
 * and TOTAL count, and verify TOTAL == the bytes of every armed window
 * (and that the SDK saw the same number of windows).  On success the
 * result is hardware-only (via_hw == 1) and the card is disarmed to
 * release ownership.  Any fault/ownership/size mismatch clears the
 * output digest/bitmap/TOTAL and fails closed. */
int a2f_pro_fs_snoop_finish(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                            uint8_t generation, const uint8_t *buf,
                            uint32_t *crc,
                            uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                            uint8_t *via_hw, uint32_t *total);

/* A2-3786 production wc -l + CRC-32 finish.  In hardware mode performs
 * the guarded CRC/NL/TOTAL readback (optional dirty bitmap for the final
 * window), verifies TOTAL and window count, disarms ownership and returns
 * via_hw == 1.  In sw_mode verifies every window was observed and returns
 * the identical digest/line count with via_hw == 0.  On any fault result
 * (and optional dirty) is zeroed; hardware faults return
 * A2F_PRO_FS_ERR_FALLBACK with last_sdk set so the caller can rerun the
 * same source in software.  Owner/generation/bank/state faults return
 * their specific codes and also leave the result zeroed. */
int a2f_pro_fs_snoop_finish_wc_crc(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                                   uint8_t generation,
                                   a2f_pro_fs_wc_crc_t *result,
                                   uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS]);

/* Explicit owner invalidation (e.g. an ISR/owner hook that touched the
 * card or bank): disarms a live card fail-closed and marks the session
 * failed so no later continue/finish can report a stale result. */
int a2f_pro_fs_snoop_invalidate(a2f_pro_fs_snoop_t *ss);

/* gh#52: fetch the speculative bounded newline-offset index for the
 * current committed window of an active session.  Checks owner,
 * generation and bank exactly like continue/finish; ownership/bank/
 * generation mismatch aborts fail-closed.  A partial window returns
 * A2F_PRO_FS_ERR_STATE without aborting; overflow/unsupported return
 * the positive A2F_PRO_FS_LINE_* fallback codes and keep the session
 * alive so the caller can scan the buffer and continue/finish. */
int a2f_pro_fs_snoop_line_index(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                                uint8_t generation,
                                a2f_pro_sdk_line_index_t *out);

/* gh#52 clean software fallback: collect every $0A offset in [0,len)
 * into offsets[0..capacity-1].  On return *count is the total number of
 * newlines found; OK means all offsets fit, LINE_OVERFLOW means the
 * caller's buffer was too small (the first capacity offsets are
 * filled) and offsets must be handled/reallocated fail-closed. */
int a2f_pro_fs_line_scan(const uint8_t *buf, uint16_t len,
                         uint16_t *offsets, uint16_t capacity,
                         uint16_t *count);

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_PROACTIVE_FS_H */
