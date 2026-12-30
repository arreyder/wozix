/* A2-4166 (gh#76): deterministic HOST benchmark comparing three identical
 * CoGS workload clients over one scripted mock transport:
 *   - sync: blocking request/response loop (CoGS only until terminal)
 *   - event_loop (Variant B): explicit nonblocking loop polling CoGS +
 *     interactive control channel
 *   - fiber: merged #75 pthread.c + pthread_wait.c (PTHREAD_HOST_SIM) with
 *     transfer probe fiber and interactive control fd/probe fiber
 *
 * The mock transport models CoGS frame sends (partial upload quanta), DATA /
 * HTTP_DONE / ERROR events, disconnect/reset/timeout faults, and a partially
 * readable/writable interactive control FIFO (fd 3). One scenario config is
 * shared by all variants; every run is deterministic. */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <kstat.h>

#include <cogs.h>
#include <pthread.h>
#include <pthread_wait.h>

#include "bench_protocol.h"

int _errno;

/* Count allocations from our objects (pthread.c host fiber stacks). */
extern void *__real_malloc(size_t);
extern void *__real_calloc(size_t, size_t);
extern void *__real_realloc(void *, size_t);
extern void __real_free(void *);
static unsigned long g_alloc_calls, g_free_calls;
void *__wrap_malloc(size_t n)
{
    void *p = __real_malloc(n);
    if (p)
        g_alloc_calls++;
    return p;
}
void *__wrap_calloc(size_t a, size_t b)
{
    void *p = __real_calloc(a, b);
    if (p)
        g_alloc_calls++;
    return p;
}
void *__wrap_realloc(void *q, size_t n)
{
    void *p = __real_realloc(q, n);
    if (p) {
        if (q)
            g_free_calls++;
        g_alloc_calls++;
    }
    return p;
}
void __wrap_free(void *p)
{
    if (p)
        g_free_calls++;
    __real_free(p);
}

#define SIM_EV_PAYLOAD (1u + BENCH_CHUNK_BYTES + 8u)
#define SIM_CTL_RX_MAX 64u
#define SIM_CTL_TX_MAX 32u

static const uint8_t PIECE_OFF[4] = {0, 7, 24, 64};
static const uint8_t PIECE_LEN[4] = {7, 17, 40, 64};

struct sim_cmd {
    uint16_t seq;
    uint32_t inject_tick;
    uint32_t read_tick;
    uint32_t done_tick;
    uint8_t enqueued;
    uint8_t read_done;
    uint8_t done;
};

struct sim {
    const struct bench_scenario_cfg *cfg;
    unsigned scenario;
    unsigned variant;
    unsigned trial;
    uint32_t now;
    uint32_t transfer_end_tick;
    uint32_t fault_tick;
    uint32_t final_release_tick;
    int fault_onset_set;

    int lease_held;
    unsigned lease_acquires, lease_releases;

    int ctl_fd_open;
    unsigned ctl_opens, ctl_closes;

    /* CoGS device state */
    int req_pending;
    unsigned req_len, req_sent;
    unsigned char req_buf[32];
    unsigned req_attempts;
    int transfer_started;
    int transfer_terminal;
    int ev_pending;
    uint8_t ev_op;
    uint8_t ev_payload[SIM_EV_PAYLOAD];
    unsigned ev_len;
    uint32_t due_tick;
    unsigned chunk_index;
    unsigned piece_index;
    unsigned body_sent;
    int fault_fired;
    int reset_fired;
    int disconnect_fired;
    int recv_fail_pending;
    int reset_needs_acquire;

    /* interactive control channel */
    struct sim_cmd cmds[BENCH_MAX_CMDS];
    unsigned ncmds;
    uint8_t ctl_rx[SIM_CTL_RX_MAX];
    unsigned ctl_rx_len;
    unsigned ctl_tx_len;
    unsigned active_ctl_read;   /* command line being read (seq order) */
    unsigned active_ctl_read_b;
    unsigned next_resp_cmd;
    unsigned next_resp_byte;
    unsigned commands_injected;
    unsigned commands_read;
    unsigned commands_responded;

    /* measurements */
    unsigned long bus_tx_bytes, bus_rx_bytes;
    unsigned long ctl_rx_bus_bytes, ctl_tx_bus_bytes;
    unsigned long protocol_errors;
    unsigned long cogs_poll_calls;
    unsigned long idle_sleep_calls, idle_advances;
    unsigned long fake_poll_calls;
    unsigned long partial_tx_calls, partial_rx_calls, partial_write_calls;
    unsigned long backpressure_events;
    unsigned long cogs_backpressure_stalls;
    unsigned long data_events;
    unsigned long alloc_start, free_start;
};

static struct sim *g_sim; /* fake kernel current env (fiber runs) */

static uint32_t umin32(uint32_t a, uint32_t b) { return a < b ? a : b; }

static int scenario_is_reset(const struct sim *e)
{
    return e->cfg->fault_kind[0] == 'r';
}
static int scenario_is_disconnect(const struct sim *e)
{
    return e->cfg->fault_kind[0] == 'd';
}
static void sim_ctl_fire(struct sim *e)
{
    unsigned i;
    for (i = 0; i < e->ncmds; i++) {
        struct sim_cmd *c = &e->cmds[i];
        if (c->enqueued || c->inject_tick > e->now)
            continue;
        if (e->ctl_rx_len + 4u > e->cfg->ctl_rx_cap) {
            e->backpressure_events++;
            break; /* preserve FIFO order */
        }
        {
            uint8_t line[4];
            bench_cmd_bytes(c->seq, line);
            memcpy(e->ctl_rx + e->ctl_rx_len, line, 4);
            e->ctl_rx_len += 4;
            c->enqueued = 1;
            e->commands_injected++;
        }
    }
}

static int sim_ctl_readable_now(struct sim *e)
{
    sim_ctl_fire(e);
    return e->ctl_rx_len > 0;
}

static unsigned sim_ctl_read(struct sim *e, uint8_t *dst, unsigned cap)
{
    unsigned n, avail, i;
    sim_ctl_fire(e);
    avail = e->ctl_rx_len;
    if (!avail || !cap)
        return 0;
    n = cap;
    if (n > avail)
        n = avail;
    if (e->cfg->ctl_read_budget && n > e->cfg->ctl_read_budget)
        n = e->cfg->ctl_read_budget;
    if (n < avail)
        e->partial_rx_calls++;
    for (i = 0; i < n; i++) {
        uint8_t b = e->ctl_rx[i];
        unsigned ci = e->active_ctl_read;
        if (ci >= e->ncmds) {
            e->protocol_errors++;
            continue;
        }
        {
            uint8_t want[4];
            bench_cmd_bytes(e->cmds[ci].seq, want);
            if (b != want[e->active_ctl_read_b])
                e->protocol_errors++;
        }
        dst[i] = b;
        e->ctl_rx_bus_bytes++;
        e->active_ctl_read_b++;
        if (e->active_ctl_read_b == 4) {
            e->cmds[ci].read_done = 1;
            e->cmds[ci].read_tick = e->now;
            e->commands_read++;
            e->active_ctl_read++;
            e->active_ctl_read_b = 0;
        }
    }
    memmove(e->ctl_rx, e->ctl_rx + n, avail - n);
    e->ctl_rx_len = avail - n;
    return n;
}

