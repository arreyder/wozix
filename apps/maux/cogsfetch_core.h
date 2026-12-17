/* cogsfetch_core.h -- pure framing for /bin/cogsfetch (A2-1390 Phase C).
 *
 * No maux SDK and no hardware access: the HTTP ($20) request build, the
 * JSON_GET ($32) request build and the DATA ($91) / HTTP_DONE ($95) /
 * ERROR ($93) / JSON_GET-reply ($B2) payload parsing compile unchanged
 * under mos-maux-clang and a host gcc, so cogsfetch_host_test.c can drive
 * the whole wire contract through the cogs_aq state machine with scripted
 * frames. Layouts are docs/hardware/a2cogs/techref.md ("HTTP", "JSON_GET",
 * "Event Reference"); async event semantics are sdk/maux/include/cogs.h.
 */
#ifndef COGSFETCH_CORE_H
#define COGSFETCH_CORE_H

/* Host-to-card opcodes and the reply of JSON_GET (op | 0x80). */
#define COGSFETCH_OP_HTTP      0x20
#define COGSFETCH_OP_JSON_GET  0x32
#define COGSFETCH_REPLY_JSON   0xB2

/* HTTP flags (techref "HTTP flags"). */
#define COGSFETCH_HTTP_STREAM    0x01
#define COGSFETCH_HTTP_HDRS      0x02
#define COGSFETCH_HTTP_RETAIN    0x04
#define COGSFETCH_HTTP_KEEPALIVE 0x08
#define COGSFETCH_HTTP_DISCARD   0x10

#define COGSFETCH_SOCK 0

/* cogsfetch fetches over TLS only: the card terminates HTTPS, and a plain
 * http:// URL belongs to /bin/httpget on the W5100 instead. */
static inline int cogsfetch_url_ok(const char *url)
{
    unsigned i;

    if (!url)
        return 0;
    for (i = 0; i < 8; i++)
        if (url[i] != "https://"[i])
            return 0;
    return url[8] != '\0' && url[8] != '/' && url[8] != ' ';
}

/* Build an HTTP payload: sock, flags, method_len "GET", url_len, url,
 * hdrs_len LE16 = 0, body_len LE16 = 0. Returns the payload length, or -1
 * when the URL is empty, over one length byte, or the buffer is too small.
 * The URL is handed to the card absolute, exactly as the user typed it. */
static inline int cogsfetch_http_build(const char *url, unsigned char flags,
                                       unsigned char *buf, unsigned cap)
{
    unsigned ulen = 0, need, i;

    if (!url)
        return -1;
    while (url[ulen])
        ulen++;
    if (ulen == 0 || ulen > 255)
        return -1;
    need = 2 + 1 + 3 + 1 + ulen + 2 + 2;
    if (cap < need)
        return -1;
    buf[0] = COGSFETCH_SOCK;
    buf[1] = flags;
    buf[2] = 3;
    buf[3] = 'G';
    buf[4] = 'E';
    buf[5] = 'T';
    buf[6] = (unsigned char)ulen;
    for (i = 0; i < ulen; i++)
        buf[7 + i] = (unsigned char)url[i];
    buf[7 + ulen] = 0;
    buf[8 + ulen] = 0;
    buf[9 + ulen] = 0;
    buf[10 + ulen] = 0;
    return (int)need;
}

/* Build a JSON_GET payload: sock, path_len, path bytes (dot/bracket
 * expression; an empty path returns the whole retained root value).
 * Returns the payload length, or -1. */
static inline int cogsfetch_jsonget_build(const char *path,
                                          unsigned char *buf, unsigned cap)
{
    unsigned plen = 0, i;

    if (!path)
        return -1;
    while (path[plen])
        plen++;
    if (plen > 255 || cap < 2 + plen)
        return -1;
    buf[0] = COGSFETCH_SOCK;
    buf[1] = (unsigned char)plen;
    for (i = 0; i < plen; i++)
        buf[2 + i] = (unsigned char)path[i];
    return (int)(2 + plen);
}

/* DATA ($91) payload: sock, then the body bytes. Fills body and len with the
 * bytes after the socket byte. 0, or -1 when short or for another socket. */
static inline int cogsfetch_data_parse(const unsigned char *p, unsigned n,
                                       unsigned char *sock,
                                       const unsigned char **body,
                                       unsigned *len)
{
    if (n < 1)
        return -1;
    if (sock)
        *sock = p[0];
    if (p[0] != COGSFETCH_SOCK)
        return -1;
    if (body)
        *body = p + 1;
    if (len)
        *len = n - 1;
    return 0;
}

/* HTTP_DONE ($95) payload: sock, http_status LE16, total_len LE32. */
static inline int cogsfetch_httpdone_parse(const unsigned char *p, unsigned n,
                                           unsigned char *sock,
                                           unsigned *status,
                                           unsigned long *total)
{
    if (n < 7)
        return -1;
    if (sock)
        *sock = p[0];
    if (status)
        *status = (unsigned)p[1] | ((unsigned)p[2] << 8);
    if (total)
        *total = (unsigned long)p[3] | ((unsigned long)p[4] << 8) |
                 ((unsigned long)p[5] << 16) | ((unsigned long)p[6] << 24);
    return 0;
}

/* ERROR ($93) payload: sock, code, msg_len, msg. */
static inline int cogsfetch_error_parse(const unsigned char *p, unsigned n,
                                        unsigned char *sock,
                                        unsigned char *code)
{
    if (n < 2)
        return -1;
    if (sock)
        *sock = p[0];
    if (code)
        *code = p[1];
    return 0;
}

/* One JSON_GET reply chunk ($B2): result, value_len LE16, value bytes.
 * result 0 = ok, 13 NO_RETAINED, 14 JSON_NOPATH (Appendix A). */
static inline int cogsfetch_json_chunk(const unsigned char *p, unsigned n,
                                       int *result, unsigned *value_len,
                                       const unsigned char **chunk,
                                       unsigned *clen)
{
    if (n < 3)
        return -1;
    if (result)
        *result = p[0];
    if (value_len)
        *value_len = (unsigned)p[1] | ((unsigned)p[2] << 8);
    if (chunk)
        *chunk = p + 3;
    if (clen)
        *clen = n - 3;
    return 0;
}

/* Accumulator state for one JSON_GET value, across its $B2 chunks.
 * value_len repeats in every chunk; the value is complete when the bytes
 * copied reach it (a found value always produces at least one chunk). */
struct cogsfetch_json_acc {
    unsigned value_len;         /* total decoded bytes, once known */
    unsigned have;              /* bytes accepted so far */
    int result;                 /* card result byte, -1 until first chunk */
    int bad;                    /* a chunk contradicted the first */
};

static inline void cogsfetch_json_acc_init(struct cogsfetch_json_acc *a)
{
    a->value_len = 0;
    a->have = 0;
    a->result = -1;
    a->bad = 0;
}

/* Feed one chunk's bytes. 0 = accepted, -1 = malformed/inconsistent. */
static inline int cogsfetch_json_acc_feed(struct cogsfetch_json_acc *a,
                                          int result, unsigned value_len,
                                          unsigned clen)
{
    if (a->result < 0) {
        a->result = result;
        a->value_len = value_len;
    }
    if (result != a->result || value_len != a->value_len)
        a->bad = 1;
    if (a->bad)
        return -1;
    if (a->have + clen > a->value_len)
        return -1;
    a->have += clen;
    return 0;
}

static inline int cogsfetch_json_acc_done(const struct cogsfetch_json_acc *a)
{
    return !a->bad && a->result == 0 && a->have >= a->value_len;
}

#endif /* COGSFETCH_CORE_H */
