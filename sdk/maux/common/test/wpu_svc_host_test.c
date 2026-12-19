/* Host differential tests for A2-1653 wpu_svc.c.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -DWPU_HOST_TEST \
 *       -I sdk/maux/include -I firmware/wpu-rp2350 \
 *       sdk/maux/common/wpu_offload.c sdk/maux/common/offload.c sdk/maux/common/wpu_svc.c \
 *       sdk/maux/common/hwcap.c firmware/wpu-rp2350/wpu_mmio.c \
 *       sdk/maux/common/test/wpu_svc_host_test.c -o /tmp/wpu_svc_test
 *   (repeat with -fsanitize=address,undefined; scripts/test-wpu-svc-host.sh)
 *
 * Proves offload == software bit-for-bit: POSIX cksum canonicals
 * (from upstream cksum.s, verified vs BSD cksum) under 1B/15B/16B/
 * 17B/multi-block chunkings with the WPU model live and with
 * WOZIX_NO_OFFLOAD=1; SHA-256 known vectors + chunked==one-shot;
 * PackBits RLE roundtrips (empty, runs, literals, chunked 1B). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <kstat.h>
#include <wpu.h>
#include <wpu_svc.h>
#include "wpu_mmio.h"

static int checks, fails;
static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) { ++fails; printf("FAIL: %s\n", what); }
}

/* host MMIO backing + KSTAT stub (same pattern as wpu_host_test) */
static wpu_mmio_t win;
static void *fake_base = &win;
static int hw_caps;
void wpu_set_mmio_base(void *base) { fake_base = base; }
void *wpu_mmio_base(void) { return fake_base; }
uint8_t wpu_reg_read(unsigned reg) { return wpu_mmio_read(&win, reg); }
void wpu_reg_write(unsigned reg, uint8_t val) { wpu_mmio_write(&win, reg, val); }
int maux_kstat_hw(struct maux_kstat_hw *out)
{
    memset(out, 0, sizeof *out);
    out->ver = MAUX_HW_VER;
    out->caps = (unsigned char)hw_caps;
    return 0;
}

static uint32_t cksum_chunked(const uint8_t *buf, size_t len, size_t chunk)
{
    wpu_cksum_ctx ctx;
    size_t off = 0;
    wpu_cksum_init(&ctx);
    while (off < len) {
        size_t n = chunk;
        if (n > len - off) n = len - off;
        wpu_cksum_update(&ctx, buf + off, n);
        off += n;
    }
    if (len == 0)
        wpu_cksum_update(&ctx, buf, 0);
    return wpu_cksum_finish(&ctx);
}

static uint32_t cksum_ref(const uint8_t *buf, size_t len)
{
    uint32_t crc = wpu_crcposix_update_sw(0, buf, len);
    uint64_t l = len;
    while (l) {
        uint8_t b = (uint8_t)l;
        crc = wpu_crcposix_update_sw(crc, &b, 1);
        l >>= 8;
    }
    return ~crc;
}

typedef struct { uint8_t buf[8192]; size_t n; } sink_t;
static void sink(void *ud, uint8_t b)
{
    sink_t *s = (sink_t *)ud;
    if (s->n < sizeof s->buf) s->buf[s->n++] = b;
}

static void test_cksum(void)
{
    static const struct { const char *s; uint32_t want; } v[] = {
        {"", 4294967295u}, {"a", 1220704766u},
        {"abc", 1219131554u}, {"123456789", 930766865u} };
    static uint8_t big768[768];
    static const size_t chunks[] = {1, 15, 16, 17, 64, 255, 768};
    unsigned i, k;
    for (i = 0; i < 768; ++i) big768[i] = (uint8_t)i;
    for (i = 0; i < sizeof v / sizeof v[0]; ++i) {
        check(cksum_ref((const uint8_t *)v[i].s, strlen(v[i].s)) == v[i].want,
              "cksum ref canonical");
        check(wpu_cksum((const uint8_t *)v[i].s, strlen(v[i].s)) == v[i].want,
              "cksum svc canonical");
    }
    check(cksum_ref(big768, 768) == 794916923u, "cksum ref 768B fixture");
    for (k = 0; k < sizeof chunks / sizeof chunks[0]; ++k) {
        char what[48];
        snprintf(what, sizeof what, "cksum chunk=%u == ref", (unsigned)chunks[k]);
        check(cksum_chunked(big768, 768, chunks[k]) == 794916923u, what);
    }
    /* env override: WOZIX_NO_OFFLOAD=1 -> software, same bits */
    hw_caps = MAUX_CAP_WPU;
    wpu_mmio_reset(&win);
    check(cksum_chunked(big768, 768, 64) == 794916923u, "cksum mmio 64B chunks");
    setenv("WOZIX_NO_OFFLOAD", "1", 1);
    check(maux_wpu_svc_wpu() == 0, "env override hides WPU");
    check(cksum_chunked(big768, 768, 64) == 794916923u, "cksum no-offload same bits");
    unsetenv("WOZIX_NO_OFFLOAD");
    hw_caps = 0;
    check(cksum_chunked(big768, 768, 64) == 794916923u, "cksum no-cap same bits");
}

