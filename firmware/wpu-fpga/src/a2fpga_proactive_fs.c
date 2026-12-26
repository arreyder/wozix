/*
 * a2fpga_proactive_fs.c -- production sequential FS read-buffer snoop
 * session (A2-3771 ownership/generation/bank prototype, A2-3786
 * production wc -l + CRC-32 and fail-closed SW fallback).
 */
#include "a2fpga_proactive_fs.h"

#include "a2fpga_proactive.h"

static uint8_t derive_idtag(uint16_t owner, uint8_t generation)
{
    uint8_t id = (uint8_t)((uint8_t)(owner & 0xFFu) ^
                           (uint8_t)(owner >> 8) ^ generation);
    if (id == 0u) {
        id = 0x5Au;
    }
    return id;
}

static int window_valid(uint16_t base, uint16_t len)
{
    uint32_t end;
    if (len == 0u || len > A2F_PRO_SDK_MAX_LEN || base < 0x0200u) {
        return 0;
    }
    end = (uint32_t)base + (uint32_t)len - 1u;
    return end <= 0xBFFFu;
}

static void zero_result(uint32_t *crc,
                        uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                        uint8_t *via_hw, uint32_t *total)
{
    uint8_t k;
    if (crc != 0) {
        *crc = 0u;
    }
    if (dirty != 0) {
        for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
            dirty[k] = 0u;
        }
    }
    if (via_hw != 0) {
        *via_hw = 0u;
    }
    if (total != 0) {
        *total = 0u;
    }
}

static void zero_wc_result(a2f_pro_fs_wc_crc_t *result,
                           uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    uint8_t k;
    if (result != 0) {
        result->crc32 = 0u;
        result->lines = 0u;
        result->bytes = 0u;
        result->windows = 0u;
        result->via_hw = 0u;
        result->reserved = 0u;
    }
    if (dirty != 0) {
        for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
            dirty[k] = 0u;
        }
    }
}

/* A2-3786 IRQ critical-section nesting.  Callbacks are only invoked at
 * depth transitions; nesting lets fail_session() disarm a card while a
 * caller already holds the guard. */
static void guard_enter(a2f_pro_fs_snoop_t *ss)
{
    if (ss == 0) {
        return;
    }
    if (ss->lock_depth == 0u && ss->irq_lock != 0) {
        ss->irq_lock(ss->irq_ctx);
    }
    if (ss->lock_depth != 0xFFu) {
        ss->lock_depth++;
    }
}

static void guard_exit(a2f_pro_fs_snoop_t *ss)
{
    if (ss == 0 || ss->lock_depth == 0u) {
        return;
    }
    ss->lock_depth--;
    if (ss->lock_depth == 0u && ss->irq_unlock != 0) {
        ss->irq_unlock(ss->irq_ctx);
    }
}

/* Abort ownership of the card and make sure no later SDK snapshot can
 * report the abandoned chain as a single-window result. */
static int fail_session(a2f_pro_fs_snoop_t *ss, int code)
{
    if (ss != 0) {
        /* SW-mode sessions never own the card: do not touch MMIO or
         * IRQ callbacks even when a physical card is present. */
        if (ss->sw_mode == 0u && ss->pro != 0 &&
            ss->pro->present != 0u && ss->pro->io != 0) {
            guard_enter(ss);
            (void)a2fpga_proactive_abort(ss->pro);
            guard_exit(ss);
        }
        ss->active = 0u;
        ss->failed = 1u;
    }
    return code;
}

void a2f_pro_fs_snoop_reset(a2f_pro_fs_snoop_t *ss)
{
    if (ss == 0) {
        return;
    }
    ss->pro = 0;
    ss->owner = 0u;
    ss->generation = 0u;
    ss->idtag = 0u;
    ss->bank = A2F_PRO_BANK_UNKNOWN;
    ss->base = 0u;
    ss->len = 0u;
    ss->expected = 0u;
    ss->windows = 0u;
    ss->active = 0u;
    ss->failed = 0u;
    ss->sw_mode = 0u;
    ss->sw_observed = 0u;
    ss->lock_depth = 0u;
    ss->last_sdk = A2F_PRO_FS_OK;
    ss->sw_crc = 0xFFFFFFFFu;
    ss->sw_lines = 0u;
    ss->sw_bytes = 0u;
    ss->irq_lock = 0;
    ss->irq_unlock = 0;
    ss->irq_ctx = 0;
    ss->line_hits = 0u;
    ss->line_overflows = 0u;
    ss->line_unsupported = 0u;
    ss->offsets_returned = 0u;
    ss->line_slots_unused = 0u;
}

