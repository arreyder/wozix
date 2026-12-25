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
void pd_to_prodos(uint32_t t, uint8_t *out);
uint32_t pd_div60(uint32_t t);
uint32_t pd_div86400(uint32_t t);
uint8_t lookup_child(char *path);

static uint32_t rng = 0x2468ACE1u;
static uint8_t rnd(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (uint8_t)(rng >> 24);
}

static int fails, checks;

/* A2-1391/A2-3139: the mount helpers in b59asm.s address pd absolutely.
 * Keep enough room for the fields and cache valid bytes they touch. */
uint8_t pd[2200];
static uint8_t superblock[1024];
static uint8_t flush_ret, flush_calls, drop_calls;
static uint16_t copy_dst, copy_len;
static uint8_t copy_val;

int mx_flush(void *fs)
{
    (void)fs;
    flush_calls++;
    return flush_ret;
}
void drop_lookup(void)
{
    drop_calls++;
}
/* A2-3139: the guest target is the kernel's $12FC glue cell, which in
 * this flat mos-sim test lies inside the program's own text; record the
 * write instead of corrupting code. */
int b59_copy_out(void *ctx, uint16_t guest_dst, const void *src, uint16_t len)
{
    const uint8_t *s = (const uint8_t *)src;
    (void)ctx;
    copy_dst = guest_dst;
    copy_len = len;
    copy_val = len ? s[0] : 0;
    return 0;
}
#define CHECK(c, ...) do { checks++; if (!(c)) { if (fails++ < 12) { printf("FAIL: " __VA_ARGS__); printf("\n"); } } } while (0)

static uint8_t zone[1024];

/* a fake cache: the bitmap's zones start at ZONE0; a few high zone numbers
 * alias distinct slots so the >255 validator paths can be exercised in the
 * flat test image without allocating a 300-zone backing store. */
#define ZONE0 2u
#define NZONES 8u
static uint8_t bitmap[NZONES * 1024u];
static unsigned gaps, bad_zone = 0xFFFFu;
static uint8_t *fake_zone(uint32_t zone)
{
    if (zone >= ZONE0 && zone < ZONE0 + NZONES)
        return bitmap + (zone - ZONE0) * 1024u;
    if (zone == 260u)
        return bitmap + 4u * 1024u;
    if (zone == 299u)
        return bitmap + 5u * 1024u;
    if (zone == 300u)
        return bitmap + 6u * 1024u;
    return 0;
}
const uint8_t *mx_cache_get(void *fs, uint32_t zone)
{
    (void)fs;
    if (zone == 1)
        return superblock;
    if (zone == bad_zone)
        return 0;
    return fake_zone(zone);
}
void mx_irq_gap(void) { gaps++; }

/* A2-3539: lookup_child() fixtures.  The assembly passes a 32-bit block in
 * A:X:rc6:rc7 and the first 16 bits must survive pointer setup; these mocks
 * model a two-block parent directory and a direct-zone VFS read path. */
uint8_t node[64];
uint16_t ino, lk_ino, lk_blk;
static uint16_t lc_lookup_calls, lc_zone_calls, lc_read_calls;
static uint32_t lc_last_block;
static int16_t lc_lookup_ret, lc_read_ret;
static uint8_t lc_perm_ret, lc_parent_dir = 1;

int mx_lookup(void *fs, const char *path, uint16_t *out_ino, void *out_node)
{
    uint8_t *n = (uint8_t *)out_node;

    (void)fs;
    lc_lookup_calls++;
    if (lc_lookup_ret)
        return lc_lookup_ret;
    if (strcmp(path, "/bin") && strcmp(path, "/"))
        return -2;
    *out_ino = 2;
    memset(n, 0, 64);
    n[0] = 0xED;
    n[1] = lc_parent_dir ? 0x41 : 0x81;
    n[9] = 8;                           /* size 2048, two 1 KiB blocks */
    n[24] = 5;                          /* zone[0] */
    n[28] = 6;                          /* zone[1] */
    return 0;
}

uint8_t mx_perm(const void *in, uint8_t want)
{
    (void)in;
    (void)want;
    return lc_perm_ret;
}

int mx_zone_at(void *fs, const void *in, uint32_t block, uint32_t *z_out)
{
    (void)fs;
    (void)in;
    lc_zone_calls++;
    lc_last_block = block;
    *z_out = block < 2 ? 5u + block : 0u;
    return 0;
}

