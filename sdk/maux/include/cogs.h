/* maux SDK: the owned asynchronous A2CoGS FIFO service (A2-1384 Phase B).
 *
 * The card's frame protocol (docs/hardware/a2cogs/techref.md, and
 * os/maux/direct/drv/cogs-abi.md for the driver's own view) is asynchronous:
 * a command is written to the host-to-card FIFO and the answer can come back
 * later as a DATA (0x91), HTTP_DONE (0x95) or ERROR (0x93) event, interleaved
 * with events for other transactions. A caller that spins on STATUS until its
 * own event arrives (a) starves the SSC and W5100 interrupt handlers and
 * (b) cannot express "I am still waiting, come back later".
 *
 * This service splits the two halves:
 *
 *   cogs_aq_submit()  writes one request frame and records the deadline and
 *                     the opcode it is waiting for. It never polls.
 *   cogs_aq_poll()    reads AT MOST ONE pending frame with a zero wait
 *                     budget, so a caller inside a poll loop (msh, httpd)
 *                     returns to its own select/poll immediately.
 *
 * Ownership: the FIFOs are one shared resource. Opening a session takes the
 * exclusive lease, so a second opener fails EBUSY and a raw cogs_aq_write()
 * while a transaction is in flight fails EBUSY too; close, exit or an error
 * end releases it. The lease is enforced by the transport (cogs_port.c keeps
 * an owned /var/run PID lease file on Wozix and reclaims stale owners), and
 * the state machine refuses the same operations even when a transport lease
 * is not available.
 *
 * No card, no lease: cogs_aq_open() returns -1 with ENODEV, which is the
 * documented fallback path for the 65C02 software implementation.
 *
 * The state machine (cogs_async.c) is transport-agnostic pure C and is
 * exercised on the host by cogs_async_host_test.c -- no card, no guest. */
#ifndef _MAUX_COGS_H
#define _MAUX_COGS_H
#include <stdint.h>             /* uint32_t for the resolve-once address */

/* Frame opcodes of the async events this service preserves. */
#define COGS_AQ_DATA      0x91  /* stream payload for an in-flight transaction */
#define COGS_AQ_ERROR     0x93  /* the card refused: frame[3] is its code */
#define COGS_AQ_HTTP_DONE 0x95  /* an HTTP transaction finished */

/* An event produced by cogs_aq_poll(). A timeout is generated locally and
 * reports the COGS_AQ_TIMEOUT kind so a caller has one place to look. */
#define COGS_AQ_TIMEOUT   0xFE

/* A whole frame on the wire: opcode, LEN_LO, LEN_HI, payload. 2,048 host-to-
 * card payload bytes is the FIFO limit the driver documents; the service
 * buffers one frame, so a caller with a bigger payload streams it in pieces
 * (that is the caller's protocol decision, not this service's).
 *
 * A2-1390 (Phase C): the cap is one full card DATA event (sock byte + 1,024
 * body bytes) with headroom, because HTTP DATA and JSON_GET chunks are the
 * Phase C callers' payloads and a 256-byte cap silently ate the rest of
 * every such frame in the transport. Callers keep their struct static. */
#define COGS_AQ_FRAME_MAX 1040

/* Session states. CLOSED is the only state a zeroed struct may be used in;
 * everything else is owned by the service. */
#define COGS_AQ_CLOSED    0
#define COGS_AQ_IDLE      1     /* lease held, nothing in flight */
#define COGS_AQ_BUSY      2     /* a request is in flight */
#define COGS_AQ_DONE      3     /* its terminal event arrived */
#define COGS_AQ_FAILED    4     /* it ended in ERROR or a timeout */
#define COGS_AQ_QUARANTINED 5   /* timed out/desynced: close or reset first */

/* now() returns COGS_AQ_CLOCK_BAD when the 60 Hz tick source is absent or
 * frozen (maux_tick error, or timer mode 0 unprobed / 3 cooperative), so a
 * deadline-bearing operation fails closed instead of spinning forever. */
