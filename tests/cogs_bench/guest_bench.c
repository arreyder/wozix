/* A2-4166 (gh#76): minimal 65C02 LLVM-MOS -Oz size/stack fixtures for the
 * three CoGS concurrency variants. Compiled three times with the SAME
 * compiler and flags (-DBENCH_VARIANT=0/1/2):
 *   0 sync       - blocking CoGS loop; control serviced after transfer
 *   1 event_loop - Variant B direct nonblocking CoGS + fd control polling
 *   2 fiber      - cooperative transfer probe fiber + control fd fiber
 *                  (links the opt-in build/sdk/maux/libmaux_wait.a archive)
 *
 * These are build-only size fixtures (not added to any /bin manifest and
 * never linked into the kernel). They use the real <cogs.h> engine,
 * <pthread.h>/<pthread_wait.h> APIs, maux_poll/maux_tick and POSIX
 * read/write symbols so the measured 65C02 text/data/bss deltas are real. */
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <maux.h>
#include <kstat.h>
#include <cogs.h>
#if BENCH_VARIANT == 2
#include <pthread.h>
#include <pthread_wait.h>
#endif

#include "bench_protocol.h"

static unsigned char g_payload[BENCH_PAYLOAD_BYTES];
static unsigned char g_tx[32];
static unsigned char g_ev[1u + BENCH_CHUNK_BYTES + 8u];
static unsigned char g_ctl_cmd[8];
static unsigned char g_ctl_resp[8];
static unsigned g_ctl_cmd_len, g_ctl_resp_len, g_ctl_resp_off;
static unsigned g_ev_len, g_ev_op;
static unsigned g_chunk, g_piece, g_got;
static unsigned long g_ticks;
static int g_lease, g_terminal, g_ok, g_reset_pending;
static unsigned g_retries;
static volatile unsigned g_sink;

/* Deterministic scripted mock transport (compile-time fixture; same for
 * all three variants so the delta is the scheduling structure). */
static int gx_acquire(void *ctx)
{
    (void)ctx;
    if (g_lease) {
        errno = EBUSY;
        return -1;
    }
    g_lease = 1;
    if (g_reset_pending) {
        g_reset_pending = 0;
        g_chunk = g_piece = g_got = 0;
        g_terminal = 0;
        g_ev_len = g_ev_op = 0;
    }
    return 0;
}

static void gx_release(void *ctx)
{
    (void)ctx;
    g_lease = 0;
}

static int gx_send(void *ctx, const unsigned char *frame, unsigned len)
{
    (void)ctx;
    unsigned i;
    if (!g_lease) {
        errno = ENODEV;
        return -1;
    }
    if (len > sizeof g_tx)
        len = sizeof g_tx;
    for (i = 0; i < len; i++)
        g_tx[i] = frame[i];
    g_ticks += len;
    return 0;
}

static int gx_recv(void *ctx, unsigned char *payload, unsigned cap,
                   unsigned *len, unsigned char *op)
{
    (void)ctx;
    unsigned i;
    if (!g_lease) {
        errno = ENODEV;
        return -1;
    }
    if (g_ev_len) {
        *op = (unsigned char)g_ev_op;
        *len = g_ev_len > cap ? cap : g_ev_len;
        for (i = 0; i < *len; i++)
            payload[i] = g_ev[i];
        g_ev_len = 0;
        return 1;
    }
    if (g_chunk < BENCH_NCHUNKS) {
        unsigned base = g_chunk * BENCH_CHUNK_BYTES;
        unsigned off, sz;
        if (g_piece == 0) { off = 0; sz = 7; }
        else if (g_piece == 1) { off = 7; sz = 17; }
        else if (g_piece == 2) { off = 24; sz = 40; }
        else { off = 64; sz = 64; }
        g_ev[0] = 0;
        for (i = 0; i < sz; i++)
            g_ev[1 + i] = bench_payload_byte(base + off + i);
        g_ev_len = 1 + sz;
        g_ev_op = COGS_AQ_DATA;
        g_piece++;
        if (g_piece >= 4) {
            g_piece = 0;
            g_chunk++;
        }
        *op = (unsigned char)g_ev_op;
        *len = g_ev_len;
        for (i = 0; i < *len; i++)
            payload[i] = g_ev[i];
        g_ev_len = 0;
        return 1;
    }
    if (g_chunk == BENCH_NCHUNKS) {
        g_ev[0] = 0;
        g_ev[1] = 0xC8;
        g_ev[2] = 0;
        g_ev[3] = (unsigned char)(BENCH_PAYLOAD_BYTES & 0xFF);
        g_ev[4] = (unsigned char)(BENCH_PAYLOAD_BYTES >> 8);
        g_ev[5] = 0;
        g_ev[6] = 0;
        g_ev_len = 7;
        g_ev_op = COGS_AQ_HTTP_DONE;
        g_chunk++;
        *op = (unsigned char)g_ev_op;
        *len = g_ev_len;
        for (i = 0; i < *len; i++)
            payload[i] = g_ev[i];
        g_ev_len = 0;
        return 1;
    }
    return 0;
}