static unsigned sim_ctl_write(struct sim *e, const uint8_t *src, unsigned len)
{
    unsigned accept, i, ready_tick;
    unsigned ci = e->next_resp_cmd;
    if (!len)
        return 0;
    if (ci >= e->ncmds) {
        e->protocol_errors++;
        return 0;
    }
    if (!e->cmds[ci].read_done) {
        e->protocol_errors++;
        return 0;
    }
    ready_tick = e->cmds[ci].read_tick + 1u; /* 1-tick response delay */
    if (e->now < ready_tick)
        return 0;
    accept = len;
    if (e->cfg->ctl_write_budget && accept > e->cfg->ctl_write_budget)
        accept = e->cfg->ctl_write_budget;
    if (e->ctl_tx_len >= e->cfg->ctl_tx_cap) {
        e->backpressure_events++;
        return 0;
    }
    if (accept > e->cfg->ctl_tx_cap - e->ctl_tx_len)
        accept = e->cfg->ctl_tx_cap - e->ctl_tx_len;
    if (!accept) {
        e->backpressure_events++;
        return 0;
    }
    if (accept < len) {
        e->partial_write_calls++;
        e->backpressure_events++; /* FIFO/budget limited partial accept */
    }
    for (i = 0; i < accept; i++) {
        uint8_t want[4];
        bench_resp_bytes(e->cmds[ci].seq, want);
        if (src[i] != want[e->next_resp_byte])
            e->protocol_errors++;
        e->next_resp_byte++;
        if (e->next_resp_byte == 4) {
            e->cmds[ci].done = 1;
            e->cmds[ci].done_tick = e->now;
            e->commands_responded++;
            e->next_resp_cmd++;
            e->next_resp_byte = 0;
            ci = e->next_resp_cmd;
        }
    }
    e->ctl_tx_len += accept;
    e->ctl_tx_bus_bytes += accept;
    return accept;
}

static uint32_t sim_ctl_next_tick(struct sim *e, uint32_t now)
{
    uint32_t next = UINT32_MAX;
    unsigned i;
    if (e->next_resp_cmd < e->ncmds &&
        e->cmds[e->next_resp_cmd].read_done) {
        uint32_t rdy = e->cmds[e->next_resp_cmd].read_tick + 1u;
        if (rdy > now)
            next = umin32(next, rdy);
    }
    if (e->ctl_tx_len > 0 && e->cfg->ctl_tx_drain_per_tick)
        next = umin32(next, now + 1u);
    for (i = 0; i < e->ncmds; i++) {
        struct sim_cmd *c = &e->cmds[i];
        if (!c->enqueued) {
            if (c->inject_tick > now)
                next = umin32(next, c->inject_tick);
            else if (e->ctl_rx_len < 4u) {
                /* fire was just attempted; only cap<4 could block forever */
                next = umin32(next, now + 1u);
            } else {
                next = umin32(next, now); /* readable, caller steps */
            }
            break;
        }
    }
    if (e->ctl_rx_len > 0)
        next = umin32(next, now);
    return next;
}

static uint32_t sim_next_cogs_tick(struct sim *e, uint32_t now)
{
    if (e->cfg->no_transfer || !e->lease_held)
        return UINT32_MAX;
    if (e->recv_fail_pending || e->ev_pending)
        return now;
    if (e->req_pending)
        return now + 1u; /* upload drains in sim_tick */
    if (e->transfer_started && !e->transfer_terminal && !e->fault_fired)
        return e->due_tick > now ? e->due_tick : now + 1u;
    return UINT32_MAX;
}

static void sim_tick(struct sim *e)
{
    const struct bench_scenario_cfg *cfg = e->cfg;
    if (e->ctl_tx_len > 0 && cfg->ctl_tx_drain_per_tick) {
        unsigned d = cfg->ctl_tx_drain_per_tick;
        e->ctl_tx_len = e->ctl_tx_len > d ? e->ctl_tx_len - d : 0;
    }
    sim_ctl_fire(e);

    if (e->req_pending) {
        unsigned rem = e->req_len - e->req_sent;
        unsigned q = cfg->req_write_quantum;
        if (q < rem)
            e->partial_tx_calls++;
        if (q > rem)
            q = rem;
        e->req_sent += q;
        e->bus_tx_bytes += q;
        if (e->req_sent == e->req_len) {
            e->req_pending = 0;
            e->transfer_started = 1;
            e->due_tick = e->now + cfg->first_chunk_delay;
        }
    }

    if (!(e->lease_held && e->transfer_started && !e->transfer_terminal &&
          !e->recv_fail_pending))
        return;
    if (e->due_tick > e->now)
        return;
    if (e->ev_pending) {
        e->cogs_backpressure_stalls++;
        return;
    }
    if (cfg->reset_at_chunk >= 0 && !e->reset_fired &&
        e->chunk_index == (unsigned)cfg->reset_at_chunk) {
        e->reset_fired = 1;
        e->recv_fail_pending = 1;
        e->reset_needs_acquire = 1;
        e->fault_tick = e->now;
        e->fault_onset_set = 1;
        e->due_tick = e->now + 100000u;
        return;
    }
    if (cfg->disconnect_at_chunk >= 0 && !e->disconnect_fired &&
        e->chunk_index == (unsigned)cfg->disconnect_at_chunk) {
        e->disconnect_fired = 1;
        e->fault_tick = e->now;
        e->fault_onset_set = 1;
        e->ev_op = COGS_AQ_ERROR;
        e->ev_payload[0] = 0; /* sock */
        e->ev_payload[1] = (uint8_t)ECONNRESET;
        e->ev_len = 2;
        e->ev_pending = 1;
        e->transfer_terminal = 1;
        e->bus_rx_bytes += 3u + e->ev_len;
        return;
    }
    if (cfg->stall_after_chunks >= 0 &&
        e->chunk_index >= (unsigned)cfg->stall_after_chunks) {
        if (!e->fault_onset_set) {
            e->fault_tick = e->now;
            e->fault_onset_set = 1;
        }
        e->due_tick = e->now + 100000u;
        return;
    }
    if (e->chunk_index < BENCH_NCHUNKS) {
        unsigned base = e->chunk_index * BENCH_CHUNK_BYTES;
        unsigned sz, off, i;
        if (cfg->split_pieces > 1) {
            unsigned p = e->piece_index;
            off = PIECE_OFF[p];
            sz = PIECE_LEN[p];
            e->piece_index++;
            if (e->piece_index >= cfg->split_pieces) {
                e->piece_index = 0;
                e->chunk_index++;
            }
        } else {
            off = 0;
            sz = BENCH_CHUNK_BYTES;
            e->chunk_index++;
        }
        e->ev_op = COGS_AQ_DATA;
        e->ev_payload[0] = 0; /* sock */
        for (i = 0; i < sz; i++)
            e->ev_payload[1 + i] = bench_payload_byte(base + off + i);
        e->ev_len = 1 + sz;
        e->ev_pending = 1;
        e->body_sent += sz;
        e->data_events++;
        e->bus_rx_bytes += 3u + e->ev_len;
        e->due_tick = e->now + cfg->chunk_delay;
    } else {
        e->ev_op = COGS_AQ_HTTP_DONE;
        e->ev_payload[0] = 0;
        e->ev_payload[1] = 0xC8; /* 200 */
        e->ev_payload[2] = 0;
        e->ev_payload[3] = (uint8_t)(BENCH_PAYLOAD_BYTES & 0xFF);
        e->ev_payload[4] = (uint8_t)((BENCH_PAYLOAD_BYTES >> 8) & 0xFF);
        e->ev_payload[5] = 0;
        e->ev_payload[6] = 0;
        e->ev_len = 7;
        e->ev_pending = 1;
        e->transfer_terminal = 1;
        e->bus_rx_bytes += 3u + e->ev_len;
    }
}

static void sim_advance_to(struct sim *e, uint32_t target)
{
    if (target > e->now + BENCH_MAX_TICKS + 1000u)
        target = e->now + BENCH_MAX_TICKS + 1000u;
    while (e->now < target) {
        e->now++;
        sim_tick(e);
    }
}

static void sim_init(struct sim *e, unsigned scenario, unsigned variant,
                     unsigned trial)
{
    unsigned i;
    memset(e, 0, sizeof *e);
    e->cfg = bench_scenario_cfg(scenario);
    e->scenario = scenario;
    e->variant = variant;
    e->trial = trial;
    e->ncmds = e->cfg->n_controls;
    for (i = 0; i < e->ncmds; i++) {
        e->cmds[i].seq = (uint16_t)i;
        e->cmds[i].inject_tick =
            e->cfg->ctl_first_tick + i * e->cfg->ctl_step_ticks;
    }
    e->alloc_start = g_alloc_calls;
    e->free_start = g_free_calls;
    sim_ctl_fire(e);
}

