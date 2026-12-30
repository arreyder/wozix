/* A2-1397 Phase C: userland randomness -- CoGS RANDOM ($31) first, a 65C02
 * software mixer otherwise (maux.h).
 *
 * The card path is one owned async session (cogs_open_default + the RANDOM
 * framing in cogs.h), chunked at the one-byte count (1..255): submit a
 * count, poll to the $B1 reply, copy. A busy lease, a vanished card, an
 * ERROR or a deadline drops the rest of the request to the software mixer,
 * so a caller always gets its bytes and never has to branch. The card is
 * gated on SYS_KSTAT op 3 only -- a resident cogs.drv IS the capability;
 * an ENOSYS kernel reports no card, the fail-closed 65C02 path.
 *
 * The software mixer (splitmix32) is seeded from SYS_TICK, the pid and a
 * call counter. It is a seed source, not a CSPRNG: it exists so a machine
 * without a CoGS still produces a different sequence per boot and per call.
 *
 * This file is in MAUX_SDK_C, so cc65 compiles it too; the card half is
 * LLVM-MOS only (the port layer's inline asm) and compiles out there.
 */
#include <errno.h>
#include <stdint.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>

#ifdef __clang__
#include <cogs.h>
#include <cogs_port.h>
#include <kstat.h>
#endif

#include <offload.h>

static uint32_t sw_state;
static uint32_t sw_counter;

static uint32_t sw_next(void)
{
    uint32_t z;

    if (sw_state == 0) {                        /* first use: seed it */
        struct maux_tickinfo t;
        uint32_t s = 0x811C9DC5u;               /* FNV-ish constant */
        if (maux_tick(&t) == 0)
            s ^= (uint32_t)t.ticks;
        s = s * 16777619u + (uint32_t)getpid();
        s = s * 16777619u + (uint32_t)sw_counter;
        sw_state = s ? s : 0x9E3779B9u;
    }
    sw_counter++;
    z = (sw_state += 0x9E3779B9u);
    z = (z ^ (z >> 16)) * 0x85EBCA6Bu;
    z = (z ^ (z >> 13)) * 0xC2B2AE35u;
    return z ^ (z >> 16);
}

#ifdef __clang__
static void tick_wait(void)
{
    struct maux_tickinfo tick;

    if (maux_tick(&tick) == 0)
        (void)maux_poll(0, tick.ticks + 6);
}

/* 0 and len bytes filled, or -1 (errno set): the caller's cue to fall back.
 * One owned session; cogs_aq_random_once() closes it on every path, the
 * submit/ERROR/deadline ones included, so the FIFO lease never leaks. */
static int card_random(unsigned char *out, unsigned len)
{
    static struct cogs_aq aq;
    static struct cogs_port port;

    cogs_aq_close(&aq);                 /* an earlier call may have failed */
    if (cogs_open_default(&aq, &port, 0) != 0)
        return -1;
    return cogs_aq_random_once(&aq, out, len, 4000, tick_wait);
}
#endif /* __clang__ */

int maux_random_bytes(void *buf, unsigned len)
{
    unsigned char *p = (unsigned char *)buf;
    unsigned i;

    if (!p && len) {
        errno = EINVAL;
        return -1;
    }
    if (len == 0)
        return 0;
#ifdef __clang__
    if (maux_offload_enabled() && cogs_aq_random_worthwhile(1, len)) {
        struct maux_kstat_hw hw;
        if (maux_kstat_hw(&hw) == 0 && maux_hw_has(&hw, MAUX_CAP_COGS) &&
            card_random(p, len) == 0)
            return 0;
    }
#endif
    for (i = 0; i < len; i++)
        p[i] = (unsigned char)(sw_next() >> 24);
    return 0;
}

unsigned long maux_random_seed(void)
{
    unsigned char b[4];

    if (maux_random_bytes(b, 4) != 0)
        return (unsigned long)sw_next();
    return ((unsigned long)b[0] << 24) | ((unsigned long)b[1] << 16) |
           ((unsigned long)b[2] << 8) | (unsigned long)b[3];
}
