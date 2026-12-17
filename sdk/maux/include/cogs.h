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
 * end releases it. The lease is enforced by the transport (cogs_port.c takes
 * an atomic /var/run directory on Wozix), and the state machine refuses the
 * same operations even when a transport lease is not available.
 *
 * No card, no lease: cogs_aq_open() returns -1 with ENODEV, which is the
 * documented fallback path for the 65C02 software implementation.
 *
 * The state machine (cogs_async.c) is transport-agnostic pure C and is
 * exercised on the host by cogs_async_host_test.c -- no card, no guest. */
#ifndef _MAUX_COGS_H
#define _MAUX_COGS_H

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
 * (that is the caller's protocol decision, not this service's). */
#define COGS_AQ_FRAME_MAX 256

/* Session states. CLOSED is the only state a zeroed struct may be used in;
 * everything else is owned by the service. */
#define COGS_AQ_CLOSED    0
#define COGS_AQ_IDLE      1     /* lease held, nothing in flight */
#define COGS_AQ_BUSY      2     /* a request is in flight */
#define COGS_AQ_DONE      3     /* its terminal event arrived */
#define COGS_AQ_FAILED    4     /* it ended in ERROR or a timeout */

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
    /* Monotonic milliseconds, for deadlines only (no absolute meaning). */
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
    unsigned long deadline;     /* when the in-flight request times out */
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
 * 0, or -1 with errno EINVAL (no session) / EBUSY (one already in flight). */
int cogs_aq_submit(struct cogs_aq *aq, unsigned char op, unsigned char want_op,
                   const void *payload, unsigned len, unsigned timeout_ms);

/* Read at most one pending frame. 1 = an event was returned in *ev,
 * 0 = nothing pending yet, -1 = an error (errno EBADF when not open).
 * A timeout is reported here once, as kind COGS_AQ_TIMEOUT. */
int cogs_aq_poll(struct cogs_aq *aq, struct cogs_aq_event *ev);

/* A raw frame write that is NOT part of an async transaction. 0, or -1 with
 * errno EBUSY while one is in flight (the single-FIFO-owner rule) / EBADF. */
int cogs_aq_write(struct cogs_aq *aq, const void *frame, unsigned len);

/* Release the lease and return to COGS_AQ_CLOSED. Safe on any state. */
void cogs_aq_close(struct cogs_aq *aq);

/* The payload of the last event read (ev->len bytes). */
#define cogs_aq_payload(aq) ((const unsigned char *)(aq)->buf)

#endif