static void test_sha(void)
{
    static const uint8_t empty_md[32] = {
        0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55};
    static const uint8_t abc_md[32] = {
        0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
        0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
    uint8_t md[32];
    wpu_sha256_ctx ctx;
    const char *msg56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static const uint8_t m56_md[32] = {
        0x24,0x8d,0x6a,0x61,0xd2,0x06,0x38,0xb8,0xe5,0xc0,0x26,0x93,0x0c,0x3e,0x60,0x39,
        0xa3,0x3c,0xe4,0x59,0x64,0xff,0x21,0x67,0xf6,0xec,0xed,0xd4,0x19,0xdb,0x06,0xc1};
    wpu_sha256_oneshot((const uint8_t *)"", 0, md);
    check(!memcmp(md, empty_md, 32), "sha256 empty");
    wpu_sha256_oneshot((const uint8_t *)"abc", 3, md);
    check(!memcmp(md, abc_md, 32), "sha256 abc");
    wpu_sha256_oneshot((const uint8_t *)msg56, strlen(msg56), md);
    check(!memcmp(md, m56_md, 32), "sha256 56B vector");
    /* chunked (1B at a time) == one-shot, incl. padding boundary lens */
    { static uint8_t buf[200]; size_t len;
      for (len = 0; len <= 130; ++len) {
          size_t j; unsigned char one[32];
          for (j = 0; j < len; ++j) buf[j] = (uint8_t)(j * 31 + 7);
          wpu_sha256_init(&ctx);
          for (j = 0; j < len; ++j) wpu_sha256_update(&ctx, buf + j, 1);
          wpu_sha256_finish(&ctx, md);
          wpu_sha256_oneshot(buf, len, one);
          if (memcmp(md, one, 32)) { check(0, "sha256 chunked==oneshot"); break; }
      }
      check(len > 130, "sha256 chunked 0..130 all match"); }
    (void)ctx;
}

static void rle_roundtrip(const uint8_t *in, size_t len, size_t chunk, const char *what)
{
    sink_t enc = {{0}, 0}, dec = {{0}, 0};
    wpu_rle_enc_ctx e;
    wpu_rle_dec_ctx d;
    size_t off = 0;
    wpu_rle_enc_init(&e, sink, &enc);
    while (off < len) {
        size_t n = chunk;
        if (n > len - off) n = len - off;
        wpu_rle_enc_update(&e, in + off, n);
        off += n;
    }
    wpu_rle_enc_finish(&e);
    wpu_rle_dec_init(&d, sink, &dec);
    off = 0;
    while (off < enc.n) {
        size_t n = chunk;
        if (n > enc.n - off) n = enc.n - off;
        wpu_rle_dec_update(&d, enc.buf + off, n);
        off += n;
    }
    check(dec.n == len && !memcmp(dec.buf, in, len), what);
}

static void test_rle(void)
{
    static uint8_t rnd[1000], runs[500];
    size_t i;
    for (i = 0; i < sizeof rnd; ++i) rnd[i] = (uint8_t)(i * 73 + (i >> 3));
    memset(runs, 0x41, 200);
    memset(runs + 200, 0x00, 150);
    memset(runs + 350, 0xFF, 150);
    rle_roundtrip((const uint8_t *)"", 0, 1, "rle empty");
    rle_roundtrip((const uint8_t *)"a", 1, 1, "rle 1B");
    rle_roundtrip(rnd, sizeof rnd, 1000, "rle random-ish");
    rle_roundtrip(rnd, sizeof rnd, 1, "rle random-ish 1B chunks");
    rle_roundtrip(runs, sizeof runs, 7, "rle long runs chunked");
    rle_roundtrip((const uint8_t *)"aaabbbcc", 8, 3, "rle short runs");
}

int main(void)
{
    hw_caps = MAUX_CAP_WPU;
    wpu_mmio_reset(&win);
    test_cksum();
    test_sha();
    test_rle();
    printf("wpu_svc_host_test: %d checks, %d fails\n", checks, fails);
    return fails != 0;
}
