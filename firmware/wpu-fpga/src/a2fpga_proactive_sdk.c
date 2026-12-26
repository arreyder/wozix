/*
 * a2fpga_proactive_sdk.c -- portable client for the proactive engine
 * (A2-1868).  See include/a2fpga_proactive_sdk.h for the contract.
 *
 * The register map and status bits come from a2fpga_proactive.h (the
 * model header is constants only, so the SDK stays engine-free); the
 * card window is the shared $C0CC-$C0CF side-port.
 */
#include "a2fpga_proactive_sdk.h"

#include "a2fpga_proactive.h"

#define PRO_SDK_WINDOW A2F_CARD_WINDOW_BASE

#if defined(A2FPGA_SDK_DIRECT_MMIO)
/* A2-3771: firmware/maux builds can inline the slot-4 side-port into
 * volatile absolute accesses.  This is the same address the maux
 * transport pokes; only RAMRD/RAMWRT softswitch writes are special in
 * a2fpga_maux.c, so the $C0CC-$C0CF window is safe to touch directly. */
#ifndef A2FPGA_SDK_DIRECT_BASE
#define A2FPGA_SDK_DIRECT_BASE PRO_SDK_WINDOW
#endif
#define sdk_wr(s, ext_off, v)                                                \
    do {                                                                     \
        (void)(s);                                                           \
        *(volatile uint8_t *)(uint16_t)((uint16_t)(A2FPGA_SDK_DIRECT_BASE) + \
                                        (uint8_t)(ext_off)) = (uint8_t)(v);  \
    } while (0)
#define sdk_rd(s, ext_off)                                                   \
    (*(volatile uint8_t *)(uint16_t)((uint16_t)(A2FPGA_SDK_DIRECT_BASE) +   \
                                     (uint8_t)(ext_off)))
#else
static void sdk_wr(a2f_pro_sdk_t *s, uint8_t ext_off, uint8_t v)
{
    s->io->write(s->io->ctx, (uint16_t)(PRO_SDK_WINDOW + ext_off), v);
}

static uint8_t sdk_rd(a2f_pro_sdk_t *s, uint8_t ext_off)
{
    return s->io->read(s->io->ctx, (uint16_t)(PRO_SDK_WINDOW + ext_off));
}
#endif

/* A2-1913: the proactive side-port (0xC-0xE) is only visible in the
 * proactive page of the shared single-slot window.  Every public entry
 * selects that page first so the SDK cannot inherit the tap page.  The
 * bank store is a tap DATA store in bank 0, which is fail-closed in the
 * tap RTL and ignored by the engine model, so it is safe in both. */
static void sdk_page_pro(a2f_pro_sdk_t *s)
{
    sdk_wr(s, A2F_PRO_EXT_BANK, A2F_PRO_EXT_BANK_PRO);
}

/* one register access: index then data */
static void sdk_wreg(a2f_pro_sdk_t *s, uint8_t idx, uint8_t v)
{
    sdk_wr(s, A2F_PRO_EXT_IDX, idx);
    sdk_wr(s, A2F_PRO_EXT_DATA, v);
}

static uint8_t sdk_rreg(a2f_pro_sdk_t *s, uint8_t idx)
{
    sdk_wr(s, A2F_PRO_EXT_IDX, idx);
    return sdk_rd(s, A2F_PRO_EXT_DATA);
}

uint32_t a2f_pro_sdk_sw_crc32(const uint8_t *buf, uint16_t len)
{
    return a2f_pro_sdk_sw_crc32_seed(buf, len, 0xFFFFFFFFu);
}

uint32_t a2f_pro_sdk_sw_crc32_update(uint32_t state, const uint8_t *buf,
                                     uint16_t len)
{
    uint16_t i;
    unsigned k;
    if (buf == NULL) {
        return state;
    }
    for (i = 0u; i < len; i++) {
        state ^= (uint32_t)buf[i];
        for (k = 0u; k < 8u; k++) {
            state = (state & 1u) ? ((state >> 1) ^ 0xEDB88320u)
                                 : (state >> 1);
        }
    }
    return state;
}