#define COGS_AQ_CLOCK_BAD 0xFFFFFFFFUL

struct cogs_aq_xport {
    /* Take the exclusive FIFO lease. 0 on success, else -1 with errno set:
     * EBUSY when another owner has it, ENODEV when no card answered. */
    int (*acquire)(void *ctx);
    /* Drop the lease. Called exactly once per successful acquire(). */
    void (*release)(void *ctx);
    /* Write one whole frame. 0 on success, -1 with errno on failure. */
    int (*send)(void *ctx, const unsigned char *frame, unsigned len);
    /* Read one whole pending frame without waiting: 1 frame read (the opcode
     * and the payload are copied, *len is the payload length), 0 nothing
     * pending, -1 on a transport error. */
    int (*recv)(void *ctx, unsigned char *payload, unsigned cap, unsigned *len,
                unsigned char *op);
    /* Monotonic 32-bit 60 Hz ticks, wrapping; COGS_AQ_CLOCK_BAD when no
     * ticking timer source exists. */
    unsigned long (*now)(void *ctx);
};

struct cogs_aq {
    const struct cogs_aq_xport *x;
    void *ctx;
    unsigned char state;        /* COGS_AQ_* */
    unsigned char pend_op;      /* request opcode in flight */
    unsigned char want_op;      /* its terminal event opcode */
    unsigned char last_op;      /* opcode of the last reportable event */
    unsigned char card_err;     /* the card's code, from an ERROR frame */
    unsigned char last_err;     /* sticky errno-style code, 0 = none */
    unsigned char matches;      /* transactions completed */
    unsigned char skipped;      /* events that were not this transaction's */
    unsigned char tx_sock;      /* in-flight request socket, 0xFF = untracked */
    unsigned char timed;        /* 1 while deadline is armed */
    unsigned char rx_partial;   /* resumable transport RX owns buf */
    unsigned long deadline;     /* absolute 32-bit 60 Hz tick, 0 = none */
    unsigned char buf[COGS_AQ_FRAME_MAX];
};

struct cogs_aq_event {
    unsigned char kind;         /* the event opcode, or COGS_AQ_TIMEOUT */
    unsigned char card_err;     /* COGS_AQ_ERROR: the card's own code */
    unsigned short len;         /* payload bytes valid in cogs_aq::buf */
};

/* Open a session: take the lease. 0, or -1 with errno EBUSY / ENODEV. */
int cogs_aq_open(struct cogs_aq *aq, const struct cogs_aq_xport *x, void *ctx);

/* Queue one request: op + payload, waiting up to timeout_ms for want_op.
 * The payload is staged in aq->buf behind the 3-byte header, so it may be at
 * most COGS_AQ_FRAME_MAX - 3 bytes (A2-1832: the old bound let a 1,040-byte
 * payload run 3 bytes past aq->buf). 0, or -1 with errno EBADF (no session)
 * / EIO (quarantined or no ticking clock for a timed request) / EBUSY (one
 * already in flight) / EINVAL (too long). */
int cogs_aq_submit(struct cogs_aq *aq, unsigned char op, unsigned char want_op,
                   const void *payload, unsigned len, unsigned timeout_ms);

/* The card's host-to-card payload limit (techref: Payload limits). */
#define COGS_TX_PAYLOAD_MAX 2048u

/* A2-1832: queue a request the caller already framed (op, LEN_LO, LEN_HI,
 * payload; LEN must equal flen - 3, at most COGS_TX_PAYLOAD_MAX). The frame
 * is sent from the caller's buffer, not copied into aq->buf, so a full-size
 * card frame costs no second 2 KiB buffer. Same returns as cogs_aq_submit. */
int cogs_aq_submit_frame(struct cogs_aq *aq, unsigned char want_op,
                         const unsigned char *frame, unsigned flen,
                         unsigned timeout_ms);

