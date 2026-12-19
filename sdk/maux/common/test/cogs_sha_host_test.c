/* HOST frame-fixture oracle for A2-1832 (GitHub #14): sha256sum's CoGS
 * HASH ($30) offer, its software fallback and WOZIX_OFFLOAD_TRACE.
 *
 * Links the shipped sdk/maux/common/cogs_sha.c + cogs_async.c + offload.c
 * against a scripted fake card (whole frames up to the card's 2,048-byte
 * payload limit, so the wire bytes are checked exactly) and a stub
 * cogs_open_default() that can report a card, no card (ENODEV) or a busy
 * lease (EBUSY). The fake card hashes what it receives with the reference
 * SHA-256 below, which is itself pinned to hashlib digests, and the
 * software arm of sha256sum_fd is the same reference -- so every digest the
 * driver returns is checked against hashlib, whichever engine produced it.
 *
 * Covers: 0 B, 1 KiB, 1,037 / 1,038 B (the old service cap), 2,045 B (the
 * card's one-shot limit), 2,046 B and 46 KiB (software by protocol, no card
 * I/O), WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0, absent/busy/ERROR fallbacks,
 * the cogs_aq_submit 3-byte staging overrun fix, and the trace lines.
 *
 *   gcc -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror \
 *       -I sdk/maux/include cogs_sha.c cogs_async.c offload.c \
 *       test/cogs_sha_host_test.c
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cogs.h>
#include <cogs_port.h>
#include <cogs_sha.h>

int _errno;

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* ---- reference SHA-256 (FIPS 180-4), host only ------------------------- */

struct ref { uint32_t h[8]; uint8_t blk[64]; unsigned n; uint64_t bits; };

static const uint32_t K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
};

#define ROR(x, k) (((x) >> (k)) | ((x) << (32 - (k))))

static void ref_block(struct ref *r)
{
    uint32_t w[64], a, b, c, d, e, f, g, h, t1, t2;
    int i;

    for (i = 0; i < 16; ++i)
        w[i] = (uint32_t)r->blk[4 * i] << 24 | (uint32_t)r->blk[4 * i + 1] << 16 |
               (uint32_t)r->blk[4 * i + 2] << 8 | r->blk[4 * i + 3];
    for (; i < 64; ++i)
        w[i] = (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10)) + w[i - 7] +
               (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 16];
    a = r->h[0]; b = r->h[1]; c = r->h[2]; d = r->h[3];
    e = r->h[4]; f = r->h[5]; g = r->h[6]; h = r->h[7];
    for (i = 0; i < 64; ++i) {
        t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    r->h[0] += a; r->h[1] += b; r->h[2] += c; r->h[3] += d;
    r->h[4] += e; r->h[5] += f; r->h[6] += g; r->h[7] += h;
}

