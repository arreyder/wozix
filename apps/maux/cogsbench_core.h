/* cogsbench_core.h -- pure, host-testable core for the A2CoGS throughput
 * benchmark (A2-1362).
 *
 * No SDK calls and no port access: cogsbench.c includes this for the guest
 * build and apps/maux/cogsbench_host_test.c drives exactly the same code on
 * the host.  It holds:
 *   - the CoGS frame header encode/decode (techref Chapter 3),
 *   - the command/reply opcodes the benchmark uses (techref Chapter 4),
 *   - the tick -> millisecond and byte/tick -> KB/s math, with the
 *     16-bit/32-bit overflow guards and the zero-tick division guard,
 *   - a min/avg/max aggregator for the latency commands,
 *   - a small decimal formatter and KEY=VALUE emitter, and
 *   - the non-interactive command-line parser.
 *
 * The wire contract is the CoGS Technical Reference:
 *   docs/hardware/a2cogs/techref.md (lab root; firmware 1.53).
 */
#ifndef COGSBENCH_CORE_H
#define COGSBENCH_CORE_H

#include <string.h>

/* ---- opcodes (techref Chapter 4) --------------------------------------- */
#define CB_OP_PING      0x00
#define CB_OP_STATUS    0x01
#define CB_OP_TCP_PING  0x0C
#define CB_OP_CONNECT   0x10
#define CB_OP_SEND      0x11
#define CB_OP_CLOSE     0x12
#define CB_OP_HTTP      0x20
#define CB_OP_HASH      0x30
#define CB_OP_RANDOM    0x31

#define CB_EV_CONNECTED 0x90
#define CB_EV_DATA      0x91
#define CB_EV_CLOSED    0x92
#define CB_EV_ERROR     0x93
#define CB_EV_HTTP_DONE 0x95
#define CB_EV_SEND_ACK  0x9A

#define CB_REPLY(op)    ((unsigned char)((op) | 0x80))

/* host-to-card payload limit (techref Chapter 3) */
#define CB_MAX_PAYLOAD  2048
#define CB_FRAME_HDR    3

/* HTTP flags (techref HTTP table) */
#define CB_HTTP_STREAM  0x01
#define CB_HTTP_DISCARD 0x10

/* CONNECT flags */
#define CB_CONNECT_TLS  0x01

/* ---- command-line parser ----------------------------------------------- */

enum {
    CB_CMD_NONE = 0,
    CB_CMD_PING,
    CB_CMD_FIFO,
    CB_CMD_TCPPING,
    CB_CMD_STREAM,
    CB_CMD_ALL
};

#define CB_DEF_PING_N    4UL
#define CB_DEF_FIFO_N    1UL
#define CB_DEF_FIFO_B    256UL
#define CB_DEF_TCP_N     1UL
#define CB_DEF_STREAM_B  65536UL
#define CB_MAX_N         100000UL
#define CB_MAX_BYTES     (0x00FFFFFFUL)   /* 16 MiB: keeps bytes*60 in 32 bits */
#define CB_MAX_TICKS     (0x000FFFFFUL)   /* ~4.8 h at 60 Hz: keeps ticks*1024 in 32 bits */

struct cb_args {
    int cmd;
    const char *host;
    unsigned port;          /* 1..65535, 0 when not given */
    unsigned long count;    /* -n */
    unsigned long bytes;    /* -b */
    int recv;               /* -r */
    int ok;                 /* 0 when the command line is valid */
    const char *err;        /* human-readable reason when !ok */
};

/* Parse a non-negative decimal. Returns 1 and stores *out, or 0. */
static inline int cb_dec(const char *s, unsigned long *out)
{
    unsigned long v = 0;
    if (!s || !*s)
        return 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        if (v > (0xFFFFFFFFUL - 9UL) / 10UL)    /* reject a value that would wrap */
            return 0;
        v = v * 10UL + (unsigned long)(*s - '0');
    }
    *out = v;
    return 1;
}

/* Parse the arguments after the program name. argv[0] is the subcommand.
 * Returns the same struct by value in *a. Unknown commands, missing
 * operands, out-of-range flags and trailing junk all fail closed. */
