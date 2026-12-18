/* fpgabench_core.h -- transport-agnostic core for /bin/fpgabench (A2-1674).
 *
 * The guest tool (apps/maux/fpgabench.c) and the host model test
 * (firmware/wpu-fpga/test/fpgabench_host_test.c) both include this header
 * and drive exactly the same code.  It sits directly on the portable
 * A2-1660 SDK (firmware/wpu-fpga/include/a2fpga_sdk.h) and:
 *
 *   - parses the non-interactive command line (--status/--bulkio/--reduce/
 *     --verify/--no-offload/--lanes N, -h/--help);
 *   - reports the probed card facts, including the lane count;
 *   - self-checks BulkIO (fill, copy, overlapping copy, text-page scroll)
 *     and every reducer op (sum32, minmax, match, hist, CRC32, FNV1a)
 *     against a pure-C reference computed over the same bytes;
 *   - differentially checks the offload path against the forced 65C02
 *     software path, bit for bit;
 *   - exercises the SDK's argument/error handling.
 *
 * No allocation, no libc I/O: only the SDK's caller-supplied transport is
 * touched, so a result is identical whether the "card" is an A2FPGA or the
 * executable model.  It holds no scratch buffer of its own (the caller
 * owns the RAM window), which keeps the guest BSS inside $0800-$BE00.
 */
#ifndef FPGBENCH_CORE_H
#define FPGBENCH_CORE_H

#include <stdint.h>
#include <string.h>

#include "a2fpga_sdk.h"
#include "a2fpga_bulkio.h"    /* A2F_BULKIO_* constants */
#include "a2fpga_reducer.h"   /* A2F_RDC_* constants */

/* ------------------------------------------------------------------ */
/* Deterministic test pattern (no allocation)                          */
/* ------------------------------------------------------------------ */

static inline uint8_t fb_pattern(uint16_t i)
{
    return (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
}

/* //e 80-column text page: byte offset of row r (0..23), column c (0..39). */
static inline uint16_t fb_text_off(uint8_t row, uint8_t col)
{
    return (uint16_t)((uint16_t)(row & 7u) * 0x0080u +
                      (uint16_t)(row >> 3) * A2F_BULKIO_SCROLL_ROW_STRIDE + col);
}

/* ------------------------------------------------------------------ */
/* Command line                                                        */
/* ------------------------------------------------------------------ */

enum {
    FB_CMD_NONE = 0,
    FB_CMD_HELP,
    FB_CMD_STATUS,
    FB_CMD_BULKIO,
    FB_CMD_REDUCE,
    FB_CMD_VERIFY,
    FB_CMD_DUAL
};

typedef struct {
    int cmd;
    int no_offload;
    uint8_t lanes;          /* 0 = card default, else 1/2/4 */
    int ok;                 /* 0 after a parse error */
    const char *err;        /* reason when !ok */
} fb_args_t;

static inline int fb_parse_ul(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    if (s == 0 || *s == '\0') {
        return 0;
    }
    for (; *s != '\0'; s++) {
        if (*s < '0' || *s > '9') {
            return 0;
        }
        if (v > (0xFFFFFFFFUL - 9UL) / 10UL) {
            return 0;
        }
        v = v * 10UL + (unsigned long)(*s - '0');
    }
    *out = v;
    return 1;
}

/* Parse argv[1..].  Returns 0 on success, -1 on error (a->err set). */
static inline int fb_parse_args(int argc, char **argv, fb_args_t *a)
{
    int i;
    a->cmd = FB_CMD_NONE;
    a->no_offload = 0;
    a->lanes = 0u;
    a->ok = 1;
    a->err = 0;
    for (i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (strcmp(s, "-h") == 0 || strcmp(s, "--help") == 0) {
            a->cmd = FB_CMD_HELP;
        } else if (strcmp(s, "--status") == 0) {
            a->cmd = FB_CMD_STATUS;
        } else if (strcmp(s, "--bulkio") == 0) {
            a->cmd = FB_CMD_BULKIO;
        } else if (strcmp(s, "--reduce") == 0) {
            a->cmd = FB_CMD_REDUCE;
        } else if (strcmp(s, "--verify") == 0) {
            a->cmd = FB_CMD_VERIFY;
        } else if (strcmp(s, "--dual") == 0) {
            a->cmd = FB_CMD_DUAL;
        } else if (strcmp(s, "--no-offload") == 0) {
            a->no_offload = 1;
        } else if (strcmp(s, "--lanes") == 0) {
            unsigned long v;
            if (++i >= argc) {
                a->ok = 0;
                a->err = "--lanes needs 1, 2 or 4";
                return -1;
            }
            if (!fb_parse_ul(argv[i], &v) || (v != 1UL && v != 2UL && v != 4UL)) {
                a->ok = 0;
                a->err = "--lanes must be 1, 2 or 4";
                return -1;
            }
            a->lanes = (uint8_t)v;
        } else {
            a->ok = 0;
            a->err = "unknown option";
            return -1;
        }
    }
    return 0;
}

/* Map a user lane count (1/2/4) to the SDK's A2F_RDC_LANES_* encoding. */
static inline uint8_t fb_lanes_code(uint8_t lanes)
{
    if (lanes == 2u) {
        return A2F_RDC_LANES_2;
    }
    if (lanes == 4u) {
        return A2F_RDC_LANES_4;
    }
    return A2F_RDC_LANES_1;
}

/* ------------------------------------------------------------------ */
/* Card facts                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t bulkio_present;
    uint8_t reducer_present;
    uint8_t bulkio_caps;
    uint8_t reducer_caps;
    uint8_t offload_disabled;
    uint8_t lanes;          /* effective lane count */
} fb_status_t;

