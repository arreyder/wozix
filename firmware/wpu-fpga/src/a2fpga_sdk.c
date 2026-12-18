/*
 * a2fpga_sdk.c — portable client SDK for the A2FPGA bulk-I/O engine and
 * streaming reducer. See include/a2fpga_sdk.h. No dynamic allocation;
 * only uint8_t/uint16_t/uint32_t; every path goes through the caller's
 * transport so the same code runs on a maux guest and in the host
 * model tests.
 */
#include "a2fpga_sdk.h"

#include "a2fpga_bulkio.h"
#include "a2fpga_reducer.h"

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

/* //e 80-column text-page address: three 40-byte rows per 128-byte
 * block. Inlined (A2-1674) so the portable SDK carries no dependency on
 * the host model TU (a2fpga_bulkio.c) -- the guest links the SDK alone. */
static uint16_t sdk_text_addr(uint16_t base, uint8_t row, uint8_t c)
{
    return (uint16_t)(base + (uint16_t)(row & 7u) * 0x0080u +
                      (uint16_t)(row >> 3) * A2F_BULKIO_SCROLL_ROW_STRIDE + c);
}

static int sdk_streq(const char *a, const char *b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

static uint8_t sdk_rd(const a2f_sdk_t *s, uint16_t addr)
{
    return s->io->read(s->io->ctx, addr);
}

static void sdk_wr(const a2f_sdk_t *s, uint16_t addr, uint8_t v)
{
    s->io->write(s->io->ctx, addr, v);
}

static void sdk_set_ramrd(const a2f_sdk_t *s, uint8_t aux)
{
    sdk_wr(s, aux ? A2F_BULKIO_SW_RAMRD_ON : A2F_BULKIO_SW_RAMRD_OFF, 0u);
}

static void sdk_set_ramwrt(const a2f_sdk_t *s, uint8_t aux)
{
    sdk_wr(s, aux ? A2F_BULKIO_SW_RAMWRT_ON : A2F_BULKIO_SW_RAMWRT_OFF, 0u);
}

/* ------------------------------------------------------------------ */
/* Init / policy                                                       */
/* ------------------------------------------------------------------ */

int a2f_sdk_init(a2f_sdk_t *s, const a2f_sdk_io_t *io)
{
    if (s == 0 || io == 0 || io->read == 0 || io->write == 0) {
        return -1;
    }
    /* no memset dependency: clear field by field */
    s->io = io;
    s->bulkio_present = 0u;
    s->reducer_present = 0u;
    s->bulkio_caps = 0u;
    s->reducer_caps = 0u;
    s->offload_disabled = 0u;
    s->min_copy = A2F_SDK_MIN_COPY;
    s->min_fill = A2F_SDK_MIN_FILL;
    s->min_scroll = A2F_SDK_MIN_SCROLL;
    s->min_sum32 = A2F_SDK_MIN_SUM32;
    s->min_minmax = A2F_SDK_MIN_MINMAX;
    s->min_match = A2F_SDK_MIN_MATCH;
    s->min_hist = A2F_SDK_MIN_HIST;
    s->min_hash = A2F_SDK_MIN_HASH;
    s->lanes = A2F_RDC_LANES_4;

    if (sdk_rd(s, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO) ==
            A2F_BULKIO_ID &&
        sdk_rd(s, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI) == A2F_BULKIO_VER) {
        s->bulkio_present = 1u;
        s->bulkio_caps = sdk_rd(s, A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO);
    }
    if (sdk_rd(s, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX) == A2F_SDK_REDUCER_ID) {
        s->reducer_present = 1u;
        sdk_wr(s, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX, A2F_RDC_REG_CAPS);
        s->reducer_caps = sdk_rd(s, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
    }
    if (io->getenv != 0) {
        const char *no = io->getenv(io->ctx, "WOZIX_NO_OFFLOAD");
        const char *off = io->getenv(io->ctx, "WOZIX_OFFLOAD");
        if (sdk_streq(no, "1") || sdk_streq(off, "0")) {
            s->offload_disabled = 1u;
        }
    }
    return 0;
}

int a2f_sdk_set_lanes(a2f_sdk_t *s, uint8_t lanes)
{
    if (s == 0) {
        return -1;
    }
    if (lanes != A2F_RDC_LANES_1 && lanes != A2F_RDC_LANES_2 &&
        lanes != A2F_RDC_LANES_4) {
        return -1;
    }
    s->lanes = lanes;
    return 0;
}

int a2f_sdk_hw_ok(const a2f_sdk_t *s, uint16_t min_len, uint16_t len)
{
    if (s == 0 || s->io == 0 || s->offload_disabled || len == 0u) {
        return 0;
    }
    return (len >= min_len) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Software primitives (transport-based)                               */
/* ------------------------------------------------------------------ */

static uint16_t sdk_ram_hi(uint8_t aux)
{
    (void)aux;
    return A2F_BULKIO_RAM_HI;
}

int32_t a2f_sdk_sw_copy(a2f_sdk_t *s, uint16_t src, uint16_t dst, uint16_t len,
                        uint8_t src_aux, uint8_t dst_aux, uint8_t ovl_safe)
{
    uint8_t saved_rd;
    uint8_t saved_wr;
    uint16_t eff = len;
    uint32_t i;

    if (s == 0 || s->io == 0) {
        return -1;
    }
    if (src < A2F_BULKIO_RAM_LO || src > A2F_BULKIO_RAM_HI ||
        dst < A2F_BULKIO_RAM_LO || dst > A2F_BULKIO_RAM_HI) {
        return -1;
    }
    if (eff > (uint16_t)(sdk_ram_hi(src_aux) - src + 1u)) {
        eff = (uint16_t)(sdk_ram_hi(src_aux) - src + 1u);
    }
    if (eff > (uint16_t)(sdk_ram_hi(dst_aux) - dst + 1u)) {
        eff = (uint16_t)(sdk_ram_hi(dst_aux) - dst + 1u);
    }
    if (eff == 0u) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    saved_wr = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMWRT) & 0x80u) ? 1u : 0u);
    sdk_set_ramrd(s, 0u);  /* reads come from the source selection below */
    sdk_set_ramwrt(s, 0u);
    if (eff > 0u) {
        int same = (src_aux == dst_aux);
        int back = same && ovl_safe && dst > src &&
                   dst <= (uint16_t)(src + eff - 1u);
        if (back) {
            for (i = eff; i > 0u; i--) {
                uint16_t o = (uint16_t)(i - 1u);
                sdk_set_ramrd(s, src_aux);
                {
                    uint8_t v = sdk_rd(s, (uint16_t)(src + o));
                    sdk_set_ramrd(s, saved_rd);
                    sdk_set_ramwrt(s, dst_aux);
                    sdk_wr(s, (uint16_t)(dst + o), v);
                    sdk_set_ramwrt(s, saved_wr);
                }
            }
        } else {
            for (i = 0u; i < eff; i++) {
                uint8_t v;
                sdk_set_ramrd(s, src_aux);
                v = sdk_rd(s, (uint16_t)(src + i));
                sdk_set_ramrd(s, saved_rd);
                sdk_set_ramwrt(s, dst_aux);
                sdk_wr(s, (uint16_t)(dst + i), v);
                sdk_set_ramwrt(s, saved_wr);
            }
        }
    }
    sdk_set_ramrd(s, saved_rd);
    sdk_set_ramwrt(s, saved_wr);
    return (int32_t)eff;
}