uint32_t a2f_pro_sdk_sw_crc32_seed(const uint8_t *buf, uint16_t len,
                                   uint32_t seed)
{
    if (buf == NULL) {
        return 0u;
    }
    return a2f_pro_sdk_sw_crc32_update(seed, buf, len) ^ 0xFFFFFFFFu;
}

uint32_t a2f_pro_sdk_sw_wc_l(const uint8_t *buf, uint16_t len)
{
    uint32_t n = 0u;
    uint16_t i;
    if (buf == NULL) {
        return 0u;
    }
    for (i = 0u; i < len; i++) {
        if (buf[i] == 0x0Au) {
            n++;
        }
    }
    return n;
}

void a2f_pro_sdk_sw_dirty(uint16_t len,
                          uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    uint16_t blocks;
    uint16_t b;
    uint16_t k;
    if (dirty == NULL) {
        return;
    }
    for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
        dirty[k] = 0u;
    }
    if (len == 0u) {
        return;
    }
    /* Conservative: the software path cannot know which blocks were
     * touched silently, so it reports the whole published range. */
    blocks = (uint16_t)((len + A2F_PRO_DIRTY_GRAIN - 1u) /
                        A2F_PRO_DIRTY_GRAIN);
    for (b = 0u; b < blocks; b++) {
        dirty[b >> 3] |= (uint8_t)(1u << (b & 7u));
    }
}

int a2f_pro_sdk_dirty_test(const uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                           uint16_t block)
{
    if (dirty == NULL || block >= (uint16_t)(A2F_PRO_SDK_DIRTY_REGS * 8u)) {
        return 0;
    }
    return (dirty[block >> 3] >> (block & 7u)) & 1u;
}

int a2f_pro_sdk_probe(a2f_pro_sdk_t *s, const a2f_sdk_io_t *io)
{
    if (s == NULL || io == NULL || io->read == NULL || io->write == NULL) {
        return -1;
    }
    s->io = io;
    s->gen = 0u;
    s->id = 0u;
    s->bank = A2F_PRO_BANK_MAIN;
    s->seed = 0xFFFFFFFFu;
    s->seed_lat = 0xFFFFFFFFu;
    s->base = 0u;
    s->len = 0u;
    s->total = 0u;
    s->chain = 0u;
    s->chain_windows = 0u;
    sdk_page_pro(s);
    s->present = (sdk_rd(s, A2F_PRO_EXT_IDX) == A2F_PRO_SDK_ID) ? 1u : 0u;
    /* Same policy values as a2f_sdk_init (A2-1645 semantics): the
     * environment can force the software path even on a card-present
     * machine.  Exact matches only. */
    if (io->getenv != 0) {
        const char *no = io->getenv(io->ctx, "WOZIX_NO_OFFLOAD");
        const char *off = io->getenv(io->ctx, "WOZIX_OFFLOAD");
        if ((no != 0 && no[0] == '1' && no[1] == '\0') ||
            (off != 0 && off[0] == '0' && off[1] == '\0')) {
            s->present = 0u;
        }
    }
    return 0;
}