int mx_read_inode(void *fs, uint16_t ino_val, void *out_node)
{
    (void)fs;
    (void)ino_val;
    lc_read_calls++;
    if (lc_read_ret)
        return lc_read_ret;
    memset(out_node, 0, 64);
    ((uint8_t *)out_node)[0] = 0xA4;
    ((uint8_t *)out_node)[1] = 0x81;    /* regular file */
    return 0;
}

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

static void put_entry_buf(uint8_t *z, unsigned slot, unsigned ino, const char *name)
{
    uint8_t *e = z + slot * 32;

    memset(e, 0, 32);
    e[0] = (uint8_t)ino;
    e[1] = (uint8_t)(ino >> 8);
    memcpy(e + 2, name, strlen(name) > 30 ? 30 : strlen(name));
}

static void put_entry(unsigned slot, unsigned ino, const char *name)
{
    put_entry_buf(zone, slot, ino, name);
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


/* A2-3539: lookup_child() must pass block 0.. in A:X to mx_zone_at after
 * setting the pointer arguments, resume at lk_blk and fall back cleanly. */
static void test_lookup_child(void)
{
    char path[40];
    uint8_t *b0, *b1;
    uint8_t r;
    uint16_t z0, r0;
    unsigned i;

    bad_zone = 0xFFFFu;
    memset(bitmap, 0, sizeof bitmap);
    b0 = bitmap + (5u - ZONE0) * 1024u;
    b1 = bitmap + (6u - ZONE0) * 1024u;
    put_entry_buf(b0, 0, 10, "alpha");
    put_entry_buf(b0, 1, 11, "beta");
    put_entry_buf(b1, 0, 12, "gamma");

    lc_lookup_ret = lc_read_ret = 0;
    lc_perm_ret = 0;
    lc_parent_dir = 1;
    lc_lookup_calls = lc_zone_calls = lc_read_calls = 0;
    lc_last_block = 0xFFFFFFFFu;
    ino = 0; lk_ino = 0; lk_blk = 0;
    memset(node, 0, sizeof node);

    strcpy(path, "/bin/alpha");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 0 && ino == 10 && lk_ino == 2 && lk_blk == 0 &&
          lc_zone_calls - z0 == 1 && lc_read_calls - r0 == 1 &&
          lc_last_block == 0 && !strcmp(path, "/bin/alpha"),
          "lookup_child /bin/alpha: r %u ino %u lk %u/%u block %lu path '%s'",
          r, ino, lk_ino, lk_blk, (unsigned long)lc_last_block, path);

    strcpy(path, "/bin/beta");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 0 && ino == 11 && lk_ino == 2 && lk_blk == 0 &&
          lc_zone_calls - z0 == 1 && lc_read_calls - r0 == 1 &&
          lc_last_block == 0 && !strcmp(path, "/bin/beta"),
          "lookup_child /bin/beta reuses block 0: r %u ino %u block %lu",
          r, ino, (unsigned long)lc_last_block);

    strcpy(path, "/bin/gamma");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 0 && ino == 12 && lk_ino == 2 && lk_blk == 1 &&
          lc_zone_calls - z0 == 2 && lc_read_calls - r0 == 1 &&
          lc_last_block == 1 && !strcmp(path, "/bin/gamma"),
          "lookup_child /bin/gamma advances to block 1: r %u ino %u blk %u",
          r, ino, lk_blk);

    strcpy(path, "/bin/alpha");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 1 && lk_ino == 0 && lc_zone_calls - z0 == 1 &&
          lc_read_calls == r0 && lc_last_block == 1 &&
          !strcmp(path, "/bin/alpha"),
          "lookup_child before the hint falls back and clears it: r %u lk %u",
          r, lk_ino);

    strcpy(path, "/bin/alpha");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 0 && ino == 10 && lk_ino == 2 && lk_blk == 0 &&
          lc_zone_calls - z0 == 1 && lc_read_calls - r0 == 1 &&
          lc_last_block == 0 && !strcmp(path, "/bin/alpha"),
          "lookup_child restarts from block 0 after a miss: r %u ino %u",
          r, ino);

    strcpy(path, "/bin/zzz");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 1 && lk_ino == 0 && lc_zone_calls - z0 == 2 &&
          lc_read_calls == r0 && lc_last_block == 1 &&
          !strcmp(path, "/bin/zzz"),
          "lookup_child absent leaf scans both blocks then falls back: r %u", r);

    strcpy(path, "/bin/beta");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    lc_read_ret = -5;
    r = lookup_child(path);
    lc_read_ret = 0;
    CHECK(r == 1 && lk_ino == 0 && lc_zone_calls - z0 == 1 &&
          lc_read_calls - r0 == 1 && lc_last_block == 0 &&
          !strcmp(path, "/bin/beta"),
          "lookup_child inode-read failure falls back: r %u lk %u", r, lk_ino);

    strcpy(path, "/bin/alpha");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    lc_perm_ret = 1;
    r = lookup_child(path);
    lc_perm_ret = 0;
    CHECK(r == 1 && lk_ino == 0 && lc_zone_calls == z0 &&
          lc_read_calls == r0 && !strcmp(path, "/bin/alpha"),
          "lookup_child permission denial falls back before any zone: r %u", r);

    strcpy(path, "/bin/alpha");
    lc_parent_dir = 0;
    r = lookup_child(path);
    lc_parent_dir = 1;
    CHECK(r == 1 && !strcmp(path, "/bin/alpha"),
          "lookup_child non-directory parent falls back: r %u path '%s'", r, path);

    strcpy(path, "/bin/alpha");
    lc_lookup_ret = -5;
    r = lookup_child(path);
    lc_lookup_ret = 0;
    CHECK(r == 1 && !strcmp(path, "/bin/alpha"),
          "lookup_child parent lookup failure restores slash: r %u path '%s'", r, path);

    strcpy(path, "alpha");
    r = lookup_child(path);
    CHECK(r == 1 && !strcmp(path, "alpha"), "lookup_child without a slash falls back");
    strcpy(path, "/bin/");
    r = lookup_child(path);
    CHECK(r == 1 && !strcmp(path, "/bin/"), "lookup_child empty leaf falls back");
    memcpy(path, "/bin/", 5);
    for (i = 0; i < 31; i++)
        path[5 + i] = 'a';
    path[36] = 0;
    r = lookup_child(path);
    CHECK(r == 1 && path[5] == 'a' && path[35] == 'a' && path[36] == 0,
          "lookup_child 31-character leaf falls back");

    strcpy(path, "/alpha");
    z0 = lc_zone_calls; r0 = lc_read_calls;
    r = lookup_child(path);
    CHECK(r == 0 && ino == 10 && lc_zone_calls - z0 == 1 &&
          lc_read_calls - r0 == 1 && !strcmp(path, "/alpha"),
          "lookup_child root-child parent path resolves: r %u ino %u", r, ino);
}