int32_t a2f_sdk_sw_fill(a2f_sdk_t *s, uint16_t dst, uint16_t len,
                        uint8_t dst_aux, uint8_t pat)
{
    uint8_t saved_wr;
    uint16_t eff = len;
    uint32_t i;

    if (s == 0 || s->io == 0 ||
        dst < A2F_BULKIO_RAM_LO || dst > A2F_BULKIO_RAM_HI) {
        return -1;
    }
    if (eff > (uint16_t)(sdk_ram_hi(dst_aux) - dst + 1u)) {
        eff = (uint16_t)(sdk_ram_hi(dst_aux) - dst + 1u);
    }
    if (eff == 0u) {
        return -1;
    }
    saved_wr = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMWRT) & 0x80u) ? 1u : 0u);
    sdk_set_ramwrt(s, dst_aux);
    for (i = 0u; i < eff; i++) {
        sdk_wr(s, (uint16_t)(dst + i), pat);
    }
    sdk_set_ramwrt(s, saved_wr);
    return (int32_t)eff;
}

int32_t a2f_sdk_sw_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat)
{
    uint8_t saved_rd;
    uint8_t saved_wr;
    uint8_t row;
    uint8_t c;
    int32_t moved = 0;

    if (s == 0 || s->io == 0) {
        return -1;
    }
    if (base != 0x0400u && base != 0x0800u) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    saved_wr = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMWRT) & 0x80u) ? 1u : 0u);
    for (row = 0u; row < 23u; row++) {
        for (c = 0u; c < 40u; c++) {
            uint16_t src_a = sdk_text_addr(base, (uint8_t)(row + 1u), c);
            uint16_t dst_a = sdk_text_addr(base, row, c);
            uint8_t v;
            sdk_set_ramrd(s, 0u);
            sdk_set_ramwrt(s, 0u);
            v = sdk_rd(s, src_a);
            sdk_set_ramwrt(s, 0u);
            sdk_wr(s, dst_a, v);
            sdk_set_ramrd(s, 1u);
            sdk_set_ramwrt(s, 1u);
            v = sdk_rd(s, src_a);
            sdk_wr(s, dst_a, v);
            moved += 2;
        }
    }
    for (c = 0u; c < 40u; c++) {
        uint16_t dst_a = sdk_text_addr(base, 23u, c);
        sdk_set_ramrd(s, 0u);
        sdk_set_ramwrt(s, 0u);
        sdk_wr(s, dst_a, pat);
        sdk_set_ramrd(s, 1u);
        sdk_set_ramwrt(s, 1u);
        sdk_wr(s, dst_a, pat);
        moved += 2;
    }
    sdk_set_ramrd(s, saved_rd);
    sdk_set_ramwrt(s, saved_wr);
    return moved;
}