static inline void fb_status_of(const a2f_sdk_t *s, fb_status_t *o)
{
    o->bulkio_present = s->bulkio_present;
    o->reducer_present = s->reducer_present;
    o->bulkio_caps = s->bulkio_caps;
    o->reducer_caps = s->reducer_caps;
    o->offload_disabled = s->offload_disabled;
    /* Effective lane count: the SDK's configured encoding (--lanes), which
     * is what the next command will request.  The card's ability to
     * configure lanes at all is reducer_caps & A2F_RDC_CAP_LANES. */
    o->lanes = (s->lanes == A2F_RDC_LANES_4) ? 4u
             : (s->lanes == A2F_RDC_LANES_2) ? 2u : 1u;
}

/* ------------------------------------------------------------------ */
/* Results and clock                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t ops;           /* operations attempted */
    uint32_t checks;        /* differential/reference checks */
    uint32_t mismatches;    /* checks that disagreed */
    uint32_t errors;        /* unexpected SDK error returns */
    uint32_t ticks;         /* 60 Hz ticks spent (0 when no clock) */
    uint8_t failed;         /* any mismatch or unexpected error */
} fb_result_t;

typedef struct {
    void *ctx;
    uint32_t (*ticks)(void *ctx);
} fb_clock_t;

static inline void fb_reset(fb_result_t *r)
{
    r->ops = 0u;
    r->checks = 0u;
    r->mismatches = 0u;
    r->errors = 0u;
    r->ticks = 0u;
    r->failed = 0u;
}

static inline uint32_t fb_now(const fb_clock_t *c)
{
    return (c != 0 && c->ticks != 0) ? c->ticks(c->ctx) : 0u;
}

static inline void fb_note(fb_result_t *r, int ok)
{
    r->checks++;
    if (!ok) {
        r->mismatches++;
        r->failed = 1u;
    }
}

/* ------------------------------------------------------------------ */
/* Transport helpers                                                   */
/* ------------------------------------------------------------------ */

static inline uint8_t fb_rd(const a2f_sdk_t *s, uint16_t addr)
{
    return s->io->read(s->io->ctx, addr);
}