/* Read at most one pending frame. 1 = an event was returned in *ev,
 * 0 = nothing pending yet, -1 = an error (errno EBADF when not open, EIO on
 * a quarantined/desynced session or unavailable clock, EMSGSIZE on an
 * oversize receive frame). Socket-scoped events for another socket are
 * consumed and counted in skipped. A timeout is reported here once, as kind
 * COGS_AQ_TIMEOUT, and quarantines the session until close or reset. */
int cogs_aq_poll(struct cogs_aq *aq, struct cogs_aq_event *ev);

/* Explicitly reset a live session: drop the lease, clear all counters and
 * quarantine state, reacquire (the transport resynchronizes its parser and
 * flushes stale replies), and return to COGS_AQ_IDLE. 0, or -1 with errno
 * (EBADF when closed, or the transport's acquire errno, leaving CLOSED). */
int cogs_aq_reset(struct cogs_aq *aq);

/* A raw frame write that is NOT part of an async transaction. 0, or -1 with
 * errno EBUSY while one is in flight (the single-FIFO-owner rule) / EIO when
 * quarantined / EBADF. */
int cogs_aq_write(struct cogs_aq *aq, const void *frame, unsigned len);

/* Release the lease and return to COGS_AQ_CLOSED. Safe on any state. */
void cogs_aq_close(struct cogs_aq *aq);

/* The payload of the last event read (ev->len bytes). */
#define cogs_aq_payload(aq) ((const unsigned char *)(aq)->buf)

/* ---- HASH ($30, reply $B0) one-shot helpers (A2-1390 Phase C) ----
 *
 * The card's HASH is one-shot over a single frame (data_len must equal the
 * remaining payload, at most 2,045 bytes here), unlike a streaming 65C02
 * SHA-256. Callers therefore offer the card only inputs that already fit
 * one frame and keep the software path for everything else, busy card
 * included. These helpers are pure framing (cogs_async.c); the caller owns
 * the session (cogs_aq_submit/poll) and the fallback decision. */
#define COGS_HASH_OP        0x30
#define COGS_HASH_REPLY     0xB0
#define COGS_HASH_MAX       2045u   /* the card's FIFO: algo+len16+data <= 2048 */
#define COGS_HASH_AQ_MAX    (COGS_AQ_FRAME_MAX - 3u)  /* the owned service's
                                     * shorter frame: the binding limit for a
                                     * cogs_aq caller (1037 with 1040) */
#define COGS_HASH_DIGEST    32

/* Build a HASH request payload: algo 0 (SHA-256), data_len LE16, data.
 * Returns the payload length, or -1 when the data or buffer is too large. */
int cogs_aq_hash_build(const unsigned char *data, unsigned len,
                       unsigned char *buf, unsigned cap);

/* Copy a $B0 reply payload (the 32-byte digest) into out. 0, or -1 when the
 * reply is short. */
int cogs_aq_hash_digest(const unsigned char *p, unsigned len,
                        unsigned char *out);

/* Fallback decision, pure: the card path is worthwhile only when the
 * SYS_KSTAT op-3 map proves a CoGS (hw_has_cogs != 0) and the whole input
 * fits one HASH frame *and* the owned service's frame (COGS_HASH_AQ_MAX --
 * the card's own 2,045-byte FIFO is larger than cogs_aq's). Anything else
 * is the 65C02 software SHA-256. */
int cogs_aq_hash_worthwhile(int hw_has_cogs, unsigned len);

/* One whole HASH transaction on an already-open session: build, submit,
 * poll until the $B0 reply (or ERROR/deadline), copy the 32-byte digest to
 * md and close the session -- on success and on every failure path, so the
 * lease never leaks. `idle` may be NULL; when set it is called between two
 * empty polls (the target passes a maux_poll(6-tick) yielder, a host test
 * NULL). Returns 0 with md filled, or -1 to fall back to 65C02 SHA-256. */
int cogs_aq_hash_once(struct cogs_aq *aq, const unsigned char *data,
                      unsigned len, unsigned char *md, unsigned deadline_ms,
                      void (*idle)(void));