/* Read one stream byte with the requested space, using the transport's
 * current mapping model: MAIN and AUX select RAMRD; LC1 reads through
 * the caller's LC mapping. */
static uint8_t sdk_stream_byte(a2f_sdk_t *s, uint16_t addr, uint16_t i,
                               a2f_sdk_space_t space)
{
    if (space == A2F_SDK_SPACE_AUX) {
        sdk_set_ramrd(s, 1u);
    } else {
        sdk_set_ramrd(s, 0u);
    }
    return sdk_rd(s, (uint16_t)(addr + i));
}

int a2f_sdk_sw_sum32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out)
{
    uint32_t sum = 0u;
    uint16_t i;
    uint8_t saved_rd;
    if (s == 0 || s->io == 0 || out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        sum += sdk_stream_byte(s, addr, i, space);
    }
    *out = sum;
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_minmax(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                      a2f_sdk_space_t space, uint8_t *min_out, uint8_t *max_out)
{
    uint8_t mn = 0xFFu;
    uint8_t mx = 0x00u;
    uint8_t saved_rd;
    int seen = 0;
    uint16_t i;
    if (s == 0 || s->io == 0 || min_out == 0 || max_out == 0 || len == 0u) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        uint8_t b = sdk_stream_byte(s, addr, i, space);
        if (!seen || b < mn) {
            mn = b;
        }
        if (!seen || b > mx) {
            mx = b;
        }
        seen = 1;
    }
    *min_out = mn;
    *max_out = mx;
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

static int sdk_masked_match(const uint8_t *w, const uint8_t *pat,
                            const uint8_t *mask, uint8_t patlen)
{
    uint8_t k;
    for (k = 0u; k < patlen; k++) {
        if ((uint8_t)(w[k] & mask[k]) != (uint8_t)(pat[k] & mask[k])) {
            return 0;
        }
    }
    return 1;
}

int a2f_sdk_sw_match(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, const uint8_t pat[4],
                     const uint8_t mask[4], uint8_t patlen, uint32_t *out)
{
    uint32_t count = 0u;
    uint16_t i;
    uint8_t saved_rd;
    if (s == 0 || s->io == 0 || pat == 0 || mask == 0 || out == 0 ||
        patlen < 1u || patlen > 4u) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i + (uint16_t)patlen <= len; i++) {
        uint8_t w[4];
        uint8_t k;
        for (k = 0u; k < patlen; k++) {
            w[k] = sdk_stream_byte(s, addr, (uint16_t)(i + k), space);
        }
        if (sdk_masked_match(w, pat, mask, patlen)) {
            count++;
        }
    }
    *out = count;
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_hist_bin(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                        a2f_sdk_space_t space, uint8_t bin, uint16_t *out)
{
    uint32_t count = 0u;
    uint16_t i;
    uint8_t saved_rd;
    if (s == 0 || s->io == 0 || out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        if (sdk_stream_byte(s, addr, i, space) == bin) {
            count++;
        }
    }
    *out = (uint16_t)((count > 0xFFFFu) ? 0xFFFFu : count);
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_crc32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                          a2f_sdk_space_t space, uint32_t seed, uint32_t *out)
{
    uint32_t crc = seed; /* pre-final-xor running state */
    uint16_t i;
    uint8_t saved_rd;
    if (s == 0 || s->io == 0 || out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        crc ^= sdk_stream_byte(s, addr, i, space);
        {
            uint8_t k;
            for (k = 0u; k < 8u; k++) {
                crc = (crc >> 1) ^
                      (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
            }
        }
    }
    *out = crc ^ 0xFFFFFFFFu;
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_crc32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out)
{
    return a2f_sdk_sw_crc32_seed(s, addr, len, space, 0xFFFFFFFFu, out);
}

int a2f_sdk_sw_adler32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                            a2f_sdk_space_t space, uint32_t seed,
                            uint32_t *out)
{
    uint32_t a = seed & 0xFFFFu;
    uint32_t b = (seed >> 16) & 0xFFFFu;
    uint16_t i;
    uint8_t saved_rd;

    if (s == 0 || s->io == 0 || out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        a = (a + (uint32_t)sdk_stream_byte(s, addr, i, space)) % 65521u;
        b = (b + a) % 65521u;
    }
    *out = a | (b << 16);
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_dual(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                    a2f_sdk_space_t space, uint32_t seed_crc,
                    uint32_t seed_adler, uint32_t *crc_out,
                    uint32_t *adler_out)
{
    uint32_t crc = seed_crc; /* pre-final-xor running state */
    uint32_t a = seed_adler & 0xFFFFu;
    uint32_t b = (seed_adler >> 16) & 0xFFFFu;
    uint16_t i;
    uint8_t saved_rd;

    if (s == 0 || s->io == 0 || crc_out == 0 || adler_out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        uint8_t v = sdk_stream_byte(s, addr, i, space);
        uint8_t k;
        crc ^= v;
        for (k = 0u; k < 8u; k++) {
            crc = (crc >> 1) ^
                  (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
        a = (a + (uint32_t)v) % 65521u;
        b = (b + a) % 65521u;
    }
    *crc_out = crc ^ 0xFFFFFFFFu;
    *adler_out = a | (b << 16);
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

int a2f_sdk_sw_fnv1a(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint32_t *out)
{
    uint32_t h = 0x811C9DC5u;
    uint16_t i;
    uint8_t saved_rd;
    if (s == 0 || s->io == 0 || out == 0) {
        return -1;
    }
    saved_rd = (uint8_t)((sdk_rd(s, A2F_BULKIO_SW_RDRAMRD) & 0x80u) ? 1u : 0u);
    for (i = 0u; i < len; i++) {
        h = (h ^ sdk_stream_byte(s, addr, i, space)) * 16777619u;
    }
    *out = h;
    sdk_set_ramrd(s, saved_rd);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Hardware wrappers                                                   */
/* ------------------------------------------------------------------ */

static int sdk_hw_bulkio_wait(a2f_sdk_t *s)
{
    uint16_t guard;
    for (guard = 0u; guard < 0x4000u; guard++) {
        uint8_t st = sdk_rd(s, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL);
        if ((st & A2F_BULK_ST_BUSY) == 0u) {
            uint8_t err = sdk_rd(s, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI);
            return (err == A2F_BULK_ERR_NONE) ? 0 : -1;
        }
    }
    return -1;
}

static int sdk_hw_copy(a2f_sdk_t *s, uint16_t src, uint16_t dst, uint16_t len,
                       uint8_t src_aux, uint8_t dst_aux, uint8_t ovl_safe)
{
    uint8_t mode = A2F_BULK_OP_COPY;
    if (src_aux) {
        mode |= A2F_BULK_SRC_AUX;
    }
    if (dst_aux) {
        mode |= A2F_BULK_DST_AUX;
    }
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_LO, (uint8_t)(src & 0xFFu));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_SRC_HI, (uint8_t)(src >> 8));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO, (uint8_t)(dst & 0xFFu));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI, (uint8_t)(dst >> 8));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI, (uint8_t)(len >> 8));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_MODE, mode);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL,
           (uint8_t)(ovl_safe ? A2F_BULK_CTRL_OVL_SAFE : 0u));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL,
           (uint8_t)((ovl_safe ? A2F_BULK_CTRL_OVL_SAFE : 0u) |
                     A2F_BULK_CTRL_START));
    return sdk_hw_bulkio_wait(s);
}

