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
    /* job_gen is intentionally left for the worker to acknowledge and
     * release its bank; try_handoff waits for worker_ack_gen before it
     * overwrites job_gen with a newer generation (no orphaned bank). */
}

/* Apply an abort in the context that owns publication. */
static void s1f_apply_abort(wpu_a2pico2_slot1_fast_t *f)
{
    s1f_clear_control(f);
    f->resets++;
    __atomic_store_n(&f->abort_pending, 0u, __ATOMIC_RELEASE);
}

static void s1f_fail(wpu_a2pico2_slot1_fast_t *f, uint8_t code)
{
    f->status = (uint8_t)(WPU_S1F_STATUS_ERR | (code & WPU_S1F_STATUS_CODE_MASK));
    f->computing = 0;
    f->pending_start = 0;
    f->result = 0;
    f->out_len = 0;
    f->out_pos = 0;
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
    __sync_synchronize();
    __atomic_store_n(&f->job_gen, gen, __ATOMIC_RELEASE);
    f->pending_start = 0;
}

/* Validate + arm a job. Never hashes and never memsets the buffer:
 * BUSY is published immediately so the guest poll always observes a
 * driven STATUS (A2-3628 FW-01, A2-3630 BUS-01). */
static void s1f_begin(wpu_a2pico2_slot1_fast_t *f)
{
    if (f->op != WPU_S1F_OP_CRC32 && f->op != WPU_S1F_OP_SHA256) {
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
    f->computing = 1;
    f->pending_start = 1;
    __sync_synchronize();
    f->status = WPU_S1F_STATUS_BUSY; /* DONE/ERR cleared by construction */
    s1f_try_handoff(f);
}

/* --- Core-0 worker ---------------------------------------------------- */
static void s1f_worker_sha_feed(wpu_a2pico2_slot1_fast_t *f,
                                const uint8_t *buf, uint16_t n)
{
    uint16_t i;
    for (i = 0; i < n; i++) {
        f->w_sha_buf[f->w_sha_used++] = buf[i];
        if (f->w_sha_used == 64) {
            s1f_sha256_block(f->w_sha_h, f->w_sha_buf);
            f->w_sha_used = 0;
        }
    }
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
    if (f->w_op == WPU_S1F_OP_CRC32) {
        uint32_t crc = f->w_crc ^ 0xFFFFFFFFu;
        f->work_out[0] = (uint8_t)crc;
        f->work_out[1] = (uint8_t)(crc >> 8);
        f->work_out[2] = (uint8_t)(crc >> 16);
        f->work_out[3] = (uint8_t)(crc >> 24);
        f->work_result = crc;
        f->work_out_len = 4;
    } else {
        uint8_t bits_b[8];
        uint32_t bits = (uint32_t)f->w_len * 8u;
        uint8_t pad = 0x80u;
        uint8_t zero = 0;
        unsigned i;
        s1f_worker_sha_feed(f, &pad, 1);
        while (f->w_sha_used != 56)
            s1f_worker_sha_feed(f, &zero, 1);
        for (i = 0; i < 8; i++)
            bits_b[i] = (uint8_t)(i < 4 ? 0 : (bits >> (8 * (7 - i))));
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
    if (f->w_consumed < f->w_len) {
        const uint8_t *src = &f->in_buf[f->w_bank][f->w_consumed];
        n = (uint16_t)(f->w_len - f->w_consumed);
        if (n > budget)
            n = budget;
        if (f->w_op == WPU_S1F_OP_CRC32)
            f->w_crc = s1f_crc32_update(f->w_crc, src, n);
        else
            s1f_worker_sha_feed(f, src, n);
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

    if (f == NULL)
        return 0;
    if (budget == 0)
        budget = 64u;
    if (f->w_active) {
        if (s1f_worker_stale(f, f->w_gen)) {
            s1f_worker_release(f);
            return 1;
        }
        return s1f_worker_advance(f, budget);
    }
    job_gen = __atomic_load_n(&f->job_gen, __ATOMIC_ACQUIRE);
    if (job_gen == 0u || job_gen == f->worker_seen_gen)
        return 0;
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
    f->w_consumed = 0;
    f->w_crc = 0xFFFFFFFFu;
    memcpy(f->w_sha_h, s1f_h0, sizeof f->w_sha_h);
    f->w_sha_used = 0;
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
    len = f->work_out_len;
    if (len > WPU_S1F_MAX_OUTPUT)
        len = WPU_S1F_MAX_OUTPUT;
    for (i = 0; i < len; i++)
        f->out_buf[i] = f->work_out[i];
    f->out_len = len;
    f->out_pos = 0;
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
    __atomic_store_n(&f->abort_pending, 1u, __ATOMIC_RELEASE);
}

void wpu_a2pico2_slot1_fast_reset(wpu_a2pico2_slot1_fast_t *f)
{
    if (f == NULL)
        return;
    memset(f, 0, sizeof *f);
    f->resets = 1u;
    __sync_synchronize();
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
        if (!f->computing)
            f->in_len = (uint16_t)((f->in_len & 0xFF00u) | val);
        break;
    case WPU_S1F_REG_LENHI:
        if (!f->computing)
            f->in_len = (uint16_t)((f->in_len & 0x00FFu) | ((uint16_t)val << 8));
        break;
    case WPU_S1F_REG_CTRL:
        f->last_ctrl = val;
        if ((val & WPU_S1F_CTRL_RESET) != 0u) {
            (void)s1f_gen_bump(f);
            s1f_apply_abort(f);
        } else if ((val & WPU_S1F_CTRL_CLEAR) != 0u) {
            if (f->computing)
                break; /* CLEAR ignored while BUSY; RESET aborts */
            f->status &= (uint8_t)~(WPU_S1F_STATUS_DONE | WPU_S1F_STATUS_ERR);
            f->in_staged = 0;
            f->in_len = 0;
            f->out_len = 0;
            f->out_pos = 0;
            f->result = 0;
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
    case WPU_S1F_REG_CAPS: return WPU_S1F_CAPS;
    case WPU_S1F_REG_STATUS: return f->status;
    case WPU_S1F_REG_CTRL: return f->last_ctrl;
    case WPU_S1F_REG_FIFO:
        if (f->computing)
            return 0; /* no output is published until DONE */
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