int a2f_pro_sdk_set_seed(a2f_pro_sdk_t *s, uint32_t seed)
{
    int k;
    if (s == NULL || !s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    s->seed = seed; /* A2-1911: the next ARM latches it; a fallback of
                     * the CURRENT window uses seed_lat */
    for (k = 0; k < 4; k++) {
        sdk_wreg(s, (uint8_t)(A2F_PRO_REG_SEED0 + k),
                 (uint8_t)((seed >> (8 * k)) & 0xFFu));
    }
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_bank(a2f_pro_sdk_t *s, uint8_t bank)
{
    if (s == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s); /* A2-3771: bank hooks must not depend on prior page */
    s->bank = bank;
    sdk_wreg(s, A2F_PRO_REG_BANK, bank);
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_abort(a2f_pro_sdk_t *s)
{
    if (s == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
    /* Any subsequent snapshot must fail closed rather than fall back to
     * a single block with partial-chain semantics. */
    s->chain = 1u;
    s->chain_windows = 0u;
    return A2F_PRO_SDK_OK;
}

static uint32_t sdk_rreg32(a2f_pro_sdk_t *s, uint8_t idx)
{
    uint32_t v = 0u;
    int k;
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(idx | 0x80u)); /* auto-increment */
    for (k = 0; k < 4; k++) {
        v |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8 * k);
    }
    return v;
}

static uint16_t sdk_rreg16(a2f_pro_sdk_t *s, uint8_t idx)
{
    uint16_t v = (uint16_t)sdk_rreg(s, idx);
    v |= (uint16_t)((uint16_t)sdk_rreg(s, (uint8_t)(idx + 1u)) << 8);
    return v;
}

int a2f_pro_sdk_counters(a2f_pro_sdk_t *s, a2f_pro_sdk_counters_t *out)
{
    if (s == NULL || out == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        out->moved = 0u;
        out->hits = 0u;
        out->range = 0u;
        out->drops = 0u;
        out->fifo = 0u;
        out->status = 0u;
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    out->status = sdk_rreg(s, A2F_PRO_REG_STATUS);
    out->moved = sdk_rreg32(s, A2F_PRO_REG_MOVED0);
    out->hits = sdk_rreg32(s, A2F_PRO_REG_HITS0);
    out->range = sdk_rreg32(s, A2F_PRO_REG_RANGE0);
    out->drops = sdk_rreg32(s, A2F_PRO_REG_DROPS0);
    out->fifo = sdk_rreg(s, A2F_PRO_REG_FIFO);
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_arm(a2f_pro_sdk_t *s, uint16_t base, uint16_t len)
{
    uint8_t st;
    uint32_t end;

    if (s == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    if (len == 0u || len > A2F_PRO_SDK_MAX_LEN || base < 0x0200u) {
        return A2F_PRO_SDK_RANGE;
    }
    end = (uint32_t)base + (uint32_t)len - 1u;
    if (end > 0xBFFFu) {
        return A2F_PRO_SDK_RANGE;
    }

    s->gen = (uint8_t)(s->gen + 1u);
    if (s->gen == 0u) {
        s->gen = 1u;
    }
    s->base = base;
    s->len = len;
    s->seed_lat = s->seed; /* the software fallback uses this window's seed */
    s->total = 0u;
    s->chain = 0u;
    s->chain_windows = 0u;

    sdk_wreg(s, A2F_PRO_REG_BANK, s->bank); /* A2-1911: pin the identity */
    sdk_wreg(s, A2F_PRO_REG_BASE_LO, (uint8_t)(base & 0xFFu));
    sdk_wreg(s, A2F_PRO_REG_BASE_HI, (uint8_t)(base >> 8));
    sdk_wreg(s, A2F_PRO_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    sdk_wreg(s, A2F_PRO_REG_LEN_HI, (uint8_t)(len >> 8));
    sdk_wreg(s, A2F_PRO_REG_GEN, s->gen);
    sdk_wreg(s, A2F_PRO_REG_IDTAG, s->id);
    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM);

    st = sdk_rreg(s, A2F_PRO_REG_STATUS);
    if ((st & A2F_PRO_ST_ERR) != 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((st & A2F_PRO_ST_ARMED) == 0u) {
        return A2F_PRO_SDK_IO;
    }
    s->chain_windows = 1u;
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_arm_continue(a2f_pro_sdk_t *s, uint16_t base,
                                  uint16_t len)
{
    uint8_t st;
    uint8_t latch;
    uint8_t ep0;
    uint8_t ep1;
    uint32_t end;

    if (s == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    if (len == 0u || len > A2F_PRO_SDK_MAX_LEN || base < 0x0200u) {
        return A2F_PRO_SDK_RANGE;
    }
    end = (uint32_t)base + (uint32_t)len - 1u;
    if (end > 0xBFFFu) {
        return A2F_PRO_SDK_RANGE;
    }

    /* Continuation keeps the previous generation tag (a live GEN change
     * while armed is the A2-1911 STALE fault); EPOCH still increments. */
    s->chain = 1u; /* any continuation request disables single-block fallback */
    ep0 = sdk_rreg(s, A2F_PRO_REG_EPOCH);
    sdk_wreg(s, A2F_PRO_REG_BANK, s->bank);
    /* A2-3771: BASE_LO..IDTAG are contiguous; burst them through the
     * auto-increment window instead of six index+data pairs (12 bytes
     * -> 7 side-port accesses).  LATCH/EPOCH are contiguous too. */
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_BASE_LO | 0x80u));
    sdk_wr(s, A2F_PRO_EXT_DATA, (uint8_t)(base & 0xFFu));
    sdk_wr(s, A2F_PRO_EXT_DATA, (uint8_t)(base >> 8));
    sdk_wr(s, A2F_PRO_EXT_DATA, (uint8_t)(len & 0xFFu));
    sdk_wr(s, A2F_PRO_EXT_DATA, (uint8_t)(len >> 8));
    sdk_wr(s, A2F_PRO_EXT_DATA, s->gen);
    sdk_wr(s, A2F_PRO_EXT_DATA, s->id);
    sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_ARM_CONTINUE);

    st = sdk_rreg(s, A2F_PRO_REG_STATUS);
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_LATCH | 0x80u));
    latch = sdk_rd(s, A2F_PRO_EXT_DATA);
    ep1 = sdk_rd(s, A2F_PRO_EXT_DATA);
    if ((st & A2F_PRO_ST_ERR) != 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((st & A2F_PRO_ST_ARMED) == 0u || (st & A2F_PRO_ST_VALID) == 0u) {
        return A2F_PRO_SDK_IO;
    }
    if (ep1 == ep0 || latch != 0u || (st & A2F_PRO_ST_BUSY) != 0u) {
        /* unsupported card (ignored CTRL bit) or stale committed latch:
         * disarm so no stale hardware snapshot can be reported */
        sdk_wreg(s, A2F_PRO_REG_CTRL, A2F_PRO_CTRL_DISARM);
        return A2F_PRO_SDK_IO;
    }
    s->base = base;
    s->len = len;
    if (s->chain_windows != 0xFFu) {
        s->chain_windows++;
    }
    return A2F_PRO_SDK_OK;
}

int a2f_pro_sdk_total(a2f_pro_sdk_t *s, uint32_t *total)
{
    if (s == NULL || total == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        *total = 0u;
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    *total = sdk_rreg32(s, A2F_PRO_REG_TOTAL0);
    s->total = *total;
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_query(a2f_pro_sdk_t *s, uint32_t *crc,
                           uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    uint8_t st;
    uint8_t st2;
    uint8_t latch;
    uint8_t gen0;
    uint8_t gen1;
    uint16_t wr0;
    uint16_t wr1;
    uint8_t ep0;
    uint8_t ep1;
    uint32_t mv0;
    uint32_t mv1;
    uint8_t ndirty;
    uint8_t k;
    uint32_t v = 0u;

    if (s == NULL || s->io == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    st = sdk_rreg(s, A2F_PRO_REG_STATUS);
    if ((st & A2F_PRO_ST_ARMED) == 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }
    if ((st & A2F_PRO_ST_VALID) == 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((st & A2F_PRO_ST_BUSY) != 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }

    /* A2-1911: only a COMMITTED sequential publication is a snapshot. */
    latch = sdk_rreg(s, A2F_PRO_REG_LATCH);
    wr0 = sdk_rreg16(s, A2F_PRO_REG_WRITTEN0);
    if (latch != 1u || wr0 != s->len) {
        return A2F_PRO_SDK_NOTREADY;
    }
    gen0 = sdk_rreg(s, A2F_PRO_REG_GEN_LAT);
    ep0 = sdk_rreg(s, A2F_PRO_REG_EPOCH);
    mv0 = sdk_rreg32(s, A2F_PRO_REG_MOVED0);

    /* CRC digest via an auto-increment burst */
    sdk_wr(s, A2F_PRO_EXT_IDX, A2F_PRO_REG_CRC0 | 0x80u);
    for (k = 0u; k < 4u; k++) {
        v |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8u * k);
    }
    if (crc != NULL) {
        *crc = v;
    }
    /* Dirty bytes: only the bytes that cover the armed length are read;
     * the rest are zeroed for a stable bitmap. */
    if (dirty != NULL) {
        for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
            dirty[k] = 0u;
        }
        ndirty = (uint8_t)((((uint32_t)s->len + A2F_PRO_DIRTY_GRAIN - 1u) /
                            A2F_PRO_DIRTY_GRAIN + 7u) / 8u);
        sdk_wr(s, A2F_PRO_EXT_IDX, A2F_PRO_REG_DIRTY0 | 0x80u);
        for (k = 0u; k < ndirty; k++) {
            dirty[k] = sdk_rd(s, A2F_PRO_EXT_DATA);
        }
    }

    /* A2-1911 post-readback re-check: any mutation, re-arm, bank switch
     * or fault interleaving the multi-byte burst invalidates. */
    st2 = sdk_rreg(s, A2F_PRO_REG_STATUS);
    gen1 = sdk_rreg(s, A2F_PRO_REG_GEN_LAT);
    ep1 = sdk_rreg(s, A2F_PRO_REG_EPOCH);
    wr1 = sdk_rreg16(s, A2F_PRO_REG_WRITTEN0);
    mv1 = sdk_rreg32(s, A2F_PRO_REG_MOVED0);
    if (st2 != st || gen1 != gen0 || ep1 != ep0 || wr1 != wr0 ||
        mv1 != mv0 ||
        (st2 & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID |
                A2F_PRO_ST_READY)) !=
            (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID | A2F_PRO_ST_READY)) {
        if (crc != NULL) {
            *crc = 0u;
        }
        if (dirty != NULL) {
            a2f_pro_sdk_sw_dirty(s->len, dirty);
        }
        return A2F_PRO_SDK_INVALID;
    }
    return A2F_PRO_SDK_OK;
}

/* A2-3786 guarded guard snapshot: STATUS plus the contiguous
 * GEN_LAT..EPOCH descriptor burst (12 bytes) and MOVED0..3.  Reading the
 * descriptor as one burst costs 13 accesses instead of eight indexed
 * reads while still checking the entire publication state. */
typedef struct {
    uint8_t status;
    uint8_t desc[12];
    uint32_t moved;
} sdk_pro_guard_t;

static void sdk_read_guard(a2f_pro_sdk_t *s, sdk_pro_guard_t *g)
{
    uint8_t k;
    g->status = sdk_rreg(s, A2F_PRO_REG_STATUS);
    sdk_wr(s, A2F_PRO_EXT_IDX,
           (uint8_t)(A2F_PRO_REG_GEN_LAT | 0x80u));
    for (k = 0u; k < 12u; k++) {
        g->desc[k] = sdk_rd(s, A2F_PRO_EXT_DATA);
    }
    g->moved = sdk_rreg32(s, A2F_PRO_REG_MOVED0);
}

static int sdk_guard_same(const sdk_pro_guard_t *a, const sdk_pro_guard_t *b)
{
    uint8_t k;
    if (a->status != b->status || a->moved != b->moved) {
        return 0;
    }
    for (k = 0u; k < 12u; k++) {
        if (a->desc[k] != b->desc[k]) {
            return 0;
        }
    }
    return 1;
}

int a2fpga_proactive_query_wc_crc(a2f_pro_sdk_t *s, uint32_t *crc,
                                  uint32_t *lines, uint32_t *total,
                                  uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS])
{
    sdk_pro_guard_t g0;
    sdk_pro_guard_t g1;
    uint32_t v_crc = 0u;
    uint32_t v_lines = 0u;
    uint32_t v_total = 0u;
    uint16_t wr0;
    uint8_t latch0;
    uint8_t fifo0;
    uint8_t k;

    if (crc != NULL) {
        *crc = 0u;
    }
    if (lines != NULL) {
        *lines = 0u;
    }
    if (total != NULL) {
        *total = 0u;
    }
    if (dirty != NULL) {
        for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
            dirty[k] = 0u;
        }
    }
    if (s == NULL || s->io == NULL || crc == NULL || lines == NULL ||
        total == NULL) {
        return -1;
    }
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    sdk_read_guard(s, &g0);
    if ((g0.status & A2F_PRO_ST_ARMED) == 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }
    if ((g0.status & A2F_PRO_ST_VALID) == 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((g0.status & A2F_PRO_ST_BUSY) != 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }
    if (g0.desc[1] != s->id || g0.desc[7] != s->bank) {
        return A2F_PRO_SDK_INVALID;
    }
    /* desc: GEN_LAT, ID_LAT, FIFO, HITS0..3, BANK, WRITTEN0/1, LATCH,
     * EPOCH.  Only a committed sequential publication is a snapshot. */
    latch0 = g0.desc[10];
    fifo0 = g0.desc[2];
    wr0 = (uint16_t)(g0.desc[8] | ((uint16_t)g0.desc[9] << 8));
    if (latch0 != 1u || wr0 != s->len || fifo0 != 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }

    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_CRC0 | 0x80u));
    for (k = 0u; k < 4u; k++) {
        v_crc |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8u * k);
    }
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_NL0 | 0x80u));
    for (k = 0u; k < 4u; k++) {
        v_lines |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8u * k);
    }
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_TOTAL0 | 0x80u));
    for (k = 0u; k < 4u; k++) {
        v_total |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8u * k);
    }
    if (dirty != NULL) {
        uint8_t ndirty = (uint8_t)((((uint32_t)s->len +
                                    A2F_PRO_DIRTY_GRAIN - 1u) /
                                   A2F_PRO_DIRTY_GRAIN + 7u) / 8u);
        sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_DIRTY0 | 0x80u));
        for (k = 0u; k < ndirty; k++) {
            dirty[k] = sdk_rd(s, A2F_PRO_EXT_DATA);
        }
    }

    sdk_read_guard(s, &g1);
    if (!sdk_guard_same(&g0, &g1) ||
        (g1.status & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID |
                      A2F_PRO_ST_READY)) !=
            (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID | A2F_PRO_ST_READY)) {
        if (dirty != NULL) {
            for (k = 0u; k < A2F_PRO_SDK_DIRTY_REGS; k++) {
                dirty[k] = 0u;
            }
        }
        return A2F_PRO_SDK_INVALID;
    }
    *crc = v_crc;
    *lines = v_lines;
    *total = v_total;
    s->total = v_total;
    return A2F_PRO_SDK_OK;
}