static inline void fb_wr(const a2f_sdk_t *s, uint16_t addr, uint8_t v)
{
    s->io->write(s->io->ctx, addr, v);
}

/* Force RAMRD to main so reference reads see the same space the SDK's
 * MAIN-space operands use. */
static inline void fb_ref_begin(const a2f_sdk_t *s)
{
    fb_wr(s, A2F_BULKIO_SW_RAMRD_OFF, 0u);
}

static inline uint8_t fb_ref_byte(const a2f_sdk_t *s, uint16_t addr)
{
    return fb_rd(s, addr);
}

/* Seed [base, base+len) with the deterministic pattern through the
 * transport, exactly as the SDK will read it. */
static inline void fb_seed(const a2f_sdk_t *s, uint16_t base, uint16_t len)
{
    uint16_t i;
    for (i = 0u; i < len; i++) {
        fb_wr(s, (uint16_t)(base + i), fb_pattern(i));
    }
}

/* ------------------------------------------------------------------ */
/* Reference predicates (no buffers)                                   */
/* ------------------------------------------------------------------ */

static inline int fb_bytes_ok(const a2f_sdk_t *s, uint16_t addr, uint16_t len,
                              uint8_t want)
{
    uint16_t i;
    fb_ref_begin(s);
    for (i = 0u; i < len; i++) {
        if (fb_ref_byte(s, (uint16_t)(addr + i)) != want) {
            return 0;
        }
    }
    return 1;
}

static inline int fb_pattern_ok(const a2f_sdk_t *s, uint16_t addr, uint16_t len)
{
    uint16_t i;
    fb_ref_begin(s);
    for (i = 0u; i < len; i++) {
        if (fb_ref_byte(s, (uint16_t)(addr + i)) != fb_pattern(i)) {
            return 0;
        }
    }
    return 1;
}

/* Scroll entry point (the SDK; the guest transport keeps the process's
 * own RAM mapping -- see apps/maux/fpgabench.c g_write). */
static inline int32_t fb_scroll(a2f_sdk_t *s, uint16_t base, uint8_t pat)
{
    return a2f_sdk_scroll(s, base, pat);
}

/* After a scroll: row r holds old row r+1, the last row holds `pat`. */
static inline int fb_page_ok(const a2f_sdk_t *s, uint16_t base, uint8_t pat)
{
    uint8_t row, col;
    fb_ref_begin(s);
    for (row = 0u; row < 24u; row++) {
        for (col = 0u; col < 40u; col++) {
            uint8_t want = (row < 23u)
                ? fb_pattern(fb_text_off((uint8_t)(row + 1u), col))
                : pat;
            if (fb_ref_byte(s, (uint16_t)(base + fb_text_off(row, col))) != want) {
                return 0;
            }
        }
    }
    return 1;
}

static inline uint32_t fb_ref_sum(const a2f_sdk_t *s, uint16_t base, uint16_t len)
{
    uint32_t sum = 0u;
    uint16_t i;
    for (i = 0u; i < len; i++) {
        sum += fb_ref_byte(s, (uint16_t)(base + i));
    }
    return sum;
}