/* A2-2961: b59asm.s pd_to_prodos against the original compiled-C algorithm */
static void ref_to_prodos(uint32_t t, uint8_t *out)
{
    static const uint16_t before_month[12] = {
        0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334
    };
    uint16_t days, mins, year = 1970, len, before;
    uint8_t month = 11, leap;
    uint32_t m;

    out[0] = out[1] = out[2] = out[3] = 0;
    if (!t)
        return;
    m = t / 60;
    days = (uint16_t)(m / 1440);
    mins = (uint16_t)((uint16_t)m - days * 1440);
    for (;;) {
        leap = (year & 3) == 0;
        len = (uint16_t)(365 + leap);
        if (days < len)
            break;
        days -= len;
        year++;
    }
    for (;;) {
        before = before_month[month];
        if (month > 1)
            before += leap;
        if (days >= before)
            break;
        month--;
    }
    while (year >= 2000)
        year -= 100;
    year -= 1900;
    uint16_t d = (uint16_t)(year << 9 | (month + 1) << 5 | (days - before + 1));
    out[0] = (uint8_t)d;
    out[1] = (uint8_t)(d >> 8);
    for (days = 0; mins >= 60; days++)
        mins -= 60;
    out[2] = (uint8_t)mins;
    out[3] = (uint8_t)days;
}

static void test_to_prodos(void)
{
    uint32_t seed = 0x12345678u;
    unsigned i;

    for (i = 0; i < 400; i++) {
        uint32_t t;
        uint8_t got[6], want[6];

        if (i == 0) t = 0;
        else if (i == 1) t = 1;
        else if (i == 2) t = 59;
        else if (i == 3) t = 60;
        else if (i == 4) t = 61;
        else if (i == 5) t = 86399ul;
        else if (i == 6) t = 86400ul;
        else if (i == 7) t = 86401ul;
        else if (i == 8) t = 0xFFFFFFFFul;
        else if (i < 150) t = (uint32_t)(i - 9) * 1800ul;  /* half-hours */
        else {
            seed = seed * 1664525u + 1013904223u;
            t = seed;
        }
        got[0] = want[0] = 0xA5;
        memset(got + 1, 0xAA, 4);
        memset(want + 1, 0xAA, 4);
        got[5] = want[5] = 0x5A;
        pd_to_prodos(t, got + 1);
        ref_to_prodos(t, want + 1);
        CHECK(!memcmp(got, want, sizeof got),
              "to_prodos %lu: %02X %02X %02X %02X vs %02X %02X %02X %02X",
              (unsigned long)t, got[1], got[2], got[3], got[4],
              want[1], want[2], want[3], want[4]);
    }
}

