/* httpget_sha.h -- compact streaming SHA-256 (FIPS 180-4) + strict
 * 64-hex digest parser for httpget --sha256 (A2-4076, gh#43).
 *
 * Plain C99, no handwritten 65C02 asm, no pointer-punning casts: bytes are
 * assembled big-endian with shifts, so the same source is host-tested
 * under ASan/UBSan and compiled for the 65C02. The message schedule is a
 * rolling 16-word window kept inside the context (not on the soft stack).
 * Byte counts are 32-bit (a 4 GiB body is far beyond any ProDOS volume).
 *
 * Define HG_SHA_ATTR before including to place the functions in a specific
 * section (empty by default: flat .text) and HG_SHA_RODATA for the
 * round-constant table. */
#ifndef HTTPGET_SHA_H
#define HTTPGET_SHA_H

#include <stdint.h>
#include <string.h>

#ifndef HG_SHA_ATTR
#define HG_SHA_ATTR
#endif
#ifndef HG_SHA_RODATA
#define HG_SHA_RODATA
#endif

typedef struct {
    uint32_t h[8];
    uint32_t w[16];
    uint32_t nbytes;
    unsigned char buf[64];
    unsigned char fill;
} hg_sha256;

static const uint32_t hg_k[64] HG_SHA_RODATA = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static HG_SHA_ATTR uint32_t hg_rotr(uint32_t x, unsigned n)
{
    return (x >> n) | (x << (32u - n));
}

static HG_SHA_ATTR void hg_sha_block(hg_sha256 *s)
{
    uint32_t v[8], t1, t2;
    uint32_t *w = s->w;
    const unsigned char *p = s->buf;
    unsigned i;

    for (i = 0; i < 16; i++, p += 4)
        w[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
               ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    memcpy(v, s->h, sizeof v);
    for (i = 0; i < 64; i++) {
        uint32_t wi;
        if (i < 16) {
            wi = w[i];
        } else {
            uint32_t a = w[(i + 1) & 15], b = w[(i + 14) & 15];
            wi = w[i & 15] + (hg_rotr(a, 7) ^ hg_rotr(a, 18) ^ (a >> 3)) +
                 w[(i + 9) & 15] + (hg_rotr(b, 17) ^ hg_rotr(b, 19) ^ (b >> 10));
            w[i & 15] = wi;
        }
        t1 = v[7] + (hg_rotr(v[4], 6) ^ hg_rotr(v[4], 11) ^ hg_rotr(v[4], 25)) +
             ((v[4] & v[5]) ^ (~v[4] & v[6])) + hg_k[i] + wi;
        t2 = (hg_rotr(v[0], 2) ^ hg_rotr(v[0], 13) ^ hg_rotr(v[0], 22)) +
             ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        {
            unsigned j;
            for (j = 7; j; j--)
                v[j] = v[j - 1];
        }
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++)
        s->h[i] += v[i];
}

static HG_SHA_ATTR void hg_sha_init(hg_sha256 *s)
{
    static const uint32_t iv[8] HG_SHA_RODATA = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    memset(s, 0, sizeof *s);
    memcpy(s->h, iv, sizeof iv);
}

static HG_SHA_ATTR void hg_sha_update(hg_sha256 *s, const unsigned char *d, unsigned n)
{
    s->nbytes += n;
    while (n) {
        unsigned take = 64u - s->fill;
        if (take > n)
            take = n;
        memcpy(s->buf + s->fill, d, take);
        s->fill = (unsigned char)(s->fill + take);
        d += take;
        n -= take;
        if (s->fill == 64) {
            hg_sha_block(s);
            s->fill = 0;
        }
    }
}

static HG_SHA_ATTR void hg_sha_final(hg_sha256 *s, unsigned char md[32])
{
    uint32_t hi = s->nbytes >> 29, lo = s->nbytes << 3;
    unsigned i;

    s->buf[s->fill++] = 0x80;
    if (s->fill > 56) {
        memset(s->buf + s->fill, 0, 64u - s->fill);
        hg_sha_block(s);
        s->fill = 0;
    }
    memset(s->buf + s->fill, 0, 56u - s->fill);
    for (i = 0; i < 4; i++) {
        s->buf[56 + i] = (unsigned char)(hi >> (24 - 8 * i));
        s->buf[60 + i] = (unsigned char)(lo >> (24 - 8 * i));
    }
    hg_sha_block(s);
    for (i = 0; i < 32; i++)
        md[i] = (unsigned char)(s->h[i >> 2] >> (24 - 8 * (i & 3)));
}

/* A2-4160 F6: HTTP_DONE ($95) total_len is the sum of the DATA payload
 * lengths delivered for the request (techref 5.7). When the card reports a
 * nonzero total, the received count must match exactly or the stream was
 * truncated/corrupted and the body must not be accepted. A zero total (a
 * card/firmware that does not report one) imposes no constraint. */
static inline int hg_total_ok(unsigned long got, unsigned long total)
{
    return total == 0 || got == total;
}

/* Exactly 64 hex digits (either case), nothing else. 0 = ok, -1 = reject. */
static HG_SHA_ATTR int hg_hex_digest(const char *t, unsigned char md[32])
{
    unsigned i;

    if (!t)
        return -1;
    for (i = 0; i < 64; i++) {
        unsigned char c = (unsigned char)t[i], v;
        if (c >= '0' && c <= '9')
            v = (unsigned char)(c - '0');
        else if (c >= 'a' && c <= 'f')
            v = (unsigned char)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            v = (unsigned char)(c - 'A' + 10);
        else
            return -1;          /* NUL (short), '@', '`', 'g', ... */
        if (i & 1)
            md[i >> 1] = (unsigned char)(md[i >> 1] | v);
        else
            md[i >> 1] = (unsigned char)(v << 4);
    }
    return t[64] == '\0' ? 0 : -1;
}

#endif