static int sdk_hw_fill(a2f_sdk_t *s, uint16_t dst, uint16_t len,
                       uint8_t dst_aux, uint8_t pat)
{
    uint8_t mode = A2F_BULK_OP_FILL;
    if (dst_aux) {
        mode |= A2F_BULK_DST_AUX;
    }
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_DST_LO, (uint8_t)(dst & 0xFFu));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_DST_HI, (uint8_t)(dst >> 8));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_LEN_HI, (uint8_t)(len >> 8));
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_PAT, pat);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_MODE, mode);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    return sdk_hw_bulkio_wait(s);
}

static int sdk_hw_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat)
{
    uint8_t mode = A2F_BULK_OP_SCROLL;
    if (base == 0x0800u) {
        mode |= A2F_BULK_MODE_PAGE2;
    }
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_PAT, pat);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_MODE, mode);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_ROW, 0x17u);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_STRIDE, 0x28u);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_BULK_REG_CTRL, A2F_BULK_CTRL_START);
    return sdk_hw_bulkio_wait(s);
}

static void sdk_rdc_write(a2f_sdk_t *s, uint8_t idx, uint8_t v)
{
    sdk_wr(s, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX, idx);
    sdk_wr(s, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA, v);
}

static uint8_t sdk_rdc_read(a2f_sdk_t *s, uint8_t idx)
{
    sdk_wr(s, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX, idx);
    return sdk_rd(s, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA);
}