static unsigned long gx_now(void *ctx)
{
    (void)ctx;
    return g_ticks;
}

static const struct cogs_aq_xport GXPORT = {
    gx_acquire, gx_release, gx_send, gx_recv, gx_now
};

static struct cogs_aq g_aq;

static int guest_submit(void)
{
    static const unsigned char req[BENCH_REQ_LEN] = {
        'G', 'E', 'T', ' ', '4', '0', '9', '6'
    };
    return cogs_aq_submit(&g_aq, 0x20, COGS_AQ_HTTP_DONE, req, BENCH_REQ_LEN,
                          BENCH_MAX_TICKS * 17u);
}

/* Consume one CoGS event; returns 1 terminal, 0 busy, -1 error. */
static int guest_poll_step(void)
{
    struct cogs_aq_event ev;
    const unsigned char *p;
    int r = cogs_aq_poll(&g_aq, &ev);
    if (r < 0) {
        if (errno == ECONNRESET && g_retries == 0) {
            g_retries++;
            g_reset_pending = 1;
            g_terminal = 0;
            if (cogs_aq_reset(&g_aq) != 0)
                return -1;
            if (guest_submit() != 0)
                return -1;
            return 0;
        }
        g_terminal = 2;
        return -1;
    }
    if (r == 0)
        return 0;
    p = cogs_aq_payload(&g_aq);
    if (ev.kind == COGS_AQ_DATA) {
        unsigned n, i;
        if (ev.len < 1 || p[0] != 0)
            return -1;
        n = (unsigned)ev.len - 1u;
        if (g_got + n > BENCH_PAYLOAD_BYTES)
            return -1;
        for (i = 0; i < n; i++) {
            unsigned char b = p[1 + i];
            if (b != bench_payload_byte(g_got + i))
                g_ok = 0;
            g_payload[g_got + i] = b;
        }
        g_got += n;
        return 0;
    }
    if (ev.kind == COGS_AQ_HTTP_DONE) {
        unsigned status = 0;
        unsigned long total = 0;
        if (ev.len >= 7) {
            status = (unsigned)p[1] | ((unsigned)p[2] << 8);
            total = (unsigned long)p[3] | ((unsigned long)p[4] << 8);
        }
        g_ok = g_ok && status == 200 && total == g_got &&
               g_got == BENCH_PAYLOAD_BYTES &&
               bench_payload_checksum(g_payload, g_got) != 0;
        g_terminal = 1;
        return 1;
    }
    if (ev.kind == COGS_AQ_ERROR || ev.kind == COGS_AQ_TIMEOUT) {
        g_terminal = 2;
        return 1;
    }
    return 0;
}

static void guest_next_tick(void)
{
    struct maux_tickinfo ti;
    if (maux_tick(&ti) == 0)
        g_ticks = ti.ticks;
    else
        g_ticks++;
}

/* Small interactive control helper shared by all three variants; exercises
 * partial read/write accumulation via the maux POSIX fd layer. */
static int guest_ctl_step(void)
{
    int r;
    if (g_ctl_resp_len == 0) {
        if (g_ctl_cmd_len < 4) {
            r = read(0, g_ctl_cmd + g_ctl_cmd_len, 4 - g_ctl_cmd_len);
            if (r > 0) {
                g_ctl_cmd_len += (unsigned)r;
            } else if (r < 0 && errno != EAGAIN) {
                return -1;
            }
            if (g_ctl_cmd_len < 4)
                return 0;
            if (g_ctl_cmd[0] != 'C' || g_ctl_cmd[3] != '\n')
                return -1;
            g_ctl_resp[0] = 'R';
            g_ctl_resp[1] = g_ctl_cmd[1];
            g_ctl_resp[2] = g_ctl_cmd[2];
            g_ctl_resp[3] = '\n';
            g_ctl_resp_len = 4;
            g_ctl_resp_off = 0;
            g_ctl_cmd_len = 0;
        }
        return 0;
    }
    r = write(1, g_ctl_resp + g_ctl_resp_off, 4 - g_ctl_resp_off);
    if (r > 0) {
        g_ctl_resp_off += (unsigned)r;
        if (g_ctl_resp_off == g_ctl_resp_len) {
            g_ctl_resp_len = 0;
            g_ctl_resp_off = 0;
            return 1;
        }
    }
    return 0;
}