static inline uint32_t fb_ref_crc32(const a2f_sdk_t *s, uint16_t base, uint16_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    uint16_t i;
    for (i = 0u; i < len; i++) {
        uint8_t k;
        crc ^= fb_ref_byte(s, (uint16_t)(base + i));
        for (k = 0u; k < 8u; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(0u - (crc & 1u)));
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static inline uint32_t fb_ref_fnv1a(const a2f_sdk_t *s, uint16_t base, uint16_t len)
{
    uint32_t h = 0x811C9DC5u;
    uint16_t i;
    for (i = 0u; i < len; i++) {
        h = (h ^ (uint32_t)fb_ref_byte(s, (uint16_t)(base + i))) * 16777619u;
    }
    return h;
}

static inline uint32_t fb_ref_adler(const a2f_sdk_t *s, uint16_t base,
                                    uint16_t len)
{
    uint32_t a = 1u;
    uint32_t b = 0u;
    uint16_t i;
    for (i = 0u; i < len; i++) {
        a = (a + (uint32_t)fb_ref_byte(s, (uint16_t)(base + i))) % 65521u;
        b = (b + a) % 65521u;
    }
    return a | (b << 16);
}

/* ------------------------------------------------------------------ */
/* Bulk-I/O self-check                                                 */
/* ------------------------------------------------------------------ */

/* The window needs FB_BULKIO_SPAN bytes: 0x000 src, 0x100 dst, 0x200
 * overlap, 0x300 fill.  The scroll check always uses the $0400 text page
 * (the only page the engine scrolls) and therefore visibly scrolls the
 * screen; the caller prints its output afterwards. */
#define FB_BULKIO_SPAN 0x400u

static inline void fb_check_bulkio(a2f_sdk_t *s, uint16_t base,
                                   fb_result_t *r, const fb_clock_t *clk)
{
    uint32_t t0;
    int32_t n;

    /* fill */
    fb_seed(s, base, FB_BULKIO_SPAN);
    t0 = fb_now(clk);
    n = a2f_sdk_fill(s, (uint16_t)(base + 0x300u), 0x100u, 0u, 0xC3u);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (n != 0x100) { r->errors++; r->failed = 1u; }
    fb_note(r, fb_bytes_ok(s, (uint16_t)(base + 0x300u), 0x100u, 0xC3u));

    /* copy (non-overlapping) */
    fb_seed(s, base, 0x100u);
    t0 = fb_now(clk);
    n = a2f_sdk_copy(s, base, (uint16_t)(base + 0x100u), 0x100u, 0u, 0u, 0u);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (n != 0x100) { r->errors++; r->failed = 1u; }
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x100u), 0x100u));

    /* copy (overlapping, memmove direction) */
    fb_seed(s, (uint16_t)(base + 0x200u), 0x100u);
    t0 = fb_now(clk);
    n = a2f_sdk_copy(s, (uint16_t)(base + 0x200u), (uint16_t)(base + 0x208u),
                    0x40u, 0u, 0u, 1u);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (n != 0x40) { r->errors++; r->failed = 1u; }
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x208u), 0x40u));

    /* text-page scroll */
    fb_seed(s, A2F_BULKIO_SCROLL_PAGE1, 0x400u);
    t0 = fb_now(clk);
    n = fb_scroll(s, A2F_BULKIO_SCROLL_PAGE1, 0x20u);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (n <= 0) { r->errors++; r->failed = 1u; }
    fb_note(r, fb_page_ok(s, A2F_BULKIO_SCROLL_PAGE1, 0x20u));
}

/* ------------------------------------------------------------------ */
/* Reducer self-check                                                  */
/* ------------------------------------------------------------------ */