static void ref_init(struct ref *r)
{
    static const uint32_t iv[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                    0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(r->h, iv, sizeof iv);
    r->n = 0;
    r->bits = 0;
}

static void ref_update(struct ref *r, const uint8_t *p, size_t len)
{
    r->bits += (uint64_t)len * 8;
    while (len--) {
        r->blk[r->n++] = *p++;
        if (r->n == 64) {
            ref_block(r);
            r->n = 0;
        }
    }
}

static void ref_sum(struct ref *r, uint8_t *md)
{
    uint64_t bits = r->bits;
    uint8_t pad = 0x80, z = 0, lb[8];
    int i;

    ref_update(r, &pad, 1);
    while (r->n != 56)
        ref_update(r, &z, 1);
    for (i = 0; i < 8; ++i)
        lb[i] = (uint8_t)(bits >> (56 - 8 * i));
    ref_update(r, lb, 8);
    for (i = 0; i < 32; ++i)
        md[i] = (uint8_t)(r->h[i / 4] >> (24 - 8 * (i % 4)));
}

static void hexify(const uint8_t *md, char *out)
{
    static const char d[] = "0123456789abcdef";
    int i;

    for (i = 0; i < 32; ++i) {
        out[2 * i] = d[md[i] >> 4];
        out[2 * i + 1] = d[md[i] & 15];
    }
    out[64] = '\0';
}

/* ---- the fake card ------------------------------------------------------ */

static struct {
    int lease;
    unsigned acq, rel, sends, opens;
    int reply_mode;                 /* 0 digest, 1 ERROR, 2 short $B0 */
    unsigned char last[3 + COGS_TX_PAYLOAD_MAX];
    unsigned last_len;
    int pending;
    unsigned char md[32];
    unsigned long clock;
} card;

static int fx_acquire(void *ctx) { (void)ctx; card.lease = 1; ++card.acq; return 0; }
static void fx_release(void *ctx) { (void)ctx; card.lease = 0; ++card.rel; }

static int fx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct ref r;
    unsigned dlen;

    (void)ctx;
    ++card.sends;
    if (len > sizeof card.last) {
        errno = EINVAL;
        return -1;
    }
    memcpy(card.last, frame, len);
    card.last_len = len;
    /* The card's own parse: op $30, LEN16 == algo + data_len16 + data. */
    dlen = (unsigned)frame[4] | (unsigned)frame[5] << 8;
    if (frame[0] == COGS_HASH_OP && frame[3] == 0 && len == 6 + dlen &&
        ((unsigned)frame[1] | (unsigned)frame[2] << 8) == 3 + dlen) {
        ref_init(&r);
        ref_update(&r, frame + 6, dlen);
        ref_sum(&r, card.md);
        card.pending = 1;
    } else {
        card.pending = 2;           /* BAD_FRAME */
    }
    return 0;
}

static int fx_recv(void *ctx, unsigned char *payload, unsigned cap,
                   unsigned *len, unsigned char *op)
{
    (void)ctx;
    (void)cap;
    if (!card.pending)
        return 0;
    if (card.pending == 2 || card.reply_mode == 1) {
        *op = COGS_AQ_ERROR;
        payload[0] = 0xFF;
        payload[1] = 10;
        *len = 2;
    } else {
        *op = COGS_HASH_REPLY;
        memcpy(payload, card.md, 32);
        *len = card.reply_mode == 2 ? 16 : 32;
    }
    card.pending = 0;
    return 1;
}

static unsigned long fx_now(void *ctx) { (void)ctx; return card.clock; }

static const struct cogs_aq_xport XPORT = {
    fx_acquire, fx_release, fx_send, fx_recv, fx_now
};

/* 0 = a card answers, else the errno cogs_open_default reports. */
static int open_mode;

int cogs_open_default(struct cogs_aq *aq, struct cogs_port *port,
                      unsigned char slot_hint)
{
    (void)port;
    (void)slot_hint;
    ++card.opens;
    if (open_mode) {
        errno = open_mode;
        return -1;
    }
    memset(aq, 0, sizeof *aq);
    return cogs_aq_open(aq, &XPORT, NULL);
}

/* ---- sha256sum_fd, as ports/sbase/patches/0010 writes it ----------------
 * The input is a deterministic pattern served in read() sized pieces; the
 * buffer, the probe byte, the offer and the streaming fallback are the
 * patch's, with the sbase software engine replaced by the reference. */

static unsigned char frame_buf[COGS_HASH_HDR + COGS_HASH_MAX + 1];
#define SHA_DATA (frame_buf + COGS_HASH_HDR)
#define SHA_CAP  (COGS_HASH_MAX + 1u)

static size_t src_len, src_pos;

static unsigned char pat(size_t i) { return (unsigned char)(i * 7 + 3); }

static size_t src_read(unsigned char *p, size_t want)
{
    size_t n = src_len - src_pos, i;

    if (n > want)
        n = want;
    if (n > 700)                    /* short reads, like a pipe or the VFS */
        n = 700;
    for (i = 0; i < n; ++i)
        p[i] = pat(src_pos + i);
    src_pos += n;
    return n;
}

