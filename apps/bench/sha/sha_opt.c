/* sbase libutil/sha256.c processblock (public domain, "based on fips180-3"),
 * Optimised for 8-bit targets: every 32-bit rotation is a byte permutation
 * (free on a byte machine: it only renames bytes) plus the fewest 1-bit
 * rotates. ror(x,k) for k = 8q + r becomes rotr8^q then r single-bit
 * right rotates, or (when 8 - r is smaller) one more byte step and 8 - r
 * left rotates:
 *   S1: ror6 = l2(r8)  ror11 = r3(r8)  ror25 = r1(r24)      6 bit-rotates
 *   S0: ror2 = r2      ror13 = l3(r16) ror22 = l2(r24)      7
 *   R0: ror7 = l1(r8)  ror18 = r2(r16) >>3                  3 + shift 3
 *   R1: ror17 = r1(r16) ror19 = r2(ror17) >>10 = (>>8)>>2   3 + shift 2 */
#include "sha256k.h"

static inline uint32_t r8(uint32_t x)  { return (x >> 8) | (x << 24); }
static inline uint32_t r16(uint32_t x) { return (x >> 16) | (x << 16); }
static inline uint32_t r24(uint32_t x) { return (x >> 24) | (x << 8); }
static inline uint32_t r1(uint32_t x)  { return (x >> 1) | (x << 31); }
static inline uint32_t l1(uint32_t x)  { return (x << 1) | (x >> 31); }
#define Ch(x,y,z)  (z ^ (x & (y ^ z)))
#define Maj(x,y,z) ((x & y) | (z & (x | y)))
static inline uint32_t S0(uint32_t a)
{
	uint32_t t16 = r16(a), t24 = r24(a);
	return r1(r1(a)) ^ l1(l1(l1(t16))) ^ l1(l1(t24));
}
static inline uint32_t S1(uint32_t e)
{
	uint32_t t8 = r8(e);
	return l1(l1(t8)) ^ r1(r1(r1(t8))) ^ r1(r24(e));
}
static inline uint32_t R0(uint32_t x)
{
	return l1(r8(x)) ^ r1(r1(r16(x))) ^ (x >> 3);
}
static inline uint32_t R1(uint32_t x)
{
	uint32_t t17 = r1(r16(x));
	return t17 ^ r1(r1(t17)) ^ ((x >> 8) >> 2);
}

extern const uint32_t sha_K[64];
#define K sha_K

void sha_opt(uint32_t hs[8], const uint8_t *buf)
{
#ifdef __CC65__
	static uint32_t W[64];	/* cc65: a frame holds at most 256 bytes of locals */
	uint32_t t1, a, b, c, d, e, f, g, h;
#else
	uint32_t W[64], t1, a, b, c, d, e, f, g, h;
#endif
	int i;

	for (i = 0; i < 16; i++) {
		W[i] = (uint32_t)buf[4*i]<<24;
		W[i] |= (uint32_t)buf[4*i+1]<<16;
		W[i] |= (uint32_t)buf[4*i+2]<<8;
		W[i] |= buf[4*i+3];
	}
	for (; i < 64; i++)
		W[i] = R1(W[i-2]) + W[i-7] + R0(W[i-15]) + W[i-16];
	a = hs[0];
	b = hs[1];
	c = hs[2];
	d = hs[3];
	e = hs[4];
	f = hs[5];
	g = hs[6];
	h = hs[7];
	/* 8 rounds per iteration with the variables renamed instead of
	 * shuffled: no a..h moves at all. */
#define RND(a,b,c,d,e,f,g,h,k) do { \
		t1 = h + S1(e) + Ch(e,f,g) + K[k] + W[k]; \
		d += t1; \
		h = t1 + S0(a) + Maj(a,b,c); \
	} while (0)
	for (i = 0; i < 64; i += 8) {
		RND(a,b,c,d,e,f,g,h,i);
		RND(h,a,b,c,d,e,f,g,i+1);
		RND(g,h,a,b,c,d,e,f,i+2);
		RND(f,g,h,a,b,c,d,e,i+3);
		RND(e,f,g,h,a,b,c,d,i+4);
		RND(d,e,f,g,h,a,b,c,i+5);
		RND(c,d,e,f,g,h,a,b,i+6);
		RND(b,c,d,e,f,g,h,a,i+7);
	}
	hs[0] += a;
	hs[1] += b;
	hs[2] += c;
	hs[3] += d;
	hs[4] += e;
	hs[5] += f;
	hs[6] += g;
	hs[7] += h;
}
