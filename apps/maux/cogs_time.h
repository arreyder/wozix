/* cogs_time.h -- pure parsing for the A2CoGS TIME ($05) / LOCALTIME ($0F)
 * clock replies, shared by the 6502 `timesync` backend and its host test.
 *
 * The card speaks frames of [opcode:1][len_lo:1][len_hi:1][payload:len]
 * over two FIFOs. TIME replies $85 with four little-endian Unix (1970)
 * seconds and is zero until the card has synchronised with NTP. LOCALTIME
 * replies $8F with valid:1, auto:1 and a four-byte little-endian count of
 * seconds since 1904-01-01 in the card's *local* time: UTC + the timezone
 * offset stored in the prefs blob + 2 082 844 800. PREFS_GET ($06) replies
 * $86 with a result byte then the 32-byte blob; the signed timezone offset
 * in minutes is at blob bytes 2..3 (reply payload bytes 3..4).
 *
 * Pure C99: no stdio, no float, safe for both mos-maux-clang and host gcc.
 */
#ifndef MAUX_COGS_TIME_H
#define MAUX_COGS_TIME_H

#define COGS_OP_TIME          0x05
#define COGS_REPLY_TIME       0x85
#define COGS_OP_LOCALTIME     0x0F
#define COGS_REPLY_LOCALTIME  0x8F
#define COGS_OP_PREFS         0x06
#define COGS_REPLY_PREFS      0x86
#define COGS_EVENT_ERROR      0x93

/* 1904-01-01 in Unix seconds, and a sane upper bound (2100-01-01). */
#define COGS_EPOCH_1904       2082844800UL
#define COGS_UNIX_MAX         4102444800UL
#define COGS_PAYLOAD_MAX      2048u

static inline unsigned long cogs_le32(const unsigned char *p)
{
    return ((unsigned long)p[0]) | ((unsigned long)p[1] << 8) |
           ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

/* Parse the frame starting at *pos: [op][len_lo][len_hi][payload].
 * Return 0 and fill op/plen/poff, advancing *pos past the whole frame.
 * Return 1 when fewer than 3 + LEN bytes remain (truncated; read more).
 * Return -1 when the LEN is impossible (> 2048), a malformed header. */
static inline int cogs_frame_at(const unsigned char *buf, unsigned n, unsigned *pos,
                                unsigned char *op, unsigned *plen, unsigned *poff)
{
    unsigned p = *pos, len;

    if (p > n || n - p < 3u)
        return 1;
    len = (unsigned)buf[p + 1] | ((unsigned)buf[p + 2] << 8);
    if (len > COGS_PAYLOAD_MAX)
        return -1;
    if (n - p < 3u + len)
        return 1;
    *op = buf[p];
    *plen = len;
    *poff = p + 3u;
    *pos = p + 3u + len;
    return 0;
}

/* TIME ($85): four LE Unix seconds, nonzero and within the sane window. */
static inline int cogs_time_payload(const unsigned char *p, unsigned n, unsigned long *out)
{
    unsigned long u;

    if (n < 4u)
        return -1;
    u = cogs_le32(p);
    if (u == 0 || u > COGS_UNIX_MAX)
        return -1;
    *out = u;
    return 0;
}

/* PREFS_GET ($86): result byte (0 = ok) then the blob. The timezone offset
 * is the signed LE minutes at reply payload/3..4 (blob 2..3). 0/-1. */
static inline int cogs_prefs_tz(const unsigned char *p, unsigned n, int *tz_minutes)
{
    int v;

    if (n < 5u || p[0] != 0)
        return -1;
    v = (int)p[3] | ((int)p[4] << 8);
    if (v & 0x8000)
        v -= 0x10000;
    if (v < -16 * 60 || v > 16 * 60)
        return -1;                     /* garbled offset: reject, do not set */
    *tz_minutes = v;
    return 0;
}

/* LOCALTIME ($8F): valid:1, auto:1, secs1904:4 (local). Convert to UTC. */
static inline int cogs_localtime_payload(const unsigned char *p, unsigned n,
                                         int tz_minutes, unsigned long *out)
{
    unsigned long secs, base, u;
    long off;

    if (n < 6u || p[0] == 0)
        return -1;                     /* no wall clock yet: do not write */
    secs = cogs_le32(p + 2);
    if (secs < COGS_EPOCH_1904)
        return -1;
    base = secs - COGS_EPOCH_1904;
    off = (long)tz_minutes * 60L;      /* UTC = local - offset */
    if (off >= 0) {
        if (base < (unsigned long)off)
            return -1;
        u = base - (unsigned long)off;
    } else {
        u = base + (unsigned long)(-off);
    }
    if (u > COGS_UNIX_MAX)
        return -1;
    *out = u;
    return 0;
}

/* Pick the clock from whatever the card returned: TIME when it is a valid
 * NTP-synced value, else LOCALTIME with the prefs timezone offset. Either
 * payload (or both) may be absent (NULL), which is the clean no-clock case
 * a boot without the card or before NTP sync must survive. Returns 0 and
 * sets *out on success, -1 when no source has a usable wall clock. */
static inline int cogs_choose_time(const unsigned char *time_p, unsigned time_n,
                                   const unsigned char *local_p, unsigned local_n,
                                   int tz_minutes, unsigned long *out)
{
    if (time_p && cogs_time_payload(time_p, time_n, out) == 0)
        return 0;
    if (local_p && cogs_localtime_payload(local_p, local_n, tz_minutes, out) == 0)
        return 0;
    return -1;
}

#endif /* MAUX_COGS_TIME_H */