static inline void cb_parse(int argc, char **argv, struct cb_args *a)
{
    int i = 1;
    a->cmd = CB_CMD_NONE;
    a->host = 0;
    a->port = 0;
    a->count = 0;
    a->bytes = 0;
    a->recv = 0;
    a->ok = 0;
    a->err = 0;
    if (argc < 1 || !argv || !argv[0]) {
        a->err = "missing command";
        return;
    }
    if (!strcmp(argv[0], "ping"))
        a->cmd = CB_CMD_PING;
    else if (!strcmp(argv[0], "fifo"))
        a->cmd = CB_CMD_FIFO;
    else if (!strcmp(argv[0], "tcpping"))
        a->cmd = CB_CMD_TCPPING;
    else if (!strcmp(argv[0], "stream"))
        a->cmd = CB_CMD_STREAM;
    else if (!strcmp(argv[0], "all"))
        a->cmd = CB_CMD_ALL;
    else {
        a->err = "unknown command";
        return;
    }

    /* the two network commands take <host> <port> first */
    if (a->cmd == CB_CMD_TCPPING || a->cmd == CB_CMD_STREAM || a->cmd == CB_CMD_ALL) {
        unsigned long p;
        if (i + 1 >= argc) {
            a->err = "host and port required";
            return;
        }
        a->host = argv[i++];
        if (!cb_dec(argv[i++], &p) || p < 1 || p > 65535) {
            a->err = "port must be 1..65535";
            return;
        }
        a->port = (unsigned)p;
        if (!*a->host) {
            a->err = "empty host";
            return;
        }
    }

    for (; i < argc; i++) {
        const char *s = argv[i];
        if (!strcmp(s, "-n")) {
            if (++i >= argc || !cb_dec(argv[i], &a->count) ||
                a->count < 1 || a->count > CB_MAX_N) {
                a->err = "-n needs 1..100000";
                return;
            }
        } else if (!strcmp(s, "-b")) {
            if (++i >= argc || !cb_dec(argv[i], &a->bytes) ||
                a->bytes < 1 || a->bytes > CB_MAX_BYTES) {
                a->err = "-b needs 1..16777215";
                return;
            }
        } else if (!strcmp(s, "-r")) {
            a->recv = 1;
        } else {
            a->err = "unexpected argument";
            return;
        }
    }

    if (a->cmd == CB_CMD_PING) {
        if (!a->count)
            a->count = CB_DEF_PING_N;
    } else if (a->cmd == CB_CMD_FIFO) {
        if (!a->count)
            a->count = CB_DEF_FIFO_N;
        if (!a->bytes)
            a->bytes = CB_DEF_FIFO_B;
    } else if (a->cmd == CB_CMD_TCPPING) {
        if (!a->count)
            a->count = CB_DEF_TCP_N;
        if (a->bytes)
            a->err = "-b is not valid for tcpping";
        if (a->recv)
            a->err = "-r is not valid for tcpping";
    } else if (a->cmd == CB_CMD_STREAM) {
        if (!a->bytes)
            a->bytes = CB_DEF_STREAM_B;
        if (a->count)
            a->err = "-n is not valid for stream";
    } else if (a->cmd == CB_CMD_ALL) {
        if (a->count || a->bytes || a->recv)
            a->err = "all takes only <host> <port>";
    }
    if (a->err)
        return;
    a->ok = 1;
}

/* ---- frame header (techref Chapter 3) ---------------------------------- */

/* Write [OP][LEN_LO][LEN_HI]; returns the 3 header bytes written. */
static inline unsigned cb_frame_header(unsigned char *out, unsigned char op, unsigned len)
{
    out[0] = op;
    out[1] = (unsigned char)(len & 0xFFu);
    out[2] = (unsigned char)((len >> 8) & 0xFFu);
    return CB_FRAME_HDR;
}

/* Parse a 3-byte header. Returns 1 always (the bytes are the frame). */
static inline int cb_frame_parse(const unsigned char *h, unsigned char *op, unsigned *len)
{
    if (op)
        *op = h[0];
    if (len)
        *len = (unsigned)(h[1] | ((unsigned)h[2] << 8));
    return 1;
}

/* ---- TCP_PING reply (techref Chapter 4) -------------------------------- */
struct cb_tcpping {
    unsigned char result;   /* 0 ok, 1 NOT_JOINED, 2 DNS_FAIL, 3 TIMEOUT, 4 REFUSED */
    unsigned rtt_ms;
    unsigned char ip[4];
};

/* Returns 1 and fills *t when the reply is at least 7 bytes. */
static inline int cb_tcpping_decode(const unsigned char *p, unsigned len, struct cb_tcpping *t)
{
    if (len < 7)
        return 0;
    t->result = p[0];
    t->rtt_ms = (unsigned)(p[1] | ((unsigned)p[2] << 8));
    t->ip[0] = p[3];
    t->ip[1] = p[4];
    t->ip[2] = p[5];
    t->ip[3] = p[6];
    return 1;
}