static int driver(size_t len, uint8_t *md, const char **why)
{
    size_t got = 0, n;
    struct ref r;

    src_len = len;
    src_pos = 0;
    while (got < SHA_CAP && (n = src_read(SHA_DATA + got, SHA_CAP - got)) > 0)
        got += n;
    if (cogs_sha256_offer(frame_buf, (unsigned)got, got > COGS_HASH_MAX, md,
                          why, NULL) == 0)
        return 0;                   /* card */
    ref_init(&r);
    ref_update(&r, SHA_DATA, got);
    if (got > COGS_HASH_MAX)
        while ((n = src_read(SHA_DATA, SHA_CAP)) > 0)
            ref_update(&r, SHA_DATA, n);
    ref_sum(&r, md);
    return 1;                       /* software */
}

static void reset_card(void)
{
    memset(&card, 0, sizeof card);
    open_mode = 0;
    unsetenv("WOZIX_NO_OFFLOAD");
    unsetenv("WOZIX_OFFLOAD");
    unsetenv("WOZIX_OFFLOAD_TRACE");
}

struct vec { size_t len; const char *hex; };

static const struct vec V[] = {
    { 0,     "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855" },
    { 1024,  "e9183d9a79aad8a047b8e67981210d50b01fc75b1edba5bc32ba3d3ec4d5056d" },
    { 1037,  "d5ff5d3622788f9e84bad63a4a17f68759ee3c264b4f740989785e1d7bcc71ba" },
    { 1038,  "3dd0cde89f9c8e498b9a76883ff746f80a01afab8c19f668fbe46e396b2c86fc" },
    { 2045,  "9e8fe84031fb46f56b7f6684426d86e2f21f65283e29eb4188c30ef662f17a25" },
    { 2046,  "520fa4b7759348f12d17de4164b0f6ea4acace47d5bdf1f781f5c86460022e01" },
    { 47104, "2dd7cd4aed506cf8d3b2282d740515d3f4946e652b5ec538b53fbb45c936ac71" },
};

static void test_vectors(void)
{
    unsigned i, k;
    char what[160], hex[65];
    uint8_t md[32];
    const char *why;

    for (i = 0; i < sizeof V / sizeof V[0]; ++i) {
        int card_ok = V[i].len <= COGS_HASH_MAX, sw;

        reset_card();
        sw = driver(V[i].len, md, &why);
        hexify(md, hex);
        snprintf(what, sizeof what, "vector %zu B: digest matches hashlib", V[i].len);
        check(strcmp(hex, V[i].hex) == 0, what);
        if (card_ok) {
            int frame_ok = card.last_len == 6 + V[i].len &&
                card.last[0] == 0x30 &&
                card.last[1] == (unsigned char)(3 + V[i].len) &&
                card.last[2] == (unsigned char)((3 + V[i].len) >> 8) &&
                card.last[3] == 0 &&
                card.last[4] == (unsigned char)V[i].len &&
                card.last[5] == (unsigned char)(V[i].len >> 8);
            for (k = 0; frame_ok && k < V[i].len; ++k)
                frame_ok = card.last[6 + k] == pat(k);
            snprintf(what, sizeof what,
                     "vector %zu B: backend=cogs, one exact HASH $30 frame", V[i].len);
            check(sw == 0 && why == NULL && card.sends == 1 && frame_ok, what);
            snprintf(what, sizeof what, "vector %zu B: lease released", V[i].len);
            check(card.acq == 1 && card.rel == 1 && card.lease == 0, what);
        } else {
            snprintf(what, sizeof what,
                     "vector %zu B: backend=sw reason=too_large, no card I/O", V[i].len);
            check(sw == 1 && why && strcmp(why, "too_large") == 0 &&
                  card.opens == 0 && card.sends == 0, what);
        }
    }
}

