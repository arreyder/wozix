/*
 * a2fpga_proactive_fs.c -- sequential FS read-buffer snoop session
 * prototype (A2-3771).  See include/a2fpga_proactive_fs.h for the
 * ownership/generation/bank-coherence contract.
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

/* Abort ownership of the card and make sure no later SDK snapshot can
 * report the abandoned chain as a single-window result. */
static int fail_session(a2f_pro_fs_snoop_t *ss, int code)
{
    if (ss != 0) {
        if (ss->pro != 0 && ss->pro->present != 0u &&
            ss->pro->io != 0) {
            (void)a2fpga_proactive_abort(ss->pro);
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
    ss->last_sdk = A2F_PRO_FS_OK;
}

int a2f_pro_fs_snoop_begin(a2f_pro_fs_snoop_t *ss, a2f_pro_sdk_t *pro,
                           uint16_t owner, uint8_t generation, uint8_t bank,
                           uint16_t base, uint16_t len)
{
    int rc;
    uint8_t id;

    if (ss == 0 || pro == 0) {
        return A2F_PRO_FS_ERR_ARG;
    }
    /* A new begin replaces any old session object; if the old one was
     * still active on a live card, disarm it before re-owning the card. */
    if (ss->active != 0u && ss->pro != 0 && ss->pro->present != 0u &&
        ss->pro->io != 0) {
        (void)a2fpga_proactive_abort(ss->pro);
    }
    a2f_pro_fs_snoop_reset(ss);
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
    if (pro->present == 0u || pro->io == 0) {
        ss->failed = 1u;
        ss->last_sdk = A2F_PRO_SDK_ABSENT;
        return A2F_PRO_FS_ERR_SDK;
    }

    rc = a2fpga_proactive_bank(pro, bank);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    id = derive_idtag(owner, generation);
    ss->idtag = id;
    pro->id = id; /* latched by ARM; verified by hardware IDTAG checks */

    rc = a2fpga_proactive_arm(pro, base, len);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    if (pro->chain_windows != 1u || pro->base != base || pro->len != len) {
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
    }
    ss->expected = (uint32_t)len;
    ss->windows = 1u;
    ss->active = 1u;
    ss->failed = 0u;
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
    if (ss->expected > (0xFFFFFFFFu - (uint32_t)len)) {
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
    }

    rc = a2fpga_proactive_arm_continue(ss->pro, base, len);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    if (ss->pro->chain_windows != (uint16_t)(ss->windows + 1u) ||
        ss->pro->base != base || ss->pro->len != len) {
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
    }
    ss->base = base;
    ss->len = len;
    ss->expected += (uint32_t)len;
    ss->windows++;
    ss->last_sdk = A2F_PRO_SDK_OK;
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
        rc = a2fpga_proactive_bank(ss->pro, new_bank);
        if (rc != A2F_PRO_SDK_OK) {
            ss->last_sdk = rc;
            return fail_session(ss, A2F_PRO_FS_ERR_SDK);
        }
        return A2F_PRO_FS_OK;
    }
    rc = a2fpga_proactive_bank(ss->pro, new_bank);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        ss->failed = 1u;
        return A2F_PRO_FS_ERR_SDK;
    }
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
    if (ss->active == 0u || ss->failed != 0u) {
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

    rc = a2fpga_proactive_snapshot(ss->pro, buf, ss->len, crc, dirty, &via);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    if (via != 1u) {
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
    }
    rc = a2f_pro_sdk_total(ss->pro, &got_total);
    if (rc != A2F_PRO_SDK_OK) {
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_SDK);
    }
    if (got_total != ss->expected ||
        ss->pro->chain_windows != ss->windows ||
        ss->pro->total != ss->expected) {
        zero_result(crc, dirty, via_hw, total);
        return fail_session(ss, A2F_PRO_FS_ERR_VERIFY);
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
    if (rc != A2F_PRO_SDK_OK) {
        ss->failed = 1u;
        ss->last_sdk = rc;
        zero_result(crc, dirty, via_hw, total);
        return A2F_PRO_FS_ERR_SDK;
    }
    ss->last_sdk = A2F_PRO_SDK_OK;
    return A2F_PRO_FS_OK;
}
