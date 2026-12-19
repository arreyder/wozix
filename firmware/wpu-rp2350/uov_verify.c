/* A2-1654: GF(256)/UOV verify + SHA-256 digest. Pure C99, zero-malloc,
 * no mutable globals: safe to compile into the RP2350 firmware and the
 * HOST tests unchanged. See uov_verify.h for layouts and contracts. */
#include "uov_verify.h"
#include <string.h>

static uint8_t gf_xtime(uint8_t a)
{
    uint8_t mask = (uint8_t)(-(int)((a >> 7) & 1u));
    return (uint8_t)((a << 1) ^ (0x1Bu & mask));
}

uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0, aa = a;
    unsigned i;
    for (i = 0; i < 8; ++i) {
        uint8_t bit = (uint8_t)(-(int)(b & 1u));
        r ^= (uint8_t)(aa & bit);
        aa = gf_xtime(aa);
        b >>= 1;
    }
    return r;
}

uint8_t gf_inv(uint8_t a)
{
    /* a^254 by square-and-multiply over GF(256) (no data-indexed
     * tables). inv(0)=0 by the gf_div convention. */
    uint8_t r = 1, base = a;
    unsigned e = 254, i;
    for (i = 0; i < 8; ++i) {
        uint8_t bit = (uint8_t)(-(int)(e & 1u)); /* 0xFF when bit set */
        r ^= (uint8_t)(gf_mul(r, base) & bit) ^ r ^ (uint8_t)(r & (uint8_t)~bit);
        /* r = bit ? r*base : r, branchless */
        e >>= 1;
        base = gf_mul(base, base);
    }
    return r;
}

uint8_t gf_div(uint8_t a, uint8_t b) { return gf_mul(a, gf_inv(b)); }

int uov_params_valid(const uov_params_t *p)
{
    return p && p->v >= 1 && p->o >= 1 &&
           p->v <= UOV_MAX_V && p->o <= UOV_MAX_O;
}

size_t uov_pk_len(const uov_params_t *p)
{
    unsigned n = UOV_N(p);
    return (size_t)UOV_M(p) * (n * (n + 1) / 2 + n + 1);
}
size_t uov_sig_len(const uov_params_t *p) { return UOV_N(p); }
size_t uov_digest_len(const uov_params_t *p) { return UOV_M(p); }

/* --- SHA-256 (FIPS 180-4), streaming state on the caller stack --- */
typedef struct { uint32_t h[8]; uint64_t bits; uint8_t buf[64]; unsigned used; } sha256_t;
static const uint32_t K256[64] = {
 0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
 0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
 0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
 0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
 0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
 0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
 0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
 0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
static uint32_t rotr(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }
static void sha256_block(sha256_t *s, const uint8_t *p)
{
    uint32_t w[64]; unsigned i;
    for (i = 0; i < 16; ++i)
        w[i] = ((uint32_t)p[4*i]<<24)|((uint32_t)p[4*i+1]<<16)|((uint32_t)p[4*i+2]<<8)|p[4*i+3];
    for (i = 16; i < 64; ++i) {
        uint32_t s0 = rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3);
        uint32_t s1 = rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);
        w[i] = w[i-16]+s0+w[i-7]+s1;
    }
    { uint32_t a=s->h[0],b=s->h[1],c=s->h[2],d=s->h[3],e=s->h[4],f=s->h[5],g=s->h[6],h=s->h[7];
      for (i = 0; i < 64; ++i) {
          uint32_t S1=rotr(e,6)^rotr(e,11)^rotr(e,25), ch=(e&f)^(~e&g);
          uint32_t t1=h+S1+ch+K256[i]+w[i], S0=rotr(a,2)^rotr(a,13)^rotr(a,22), mj=(a&b)^(a&c)^(b&c);
          h=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+S0+mj;
      }
      s->h[0]+=a;s->h[1]+=b;s->h[2]+=c;s->h[3]+=d;s->h[4]+=e;s->h[5]+=f;s->h[6]+=g;s->h[7]+=h; }
}
int uov_digest(const uint8_t *msg, size_t len, uint8_t *out, size_t m)
{
    static const uint32_t H0[8] = {0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
                                   0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u};
    sha256_t s; unsigned i; size_t off = 0; uint8_t full[32];
    if (!out || m == 0 || m > 32 || (!msg && len)) return -1;
    memcpy(s.h, H0, sizeof s.h); s.bits = (uint64_t)len * 8; s.used = 0;
    while (len - off >= 64) { sha256_block(&s, msg + off); off += 64; }
    s.used = (unsigned)(len - off);
    if (s.used) memcpy(s.buf, msg + off, s.used);
    s.buf[s.used++] = 0x80;
    if (s.used > 56) { while (s.used < 64) s.buf[s.used++] = 0; sha256_block(&s, s.buf); s.used = 0; }
    while (s.used < 56) s.buf[s.used++] = 0;
    for (i = 0; i < 8; ++i) s.buf[56+i] = (uint8_t)(s.bits >> (56 - 8*i));
    sha256_block(&s, s.buf);
    for (i = 0; i < 8; ++i) {
        full[4*i]=(uint8_t)(s.h[i]>>24); full[4*i+1]=(uint8_t)(s.h[i]>>16);
        full[4*i+2]=(uint8_t)(s.h[i]>>8); full[4*i+3]=(uint8_t)s.h[i];
    }
    memcpy(out, full, m);
    return 0;
}

/* --- UOV verification --- */
int uov_verify(const uov_params_t *p, const uint8_t *pk, size_t pk_len,
               const uint8_t *sig, size_t sig_len,
               const uint8_t *digest, size_t digest_len)
{
    unsigned n, m, k, i, j;
    uint8_t diff = 0;
    const uint8_t *q;
    if (!uov_params_valid(p) || !pk || !sig || !digest) return -1;
    if (pk_len != uov_pk_len(p) || sig_len != uov_sig_len(p) ||
        digest_len != uov_digest_len(p)) return -1;
    n = UOV_N(p); m = UOV_M(p);
    q = pk;
    for (k = 0; k < m; ++k) {
        uint8_t acc = 0;
        for (i = 0; i < n; ++i)
            for (j = i; j < n; ++j)
                acc ^= gf_mul(*q++, gf_mul(sig[i], sig[j]));
        for (i = 0; i < n; ++i) acc ^= gf_mul(*q++, sig[i]);
        acc ^= *q++;
        diff |= (uint8_t)(acc ^ digest[k]);
    }
    /* constant-time nonzero test on accumulated diff */
    return diff == 0 ? 1 : 0;
}

int uov_verify_msg(const uov_params_t *p, const uint8_t *pk, size_t pk_len,
                   const uint8_t *sig, size_t sig_len,
                   const uint8_t *msg, size_t msg_len)
{
    uint8_t digest[32];
    if (!uov_params_valid(p) || UOV_M(p) > 32) return -1;
    if (uov_digest(msg, msg_len, digest, UOV_M(p)) != 0) return -1;
    return uov_verify(p, pk, pk_len, sig, sig_len, digest, UOV_M(p));
}