static uint32_t sdk_rdc_read32(a2f_sdk_t *s, uint8_t idx)
{
    uint32_t v = 0u;
    uint8_t k;
    sdk_wr(s, A2F_BULKIO_BASE + A2F_RDC_EXT_IDX,
           (uint8_t)(idx | A2F_RDC_IDX_AUTO));
    for (k = 0u; k < 4u; k++) {
        v |= (uint32_t)sdk_rd(s, A2F_BULKIO_BASE + A2F_RDC_EXT_DATA)
             << (8u * k);
    }
    return v;
}

static int sdk_hw_reducer(a2f_sdk_t *s, uint8_t op, uint8_t lanes,
                          uint16_t addr, uint16_t len, a2f_sdk_space_t space,
                          const uint8_t pat[4], const uint8_t mask[4],
                          uint8_t patlen, uint8_t hist_bin,
                          const uint32_t *seed)
{
    uint16_t guard;
    uint8_t ctrl = 0u;

    if (space == A2F_SDK_SPACE_AUX) {
        ctrl |= A2F_RDC_CTRL_SRC_AUX;
    } else if (space == A2F_SDK_SPACE_LC1) {
        ctrl |= A2F_RDC_CTRL_LC_EN;
    }
    sdk_rdc_write(s, A2F_RDC_REG_OP, op);
    sdk_rdc_write(s, A2F_RDC_REG_LANES, lanes);
    sdk_rdc_write(s, A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    sdk_rdc_write(s, A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    sdk_rdc_write(s, A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    sdk_rdc_write(s, A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    if (op == A2F_RDC_OP_MATCH) {
        uint8_t k;
        sdk_rdc_write(s, A2F_RDC_REG_PATLEN, patlen);
        for (k = 0u; k < 4u; k++) {
            sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_PAT0 + k), pat[k]);
            sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_MASK0 + k),
                          (mask != 0) ? mask[k] : 0xFFu);
        }
    }
    if (op == A2F_RDC_OP_HIST) {
        sdk_rdc_write(s, A2F_RDC_REG_HIST_IDX, hist_bin);
    }
    if (seed != 0) {
        uint8_t k;
        for (k = 0u; k < 4u; k++) {
            sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_CRC_SEED + k),
                          (uint8_t)((*seed >> (8u * k)) & 0xFFu));
        }
    }
    sdk_rdc_write(s, A2F_RDC_REG_CTRL, ctrl);
    sdk_rdc_write(s, A2F_RDC_REG_CTRL, (uint8_t)(ctrl | A2F_RDC_CTRL_START));
    for (guard = 0u; guard < 0x4000u; guard++) {
        uint8_t st = sdk_rdc_read(s, A2F_RDC_REG_STATUS);
        if ((st & A2F_RDC_ST_BUSY) == 0u) {
            uint8_t err = sdk_rdc_read(s, A2F_RDC_REG_ERRCODE);
            return (err == A2F_RDC_ERR_NONE) ? 0 : -1;
        }
    }
    return -1;
}