static inline void fb_check_reduce(a2f_sdk_t *s, uint16_t base, uint16_t len,
                                   fb_result_t *r, const fb_clock_t *clk)
{
    uint32_t got;
    uint32_t t0;
    int rc;
    uint8_t mn, mx;
    uint16_t hb;
    static const uint8_t pat[4] = { 0x5Au, 0u, 0u, 0u };
    static const uint8_t mask[4] = { 0xFFu, 0u, 0u, 0u };

    fb_seed(s, base, len);
    fb_ref_begin(s);

    /* sum32 */
    got = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_sum32(s, base, len, A2F_SDK_SPACE_MAIN, &got);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, got == fb_ref_sum(s, base, len)); }

    /* minmax */
    mn = 0u; mx = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_minmax(s, base, len, A2F_SDK_SPACE_MAIN, &mn, &mx);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else {
        uint8_t emn = 0xFFu, emx = 0u;
        uint16_t i;
        for (i = 0u; i < len; i++) {
            uint8_t b = fb_ref_byte(s, (uint16_t)(base + i));
            if (b < emn) { emn = b; }
            if (b > emx) { emx = b; }
        }
        fb_note(r, mn == emn && mx == emx);
    }

    /* match: count of 0x5A */
    got = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_match(s, base, len, A2F_SDK_SPACE_MAIN, pat, mask, 1u, &got);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else {
        uint32_t want = 0u;
        uint16_t i;
        for (i = 0u; i < len; i++) {
            if (fb_ref_byte(s, (uint16_t)(base + i)) == 0x5Au) { want++; }
        }
        fb_note(r, got == want);
    }

    /* histogram bin 0x5A */
    hb = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_hist_bin(s, base, len, A2F_SDK_SPACE_MAIN, 0x5Au, &hb);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else {
        uint32_t want = 0u;
        uint16_t i;
        for (i = 0u; i < len; i++) {
            if (fb_ref_byte(s, (uint16_t)(base + i)) == 0x5Au) { want++; }
        }
        if (want > 0xFFFFu) { want = 0xFFFFu; }
        fb_note(r, (uint32_t)hb == want);
    }

    /* crc32 */
    got = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_crc32(s, base, len, A2F_SDK_SPACE_MAIN, &got);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, got == fb_ref_crc32(s, base, len)); }

    /* fnv1a */
    got = 0u;
    t0 = fb_now(clk);
    rc = a2f_sdk_fnv1a(s, base, len, A2F_SDK_SPACE_MAIN, &got);
    r->ticks += fb_now(clk) - t0;
    r->ops++;
    if (len == 0u) { fb_note(r, rc == -1); }
    else if (rc != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, got == fb_ref_fnv1a(s, base, len)); }
}

/* ------------------------------------------------------------------ */
/* Differential verify: offload path vs forced 65C02 software path     */
/* ------------------------------------------------------------------ */

/* Each op runs on the probed SDK (hardware when present) and again on a
 * copy with offload_disabled=1 (guaranteed software); the results and the
 * resulting bytes are compared against each other and the reference. */