int a2fpga_proactive_snapshot(a2f_pro_sdk_t *s, const uint8_t *buf,
                              uint16_t len, uint32_t *crc,
                              uint8_t dirty[A2F_PRO_SDK_DIRTY_REGS],
                              uint8_t *via_hw)
{
    int rc;

    if (s == NULL || s->io == NULL || crc == NULL || dirty == NULL ||
        buf == NULL) {
        return -1;
    }
    /* A2-1911: a buffer length that does not match the ARM, or an absent
     * card, never consults hardware.  The fallback is the exact final-
     * memory CRC with the seed latched at ARM.  A2-3689: once a
     * continuation was requested, a cumulative chain digest cannot be
     * reconstructed from this single block -- fail closed. */
    if (!s->present || len != s->len) {
        if (s->chain) {
            if (crc != NULL) {
                *crc = 0u;
            }
            if (dirty != NULL) {
                uint8_t k2;
                for (k2 = 0u; k2 < A2F_PRO_SDK_DIRTY_REGS; k2++) {
                    dirty[k2] = 0u;
                }
            }
            if (via_hw != NULL) {
                *via_hw = 0u;
            }
            return A2F_PRO_SDK_INVALID;
        }
        *crc = a2f_pro_sdk_sw_crc32_seed(buf, len, s->seed_lat);
        a2f_pro_sdk_sw_dirty(len, dirty);
        if (via_hw != NULL) {
            *via_hw = 0u;
        }
        return A2F_PRO_SDK_OK;
    }
    rc = a2fpga_proactive_query(s, crc, dirty);
    if (rc == A2F_PRO_SDK_OK) {
        if (via_hw != NULL) {
            *via_hw = 1u;
        }
        return A2F_PRO_SDK_OK;
    }
    if (s->chain) {
        if (crc != NULL) {
            *crc = 0u;
        }
        if (dirty != NULL) {
            uint8_t k2;
            for (k2 = 0u; k2 < A2F_PRO_SDK_DIRTY_REGS; k2++) {
                dirty[k2] = 0u;
            }
        }
        if (via_hw != NULL) {
            *via_hw = 0u;
        }
        return A2F_PRO_SDK_INVALID;
    }
    /* Fail-closed: identical software result, conservative bitmap. */
    *crc = a2f_pro_sdk_sw_crc32_seed(buf, len, s->seed_lat);
    a2f_pro_sdk_sw_dirty(len, dirty);
    if (via_hw != NULL) {
        *via_hw = 0u;
    }
    return A2F_PRO_SDK_OK;
}