static void test_fallbacks(void)
{
    static const struct { const char *env, *val; } off[2] = {
        { "WOZIX_NO_OFFLOAD", "1" }, { "WOZIX_OFFLOAD", "0" },
    };
    static const struct { int mode; const char *why; } open_fail[2] = {
        { ENODEV, "no_card" }, { EBUSY, "busy" },
    };
    static const struct { int mode; const char *what; } bad[2] = {
        { 1, "ERROR $93" }, { 2, "short $B0" },
    };
    uint8_t md[32];
    char hex[65], what[128];
    const char *why;
    unsigned i;

    for (i = 0; i < 2; ++i) {
        reset_card();
        setenv(off[i].env, off[i].val, 1);
        check(driver(1024, md, &why) == 1, "1 KiB with offload off takes software");
        hexify(md, hex);
        snprintf(what, sizeof what,
                 "%s=%s: reason=offload_disabled, no card I/O, digest ok",
                 off[i].env, off[i].val);
        check(why && strcmp(why, "offload_disabled") == 0 && card.opens == 0 &&
              card.sends == 0 && strcmp(hex, V[1].hex) == 0, what);
    }
    for (i = 0; i < 2; ++i) {
        reset_card();
        open_mode = open_fail[i].mode;
        check(driver(1024, md, &why) == 1, "an unopened card takes software");
        hexify(md, hex);
        snprintf(what, sizeof what, "open errno %d: reason=%s, digest ok",
                 open_fail[i].mode, open_fail[i].why);
        check(why && strcmp(why, open_fail[i].why) == 0 && card.sends == 0 &&
              strcmp(hex, V[1].hex) == 0, what);
    }
    for (i = 0; i < 2; ++i) {
        reset_card();
        card.reply_mode = bad[i].mode;
        check(driver(1024, md, &why) == 1, "a refused HASH takes software");
        hexify(md, hex);
        snprintf(what, sizeof what,
                 "%s: reason=card_error, lease released, digest ok", bad[i].what);
        check(why && strcmp(why, "card_error") == 0 && card.sends == 1 &&
              card.acq == card.rel && card.lease == 0 &&
              strcmp(hex, V[1].hex) == 0, what);
    }
    /* A silent card: the deadline ends it (idle NULL: the clock jumps). */
    reset_card();
    {
        static struct cogs_aq aq;
        check(cogs_open_default(&aq, NULL, 0) == 0, "silent: session opens");
        card.reply_mode = 0;
        memset(frame_buf, 0, sizeof frame_buf);
        card.clock = 0;
        /* submit, then make the card forget the reply and time out */
        check(cogs_aq_submit_frame(&aq, COGS_HASH_REPLY,
                                   (const unsigned char *)"\x30\x03\x00\x00\x00\x00",
                                   6, 5) == 0, "silent: submit_frame accepts a framed request");
        card.pending = 0;
        card.clock = 10;
        {
            struct cogs_aq_event ev;
            check(cogs_aq_poll(&aq, &ev) == 1 && ev.kind == COGS_AQ_TIMEOUT,
                  "silent: the deadline reports TIMEOUT");
        }
        cogs_aq_close(&aq);
        check(card.lease == 0, "silent: close releases the lease");
    }
}