static int sim_acquire(void *ctx)
{
    struct sim *e = (struct sim *)ctx;
    if (e->lease_held) {
        errno = EBUSY;
        return -1;
    }
    e->lease_held = 1;
    e->lease_acquires++;
    if (e->reset_needs_acquire) {
        e->req_pending = 0;
        e->req_sent = 0;
        e->transfer_started = 0;
        e->transfer_terminal = 0;
        e->ev_pending = 0;
        e->recv_fail_pending = 0;
        e->chunk_index = 0;
        e->piece_index = 0;
        e->body_sent = 0;
        e->due_tick = 0;
        e->reset_needs_acquire = 0;
    }
    return 0;
}

static void sim_release(void *ctx)
{
    struct sim *e = (struct sim *)ctx;
    if (!e->lease_held) {
        e->protocol_errors++;
        return;
    }
    e->lease_held = 0;
    e->lease_releases++;
    e->final_release_tick = e->now;
}

static int sim_send(void *ctx, const unsigned char *frame, unsigned len)
{
    struct sim *e = (struct sim *)ctx;
    if (!e->lease_held) {
        errno = ENODEV;
        return -1;
    }
    if (!frame || len < 3 || len > sizeof e->req_buf) {
        errno = EINVAL;
        return -1;
    }
    if ((unsigned)(frame[1] | (frame[2] << 8)) != len - 3u) {
        errno = EINVAL;
        return -1;
    }
    memcpy(e->req_buf, frame, len);
    e->req_len = len;
    e->req_sent = 0;
    e->req_pending = 1;
    e->transfer_started = 0;
    e->transfer_terminal = 0;
    e->ev_pending = 0;
    e->recv_fail_pending = 0;
    e->chunk_index = 0;
    e->piece_index = 0;
    e->body_sent = 0;
    e->due_tick = 0;
    e->req_attempts++;
    return 0;
}

static int sim_recv(void *ctx, unsigned char *payload, unsigned cap,
                    unsigned *len, unsigned char *op)
{
    struct sim *e = (struct sim *)ctx;
    if (!e->lease_held) {
        errno = ENODEV;
        return -1;
    }
    if (e->recv_fail_pending) {
        e->recv_fail_pending = 0;
        errno = ECONNRESET;
        return -1;
    }
    if (!e->ev_pending)
        return 0;
    *op = e->ev_op;
    *len = e->ev_len > cap ? cap : e->ev_len;
    memcpy(payload, e->ev_payload, *len);
    e->ev_pending = 0;
    return 1;
}

static unsigned long sim_now(void *ctx)
{
    return ((struct sim *)ctx)->now;
}

static const struct cogs_aq_xport XPORT = {
    sim_acquire, sim_release, sim_send, sim_recv, sim_now
};

/* ---- fake host kernel for pthread_wait.c (PTHREAD_HOST_SIM) ---- */
int maux_tick(struct maux_tickinfo *out)
{
    struct sim *e = g_sim;
    out->mode = 1;
    out->ticks = e ? (unsigned long)e->now : 0;
    return 0;
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    struct sim *e = g_sim;
    uint32_t d = (uint32_t)deadline;
    int nonblock;
    uint32_t target;
    e->fake_poll_calls++;
    nonblock = d && (int32_t)(e->now - d) >= 0;
    sim_ctl_fire(e);
    if ((mask & (1u << BENCH_CTL_FD)) && sim_ctl_readable_now(e))
        return (int)(mask & (1u << BENCH_CTL_FD));
    if (nonblock)
        return 0;
    target = d ? d : UINT32_MAX;
    if (mask & (1u << BENCH_CTL_FD)) {
        uint32_t ct = sim_ctl_next_tick(e, e->now);
        if (ct != UINT32_MAX)
            target = umin32(target, ct);
    }
    if (target == UINT32_MAX)
        return 0;
    if (target <= e->now)
        target = e->now + 1u;
    e->idle_sleep_calls++;
    e->idle_advances++;
    sim_advance_to(e, target);
    sim_ctl_fire(e);
    if ((mask & (1u << BENCH_CTL_FD)) && sim_ctl_readable_now(e))
        return (int)(mask & (1u << BENCH_CTL_FD));
    return 0;
}

/* ---- interactive control client (sync + event loop) ---- */
struct ctl_client {
    uint8_t rxb[32];
    unsigned rxn;
    uint8_t txb[16];
    unsigned txn;
    int bad;
};

static int ctl_client_step(struct sim *e, struct ctl_client *c)
{
    int progress = 0;
    if (c->txn > 0) {
        unsigned n = sim_ctl_write(e, c->txb, c->txn);
        if (n > 0) {
            memmove(c->txb, c->txb + n, c->txn - n);
            c->txn -= n;
            progress = 1;
        }
    }
    if (c->txn == 0) {
        /* First consume any already-buffered complete line. */
        unsigned i, nl = 0;
        int have = 0;
        for (i = 0; i < c->rxn; i++) {
            if (c->rxb[i] == '\n') {
                nl = i + 1;
                have = 1;
                break;
            }
        }
        if (have) {
            if (nl == 4 && c->rxb[0] == 'C' &&
                c->rxb[1] >= '0' && c->rxb[1] <= '9' &&
                c->rxb[2] >= '0' && c->rxb[2] <= '9' &&
                c->rxb[3] == '\n') {
                unsigned seq = (unsigned)(c->rxb[1] - '0') * 10u +
                               (unsigned)(c->rxb[2] - '0');
                bench_resp_bytes(seq, c->txb);
                c->txn = 4;
            } else {
                c->bad = 1;
            }
            memmove(c->rxb, c->rxb + nl, c->rxn - nl);
            c->rxn -= nl;
            progress = 1;
        } else if (c->rxn < sizeof c->rxb) {
            unsigned n = sim_ctl_read(e, c->rxb + c->rxn,
                                      (unsigned)(sizeof c->rxb - c->rxn));
            if (n > 0) {
                c->rxn += n;
                progress = 1;
            }
        }
    }
    return progress;
}

/* ---- shared CoGS transfer client state ---- */
#define TERM_NONE 0
#define TERM_OK 1
#define TERM_TIMEOUT 2
#define TERM_DISCONNECT 3
#define TERM_ERROR_EVT 4
#define TERM_POLL_ERR 5
#define TERM_RESET_FAIL 6
#define TERM_OPEN_FAIL 7
#define TERM_BADBODY 8
#define TERM_PROTO 9
#define TERM_HANG 10

struct xfer {
    struct cogs_aq aq;
    uint8_t payload[BENCH_PAYLOAD_BYTES];
    unsigned got;
    int payload_ok;
    int terminal;
    int err_code;
    unsigned attempts, retries;
    int has_done;
    unsigned status;
    unsigned long total;
    uint32_t done_tick;
    uint32_t recovered_tick;
    int closed;
};

static int xfer_open_submit(struct xfer *t, struct sim *e)
{
    static const uint8_t req[BENCH_REQ_LEN] = {'G', 'E', 'T', ' ', '4', '0', '9', '6'};
    unsigned timeout_ms = e->cfg->timeout_ticks * 17u;
    int r;
    memset(t, 0, sizeof *t);
    t->payload_ok = 1;
    if (cogs_aq_open(&t->aq, &XPORT, e) != 0) {
        t->terminal = TERM_OPEN_FAIL;
        t->err_code = errno;
        return -1;
    }
    t->attempts = 1;
    r = cogs_aq_submit(&t->aq, 0x20, COGS_AQ_HTTP_DONE, req, BENCH_REQ_LEN,
                       timeout_ms);
    if (r != 0) {
        t->terminal = TERM_OPEN_FAIL;
        t->err_code = errno;
        cogs_aq_close(&t->aq);
        return -1;
    }
    return 0;
}