/* ---- min/avg/max aggregation ------------------------------------------- */
struct cb_stats {
    unsigned long n;
    unsigned long min;
    unsigned long max;
    unsigned long sum;
};

static inline void cb_stats_init(struct cb_stats *s)
{
    s->n = 0;
    s->min = 0;
    s->max = 0;
    s->sum = 0;
}

static inline void cb_stats_add(struct cb_stats *s, unsigned long v)
{
    if (s->n == 0 || v < s->min)
        s->min = v;
    if (s->n == 0 || v > s->max)
        s->max = v;
    s->sum += v;
    s->n++;
}

static inline unsigned long cb_stats_avg(const struct cb_stats *s)
{
    return s->n ? s->sum / s->n : 0;
}

/* ---- throughput math ---------------------------------------------------- */

/* 60 Hz kernel ticks -> whole milliseconds. */
static inline unsigned long cb_ticks_to_ms(unsigned long ticks)
{
    return ticks * 1000UL / 60UL;
}

/* Bytes moved over `ticks` 60 Hz ticks, in whole KiB/s.
 *
 * Guards, in order:
 *   - ticks == 0: no divide by zero, and no meaningful rate, so 0;
 *   - bytes/ticks are clamped so bytes*60 and ticks*1024 stay inside a
 *     32-bit unsigned long on the 65C02 (and the host), never wrapping.
 * The clamps only bite far beyond any bounded bench run. */
static inline unsigned long cb_kbps(unsigned long bytes, unsigned long ticks)
{
    if (ticks == 0)
        return 0;
    if (bytes > CB_MAX_BYTES)
        bytes = CB_MAX_BYTES;
    if (ticks > CB_MAX_TICKS)
        ticks = CB_MAX_TICKS;
    return (bytes * 60UL) / (ticks * 1024UL);
}

/* ---- decimal formatting and KEY=VALUE output --------------------------- */

/* Render v as decimal into buf (always NUL-terminated when cap > 0).
 * Returns the number of digits written, or 0 when cap == 0. */
static inline unsigned cb_utoa(unsigned long v, char *buf, unsigned cap)
{
    char tmp[12];
    unsigned n = 0, keep, i;
    if (!cap)
        return 0;
    do {
        tmp[n++] = (char)('0' + (unsigned)(v % 10UL));
        v /= 10UL;
    } while (v && n < sizeof tmp);
    keep = n;
    if (keep >= cap)
        keep = cap - 1;         /* keep the most-significant digits */
    for (i = 0; i < keep; i++)
        buf[i] = tmp[n - 1 - i];
    buf[keep] = '\0';
    return keep;
}

/* Append `key=<val>\n` to buf at *off. Returns 1 when it fit whole, else 0
 * (and leaves *off unchanged). Used for the machine-parseable summary. */
static inline int cb_kv(char *buf, unsigned cap, unsigned *off,
                        const char *key, unsigned long val)
{
    char num[12];
    unsigned n = cb_utoa(val, num, sizeof num);
    unsigned k = 0, o = *off, i;
    while (key[k])
        k++;
    if (o + k + 1 + n + 1 + 1 > cap)   /* content, newline and NUL */
        return 0;
    for (i = 0; i < k; i++)
        buf[o++] = key[i];
    buf[o++] = '=';
    for (i = 0; i < n; i++)
        buf[o++] = num[i];
    buf[o++] = '\n';
    buf[o] = '\0';
    *off = o;
    return 1;
}

/* Same, but for a fixed string value (no NUL/overflow surprises). */
static inline int cb_kvs(char *buf, unsigned cap, unsigned *off,
                         const char *key, const char *val)
{
    unsigned k = 0, v = 0, o = *off, i;
    while (key[k])
        k++;
    while (val[v])
        v++;
    if (o + k + 1 + v + 1 + 1 > cap)   /* content, newline and NUL */
        return 0;
    for (i = 0; i < k; i++)
        buf[o++] = key[i];
    buf[o++] = '=';
    for (i = 0; i < v; i++)
        buf[o++] = val[i];
    buf[o++] = '\n';
    buf[o] = '\0';
    *off = o;
    return 1;
}

#endif /* COGSBENCH_CORE_H */
