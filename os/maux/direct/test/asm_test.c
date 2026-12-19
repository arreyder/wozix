/* asm_test.c -- b59asm.s against its C references, under mos-sim (A2-890).
 *
 * Built by scripts/test-b59-asm.sh with the same compiler and flags as the
 * VFS bank; run with mos-sim. Exit status 0 = every case agreed. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define B59_NAME(n) ref_##n
#include "../b59ref.h"

int mx_count_free(void *fs, uint32_t map_zone0, uint32_t nbits, uint32_t *out);
int mx_dirfind(const uint8_t *zone, unsigned first, unsigned end, const uint8_t *name, uint8_t nlen);
uint8_t mx_namecpy(char *dst, const uint8_t *src);
void mx_zero(uint8_t *p, unsigned from, unsigned to);

static uint32_t rng = 0x2468ACE1u;
static uint8_t rnd(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (uint8_t)(rng >> 24);
}

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 12) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } } while (0)

static uint8_t zone[1024];

/* a fake cache: the bitmap's zones start at ZONE0 */
#define ZONE0 2u
#define NZONES 8u
static uint8_t bitmap[NZONES * 1024u];
static unsigned gaps, bad_zone = 0xFFFFu;
const uint8_t *mx_cache_get(void *fs, uint32_t zone)
{
    (void)fs;
    if (zone < ZONE0 || zone >= ZONE0 + NZONES || zone == bad_zone)
        return 0;
    return bitmap + (zone - ZONE0) * 1024u;
}
void mx_irq_gap(void) { gaps++; }

static void test_zero(void)
{
    static const unsigned bounds[][2] = {
        {0, 0}, {65, 64}, {63, 64}, {31, 95}, {896, 1024},
        {895, 1024}, {29, 285}, {1011, 1024}, {0, 1024}
    };
    unsigned i;

    for (i = 0; i < sizeof bounds / sizeof *bounds; ++i) {
        unsigned from = bounds[i][0], to = bounds[i][1];
        unsigned size = to > from ? to - from : 0;
        unsigned off;

        memset(bitmap, 0xA5, sizeof zone + 2);
        gaps = 0;
        mx_zero(bitmap + 1, from, to);
        CHECK(gaps == (size + 127u) / 128u, "zero [%u,%u) opened %u gaps", from, to, gaps);
        CHECK(bitmap[0] == 0xA5 && bitmap[sizeof zone + 1] == 0xA5,
              "zero [%u,%u) clobbered a guard byte", from, to);
        for (off = 0; off < sizeof zone; ++off)
            CHECK(bitmap[off + 1] == (off >= from && off < to ? 0 : 0xA5),
                  "zero [%u,%u) mismatch at %u", from, to, off);
    }
}

/* bits 1..nbits, one at a time */
static uint32_t ref_count_free(uint32_t nbits)
{
    uint32_t n, c = 0;

    for (n = 1; n <= nbits; ++n)
        c += !((bitmap[n >> 3] >> (n & 7u)) & 1u);
    return c;
}

static void test_count_free(void)
{
    static const uint32_t nb[] = {0, 1, 2, 7, 8, 9, 15, 16, 17, 63, 64, 65, 511, 512, 513, 1023, 1024,
                                  8191, 8192, 8193, 8200, 9000, 16383, 16384, 16385, 30000, 32767, 65535};
    unsigned k, pat, i;

    for (pat = 0; pat < 7; ++pat) {
        for (i = 0; i < sizeof bitmap; ++i)
            bitmap[i] = pat == 0 ? 0 : pat == 1 ? 0xFF : pat == 2 ? 0xAA : pat == 3 ? 0x55 : rnd();
        if (pat == 5) bitmap[0] |= 1;               /* bit 0 set, as mkfs leaves it */
        if (pat == 6) bitmap[0] &= 0xFE;            /* bit 0 clear: must still not count */
        for (k = 0; k < sizeof nb / sizeof *nb; ++k) {
            uint32_t out = 0xDEADBEEFu;
            int r;

            gaps = 0;
            r = mx_count_free((void *)1, ZONE0, nb[k], &out);
            CHECK(r == 0 && out == ref_count_free(nb[k]),
                  "count_free pattern %u nbits %lu: r %d out %lu want %lu", pat,
                  (unsigned long)nb[k], r, (unsigned long)out, (unsigned long)ref_count_free(nb[k]));
            CHECK(nb[k] < 64 || gaps >= (nb[k] >> 3) / 64, "count_free opened %u gaps for %lu bits", gaps,
                  (unsigned long)nb[k]);
        }
    }
    {   /* a zone that cannot be read, and sizes beyond 16 bits */
        uint32_t out = 0x12345678u;

        bad_zone = ZONE0 + 1;
        CHECK(mx_count_free((void *)1, ZONE0, 9000, &out) == -5, "count_free of an unreadable zone");
        bad_zone = 0xFFFFu;
        CHECK(mx_count_free((void *)1, ZONE0, 65536u, &out) == -5, "count_free beyond 16 bits");
        CHECK(mx_count_free((void *)1, ZONE0 + 0x10000u, 100, &out) == -5, "count_free zone beyond 16 bits");
        CHECK(mx_count_free((void *)1, 1000, 100, &out) == -5, "count_free past the bitmap");
    }
}