/* A2-1688: two configurable streaming lanes in one pass. */
static int sdk_hw_lanes(a2f_sdk_t *s, uint8_t cfg, uint16_t addr, uint16_t len,
                        a2f_sdk_space_t space, uint32_t seed0, uint32_t seed1,
                        uint32_t *out0, uint32_t *out1)
{
    uint16_t guard;
    uint8_t ctrl = 0u;
    uint8_t k;

    if (space == A2F_SDK_SPACE_AUX) {
        ctrl |= A2F_RDC_CTRL_SRC_AUX;
    } else if (space == A2F_SDK_SPACE_LC1) {
        ctrl |= A2F_RDC_CTRL_LC_EN;
    }
    sdk_rdc_write(s, A2F_RDC_REG_OP, A2F_RDC_OP_LANES);
    sdk_rdc_write(s, A2F_RDC_REG_LANES, A2F_RDC_LANES_1);
    sdk_rdc_write(s, A2F_RDC_REG_LANECFG, cfg);
    for (k = 0u; k < 4u; k++) {
        sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_CRC_SEED + k),
                      (uint8_t)((seed0 >> (8u * k)) & 0xFFu));
        sdk_rdc_write(s, (uint8_t)(A2F_RDC_REG_LANE1_SEED + k),
                      (uint8_t)((seed1 >> (8u * k)) & 0xFFu));
    }
    sdk_rdc_write(s, A2F_RDC_REG_SRC_LO, (uint8_t)(addr & 0xFFu));
    sdk_rdc_write(s, A2F_RDC_REG_SRC_HI, (uint8_t)(addr >> 8));
    sdk_rdc_write(s, A2F_RDC_REG_LEN_LO, (uint8_t)(len & 0xFFu));
    sdk_rdc_write(s, A2F_RDC_REG_LEN_HI, (uint8_t)(len >> 8));
    sdk_rdc_write(s, A2F_RDC_REG_CTRL, ctrl);
    sdk_rdc_write(s, A2F_RDC_REG_CTRL, (uint8_t)(ctrl | A2F_RDC_CTRL_START));
    for (guard = 0u; guard < 0x4000u; guard++) {
        uint8_t st = sdk_rdc_read(s, A2F_RDC_REG_STATUS);
        if ((st & A2F_RDC_ST_BUSY) == 0u) {
            uint8_t err = sdk_rdc_read(s, A2F_RDC_REG_ERRCODE);
            if (err != A2F_RDC_ERR_NONE) {
                return -1;
            }
            *out0 = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);
            *out1 = sdk_rdc_read32(s, A2F_RDC_REG_LANE1_HASH);
            return 0;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* High-level policy wrappers                                          */
/* ------------------------------------------------------------------ */

int32_t a2f_sdk_copy(a2f_sdk_t *s, uint16_t src, uint16_t dst, uint16_t len,
                     uint8_t src_aux, uint8_t dst_aux, uint8_t ovl_safe)
{
    if (a2f_sdk_hw_ok(s, s->min_copy, len) && s->bulkio_present) {
        if (sdk_hw_copy(s, src, dst, len, src_aux, dst_aux, ovl_safe) == 0) {
            return (int32_t)len;
        }
    }
    return a2f_sdk_sw_copy(s, src, dst, len, src_aux, dst_aux, ovl_safe);
}

int32_t a2f_sdk_fill(a2f_sdk_t *s, uint16_t dst, uint16_t len, uint8_t dst_aux,
                     uint8_t pat)
{
    if (s == 0 || s->io == 0) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_fill, len) && s->bulkio_present) {
        if (sdk_hw_fill(s, dst, len, dst_aux, pat) == 0) {
            return (int32_t)len;
        }
    }
    return a2f_sdk_sw_fill(s, dst, len, dst_aux, pat);
}

