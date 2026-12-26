/*
 * a2fpga_proactive_fs.h -- host-verified prototype of the sequential FS
 * read-buffer snoop session for the A2FPGA proactive engine (A2-3771).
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
 * The prototype is transport-agnostic: it links against the real SDK and
 * host model in test/test_a2fpga_proactive_fs.c and drives the same SDK
 * entry points an eventual maux/kernel caller would use.  It never
 * writes the snooped buffer or any card register other than the existing
 * ownership/ARM controls.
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
    int      last_sdk;       /* last SDK result code for diagnostics */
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

#ifdef __cplusplus
}
#endif

#endif /* A2FPGA_PROACTIVE_FS_H */