/* A2-3624: pd_div60/pd_div86400 against the compiler's 32-bit divide.
 * The crafted day-boundary values exercise remainders above 65535, which
 * pd_to_prodos feeds to its second (minute) divide. */
static void test_div_helpers(void)
{
    static const uint32_t edge[] = {
        0, 1, 59, 60, 61, 86399, 86400, 86401, 0xFFFFFFFFu,
        86400ul * 100 + 65535, 86400ul * 100 + 65536,
        86400ul * 100 + 65537, 86400ul * 100 + 80000,
        86400ul * 100 + 86399, 86400ul * 49710 + 23295
    };
    uint32_t t;
    unsigned i;

    for (i = 0; i < sizeof edge / sizeof edge[0]; i++) {
        t = edge[i];
        CHECK(pd_div60(t) == t / 60u, "div60 %lu: %lu vs %lu",
              (unsigned long)t, (unsigned long)pd_div60(t),
              (unsigned long)(t / 60u));
        CHECK(pd_div86400(t) == t / 86400u, "div86400 %lu: %lu vs %lu",
              (unsigned long)t, (unsigned long)pd_div86400(t),
              (unsigned long)(t / 86400u));
    }
    for (i = 0; i < 64; i++) {
        rng = rng * 1664525u + 1013904223u;
        t = rng;
        CHECK(pd_div60(t) == t / 60u, "div60 rnd %lu", (unsigned long)t);
        CHECK(pd_div86400(t) == t / 86400u, "div86400 rnd %lu", (unsigned long)t);
    }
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

extern uint8_t mnt_use(uint8_t idx);
extern uint8_t path_enter(char *p);

static void test_mount_helpers(void)
{
    char path[32];
    uint8_t r;

    memset(superblock, 0, sizeof superblock);
    superblock[0] = 30; superblock[1] = 0;      /* s_ninodes */
    superblock[4] = 1; superblock[5] = 0;       /* s_imap_blocks */
    superblock[6] = 1; superblock[7] = 0;       /* s_zmap_blocks */
    superblock[8] = 18; superblock[9] = 0;      /* s_firstdatazone */
    superblock[16] = 0x78; superblock[17] = 0x24; /* MX_MAGIC */
    superblock[18] = 1; superblock[19] = 0;     /* s_state */
    superblock[20] = 0xE8; superblock[21] = 0x03; /* s_zones = 1000 */

    memset(pd, 0, sizeof pd);
    pd[0] = 0;                                  /* cur: root */
    pd[1] = 1; pd[2] = 2; pd[3] = 0;            /* units: root, /mnt off, /home off */
    /* A2-3139 EVID-02: mnt_attach must invalidate both real cache slots
     * (MX_CACHE_SLOTS=2) and must never touch pd+2114 past cache[1]. */
    pd[50] = 0xA5;                              /* cache[0].valid */
    pd[1082] = 0xA5;                            /* cache[1].valid */
    pd[2114] = 0xA5;                            /* OOB sentinel (was stz pd+2114) */
    flush_ret = 0; flush_calls = 0; drop_calls = 0;
    copy_dst = 0; copy_len = 0; copy_val = 0;
    strcpy(path, "/mnt/b.txt");
    r = path_enter(path);
    CHECK(r == 0 && pd[0] == 1 && !strcmp(path, "/b.txt"),
          "path_enter /mnt routes slot 1 and strips the prefix: r %u cur %u path '%s'",
          r, pd[0], path);
    CHECK(pd[50] == 0 && pd[1082] == 0 && pd[2114] == 0xA5,
          "mnt_attach cleared cache[0]/cache[1] and preserved pd+2114 (%02X %02X %02X)",
          pd[50], pd[1082], pd[2114]);
    CHECK(copy_dst == 0x12FC && copy_len == 1 && copy_val == 2,
          "path_enter publishes /mnt's unit 2 at $12FC (dst $%04X len %u val %u)",
          copy_dst, copy_len, copy_val);
    CHECK(flush_calls == 1 && drop_calls == 1,
          "mnt_use flushed (%u) and drop_lookup'd (%u) once", flush_calls, drop_calls);

    /* /home is the other fixed point and has a 5-character prefix. */
    pd[0] = 1; pd[3] = 3;
    flush_calls = 0; drop_calls = 0;
    copy_dst = 0; copy_len = 0; copy_val = 0;
    strcpy(path, "/home/user/x");
    r = path_enter(path);
    CHECK(r == 0 && pd[0] == 2 && !strcmp(path, "/user/x") &&
          copy_dst == 0x12FC && copy_len == 1 && copy_val == 3,
          "path_enter /home routes slot 2 and strips 5: r %u cur %u unit %u dst $%04X path '%s'",
          r, pd[0], copy_val, copy_dst, path);

    /* An unmounted /mnt is just a directory on the root volume. */
    memset(pd, 0, sizeof pd);
    pd[0] = 0; pd[1] = 1; pd[2] = 0; pd[3] = 0;
    strcpy(path, "/mnt/b.txt");
    r = path_enter(path);
    CHECK(r == 0 && pd[0] == 0 && !strcmp(path, "/mnt/b.txt"),
          "unmounted /mnt stays on the root: r %u cur %u path '%s'", r, pd[0], path);

    /* A flush failure is E_IO and must not switch the volume. */
    pd[0] = 0; pd[2] = 2;
    flush_ret = 1; flush_calls = 0;
    strcpy(path, "/mnt/b.txt");
    r = path_enter(path);
    CHECK(r == 0x27 && pd[0] == 0 && !strcmp(path, "/mnt/b.txt"),
          "a flush failure returns E_IO and leaves the path: r %u cur %u", r, pd[0]);

    /* Relative paths are refused by the helper (find passes absolute ones). */
    flush_ret = 0;
    strcpy(path, "mnt/b.txt");
    CHECK(path_enter(path) == 0x46, "path_enter refuses a relative path");
}

int mx_zone_slot_dbl(void *fs, void *in, uint32_t block, int mut, uint8_t **slot_out);
uint8_t *mx_cache_get_mut(void *fs, uint32_t zone);
uint32_t mx_alloc_zone_for_slot(void *fs);
/* Test state lives in pd[2100..2117] (pd is regular .bss, not .zp). */
#define DBL_SEQ(i) (pd[2100 + 4 * (i)])
#define DBL_I      (pd[2116])
#define DBL_CALLS  (pd[2117])

uint8_t *mx_cache_get_mut(void *fs, uint32_t zone)
{
    (void)fs;
    if (zone == bad_zone)
        return 0;
    return fake_zone(zone);
}
uint32_t mx_alloc_zone_for_slot(void *fs)
{
    (void)fs;
    DBL_CALLS++;
    if (DBL_I >= 4)
        return 0;
    return (uint32_t)DBL_SEQ(DBL_I++);
}
static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint32_t get32le(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
static uint8_t *zbuf(unsigned z) { return bitmap + (z - ZONE0) * 1024u; }

/* A2-3646: independent C reference mirroring minix_ro.c's mx_zone_slot_dbl
 * for a differential mos-sim run against the assembly. The layout offsets
 * (fs+12, fs+20..23, inode+56) are pinned to the real headers by
 * asm_test_layout.c; the shipped-card test also covers the real VFS path. */
#define DBL_PER 256u
static int ref_valid(const uint8_t *ffs, uint32_t z)
{
    uint32_t zones = get32le(ffs + 20);
    uint32_t first = (uint32_t)ffs[12] | (uint32_t)ffs[13] << 8;

    return z == 0 || (z >= first && z < zones);
}
static int ref_zone_slot_dbl(void *fs, uint8_t *inode, uint32_t block,
                             int mut, uint8_t **slot_out)
{
    uint8_t *p;
    uint32_t idx = block / DBL_PER;
    uint32_t dbl = get32le(inode + 56);
    uint32_t sub;

    if (dbl == 0) {
        if (!mut) {
            *slot_out = 0;
            return 0;
        }
        dbl = mx_alloc_zone_for_slot(fs);
        if (!dbl)
            return -28;
        put32le(inode + 56, dbl);
        p = mx_cache_get_mut(fs, dbl);
        if (!p)
            return -5;
        mx_zero(p, 0u, 1024u);
    } else if (mut) {
        p = mx_cache_get_mut(fs, dbl);
        if (!p)
            return -5;
    } else {
        if (!ref_valid((const uint8_t *)fs, dbl))
            return -5;
        p = (uint8_t *)mx_cache_get(fs, dbl);
        if (!p)
            return -5;
    }
    sub = get32le(p + idx * 4u);
    if (sub == 0) {
        if (!mut) {
            *slot_out = 0;
            return 0;
        }
        sub = mx_alloc_zone_for_slot(fs);
        if (!sub)
            return -28;
        p = mx_cache_get_mut(fs, get32le(inode + 56));
        if (!p)
            return -5;
        put32le(p + idx * 4u, sub);
        p = mx_cache_get_mut(fs, sub);
        if (!p)
            return -5;
        mx_zero(p, 0u, 1024u);
    } else if (mut) {
        p = mx_cache_get_mut(fs, sub);
        if (!p)
            return -5;
    } else {
        if (!ref_valid((const uint8_t *)fs, sub))
            return -5;
        p = (uint8_t *)mx_cache_get(fs, sub);
        if (!p)
            return -5;
    }
    *slot_out = p + (block % DBL_PER) * 4u;
    return 0;
}

static void test_zone_slot_dbl(void)
{
    uint8_t ffs[32];
    uint8_t inode[64];
    uint8_t *slot;
    int r;
    const uint32_t blk = 0x1234u;
    const unsigned idx = ((blk >> 8) & 0xffu) << 2;
    const unsigned off = (blk & 0xffu) << 2;

    memset(ffs, 0, sizeof ffs);
    ffs[12] = 2;                 /* s_firstdatazone = 2 */
    ffs[20] = 10;                /* s_zones = 10 (u32 LE) */

#define RESET() do { memset(inode, 0, sizeof inode); bad_zone = 0xFFFFu; \
    DBL_I = DBL_CALLS = 0; memset(pd + 2100, 0, 18); \
    slot = (uint8_t *)0x1234; } while (0)
#define SETZ8(z) put32le(inode + 56, (z))

    /* RO hole (dbl = 0). */
    RESET();
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == 0 && slot == 0, "dbl ro hole: r %d slot %p", r, (void *)slot);

    /* RO double-indirect hit: dbl zone 2 -> sub zone 3, slot = zone3+off. */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    zbuf(3)[off] = 0x5A;
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == 0 && slot == zbuf(3) + off,
          "dbl ro hit: r %d slot %p want %p", r, (void *)slot, (void *)(zbuf(3) + off));

    /* RO NULL sub (hole). */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 0);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == 0 && slot == 0, "dbl ro null sub: r %d slot %p", r, (void *)slot);

    /* RO invalid dbl (below firstdatazone, equal zones, and >16 bits). */
    RESET(); SETZ8(1);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro invalid dbl low: r %d", r);
    RESET(); SETZ8(10);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro invalid dbl == zones: r %d", r);
    RESET(); put32le(inode + 56, 0x00010002u);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro invalid dbl high word: r %d", r);

    /* RO invalid sub (below firstdatazone). */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 1);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro invalid sub: r %d", r);

    /* RO cache failures: master and sub. */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    bad_zone = 2;
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro master miss: r %d", r);
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    bad_zone = 3;
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro sub miss: r %d", r);

    /* RW fresh dbl and fresh sub: alloc 2 then 3; zero both; link master. */
    RESET();
    DBL_SEQ(0) = 2; DBL_SEQ(1) = 3;
    memset(zbuf(2), 0xA5, 1024);
    memset(zbuf(3), 0xA5, 1024);
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == 0 && slot == zbuf(3) + off,
          "dbl rw fresh: r %d slot %p want %p", r, (void *)slot, (void *)(zbuf(3) + off));
    CHECK(get32le(inode + 56) == 2, "dbl rw fresh in->zone[8] %u", (unsigned)get32le(inode + 56));
    CHECK(get32le(zbuf(2) + idx) == 3, "dbl rw fresh master entry %u", (unsigned)get32le(zbuf(2) + idx));
    CHECK(zbuf(2)[0] == 0 && zbuf(2)[1023] == 0 && zbuf(3)[0] == 0 && zbuf(3)[1023] == 0,
          "dbl rw fresh zeroed: m %02x/%02x s %02x/%02x",
          zbuf(2)[0], zbuf(2)[1023], zbuf(3)[0], zbuf(3)[1023]);
    CHECK(DBL_CALLS == 2, "dbl rw fresh alloc calls %u", DBL_CALLS);

    /* RW existing dbl and sub: no alloc, no zeroing. */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    memset(zbuf(3), 0x5A, 1024);
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == 0 && slot == zbuf(3) + off,
          "dbl rw existing: r %d slot %p want %p", r, (void *)slot, (void *)(zbuf(3) + off));
    CHECK(zbuf(3)[0] == 0x5A && DBL_CALLS == 0,
          "dbl rw existing preserved: z0 %02x allocs %u", zbuf(3)[0], DBL_CALLS);

    /* RW existing dbl, null sub: alloc 4, write master entry, zero sub. */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 0);
    DBL_SEQ(0) = 4;
    memset(zbuf(4), 0xA5, 1024);
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == 0 && slot == zbuf(4) + off,
          "dbl rw null sub: r %d slot %p want %p", r, (void *)slot, (void *)(zbuf(4) + off));
    CHECK(get32le(inode + 56) == 2 && get32le(zbuf(2) + idx) == 4,
          "dbl rw null sub links: inz %u ent %u",
          (unsigned)get32le(inode + 56), (unsigned)get32le(zbuf(2) + idx));
    CHECK(zbuf(4)[0] == 0 && zbuf(4)[1023] == 0,
          "dbl rw null sub zeroed: %02x/%02x", zbuf(4)[0], zbuf(4)[1023]);

    /* RW ENOSPC: master alloc failure and sub alloc failure. */
    RESET();
    DBL_SEQ(0) = 0;
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == -28 && get32le(inode + 56) == 0, "dbl rw master enospc: r %d inz %u",
          r, (unsigned)get32le(inode + 56));
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 0);
    DBL_SEQ(0) = 0;
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == -28, "dbl rw sub enospc: r %d", r);

    /* RW cache failures: master fetch, sub fetch, and post-alloc master fetch. */
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    bad_zone = 2;
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == -5, "dbl rw master miss: r %d", r);
    RESET(); SETZ8(2);
    put32le(zbuf(2) + idx, 3);
    bad_zone = 3;
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == -5, "dbl rw sub miss: r %d", r);
    RESET();
    DBL_SEQ(0) = 2; bad_zone = 2;
    r = mx_zone_slot_dbl(ffs, inode, blk, 1, &slot);
    CHECK(r == -5 && get32le(inode + 56) == 2,
          "dbl rw post-alloc miss: r %d inz %u", r, (unsigned)get32le(inode + 56));

    /* Zone numbers above 255 exercise the full-width validator: s_zones is
     * a 32-bit value and firstdatazone/zone[8] must not be truncated to 8
     * bits. 260/299 are valid, 300 is the exclusive upper boundary. */
    memset(ffs, 0, sizeof ffs);
    ffs[12] = 4; ffs[13] = 1;        /* s_firstdatazone = 260 */
    put32le(ffs + 20, 300u);         /* s_zones = 300 */
    RESET(); SETZ8(260);
    put32le(fake_zone(260) + idx, 299);
    fake_zone(299)[off] = 0xA5;
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == 0 && slot == fake_zone(299) + off,
          "dbl ro high hit: r %d slot %p want %p", r, (void *)slot,
          (void *)(fake_zone(299) + off));
    RESET(); SETZ8(260);
    put32le(fake_zone(260) + idx, 300);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro high invalid sub: r %d", r);
    RESET(); SETZ8(300);
    r = mx_zone_slot_dbl(ffs, inode, blk, 0, &slot);
    CHECK(r == -5, "dbl ro high invalid dbl: r %d", r);