int32_t a2f_sdk_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat)
{
    if (s == 0 || s->io == 0) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_scroll, 1u) && s->bulkio_present) {
        if (sdk_hw_scroll(s, base, pat) == 0) {
            return 1920;
        }
    }
    return a2f_sdk_sw_scroll(s, base, pat);
}

int a2f_sdk_sum32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out)
{
    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_sum32, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_SUM32, s->lanes, addr, len,
                           space, 0, 0, 1u, 0u, 0) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_TOTAL_SUM);
            return 0;
        }
    }
    return a2f_sdk_sw_sum32(s, addr, len, space, out);
}

int a2f_sdk_minmax(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                   a2f_sdk_space_t space, uint8_t *min_out, uint8_t *max_out)
{
    if (s == 0 || s->io == 0 || min_out == 0 || max_out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_minmax, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_MINMAX, s->lanes, addr, len,
                           space, 0, 0, 1u, 0u, 0) == 0) {
            *min_out = sdk_rdc_read(s, A2F_RDC_REG_TOTAL_MIN);
            *max_out = sdk_rdc_read(s, A2F_RDC_REG_TOTAL_MAX);
            return 0;
        }
    }
    return a2f_sdk_sw_minmax(s, addr, len, space, min_out, max_out);
}

int a2f_sdk_match(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, const uint8_t pat[4],
                  const uint8_t mask[4], uint8_t patlen, uint32_t *out)
{
    if (s == 0 || s->io == 0 || pat == 0 || mask == 0 || out == 0 ||
        patlen < 1u || patlen > 4u || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_match, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_MATCH, s->lanes, addr, len,
                           space, pat, mask, patlen, 0u, 0) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_TOTAL_MATCH);
            return 0;
        }
    }
    return a2f_sdk_sw_match(s, addr, len, space, pat, mask, patlen, out);
}

