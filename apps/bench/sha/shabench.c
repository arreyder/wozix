/* SHA-256 compression cycle benchmark. Hashes SHA_BLOCKS 64-byte blocks of
 * deterministic data with each variant, prints
 *   <variant> <h0..h7 hex> <cycles>
 * and END <fails>, where a fail is a variant whose state differs from
 * sha_ref's. The host build (gcc) is the oracle for sha_ref itself:
 * tests compare it with OpenSSL/coreutils (scripts/shabench-check.sh). */
#include <stdint.h>
#include "sha256k.h"
#include "../platform/platform.h"

#ifndef SHA_BLOCKS
#define SHA_BLOCKS 4
#endif

static uint8_t data[64];

static void out_s(const char *s) { while (*s) plat_putc(*s++); }
static void out_hex8(uint32_t v)
{
    static const char hx[] = "0123456789abcdef";
    int8_t i;
    for (i = 28; i >= 0; i -= 4)
        plat_putc(hx[(v >> i) & 15]);
}
static void out_u32(uint32_t v)
{
    char b[11];
    uint8_t i = 10;
    b[10] = 0;
    do { b[--i] = (char)('0' + (uint8_t)(v % 10u)); v /= 10u; } while (v);
    out_s(&b[i]);
}

typedef void (*shafn)(uint32_t *, const uint8_t *);
static const struct { const char *name; shafn fn; } vars[] = {
    {"ref", sha_ref},
    {"opt", sha_opt},
};

static uint32_t st[8], ref[8];

int main(void)
{
    uint8_t v, i, blk, fails = 0;
    uint32_t base, cyc;
    plat_init();
    cyc_start();
    base = cyc_stop();
    for (v = 0; v < sizeof vars / sizeof vars[0]; v++) {
        static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                       0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        for (i = 0; i < 8; i++)
            st[i] = iv[i];
        cyc = 0;
        for (blk = 0; blk < SHA_BLOCKS; blk++) {
            for (i = 0; i < 64; i++)
                data[i] = (uint8_t)(i * 7u + blk * 13u + 3u);
            cyc_start();
            vars[v].fn(st, data);
            cyc += cyc_stop() - base;
        }
        out_s(vars[v].name);
        plat_putc(' ');
        for (i = 0; i < 8; i++)
            out_hex8(st[i]);
        plat_putc(' ');
        out_u32(cyc / SHA_BLOCKS);
        plat_nl();
        if (v == 0)
            for (i = 0; i < 8; i++)
                ref[i] = st[i];
        else
            for (i = 0; i < 8; i++)
                if (st[i] != ref[i])
                    fails++;
    }
    out_s("END ");
    out_u32(fails);
    plat_nl();
    plat_exit(fails);
    return fails;
}