/* A2-1832: the zero-copy form of cogs_aq_hash_once for a caller that reads
 * its input straight into a frame buffer. frame[COGS_HASH_HDR..] holds len
 * data bytes (len <= COGS_HASH_MAX, the card's full one-shot frame); this
 * writes the 6 header bytes (op $30, LEN16, algo 0, data_len16) in front,
 * submits, polls to $B0 and closes the session on every path. 0 = digest in
 * md, -1 = fall back. HASH on fw 1.51 is one-shot (no midstate, no
 * continuation), so an input over COGS_HASH_MAX can never be card-hashed. */
#define COGS_HASH_HDR       6u
int cogs_aq_hash_frame(struct cogs_aq *aq, unsigned char *frame,
                       unsigned len, unsigned char *md, unsigned deadline_ms,
                       void (*idle)(void));

/* ---- RESOLVE ($0B, reply $8B) (A2-1397) ----
 *
 * Request payload: the hostname, 1..255 bytes, no length prefix. Reply:
 * result(1) 0 ok / 1 NOT_JOINED / 2 DNS_FAIL, naddr(1) 0..4, then naddr
 * 4-byte IPv4 addresses. The card resolves over its own network, so this
 * is the resolver's chip backend (it runs after the ksock UDP:53 path). */
#define COGS_RESOLVE_OP        0x0B
#define COGS_RESOLVE_REPLY     0x8B
#define COGS_RESOLVE_NAME_MAX  255

/* Build the request payload. Returns its length, or -1/EINVAL when the name
 * is empty, over 255 bytes, or the buffer is too small. */
int cogs_aq_resolve_build(const char *name, unsigned char *buf, unsigned cap);

/* Parse a reply into up to max 4-byte addresses (network order, as the card
 * sends them). Returns naddr (0..4) on result 0, else -1 with errno
 * ENOENT (DNS_FAIL) / EHOSTUNREACH (NOT_JOINED) / EIO (malformed). */
int cogs_aq_resolve_parse(const unsigned char *p, unsigned len,
                          unsigned char (*addrs)[4], int max);

/* Fallback decision, pure: the card path is worthwhile when the op-3 map
 * proves a CoGS. Anything else is the ksock/netd/gateway order. */
int cogs_aq_resolve_worthwhile(int hw_has_cogs);

/* One RESOLVE ($0B) transaction on an already-open session (A2-1416):
 * build, submit, poll to the $8B reply (idle between empty polls) and close
 * the session on every path. 0 fills *out (network-order IPv4 as a 32-bit
 * value) from the first returned address; -1 sets errno: ENOENT (DNS_FAIL or
 * no address), EHOSTUNREACH (NOT_JOINED / ERROR $93), ETIMEDOUT (deadline). */
int cogs_aq_resolve_once(struct cogs_aq *aq, const char *host, uint32_t *out,
                         unsigned deadline_ms, void (*idle)(void));

/* ---- RANDOM ($31, reply $B1) (A2-1397) ----
 *
 * Request payload: count(1), 1..255 (0 is BAD_FRAME). Reply: count bytes
 * from the hardware TRNG. A caller needing more than 255 bytes chunks the
 * request; the service keeps one transaction in flight at a time. */
#define COGS_RANDOM_OP        0x31
#define COGS_RANDOM_REPLY     0xB1
#define COGS_RANDOM_MAX        255

/* Build the request payload (one count byte). Returns 1, or -1/EINVAL. */
int cogs_aq_random_build(unsigned count, unsigned char *buf, unsigned cap);

/* Copy want bytes out of a $B1 reply. Returns 0, or -1 with errno EIO when
 * the reply is short (the card never answers a RANDOM short -- a caller
 * that sees this treats the card path as failed and falls back). */
int cogs_aq_random_parse(const unsigned char *p, unsigned len,
                         unsigned char *out, unsigned want);