int a2f_sdk_hist_bin(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                     a2f_sdk_space_t space, uint8_t bin, uint16_t *out)
{
    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hist, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_HIST, s->lanes, addr, len,
                           space, 0, 0, 1u, bin, 0) == 0) {
            uint32_t total = 0u;
            uint8_t lane;
            uint8_t st = sdk_rdc_read(s, A2F_RDC_REG_STATUS);
            uint8_t active = (uint8_t)((st >> 4) & 0x03u);
            active = (uint8_t)((active == 2u) ? 4u
                                             : (active == 1u ? 2u : 1u));
            for (lane = 0u; lane < active; lane++) {
                sdk_rdc_write(s, A2F_RDC_REG_LANE_SEL, lane);
                sdk_rdc_write(s, A2F_RDC_REG_HIST_IDX, bin);
                total += (uint32_t)sdk_rdc_read(s, A2F_RDC_REG_HIST_LO) |
                         ((uint32_t)sdk_rdc_read(s, A2F_RDC_REG_HIST_HI)
                          << 8);
            }
            *out = (uint16_t)((total > 0xFFFFu) ? 0xFFFFu : total);
            return 0;
        }
    }
    return a2f_sdk_sw_hist_bin(s, addr, len, space, bin, out);
}

int a2f_sdk_crc32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out)
{
    uint32_t fresh = 0xFFFFFFFFu; /* write it: CRC_SEED persists across ops */

    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hash, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_CRC32, A2F_RDC_LANES_1, addr, len,
                           space, 0, 0, 1u, 0u, &fresh) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);
            return 0;
        }
    }
    return a2f_sdk_sw_crc32(s, addr, len, space, out);
}

int a2f_sdk_crc32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                       a2f_sdk_space_t space, uint32_t seed, uint32_t *out)
{
    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hash, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_CRC32, A2F_RDC_LANES_1, addr, len,
                           space, 0, 0, 1u, 0u, &seed) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);
            return 0;
        }
    }
    return a2f_sdk_sw_crc32_seed(s, addr, len, space, seed, out);
}

int a2f_sdk_adler32_seed(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                         a2f_sdk_space_t space, uint32_t seed, uint32_t *out)
{
    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hash, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_ADLER32, A2F_RDC_LANES_1, addr, len,
                           space, 0, 0, 1u, 0u, &seed) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);
            return 0;
        }
    }
    return a2f_sdk_sw_adler32_seed(s, addr, len, space, seed, out);
}

int a2f_sdk_adler32(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                    a2f_sdk_space_t space, uint32_t *out)
{
    return a2f_sdk_adler32_seed(s, addr, len, space, 1u, out);
}

int a2f_sdk_dual(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                 a2f_sdk_space_t space, uint32_t seed_crc,
                 uint32_t seed_adler, uint32_t *crc_out, uint32_t *adler_out)
{
    uint8_t cfg = A2F_RDC_LANECFG(A2F_RDC_LANE_CRC32, A2F_RDC_LANE_ADLER32);

    if (s == 0 || s->io == 0 || crc_out == 0 || adler_out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hash, len) && s->reducer_present) {
        if (sdk_hw_lanes(s, cfg, addr, len, space, seed_crc, seed_adler,
                         crc_out, adler_out) == 0) {
            return 0;
        }
    }
    return a2f_sdk_sw_dual(s, addr, len, space, seed_crc, seed_adler,
                           crc_out, adler_out);
}

int a2f_sdk_fnv1a(a2f_sdk_t *s, uint16_t addr, uint16_t len,
                  a2f_sdk_space_t space, uint32_t *out)
{
    if (s == 0 || s->io == 0 || out == 0 || len == 0u) {
        return -1;
    }
    if (a2f_sdk_hw_ok(s, s->min_hash, len) && s->reducer_present) {
        if (sdk_hw_reducer(s, A2F_RDC_OP_FNV1A, A2F_RDC_LANES_1, addr, len,
                           space, 0, 0, 1u, 0u, 0) == 0) {
            *out = sdk_rdc_read32(s, A2F_RDC_REG_LANE_HASH);
            return 0;
        }
    }
    return a2f_sdk_sw_fnv1a(s, addr, len, space, out);
}
