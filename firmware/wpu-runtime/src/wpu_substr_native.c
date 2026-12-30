/* Benchmark-only native C/RP2350 0xA270 substring-count reference (A2-3803).
 * Compile with -DWPU_RT_BENCH_NATIVE=1; see include/wpu_substr_native.h. */
#ifndef WPU_RT_BENCH_NATIVE
#error "wpu_substr_native.c is benchmark-only; compile with -DWPU_RT_BENCH_NATIVE=1"
#endif
#include "wpu_substr_native.h"

static int eq_bytes(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

int wpu_substr_native_begin(wpu_substr_native_t *s, const uint8_t *lit,
                            size_t lit_len)
{
    if (s == NULL || lit == NULL || lit_len < 1u ||
        lit_len > WPU_SUBSTR_NATIVE_MAX_LITERAL)
        return -1;
    for (uint32_t i = 0; i < (uint32_t)lit_len; i++)
        s->lit[i] = lit[i];
    s->lit_len = (uint32_t)lit_len;
    s->count = 0u;
    s->tail_len = 0u;
    return 0;
}

void wpu_substr_native_chunk(wpu_substr_native_t *s, const uint8_t *in,
                             size_t len)
{
    uint32_t L = s->lit_len;
    uint32_t n = (uint32_t)len;
    uint32_t old_tl = s->tail_len;

    if (L == 0u || n == 0u)
        return;

    /* Boundary-crossing matches: start r bytes before the chunk start.
     * r must satisfy r <= old_tl and L-r <= n. */
    if (L > 1u && old_tl > 0u) {
        uint32_t r_start = (n >= L - 1u) ? 1u : (L - n);
        uint32_t r_end = old_tl < (L - 1u) ? old_tl : (L - 1u);
        for (uint32_t r = r_start; r <= r_end; r++) {
            if (eq_bytes(s->tail + (old_tl - r), s->lit, r) &&
                eq_bytes(in, s->lit + r, L - r))
                s->count++;
        }
    }

    /* Internal (non-crossing) overlapping matches. */
    if (n >= L) {
        uint32_t last = n - L;
        for (uint32_t i = 0; i <= last; i++) {
            if (in[i] != s->lit[0])
                continue;
            if (L == 1u || eq_bytes(in + i + 1, s->lit + 1, L - 1u))
                s->count++;
        }
    }

    /* Preserve the trailing L-1 bytes. */
    if (L > 1u) {
        uint32_t keep_max = L - 1u;
        uint32_t total = old_tl + n;
        uint32_t keep = total < keep_max ? total : keep_max;
        uint32_t drop = total - keep;
        for (uint32_t k = 0; k < keep; k++) {
            uint32_t v = drop + k;
            s->tail[k] = (v < old_tl) ? s->tail[v] : in[v - old_tl];
        }
        s->tail_len = keep;
    }
}

uint32_t wpu_substr_native_end(wpu_substr_native_t *s, uint8_t *out,
                               size_t max_out_len)
{
    uint32_t c = s->count;
    if (out != NULL && max_out_len >= 4u) {
        out[0] = (uint8_t)(c & 0xffu);
        out[1] = (uint8_t)((c >> 8) & 0xffu);
        out[2] = (uint8_t)((c >> 16) & 0xffu);
        out[3] = (uint8_t)((c >> 24) & 0xffu);
    }
    return c;
}
