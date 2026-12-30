/* wpu_a2pico2_slot1_fast.c - armed Slot-1 fast plane (A2-3627/A2-3630).
 *
 * Core-1 bus side and Core-0 worker side share this structure through
 * generation-tagged fields. Core 1 never hashes and never bulk-clears
 * in_buf; Core 0 never touches the visible status/result registers
 * until Core 1 publishes them after a matching generation check. */
#include "wpu_a2pico2_slot1_fast.h"

#include <string.h>

/* Self-contained CRC-32 (IEEE reflected) so every SRCS link resolves. */
static uint32_t s1f_crc32_update(uint32_t crc, const uint8_t *buf, uint16_t len)
{
    uint16_t i;
    int bit;
    for (i = 0; i < len; i++) {
        crc ^= buf[i];
        for (bit = 0; bit < 8; bit++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return crc;
}

/* A2-3971: weak runtime stubs. Strong definitions live in
 * wpu_rt_fast.c (linked via SRCS); binaries that compile this file
 * alone (slot1 sim) fail RT commands closed UNSUPPORTED and never
 * advertise CAPS bit5. */
int wpu_rt_fast_available(void) __attribute__((weak));
int wpu_rt_fast_available(void) { return 0; }
uint32_t wpu_rt_fast_info(uint32_t selector) __attribute__((weak));
uint32_t wpu_rt_fast_info(uint32_t selector) { (void)selector; return 0u; }
uint8_t wpu_rt_fast_exec(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                         const uint8_t *payload, uint32_t len)
    __attribute__((weak));
uint8_t wpu_rt_fast_exec(wpu_a2pico2_slot1_fast_t *f, uint8_t op,
                         const uint8_t *payload, uint32_t len)
{
    (void)f; (void)op; (void)payload; (void)len;
    return WPU_RT_ERR_UNSUPPORTED;
}
void wpu_rt_fast_on_reset(wpu_a2pico2_slot1_fast_t *f) __attribute__((weak));
void wpu_rt_fast_on_reset(wpu_a2pico2_slot1_fast_t *f) { (void)f; }
void wpu_rt_fast_idle_cleanup(wpu_a2pico2_slot1_fast_t *f)
    __attribute__((weak));
void wpu_rt_fast_idle_cleanup(wpu_a2pico2_slot1_fast_t *f) { (void)f; }
void wpu_rt_fast_attach_sd(wpu_a2pico2_slot1_fast_t *f,
                           const wpu_sd_store_ops_t *ops)
    __attribute__((weak));
void wpu_rt_fast_attach_sd(wpu_a2pico2_slot1_fast_t *f,
                           const wpu_sd_store_ops_t *ops)
{
    (void)f;
    (void)ops;
}
int wpu_rt_fast_sd_present_refresh(wpu_a2pico2_slot1_fast_t *f)
    __attribute__((weak));
int wpu_rt_fast_sd_present_refresh(wpu_a2pico2_slot1_fast_t *f)
{
    (void)f;
    return 0;
}
uint8_t wpu_rt_fast_caps(const wpu_a2pico2_slot1_fast_t *f)
    __attribute__((weak));
uint8_t wpu_rt_fast_caps(const wpu_a2pico2_slot1_fast_t *f)
{
    (void)f;
    return wpu_a2pico2_slot1_fast_caps();
}

/* A2-4294: weak GFX bridge hooks. Strong definitions live in
 * wpu_a2pico2_slot1_gfx.c when the portable gfx core is linked into the
 * Slot-1 image; fast-plane-only builds fail GFX opcodes closed. */
int wpu_gfx_slot1_available(void) __attribute__((weak));
int wpu_gfx_slot1_available(void) { return 0; }
uint8_t wpu_gfx_slot1_valid_args(uint8_t op, const uint8_t *payload,
                                 uint32_t len) __attribute__((weak));
uint8_t wpu_gfx_slot1_valid_args(uint8_t op, const uint8_t *payload,
                                 uint32_t len)
{
    (void)op; (void)payload; (void)len;
    return WPU_RT_ERR_UNSUPPORTED;
}
uint8_t wpu_gfx_slot1_exec(uint8_t op, const uint8_t *payload, uint32_t len,
                          wpu_gfx_slot1_reply_t *reply) __attribute__((weak));
uint8_t wpu_gfx_slot1_exec(uint8_t op, const uint8_t *payload, uint32_t len,
                          wpu_gfx_slot1_reply_t *reply)
{
    (void)op; (void)payload; (void)len;
    if (reply != NULL)
        memset(reply, 0, sizeof *reply);
    return WPU_RT_ERR_UNSUPPORTED;
}
void wpu_gfx_slot1_request_reset(void) __attribute__((weak));
void wpu_gfx_slot1_request_reset(void) { }
int wpu_gfx_slot1_reconcile(void) __attribute__((weak));
int wpu_gfx_slot1_reconcile(void) { return 0; }
int wpu_gfx_slot1_reconcile_gen(uint32_t reset_gen) __attribute__((weak));
int wpu_gfx_slot1_reconcile_gen(uint32_t reset_gen)
{
    (void)reset_gen;
    return 0;
}
int wpu_gfx_slot1_abort_pending_gen(uint32_t invalidate_gen)
    __attribute__((weak));
int wpu_gfx_slot1_abort_pending_gen(uint32_t invalidate_gen)
{
    (void)invalidate_gen;
    return 0;
}
void wpu_gfx_slot1_on_reset(void) __attribute__((weak));
void wpu_gfx_slot1_on_reset(void) { }

static void s1f_sha256_block(uint32_t h[8], const uint8_t *p);
static const uint32_t s1f_h0[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                                  0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};

/* --- cross-core helpers ----------------------------------------------- */
static uint32_t s1f_gen_load(const wpu_a2pico2_slot1_fast_t *f)
{
    return __atomic_load_n(&f->generation, __ATOMIC_ACQUIRE);
}

/* Core 1 is the only writer of generation (normal context with IRQs
 * masked, or the reset ISR); Core 0 only loads it. */
static uint32_t s1f_gen_bump(wpu_a2pico2_slot1_fast_t *f)
{
    /* Atomic RMW so an ISR abort and a normal-context bump cannot lose
     * an increment if a host caller or future wrapper does not mask. */
    uint32_t g = __atomic_add_fetch(&f->generation, 1u, __ATOMIC_ACQ_REL);
    if (g == 0u)
        g = __atomic_add_fetch(&f->generation, 1u, __ATOMIC_ACQ_REL);
    return g;
}

static int s1f_abort_requested(const wpu_a2pico2_slot1_fast_t *f)
{
    return __atomic_load_n(&f->abort_pending, __ATOMIC_ACQUIRE) != 0u;
}

/* A2-3684: reset/abort generation for stream contexts. Bumped only
 * when an abort is applied (Core-1 context); never by s1f_begin. */
static uint32_t s1f_reset_gen_load(const wpu_a2pico2_slot1_fast_t *f)
{
    return __atomic_load_n(&f->reset_gen, __ATOMIC_ACQUIRE);
}

static void s1f_reset_gen_bump(wpu_a2pico2_slot1_fast_t *f)
{
    uint32_t g = __atomic_add_fetch(&f->reset_gen, 1u, __ATOMIC_ACQ_REL);
    if (g == 0u)
        (void)__atomic_add_fetch(&f->reset_gen, 1u, __ATOMIC_ACQ_REL);
}

static int s1f_bank_free(const wpu_a2pico2_slot1_fast_t *f, uint8_t bank)
{
    uint32_t assigned =
        __atomic_load_n(&f->bank_assigned_gen[bank], __ATOMIC_RELAXED);
    uint32_t done =
        __atomic_load_n(&f->bank_done_gen[bank], __ATOMIC_ACQUIRE);
    return assigned == done;
}

/* Clear scalar control state only. in_buf is never touched here: CTRL
 * RESET must stay O(1) on the bus-servicing core (A2-3630 BUS-01). */
static void s1f_clear_control(wpu_a2pico2_slot1_fast_t *f)
{
    f->in_staged = 0;
    f->in_len = 0;
    f->out_len = 0;
    f->out_pos = 0;
    f->result = 0;
    f->last_ctrl = 0;
    f->status = 0;
    f->op = 0;
    f->computing = 0;
    f->pending_start = 0;
    f->pending_bank = 0;
    f->pending_op = 0;
    f->pending_len = 0;
    f->stream_op = 0; /* no open stream survives control clear */
    f->rt_out_len = 0;
    f->rt_out_pos = 0;
    f->rt_out_active = 0; /* scalar only; buffers lazily overwritten */
    f->gfx_out = NULL;
    f->gfx_out_len = 0;
    f->gfx_out_pos = 0;
    f->gfx_out_active = 0;
    f->gfx_flush_open = 0;
    /* job_gen is intentionally left for the worker to acknowledge and
     * release its bank; try_handoff waits for worker_ack_gen before it
     * overwrites job_gen with a newer generation (no orphaned bank). */
}

/* A2-4001 FW-02: Core 1 bumps monotonic RT abort generations
 * atomically; Core 0 reconciles them at the next RT job start.
 * Core 1 must never mutate runtime slot/load/exec state directly:
 * a Core-0 job may be mid-exec (the arena/slot it is using), and
 * tearing that state under it produced rt_slots[-1] indexing and
 * post-abort resurrection. The worker's generation gate already
 * discards the aborted job's result, and reconciliation on the
 * next job invalidates anything it published. */
static void s1f_rt_gen_bump(volatile uint32_t *counter)
{
    uint32_t g = __atomic_add_fetch(counter, 1u, __ATOMIC_ACQ_REL);
    if (g == 0u)
        (void)__atomic_add_fetch(counter, 1u, __ATOMIC_ACQ_REL);
}

static void s1f_rt_request_reset(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_rt_gen_bump(&f->rt_reset_gen);
}

static void s1f_rt_request_cancel(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_rt_gen_bump(&f->rt_cancel_gen);
}

/* A2-4299 (CONC-01, FW-08 GFX parity): monotonic GFX reset generation
 * and per-snapshot reconciliation helper. Core 1 bumps gfx_reset_gen in
 * s1f_apply_abort() and the reset ISR; s1f_try_handoff() snapshots it
 * per bank before job_gen release. Core 0 reconciles strictly up to a
 * snapshot (never the live counter for an in-flight job). */
static uint32_t s1f_gfx_reset_gen_load(const wpu_a2pico2_slot1_fast_t *f)
{
    return __atomic_load_n(&f->gfx_reset_gen, __ATOMIC_ACQUIRE);
}

static void s1f_gfx_request_reset(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_rt_gen_bump(&f->gfx_reset_gen);
}

static int s1f_gfx_gen_newer(uint32_t target, uint32_t seen)
{
    return target != seen && (int32_t)(target - seen) > 0;
}

static int s1f_gfx_reconcile_to(wpu_a2pico2_slot1_fast_t *f,
                                uint32_t target)
{
    int did;

    if (target == 0u ||
        !s1f_gfx_gen_newer(target, f->gfx_seen_reset_gen))
        return 0;
    did = wpu_gfx_slot1_reconcile_gen(target);
    f->gfx_seen_reset_gen = target;
    return did;
}

/* A2-4305: monotonic pending-GFX-flush invalidation generation. */
static uint32_t s1f_gfx_invalidate_gen_load(
    const wpu_a2pico2_slot1_fast_t *f)
{
    return __atomic_load_n(&f->gfx_invalidate_gen, __ATOMIC_ACQUIRE);
}

static void s1f_gfx_request_invalidate(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_rt_gen_bump(&f->gfx_invalidate_gen);
}

static void s1f_gfx_invalidate_pending(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_gfx_request_invalidate(f);
    f->gfx_flush_open = 0u;
}

static int s1f_gfx_invalidate_to(wpu_a2pico2_slot1_fast_t *f,
                                 uint32_t target)
{
    int did;

    if (target == 0u ||
        !s1f_gfx_gen_newer(target, f->gfx_seen_invalidate_gen))
        return 0;
    did = wpu_gfx_slot1_abort_pending_gen(target);
    f->gfx_seen_invalidate_gen = target;
    return did;
}

/* Apply an abort in the context that owns publication. */
static void s1f_apply_abort(wpu_a2pico2_slot1_fast_t *f)
{
    uint32_t kind;

    /* A2-4003 FW-09: abort_pending is the single atomic mailbox
     * (0 none, 1 reset, 2 cancel). Exchange it to 0 exactly once
     * and dispatch from the returned value: a hardware-reset IRQ
     * preempting below unconditionally stores ABORT_RESET into
     * the now-empty mailbox and survives for the next poll, and
     * a busy CTRL.CANCEL can only CAS 0->ABORT_CANCEL, so it can
     * never overwrite a pending reset. No trailing clear. */
    kind = __atomic_exchange_n(&f->abort_pending, WPU_S1F_ABORT_NONE,
                               __ATOMIC_ACQ_REL);
    /* Invalidate Core-0 stream contexts by generation tag before
     * dropping the Core-1 shadow: an UPDATE in flight on Core 0
     * may be partially absorbed, but its tag no longer matches. */
    s1f_reset_gen_bump(f);
    s1f_clear_control(f);
    /* A2-3971/A2-4001 FW-02: a plain reset generation-invalidates
     * modules and discards load/session; a pending CTRL.CANCEL
     * preserves published modules and publishes ERR|CANCELLED
     * (RFC section 3.4.3). Both are now requests reconciled by
     * Core 0 (wpu_rt_fast_on_reset / idle_cleanup semantics run
     * on the worker), never direct Core-1 mutation. */
    if (kind == WPU_S1F_ABORT_CANCEL) {
        s1f_rt_request_cancel(f);
        /* A2-4305: a cancelled in-flight/pending GFX_FLUSH_HGR must never
         * leave an uncommitted shadow; bump the pending-invalidation gen. */
        s1f_gfx_invalidate_pending(f);
        f->status = (uint8_t)(WPU_S1F_STATUS_ERR | WPU_RT_ERR_CANCELLED);
    } else {
        /* ABORT_RESET (and the unreachable 0 from a direct
         * synchronous CTRL.RESET apply, which stores ABORT_RESET
         * before calling here): plain reset, idle STATUS=0x00. */
        s1f_rt_request_reset(f);
        /* A2-4299 (CONC-01): bump the monotonic GFX reset generation
         * (O(1) atomic) instead of setting a single global pending
         * flag. Handoff snapshots it per bank so a post-reset job
         * reconciles exactly its reset generation before executing
         * and can never be wiped by a following worker step. */
        s1f_gfx_request_reset(f);
    }
    f->resets++;
    /* No trailing abort_pending clear (FW-09): pending was consumed
     * once at entry, so an IRQ that preempted this pass stays
     * pending for the next poll and its rt_reset_gen bump (made
     * directly in the ISR) is never lost. */
}

static void s1f_fail(wpu_a2pico2_slot1_fast_t *f, uint8_t code)
{
    if (f->gfx_flush_open)
        s1f_gfx_invalidate_pending(f);
    f->status = (uint8_t)(WPU_S1F_STATUS_ERR | (code & WPU_S1F_STATUS_CODE_MASK));
    f->computing = 0;
    f->pending_start = 0;
    f->result = 0;
    f->out_len = 0;
    f->out_pos = 0;
    f->rt_out_len = 0;
    f->rt_out_pos = 0;
    f->rt_out_active = 0; /* no partial output drainable on ERR */
    f->gfx_out = NULL;
    f->gfx_out_len = 0;
    f->gfx_out_pos = 0;
    f->gfx_out_active = 0;
}

/* Hand an accepted START to Core 0 once its input bank is not owned by
 * the worker anymore. O(1), no blocking: if the bank is still busy the
 * pending START is retried by poll(). */
static void s1f_try_handoff(wpu_a2pico2_slot1_fast_t *f)
{
    uint8_t bank;
    uint32_t gen, old;

    if (!f->computing || !f->pending_start)
        return;
    gen = s1f_gen_load(f);
    old = __atomic_load_n(&f->job_gen, __ATOMIC_ACQUIRE);
    if (old == gen)
        return; /* this generation is already handed off */
    if (old != 0u) {
        /* A previous generation was handed off and superseded. Wait for
         * Core 0 to release its bank and acknowledge that generation
         * before replacing job_gen (prevents an orphaned busy bank). */
        if (__atomic_load_n(&f->worker_ack_gen, __ATOMIC_ACQUIRE) != old)
            return;
    }
    bank = f->pending_bank;
    if (!s1f_bank_free(f, bank))
        return;
    __atomic_store_n(&f->bank_op[bank], f->pending_op, __ATOMIC_RELAXED);
    __atomic_store_n(&f->bank_len[bank], f->pending_len, __ATOMIC_RELAXED);
    __atomic_store_n(&f->bank_assigned_gen[bank], gen, __ATOMIC_RELAXED);
    /* A2-4003 FW-08: snapshot the RT abort generations into this
     * bank's slot, alongside bank_op/bank_len above and before the
     * job_gen release-store. The worker copies bank_rt_*_gen[bank]
     * into its private w_rt_* fields at pickup, so a later
     * handoff on the other bank can never overwrite this job's
     * snapshot while it is in flight. */
    __atomic_store_n(&f->bank_rt_reset_gen[bank],
                     __atomic_load_n(&f->rt_reset_gen, __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&f->bank_rt_cancel_gen[bank],
                     __atomic_load_n(&f->rt_cancel_gen, __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    /* A2-4299 (CONC-01): snapshot the GFX reset generation per bank
     * alongside the RT snapshots before job_gen release. */
    __atomic_store_n(&f->bank_gfx_reset_gen[bank],
                     s1f_gfx_reset_gen_load(f), __ATOMIC_RELAXED);
    __atomic_store_n(&f->bank_gfx_invalidate_gen[bank],
                     s1f_gfx_invalidate_gen_load(f), __ATOMIC_RELAXED);
    __sync_synchronize();
    __atomic_store_n(&f->job_gen, gen, __ATOMIC_RELEASE);
    f->pending_start = 0;
}

/* Validate + arm a job. Never hashes and never memsets the buffer:
 * BUSY is published immediately so the guest poll always observes a
 * driven STATUS (A2-3628 FW-01, A2-3630 BUS-01). */
static int s1f_is_stream_op(uint8_t op)
{
    return op >= WPU_S1F_OP_SHA256_INIT && op <= WPU_S1F_OP_CRC32_FINAL;
}

static int s1f_is_rt_op(uint8_t op)
{
    return op >= WPU_S1F_OP_RT_INFO && op <= WPU_S1F_OP_RES_INFO;
}

static int s1f_is_gfx_op(uint8_t op)
{
    return op >= WPU_S1F_OP_GFX_FIRST && op <= WPU_S1F_OP_GFX_LAST;
}

static void s1f_begin(wpu_a2pico2_slot1_fast_t *f)
{
    /* A2-3971: CTRL.START with OP=RT_INFO is an explicit no-op
     * (RFC #125 section 3.1.3): last_ctrl already recorded it;
     * STATUS/RESULT/OUT_LEN/FIFO/module/session/output untouched. */
    if (f->op == WPU_S1F_OP_RT_INFO)
        return;
    if (f->op > WPU_S1F_OP_RES_INFO && f->op < 0x30u) {
        /* Reserved runtime opcodes 0x23..0x2F fail closed without
         * mutating state (legacy gaps 0x09..0x0F below keep the
         * frozen NO_OP behavior). */
        s1f_fail(f, WPU_RT_ERR_UNSUPPORTED);
        return;
    }
    if (f->op >= 0x30u) {
        /* A2-4294: GFX block 0x30..0x38; 0x39..0xFF fail closed
         * UNSUPPORTED, including when the gfx bridge is not linked. */
        if (f->op > WPU_S1F_OP_GFX_RESERVED_MAX ||
            !s1f_is_gfx_op(f->op) || !wpu_gfx_slot1_available()) {
            s1f_fail(f, WPU_RT_ERR_UNSUPPORTED);
            return;
        }
    }
    if (!s1f_is_gfx_op(f->op) &&
        f->op != WPU_S1F_OP_CRC32 && f->op != WPU_S1F_OP_SHA256 &&
        !s1f_is_stream_op(f->op) && !s1f_is_rt_op(f->op)) {
        s1f_fail(f, WPU_S1F_ERR_NO_OP);
        return;
    }
    if (f->in_len > WPU_S1F_MAX_INPUT) {
        s1f_fail(f, WPU_S1F_ERR_TOO_BIG);
        return;
    }
    if (f->in_staged != f->in_len) {
        s1f_fail(f, WPU_S1F_ERR_LENGTH);
        return;
    }
    if (s1f_is_gfx_op(f->op)) {
        uint8_t code = wpu_gfx_slot1_valid_args(
            f->op, f->in_buf[f->stage_bank], f->in_len);
        if (code != WPU_S1F_ERR_OK) {
            s1f_fail(f, code);
            return;
        }
    }
    /* A2-3684: UPDATE/FINAL require the matching stream shadow.
     * A cross-algorithm UPDATE fails here without touching the
     * shadow, so the open stream survives the refused op. The
     * authoritative Core-0 context is re-validated by the worker
     * (reset_gen tag); this check only decides the guest-visible
     * error synchronously, in O(1) on Core 1. */
    if (f->op == WPU_S1F_OP_SHA256_UPDATE ||
        f->op == WPU_S1F_OP_SHA256_FINAL) {
        if (f->stream_op != WPU_S1F_OP_SHA256) {
            s1f_fail(f, WPU_S1F_ERR_NO_STREAM);
            return;
        }
    } else if (f->op == WPU_S1F_OP_CRC32_UPDATE ||
               f->op == WPU_S1F_OP_CRC32_FINAL) {
        if (f->stream_op != WPU_S1F_OP_CRC32) {
            s1f_fail(f, WPU_S1F_ERR_NO_STREAM);
            return;
        }
    }
    /* Update the shadow for accepted stream ops. An INIT replaces
     * any open stream; a FINAL closes it. If the job then aborts,
     * s1f_apply_abort clears the shadow and bumps reset_gen, so
     * Core-0 state and shadow stay in agreement. */
    if (f->op == WPU_S1F_OP_SHA256_INIT)
        f->stream_op = WPU_S1F_OP_SHA256;
    else if (f->op == WPU_S1F_OP_CRC32_INIT)
        f->stream_op = WPU_S1F_OP_CRC32;
    else if (f->op == WPU_S1F_OP_SHA256_FINAL ||
             f->op == WPU_S1F_OP_CRC32_FINAL)
        f->stream_op = 0;
    /* A2-4305: any foreign non-GFX START abandons pending GFX flush
     * output; other GFX commands that drop a pending flush (everything
     * except COMMIT/FLUSH) do the same. A new FLUSH is allowed to replace
     * an uncommitted batch (the core invalidates its page fail-closed). */
    if (!s1f_is_gfx_op(f->op)) {
        s1f_gfx_request_invalidate(f);
        f->gfx_flush_open = 0u;
    } else if (f->op != WPU_S1F_OP_GFX_COMMIT &&
               f->op != WPU_S1F_OP_GFX_FLUSH_HGR &&
               f->gfx_flush_open) {
        s1f_gfx_invalidate_pending(f);
    }
    if (f->op == WPU_S1F_OP_GFX_FLUSH_HGR)
        f->gfx_flush_open = 1u;
    /* New generation invalidates any older worker result/abort. */
    (void)s1f_gen_bump(f);
    f->pending_bank = f->stage_bank;
    f->pending_op = f->op;
    f->pending_len = f->in_len;
    /* Consume the staged input (FAST-01, A2-3631): the accepted START
     * owns the captured bank, and the next payload stages into the
     * other bank at offset 0. Without this a re-START in_len check
     * would pass against the previous bank's count and hash the wrong
     * bank, and FIFO appends would land behind a stale prefix. A
     * re-START with nonzero IN_LEN and no restaging now fails
     * ERR_LENGTH; CLEAR is not required for digest correctness. */
    f->in_staged = 0;
    f->stage_bank = (uint8_t)(f->stage_bank ^ 1u);
    f->out_len = 0;
    f->out_pos = 0;
    f->result = 0;
    f->gfx_out = NULL;
    f->gfx_out_len = 0;
    f->gfx_out_pos = 0;
    f->gfx_out_active = 0;
    f->computing = 1;
    f->pending_start = 1;
    __sync_synchronize();
    f->status = WPU_S1F_STATUS_BUSY; /* DONE/ERR cleared by construction */
    s1f_try_handoff(f);
}

/* --- Core-0 worker ---------------------------------------------------- */
/* Absorb bytes into an explicit SHA-256 context (A2-3684: the same
 * core serves the one-shot w_* context and the persistent stream
 * s_sha_* context). */
static void s1f_sha_absorb(uint32_t h[8], uint8_t buf[64], uint8_t *used,
                           const uint8_t *data, uint16_t n)
{
    uint16_t i;
    for (i = 0; i < n; i++) {
        buf[(*used)++] = data[i];
        if (*used == 64) {
            s1f_sha256_block(h, buf);
            *used = 0;
        }
    }
}

static void s1f_worker_sha_feed(wpu_a2pico2_slot1_fast_t *f,
                                const uint8_t *buf, uint16_t n)
{
    s1f_sha_absorb(f->w_sha_h, f->w_sha_buf, &f->w_sha_used, buf, n);
}

/* A2-3684 stream validity on Core 0: context active and tagged
 * with the current reset generation. */
static int s1f_stream_valid(const wpu_a2pico2_slot1_fast_t *f, int is_sha)
{
    if (is_sha)
        return f->s_sha_active != 0 &&
               f->s_sha_reset_gen == s1f_reset_gen_load(f);
    return f->s_crc_active != 0 &&
           f->s_crc_reset_gen == s1f_reset_gen_load(f);
}

static void s1f_stream_invalidate(wpu_a2pico2_slot1_fast_t *f)
{
    f->s_sha_active = 0;
    f->s_crc_active = 0;
}

static int s1f_worker_stale(const wpu_a2pico2_slot1_fast_t *f, uint32_t gen)
{
    return s1f_abort_requested(f) ||
           s1f_gen_load(f) != gen ||
           __atomic_load_n(&f->job_gen, __ATOMIC_ACQUIRE) != gen;
}

/* Release the input bank and acknowledge the generation to Core 1. */
static void s1f_worker_release(wpu_a2pico2_slot1_fast_t *f)
{
    uint8_t bank = f->w_bank;
    uint32_t gen = f->w_gen;

    /* A2-3688 (FW-STREAM-01): release must NOT invalidate stream
     * contexts. This release can run after Core-1 already
     * published DONE for this generation and accepted the next
     * job (result_gen is stored before release; poll + a guest
     * START + s1f_begin's generation bump can all interleave in
     * that window on the second core). Gen-staleness here then
     * means "a newer job has begun", not "aborted" — clearing
     * contexts would destroy the newer job's stream state and
     * turn its UPDATE/FINAL into a lost chunk. The single
     * invalidation channel for stream contexts is reset_gen,
     * bumped only when an abort is applied (CTRL.RESET /
     * GPIO_RESET), which Core 1 applies before any new START is
     * accepted. A half-absorbed aborted context is therefore
     * already tag-invalid at the next pickup validation. */
    f->w_active = 0;
    f->worker_seen_gen = gen;
    __atomic_store_n(&f->bank_done_gen[bank], gen, __ATOMIC_RELEASE);
    __atomic_store_n(&f->worker_ack_gen, gen, __ATOMIC_RELEASE);
}

/* A handed-off generation that Core 0 never started (or superseded
 * before picking up) still owns its assigned bank until released. */
static void s1f_worker_ack_stale(wpu_a2pico2_slot1_fast_t *f, uint32_t gen)
{
    if (__atomic_load_n(&f->bank_assigned_gen[0], __ATOMIC_ACQUIRE) == gen &&
        __atomic_load_n(&f->bank_done_gen[0], __ATOMIC_ACQUIRE) != gen)
        __atomic_store_n(&f->bank_done_gen[0], gen, __ATOMIC_RELEASE);
    else if (__atomic_load_n(&f->bank_assigned_gen[1], __ATOMIC_ACQUIRE) == gen &&
             __atomic_load_n(&f->bank_done_gen[1], __ATOMIC_ACQUIRE) != gen)
        __atomic_store_n(&f->bank_done_gen[1], gen, __ATOMIC_RELEASE);
    f->worker_seen_gen = gen;
    __atomic_store_n(&f->worker_ack_gen, gen, __ATOMIC_RELEASE);
}

static void s1f_worker_finalize(wpu_a2pico2_slot1_fast_t *f)
{
    f->work_err = 0;
    if (f->w_rt) {
        /* A2-3971: whole runtime command over the handed-off bank
         * on the worker path (verify/VM never run on Core 1). The
         * stale check below still gates result_gen publication, so
         * an abort landing during execution never publishes DONE. */
        /* FW-02/FW-03: clear the staged RT output publish for this
         * job; only a successful EXEC/EXEC_END sets it, and poll
         * copies it to the Core-1-visible fields (non-output RT
         * commands and errors therefore publish no output). */
        f->work_rt_out_len = 0;
        f->work_rt_out_active = 0;
        f->work_err = wpu_rt_fast_exec(f, f->w_op,
                                       f->in_buf[f->w_bank], f->w_len);
        f->work_out_len = 0;
    } else if (f->w_gfx) {
        /* A2-4294: whole GFX command on Core 0; output pointer is
         * retained in the static bridge buffer until the next command
         * and published only if the generation remains live. */
        wpu_gfx_slot1_reply_t reply;

        memset(&reply, 0, sizeof reply);
        f->work_gfx_out = NULL;
        f->work_gfx_out_len = 0;
        f->work_gfx_out_active = 0;
        f->work_out_len = 0;
        f->work_err = wpu_gfx_slot1_exec(f->w_op, f->in_buf[f->w_bank],
                                         f->w_len, &reply);
        f->work_result = reply.result;
        if (f->work_err == WPU_S1F_ERR_OK && reply.out_active != 0u) {
            f->work_gfx_out = reply.out;
            f->work_gfx_out_len = reply.out_len;
            f->work_gfx_out_active = 1u;
        }
    } else if (f->w_stream_bad ||
        f->w_op == WPU_S1F_OP_SHA256_INIT ||
        f->w_op == WPU_S1F_OP_SHA256_UPDATE ||
        f->w_op == WPU_S1F_OP_CRC32_INIT ||
        f->w_op == WPU_S1F_OP_CRC32_UPDATE) {
        /* A2-3684: INIT/UPDATE publish DONE with OUT_LEN=0.
         * A2-3688 (FW-STREAM-01): a w_stream_bad job (Core-0
         * context lost under a live Core-1 shadow) must never
         * present as that clean empty completion: it publishes
         * ERR_NO_STREAM via work_err instead, and poll clears
         * the shadow so Core-0/Core-1 agree the stream is dead.
         * Invalidating here is race-free: while this job is
         * computing, no newer begin can run (START gated on
         * !computing), so no newer job depends on the context. */
        if (f->w_stream_bad) {
            s1f_stream_invalidate(f);
            f->work_err = WPU_S1F_ERR_NO_STREAM;
        }
        f->work_out_len = 0;
        f->work_result = 0;
    } else if (f->w_op == WPU_S1F_OP_SHA256_FINAL) {
        uint8_t bits_b[8];
        uint64_t bits = f->s_sha_len * 8u;
        uint8_t pad = 0x80u;
        uint8_t zero = 0;
        unsigned i;
        s1f_sha_absorb(f->s_sha_h, f->s_sha_buf, &f->s_sha_used, &pad, 1);
        while (f->s_sha_used != 56)
            s1f_sha_absorb(f->s_sha_h, f->s_sha_buf, &f->s_sha_used, &zero, 1);
        for (i = 0; i < 8; i++)
            bits_b[i] = (uint8_t)(bits >> (8 * (7 - i)));
        s1f_sha_absorb(f->s_sha_h, f->s_sha_buf, &f->s_sha_used, bits_b, 8);
        for (i = 0; i < 8; i++) {
            f->work_out[4*i]   = (uint8_t)(f->s_sha_h[i] >> 24);
            f->work_out[4*i+1] = (uint8_t)(f->s_sha_h[i] >> 16);
            f->work_out[4*i+2] = (uint8_t)(f->s_sha_h[i] >> 8);
            f->work_out[4*i+3] = (uint8_t)f->s_sha_h[i];
        }
        f->work_result = (uint32_t)f->work_out[0] |
                         ((uint32_t)f->work_out[1] << 8) |
                         ((uint32_t)f->work_out[2] << 16) |
                         ((uint32_t)f->work_out[3] << 24);
        f->work_out_len = 32;
        f->s_sha_active = 0; /* stream closed */
    } else if (f->w_op == WPU_S1F_OP_CRC32_FINAL) {
        uint32_t crc = f->s_crc ^ 0xFFFFFFFFu;
        f->work_out[0] = (uint8_t)crc;
        f->work_out[1] = (uint8_t)(crc >> 8);
        f->work_out[2] = (uint8_t)(crc >> 16);
        f->work_out[3] = (uint8_t)(crc >> 24);
        f->work_result = crc;
        f->work_out_len = 4;
        f->s_crc_active = 0; /* stream closed */
    } else if (f->w_op == WPU_S1F_OP_CRC32) {
        uint32_t crc = f->w_crc ^ 0xFFFFFFFFu;
        f->work_out[0] = (uint8_t)crc;
        f->work_out[1] = (uint8_t)(crc >> 8);
        f->work_out[2] = (uint8_t)(crc >> 16);
        f->work_out[3] = (uint8_t)(crc >> 24);
        f->work_result = crc;
        f->work_out_len = 4;
    } else {
        uint8_t bits_b[8];
        uint64_t bits = (uint64_t)f->w_len * 8u;
        uint8_t pad = 0x80u;
        uint8_t zero = 0;
        unsigned i;
        s1f_worker_sha_feed(f, &pad, 1);
        while (f->w_sha_used != 56)
            s1f_worker_sha_feed(f, &zero, 1);
        for (i = 0; i < 8; i++)
            bits_b[i] = (uint8_t)(bits >> (8 * (7 - i)));
        s1f_worker_sha_feed(f, bits_b, 8);
        for (i = 0; i < 8; i++) {
            f->work_out[4*i]   = (uint8_t)(f->w_sha_h[i] >> 24);
            f->work_out[4*i+1] = (uint8_t)(f->w_sha_h[i] >> 16);
            f->work_out[4*i+2] = (uint8_t)(f->w_sha_h[i] >> 8);
            f->work_out[4*i+3] = (uint8_t)f->w_sha_h[i];
        }
        f->work_result = (uint32_t)f->work_out[0] |
                         ((uint32_t)f->work_out[1] << 8) |
                         ((uint32_t)f->work_out[2] << 16) |
                         ((uint32_t)f->work_out[3] << 24);
        f->work_out_len = 32;
    }
    __sync_synchronize();
    /* If an abort/reset landed while finalizing, release the bank but
     * never let Core 1 see a matching completion generation. */
    if (s1f_worker_stale(f, f->w_gen)) {
        s1f_worker_release(f);
        return;
    }
    __atomic_store_n(&f->result_gen, f->w_gen, __ATOMIC_RELEASE);
    s1f_worker_release(f);
}

static int s1f_worker_advance(wpu_a2pico2_slot1_fast_t *f, uint16_t budget)
{
    uint16_t n;

    if (s1f_worker_stale(f, f->w_gen)) {
        s1f_worker_release(f);
        return 1;
    }
    if (f->w_rt || f->w_gfx) {
        /* Runtime/GFX commands are not byte-absorb jobs: execute the
         * whole staged payload once (Slice-1 host model; the
         * 64-instruction cooperative quantum bounds cancel latency
         * between worker steps, not inside one VM/GFX invocation). */
        s1f_worker_finalize(f);
        return 1;
    }
    if (f->w_consumed < f->w_len) {
        const uint8_t *src = &f->in_buf[f->w_bank][f->w_consumed];
        n = (uint16_t)(f->w_len - f->w_consumed);
        if (n > budget)
            n = budget;
        if (f->w_stream_bad) {
            /* Backstop only: absorb nothing, finalize publishes
             * an empty completion. Guest-visible errors are
             * decided synchronously by the Core-1 shadow. */
        } else if (f->w_op == WPU_S1F_OP_CRC32)
            f->w_crc = s1f_crc32_update(f->w_crc, src, n);
        else if (f->w_op == WPU_S1F_OP_CRC32_INIT ||
                 f->w_op == WPU_S1F_OP_CRC32_UPDATE ||
                 f->w_op == WPU_S1F_OP_CRC32_FINAL)
            f->s_crc = s1f_crc32_update(f->s_crc, src, n);
        else if (f->w_op == WPU_S1F_OP_SHA256)
            s1f_worker_sha_feed(f, src, n);
        else { /* SHA256_INIT/UPDATE/FINAL: stream context */
            s1f_sha_absorb(f->s_sha_h, f->s_sha_buf, &f->s_sha_used,
                           src, n);
            f->s_sha_len += n;
        }
        f->w_consumed = (uint16_t)(f->w_consumed + n);
    }
    if (s1f_worker_stale(f, f->w_gen)) {
        s1f_worker_release(f);
        return 1;
    }
    if (f->w_consumed < f->w_len)
        return 1;
    s1f_worker_finalize(f);
    return 1;
}

int wpu_a2pico2_slot1_fast_worker_step(wpu_a2pico2_slot1_fast_t *f,
                                       uint16_t budget)
{
    uint32_t job_gen, gen;
    uint8_t bank;
    int reconciled;

    uint32_t gfx_gen;

    if (f == NULL)
        return 0;
    if (budget == 0)
        budget = 64u;
    if (f->w_active) {
        /* In-flight job: never reconcile the live GFX reset generation
         * here. Any reset that arrived after this job's handoff snapshot
         * must remain pending for the next idle/job reconcile so it
         * cannot be swallowed before s1f_worker_stale() discards the job. */
        if (s1f_worker_stale(f, f->w_gen)) {
            s1f_worker_release(f);
            return 1;
        }
        return s1f_worker_advance(f, budget);
    }
    /* A2-4299 (CONC-01): when idle, reconcile GFX up to the generation
     * loaded here, BEFORE checking job_gen. If a reset+post-reset
     * handoff lands after this load, pickup below reconciles the job's
     * snapshotted generation before executing it. */
    gfx_gen = s1f_gfx_reset_gen_load(f);
    reconciled = s1f_gfx_reconcile_to(f, gfx_gen);
    if (s1f_gfx_invalidate_to(f, s1f_gfx_invalidate_gen_load(f)))
        reconciled = 1;
    job_gen = __atomic_load_n(&f->job_gen, __ATOMIC_ACQUIRE);
    if (job_gen == 0u || job_gen == f->worker_seen_gen)
        return reconciled;
    gen = s1f_gen_load(f);
    if (job_gen != gen || s1f_abort_requested(f)) {
        s1f_worker_ack_stale(f, job_gen);
        return 1;
    }
    if (__atomic_load_n(&f->bank_assigned_gen[0], __ATOMIC_ACQUIRE) == job_gen)
        bank = 0u;
    else if (__atomic_load_n(&f->bank_assigned_gen[1], __ATOMIC_ACQUIRE) == job_gen)
        bank = 1u;
    else
        return 0;
    if (s1f_worker_stale(f, job_gen)) {
        s1f_worker_ack_stale(f, job_gen);
        return 1;
    }
    f->w_active = 1;
    f->w_bank = bank;
    f->w_gen = job_gen;
    f->w_op = __atomic_load_n(&f->bank_op[bank], __ATOMIC_RELAXED);
    f->w_len = __atomic_load_n(&f->bank_len[bank], __ATOMIC_RELAXED);
    /* A2-4003 FW-08: copy this bank's RT snapshots into the
     * Core-0-private fields at pickup, before this job can be
     * acknowledged (worker_ack_gen is stored only at release).
     * A later handoff on the other bank writes only that bank's
     * slot, never these private copies. */
    __atomic_store_n(&f->w_rt_reset_gen,
                     __atomic_load_n(&f->bank_rt_reset_gen[bank],
                                     __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    __atomic_store_n(&f->w_rt_cancel_gen,
                     __atomic_load_n(&f->bank_rt_cancel_gen[bank],
                                     __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    /* A2-4299 (CONC-01): copy this job's per-bank GFX reset snapshot
     * before any worker_ack_gen, then reconcile the GFX arena up to that
     * snapshot before executing it. A newer reset on the other bank or
     * live counter is never consumed here. */
    __atomic_store_n(&f->w_gfx_reset_gen,
                     __atomic_load_n(&f->bank_gfx_reset_gen[bank],
                                     __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    if (s1f_gfx_reconcile_to(f, f->w_gfx_reset_gen))
        reconciled = 1;
    __atomic_store_n(&f->w_gfx_invalidate_gen,
                     __atomic_load_n(&f->bank_gfx_invalidate_gen[bank],
                                     __ATOMIC_ACQUIRE),
                     __ATOMIC_RELAXED);
    if (s1f_gfx_invalidate_to(f, f->w_gfx_invalidate_gen))
        reconciled = 1;
    (void)reconciled;
    f->w_consumed = 0;
    f->w_crc = 0xFFFFFFFFu;
    memcpy(f->w_sha_h, s1f_h0, sizeof f->w_sha_h);
    f->w_sha_used = 0;
    /* A2-3684: streaming pickup. INIT (re)starts its context and
     * deactivates the other algorithm's; UPDATE/FINAL revalidate
     * the reset_gen tag. A failed revalidation marks the job bad
     * (empty completion, nothing absorbed) -- unreachable through
     * the guest ABI because s1f_begin's shadow gates it first,
     * but a mid-flight abort must still never publish a digest. */
    f->w_stream_bad = 0;
    f->w_rt = s1f_is_rt_op(f->w_op) ? 1 : 0;
    f->w_gfx = s1f_is_gfx_op(f->w_op) ? 1 : 0;
    f->work_gfx_out = NULL;
    f->work_gfx_out_len = 0;
    f->work_gfx_out_active = 0;
    if (f->w_op == WPU_S1F_OP_SHA256_INIT) {
        memcpy(f->s_sha_h, s1f_h0, sizeof f->s_sha_h);
        f->s_sha_used = 0;
        f->s_sha_len = 0;
        f->s_sha_reset_gen = s1f_reset_gen_load(f);
        f->s_sha_active = 1;
        f->s_crc_active = 0;
    } else if (f->w_op == WPU_S1F_OP_SHA256_UPDATE ||
               f->w_op == WPU_S1F_OP_SHA256_FINAL) {
        if (!s1f_stream_valid(f, 1))
            f->w_stream_bad = 1;
    } else if (f->w_op == WPU_S1F_OP_CRC32_INIT) {
        f->s_crc = 0xFFFFFFFFu;
        f->s_crc_reset_gen = s1f_reset_gen_load(f);
        f->s_crc_active = 1;
        f->s_sha_active = 0;
    } else if (f->w_op == WPU_S1F_OP_CRC32_UPDATE ||
               f->w_op == WPU_S1F_OP_CRC32_FINAL) {
        if (!s1f_stream_valid(f, 0))
            f->w_stream_bad = 1;
    }
    return s1f_worker_advance(f, budget);
}

/* --- Core-1 bus surface ----------------------------------------------- */
void wpu_a2pico2_slot1_fast_poll(wpu_a2pico2_slot1_fast_t *f)
{
    uint32_t gen;
    uint16_t i, len;

    if (f == NULL)
        return;
    if (s1f_abort_requested(f)) {
        s1f_apply_abort(f);
        return;
    }
    s1f_try_handoff(f);
    if (!f->computing || f->status != WPU_S1F_STATUS_BUSY)
        return;
    gen = s1f_gen_load(f);
    if (__atomic_load_n(&f->job_gen, __ATOMIC_ACQUIRE) != gen)
        return;
    if (__atomic_load_n(&f->result_gen, __ATOMIC_ACQUIRE) != gen)
        return;
    if (s1f_abort_requested(f) || s1f_gen_load(f) != gen)
        return; /* aborted between result arrival and publication */
    if (f->work_err != 0u) {
        if (f->w_op == WPU_S1F_OP_GFX_FLUSH_HGR)
            f->gfx_flush_open = 0u;
        /* A2-3688 (FW-STREAM-01): the worker lost the stream
         * context under a live shadow. Publish the error (never
         * a clean DONE), clear the shadow so later UPDATE/FINAL
         * also fail ERR_NO_STREAM at begin instead of reaching
         * the worker again. */
        uint32_t code = f->work_err;
        if (!f->w_rt && !f->w_gfx)
            f->stream_op = 0; /* RT/GFX errors never kill a legacy stream */
        f->out_len = 0;
        f->out_pos = 0;
        /* A2-4001 FW-03: an error publishes no output -- clear any
         * previous RT/GFX output so its bytes cannot drain from FIFO
         * under STATUS=ERR / OUT_LEN=0. */
        f->rt_out_active = 0;
        f->rt_out_len = 0;
        f->rt_out_pos = 0;
        f->gfx_out = NULL;
        f->gfx_out_len = 0;
        f->gfx_out_pos = 0;
        f->gfx_out_active = 0;
        /* RT/GFX errors publish detail in RESULT; legacy stream errors
         * keep result 0. */
        f->result = (f->w_rt || f->w_gfx) ? f->work_result : 0u;
        __sync_synchronize();
        f->computing = 0;
        f->status = (uint8_t)(WPU_S1F_STATUS_ERR |
                              (code & WPU_S1F_STATUS_CODE_MASK));
        return;
    }
    if (f->w_rt) {
        /* A2-4001 FW-02/FW-03: publish the worker-staged per-job
         * output through this result_gen-gated handoff. Non-output
         * RT commands staged nothing, so any previous output is
         * cleared here instead of leaking across commands; a stale
         * (aborted) completion never reaches this point. */
        f->rt_out_active = f->work_rt_out_active;
        f->rt_out_len = f->work_rt_out_active ? f->work_rt_out_len : 0;
        f->rt_out_pos = 0;
        f->gfx_out = NULL;
        f->gfx_out_len = 0;
        f->gfx_out_pos = 0;
        f->gfx_out_active = 0;
        f->out_len = f->rt_out_len;
        f->out_pos = 0;
    } else if (f->w_gfx) {
        if (f->w_op == WPU_S1F_OP_GFX_FLUSH_HGR)
            f->gfx_flush_open =
                (f->work_gfx_out_active && f->work_gfx_out_len > 0u)
                    ? 1u : 0u;
        else if (f->w_op == WPU_S1F_OP_GFX_COMMIT)
            f->gfx_flush_open = 0u;
        f->rt_out_active = 0;
        f->rt_out_len = 0;
        f->rt_out_pos = 0;
        f->gfx_out_active = f->work_gfx_out_active;
        f->gfx_out = f->work_gfx_out_active ? f->work_gfx_out : NULL;
        f->gfx_out_len = f->work_gfx_out_active ? f->work_gfx_out_len : 0;
        f->gfx_out_pos = 0;
        f->out_len = f->gfx_out_len;
        f->out_pos = 0;
    } else {
        f->rt_out_active = 0;
        f->gfx_out = NULL;
        f->gfx_out_len = 0;
        f->gfx_out_pos = 0;
        f->gfx_out_active = 0;
        len = f->work_out_len;
        if (len > WPU_S1F_MAX_OUTPUT)
            len = WPU_S1F_MAX_OUTPUT;
        for (i = 0; i < len; i++)
            f->out_buf[i] = f->work_out[i];
        f->out_len = len;
        f->out_pos = 0;
    }
    f->result = f->work_result;
    __sync_synchronize();
    f->computing = 0;
    f->status = WPU_S1F_STATUS_DONE;
}

int wpu_a2pico2_slot1_fast_busy(const wpu_a2pico2_slot1_fast_t *f)
{
    return f != NULL && f->computing != 0;
}

/* ISR-safe: only a generation bump and a volatile abort flag. No
 * control/result writes, no buffer access, no publication. */
void wpu_a2pico2_slot1_fast_irq_abort(wpu_a2pico2_slot1_fast_t *f)
{
    if (f == NULL)
        return;
    (void)s1f_gen_bump(f);
    /* A2-4002 FW-09: bump the RT reset generation directly here --
     * a single lock-free atomic increment -- so the reset is
     * recorded even if this ISR preempts s1f_apply_abort() between
     * its mailbox consumption and its rt request: the next job's
     * handoff snapshot will include this bump and reset will
     * dominate any cancel consumed by that pass. */
    s1f_rt_request_reset(f);
    /* A2-4299 (CONC-01): record the GFX reset generation directly in
     * the ISR too (FW-09 parity) so a reset preempting s1f_apply_abort
     * cannot be lost before the next handoff snapshot. */
    s1f_gfx_request_reset(f);
    /* A2-4003 FW-09: unconditionally store ABORT_RESET into the
     * single mailbox (release). Reset dominates a queued cancel:
     * s1f_apply_abort exchanges this one field and dispatches
     * reset, and a busy CTRL.CANCEL in flight can only CAS
     * 0->ABORT_CANCEL, which fails against the stored 1. */
    __atomic_store_n(&f->abort_pending, WPU_S1F_ABORT_RESET,
                     __ATOMIC_RELEASE);
}

void wpu_a2pico2_slot1_fast_reset(wpu_a2pico2_slot1_fast_t *f)
{
    uint32_t epoch_hint = 0u;

    if (f == NULL)
        return;
    /* A2-4180: preserve the resource-store epoch across a full struct
     * reset. The store metadata/pool are zeroed below; the next
     * Core-0 resource op re-initializes the store and advances the
     * epoch past this hint (never revives a pre-reset handle). */
    if (f->res_store.pool == f->res_pool &&
        f->res_store.pool_bytes == WPU_RT_RES_POOL_BYTES &&
        f->res_store.epoch != 0u)
        epoch_hint = f->res_store.epoch;
    memset(f, 0, sizeof *f);
    f->resets = 1u;
    f->res_reset_epoch_hint = epoch_hint;
    __sync_synchronize();
    /* A2-4294: full reset is a Core-0 context; reset the GFX arena
     * immediately (generation-tagged slots stay stale, shadows invalid). */
    wpu_gfx_slot1_on_reset();
}

void wpu_a2pico2_slot1_fast_write(wpu_a2pico2_slot1_fast_t *f, unsigned reg,
                                  uint8_t val)
{
    if (f == NULL || reg > 0xFu)
        return;
    /* A2-3659: apply a pending reset abort in this Core-1 publishing
     * context before servicing the first post-reset write, so a guest
     * that writes immediately after /RESET release never sees stale
     * BUSY/DONE control state from the aborted generation. */
    if (s1f_abort_requested(f))
        s1f_apply_abort(f);
    f->devsel_wr++;
    switch (reg) {
    case WPU_S1F_REG_FIFO:
        if (f->computing)
            break; /* input locked while BUSY (A2-3628) */
        if (!s1f_bank_free(f, f->stage_bank))
            break; /* worker still owns this bank after an abort */
        if (f->in_staged >= WPU_S1F_MAX_INPUT) {
            s1f_fail(f, WPU_S1F_ERR_OVERFLOW);
            return;
        }
        f->in_buf[f->stage_bank][f->in_staged++] = val;
        break;
    case WPU_S1F_REG_OP:
        if (!f->computing)
            f->op = val;
        break;
    case WPU_S1F_REG_LENLO:
        if (!f->computing) {
            f->in_len = (uint16_t)((f->in_len & 0xFF00u) | val);
            if (f->op == WPU_S1F_OP_RT_INFO)
                f->result = wpu_rt_fast_info(f->in_len);
        }
        break;
    case WPU_S1F_REG_LENHI:
        if (!f->computing) {
            f->in_len = (uint16_t)((f->in_len & 0x00FFu) | ((uint16_t)val << 8));
            if (f->op == WPU_S1F_OP_RT_INFO)
                f->result = wpu_rt_fast_info(f->in_len);
        }
        break;
    case WPU_S1F_REG_CTRL:
        f->last_ctrl = val;
        if ((val & WPU_S1F_CTRL_RESET) != 0u) {
            /* FW-09: RESET dominates any queued cancel by storing
             * ABORT_RESET into the single mailbox, then applying
             * synchronously (the exchange consumes it). */
            __atomic_store_n(&f->abort_pending, WPU_S1F_ABORT_RESET,
                             __ATOMIC_RELEASE);
            (void)s1f_gen_bump(f);
            s1f_apply_abort(f);
        } else if ((val & WPU_S1F_CTRL_CANCEL) != 0u) {
            /* Priority RESET > CANCEL > CLEAR > START (RFC #125
             * section 3.4.3). Busy: abort at the next poll publish
             * point as ERR|CANCELLED, modules preserved. Idle:
             * RT_CANCEL-equivalent cleanup published DONE|OK. */
            if (f->computing) {
                /* A2-4003 FW-09: a single CAS 0->ABORT_CANCEL on
                 * the one mailbox field claims the cancel. If a
                 * Reset IRQ preempted after any load and stored
                 * ABORT_RESET, the CAS fails and the reset wins;
                 * if a cancel is already queued the CAS also
                 * fails and that pending cancel stands. Bump the
                 * generation only on a successful claim. */
                uint32_t cur = WPU_S1F_ABORT_NONE;
                if (__atomic_compare_exchange_n(
                        &f->abort_pending, &cur, WPU_S1F_ABORT_CANCEL,
                        0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                    (void)s1f_gen_bump(f);
                    /* A2-4305: even an in-flight/pending GFX flush is
                     * invalidated immediately by this monotonic bump. */
                    s1f_gfx_invalidate_pending(f);
                }
            } else {
                /* FW-02: request Core-0 reconciliation; clear only
                 * the Core-1-visible output fields here. */
                s1f_rt_request_cancel(f);
                s1f_gfx_invalidate_pending(f);
                f->status = WPU_S1F_STATUS_DONE;
                f->result = 0;
                f->out_len = 0;
                f->out_pos = 0;
                f->rt_out_active = 0;
                f->rt_out_len = 0;
                f->rt_out_pos = 0;
                f->gfx_out = NULL;
                f->gfx_out_len = 0;
                f->gfx_out_pos = 0;
                f->gfx_out_active = 0;
            }
        } else if ((val & WPU_S1F_CTRL_CLEAR) != 0u) {
            if (f->computing)
                break; /* CLEAR ignored while BUSY; RESET aborts */
            /* A2-4305: CLEAR invalidates any pending/uncommitted GFX
             * flush output and its pending page shadow. */
            s1f_gfx_invalidate_pending(f);
            f->status &= (uint8_t)~(WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR);
            f->in_staged = 0;
            f->in_len = 0;
            f->out_len = 0;
            f->out_pos = 0;
            f->result = 0;
            f->rt_out_active = 0;
            f->rt_out_len = 0;
            f->rt_out_pos = 0;
            f->gfx_out = NULL;
            f->gfx_out_len = 0;
            f->gfx_out_pos = 0;
            f->gfx_out_active = 0;
            /* CLEAR idle aborts RT session (FW-02: reconciled by
             * Core 0 at the next RT job, not mutated here). */
            s1f_rt_request_cancel(f);
        } else if ((val & WPU_S1F_CTRL_START) != 0u) {
            if (!f->computing)
                s1f_begin(f); /* START ignored while BUSY */
        }
        break;
    default:
        break; /* read-only discovery/status/result/out-len regs */
    }
}

uint8_t wpu_a2pico2_slot1_fast_read(wpu_a2pico2_slot1_fast_t *f, unsigned reg)
{
    if (f == NULL || reg > 0xFu)
        return 0;
    f->devsel_rd++;
    switch (reg) {
    case WPU_S1F_REG_ID0: return WPU_S1F_ID0;
    case WPU_S1F_REG_ID1: return WPU_S1F_ID1;
    case WPU_S1F_REG_SLOT: return WPU_S1F_SLOT;
    case WPU_S1F_REG_CAPS:
        return wpu_rt_fast_caps(f);
    case WPU_S1F_REG_STATUS: return f->status;
    case WPU_S1F_REG_CTRL: return f->last_ctrl;
    case WPU_S1F_REG_FIFO:
        if (f->computing)
            return 0; /* no output is published until DONE */
        if (f->gfx_out_active) {
            if (f->gfx_out != NULL && f->gfx_out_pos < f->gfx_out_len)
                return f->gfx_out[f->gfx_out_pos++];
            return 0;
        }
        if (f->rt_out_active) {
            if (f->rt_out_pos < f->rt_out_len)
                return f->rt_out[f->rt_out_pos++];
            return 0;
        }
        if (f->out_pos < f->out_len)
            return f->out_buf[f->out_pos++];
        return 0;
    case WPU_S1F_REG_OP: return f->op;
    case WPU_S1F_REG_LENLO: return (uint8_t)f->in_len;
    case WPU_S1F_REG_LENHI: return (uint8_t)(f->in_len >> 8);
    case 0xEu: return (uint8_t)f->out_len;
    case 0xFu: return (uint8_t)(f->out_len >> 8);
    default: /* $A-$D result */
        return (uint8_t)(f->result >> (8 * (reg - WPU_S1F_REG_RES0)));
    }
}

/* --- SHA-256 (FIPS 180-4), one-shot over the staged buffer --- */
static const uint32_t s1f_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
static uint32_t s1f_rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void s1f_sha256_block(uint32_t h[8], const uint8_t *p)
{
    uint32_t w[64];
    unsigned i;
    uint32_t a,b,c,d,e,g,hh,f2;
    for (i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) |
               ((uint32_t)p[4*i+2] << 8) | p[4*i+3];
    for (i = 16; i < 64; i++) {
        uint32_t s0 = s1f_rotr(w[i-15],7) ^ s1f_rotr(w[i-15],18) ^ (w[i-15] >> 3);
        uint32_t s1 = s1f_rotr(w[i-2],17) ^ s1f_rotr(w[i-2],19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    a=h[0];b=h[1];c=h[2];d=h[3];e=h[4];f2=h[5];g=h[6];hh=h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = s1f_rotr(e,6) ^ s1f_rotr(e,11) ^ s1f_rotr(e,25);
        uint32_t ch = (e & f2) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + s1f_k[i] + w[i];
        uint32_t S0 = s1f_rotr(a,2) ^ s1f_rotr(a,13) ^ s1f_rotr(a,22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh=g; g=f2; f2=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f2;h[6]+=g;h[7]+=hh;
}

void wpu_s1f_sha256(const uint8_t *msg, uint16_t len, uint8_t out[32])
{
    uint32_t h[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                     0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    uint8_t tail[128];
    uint32_t bits = (uint32_t)len * 8u;
    uint32_t off = 0, rem, i, tail_len;
    if (msg == NULL && len != 0)
        len = 0;
    while (len - off >= 64) {
        s1f_sha256_block(h, msg + off);
        off += 64;
    }
    rem = len - off;
    memset(tail, 0, sizeof tail);
    if (rem != 0)
        memcpy(tail, msg + off, rem);
    tail[rem++] = 0x80u;
    tail_len = (rem <= 56) ? 64 : 128;
    tail[tail_len-1] = (uint8_t)bits;
    tail[tail_len-2] = (uint8_t)(bits >> 8);
    tail[tail_len-3] = (uint8_t)(bits >> 16);
    tail[tail_len-4] = (uint8_t)(bits >> 24);
    s1f_sha256_block(h, tail);
    if (tail_len == 128)
        s1f_sha256_block(h, tail + 64);
    for (i = 0; i < 8; i++) {
        out[4*i]   = (uint8_t)(h[i] >> 24);
        out[4*i+1] = (uint8_t)(h[i] >> 16);
        out[4*i+2] = (uint8_t)(h[i] >> 8);
        out[4*i+3] = (uint8_t)h[i];
    }
}
