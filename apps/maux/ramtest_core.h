/* ramtest_core.h -- pure-C memory pattern engine for ramtest(1) (A2-653).
 *
 * The engine works on whatever buffer the caller owns, so the host tests run
 * the identical code the target links -- no SDK calls here. Every test reports
 * the exact failing offset and the expected/actual byte instead of a bare
 * failure, which is what makes a marginal RAM fault useful.
 */
#ifndef RAMTEST_CORE_H
#define RAMTEST_CORE_H

#include <stdio.h>
#include <string.h>

/* One test's verdict. ok == 0 means offset/expected/actual are meaningful. */
struct rt_fail {
    unsigned long offset;
    unsigned char expected;
    unsigned char actual;
    int ok;
};

/* Does buf[0..len) hold `pat` everywhere? On the first mismatch records the
 * offset and both bytes. This is the shared detection core: the write-then-
 * read engines below are fill + rt_verify, so testing this tests their
 * failure reporting too. */
static inline int rt_verify(const unsigned char *buf, unsigned long len,
                            unsigned char pat, struct rt_fail *r)
{
    unsigned long i;
    r->ok = 1;
    r->offset = 0;
    r->expected = pat;
    r->actual = 0;
    for (i = 0; i < len; i++) {
        if (buf[i] != pat) {
            r->ok = 0;
            r->offset = i;
            r->actual = buf[i];
            return 0;
        }
    }
    return 1;
}

static inline void rt_fill(unsigned char *buf, unsigned long len, unsigned char pat)
{
    unsigned long i;
    for (i = 0; i < len; i++)
        buf[i] = pat;
}

/* Fast march: fill with one pattern, read every cell back. */
static inline void rt_walk(unsigned char *buf, unsigned long len, unsigned char pat,
                           struct rt_fail *r)
{
    rt_fill(buf, len, pat);
    rt_verify(buf, len, pat, r);
}

/* Checkerboard: 0xAA then its complement 0x55, so a cell stuck in either
 * state is caught whichever pass it is written in. */
static inline void rt_checkerboard(unsigned char *buf, unsigned long len, struct rt_fail *r)
{
    rt_walk(buf, len, 0xAA, r);
    if (r->ok)
        rt_walk(buf, len, 0x55, r);
}

/* Address uniqueness: write the low byte of each offset and check it, then
 * the high byte. Two passes catch both adjacent-cell faults and aliasing
 * between cells whose addresses differ by a multiple of 256. */
static inline void rt_addr_unique(unsigned char *buf, unsigned long len, struct rt_fail *r)
{
    unsigned long i;
    rt_fill(buf, len, 0);
    for (i = 0; i < len; i++)
        buf[i] = (unsigned char)(i & 0xFFu);
    for (i = 0; i < len; i++) {
        unsigned char want = (unsigned char)(i & 0xFFu);
        if (buf[i] != want) {
            r->ok = 0; r->offset = i; r->expected = want; r->actual = buf[i];
            return;
        }
    }
    for (i = 0; i < len; i++)
        buf[i] = (unsigned char)((i >> 8) & 0xFFu);
    for (i = 0; i < len; i++) {
        unsigned char want = (unsigned char)((i >> 8) & 0xFFu);
        if (buf[i] != want) {
            r->ok = 0; r->offset = i; r->expected = want; r->actual = buf[i];
            return;
        }
    }
    r->ok = 1; r->offset = 0; r->expected = 0; r->actual = 0;
}

/* "march: OK" or "march: FAIL at 0x0042: expected AA, actual 55". */
static inline int rt_fmt(const char *name, const struct rt_fail *r, char *out, unsigned int cap)
{
    int n;
    if (!out || cap == 0)
        return 0;
    if (r->ok)
        n = snprintf(out, cap, "%s: OK", name);
    else
        n = snprintf(out, cap, "%s: FAIL at 0x%04lX: expected %02X, actual %02X",
                     name, r->offset, r->expected, r->actual);
    return n < 0 ? 0 : n;
}

#endif /* RAMTEST_CORE_H */
