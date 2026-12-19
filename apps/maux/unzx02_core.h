/* unzx02_core.h -- bounded streaming ZX02 decoder (A2-1070).
 *
 * The same algorithm as firmware/zcodec/zx02b.s and apps/maux/cc.c, with two
 * changes for a CLI: input arrives through a callback (a file or a memory
 * buffer, so the host tests drive it directly) and output goes through a
 * callback while the last UZ_WINDOW bytes stay in a ring for back-
 * references. The lab's ZX02 encoder (internal/zx02) caps the window at
 * 4096 bytes, so the ring is the whole window: a stream that asks for more
 * is refused rather than decoded wrongly. Output is bounded at UZ_MAX_OUT so
 * a malformed stream cannot run away.
 */
#ifndef UNZX02_CORE_H
#define UNZX02_CORE_H

#define UZ_WINDOW  4096
#define UZ_MAX_OUT 0x400000UL

struct uz {
    int (*get)(void *ctx);                  /* next input byte, or -1 */
    int (*put)(void *ctx, unsigned char c); /* 0 ok, -1 write failed */
    void *ctx;
    unsigned char win[UZ_WINDOW];
    unsigned long dpos;
    unsigned off;
    unsigned char bitr;
};

static inline int uz_byte(struct uz *z)
{
    return z->get(z->ctx);
}

static inline int uz_asl(struct uz *z)
{
    int c = (z->bitr & 0x80) ? 1 : 0;

    z->bitr = (unsigned char)(z->bitr << 1);
    return c;
}

static inline int uz_out(struct uz *z, unsigned char c)
{
    if (z->dpos >= UZ_MAX_OUT)
        return -1;
    z->win[z->dpos & (UZ_WINDOW - 1)] = c;
    z->dpos++;
    return z->put(z->ctx, c);
}

static inline int uz_copy(struct uz *z, unsigned off, unsigned cnt)
{
    while (cnt--) {
        unsigned char c = z->win[(z->dpos - off) & (UZ_WINDOW - 1)];

        if (uz_out(z, c))
            return -1;
    }
    return 0;
}

/* Interlaced Elias gamma, exactly as zx02b.s: the reservoir's empty sentinel
 * is 0x80, and a new byte is loaded lazily when a bit pair is consumed. */
static inline int uz_elias(struct uz *z, unsigned char init, int have_first,
                           unsigned char first_c)
{
    unsigned char a = init, c;

    if (have_first) {
        c = first_c;
        while (c) {
            if (z->bitr == 0x80)
                return -1;
            a = (unsigned char)((a << 1) | uz_asl(z));
            c = (unsigned char)uz_asl(z);
            if (z->bitr == 0) {
                int b = uz_byte(z);

                if (b < 0)
                    return -1;
                c = (unsigned char)((b & 0x80) ? 1 : 0);
                z->bitr = (unsigned char)((b << 1) | 1);
            }
        }
        return (int)a;
    }
    for (;;) {
        c = (unsigned char)uz_asl(z);
        if (z->bitr == 0) {
            int b = uz_byte(z);

            if (b < 0)
                return -1;
            c = (unsigned char)((b & 0x80) ? 1 : 0);
            z->bitr = (unsigned char)((b << 1) | 1);
        }
        if (!c)
            return (int)a;
        if (z->bitr == 0x80)
            return -1;
        a = (unsigned char)((a << 1) | uz_asl(z));
    }
}

/* Decode the whole stream. Returns the output length, or -1 on a malformed,
 * truncated or over-bound stream, or a write error. */
static inline long uz_decode(struct uz *z)
{
    unsigned char state = 0;

    z->dpos = 0;
    z->off = 1;
    z->bitr = 0x80;
    for (;;) {
        if (state == 0) {
            int e = uz_elias(z, 1, 0, 0);
            unsigned cnt;

            if (e < 0)
                return -1;
            cnt = e ? (unsigned)e : 256;
            while (cnt--) {
                int b = uz_byte(z);

                if (b < 0)
                    return -1;
                if (uz_out(z, (unsigned char)b))
                    return -1;
            }
            if (z->bitr == 0x80)
                return -1;
            state = (unsigned char)(uz_asl(z) ? 2 : 1);
        } else if (state == 1) {
            int e = uz_elias(z, 1, 0, 0);
            unsigned cnt;

            if (e < 0)
                return -1;
            cnt = e ? (unsigned)e : 256;
            if (!z->off || z->off > z->dpos || z->off > UZ_WINDOW)
                return -1;
            if (uz_copy(z, z->off, cnt))
                return -1;
            if (z->bitr == 0x80)
                return -1;
            state = (unsigned char)(uz_asl(z) ? 2 : 0);
        } else {
            int msb = uz_elias(z, 1, 0, 0);
            int xe;
            unsigned raw, offhi, offlo, cnt;

            if (msb < 0)
                return -1;
            if (msb == 0)
                return (long)z->dpos;
            msb = (msb - 1) & 0xFF;
            offhi = (unsigned)(msb >> 1);
            {
                int b = uz_byte(z);

                if (b < 0)
                    return -1;
                raw = (unsigned)b;
            }
            offlo = (unsigned)(((msb & 1) << 7) | (raw >> 1));
            z->off = ((offhi << 8) | offlo) + 1;
            if (z->off > z->dpos || z->off > UZ_WINDOW)
                return -1;
            xe = uz_elias(z, 1, 1, (unsigned char)(raw & 1));
            if (xe < 0)
                return -1;
            cnt = (unsigned char)(xe + 1);
            if (!cnt)
                cnt = 256;
            if (uz_copy(z, z->off, cnt))
                return -1;
            if (z->bitr == 0x80)
                return -1;
            state = (unsigned char)(uz_asl(z) ? 2 : 0);
        }
    }
}

#endif /* UNZX02_CORE_H */