static inline void fb_check_verify(a2f_sdk_t *s, uint16_t base, uint16_t len,
                                   fb_result_t *r, const fb_clock_t *clk)
{
    a2f_sdk_t hw = *s;
    a2f_sdk_t sw = *s;
    uint32_t a, b;
    uint32_t t0;
    int32_t na, nb;
    uint8_t mna, mxa, mnb, mxb;
    uint16_t ha, hb;
    static const uint8_t pat[4] = { 0x5Au, 0u, 0u, 0u };
    static const uint8_t mask[4] = { 0xFFu, 0u, 0u, 0u };

    sw.offload_disabled = 1u;   /* the guaranteed software path */

    fb_seed(s, base, len);

    /* ---- reducer: read-only, one window serves both runs ---- */
    a = 0u; b = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_sum32(&hw, base, len, A2F_SDK_SPACE_MAIN, &a);
    nb = a2f_sdk_sum32(&sw, base, len, A2F_SDK_SPACE_MAIN, &b);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, a == b); }

    mna = mxa = mnb = mxb = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_minmax(&hw, base, len, A2F_SDK_SPACE_MAIN, &mna, &mxa);
    nb = a2f_sdk_minmax(&sw, base, len, A2F_SDK_SPACE_MAIN, &mnb, &mxb);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, mna == mnb && mxa == mxb); }

    a = 0u; b = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_match(&hw, base, len, A2F_SDK_SPACE_MAIN, pat, mask, 1u, &a);
    nb = a2f_sdk_match(&sw, base, len, A2F_SDK_SPACE_MAIN, pat, mask, 1u, &b);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, a == b); }

    ha = hb = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_hist_bin(&hw, base, len, A2F_SDK_SPACE_MAIN, 0x5Au, &ha);
    nb = a2f_sdk_hist_bin(&sw, base, len, A2F_SDK_SPACE_MAIN, 0x5Au, &hb);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, ha == hb); }

    a = 0u; b = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_crc32(&hw, base, len, A2F_SDK_SPACE_MAIN, &a);
    nb = a2f_sdk_crc32(&sw, base, len, A2F_SDK_SPACE_MAIN, &b);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, a == b); }

    a = 0u; b = 0u;
    t0 = fb_now(clk);
    na = a2f_sdk_fnv1a(&hw, base, len, A2F_SDK_SPACE_MAIN, &a);
    nb = a2f_sdk_fnv1a(&sw, base, len, A2F_SDK_SPACE_MAIN, &b);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) { fb_note(r, na == -1 && nb == -1); }
    else if (na != 0 || nb != 0) { r->errors++; r->failed = 1u; }
    else { fb_note(r, a == b); }

    /* ---- fill: both paths must land the same correct bytes ---- */
    na = a2f_sdk_fill(&hw, (uint16_t)(base + 0x300u), 0x100u, 0u, 0xC3u);
    fb_note(r, fb_bytes_ok(s, (uint16_t)(base + 0x300u), 0x100u, 0xC3u));
    fb_seed(s, (uint16_t)(base + 0x300u), 0x100u);
    nb = a2f_sdk_fill(&sw, (uint16_t)(base + 0x300u), 0x100u, 0u, 0xC3u);
    fb_note(r, fb_bytes_ok(s, (uint16_t)(base + 0x300u), 0x100u, 0xC3u));
    r->ops += 2u;
    if (na != nb) { r->errors++; r->failed = 1u; }

    /* ---- copy ---- */
    fb_seed(s, base, 0x100u);
    na = a2f_sdk_copy(&hw, base, (uint16_t)(base + 0x100u), 0x100u, 0u, 0u, 0u);
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x100u), 0x100u));
    fb_seed(s, base, 0x100u);
    nb = a2f_sdk_copy(&sw, base, (uint16_t)(base + 0x100u), 0x100u, 0u, 0u, 0u);
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x100u), 0x100u));
    r->ops += 2u;
    if (na != nb) { r->errors++; r->failed = 1u; }

    /* ---- overlapping copy ---- */
    fb_seed(s, (uint16_t)(base + 0x200u), 0x100u);
    na = a2f_sdk_copy(&hw, (uint16_t)(base + 0x200u), (uint16_t)(base + 0x208u),
                      0x40u, 0u, 0u, 1u);
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x208u), 0x40u));
    fb_seed(s, (uint16_t)(base + 0x200u), 0x100u);
    nb = a2f_sdk_copy(&sw, (uint16_t)(base + 0x200u), (uint16_t)(base + 0x208u),
                      0x40u, 0u, 0u, 1u);
    fb_note(r, fb_pattern_ok(s, (uint16_t)(base + 0x208u), 0x40u));
    r->ops += 2u;
    if (na != nb) { r->errors++; r->failed = 1u; }

    /* ---- scroll: each path must produce the same expected page ---- */
    fb_seed(s, A2F_BULKIO_SCROLL_PAGE1, 0x400u);
    na = fb_scroll(&hw, A2F_BULKIO_SCROLL_PAGE1, 0x20u);
    fb_note(r, fb_page_ok(s, A2F_BULKIO_SCROLL_PAGE1, 0x20u));
    fb_seed(s, A2F_BULKIO_SCROLL_PAGE1, 0x400u);
    nb = fb_scroll(&sw, A2F_BULKIO_SCROLL_PAGE1, 0x20u);
    fb_note(r, fb_page_ok(s, A2F_BULKIO_SCROLL_PAGE1, 0x20u));
    r->ops += 2u;
    /* both paths must succeed; fb_page_ok pinned the main page.  The safe
     * guest scroll writes main only, so the aux page is not compared. */
    if (na <= 0 || nb <= 0) { r->errors++; r->failed = 1u; }
}

/* ------------------------------------------------------------------ */
/* A2-1688: dual-lane CRC32 + ADLER32 self-check                       */
/* ------------------------------------------------------------------ */