/* Fallback decision, pure: the card path is worthwhile when the op-3 map
 * proves a CoGS and there is something to fill (a caller with len > 255
 * chunks, so any nonzero length is worthwhile). */
int cogs_aq_random_worthwhile(int hw_has_cogs, unsigned len);

/* ---- TIME ($05) / PREFS ($06) / LOCALTIME ($0F) (A2-1426) ----
 *
 * TIME replies $85 with four little-endian Unix (1970) seconds.
 * LOCALTIME replies $8F with valid:1, auto:1 and four LE seconds since
 * 1904-01-01 in the card's local time. PREFS_GET replies $86 with a result
 * byte then the 32-byte blob; the signed timezone offset in minutes is at
 * reply payload bytes 3..4 (blob bytes 2..3). */
#define COGS_TIME_OP            0x05
#define COGS_TIME_REPLY         0x85
#define COGS_PREFS_OP           0x06
#define COGS_PREFS_REPLY        0x86
#define COGS_LOCALTIME_OP       0x0F
#define COGS_LOCALTIME_REPLY    0x8F

/* The 1904 (ProDOS/Mac) epoch is 2082844800 seconds before 1970 -- NOT the
 * 2208988800 seconds from 1900 to 1970 that RFC 868 (timesync's TCP host
 * path) uses. COGS_EPOCH_1904 is the only 1904 constant; the two epochs
 * differ by exactly the four years 1900..1903 (126144000 seconds). */
#define COGS_EPOCH_1904         2082844800UL
#define COGS_UNIX_MAX           4102444800UL  /* 2100-01-01 */

/* Parse a $85 TIME payload: four LE Unix seconds, nonzero and in range.
 * 0, or -1 with errno EIO. */
int cogs_aq_time_parse(const unsigned char *p, unsigned len,
                       unsigned long *out);

/* Parse a $86 PREFS payload into the timezone offset in minutes.
 * 0, or -1 with errno EIO when short, not ok, or garbled. */
int cogs_aq_prefs_tz_parse(const unsigned char *p, unsigned len, int *tz_minutes);

/* Parse a $8F LOCALTIME payload (valid, auto, LE32 secs1904 local) into UTC
 * Unix seconds: UTC = secs1904 - COGS_EPOCH_1904 - tz_minutes*60.
 * 0, or -1 with errno EIO when short, invalid, or out of range. */
int cogs_aq_localtime_parse(const unsigned char *p, unsigned len,
                            int tz_minutes, unsigned long *out);

/* Fallback decision, pure: the card clock is worthwhile when the op-3 map
 * proves a CoGS. */
int cogs_aq_time_worthwhile(int hw_has_cogs);

/* One whole wall-clock transaction on an already-open session (A2-1426,
 * timesync --cogs): TIME first; when it yields no usable NTP value, PREFS
 * for the timezone then LOCALTIME. Polls each reply (idle between empty
 * polls) and closes the session on every path, so the lease never leaks.
 * Returns 0 with *out in Unix seconds, or -1 with errno ENODEV (card
 * refused or no usable clock), EIO (short/malformed reply) or ETIMEDOUT
 * (deadline) -- the caller's cue for the RFC 868 host or a clean no-op. */
int cogs_aq_time_once(struct cogs_aq *aq, unsigned long *out,
                      unsigned deadline_ms, void (*idle)(void));
/* One whole RANDOM transaction on an already-open session: fill len bytes
 * (chunked at COGS_RANDOM_MAX), poll to each $B1 reply (or ERROR/deadline),
 * copy, and close the session -- on success and on every failure path, so
 * the lease never leaks. `idle` may be NULL; when set it is called between
 * two empty polls (the target passes a maux_poll(6-tick) yielder, a host
 * test NULL). Returns 0 with len bytes filled, or -1 to fall back to the
 * 65C02 software mixer. */
int cogs_aq_random_once(struct cogs_aq *aq, unsigned char *out, unsigned len,
                        unsigned deadline_ms, void (*idle)(void));


#endif