static int xfer_submit_again(struct xfer *t, struct sim *e)
{
    static const uint8_t req[BENCH_REQ_LEN] = {'G', 'E', 'T', ' ', '4', '0', '9', '6'};
    unsigned timeout_ms = e->cfg->timeout_ticks * 17u;
    int r = cogs_aq_submit(&t->aq, 0x20, COGS_AQ_HTTP_DONE, req, BENCH_REQ_LEN,
                           timeout_ms);
    if (r != 0) {
        t->terminal = TERM_RESET_FAIL;
        t->err_code = errno;
        return -1;
    }
    return 0;
}

static int xfer_reset_retry(struct xfer *t, struct sim *e)
{
    if (!(scenario_is_reset(e) && t->retries == 0 && e->reset_fired))
        return 0;
    t->retries++;
    if (cogs_aq_reset(&t->aq) != 0) {
        t->terminal = TERM_RESET_FAIL;
        t->err_code = errno;
        return -1;
    }
    t->got = 0;
    t->payload_ok = 1;
    t->has_done = 0;
    t->status = 0;
    t->total = 0;
    t->terminal = TERM_NONE;
    t->attempts++;
    if (xfer_submit_again(t, e) != 0)
        return -1;
    return 1;
}

/* Returns: 0 = no terminal (maybe progress), 1 = terminal, 2 = DATA/reset
 * progress while still pending. */
static int xfer_step_poll(struct xfer *t, struct sim *e)
{
    struct cogs_aq_event ev;
    int r;
    const uint8_t *p;
    e->cogs_poll_calls++;
    r = cogs_aq_poll(&t->aq, &ev);
    if (r < 0) {
        int er = errno;
        int rr = xfer_reset_retry(t, e);
        if (rr > 0)
            return 2;
        if (rr < 0 || t->terminal)
            return 1;
        t->terminal = scenario_is_reset(e) ? TERM_RESET_FAIL : TERM_POLL_ERR;
        t->err_code = er;
        return 1;
    }
    if (r == 0)
        return 0;
    p = cogs_aq_payload(&t->aq);
    if (ev.kind == COGS_AQ_DATA) {
        unsigned n, i;
        if (ev.len < 1 || p[0] != 0) {
            t->terminal = TERM_PROTO;
            t->err_code = EIO;
            return 1;
        }
        n = (unsigned)ev.len - 1u;
        if (t->got + n > BENCH_PAYLOAD_BYTES || n > BENCH_CHUNK_BYTES) {
            t->terminal = TERM_PROTO;
            t->err_code = EMSGSIZE;
            return 1;
        }
        for (i = 0; i < n; i++) {
            uint8_t b = p[1 + i];
            if (b != bench_payload_byte(t->got + i))
                t->payload_ok = 0;
            t->payload[t->got + i] = b;
        }
        t->got += n;
        return 2;
    }
    if (ev.kind == COGS_AQ_HTTP_DONE) {
        unsigned status = 0;
        unsigned long total = 0;
        if (ev.len >= 7) {
            status = (unsigned)p[1] | ((unsigned)p[2] << 8);
            total = (unsigned long)p[3] | ((unsigned long)p[4] << 8) |
                    ((unsigned long)p[5] << 16) |
                    ((unsigned long)p[6] << 24);
        }
        t->has_done = 1;
        t->status = status;
        t->total = total;
        if (ev.len < 7 || status != 200 || total != t->got ||
            total != BENCH_PAYLOAD_BYTES || t->got != BENCH_PAYLOAD_BYTES ||
            !t->payload_ok) {
            t->terminal = TERM_BADBODY;
            t->err_code = EIO;
            return 1;
        }
        t->terminal = TERM_OK;
        t->done_tick = e->now;
        e->transfer_end_tick = e->now;
        return 1;
    }
    if (ev.kind == COGS_AQ_ERROR) {
        t->err_code = ev.card_err ? ev.card_err : ECONNRESET;
        t->terminal = scenario_is_disconnect(e) ? TERM_DISCONNECT
                                                 : TERM_ERROR_EVT;
        e->transfer_end_tick = e->now;
        return 1;
    }
    if (ev.kind == COGS_AQ_TIMEOUT) {
        t->err_code = ETIMEDOUT;
        t->terminal = TERM_TIMEOUT;
        e->transfer_end_tick = e->now;
        return 1;
    }
    t->terminal = TERM_PROTO;
    t->err_code = EIO;
    return 1;
}

static void xfer_finalize(struct xfer *t, struct sim *e)
{
    if (t->closed)
        return;
    if (!e->transfer_end_tick)
        e->transfer_end_tick = e->now;
    cogs_aq_close(&t->aq);
    t->closed = 1;
    t->recovered_tick = e->now;
}

static void sim_ctl_open(struct sim *e)
{
    if (e->ctl_fd_open)
        e->protocol_errors++;
    e->ctl_fd_open = 1;
    e->ctl_opens++;
}

static void sim_ctl_close(struct sim *e)
{
    if (!e->ctl_fd_open)
        e->protocol_errors++;
    e->ctl_fd_open = 0;
    e->ctl_closes++;
}

/* ---- trial result / aggregation ---- */
struct trial_result {
    unsigned scenario, variant;
    int terminal;
    int err_code;
    unsigned got;
    int byte_exact;
    int payload_ok;
    unsigned attempts, retries;
    uint32_t sim_ticks;
    uint32_t transfer_end_tick;
    uint32_t fault_tick;
    uint32_t recovered_tick;
    unsigned recovery_ticks;
    unsigned long bus_tx, bus_rx, ctl_rx, ctl_tx;
    unsigned long partial_tx, partial_rx, partial_write;
    unsigned long backpressure, cogs_stalls;
    unsigned long data_events;
    unsigned long idle_sleeps, idle_advances, cogs_polls;
    unsigned long protocol_errors;
    unsigned cmds_expected, cmds_responded;
    unsigned cmds_before_transfer_end;
    unsigned served_during_transfer;
    unsigned latency_count;
    unsigned latencies[BENCH_MAX_CMDS];
    int lease_held, ctl_fd_open;
    unsigned lease_acquires, lease_releases;
    unsigned ctl_opens, ctl_closes;
    unsigned long heap_alloc, heap_free;
    long heap_outstanding;
};

static const char *terminal_name(int terminal)
{
    switch (terminal) {
    case TERM_OK: return "ok";
    case TERM_TIMEOUT: return "timeout";
    case TERM_DISCONNECT: return "disconnect";
    case TERM_ERROR_EVT: return "error_event";
    case TERM_POLL_ERR: return "poll_error";
    case TERM_RESET_FAIL: return "reset_fail";
    case TERM_OPEN_FAIL: return "open_fail";
    case TERM_BADBODY: return "bad_body";
    case TERM_PROTO: return "protocol_error";
    case TERM_HANG: return "hang";
    default: return "none";
    }
}

static const char *outcome_name(const struct sim *e, const struct xfer *t)
{
    if (e->cfg->no_transfer)
        return "no_transfer";
    if (t->terminal == TERM_OK)
        return t->retries ? "reset_recovered" : "ok";
    return terminal_name(t->terminal);
}