/* ------------------------------------------------------------------ */
/* gh#52 speculative line-index and guarded newline-count readback     */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t  st;
    uint8_t  gen_lat;
    uint8_t  id_lat;
    uint8_t  bank;
    uint16_t written;
    uint8_t  latch;
    uint8_t  epoch;
} sdk_guard_t;

#define SDK_GUARD_FAULT_BITS (A2F_PRO_ST_OVERFLOW | A2F_PRO_ST_STALE | \
                              A2F_PRO_ST_BADID | A2F_PRO_ST_ERR)

/* One STATUS read plus a GEN_LAT..EPOCH auto-increment burst: 15
 * side-port accesses total, covering the generation, identity, bank,
 * written count, commit latch and ARM epoch used by the readback guard. */
static void sdk_guard_read(a2f_pro_sdk_t *s, sdk_guard_t *g)
{
    uint8_t b[12];
    uint8_t k;

    g->st = sdk_rreg(s, A2F_PRO_REG_STATUS);
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_GEN_LAT | 0x80u));
    for (k = 0u; k < 12u; k++) {
        b[k] = sdk_rd(s, A2F_PRO_EXT_DATA);
    }
    g->gen_lat = b[0];
    g->id_lat = b[1];
    g->bank = b[7];
    g->written = (uint16_t)b[8] | (uint16_t)((uint16_t)b[9] << 8);
    g->latch = b[10];
    g->epoch = b[11];
}