static void test_submit_bounds(void)
{
    static struct {
        struct cogs_aq aq;
        unsigned char canary[8];
    } w;
    static unsigned char pl[COGS_AQ_FRAME_MAX];
    static unsigned char big[3 + COGS_TX_PAYLOAD_MAX + 1];
    unsigned i;
    int ok = 1;

    reset_card();
    memset(&w, 0, sizeof w);
    memset(w.canary, 0xA5, sizeof w.canary);
    check(cogs_open_default(&w.aq, NULL, 0) == 0, "bounds: session opens");
    errno = 0;
    check(cogs_aq_submit(&w.aq, 0x7F, 0xFF, pl, COGS_AQ_FRAME_MAX - 2u, 0) == -1 &&
          errno == EINVAL && card.sends == 0,
          "bounds: submit refuses COGS_AQ_FRAME_MAX - 2 (was a 3-byte overrun)");
    check(cogs_aq_submit(&w.aq, 0x7F, 0xFF, pl, COGS_AQ_FRAME_MAX, 0) == -1 &&
          errno == EINVAL, "bounds: submit refuses COGS_AQ_FRAME_MAX");
    check(cogs_aq_submit(&w.aq, 0x7F, 0xFF, pl, COGS_AQ_FRAME_MAX - 3u, 0) == 0 &&
          card.last_len == COGS_AQ_FRAME_MAX, "bounds: submit takes COGS_AQ_FRAME_MAX - 3");
    for (i = 0; i < sizeof w.canary; ++i)
        ok &= w.canary[i] == 0xA5;
    check(ok, "bounds: nothing written past aq->buf");
    cogs_aq_close(&w.aq);

    check(cogs_open_default(&w.aq, NULL, 0) == 0, "bounds: frame session opens");
    big[0] = 0x30;
    big[1] = (unsigned char)(COGS_TX_PAYLOAD_MAX + 1);
    big[2] = (unsigned char)((COGS_TX_PAYLOAD_MAX + 1) >> 8);
    check(cogs_aq_submit_frame(&w.aq, 0xB0, big, sizeof big, 0) == -1 &&
          errno == EINVAL, "bounds: submit_frame refuses a 2,049-byte payload");
    big[1] = 5;
    big[2] = 0;
    check(cogs_aq_submit_frame(&w.aq, 0xB0, big, 9, 0) == -1 && errno == EINVAL,
          "bounds: submit_frame refuses a LEN that disagrees with flen");
    check(cogs_aq_hash_frame(&w.aq, frame_buf, COGS_HASH_MAX + 1, (unsigned char *)big,
                             0, NULL) == -1 && w.aq.state == COGS_AQ_CLOSED &&
          card.lease == 0, "bounds: hash_frame over COGS_HASH_MAX closes and falls back");

    /* cogs_aq_hash_once now rides the same frame path: a 2,045-byte input
     * that the old staging copy refused goes through. */
    {
        static unsigned char data[COGS_HASH_MAX];
        uint8_t md[32];
        char hex[65];

        for (i = 0; i < sizeof data; ++i)
            data[i] = pat(i);
        reset_card();
        check(cogs_open_default(&w.aq, NULL, 0) == 0, "hash_once: session opens");
        check(cogs_aq_hash_once(&w.aq, data, COGS_HASH_MAX, md, 1000, NULL) == 0,
              "hash_once: 2,045 bytes go to the card");
        hexify(md, hex);
        check(strcmp(hex, V[4].hex) == 0 && card.lease == 0,
              "hash_once: 2,045-byte digest matches hashlib, lease released");
    }
}

static int capture_trace(const char *name, const char *reason, char *out, size_t cap)
{
    int p[2], save;
    ssize_t n;

    if (pipe(p) != 0)
        return -1;
    fflush(stderr);
    save = dup(2);
    dup2(p[1], 2);
    cogs_sha_trace("sha256sum", name, reason);
    dup2(save, 2);
    close(save);
    close(p[1]);
    n = read(p[0], out, cap - 1);
    close(p[0]);
    out[n > 0 ? n : 0] = '\0';
    return (int)(n > 0 ? n : 0);
}

static void test_trace(void)
{
    char out[256];

    reset_card();
    check(capture_trace("/bin/msh.real", "too_large", out, sizeof out) == 0,
          "trace: unset prints nothing");
    setenv("WOZIX_OFFLOAD_TRACE", "0", 1);
    check(capture_trace("/bin/msh.real", "too_large", out, sizeof out) == 0,
          "trace: WOZIX_OFFLOAD_TRACE=0 prints nothing");
    setenv("WOZIX_OFFLOAD_TRACE", "1", 1);
    capture_trace("/bin/msh.real", "too_large", out, sizeof out);
    check(strcmp(out, "sha256sum: /bin/msh.real: backend=sw reason=too_large\n") == 0,
          "trace: backend=sw reason=too_large line");
    capture_trace("small", NULL, out, sizeof out);
    check(strcmp(out, "sha256sum: small: backend=cogs\n") == 0,
          "trace: backend=cogs line");
    capture_trace("<stdin>", "offload_disabled", out, sizeof out);
    check(strcmp(out, "sha256sum: <stdin>: backend=sw reason=offload_disabled\n") == 0,
          "trace: backend=sw reason=offload_disabled line");
    unsetenv("WOZIX_OFFLOAD_TRACE");
}

int main(void)
{
    test_vectors();
    test_fallbacks();
    test_submit_bounds();
    test_trace();
    printf("cogs_sha_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