static void fill_trial_result(struct trial_result *tr, struct sim *e,
                              struct xfer *t)
{
    const struct bench_scenario_cfg *cfg = e->cfg;
    unsigned i;
    memset(tr, 0, sizeof *tr);
    tr->scenario = e->scenario;
    tr->variant = e->variant;
    tr->terminal = cfg->no_transfer ? TERM_NONE : t->terminal;
    tr->err_code = t->err_code;
    tr->got = cfg->no_transfer ? 0 : t->got;
    tr->payload_ok = cfg->no_transfer ? 1 : t->payload_ok;
    tr->byte_exact = cfg->no_transfer ? 1 :
        (t->got == BENCH_PAYLOAD_BYTES && t->payload_ok &&
         t->terminal == TERM_OK);
    tr->attempts = t->attempts;
    tr->retries = t->retries;
    tr->sim_ticks = e->now;
    tr->transfer_end_tick = e->transfer_end_tick;
    tr->fault_tick = e->fault_tick;
    tr->recovered_tick = t->recovered_tick ? t->recovered_tick
                                            : e->final_release_tick;
    if (cfg->fault_kind[0] != 'n' && e->fault_onset_set &&
        tr->recovered_tick >= e->fault_tick)
        tr->recovery_ticks = tr->recovered_tick - e->fault_tick;
    tr->bus_tx = e->bus_tx_bytes;
    tr->bus_rx = e->bus_rx_bytes;
    tr->ctl_rx = e->ctl_rx_bus_bytes;
    tr->ctl_tx = e->ctl_tx_bus_bytes;
    tr->partial_tx = e->partial_tx_calls;
    tr->partial_rx = e->partial_rx_calls;
    tr->partial_write = e->partial_write_calls;
    tr->backpressure = e->backpressure_events;
    tr->cogs_stalls = e->cogs_backpressure_stalls;
    tr->data_events = e->data_events;
    tr->idle_sleeps = e->idle_sleep_calls;
    tr->idle_advances = e->idle_advances;
    tr->cogs_polls = e->cogs_poll_calls;
    tr->protocol_errors = e->protocol_errors;
    tr->cmds_expected = e->ncmds;
    tr->cmds_responded = e->commands_responded;
    for (i = 0; i < e->ncmds; i++) {
        struct sim_cmd *c = &e->cmds[i];
        if (c->done) {
            tr->latencies[tr->latency_count++] = c->done_tick - c->inject_tick;
            if (cfg->no_transfer ? 0 :
                (c->inject_tick <= e->transfer_end_tick &&
                 c->done_tick <= e->transfer_end_tick))
                tr->served_during_transfer++;
        }
        if (!cfg->no_transfer && c->inject_tick <= e->transfer_end_tick)
            tr->cmds_before_transfer_end++;
    }
    tr->lease_held = e->lease_held;
    tr->lease_acquires = e->lease_acquires;
    tr->lease_releases = e->lease_releases;
    tr->ctl_fd_open = e->ctl_fd_open;
    tr->ctl_opens = e->ctl_opens;
    tr->ctl_closes = e->ctl_closes;
    tr->heap_alloc = g_alloc_calls - e->alloc_start;
    tr->heap_free = g_free_calls - e->free_start;
    tr->heap_outstanding = (long)(tr->heap_alloc - tr->heap_free);
}

/* ---- variant: synchronous blocking ---- */
static void run_sync(struct sim *e, struct trial_result *tr)
{
    struct xfer t;
    struct ctl_client ctl;
    memset(&t, 0, sizeof t);
    memset(&ctl, 0, sizeof ctl);
    e->variant = BENCH_VARIANT_SYNC;
    sim_ctl_open(e);
    if (!e->cfg->no_transfer) {
        if (xfer_open_submit(&t, e) != 0) {
            t.recovered_tick = e->now;
            t.closed = 1;
        } else {
            while (!t.terminal) {
                int step = xfer_step_poll(&t, e);
                if (step == 1)
                    break;
                if (t.terminal)
                    break;
                {
                    uint32_t wake = UINT32_MAX;
                    uint32_t ct = sim_next_cogs_tick(e, e->now);
                    if (ct != UINT32_MAX)
                        wake = umin32(wake, ct);
                    if (t.aq.timed && t.aq.deadline)
                        wake = umin32(wake, (uint32_t)t.aq.deadline);
                    if (wake == UINT32_MAX || wake > BENCH_MAX_TICKS * 2u) {
                        t.terminal = TERM_HANG;
                        t.err_code = ETIMEDOUT;
                        break;
                    }
                    if (wake <= e->now)
                        wake = e->now + 1u;
                    e->idle_sleep_calls++;
                    e->idle_advances++;
                    sim_advance_to(e, wake);
                }
            }
            xfer_finalize(&t, e);
        }
    }
    while (e->commands_responded < e->ncmds) {
        if (ctl_client_step(e, &ctl))
            continue;
        {
            uint32_t wake = sim_ctl_next_tick(e, e->now);
            if (wake == UINT32_MAX || wake > BENCH_MAX_TICKS * 2u)
                break;
            if (wake <= e->now)
                wake = e->now + 1u;
            e->idle_sleep_calls++;
            e->idle_advances++;
            sim_advance_to(e, wake);
        }
    }
    if (ctl.bad)
        e->protocol_errors++;
    sim_ctl_close(e);
    fill_trial_result(tr, e, &t);
}

/* ---- variant: Variant B direct event loop ---- */
static void run_event(struct sim *e, struct trial_result *tr)
{
    struct xfer t;
    struct ctl_client ctl;
    memset(&t, 0, sizeof t);
    memset(&ctl, 0, sizeof ctl);
    e->variant = BENCH_VARIANT_EVENT;
    sim_ctl_open(e);
    if (!e->cfg->no_transfer) {
        if (xfer_open_submit(&t, e) != 0) {
            t.recovered_tick = e->now;
            t.closed = 1;
        }
    }
    for (;;) {
        int progress = 0;
        if (!e->cfg->no_transfer && !t.closed) {
            if (t.terminal) {
                xfer_finalize(&t, e);
                progress = 1;
            } else {
                int step = xfer_step_poll(&t, e);
                if (step != 0)
                    progress = 1;
                if (t.terminal) {
                    xfer_finalize(&t, e);
                    progress = 1;
                }
            }
        }
        if (ctl_client_step(e, &ctl))
            progress = 1;
        if ((e->cfg->no_transfer || t.closed) &&
            e->commands_responded == e->ncmds)
            break;
        if (progress)
            continue;
        {
            uint32_t wake = UINT32_MAX;
            if (!e->cfg->no_transfer && !t.closed) {
                if (t.aq.timed && t.aq.deadline)
                    wake = umin32(wake, (uint32_t)t.aq.deadline);
                {
                    uint32_t ct = sim_next_cogs_tick(e, e->now);
                    if (ct != UINT32_MAX)
                        wake = umin32(wake, ct);
                }
            }
            {
                uint32_t cw = sim_ctl_next_tick(e, e->now);
                if (cw != UINT32_MAX)
                    wake = umin32(wake, cw);
            }
            if (wake == UINT32_MAX || wake > BENCH_MAX_TICKS * 2u) {
                if (!e->cfg->no_transfer && !t.closed) {
                    t.terminal = TERM_HANG;
                    t.err_code = ETIMEDOUT;
                    xfer_finalize(&t, e);
                }
                break;
            }
            if (wake <= e->now)
                wake = e->now + 1u;
            e->idle_sleep_calls++;
            e->idle_advances++;
            sim_advance_to(e, wake);
        }
    }
    if (ctl.bad)
        e->protocol_errors++;
    sim_ctl_close(e);
    fill_trial_result(tr, e, &t);
}

/* ---- variant: cooperative fibers using libmaux_wait.a semantics ---- */
struct fiber_ctx {
    struct sim *e;
    struct xfer t;
    struct ctl_client ctl;
    volatile int transfer_done;
    volatile int ctl_done;
    volatile int cancel;
};

static int fiber_transfer_probe(void *arg)
{
    struct fiber_ctx *fc = (struct fiber_ctx *)arg;
    struct sim *e = fc->e;
    if (fc->cancel) {
        if (!fc->t.terminal)
            fc->t.terminal = TERM_HANG;
        return 1;
    }
    (void)xfer_step_poll(&fc->t, e);
    if (fc->t.terminal)
        return 1;
    return 0;
}