static int sdk_guard_before(const a2f_pro_sdk_t *s, const sdk_guard_t *g)
{
    /* Sticky fault bits are definitive even after DISARM clears ARMED. */
    if ((g->st & SDK_GUARD_FAULT_BITS) != 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((g->st & A2F_PRO_ST_ARMED) == 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }
    if ((g->st & A2F_PRO_ST_VALID) == 0u) {
        return A2F_PRO_SDK_INVALID;
    }
    if (g->gen_lat != s->gen || g->id_lat != s->id ||
        g->bank != s->bank) {
        return A2F_PRO_SDK_INVALID;
    }
    if ((g->st & A2F_PRO_ST_BUSY) != 0u) {
        return A2F_PRO_SDK_NOTREADY;
    }
    if (g->latch != 1u || g->written != s->len) {
        return A2F_PRO_SDK_NOTREADY;
    }
    return A2F_PRO_SDK_OK;
}

static int sdk_guard_after(const a2f_pro_sdk_t *s, const sdk_guard_t *a,
                           const sdk_guard_t *b)
{
    if (b->st != a->st || b->gen_lat != a->gen_lat ||
        b->id_lat != a->id_lat || b->bank != a->bank ||
        b->written != a->written || b->latch != a->latch ||
        b->epoch != a->epoch ||
        b->gen_lat != s->gen || b->id_lat != s->id ||
        b->bank != s->bank ||
        b->written != s->len ||
        (b->st & SDK_GUARD_FAULT_BITS) != 0u ||
        (b->st & (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID |
                  A2F_PRO_ST_READY)) !=
            (A2F_PRO_ST_ARMED | A2F_PRO_ST_VALID | A2F_PRO_ST_READY)) {
        return A2F_PRO_SDK_INVALID;
    }
    return A2F_PRO_SDK_OK;
}

static void sdk_line_zero(a2f_pro_sdk_line_index_t *out)
{
    uint8_t k;
    out->count = 0u;
    out->flags = 0u;
    for (k = 0u; k < A2F_PRO_SDK_LINE_CAP; k++) {
        out->offset[k] = 0u;
    }
}

int a2f_pro_sdk_line_index(a2f_pro_sdk_t *s, a2f_pro_sdk_line_index_t *out)
{
    sdk_guard_t g0;
    sdk_guard_t g1;
    uint8_t lb[20];
    uint8_t caps;
    uint8_t line_caps;
    uint8_t flags;
    uint8_t count;
    uint16_t hi;
    uint8_t k;
    int rc;

    if (s == NULL || s->io == NULL || out == NULL) {
        return -1;
    }
    sdk_line_zero(out);
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    sdk_guard_read(s, &g0);
    rc = sdk_guard_before(s, &g0);
    if (rc != A2F_PRO_SDK_OK) {
        return rc;
    }
    caps = sdk_rreg(s, A2F_PRO_REG_CAPS);
    line_caps = sdk_rreg(s, A2F_PRO_REG_LINE_CAPS);
    if ((caps & A2F_PRO_CAP_LINE_INDEX) == 0u ||
        line_caps == 0x00u) {
        /* Older bitstreams without the line index advertise no CAPS bit
         * 7 (and usually return LINE_CAPS == 0): degrade to the software
         * rescan path instead of reporting a transport fault that would
         * make the FS layer abort an otherwise healthy HW session. */
        return A2F_PRO_SDK_LINE_UNSUPPORTED;
    }
    if (line_caps != A2F_PRO_SDK_LINE_CAPS) {
        return A2F_PRO_SDK_IO;
    }
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_LINE_FLAGS | 0x80u));
    for (k = 0u; k < 20u; k++) {
        lb[k] = sdk_rd(s, A2F_PRO_EXT_DATA);
    }
    sdk_guard_read(s, &g1);
    rc = sdk_guard_after(s, &g0, &g1);
    if (rc != A2F_PRO_SDK_OK) {
        sdk_line_zero(out);
        return rc;
    }
    flags = lb[0];
    count = lb[1];
    if ((flags & A2F_PRO_LINE_F_UNSUPPORTED) != 0u) {
        out->flags = A2F_PRO_SDK_LINE_F_UNSUPPORTED;
        return A2F_PRO_SDK_LINE_UNSUPPORTED;
    }
    if ((flags & A2F_PRO_LINE_F_OVERFLOW) != 0u) {
        out->flags = A2F_PRO_SDK_LINE_F_OVERFLOW;
        return A2F_PRO_SDK_LINE_OVERFLOW;
    }
    if ((flags & A2F_PRO_LINE_F_COMPLETE) == 0u ||
        (flags & (uint8_t)~(A2F_PRO_LINE_F_OVERFLOW |
                            A2F_PRO_LINE_F_UNSUPPORTED |
                            A2F_PRO_LINE_F_COMPLETE)) != 0u ||
        count > A2F_PRO_SDK_LINE_CAP) {
        return A2F_PRO_SDK_IO;
    }
    hi = (uint16_t)lb[18] | (uint16_t)((uint16_t)lb[19] << 8);
    out->count = count;
    for (k = 0u; k < count; k++) {
        out->offset[k] = (uint16_t)lb[2u + k] |
                         (uint16_t)(((hi >> k) & 1u) << 8);
    }
    return A2F_PRO_SDK_OK;
}

int a2f_pro_sdk_newline_count(a2f_pro_sdk_t *s, uint32_t *nl)
{
    sdk_guard_t g0;
    sdk_guard_t g1;
    uint32_t v = 0u;
    uint8_t k;
    int rc;

    if (s == NULL || s->io == NULL || nl == NULL) {
        return -1;
    }
    *nl = 0u;
    if (!s->present) {
        return A2F_PRO_SDK_ABSENT;
    }
    sdk_page_pro(s);
    sdk_guard_read(s, &g0);
    rc = sdk_guard_before(s, &g0);
    if (rc != A2F_PRO_SDK_OK) {
        return rc;
    }
    sdk_wr(s, A2F_PRO_EXT_IDX, (uint8_t)(A2F_PRO_REG_NL0 | 0x80u));
    for (k = 0u; k < 4u; k++) {
        v |= (uint32_t)sdk_rd(s, A2F_PRO_EXT_DATA) << (8u * k);
    }
    sdk_guard_read(s, &g1);
    rc = sdk_guard_after(s, &g0, &g1);
    if (rc != A2F_PRO_SDK_OK) {
        *nl = 0u;
        return rc;
    }
    *nl = v;
    return A2F_PRO_SDK_OK;
}
