/* Stock 65C02 native streaming overlapping substring-count benchmark
 * driver for A2-3803 (built with pinned LLVM-MOS, no WPU/accelerator calls).
 *
 * Parameter block at main:0x1F00 (u32 LE fields):
 *   +0   literal bytes[0..15] padded
 *   +16  lit_len
 *   +20  input_length N
 *   +24  chunk_size
 *   +28  fixture_wrap (power of two; loaded fixture buffer repeats)
 *   +32  max_out_len
 * Fixture bytes are loaded at main:0x2000. Halt marker: jmp $0780.
 * Results are exposed via g_result (u32) and g_out[4] (4-byte LE count). */
#include <stdint.h>

typedef struct {
    uint8_t lit[16];
    uint16_t lit_len;
    uint32_t count;
    uint8_t tail[16];
    uint16_t tail_len;
} substr_ctx_t;

volatile uint32_t g_result;
volatile uint8_t g_out[4];
volatile uint32_t g_off_loop_count;

static uint16_t eq_bytes(const uint8_t *a, const uint8_t *b, uint16_t n)
{
    uint16_t i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static void substr_begin(substr_ctx_t *s, const uint8_t *lit, uint16_t L)
{
    uint16_t i;
    for (i = 0; i < L; i++)
        s->lit[i] = lit[i];
    s->lit_len = L;
    s->count = 0;
    s->tail_len = 0;
}

static void substr_chunk(substr_ctx_t *s, const uint8_t *in, uint16_t n)
{
    uint16_t L = s->lit_len;
    uint16_t old_tl = s->tail_len;
    uint16_t i, r, k, keep, drop, total, last;

    if (L == 0 || n == 0)
        return;

    if (L > 1 && old_tl > 0) {
        uint16_t r_start = (n >= (uint16_t)(L - 1)) ?
                               (uint16_t)1 : (uint16_t)(L - n);
        uint16_t r_end = (old_tl < (uint16_t)(L - 1)) ?
                             old_tl : (uint16_t)(L - 1);
        for (r = r_start; r <= r_end; r++) {
            if (eq_bytes(s->tail + (old_tl - r), s->lit, r) &&
                eq_bytes(in, s->lit + r, (uint16_t)(L - r)))
                s->count++;
        }
    }

    if (n >= L) {
        last = (uint16_t)(n - L);
        for (i = 0; i <= last; i++) {
            if (in[i] != s->lit[0])
                continue;
            if (L == 1 || eq_bytes(in + i + 1, s->lit + 1, (uint16_t)(L - 1)))
                s->count++;
        }
    }

    if (L > 1) {
        uint16_t keep_max = (uint16_t)(L - 1);
        total = (uint16_t)(old_tl + n);
        keep = (total < keep_max) ? total : keep_max;
        drop = (uint16_t)(total - keep);
        for (k = 0; k < keep; k++) {
            uint16_t v = (uint16_t)(drop + k);
            s->tail[k] = (v < old_tl) ? s->tail[v] : in[v - old_tl];
        }
        s->tail_len = keep;
    }
}

static uint32_t substr_end(substr_ctx_t *s)
{
    uint32_t c = s->count;
    g_out[0] = (uint8_t)(c & 0xffu);
    g_out[1] = (uint8_t)((c >> 8) & 0xffu);
    g_out[2] = (uint8_t)((c >> 16) & 0xffu);
    g_out[3] = (uint8_t)((c >> 24) & 0xffu);
    return c;
}

static uint32_t rd32(const volatile uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int main(void)
{
    const volatile uint8_t *p = (const volatile uint8_t *)0x1f00u;
    const uint8_t *fix = (const uint8_t *)0x2000u;
    uint16_t L = (uint16_t)rd32(p + 16u);
    uint32_t N = rd32(p + 20u);
    uint32_t chunk = rd32(p + 24u);
    uint32_t wrap = rd32(p + 28u);
    uint32_t off = 0u;
    uint16_t loops = 0u;
    substr_ctx_t ctx;
    uint8_t lit[16];
    uint16_t i;

    for (i = 0; i < L && i < 16u; i++)
        lit[i] = p[i];
    substr_begin(&ctx, lit, L);
    while (off < N) {
        uint32_t n32 = chunk;
        if (n32 > (N - off))
            n32 = N - off;
        if (n32 > 4096u)
            n32 = 4096u;
        substr_chunk(&ctx, fix + (off & (wrap - 1u)), (uint16_t)n32);
        off += n32;
        loops++;
    }
    g_result = substr_end(&ctx);
    g_off_loop_count = loops;
    __asm__ volatile("jmp $0780");
    return 0;
}