static void *fiber_transfer_worker(void *arg)
{
    struct fiber_ctx *fc = (struct fiber_ctx *)arg;
    struct sim *e = fc->e;
    struct xfer *t = &fc->t;
    if (e->cfg->no_transfer) {
        fc->transfer_done = 1;
        return NULL;
    }
    if (xfer_open_submit(t, e) != 0) {
        t->recovered_tick = e->now;
        t->closed = 1;
        fc->transfer_done = 1;
        return NULL;
    }
    while (!t->terminal && !fc->cancel) {
        uint32_t timeout_ticks = 1000;
        int r;
        if (t->aq.timed && t->aq.deadline) {
            int32_t rem = (int32_t)((uint32_t)t->aq.deadline - (uint32_t)e->now);
            if (rem <= 0) {
                (void)xfer_step_poll(t, e);
                if (!t->terminal) {
                    t->terminal = TERM_TIMEOUT;
                    t->err_code = ETIMEDOUT;
                    e->transfer_end_tick = e->now;
                }
                break;
            }
            timeout_ticks = (uint32_t)rem;
        }
        r = pthread_wait_probe(fiber_transfer_probe, fc, 1, timeout_ticks);
        if (r == 1) {
            if (t->terminal)
                break;
            continue;
        }
        if (r == 0) {
            if (!t->terminal) {
                (void)xfer_step_poll(t, e);
                if (!t->terminal) {
                    t->terminal = TERM_TIMEOUT;
                    t->err_code = ETIMEDOUT;
                    e->transfer_end_tick = e->now;
                }
            }
            break;
        }
        if (!t->terminal) {
            t->terminal = TERM_POLL_ERR;
            t->err_code = errno;
            e->transfer_end_tick = e->now;
        }
        break;
    }
    xfer_finalize(t, e);
    fc->transfer_done = 1;
    return NULL;
}

static int fiber_ctl_probe(void *arg)
{
    struct fiber_ctx *fc = (struct fiber_ctx *)arg;
    struct sim *e = fc->e;
    if (fc->cancel)
        return 1;
    (void)ctl_client_step(e, &fc->ctl);
    return fc->ctl.txn == 0 ? 1 : 0;
}