static void put_entry(unsigned slot, unsigned ino, const char *name)
{
    uint8_t *e = zone + slot * 32;

    memset(e, 0, 32);
    e[0] = (uint8_t)ino;
    e[1] = (uint8_t)(ino >> 8);
    memcpy(e + 2, name, strlen(name) > 30 ? 30 : strlen(name));
}

static void test_dirfind(void)
{
    char thirty[31], thirtyone[32], near[31];
    static const char *names[] = {"a", "ab", "bin", "msh", "mshx", "sh", "x"};
    unsigned i, e, trial;
    uint8_t buf[40];

    memset(thirty, 'q', 30); thirty[30] = 0;
    memset(thirtyone, 'q', 31); thirtyone[31] = 0;
    memcpy(near, thirty, 31); near[29] = 'r';
    for (trial = 0; trial < 60; ++trial) {
        memset(zone, 0, sizeof zone);
        for (e = 0; e < 32; ++e) {                  /* a mix: used, free with a stale name, long */
            unsigned kind = rnd() % 5;

            if (kind == 0) put_entry(e, 0, names[rnd() % 7]);               /* freed: name left */
            else if (kind == 1) put_entry(e, 100 + e, names[rnd() % 7]);
            else if (kind == 2) put_entry(e, 100 + e, thirty);
            else if (kind == 3) put_entry(e, 0x100 + e, near);              /* differs in the last */
            else put_entry(e, 0x8000 + e, "bin");
        }
        for (i = 0; i < 7; ++i) {
            unsigned first = (rnd() % 4) * 32u, end = ((rnd() % 33)) * 32u;
            unsigned n = (unsigned)strlen(names[i]);

            memcpy(buf, names[i], n);
            CHECK(mx_dirfind(zone, first, end, buf, (uint8_t)n) == ref_mx_dirfind(zone, first, end, buf, (uint8_t)n),
                  "dirfind %s first %u end %u: %d vs %d", names[i], first, end,
                  mx_dirfind(zone, first, end, buf, (uint8_t)n), ref_mx_dirfind(zone, first, end, buf, (uint8_t)n));
        }
        CHECK(mx_dirfind(zone, 0, 1024, (const uint8_t *)thirty, 30) ==
              ref_mx_dirfind(zone, 0, 1024, (const uint8_t *)thirty, 30), "dirfind a 30-character name");
        CHECK(mx_dirfind(zone, 0, 1024, (const uint8_t *)near, 30) ==
              ref_mx_dirfind(zone, 0, 1024, (const uint8_t *)near, 30), "dirfind a 30-character near miss");
        CHECK(mx_dirfind(zone, 0, 1024, (const uint8_t *)thirtyone, 31) == -1, "dirfind a 31-character name");
        CHECK(mx_dirfind(zone, 0, 1024, (const uint8_t *)"", 0) ==
              ref_mx_dirfind(zone, 0, 1024, (const uint8_t *)"", 0), "dirfind an empty name");
    }
    memset(zone, 0, sizeof zone);                   /* the last entry, and end 0 */
    put_entry(31, 7, "last");
    CHECK(mx_dirfind(zone, 0, 1024, (const uint8_t *)"last", 4) == 992, "dirfind the last slot of the zone");
    CHECK(mx_dirfind(zone, 0, 992, (const uint8_t *)"last", 4) == -1, "dirfind stops at end");
    CHECK(mx_dirfind(zone, 0, 0, (const uint8_t *)"last", 4) == -1, "dirfind with an empty range");
}

static void test_namecpy(void)
{
    char a[40], b[40];
    uint8_t src[34];
    unsigned len, k;

    for (len = 0; len <= 32; ++len) {
        for (k = 0; k < 34; ++k)
            src[k] = k < len ? (uint8_t)('a' + (k % 26)) : (k == len ? 0 : 'Z');
        memset(a, 0x55, sizeof a);
        memset(b, 0x55, sizeof b);
        CHECK(mx_namecpy(a, src) == ref_mx_namecpy(b, src) && !memcmp(a, b, sizeof a),
              "namecpy length %u", len);
    }
}

int main(void)
{
    test_zero();
    test_count_free();
    test_dirfind();
    test_namecpy();
    printf("asm_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