#undef RESET
#undef SETZ8
}

enum {
    DD_RO_HOLE, DD_RO_HIT, DD_RO_NULL, DD_RO_INV_LOW, DD_RO_INV_HIGH,
    DD_RO_HIGH_HIT, DD_RO_HIGH_SUB_OUT, DD_RO_HIGH_DBL_OUT,
    DD_RW_FRESH, DD_RW_EXIST, DD_RW_NULL_SUB, DD_RW_MASTER_ENOSPC,
    DD_RW_SUB_ENOSPC, DD_RW_MASTER_MISS, DD_RW_SUB_MISS,
    DD_RW_POSTALLOC_MISS
};
static void dd_setup(int kind, uint8_t *ffs, uint8_t *inode, uint32_t blk)
{
    const unsigned idx = ((blk >> 8) & 0xffu) << 2;
    const unsigned off = (blk & 0xffu) << 2;

    memset(ffs, 0, 32);
    memset(inode, 0, 64);
    memset(bitmap, 0xA5, sizeof bitmap);
    bad_zone = 0xFFFFu;
    DBL_I = DBL_CALLS = 0;
    memset(pd + 2100, 0, 18);
    ffs[12] = 2;
    put32le(ffs + 20, 10u);
    switch (kind) {
    case DD_RO_HOLE:
        break;
    case DD_RO_HIT:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 3);
        fake_zone(3)[off] = 0x5A;
        break;
    case DD_RO_NULL:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 0);
        break;
    case DD_RO_INV_LOW:
        put32le(inode + 56, 1);
        break;
    case DD_RO_INV_HIGH:
        put32le(inode + 56, 0x00010002u);
        break;
    case DD_RO_HIGH_HIT:
        ffs[12] = 4; ffs[13] = 1;
        put32le(ffs + 20, 300u);
        put32le(inode + 56, 260);
        put32le(fake_zone(260) + idx, 299);
        fake_zone(299)[off] = 0x5A;
        break;
    case DD_RO_HIGH_SUB_OUT:
        ffs[12] = 4; ffs[13] = 1;
        put32le(ffs + 20, 300u);
        put32le(inode + 56, 260);
        put32le(fake_zone(260) + idx, 300);
        break;
    case DD_RO_HIGH_DBL_OUT:
        ffs[12] = 4; ffs[13] = 1;
        put32le(ffs + 20, 300u);
        put32le(inode + 56, 300);
        break;
    case DD_RW_FRESH:
        DBL_SEQ(0) = 2; DBL_SEQ(1) = 3;
        break;
    case DD_RW_EXIST:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 3);
        break;
    case DD_RW_NULL_SUB:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 0);
        DBL_SEQ(0) = 4;
        break;
    case DD_RW_MASTER_ENOSPC:
        DBL_SEQ(0) = 0;
        break;
    case DD_RW_SUB_ENOSPC:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 0);
        DBL_SEQ(0) = 0;
        break;
    case DD_RW_MASTER_MISS:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 3);
        bad_zone = 2;
        break;
    case DD_RW_SUB_MISS:
        put32le(inode + 56, 2);
        put32le(fake_zone(2) + idx, 3);
        bad_zone = 3;
        break;
    case DD_RW_POSTALLOC_MISS:
        DBL_SEQ(0) = 2;
        bad_zone = 2;
        break;
    }
}
static void dd_case(int kind, int mut, const char *name)
{
    uint8_t ffs_a[32], ffs_b[32], ina[64], inb[64];
    uint8_t *sa = (uint8_t *)0x1234, *sb = (uint8_t *)0x1234;
    static uint8_t bm_asm[sizeof bitmap];
    const uint32_t blk = 0x1234u;
    unsigned ca, cb;
    int ra, rb;

    dd_setup(kind, ffs_a, ina, blk);
    ra = mx_zone_slot_dbl(ffs_a, ina, blk, mut, &sa);
    ca = DBL_CALLS;
    memcpy(bm_asm, bitmap, sizeof bitmap);
    dd_setup(kind, ffs_b, inb, blk);
    rb = ref_zone_slot_dbl(ffs_b, inb, blk, mut, &sb);
    cb = DBL_CALLS;
    CHECK(ra == rb && sa == sb && ca == cb &&
          !memcmp(ina, inb, sizeof ina) && !memcmp(ffs_a, ffs_b, sizeof ffs_a) &&
          !memcmp(bm_asm, bitmap, sizeof bitmap),
          "dbl diff %s: asm r%d slot %p calls %u vs ref r%d slot %p calls %u",
          name, ra, (void *)sa, ca, rb, (void *)sb, cb);
}
static void test_zone_slot_dbl_diff(void)
{
    dd_case(DD_RO_HOLE, 0, "ro hole");
    dd_case(DD_RO_HIT, 0, "ro hit");
    dd_case(DD_RO_NULL, 0, "ro null sub");
    dd_case(DD_RO_INV_LOW, 0, "ro invalid dbl");
    dd_case(DD_RO_INV_HIGH, 0, "ro invalid high word");
    dd_case(DD_RO_HIGH_HIT, 0, "ro high zone hit");
    dd_case(DD_RO_HIGH_SUB_OUT, 0, "ro high sub out");
    dd_case(DD_RO_HIGH_DBL_OUT, 0, "ro high dbl out");
    dd_case(DD_RW_FRESH, 1, "rw fresh");
    dd_case(DD_RW_EXIST, 1, "rw existing");
    dd_case(DD_RW_NULL_SUB, 1, "rw null sub");
    dd_case(DD_RW_MASTER_ENOSPC, 1, "rw master enospc");
    dd_case(DD_RW_SUB_ENOSPC, 1, "rw sub enospc");
    dd_case(DD_RW_MASTER_MISS, 1, "rw master miss");
    dd_case(DD_RW_SUB_MISS, 1, "rw sub miss");
    dd_case(DD_RW_POSTALLOC_MISS, 1, "rw postalloc miss");
}


int main(void)
{
    test_zero();
    test_count_free();
    test_dirfind();
    test_namecpy();
    test_to_prodos();
    test_div_helpers();
    test_mount_helpers();
    test_lookup_child();
    test_zone_slot_dbl();
    test_zone_slot_dbl_diff();
    printf("asm_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