static void *fiber_control_worker(void *arg)
{
    struct fiber_ctx *fc = (struct fiber_ctx *)arg;
    struct sim *e = fc->e;
    while (e->commands_responded < e->ncmds && !fc->cancel) {
        if (ctl_client_step(e, &fc->ctl)) {
            if (e->commands_responded >= e->ncmds && fc->ctl.txn == 0)
                break;
            pthread_yield();
            continue;
        }
        if (fc->ctl.txn > 0) {
            int r = pthread_wait_probe(fiber_ctl_probe, fc, 1, 100);
            if (r < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            continue;
        }
        {
            uint32_t wait = 1;
            unsigned i;
            for (i = 0; i < e->ncmds; i++) {
                if (!e->cmds[i].enqueued) {
                    uint32_t nt = e->cmds[i].inject_tick;
                    wait = nt > e->now ? nt - e->now : 1;
                    if (wait > 20)
                        wait = 20;
                    break;
                }
            }
            {
                int r = pthread_wait_fd(BENCH_CTL_FD, PTHREAD_WAIT_IN, wait);
                if (r < 0 && errno != EINTR)
                    break;
            }
        }
    }
    fc->ctl_done = 1;
    return NULL;
}

static int fiber_done_probe(void *arg)
{
    struct fiber_ctx *fc = (struct fiber_ctx *)arg;
    return (fc->transfer_done && fc->ctl_done) ? 1 : 0;
}

static void run_fiber(struct sim *e, struct trial_result *tr)
{
    static struct fiber_ctx fc;
    pthread_t tt, ct;
    int have_tt = 0, have_ct = 0;
    memset(&fc, 0, sizeof fc);
    fc.e = e;
    g_sim = e;
    e->variant = BENCH_VARIANT_FIBER;
    sim_ctl_open(e);
    if (pthread_create(&tt, NULL, fiber_transfer_worker, &fc) == 0)
        have_tt = 1;
    if (pthread_create(&ct, NULL, fiber_control_worker, &fc) == 0)
        have_ct = 1;
    if (!have_tt || !have_ct) {
        fc.cancel = 1;
        fc.t.terminal = TERM_HANG;
        fc.t.err_code = ENOMEM;
    } else {
        int r = pthread_wait_probe(fiber_done_probe, &fc, 1, BENCH_MAX_TICKS);
        if (r != 1) {
            fc.cancel = 1;
            pthread_wait_kick();
            {
                int spins = 0;
                while (!(fc.transfer_done && fc.ctl_done) && spins++ < 10000)
                    pthread_yield();
            }
            if (!fc.t.terminal) {
                fc.t.terminal = TERM_HANG;
                fc.t.err_code = ETIMEDOUT;
                xfer_finalize(&fc.t, e);
            }
        }
    }
    if (have_tt)
        pthread_join(tt, NULL);
    if (have_ct)
        pthread_join(ct, NULL);
    if (!e->cfg->no_transfer && fc.t.closed == 0 && fc.t.terminal)
        xfer_finalize(&fc.t, e);
    if (fc.ctl.bad)
        e->protocol_errors++;
    sim_ctl_close(e);
    fill_trial_result(tr, e, &fc.t);
}

/* ---- verify and aggregate 5 repeated trials ---- */
struct agg_result {
    struct trial_result first;
    int deterministic;
    int functional_pass;
    int trials;
    unsigned sample_count;
    int p50, p95, maxlat;
    double sum_lat;
    unsigned served_during;
    unsigned cmds_before_end;
    int blocks_interactive;
    int blocks_agg; /* all trials agree */
    int fairness_ok;
    int no_spin;
    unsigned long total_ctrl_bytes;
};

static void sort_uint(unsigned *a, unsigned n)
{
    unsigned i, j;
    for (i = 1; i < n; i++) {
        unsigned v = a[i];
        j = i;
        while (j > 0 && a[j - 1] > v) {
            a[j] = a[j - 1];
            j--;
        }
        a[j] = v;
    }
}

static int verify_trial(const struct trial_result *tr, const char * *why)
{
    static const struct bench_scenario_cfg *cfg;
    cfg = bench_scenario_cfg(tr->scenario);
    if (tr->protocol_errors) { *why = "protocol_errors"; return 0; }
    if (tr->lease_held || tr->lease_acquires != tr->lease_releases) {
        *why = "lease_leak";
        return 0;
    }
    if (tr->ctl_fd_open || tr->ctl_opens != tr->ctl_closes) {
        *why = "ctl_fd_leak";
        return 0;
    }
    if (tr->heap_outstanding != 0) { *why = "heap_leak"; return 0; }
    if (tr->cmds_responded != tr->cmds_expected) {
        *why = "control_incomplete";
        return 0;
    }
    if (cfg->no_transfer) {
        if (tr->cmds_expected && tr->latency_count != tr->cmds_expected) {
            *why = "no_load_samples";
            return 0;
        }
        return 1;
    }
    if (tr->scenario == BENCH_SCEN_SINGLE ||
        tr->scenario == BENCH_SCEN_SLOW ||
        tr->scenario == BENCH_SCEN_PARTIAL ||
        tr->scenario == BENCH_SCEN_BACKPRESSURE ||
        tr->scenario == BENCH_SCEN_CONCURRENT) {
        if (tr->terminal != TERM_OK || !tr->byte_exact) {
            *why = "transfer_not_byte_exact";
            return 0;
        }
    }
    if (tr->scenario == BENCH_SCEN_RESET) {
        if (tr->terminal != TERM_OK || !tr->byte_exact ||
            tr->retries != 1 || tr->attempts != 2) {
            *why = "reset_retry_failed";
            return 0;
        }
        if (tr->recovery_ticks > cfg->recovery_bound_ticks) {
            *why = "reset_recovery_bound";
            return 0;
        }
    }
    if (tr->scenario == BENCH_SCEN_DISCONNECT) {
        if (tr->terminal != TERM_DISCONNECT || tr->byte_exact ||
            !tr->payload_ok) {
            *why = "disconnect_outcome";
            return 0;
        }
        if (tr->recovery_ticks > cfg->recovery_bound_ticks) {
            *why = "disconnect_recovery_bound";
            return 0;
        }
    }
    if (tr->scenario == BENCH_SCEN_TIMEOUT) {
        if (tr->terminal != TERM_TIMEOUT || tr->byte_exact ||
            !tr->payload_ok) {
            *why = "timeout_outcome";
            return 0;
        }
        if (tr->recovery_ticks > cfg->recovery_bound_ticks) {
            *why = "timeout_recovery_bound";
            return 0;
        }
    }
    if (tr->scenario == BENCH_SCEN_PARTIAL) {
        if (tr->partial_tx == 0 || tr->partial_rx == 0 ||
            tr->partial_write == 0 || tr->data_events <= BENCH_NCHUNKS) {
            *why = "partial_io_not_exercised";
            return 0;
        }
    }
    if (tr->scenario == BENCH_SCEN_BACKPRESSURE) {
        if (tr->backpressure == 0 || tr->partial_write == 0) {
            *why = "backpressure_not_exercised";
            return 0;
        }
    }
    if (tr->cmds_expected > 0) {
        if (tr->variant == BENCH_VARIANT_SYNC) {
            if (tr->served_during_transfer != 0) {
                *why = "sync_unexpected_concurrency";
                return 0;
            }
        } else {
            if (tr->cmds_before_transfer_end > 0 &&
                tr->served_during_transfer == 0) {
                *why = "event_or_fiber_starved_control";
                return 0;
            }
            if (tr->latency_count != tr->cmds_expected) {
                *why = "latency_samples";
                return 0;
            }
        }
    }
    if (tr->idle_sleeps == 0) {
        /* Every scenario spans simulated time and must idle-sleep. */
        *why = "busy_spin_no_idle_sleep";
        return 0;
    }
    return 1;
}

static void aggregate(struct agg_result *ag, struct trial_result trials[],
                      unsigned n, const char * *why)
{
    unsigned i;
    unsigned samples[BENCH_TRIALS * BENCH_MAX_CMDS];
    unsigned ns = 0;
    unsigned long sumlat = 0;
    struct trial_result *f = &trials[0];
    memset(ag, 0, sizeof *ag);
    ag->first = *f;
    ag->trials = (int)n;
    ag->deterministic = 1;
    ag->functional_pass = 1;
    ag->blocks_agg = 1;
    for (i = 0; i < n; i++) {
        unsigned j;
        const struct trial_result *t = &trials[i];
        if (!verify_trial(t, why)) {
            ag->functional_pass = 0;
            return;
        }
        if (t->got != f->got || t->terminal != f->terminal ||
            t->sim_ticks != f->sim_ticks ||
            t->transfer_end_tick != f->transfer_end_tick ||
            t->recovery_ticks != f->recovery_ticks ||
            t->bus_tx != f->bus_tx || t->bus_rx != f->bus_rx ||
            t->cmds_responded != f->cmds_responded ||
            t->latency_count != f->latency_count ||
            t->served_during_transfer != f->served_during_transfer ||
            t->cmds_before_transfer_end != f->cmds_before_transfer_end) {
            ag->deterministic = 0;
        }
        for (j = 0; j < t->latency_count; j++) {
            if (ns < BENCH_TRIALS * BENCH_MAX_CMDS) {
                samples[ns++] = t->latencies[j];
                sumlat += t->latencies[j];
            }
        }
        if (t->served_during_transfer)
            ag->served_during += t->served_during_transfer;
        ag->cmds_before_end += t->cmds_before_transfer_end;
        {
            int blk = (!bench_scenario_cfg(t->scenario)->no_transfer &&
                       t->cmds_before_transfer_end > 0 &&
                       t->served_during_transfer == 0);
            if (i == 0)
                ag->blocks_interactive = blk;
            else if (blk != ag->blocks_interactive)
                ag->blocks_interactive = -1;
        }
    }
    if (!ag->functional_pass)
        return;
    if (!ag->deterministic) {
        *why = "non_deterministic_trials";
        ag->functional_pass = 0;
        return;
    }
    ag->sample_count = ns;
    if (ns) {
        sort_uint(samples, ns);
        ag->sum_lat = (double)sumlat;
        ag->p50 = (int)samples[(ns * 50u + 99u) / 100u - 1u];
        ag->p95 = (int)samples[(ns * 95u + 99u) / 100u - 1u];
        ag->maxlat = (int)samples[ns - 1];
    }
    ag->no_spin = ag->first.idle_sleeps > 0;
    ag->fairness_ok = 1;
    if (ag->first.variant != BENCH_VARIANT_SYNC && ag->sample_count > 0 &&
        ag->cmds_before_end > 0 && ag->served_during == 0)
        ag->fairness_ok = 0;
}

static const char *variant_name(unsigned v)
{
    return v == BENCH_VARIANT_SYNC ? "sync" :
           v == BENCH_VARIANT_EVENT ? "event_loop" : "fiber";
}

int main(int argc, char **argv)
{
    static struct trial_result trials[BENCH_SCEN_COUNT][BENCH_VARIANT_COUNT][BENCH_TRIALS];
    static struct agg_result aggs[BENCH_SCEN_COUNT][BENCH_VARIANT_COUNT];
    const char *json_path = NULL;
    unsigned s, v, t;
    int failures = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--json") && i + 1 < argc)
            json_path = argv[++i];
        else {
            fprintf(stderr, "usage: %s [--json FILE]\n", argv[0]);
            return 2;
        }
    }
    for (s = 0; s < BENCH_SCEN_COUNT; s++) {
        for (v = 0; v < BENCH_VARIANT_COUNT; v++) {
            for (t = 0; t < BENCH_TRIALS; t++) {
                static struct sim env;
                memset(&env, 0, sizeof env);
                /* run_fiber uses a static fiber context; each trial resets it */
                sim_init(&env, s, v, t);
                /* sim_init resets the env but not counters from wrappers */
                env.alloc_start = g_alloc_calls;
                env.free_start = g_free_calls;
                if (v == BENCH_VARIANT_SYNC)
                    run_sync(&env, &trials[s][v][t]);
                else if (v == BENCH_VARIANT_EVENT)
                    run_event(&env, &trials[s][v][t]);
                else
                    run_fiber(&env, &trials[s][v][t]);
            }
            {
                const char *why = "";
                aggregate(&aggs[s][v], trials[s][v], BENCH_TRIALS, &why);
                if (!aggs[s][v].functional_pass) {
                    fprintf(stderr, "FAIL scenario=%s variant=%s trial=%u: %s\n",
                            bench_scenario_cfg(s)->name, variant_name(v),
                            aggs[s][v].trials, why);
                    failures++;
                }
            }
        }
    }
    printf("A2-4166 HOST cogs concurrency bench (60 Hz simulated ticks, %u trials)\n",
           BENCH_TRIALS);
    printf("%-24s %-10s %6s %7s %9s %6s %5s %5s %5s %6s %s\n",
           "scenario", "variant", "ticks", "xfer_Bps", "ctl_n", "p50", "p95",
           "max", "blk", "fair", "result");
    for (s = 0; s < BENCH_SCEN_COUNT; s++) {
        for (v = 0; v < BENCH_VARIANT_COUNT; v++) {
            struct agg_result *a = &aggs[s][v];
            struct trial_result *tr = &a->first;
            double sec = tr->sim_ticks / 60.0;
            double bps = 0.0;
            if (!bench_scenario_cfg(s)->no_transfer &&
                tr->transfer_end_tick > 0 && tr->terminal == TERM_OK)
                bps = (double)BENCH_PAYLOAD_BYTES * 60.0 /
                      (double)tr->transfer_end_tick;
            printf("%-24s %-10s %6u %7.1f %9u %6d %5d %5d %6d %6s %s\n",
                   bench_scenario_cfg(s)->name, variant_name(v),
                   tr->sim_ticks, bps, a->sample_count, a->p50, a->p95,
                   a->maxlat, a->blocks_interactive,
                   a->fairness_ok ? "yes" : "no",
                   a->functional_pass ? "PASS" : "FAIL");
            (void)sec;
        }
    }
    printf("summary: failures=%d heap_outstanding=%ld\n", failures,
           (long)(g_alloc_calls - g_free_calls));
    if (json_path) {
        FILE *f = fopen(json_path, "w");
        if (!f) {
            fprintf(stderr, "cannot write %s\n", json_path);
            return 2;
        }
        fprintf(f, "{\n  \"schema\": \"a2-cogs-bench-host-v1\",\n"
                   "  \"task\": \"A2-4166\",\n"
                   "  \"trials\": %u,\n  \"payload_bytes\": %u,\n"
                   "  \"chunk_bytes\": %u,\n  \"scenarios\": [\n",
                BENCH_TRIALS, BENCH_PAYLOAD_BYTES, BENCH_CHUNK_BYTES);
        for (s = 0; s < BENCH_SCEN_COUNT; s++) {
            const struct bench_scenario_cfg *cfg = bench_scenario_cfg(s);
            fprintf(f, "    {\n      \"name\": \"%s\",\n"
                       "      \"fault_kind\": \"%s\",\n"
                       "      \"no_transfer\": %s,\n"
                       "      \"variants\": {\n",
                    cfg->name, cfg->fault_kind,
                    cfg->no_transfer ? "true" : "false");
            for (v = 0; v < BENCH_VARIANT_COUNT; v++) {
                struct agg_result *a = &aggs[s][v];
                struct trial_result *tr = &a->first;
                double sec = tr->sim_ticks / 60.0;
                double bps = 0.0;
                int blk = a->blocks_interactive;
                if (!cfg->no_transfer && tr->transfer_end_tick > 0 &&
                    tr->terminal == TERM_OK)
                    bps = (double)BENCH_PAYLOAD_BYTES * 60.0 /
                          (double)tr->transfer_end_tick;
                fprintf(f, "        \"%s\": {\n", variant_name(v));
                fprintf(f, "          \"variant\": \"%s\",\n", variant_name(v));
                fprintf(f, "          \"trials\": %d,\n", a->trials);
                fprintf(f, "          \"functional_pass\": %s,\n",
                        a->functional_pass ? "true" : "false");
                fprintf(f, "          \"deterministic\": %s,\n",
                        a->deterministic ? "true" : "false");
                fprintf(f, "          \"outcome\": \"%s\",\n",
                        outcome_name(&(struct sim){.cfg = cfg}, &(struct xfer){
                            .terminal = tr->terminal, .retries = tr->retries}));
                fprintf(f, "          \"terminal\": \"%s\",\n",
                        terminal_name(tr->terminal));
                fprintf(f, "          \"expected_bytes\": %u,\n",
                        cfg->no_transfer ? 0u : BENCH_PAYLOAD_BYTES);
                fprintf(f, "          \"received_bytes\": %u,\n", tr->got);
                fprintf(f, "          \"byte_exact\": %s,\n",
                        tr->byte_exact ? "true" : "false");
                fprintf(f, "          \"partial_prefix_exact\": %s,\n",
                        tr->payload_ok ? "true" : "false");
                fprintf(f, "          \"attempts\": %u,\n", tr->attempts);
                fprintf(f, "          \"retries\": %u,\n", tr->retries);
                fprintf(f, "          \"sim_ticks\": %u,\n", tr->sim_ticks);
                fprintf(f, "          \"sim_seconds\": %.6f,\n", sec);
                fprintf(f, "          \"transfer_end_tick\": %u,\n",
                        tr->transfer_end_tick);
                fprintf(f, "          \"throughput_bytes_per_sec\": %.6f,\n", bps);
                fprintf(f, "          \"bus_bytes\": {\"cogs_tx\": %lu, \"cogs_rx\": %lu, \"control_rx\": %lu, \"control_tx\": %lu, \"total\": %lu},\n",
                        tr->bus_tx, tr->bus_rx, tr->ctl_rx, tr->ctl_tx,
                        tr->bus_tx + tr->bus_rx + tr->ctl_rx + tr->ctl_tx);
                fprintf(f, "          \"interactive\": {\n");
                fprintf(f, "            \"commands_per_trial\": %u,\n",
                        tr->cmds_expected);
                fprintf(f, "            \"sample_count\": %u,\n",
                        a->sample_count);
                if (a->sample_count) {
                    fprintf(f, "            \"p50_ticks\": %d,\n", a->p50);
                    fprintf(f, "            \"p95_ticks\": %d,\n", a->p95);
                    fprintf(f, "            \"max_ticks\": %d,\n", a->maxlat);
                    fprintf(f, "            \"p50_ms\": %.3f,\n", a->p50 * 1000.0 / 60.0);
                    fprintf(f, "            \"p95_ms\": %.3f,\n", a->p95 * 1000.0 / 60.0);
                    fprintf(f, "            \"max_ms\": %.3f,\n", a->maxlat * 1000.0 / 60.0);
                } else {
                    fprintf(f, "            \"p50_ticks\": null,\n");
                    fprintf(f, "            \"p95_ticks\": null,\n");
                    fprintf(f, "            \"max_ticks\": null,\n");
                    fprintf(f, "            \"p50_ms\": null,\n");
                    fprintf(f, "            \"p95_ms\": null,\n");
                    fprintf(f, "            \"max_ms\": null,\n");
                }
                fprintf(f, "            \"served_during_transfer_total\": %u,\n",
                        a->served_during);
                fprintf(f, "            \"commands_before_transfer_end_total\": %u,\n",
                        a->cmds_before_end);
                fprintf(f, "            \"blocks_interactive\": %s,\n",
                        blk > 0 ? "true" : "false");
                fprintf(f, "            \"fairness_ok\": %s\n",
                        a->fairness_ok ? "true" : "false");
                fprintf(f, "          },\n");
                fprintf(f, "          \"fault\": {\"kind\": \"%s\", \"onset_tick\": %u, \"recovered_tick\": %u, \"recovery_ticks\": %u, \"bound_ticks\": %u, \"recovered_within_bound\": %s},\n",
                        cfg->fault_kind, tr->fault_tick, tr->recovered_tick,
                        tr->recovery_ticks, cfg->recovery_bound_ticks,
                        (cfg->fault_kind[0] == 'n' ||
                         tr->recovery_ticks <= cfg->recovery_bound_ticks) ? "true" : "false");
                fprintf(f, "          \"leaks\": {\"protocol_errors\": %lu, \"lease_held\": %s, \"lease_acquires\": %u, \"lease_releases\": %u, \"ctrl_fd_open\": %s, \"fd_opens\": %u, \"fd_closes\": %u, \"fd_leaks\": %u, \"heap_allocations\": %lu, \"heap_frees\": %lu, \"heap_outstanding\": %ld},\n",
                        tr->protocol_errors,
                        tr->lease_held ? "true" : "false",
                        tr->lease_acquires, tr->lease_releases,
                        tr->ctl_fd_open ? "true" : "false",
                        tr->ctl_opens, tr->ctl_closes,
                        (tr->lease_held ? 1u : 0u) + (tr->ctl_fd_open ? 1u : 0u),
                        tr->heap_alloc, tr->heap_free, tr->heap_outstanding);
                fprintf(f, "          \"partial_io\": {\"request_partial_tx_calls\": %lu, \"control_partial_read_calls\": %lu, \"control_partial_write_calls\": %lu, \"backpressure_events\": %lu, \"cogs_stalls\": %lu, \"data_events\": %lu},\n",
                        tr->partial_tx, tr->partial_rx, tr->partial_write,
                        tr->backpressure, tr->cogs_stalls, tr->data_events);
                fprintf(f, "          \"idle\": {\"sleeps\": %lu, \"advances\": %lu, \"cogs_polls\": %lu}\n",
                        tr->idle_sleeps, tr->idle_advances, tr->cogs_polls);
                fprintf(f, "        }%s\n", v + 1 < BENCH_VARIANT_COUNT ? "," : "");
            }
            fprintf(f, "      }\n    }%s\n", s + 1 < BENCH_SCEN_COUNT ? "," : "");
        }
        fprintf(f, "  ],\n  \"summary\": {\"failures\": %d, \"heap_outstanding\": %ld}\n}\n",
                failures, (long)(g_alloc_calls - g_free_calls));
        fclose(f);
    }
    return failures ? 1 : 0;
}