int a2f_pro_fs_snoop_set_irq_guard(a2f_pro_fs_snoop_t *ss,
                                   a2f_pro_fs_irq_lock_fn lock,
                                   a2f_pro_fs_irq_unlock_fn unlock,
                                   void *ctx)
{
    if (ss == 0 || ((lock == 0) != (unlock == 0))) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->lock_depth != 0u) {
        return A2F_PRO_FS_ERR_STATE;
    }
    ss->irq_lock = lock;
    ss->irq_unlock = unlock;
    ss->irq_ctx = ctx;
    return A2F_PRO_FS_OK;
}

static int enter_sw_mode(a2f_pro_fs_snoop_t *ss, int last_sdk)
{
    ss->sw_mode = 1u;
    ss->sw_crc = 0xFFFFFFFFu;
    ss->sw_lines = 0u;
    ss->sw_bytes = 0u;
    ss->sw_observed = 0u;
    ss->expected = (uint32_t)ss->len;
    ss->windows = 1u;
    ss->active = 1u;
    ss->failed = 0u;
    ss->last_sdk = last_sdk;
    if (ss->pro != 0) {
        ss->pro->bank = ss->bank;
        ss->pro->base = ss->base;
        ss->pro->len = ss->len;
        ss->pro->total = ss->expected;
        ss->pro->chain = 0u;
        ss->pro->chain_windows = 1u;
    }
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_begin_ex(a2f_pro_fs_snoop_t *ss, a2f_pro_sdk_t *pro,
                              uint16_t owner, uint8_t generation,
                              uint8_t bank, uint16_t base, uint16_t len,
                              uint8_t allow_sw)
{
    int rc;
    int code = A2F_PRO_FS_OK;
    uint8_t id;
    a2f_pro_fs_irq_lock_fn saved_lock;
    a2f_pro_fs_irq_unlock_fn saved_unlock;
    void *saved_ctx;

    if (ss == 0 || pro == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    saved_lock = ss->irq_lock;
    saved_unlock = ss->irq_unlock;
    saved_ctx = ss->irq_ctx;
    /* A new begin replaces any old session object; if the old one was
     * still active on a live card in HW mode, disarm it before re-owning
     * the card.  An SW-mode session never touches the card. */
    if (ss->active != 0u && ss->sw_mode == 0u && ss->pro != 0 &&
        ss->pro->present != 0u && ss->pro->io != 0) {
        if (saved_lock != 0) {
            saved_lock(saved_ctx);
        }
        (void)a2fpga_proactive_abort(ss->pro);
        if (saved_unlock != 0) {
            saved_unlock(saved_ctx);
        }
    }
    a2f_pro_fs_snoop_reset(ss);
    ss->irq_lock = saved_lock;
    ss->irq_unlock = saved_unlock;
    ss->irq_ctx = saved_ctx;
    ss->pro = pro;
    ss->owner = owner;
    ss->generation = generation;
    ss->bank = bank;
    ss->base = base;
    ss->len = len;

    if (owner == 0u || generation == 0u ||
        bank == A2F_PRO_BANK_UNKNOWN) {
        ss->failed = 1u;
        ss->last_sdk = A2F_PRO_FS_OK;
        return A2F_PRO_FS_ERR_ARG;
    }
    if (!window_valid(base, len)) {
        ss->failed = 1u;
        ss->last_sdk = A2F_PRO_SDK_RANGE;
        return A2F_PRO_FS_ERR_ARG;
    }
    id = derive_idtag(owner, generation);
    ss->idtag = id;
    pro->id = id; /* latched by ARM; verified by hardware IDTAG checks */

    if (pro->present == 0u || pro->io == 0) {
        if (!allow_sw) {
            ss->failed = 1u;
            ss->last_sdk = A2F_PRO_SDK_ABSENT;
            return A2F_PRO_FS_ERR_SDK;
        }
        return enter_sw_mode(ss, A2F_PRO_SDK_ABSENT);
    }

    guard_enter(ss);
    rc = a2fpga_proactive_bank(pro, bank);
    if (rc != A2F_PRO_SDK_OK) {
        code = A2F_PRO_FS_ERR_SDK;
        ss->last_sdk = rc;
    }
    if (rc == A2F_PRO_SDK_OK) {
        rc = a2fpga_proactive_arm(pro, base, len);
        if (rc != A2F_PRO_SDK_OK) {
            code = A2F_PRO_FS_ERR_SDK;
            ss->last_sdk = rc;
        } else if (pro->chain_windows != 1u || pro->base != base ||
                   pro->len != len) {
            code = A2F_PRO_FS_ERR_VERIFY;
            ss->last_sdk = A2F_PRO_SDK_OK;
        }
    }
    if (code != A2F_PRO_FS_OK) {
        if (allow_sw) {
            (void)a2fpga_proactive_abort(pro);
            guard_exit(ss);
            return enter_sw_mode(ss, ss->last_sdk);
        }
        if (ss->last_sdk == A2F_PRO_SDK_OK) {
            ss->last_sdk = A2F_PRO_SDK_INVALID;
        }
        rc = fail_session(ss, code);
        guard_exit(ss);
        return rc;
    }
    ss->expected = (uint32_t)len;
    ss->windows = 1u;
    ss->active = 1u;
    ss->failed = 0u;
    ss->last_sdk = A2F_PRO_SDK_OK;
    guard_exit(ss);
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_begin(a2f_pro_fs_snoop_t *ss, a2f_pro_sdk_t *pro,
                           uint16_t owner, uint8_t generation, uint8_t bank,
                           uint16_t base, uint16_t len)
{
    return a2f_pro_fs_snoop_begin_ex(ss, pro, owner, generation, bank, base,
                                     len, 0u);
}

int a2f_pro_fs_snoop_observe(a2f_pro_fs_snoop_t *ss, const uint8_t *buf,
                             uint16_t len)
{
    if (ss == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->active == 0u || ss->failed != 0u) {
        return A2F_PRO_FS_ERR_STATE;
    }
    if (!ss->sw_mode) {
        return A2F_PRO_FS_OK; /* hardware snoop already consumed the stores */
    }
    if (buf == 0 || len != ss->len) {
        return fail_session(ss, A2F_PRO_FS_ERR_ARG);
    }
    if (ss->windows == 0u ||
        ss->sw_observed != (uint16_t)(ss->windows - 1u)) {
        return fail_session(ss, A2F_PRO_FS_ERR_STATE);
    }
    ss->sw_crc = a2f_pro_sdk_sw_crc32_update(ss->sw_crc, buf, len);
    ss->sw_lines += a2f_pro_sdk_sw_wc_l(buf, len);
    ss->sw_bytes += (uint32_t)len;
    ss->sw_observed++;
    ss->last_sdk = A2F_PRO_SDK_OK;
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_continue(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                              uint8_t generation, uint16_t base,
                              uint16_t len)
{
    int rc;

    if (ss == 0 || ss->pro == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->active == 0u || ss->failed != 0u) {
        return A2F_PRO_FS_ERR_STATE;
    }
    if (owner != ss->owner) {
        return fail_session(ss, A2F_PRO_FS_ERR_OWNER);
    }
    if (generation != ss->generation) {
        return fail_session(ss, A2F_PRO_FS_ERR_GEN);
    }
    if (ss->pro->bank != ss->bank) {
        return fail_session(ss, A2F_PRO_FS_ERR_BANK);
    }
    if (!window_valid(base, len)) {
        ss->last_sdk = A2F_PRO_SDK_RANGE;
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    if (ss->expected > (0xFFFFFFFFu - (uint32_t)len) ||
        ss->windows == 0xFFFFu) {
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
    }

    if (ss->sw_mode) {
        if (ss->sw_observed != ss->windows) {
            return fail_session(ss, A2F_PRO_FS_ERR_STATE);
        }
        ss->base = base;
        ss->len = len;
        ss->expected += (uint32_t)len;
        ss->windows++;
        ss->pro->base = base;
        ss->pro->len = len;
        ss->pro->total = ss->expected;
        ss->pro->chain = 1u;
        ss->pro->chain_windows = ss->windows;
        ss->last_sdk = A2F_PRO_SDK_OK;
        return A2F_PRO_FS_OK;
    }

    guard_enter(ss);
    rc = a2fpga_proactive_arm_continue(ss->pro, base, len);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        rc = fail_session(ss, A2F_PRO_FS_ERR_SDK);
        guard_exit(ss);
        return rc;
    }
    if (ss->pro->chain_windows != (uint16_t)(ss->windows + 1u) ||
        ss->pro->base != base || ss->pro->len != len) {
        rc = fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
        guard_exit(ss);
        return rc;
    }
    ss->base = base;
    ss->len = len;
    ss->expected += (uint32_t)len;
    ss->windows++;
    ss->last_sdk = A2F_PRO_SDK_OK;
    guard_exit(ss);
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_bank_hook(a2f_pro_fs_snoop_t *ss, uint8_t new_bank)
{
    int rc;

    if (ss == 0 || ss->pro == 0 || new_bank == A2F_PRO_BANK_UNKNOWN) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->active != 0u) {
        if (new_bank != ss->bank) {
            return fail_session(ss, A2F_PRO_FS_ERR_BANK);
        }
        if (ss->sw_mode) {
            ss->pro->bank = new_bank;
            ss->last_sdk = A2F_PRO_SDK_OK;
            return A2F_PRO_FS_OK;
        }
        guard_enter(ss);
        rc = a2fpga_proactive_bank(ss->pro, new_bank);
        if (rc != A2F_PRO_SDK_OK) {
            ss->last_sdk = rc;
            rc = fail_session(ss, A2F_PRO_FS_ERR_SDK);
            guard_exit(ss);
            return rc;
        }
        guard_exit(ss);
        ss->last_sdk = A2F_PRO_SDK_OK;
        return A2F_PRO_FS_OK;
    }
    if (ss->pro->present == 0u || ss->pro->io == 0) {
        ss->pro->bank = new_bank;
        ss->last_sdk = A2F_PRO_SDK_ABSENT;
        return A2F_PRO_FS_OK;
    }
    guard_enter(ss);
    rc = a2fpga_proactive_bank(ss->pro, new_bank);
    guard_exit(ss);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        ss->failed = 1u;
        return A2F_PRO_FS_ERR_SDK;
    }
    ss->last_sdk = A2F_PRO_SDK_OK;
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_invalidate(a2f_pro_fs_snoop_t *ss)
{
    int rc = A2F_PRO_SDK_OK;
    if (ss == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->sw_mode == 0u && ss->pro != 0 &&
        ss->pro->present != 0u && ss->pro->io != 0) {
        guard_enter(ss);
        rc = a2fpga_proactive_abort(ss->pro);
        guard_exit(ss);
    }
    ss->active = 0u;
    ss->failed = 1u;
    ss->last_sdk = rc;
    if (rc != A2F_PRO_SDK_OK && rc != A2F_PRO_SDK_ABSENT) {
        return A2F_PRO_FS_ERR_SDK;
    }
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_finish_wc_crc(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                                   uint8_t generation,
                                   a2f_pro_fs_wc_crc_t *result,
                                   uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    int rc;
    uint32_t crc = 0u;
    uint32_t lines = 0u;
    uint32_t total = 0u;
    a2f_pro_fs_wc_crc_t out;

    zero_wc_result(result, dirty);
    if (ss == 0 || ss->pro == 0 || result == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->active == 0u || ss->failed != 0u) {
        return A2F_PRO_FS_ERR_STATE;
    }
    if (owner != ss->owner) {
        return fail_session(ss, A2F_PRO_FS_ERR_OWNER);
    }
    if (generation != ss->generation) {
        return fail_session(ss, A2F_PRO_FS_ERR_GEN);
    }
    if (ss->pro->bank != ss->bank) {
        return fail_session(ss, A2F_PRO_FS_ERR_BANK);
    }

    if (ss->sw_mode) {
        if (ss->sw_observed != ss->windows ||
            ss->sw_bytes != ss->expected) {
            return fail_session(ss, A2F_PRO_FS_ERR_STATE);
        }
        out.crc32 = ss->sw_crc ^ 0xFFFFFFFFu;
        out.lines = ss->sw_lines;
        out.bytes = ss->sw_bytes;
        out.windows = ss->windows;
        out.via_hw = 0u;
        out.reserved = 0u;
        if (dirty != 0) {
            a2f_pro_sdk_sw_dirty(ss->len, dirty);
        }
        *result = out;
        ss->active = 0u;
        ss->last_sdk = A2F_PRO_SDK_OK;
        return A2F_PRO_FS_OK;
    }

    guard_enter(ss);
    rc = a2fpga_proactive_query_wc_crc(ss->pro, &crc, &lines, &total,
                                       dirty);
    if (rc != A2F_PRO_SDK_OK || total != ss->expected ||
        ss->pro->chain_windows != ss->windows ||
        ss->pro->total != ss->expected) {
        ss->last_sdk = rc;
        zero_wc_result(result, dirty);
        rc = fail_session(ss, A2F_PRO_FS_ERR_FALLBACK);
        guard_exit(ss);
        return rc;
    }
    rc = a2fpga_proactive_abort(ss->pro);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        zero_wc_result(result, dirty);
        rc = fail_session(ss, A2F_PRO_FS_ERR_FALLBACK);
        guard_exit(ss);
        return rc;
    }
    guard_exit(ss);

    out.crc32 = crc;
    out.lines = lines;
    out.bytes = total;
    out.windows = ss->windows;
    out.via_hw = 1u;
    out.reserved = 0u;
    *result = out;
    ss->active = 0u;
    ss->last_sdk = A2F_PRO_SDK_OK;
    return A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_finish(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                            uint8_t generation, const uint8_t *buf,
                            uint32_t *crc,
                            uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                            uint8_t *via_hw, uint32_t *total)
{
    int rc;
    uint32_t got_total = 0u;
    uint8_t via = 0u;

    if (ss == 0 || ss->pro == 0 || buf == 0 || crc == 0 || dirty == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    if (ss->active == 0u || ss->failed != 0u || ss->sw_mode != 0u) {
        zero_result(crc, dirty, via_hw, total);
        return A2F_PRO_FS_ERR_STATE;
    }
    if (owner != ss->owner) {
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_OWNER);
    }
    if (generation != ss->generation) {
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_GEN);
    }
    if (ss->pro->bank != ss->bank) {
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_BANK);
    }

    guard_enter(ss);
    rc = a2fpga_proactive_snapshot(ss->pro, buf, ss->len, crc, dirty, &via);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        rc = fail_session(ss, A2F_PRO_FS_ERR_SDK);
        guard_exit(ss);
        return rc;
    }
    if (via != 1u) {
        zero_result(crc, dirty, via_hw, total);
        rc = fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
        guard_exit(ss);
        return rc;
    }
    rc = a2f_pro_sdk_total(ss->pro, &got_total);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        rc = fail_session(ss, A2F_PRO_FS_ERR_SDK);
        guard_exit(ss);
        return rc;
    }
    if (got_total != ss->expected ||
        ss->pro->chain_windows != ss->windows ||
        ss->pro->total != ss->expected) {
        zero_result(crc, dirty, via_hw, total);
        rc = fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
        guard_exit(ss);
        return rc;
    }
    if (total != 0) {
        *total = got_total;
    }
    if (via_hw != 0) {
        *via_hw = 1u;
    }
    /* Release explicit ownership: disarming also guarantees no stale
     * window remains armed for the next process that reuses the buffer. */
    rc = a2fpga_proactive_abort(ss->pro);
    ss->active = 0u;
    guard_exit(ss);
    if (rc != A2F_PRO_SDK_OK) {
        ss->failed = 1u;
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        return A2F_PRO_FS_ERR_SDK;
    }
    ss->last_sdk = A2F_PRO_SDK_OK;
    return A2F_PRO_FS_OK;
}

/* ------------------------------------------------------------------ */
/* gh#52 speculative line index + software fallback                    */
/* ------------------------------------------------------------------ */

static void line_out_clear(a2f_pro_sdk_line_index_t *out)
{
    uint8_t k;
    if (out == 0) {
        return;
    }
    out->count = 0u;
    out->flags = 0u;
    for (k = 0u; k < A2F_PRO_SDK_LINE_CAP; k++) {
        out->offset[k] = 0u;
    }
}

int a2f_pro_fs_snoop_line_index(a2f_pro_fs_snoop_t *ss, uint16_t owner,
                                uint8_t generation,
                                a2f_pro_sdk_line_index_t *out)
{
    int rc;

    if (ss == 0 || ss->pro == 0 || out == 0) {
        line_out_clear(out);
        return A2F_PRO_FS_ERR_ARG;
    }
    line_out_clear(out);
    if (ss->active == 0u || ss->failed != 0u) {
        return A2F_PRO_FS_ERR_STATE;
    }
    if (owner != ss->owner) {
        return fail_session(ss, A2F_PRO_FS_ERR_OWNER);
    }
    if (generation != ss->generation) {
        return fail_session(ss, A2F_PRO_FS_ERR_GEN);
    }
    if (ss->pro->bank != ss->bank) {
        return fail_session(ss, A2F_PRO_FS_ERR_BANK);
    }
    guard_enter(ss);
    rc = a2f_pro_sdk_line_index(ss->pro, out);
    guard_exit(ss);
    ss->last_sdk = rc;
    if (rc == A2F_PRO_SDK_OK) {
        ss->line_hits++;
        ss->offsets_returned += (uint32_t)out->count;
        ss->line_slots_unused +=
            (uint32_t)(A2F_PRO_SDK_LINE_CAP - (uint32_t)out->count);
        return A2F_PRO_FS_OK;
    }
    if (rc == A2F_PRO_SDK_LINE_OVERFLOW) {
        ss->line_overflows++;
        return A2F_PRO_FS_LINE_OVERFLOW;
    }
    if (rc == A2F_PRO_SDK_LINE_UNSUPPORTED) {
        ss->line_unsupported++;
        return A2F_PRO_FS_LINE_UNSUPPORTED;
    }
    if (rc == A2F_PRO_SDK_NOTREADY) {
        /* A partial window is not a fault: never expose pending slots,
         * but leave the session alive if the publisher can still finish. */
        return A2F_PRO_FS_ERR_STATE;
    }
    if (rc == A2F_PRO_SDK_ABSENT) {
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    /* INVALID/IO/RANGE: stale/fault/owner mismatch -> abort fail-closed */
    return fail_session(ss, A2F_PRO_FS_ERR_SDK);
}

int a2f_pro_fs_line_scan(const uint8_t *buf, uint16_t len,
                         uint16_t *offsets, uint16_t capacity,
                         uint16_t *count)
{
    uint16_t i;
    uint32_t found = 0u;

    if (buf == 0 || count == 0 || (capacity != 0u && offsets == 0)) {
        if (count != 0) {
            *count = 0u;
        }
        return A2F_PRO_FS_ERR_ARG;
    }
    for (i = 0u; i < len; i++) {
        if (buf[i] == 0x0Au) {
            if (found < (uint32_t)capacity) {
                offsets[found] = i;
            }
            found++;
        }
    }
    *count = (found > 0xFFFFu) ? 0xFFFFu : (uint16_t)found;
    if (found > (uint32_t)capacity) {
        return A2F_PRO_FS_LINE_OVERFLOW;
    }
    return A2F_PRO_FS_OK;
}