static inline void fb_check_dual(a2f_sdk_t *s, uint16_t base, uint16_t len,
                                 fb_result_t *r, const fb_clock_t *clk)
{
    a2f_sdk_t sw = *s;
    uint32_t hc = 0u, ha = 0u, sc = 0u, sa = 0u;
    uint32_t t0;
    int32_t na, nb;
    int ok;

    sw.offload_disabled = 1u;
    fb_seed(s, base, len);

    t0 = fb_now(clk);
    na = a2f_sdk_dual(s, base, len, A2F_SDK_SPACE_MAIN, 0xFFFFFFFFu, 1u,
                      &hc, &ha);
    nb = a2f_sdk_dual(&sw, base, len, A2F_SDK_SPACE_MAIN, 0xFFFFFFFFu, 1u,
                      &sc, &sa);
    r->ticks += fb_now(clk) - t0;
    r->ops += 2u;
    if (len == 0u) {
        fb_note(r, na == -1 && nb == -1);
        return;
    }
    if (na != 0 || nb != 0) {
        r->errors++;
        r->failed = 1u;
        return;
    }
    fb_note(r, hc == sc && ha == sa);          /* hw == sw (65C02) */
    /* and the pure-C reference over the same bytes */
    fb_ref_begin(s);
    ok = (hc == fb_ref_crc32(s, base, len) && ha == fb_ref_adler(s, base, len));
    fb_note(r, ok);
}

/* ------------------------------------------------------------------ */
/* SDK argument / error handling                                       */
/* ------------------------------------------------------------------ */

static inline void fb_check_errors(a2f_sdk_t *s, uint16_t base, fb_result_t *r)
{
    uint32_t out32 = 0u;
    uint16_t out16 = 0u;
    uint8_t mn = 0u, mx = 0u;
    static const uint8_t pat[4] = { 0x5Au, 0u, 0u, 0u };
    static const uint8_t mask[4] = { 0xFFu, 0u, 0u, 0u };

    /* below the RAM floor */
    fb_note(r, a2f_sdk_copy(s, 0x0100u, base, 16u, 0u, 0u, 0u) == -1);
    /* zero length */
    fb_note(r, a2f_sdk_fill(s, base, 0u, 0u, 0u) == -1);
    fb_note(r, a2f_sdk_sum32(s, base, 0u, A2F_SDK_SPACE_MAIN, &out32) == -1);
    fb_note(r, a2f_sdk_minmax(s, base, 0u, A2F_SDK_SPACE_MAIN, &mn, &mx) == -1);
    fb_note(r, a2f_sdk_hist_bin(s, base, 0u, A2F_SDK_SPACE_MAIN, 0u, &out16) == -1);
    fb_note(r, a2f_sdk_crc32(s, base, 0u, A2F_SDK_SPACE_MAIN, &out32) == -1);
    fb_note(r, a2f_sdk_fnv1a(s, base, 0u, A2F_SDK_SPACE_MAIN, &out32) == -1);
    /* bad pattern length */
    fb_note(r, a2f_sdk_match(s, base, 8u, A2F_SDK_SPACE_MAIN, pat, mask, 0u, &out32) == -1);
    fb_note(r, a2f_sdk_match(s, base, 8u, A2F_SDK_SPACE_MAIN, pat, mask, 5u, &out32) == -1);
    /* NULL out pointers */
    fb_note(r, a2f_sdk_sum32(s, base, 8u, A2F_SDK_SPACE_MAIN, 0) == -1);
    fb_note(r, a2f_sdk_crc32(s, base, 8u, A2F_SDK_SPACE_MAIN, 0) == -1);
    /* invalid lane encoding */
    fb_note(r, a2f_sdk_set_lanes(s, 3u) == -1);
    /* a valid call still works after the refusals */
    fb_note(r, a2f_sdk_copy(s, base, (uint16_t)(base + 0x100u), 16u, 0u, 0u, 0u) == 16);
}

#endif /* FPGBENCH_CORE_H */