#if BENCH_VARIANT == 0
/* Sync: blocks on the CoGS transfer; control channel only after terminal. */
int main(void)
{
    int rc = 0;
    struct maux_tickinfo ti;
    if (cogs_aq_open(&g_aq, &GXPORT, 0) != 0)
        return 1;
    if (guest_submit() != 0) {
        cogs_aq_close(&g_aq);
        return 2;
    }
    g_ok = 1;
    while (!g_terminal) {
        if (guest_poll_step() != 0)
            break;
        if (g_terminal)
            break;
        if (maux_tick(&ti) == 0) {
            unsigned long dl = g_aq.timed && g_aq.deadline
                                   ? g_aq.deadline : ti.ticks + 2;
            (void)maux_poll(0, dl);
            guest_next_tick();
        } else {
            g_ticks++;
        }
    }
    cogs_aq_close(&g_aq);
    if (!g_ok || g_terminal != 1)
        rc = 3;
    while (guest_ctl_step() == 0)
        guest_next_tick();
    g_sink = g_got + g_ticks + (unsigned)rc;
    return rc;
}
#elif BENCH_VARIANT == 1
/* Variant B: direct nonblocking event loop polling CoGS + control fd. */
int main(void)
{
    int rc = 0, done = 0, ctl_done = 0;
    struct maux_tickinfo ti;
    if (cogs_aq_open(&g_aq, &GXPORT, 0) != 0)
        return 1;
    if (guest_submit() != 0) {
        cogs_aq_close(&g_aq);
        return 2;
    }
    g_ok = 1;
    while (!done || !ctl_done) {
        int progress = 0;
        if (!done) {
            int r = guest_poll_step();
            if (r != 0) {
                done = 1;
                progress = 1;
            }
        }
        if (guest_ctl_step() != 0) {
            ctl_done = 1;
            progress = 1;
        }
        if (done && ctl_done)
            break;
        if (!progress) {
            unsigned long dl = g_ticks + 2;
            unsigned char mask = 0;
            if (!ctl_done)
                mask = 1u;
            if (!done && g_aq.timed && g_aq.deadline &&
                (int32_t)(g_aq.deadline - dl) < 0)
                dl = g_aq.deadline;
            if (maux_tick(&ti) == 0 && mask) {
                (void)maux_poll(mask, dl);
                guest_next_tick();
            } else {
                g_ticks++;
            }
        }
    }
    cogs_aq_close(&g_aq);
    if (!g_ok || g_terminal != 1 || !ctl_done)
        rc = 3;
    g_sink = g_got + g_ticks + (unsigned)rc;
    return rc;
}
#elif BENCH_VARIANT == 2
/* Cooperative fibers: transfer probe fiber + control fd fiber. */
static int transfer_probe(void *ctx)
{
    (void)ctx;
    if (g_terminal)
        return 1;
    if (guest_poll_step() < 0)
        return -1;
    return g_terminal ? 1 : 0;
}

static void *transfer_fiber(void *arg)
{
    (void)arg;
    if (cogs_aq_open(&g_aq, &GXPORT, 0) != 0) {
        g_terminal = 2;
        return 0;
    }
    if (guest_submit() != 0) {
        cogs_aq_close(&g_aq);
        g_terminal = 2;
        return 0;
    }
    g_ok = 1;
    while (!g_terminal) {
        int r = pthread_wait_probe(transfer_probe, 0, 1, BENCH_MAX_TICKS);
        if (r == 0)
            break;
        if (r < 0)
            break;
    }
    cogs_aq_close(&g_aq);
    return 0;
}

static void *control_fiber(void *arg)
{
    (void)arg;
    int r = pthread_wait_fd(0, PTHREAD_WAIT_IN, BENCH_MAX_TICKS);
    if (r > 0)
        (void)guest_ctl_step();
    return 0;
}

int main(void)
{
    pthread_t txth, ctlth;
    int rc = 0;
    if (pthread_create(&txth, 0, transfer_fiber, 0) != 0)
        return 1;
    if (pthread_create(&ctlth, 0, control_fiber, 0) != 0) {
        pthread_join(txth, 0);
        return 2;
    }
    pthread_join(txth, 0);
    pthread_join(ctlth, 0);
    if (!g_ok || g_terminal != 1)
        rc = 3;
    g_sink = g_got + g_ticks + (unsigned)rc;
    return rc;
}
#else
#error "define BENCH_VARIANT to 0/1/2"
#endif
