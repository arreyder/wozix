/* inetd -- minimal maux internet super-server (M6 item #5).
 *
 *   inetd [-f /etc/inetd.conf] [-1] [--direct|--netd]
 *          [--max-sessions N] [--reserve-sockets N]
 *
 * Reads /etc/inetd.conf (inetd_conf.h), opens one TCP listener per entry
 * (net_listen), and for each accepted connection spawns the configured
 * program. A2-3525: the single configured telnet/chip service runs the
 * bounded event-driven relay (ev_*): three fixed session slots, one
 * spawned login/shell per remote, and explicit OFT/pipe/fd/PTY/W5100
 * capacity admission. Other services keep the legacy loop with one
 * full-duplex ev_run_conn() relay per accepted connection. Telnet services
 * get a kernel PTY slave (A2-1383); other services get pipes. Port 23 or a
 * program named *telnetd* enables the server-side RFC 854 filter
 * (telnetd_iac.h). -1 serves one connection then exits cleanly
 * (deterministic MAME runs).
 *
 * The A2-3525 event loop uses one maux_poll() mask/wait per round with
 * bounded per-session RX/TX and child-read batches; no blocking write-all
 * loops and no host-only relay implementation ship.
 *
 * An event-relay session with no traffic either way for 15 minutes is
 * closed (INETD_IDLE_TIMEOUT_TICKS).
 *
 * A2-1246: transport follows the httpd --direct/--netd pattern:
 *   (default)     a one-service config binds the W5100 directly when a
 *                 socket driver is present, and falls back to the a2netgw
 *                 serial gateway otherwise (multi-service configs keep the
 *                 gateway, which has room for many listeners).
 *   --direct      require chip sockets for every listener; a bind that
 *                 falls back (no chip/driver) is a startup error. The chip
 *                 has four sockets, so up to three listeners is the sane
 *                 ceiling (a session needs one of them for its connection).
 *   --netd        force the serial gateway even when a chip is present.
 *
 * inetd keeps ownership of the accepted connID under its own PID (the gateway
 * scopes connections by req.Pid), so no extra child banks are needed for the
 * bridge; the child owns nothing on the gateway.
 */

#include "cli_help.h"
#ifdef INETD_HOST_TEST
#include <stdio.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <maux.h>
#include <net.h>
#include <kstat.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "inetd_conf.h"
#include "rc_login.h"          /* LOGIN_REQUIRED (A2-1616) */
#include "telnetd_iac.h"
#include "pty_relay_core.h"
#include "utmp.h"              /* the telnet session record (A2-1616) */
#ifndef INETD_HOST_TEST                /* the A2-1293 host bridge test drives pipes */
#include <pty.h>
#endif

/* listeners[i] is the listener bound for cfg.svc[i], or -1 when that slot
 * failed to bind, so listeners[i] ALWAYS maps 1:1 to &cfg.svc[i]. */
static int listeners[INETD_MAX_SERVICES];
static volatile sig_atomic_t stop;
static struct inetd_conf cfg;
/* Startup config text; after parsing it is reused as the fixed session/scratch
 * store (A2-3525): no additional BSS for the three records or shared scratch. */
static char text[INETD_CONF_TEXT_MAX];
static volatile sig_atomic_t stats_wanted;
static unsigned char ev_tickless;

/* A2-3525: on a timerless kernel clock() is unavailable, so the event
 * relay drives its own tick counter from the VBL-bounded SYS_POLL timeout
 * and from wakeups.  maux_poll deadlines are then relative frame counts
 * (the kernel consumes the low byte) rather than absolute SYS_TICK ticks. */
static unsigned long ev_poll_deadline(unsigned wait)
{
    if (ev_tickless)
        return wait ? (unsigned long)wait : 1UL;
    return (unsigned long)clock() + (unsigned long)wait;
}

/* A2-1246: transport selection (the httpd --direct/--netd pattern). */
enum { AUTO, DIRECT, NETD };

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}


static int is_telnet(const struct inetd_service *svc)
{
    const char *base;
    if (svc->port == 23)
        return 1;
    base = strrchr(svc->prog, '/');
    base = base ? base + 1 : svc->prog;
    return strstr(base, "telnetd") != 0;
}

/* A2-1531: the kernel PTY has no hangup: closing the master turns the
 * slave's reads into EOF, but a child that never reads again (a shell
 * waiting on a foreground job, a job that ignores EOF) outlives the
 * session, and the old blocking waitpid() kept the accept loop away
 * from the port for ever. Let the child go on its own for a moment
 * (a slurping pipe child may still be evaluating its EOF batch), then
 * SIGTERM, then SIGKILL on a deadline: no child that ignores EOF (or
 * TERM) can hold the listener down. */
#define INETD_GRACE_TICKS 2             /* ~1/30 s to leave by itself */
#define INETD_REAP_TICKS 30             /* ~1/2 s before SIGKILL */

/* A2-2215: the idle listener loop and the per-session relay both slept one
 * tick (1/60 s) and then re-polled their chip socket; every wake re-enters
 * SYS_POLL/net_poll and costs ~3.5k guest cycles.  Measured on the direct
 * workstation card (sim, 163 s at the prompt): 28,575 SYS_POLL entries
 * (~175/s), 99.95% of them finding nothing ready, ~61% of all guest cycles;
 * the same loop starved the real A2FPGA/W5100 bench to 96% us.  A W5100
 * listener has no IRQ wake in this driver, so keep polling -- but at the
 * service's real accept/relay latency instead of every tick.  The PTY side
 * of a session stays event-driven; only the chip check is periodic. */
#define INETD_LISTEN_POLL_TICKS 12      /* idle listener, no sessions: 200 ms */
/* A2-3623 (bar 3): while a session is occupied the listener is checked
 * once a second.  Each check is a chip poll, and at 500 ms one quiet
 * session cost 16% more cycles than the one-session relay this replaced;
 * at 1 s it costs 1% more.  A further caller may wait that long to be
 * admitted.  With no clients the 12-tick listener cadence applies. */
#define INETD_QUIET_TICKS 60            /* listener, occupied: 1 s */
/* A2-2965/A2-3525: telnet child->client TX is coalesced into a 512 B
 * buffer (the W5100 socket layer's SK_CAP in w5100.s) and flushed once
 * per full buffer; child reads repeat in a round until the buffer is
 * full or the PTY is not ready.  The tail flushes on EOF/drain, so
 * interactive echo is never held. */
#define INETD_TX_CAP 512                /* TX batch buffer bytes */
/* A2-2430/A2-2965: a connected but quiet session still paid ten chip
 * checks a second (sim, one idle telnet user: 89.3% -> 83.6% idle,
 * SYS_POLL 15.6 -> 30/s).  The in-session chip check now follows a
 * 3-stage adaptive cadence keyed on the tick of the last byte either
 * way: every 2 ticks (33 ms) for the first ~1.5 s after traffic
 * (actively typing -- keystroke latency cut 3x vs the old flat
 * 100 ms), then every 6 ticks (100 ms) for ~10 s, then the quiet
 * tier.  Child output is unaffected (the PTY wait returns the moment
 * it is readable); only the first keystroke after a long quiet spell
 * waits for the chip check.
 * A2-4052/A2-4115: the quiet tier was 30 ticks (500 ms worst /
 * ~316 ms measured mean echo, A2-4009).  An initial 8-tick (133 ms)
 * tier tripped the direct-workstation A2-2430 users=1 idle/poll floor
 * (82.2% idle, 25.9 SYS_POLL/s vs the 85% / 20/s floor in WP #1515):
 * 7.5 quiet session scans/s plus the 1/s occupied-listener check is
 * too many chip polls.  15 ticks (250 ms worst, ~125 ms mean) keeps
 * 2x the old responsiveness at 4 quiet session scans/s; per the RFC
 * A2-3481 cycle model (3,500 cycles/scan, n+2 = 3 sockets) that is
 * 4 * 3 * 3,500 = ~42k cycles/s (~4.1% CPU) for one quiet session vs
 * ~21k (~2.1%) at 30 ticks, plus the separate unchanged 1/s
 * occupied-listener check (~10.5k cycles/s).  Still a tiered sleep,
 * never a busy loop. */
#define INETD_SESSION_FAST_TICKS 2      /* actively typing: 33 ms */
#define INETD_SESSION_ACTIVE_TICKS 90   /* fast stage span: ~1.5 s */
#define INETD_SESSION_MID_TICKS 6       /* recent activity: 100 ms */
#define INETD_SESSION_MID_SPAN_TICKS 600 /* mid stage span: ~10 s */
#define INETD_SESSION_IDLE_TICKS 15    /* truly idle: 250 ms (A2-4052/A2-4115) */

/* A2-3525 bounded event relay and quota-aware direct listeners. */
#define INETD_SESSION_SLOTS 3           /* compiled table slots */
#define INETD_MAX_SESSIONS 2            /* supported concurrent sessions */
#define INETD_DEFAULT_MAX_SESSIONS 2
#define INETD_DEFAULT_RESERVE_SOCKETS 1
#define INETD_MAX_RESERVE_SOCKETS 3
#define INETD_CHIP_SOCKETS 4
#define INETD_OFT_LIMIT 16
#define INETD_PIPE_LIMIT 8
#define INETD_FD_LIMIT 8
#define INETD_RX_CAP 256
#define INETD_ROUND_RX_CAP 128
#define INETD_ROUND_CHILD_CAP 256
#define INETD_ROUND_READS 16            /* child reads per session per round */
#define INETD_RETRY_TICKS INETD_SESSION_FAST_TICKS
#define INETD_DRAIN_TICKS 30            /* graceful FIN / SIGTERM flush bound */
#define INETD_FIN_INPUT_TICKS 240       /* 4 s: FIN seen, input not moving */
#define INETD_FIN_REPLY_TICKS 240       /* 4 s quiet: child stdin closed */
#define INETD_IDLE_TIMEOUT_TICKS 54000  /* 15 minutes */
#define INETD_NO_PROGRESS_TICKS 1800    /* 30 s with a nonempty queue */
#define INETD_RELISTEN_RETRY_TICKS 1    /* chip settle retry while a slot frees */
#include "inetd_capacity.h"

/* A2-3525: close_ticks is an 8-bit saturating countdown; a reap bound
 * above 255 would wrap early. */
typedef char inetd_reap_ticks_fits[(INETD_REAP_TICKS <= 255) ? 1 : -1];

/* Tiny unbuffered output: no stdio FILE/heap state in this image (A2-1643). */
static void out_bytes(int fd, const char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int w = (int)write(fd, p + off, n - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return;
        off += (unsigned)w;
    }
}

static void out_str(int fd, const char *s)
{
    unsigned n = 0;
    while (s && s[n])
        ++n;
    if (s && n)
        out_bytes(fd, s, n);
}

static void out_uint(int fd, unsigned v)
{
    static const unsigned pows[5] = { 10000u, 1000u, 100u, 10u, 1u };
    char b[5];
    unsigned i, k = 0, started = 0;
    for (i = 0; i < 5u; ++i) {
        char d = '0';
        while (v >= pows[i]) {
            v -= pows[i];
            ++d;
        }
        if (d != '0' || started || i == 4u) {
            b[k++] = d;
            started = 1;
        }
    }
    out_bytes(fd, b, k);
}

/* A2-1531: after an abrupt peer FIN/RST the W5100 socket that held the
 * session can still be CLOSING when the chip listener is re-armed; the
 * driver's OPEN then fails R_STATE (sock-abi.md "OPEN checks the initial
 * state"), which used to kill the daemon and leave port 23 dead until a
 * manual restart. A brief bounded retry spans the settle. */
static int relisten(unsigned port)
{
    int tries;

    for (tries = 0; tries < 16; ++tries) {
        int id = net_listen(port, NULL);

        if (id >= 0)
            return id;
        maux_poll(0, ev_poll_deadline(1));  /* one tick */
    }
    return -1;
}

/* A2-1383: telnet services run on a kernel PTY slave (isatty() == 1,
 * 80x24, canonical/raw discipline, kernel ^C/^D) instead of pipes, so
 * vi/top/less/stty/passwd see a real terminal. Non-telnet services
 * (httpd and friends) keep pipes -- line discipline would corrupt
 * their byte stream. INETD_HOST_TEST uses pipes for the host bridge. */
/* A2-1616: LOGIN_REQUIRED=YES gates a telnet session through /bin/login.
 * Only a service whose program is the shell is replaced -- an admin who
 * configured telnetd or another daemon keeps it. */
#ifndef INETD_HOST_TEST
static int telnet_login_gated(const struct inetd_service *svc)
{
    const char *base = svc->prog;
    const char *s = base;

    while (*s)
        if (*s++ == '/')
            base = s;
    if (strcmp(base, "msh") != 0 && strcmp(base, "msh.real") != 0)
        return 0;
    return rl_login_required();
}
#endif


/* ================================================================== */
/* A2-3525 bounded event-driven relay (single configured telnet/chip) */
/* ================================================================== */

enum { EV_FREE = 0, EV_STARTING, EV_ACTIVE, EV_DRAIN, EV_CLOSING };

struct ev_session {
    unsigned char state, svc, telnet, pty;
    unsigned char utmp_on, peer_fin, child_eof, termed, killed, shutting;
    unsigned rx_off, rx_len, tx_off, tx_len;
    int conn, wr_fd, rd_fd;
    pid_t pid;
    unsigned char probe_wait, drain_wait, close_ticks;
    unsigned char rx_wait, tx_wait;    /* EAGAIN backoff, one per direction */
    unsigned char fin_wait;            /* input deadline, counts after a FIN */
    unsigned idle_ticks, stall_ticks, stage_ticks;
    struct td_iac iac;
    struct pr_state pr;
    char utmp_line[UT_LINE];
    const char *utmp_path;
    unsigned char rx[INETD_RX_CAP];
    unsigned char tx[INETD_TX_CAP];
};

struct ev_store {
    struct ev_session s[INETD_SESSION_SLOTS];
    unsigned char raw[INETD_ROUND_RX_CAP];
    unsigned char abuf[INETD_ROUND_CHILD_CAP];
    unsigned char cbuf[INETD_ROUND_CHILD_CAP];
    char spawn[896];
    struct maux_kstat_sys k;
};
#ifndef INETD_HOST_TEST
typedef char ev_store_fits_text[(sizeof(struct ev_store) <= INETD_CONF_TEXT_MAX) ? 1 : -1];
#endif
static struct ev_store *ev_mem;
#define ev_slots (ev_mem->s)
#define ev_raw (ev_mem->raw)
#define ev_abuf (ev_mem->abuf)
#define ev_cbuf (ev_mem->cbuf)

static unsigned ev_max_sessions = INETD_DEFAULT_MAX_SESSIONS;
static unsigned ev_reserve_sockets = INETD_DEFAULT_RESERVE_SOCKETS;
static int ev_listener = -1;
static unsigned ev_port;
static unsigned char ev_telnet, ev_listener_armed, ev_need_open;
static unsigned char ev_listener_wait;
static unsigned ev_listen_tries;
static int ev_once, ev_once_started;
static unsigned ev_rounds, ev_wakes, ev_admissions, ev_refusals;
static unsigned ev_rollbacks, ev_reaps, ev_kills, ev_eofs, ev_retries;
static unsigned ev_bytes_rx, ev_bytes_tx, ev_reopens, ev_high;
static unsigned long ev_fake_ticks;

static void on_stats(int sig)
{
    (void)sig;
    stats_wanted = 1;
}

static unsigned ev_occupied(void)
{
    unsigned i, n = 0;
    for (i = 0; i < INETD_SESSION_SLOTS; ++i)
        if (ev_slots[i].state != EV_FREE)
            ++n;
    return n;
}

static struct ev_session *ev_free_slot(void)
{
    unsigned i;
    for (i = 0; i < INETD_SESSION_SLOTS; ++i)
        if (ev_slots[i].state == EV_FREE)
            return &ev_slots[i];
    return 0;
}

static unsigned ev_cadence(const struct ev_session *s)
{
    unsigned long since = (unsigned long)s->stage_ticks;
    return since < INETD_SESSION_ACTIVE_TICKS
               ? INETD_SESSION_FAST_TICKS
               : since < INETD_SESSION_MID_SPAN_TICKS
                     ? INETD_SESSION_MID_TICKS
                     : INETD_SESSION_IDLE_TICKS;
}

static void ev_mark_progress(struct ev_session *s)
{
    s->stage_ticks = 0;
    s->idle_ticks = 0;
    if (s->probe_wait > INETD_SESSION_FAST_TICKS)
        s->probe_wait = INETD_SESSION_FAST_TICKS;
    /* A2-3525: a peer-FIN drain is quiet-time bounded, not a byte-count
     * timeout, so new relay progress restarts the quiet window.  A stop
     * (SIGINT/SIGTERM) drain keeps its hard flush bound. */
    if (s->state == EV_DRAIN && !s->shutting)
        s->drain_wait = s->wr_fd < 0 ? INETD_FIN_REPLY_TICKS
                                     : INETD_DRAIN_TICKS;
}

static unsigned char ev_dec8(unsigned char v, unsigned dt)
{
    if (dt >= v)
        return 0;
    return (unsigned char)(v - dt);
}

static unsigned char ev_inc8(unsigned char v, unsigned dt, unsigned char max)
{
    if (v >= max)
        return max;
    if (dt >= (unsigned)(max - v))
        return max;
    return (unsigned char)(v + dt);
}

static void ev_inc16(unsigned *v, unsigned dt, unsigned max)
{
    if (*v >= max)
        return;
    if (dt >= max - *v)
        *v = max;
    else
        *v += dt;
}

static int ev_buf_add(unsigned char *buf, unsigned *poff, unsigned *plen,
                      const unsigned char *p, unsigned n, unsigned cap)
{
    unsigned off = *poff, len = *plen, i;
    if (!n)
        return 0;
    if (n > cap - len)
        return -1;
    if (off + len + n > cap) {
        for (i = 0; i < len; ++i)
            buf[i] = buf[off + i];
        off = 0;
    }
    for (i = 0; i < n; ++i)
        buf[off + len + i] = p[i];
    *poff = off;
    *plen = len + n;
    return 0;
}

#define ev_tx_append(s, p, n) \
    ev_buf_add((s)->tx, &(s)->tx_off, &(s)->tx_len, (p), (n), INETD_TX_CAP)
#define ev_rx_append(s, p, n) \
    ev_buf_add((s)->rx, &(s)->rx_off, &(s)->rx_len, (p), (n), INETD_RX_CAP)

static int ev_in_flush(struct ev_session *s, unsigned n)
{
    unsigned m;
    if (!n)
        return 0;
    if (s->pty) {
        m = pr_to_master(&s->pr, ev_abuf, n, ev_cbuf);
        if (!m)
            return 0;
        return ev_rx_append(s, ev_cbuf, m);
    }
    return ev_rx_append(s, ev_abuf, n);
}

static __attribute__((noinline)) int ev_socket_read(struct ev_session *s)
{
    unsigned maxraw, i, olen = 0;
    int rr;

    if (!s->telnet) {
        maxraw = INETD_ROUND_RX_CAP;
        if (maxraw > INETD_RX_CAP - s->rx_len)
            maxraw = INETD_RX_CAP - s->rx_len;
    } else {
        unsigned free_rx = INETD_RX_CAP - s->rx_len;
        unsigned free_tx = INETD_TX_CAP - s->tx_len;
        if (free_rx < 8u || free_tx < 16u)
            return 0;
        maxraw = (free_rx - 4u) >> 1;
        if (maxraw > INETD_ROUND_RX_CAP)
            maxraw = INETD_ROUND_RX_CAP;
        if ((free_tx >> 2) < maxraw)
            maxraw = free_tx >> 2;
    }
    if (!maxraw)
        return 0;
    net_set_conn((unsigned)s->conn);
    rr = net_read(ev_raw, maxraw);
    if (rr < 0) {
        if (errno == EAGAIN || errno == EINTR) {
            ++ev_retries;
            return 0;
        }
        return -1;
    }
    if (rr == 0) {
        s->peer_fin |= 1;               /* input EOF observed */
        ++ev_eofs;
        return 0;
    }
    ev_bytes_rx += (unsigned)rr;
    s->fin_wait = INETD_FIN_INPUT_TICKS;
    ev_mark_progress(s);
    if (!s->telnet)
        return ev_rx_append(s, ev_raw, (unsigned)rr) < 0 ? -1 : 1;
    for (i = 0; i < (unsigned)rr; ++i) {
        unsigned char o[2], r[4], j;
        unsigned ol = 0, rl = 0;
        td_feed(&s->iac, ev_raw[i], o, &ol, r, &rl);
        if (rl && ev_tx_append(s, r, rl) < 0)
            return -1;
        if (olen + ol > sizeof ev_abuf) {
            if (ev_in_flush(s, olen) < 0)
                return -1;
            olen = 0;
        }
        for (j = 0; j < ol; ++j)
            ev_abuf[olen++] = o[j];
    }
    if (ev_in_flush(s, olen) < 0)
        return -1;
    return 1;
}

static int ev_child_read(struct ev_session *s)
{
    int total = 0;
    unsigned char reads;

    if (s->child_eof || s->rd_fd < 0)
        return 0;
    /* A2-3525: coalesce child reads in one round until the 512 B TX
     * buffer is full (or cannot take a worst-case telnet expansion) or
     * the PTY is no longer ready.  The caller writes the full buffer
     * once, so a large output burst is one net_write per SK_CAP.
     * A2-3623: output drops (NULs) never fills TX, so the reads are
     * also counted; the rest waits for the next round. */
    for (reads = 0; reads < INETD_ROUND_READS; ++reads) {
        unsigned free_tx = INETD_TX_CAP - s->tx_len;
        unsigned chunk = INETD_ROUND_CHILD_CAP;
        int n;

        if (s->telnet) {
            unsigned lim = free_tx >> 1;
            if (chunk > lim)
                chunk = lim;
        } else if (chunk > free_tx) {
            chunk = free_tx;
        }
        if (!chunk)
            break;
        n = (int)read(s->rd_fd, ev_cbuf, chunk);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR)
                break;
            return -1;
        }
        if (n == 0) {
            s->child_eof = 1;
            ++ev_eofs;
            break;
        }
        ev_mark_progress(s);
        if (!s->telnet) {
            if (ev_tx_append(s, ev_cbuf, (unsigned)n) < 0)
                return -1;
        } else {
            /* A2-3710: untext and telnet-escape straight into the TX
             * buffer in one pass.  The child text is masked to 7 bits,
             * so TD_IAC cannot occur in child output; every line end is
             * the two-byte CR LF expansion.  A2-3716: only CR arms the
             * LF swallow (main untext()'s contract), so consecutive LFs
             * remain blank lines.  chunk <= free_tx/2 bounds the
             * worst-case expansion, and the queued tail is compacted
             * once here when its offset would push the append past the
             * buffer end (A2-3623 kept the per-chunk reads). */
            unsigned i, off = s->tx_off, len = s->tx_len;
            unsigned char *dst;
            if (off && off + len + 2u * chunk > INETD_TX_CAP) {
                for (i = 0; i < len; ++i)
                    s->tx[i] = s->tx[off + i];
                off = 0;
            }
            dst = s->tx + off + len;
            for (i = 0; i < (unsigned)n; ++i) {
                unsigned char c = (unsigned char)(ev_cbuf[i] & 0x7F);
                if (c == '\n' && s->pr.out_cr) {
                    s->pr.out_cr = 0;
                    continue;
                }
                s->pr.out_cr = (unsigned char)(c == '\r');
                if (c == '\r' || c == '\n') {
                    *dst++ = '\r';
                    *dst++ = '\n';
                } else if (c) {
                    *dst++ = c;
                }
            }
            s->tx_off = off;
            s->tx_len = (unsigned)(dst - (s->tx + off));
        }
        total = 1;
    }
    return total;
}

/* Each direction backs off on its own timer: a child that is not reading
 * (RX refused) must not hold back its own output (TX). */
static int ev_write_step(struct ev_session *s, unsigned char is_tx)
{
    unsigned char *retry = is_tx ? &s->tx_wait : &s->rx_wait;
    unsigned n = is_tx ? s->tx_len : s->rx_len;
    unsigned max = is_tx ? INETD_TX_CAP : INETD_ROUND_RX_CAP;
    int w;

    if (!n)
        return 0;
    if (n > max)
        n = max;
    if (is_tx) {
        net_set_conn((unsigned)s->conn);
        w = net_write(s->tx + s->tx_off, n);
    } else {
        w = (int)write(s->wr_fd, s->rx + s->rx_off, n);
    }
    if (w > 0) {
        if (is_tx) {
            s->tx_off += (unsigned)w;
            s->tx_len -= (unsigned)w;
            if (!s->tx_len)
                s->tx_off = 0;
            s->stall_ticks = 0;
        } else {
            s->fin_wait = INETD_FIN_INPUT_TICKS;
            s->rx_off += (unsigned)w;
            s->rx_len -= (unsigned)w;
            if (!s->rx_len)
                s->rx_off = 0;
        }
        ev_mark_progress(s);
        *retry = 0;
        return 1;
    }
    if (w == 0) {
        *retry = INETD_RETRY_TICKS;
        return 0;
    }
    if (errno == EAGAIN || errno == EINTR) {
        ++ev_retries;
        *retry = INETD_RETRY_TICKS;
        return 0;
    }
    /* The child is gone with input still queued: that input cannot be
     * delivered, but its last output is still to be read and sent. */
    if (!is_tx && errno == EPIPE) {
        s->rx_off = s->rx_len = 0;
        return 0;
    }
    return -1;
}

static void ev_close_listener(void)
{
    if (ev_listener >= 0) {
        net_listen_close((unsigned)ev_listener);
        ev_listener = -1;
    }
    ev_listener_armed = 0;
    ev_need_open = 1;
    ev_listener_wait = 0;
}

static int ev_open_listener(void)
{
    int id = net_listen_quota(ev_port, ev_reserve_sockets, 0);
    if (id < 0 || !NET_IS_CHIP((unsigned)id)) {
        if (id >= 0)
            net_listen_close((unsigned)id);
        ++ev_listen_tries;
        ev_listener_wait = ev_listen_tries >= 16u
                               ? (ev_occupied() ? INETD_QUIET_TICKS
                                                : INETD_LISTEN_POLL_TICKS)
                               : 1u;
        if (ev_listen_tries >= 16u) {
            out_str(2, "inetd: cannot reopen port ");
            out_uint(2, ev_port);
            out_str(2, "\n");
            ev_listen_tries = 0;
        }
        return -1;
    }
    ev_listener = id;
    ev_listener_armed = 0;
    ev_need_open = 0;
    ev_listen_tries = 0;
    ev_listener_wait = 0;
    ++ev_reopens;
    return 0;
}

static int ev_arm_listener(void)
{
    if (net_listen_arm((unsigned)ev_listener) < 0)
        return -1;
    ev_listener_armed = 1;
    ev_listener_wait = ev_occupied() ? INETD_QUIET_TICKS
                                     : INETD_LISTEN_POLL_TICKS;
    return 0;
}

static void ev_freed(struct ev_session *s)
{
    s->state = EV_FREE;
    s->pid = 0;
    if (!stop && !ev_once && ev_listener < 0) {
        ev_need_open = 1;
        ev_listener_wait = 0;
    }
}

static void ev_drop_conn(struct ev_session *s)
{
    if (s->utmp_on) {
        ut_drop(s->utmp_path, s->utmp_line);
        s->utmp_on = 0;
    }
    if (s->conn >= 0) {
        net_set_conn((unsigned)s->conn);
        net_close();
        s->conn = -1;
    }
    if (s->wr_fd >= 0)
        close(s->wr_fd);
    if (s->rd_fd >= 0 && s->rd_fd != s->wr_fd)
        close(s->rd_fd);
    s->wr_fd = s->rd_fd = -1;
    s->rx_off = s->rx_len = s->tx_off = s->tx_len = 0;
    s->child_eof = 1;
}

static void ev_begin_close(struct ev_session *s)
{
    if (s->state == EV_FREE || s->state == EV_CLOSING)
        return;
    ev_drop_conn(s);
    if (s->pid <= 0) {
        ev_freed(s);
        return;
    }
    s->state = EV_CLOSING;
    s->close_ticks = 0;
    s->termed = 0;
    s->killed = 0;
    s->rx_wait = s->tx_wait = 0;
}

static __attribute__((noinline)) void ev_reap(struct ev_session *s)
{
    int st;
    pid_t w;

    do {
        w = waitpid(s->pid, &st, WNOHANG);
    } while (w < 0 && errno == EINTR);
    if (w == s->pid || (w < 0 && errno == ECHILD)) {
        ++ev_reaps;
        ev_freed(s);
        return;
    }
    if (w < 0)
        return;
    if (!s->termed && s->close_ticks >= INETD_GRACE_TICKS) {
        (void)kill(s->pid, SIGTERM);
        s->termed = 1;
    }
    if (!s->killed && s->close_ticks >= INETD_REAP_TICKS) {
        (void)kill(s->pid, SIGKILL);
        s->killed = 1;
        ++ev_kills;
    }
}

static void ev_fail_start(struct ev_session *s)
{
    ++ev_rollbacks;
    ev_drop_conn(s);
    if (s->pid > 0) {
        s->state = EV_CLOSING;
        s->close_ticks = 0;
        s->termed = 0;
        s->killed = 0;
    } else {
        ev_freed(s);
    }
}

static void ev_actions(unsigned char *a, unsigned char f0, unsigned char f1,
                       unsigned char f2)
{
    a[0] = MAUX_FDACT_DUP; a[1] = 0; a[2] = f0;
    a[3] = MAUX_FDACT_DUP; a[4] = 1; a[5] = f1;
    a[6] = MAUX_FDACT_DUP; a[7] = 2; a[8] = f2;
    a[9] = MAUX_FDACT_END; a[10] = 0;
}

static void ev_start_session(struct ev_session *s)
{
    const struct inetd_service *svc = &cfg.svc[s->svc];
    char *argv[INETD_MAX_ARGS + 1];
    unsigned char actions[11], init[6], f0 = 0, f1 = 0, f2 = 0;
    int slave = -1, pty_idx = -1, i, na = 0, to_child[2], from_child[2];
    int conn = s->conn, telnet = is_telnet(svc), login = 0;
    unsigned char svc_idx = s->svc;
    unsigned n;
    pid_t pid;
    const char *prog = svc->prog;

#ifdef INETD_HOST_TEST
    (void)pty_idx;
    (void)slave;
#endif
    memset(s, 0, offsetof(struct ev_session, rx));
    s->svc = svc_idx;
    s->conn = conn;
    s->wr_fd = s->rd_fd = -1;
    s->fin_wait = INETD_FIN_INPUT_TICKS;
    s->telnet = (unsigned char)telnet;
    if (telnet) {
#ifndef INETD_HOST_TEST
        s->pty = 1;
        if (pty_open_any(&s->wr_fd, &slave, &pty_idx) < 0) {
            out_str(2, "inetd: no free PTY pair\n");
            goto fail;
        }
        s->rd_fd = s->wr_fd;
        ut_pty_line(s->utmp_line, pty_idx);
        login = telnet_login_gated(svc);
        f0 = f1 = f2 = (unsigned char)slave;
#endif
    }
    if (!s->pty) {
        if (pipe(to_child) < 0)
            goto fail;
        if (pipe(from_child) < 0) {
            close(to_child[0]);
            close(to_child[1]);
            goto fail;
        }
        s->wr_fd = to_child[1];
        s->rd_fd = from_child[0];
        f0 = (unsigned char)to_child[0];
        f1 = f2 = (unsigned char)from_child[1];
    }
    if (login) {
        prog = "/bin/login";
        argv[na++] = (char *)"/bin/login";
        argv[na++] = (char *)"-r";
        argv[na++] = (char *)"-l";
        argv[na++] = s->utmp_line;
    } else {
        for (i = 0; i < svc->nargs; ++i)
            if (!s->pty || strcmp(svc->args[i], "-i") != 0)
                argv[na++] = (char *)svc->args[i];
    }
    argv[na] = 0;
    ev_actions(actions, f0, f1, f2);
    pid = maux_spawn_buf(prog, argv, actions, maux_environ,
                         ev_mem->spawn, sizeof ev_mem->spawn);
    if (s->pty) {
        close(slave);
        slave = -1;
    } else {
        close(to_child[0]);
        close(from_child[1]);
    }
    if (pid < 0) {
        out_str(2, "inetd: cannot spawn\n");
        goto fail;
    }
    s->pid = pid;
#ifndef INETD_HOST_TEST
    if (NET_IS_CHIP((unsigned)s->conn)) {
        if (fcntl(NET_FD(s->conn), F_SETFL, O_NONBLOCK) < 0)
            goto fail;
    } else {
        net_nonblock((unsigned)s->conn, 1);
    }
#endif
    if (fcntl(s->wr_fd, F_SETFL, O_NONBLOCK) < 0)
        goto fail;
    if (s->rd_fd != s->wr_fd &&
        fcntl(s->rd_fd, F_SETFL, O_NONBLOCK) < 0)
        goto fail;
    if (s->telnet) {
        n = td_initial(init);
        if (ev_tx_append(s, init, n) < 0)
            goto fail;
    }
    if (s->pty) {
        struct utmp_ent e;
        const char *user = getenv("USER");

        if (!user || !*user)
            user = "root";
        memset(&e, 0, sizeof e);
        e.type = UT_USER;
        e.pid = (unsigned char)s->pid;
        e.getty = (unsigned char)getpid();
        n = (unsigned)strlen(s->utmp_line);
        if (n >= UT_LINE)
            n = UT_LINE - 1;
        memcpy(e.line, s->utmp_line, n);
        n = (unsigned)strlen(user);
        if (n >= UT_NAME)
            n = UT_NAME - 1;
        memcpy(e.user, user, n);
        e.login = 0;
        s->utmp_path = ut_append(&e);
        s->utmp_on = 1;
    }
    s->state = EV_ACTIVE;
    return;
fail:
    if (slave >= 0)
        close(slave);
    ev_fail_start(s);
}

static __attribute__((noinline)) void ev_step_session(struct ev_session *s, unsigned char ready)
{
    if (s->state == EV_CLOSING) {
        ev_reap(s);
        return;
    }
    if (s->state == EV_ACTIVE && s->idle_ticks >= INETD_IDLE_TIMEOUT_TICKS) {
        ev_begin_close(s);
        return;
    }
    if (s->tx_len && s->stall_ticks >= INETD_NO_PROGRESS_TICKS) {
        ev_begin_close(s);
        return;
    }
    if (s->state == EV_DRAIN && s->drain_wait == 0) {
        ev_begin_close(s);
        return;
    }
    /* A2-3525: after a peer FIN, input the child does not take (still in
     * the socket, so the session is ACTIVE, or queued in RX) is bounded.
     * Child output must not extend it: a child can write for ever.
     * A2-3749 INETD-01: a telnet FIN is a disconnect, so its fin_wait is
     * a HARD deadline in every state (incl. EV_DRAIN with an empty RX
     * queue): ev_mark_progress and child reads/socket writes never
     * reset fin_wait (only peer input delivery does), so a child that
     * writes continuously to a peer that keeps reading still closes,
     * is reaped, and frees its slot when fin_wait expires.  Raw
     * services keep the ACTIVE/queued-input rule above plus their
     * separate FIN_REPLY window once stdin is closed. */
    if (s->peer_fin && !s->fin_wait && !s->child_eof &&
        (s->state == EV_ACTIVE || s->rx_len || s->telnet)) {
        ev_begin_close(s);
        return;
    }
    if (s->state == EV_ACTIVE && s->probe_wait == 0) {
        int fl, got = 0;
        net_set_conn((unsigned)s->conn);
        fl = net_poll();
        if (fl < 0) {
            ev_begin_close(s);
            return;
        }
        if (fl & (NET_POLL_NVAL | NET_POLL_ERR)) {
            ev_begin_close(s);
            return;
        }
        if (fl & (NET_POLL_FIN | NET_POLL_HUP))
            s->peer_fin |= 2;           /* peer FIN/HUP: drain, do not reset */
        if (fl & NET_POLL_IN) {
            unsigned room = s->rx_len < INETD_RX_CAP;
            if (s->telnet &&
                (INETD_RX_CAP - s->rx_len < 8u ||
                 INETD_TX_CAP - s->tx_len < 16u))
                room = 0;
            if (room) {
                int rr = ev_socket_read(s);
                if (rr < 0) {
                    ev_begin_close(s);
                    return;
                }
                got = rr;
            } else if (s->peer_fin & 2) {
                got = 1;                /* input still queued behind backpressure */
            }
        }
        if ((s->peer_fin & 1) || ((s->peer_fin & 2) && !got)) {
            s->state = EV_DRAIN;
            s->drain_wait = INETD_DRAIN_TICKS;
            s->shutting = 0;
        } else {
            s->probe_wait = (s->peer_fin & 2) ? INETD_SESSION_FAST_TICKS
                                              : ev_cadence(s);
        }
    }
    if (s->state == EV_DRAIN && s->drain_wait == 0) {
        ev_begin_close(s);
        return;
    }
    if (s->rx_len && !s->child_eof && s->rx_wait == 0) {
        if (ev_write_step(s, 0) < 0) {
            ev_begin_close(s);
            return;
        }
    }
    /* A2-3525: the peer half-closed and the pipe has all of its input.
     * Close the child's stdin, so a raw service that reads to EOF can answer.
     * (A telnet FIN is a disconnect: its session keeps the short window.) */
    if (s->state == EV_DRAIN && s->peer_fin && !s->shutting && !s->telnet &&
        !s->rx_len && s->wr_fd >= 0) {
        close(s->wr_fd);
        s->wr_fd = -1;
        s->drain_wait = INETD_FIN_REPLY_TICKS;
    }
    if ((s->state == EV_ACTIVE || s->state == EV_DRAIN) && !s->child_eof &&
        s->rd_fd >= 0 && s->rd_fd < 8 &&
        (ready & MAUX_POLL_FD(s->rd_fd))) {
        if (ev_child_read(s) < 0) {
            ev_begin_close(s);
            return;
        }
        if (s->child_eof && s->state == EV_ACTIVE) {
            s->state = EV_DRAIN;
            s->drain_wait = INETD_DRAIN_TICKS;
            s->shutting = 0;
        }
    }
    if ((s->state == EV_ACTIVE || s->state == EV_DRAIN) &&
        s->tx_len && s->tx_wait == 0) {
        if (ev_write_step(s, 1) < 0) {
            ev_begin_close(s);
            return;
        }
    }
    if (s->state == EV_DRAIN && !s->tx_len &&
        (s->child_eof || (!s->rx_len && s->drain_wait == 0))) {
        ev_begin_close(s);
        return;
    }
}

static int ev_snapshot(struct inetd_capacity_snapshot *sn)
{
    unsigned active = ev_occupied();
    unsigned per = ev_telnet ? 2u : 3u;

    sn->sessions = active;
    sn->max_sessions = ev_max_sessions;
    sn->reserve_sockets = ev_reserve_sockets;
    sn->reserve_pipes = ev_max_sessions < INETD_MAX_SESSIONS
                            ? INETD_PIPELINE_PIPE_RESERVE : 0u;
    sn->telnet = ev_telnet;
    sn->listener_open = ev_listener >= 0 ? 1u : 0u;
    sn->fds_used = 3u + (ev_listener >= 0 ? 1u : 0u) + active * per;
    sn->fds_max = 0;
    sn->sockets_used = 0;
    sn->sockets_max = 0;
    sn->ptys_free = (unsigned char)(INETD_PTY_PAIRS - INETD_PTY_RESERVED - active);
    if (maux_kstat_sys(&ev_mem->k) < 0) {
        sn->banks_ok = 0;
        return 0;
    }
    sn->oft_used = ev_mem->k.oft_used;
    sn->oft_max = ev_mem->k.oft_max;
    sn->pipes_used = ev_mem->k.pipes_used;
    sn->pipes_max = ev_mem->k.pipes_max;
    sn->banks_free = ev_mem->k.banks_free;
    sn->banks_lazy = ev_mem->k.banks_lazy;
    sn->banks_ok = 1;
    return 1;
}

static __attribute__((noinline)) void ev_service_listener(void)
{
    unsigned used;
    int fl, conn;
    struct ev_session *s;
    struct inetd_capacity_snapshot snap;
    const char *why = 0;

    used = ev_occupied();
    if (ev_listener >= 0 &&
        (stop || (ev_once && ev_once_started) || used >= ev_max_sessions)) {
        ev_close_listener();
        return;
    }
    if (ev_listener < 0) {
        if (stop || (ev_once && ev_once_started) || !ev_need_open ||
            used >= ev_max_sessions || ev_listener_wait)
            return;
        if (ev_open_listener() < 0)
            return;
    }
    if (!ev_listener_armed) {
        if (ev_listener_wait)
            return;
        if (ev_arm_listener() < 0)
            ev_listener_wait = ev_occupied() ? INETD_QUIET_TICKS
                                             : INETD_LISTEN_POLL_TICKS;
        return;
    }
    if (ev_listener_wait)
        return;
    fl = net_listen_poll((unsigned)ev_listener);
    if (fl < 0) {
        if (errno == EINTR)
            return;
        ev_listener_armed = 0;
        ev_listener_wait = 1;
        return;
    }
    ev_listener_wait = ev_occupied() ? INETD_QUIET_TICKS
                                     : INETD_LISTEN_POLL_TICKS;
    if (!(fl & NET_POLL_IN))
        return;
    if (!ev_snapshot(&snap) || !inetd_capacity_admit(&snap, &why)) {
        ++ev_refusals;
        ev_close_listener();
        ev_listener_wait = ev_occupied() ? INETD_QUIET_TICKS
                                         : INETD_LISTEN_POLL_TICKS;
        return;
    }
    s = ev_free_slot();
    if (!s) {
        ++ev_refusals;
        ev_close_listener();
        return;
    }
    conn = net_accept_noarm((unsigned)ev_listener);
    if (conn <= 0) {
        if (errno != EAGAIN && errno != EINTR) {
            ev_listener_armed = 0;
            ev_listener_wait = 1;
        } else {
            ev_listener_wait = 1;
        }
        return;
    }
    s->state = EV_STARTING;
    s->svc = 0;
    s->conn = conn;
    ev_listener_armed = 0;
    ++ev_admissions;
    ++used;
    if (used > ev_high)
        ev_high = used;
    if (ev_once)
        ev_once_started = 1;
    if (used >= ev_max_sessions || ev_once)
        ev_close_listener();
    ev_start_session(s);
    if (s->state == EV_FREE)
        ev_listener_wait = 1;
    else if (ev_listener >= 0 && !ev_listener_armed) {
        if (ev_arm_listener() < 0)
            ev_listener_wait = ev_occupied() ? INETD_QUIET_TICKS
                                             : INETD_LISTEN_POLL_TICKS;
    }
}

static void ev_stat(const char *k, unsigned v)
{
    out_str(2, k);
    out_uint(2, v);
}

static __attribute__((noinline)) void ev_stats_dump(void)
{
    if (!stats_wanted)
        return;
    stats_wanted = 0;
    ev_stat("inetd-stats: rounds=", ev_rounds);
    ev_stat(" wakes=", ev_wakes);
    ev_stat(" sessions=", ev_occupied());
    ev_stat(" high=", ev_high);
    ev_stat(" refusals=", ev_refusals);
    ev_stat(" retries=", ev_retries);
    ev_stat(" reaps=", ev_reaps);
    ev_stat(" kills=", ev_kills);
    ev_stat(" eofs=", ev_eofs);
    out_str(2, "\n");
}

static void ev_min(unsigned *wait, unsigned v)
{
    if (v < *wait)
        *wait = v;
}

static void ev_probe_timer(void);
static unsigned long ev_now(void);

static int ev_loop(void)
{
    unsigned long prev, now;
    unsigned i, wait;
    unsigned char mask, ready = 0;
    int pr;

    signal(SIGUSR1, on_stats);
    prev = ev_now();
    for (;;) {
        unsigned long d;
        unsigned dt;
        unsigned dtick = 0;
        unsigned used;

        now = ev_now();
        d = now - prev;
        prev = now;
        if (d > 60000UL)
            d = 60000UL;
        dt = (unsigned)d;
        ev_listener_wait = ev_dec8(ev_listener_wait, dt);
        for (i = 0; i < INETD_SESSION_SLOTS; ++i) {
            struct ev_session *s = &ev_slots[i];
            if (s->state == EV_FREE || s->state == EV_STARTING)
                continue;
            if (s->state == EV_CLOSING) {
                s->close_ticks = ev_inc8(s->close_ticks, dt, INETD_REAP_TICKS);
                continue;
            }
            s->probe_wait = ev_dec8(s->probe_wait, dt);
            s->rx_wait = ev_dec8(s->rx_wait, dt);
            s->tx_wait = ev_dec8(s->tx_wait, dt);
            if (s->peer_fin)
                s->fin_wait = ev_dec8(s->fin_wait, dt);
            /* A2-3525: peer-FIN quiet drain freezes while TX is queued
             * (progress restarts the quiet window); stop drains and
             * child-EOF drains do not hold a stalled TX forever.  It also
             * freezes while a live child has yet to take peer-FIN input:
             * fin_wait bounds that. */
            if (s->state == EV_DRAIN &&
                (s->shutting ||
                 (!s->tx_len &&
                  !(s->peer_fin && s->rx_len && !s->child_eof))))
                s->drain_wait = ev_dec8(s->drain_wait, dt);
            ev_inc16(&s->stage_ticks, dt, 65535u);
            ev_inc16(&s->idle_ticks, dt, INETD_IDLE_TIMEOUT_TICKS);
            /* Only a queued socket TX is no-progress bounded: a silent
             * child with a large paste in RX is backpressure, not a
             * dead session (A2-3525). */
            if (s->tx_len)
                ev_inc16(&s->stall_ticks, dt, INETD_NO_PROGRESS_TICKS);
            else
                s->stall_ticks = 0;
        }
        ev_stats_dump();
        ++ev_rounds;
        if (stop) {
            if (ev_listener >= 0)
                ev_close_listener();
            for (i = 0; i < INETD_SESSION_SLOTS; ++i) {
                struct ev_session *s = &ev_slots[i];
                if (s->state == EV_ACTIVE ||
                    (s->state == EV_DRAIN && !s->shutting)) {
                    s->state = EV_DRAIN;
                    s->shutting = 1;
                    s->drain_wait = INETD_DRAIN_TICKS;
                }
            }
        } else {
            ev_service_listener();
        }
        for (i = 0; i < INETD_SESSION_SLOTS; ++i) {
            struct ev_session *s = &ev_slots[i];
            if (s->state != EV_FREE && s->state != EV_STARTING)
                ev_step_session(s, ready);
        }
        used = ev_occupied();
        if (stop && ev_listener < 0 && used == 0)
            break;
        if (!stop && ev_once && ev_once_started && used == 0)
            break;
        mask = 0;
        wait = 0xFFFFu;
        if (!stop) {
            if (ev_listener >= 0) {
                ev_min(&wait, ev_listener_wait);
                dtick = 1;
            } else if (!(ev_once && ev_once_started) && ev_need_open &&
                       used < ev_max_sessions) {
                ev_min(&wait, ev_listener_wait);
                dtick = 1;
            }
        }
        for (i = 0; i < INETD_SESSION_SLOTS; ++i) {
            struct ev_session *s = &ev_slots[i];
            if (s->state == EV_FREE || s->state == EV_STARTING)
                continue;
            dtick = 1;
            if (s->state == EV_CLOSING) {
                ev_min(&wait, 1);
                continue;
            }
            if (s->state == EV_ACTIVE) {
                ev_min(&wait, s->probe_wait);
                ev_min(&wait, INETD_IDLE_TIMEOUT_TICKS - s->idle_ticks);
            }
            if (s->rx_len && !s->child_eof)
                ev_min(&wait, s->rx_wait);
            if (s->tx_len)
                ev_min(&wait, s->tx_wait);
            if (s->state == EV_DRAIN)
                ev_min(&wait, s->drain_wait);
            if (s->peer_fin && s->telnet)
                ev_min(&wait, s->fin_wait);   /* INETD-01 hard deadline */
            if (s->tx_len)
                ev_min(&wait, INETD_NO_PROGRESS_TICKS - s->stall_ticks);
            if (s->state == EV_DRAIN && s->child_eof && !s->tx_len)
                ev_min(&wait, 0);
            if ((s->state == EV_ACTIVE || s->state == EV_DRAIN) &&
                !s->child_eof && s->rd_fd >= 0 && s->rd_fd < 8) {
                unsigned need = s->telnet ? 2u : 1u;
                if (INETD_TX_CAP - s->tx_len >= need)
                    mask = (unsigned char)(mask | (1u << s->rd_fd));
            }
        }
        if (!dtick)
            wait = 1;
        if (wait == 0 || wait > 60000u)
            wait = wait == 0 ? 1u : 60000u;
        {
            unsigned long deadline;
            /* A2-3525: on a timerless kernel the kernel consumes the
             * low byte of SYS_POLL's deadline as VBL frames.  Keep that
             * timeout <= 30 frames and advance ev_fake_ticks by the
             * elapsed wait (or one tick for an immediate readable wake). */
            if (ev_tickless) {
                if (wait > 30u)
                    wait = 30u;
                if (!wait)
                    wait = 1u;
                deadline = (unsigned long)wait;
            } else {
                deadline = now + wait;
                if (!deadline)
                    deadline = 1UL;
            }
            pr = maux_poll(mask, deadline);
            if (ev_tickless && pr >= 0)
                ev_fake_ticks += pr == 0 ? wait : 1u;
        }
        if (pr < 0) {
            if (errno == EINTR) {
                maux_sigdispatch();
                ready = 0;
                continue;
            }
            out_str(2, "inetd: poll failed\n");
            return -1;
        }
        if (pr > 0) {
            ++ev_wakes;
            ready = (unsigned char)((unsigned)pr & mask);
        } else {
            ready = 0;
        }
    }
    if (ev_listener >= 0) {
        net_listen_close((unsigned)ev_listener);
        ev_listener = -1;
    }
    return 0;
}

static void ev_reset(void)
{
    unsigned i;
#ifndef INETD_HOST_TEST
    ev_mem = (struct ev_store *)(void *)text;
#else
    static struct ev_store host_store;
    ev_mem = &host_store;
#endif
    for (i = 0; i < INETD_SESSION_SLOTS; ++i) {
        ev_slots[i].state = EV_FREE;
        ev_slots[i].conn = ev_slots[i].wr_fd = ev_slots[i].rd_fd = -1;
        ev_slots[i].pid = 0;
        ev_slots[i].utmp_on = 0;
        ev_slots[i].utmp_path = 0;
    }
    ev_listener = -1;
    ev_listener_armed = 0;
    ev_need_open = 0;
    ev_listen_tries = 0;
    ev_listener_wait = 0;
    ev_once = 0;
    ev_once_started = 0;
    ev_rounds = ev_wakes = ev_admissions = ev_refusals = 0;
    ev_rollbacks = ev_reaps = ev_kills = ev_eofs = ev_retries = 0;
    ev_bytes_rx = ev_bytes_tx = ev_reopens = ev_high = 0;
    ev_fake_ticks = 0;
    stats_wanted = 0;
}

static void ev_probe_timer(void)
{
    struct maux_tickinfo ti;
    ev_tickless = (unsigned char)!(maux_tick(&ti) == 0 &&
                                   (ti.mode == 1 || ti.mode == 2));
}

static unsigned long ev_now(void)
{
    return ev_tickless ? ev_fake_ticks : (unsigned long)clock();
}

/* A2-4052: RFC A2-3481 section 3 gates the timerless *default* to one
 * session (no idle-CPU claim without a timer).  The gate is kept but is
 * no longer silent, and an explicit --max-sessions lifts it: the relay
 * still sleeps on the VBL-bounded (<=30 frame) SYS_POLL deadline and
 * services every slot each round, so admission stays bounded. */
static unsigned ev_session_cap(unsigned max_sessions, int explicit_max)
{
    ev_probe_timer();
    if (ev_tickless && max_sessions > 1u && !explicit_max) {
        out_str(2, "inetd: timerless: 1 session (--max-sessions 2 overrides)\n");
        max_sessions = 1u;
    }
    return max_sessions;
}

static int ev_run(int listener, unsigned port, unsigned max_sessions,
                  unsigned reserve_sockets, int once)
{
    ev_probe_timer();
    ev_reset();
    ev_max_sessions = max_sessions;
    ev_reserve_sockets = reserve_sockets;
    ev_listener = listener;
    ev_port = port;
    ev_once = once;
    ev_telnet = (unsigned char)is_telnet(&cfg.svc[0]);
#ifndef INETD_HOST_TEST
    if (fcntl(NET_FD(listener), F_SETFL, O_NONBLOCK) < 0) {
        net_listen_close((unsigned)listener);
        ev_listener = -1;
        out_str(2, "inetd: cannot make listener nonblocking\n");
        return -1;
    }
#endif
    return ev_loop();
}

static int __attribute__((unused)) ev_run_conn(int conn, unsigned svc_idx)
{
    struct ev_session *s;
    ev_probe_timer();
    ev_reset();
    ev_max_sessions = 1;
    ev_reserve_sockets = 0;
    ev_once = 1;
    ev_once_started = 1;
    ev_telnet = (unsigned char)is_telnet(&cfg.svc[svc_idx]);
    s = &ev_slots[0];
    s->state = EV_STARTING;
    s->svc = (unsigned char)svc_idx;
    s->conn = conn;
    s->wr_fd = s->rd_fd = -1;
    s->pid = 0;
    ev_start_session(s);
    if (s->state == EV_FREE)
        return 0;
    return ev_loop();
}

static int parse_quota(const char *s, unsigned *out)
{
    unsigned v = 0;
    unsigned n = 0;
    if (!s || !*s)
        return -1;
    while (*s) {
        unsigned digit;
        if (*s < '0' || *s > '9' || ++n > 5)
            return -1;
        digit = (unsigned)(*s - '0');
        /* Range-check before the multiply: 16-bit unsigned would wrap
         * 65536 back to 0 and silently disable the reserve. */
        if (v > 6553u || (v == 6553u && digit > 5u))
            return -1;
        v = v * 10u + digit;
        ++s;
    }
    *out = v;
    return 0;
}

static void bad_quota(const char *opt, const char *val)
{
    out_str(2, "inetd: invalid ");
    out_str(2, opt);
    out_str(2, " ");
    out_str(2, val ? val : "(missing)");
    out_str(2, " (unsupported quota)\n");
}

int main(int argc, char *argv[])
{
    const char *conf = "/etc/inetd.conf";
    int once = 0, i, bound = 0, want = AUTO, explicit_max = 0;
    unsigned max_sessions = INETD_DEFAULT_MAX_SESSIONS;
    unsigned reserve_sockets = INETD_DEFAULT_RESERVE_SOCKETS;
    const char *err = 0;
    int fd;
    size_t n;

    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        out_str(2, "usage: inetd [-f /etc/inetd.conf] [-1] [--direct|--netd] [--max-sessions N] [--reserve-sockets N]\n");
        return 0;
    }
    for (i = 1; i < argc; ++i) {
        const char *a = argv[i];
        const char *val = 0;
        if (strcmp(a, "-1") == 0) {
            once = 1;
        } else if (strcmp(a, "-f") == 0 && i + 1 < argc) {
            conf = argv[++i];
        } else if (strcmp(a, "--direct") == 0) {
            want = DIRECT;
        } else if (strcmp(a, "--netd") == 0) {
            want = NETD;
        } else if (strcmp(a, "--max-sessions") == 0 ||
                   strncmp(a, "--max-sessions=", 15) == 0) {
            if (a[14] == '=')
                val = a + 15;
            else if (i + 1 < argc)
                val = argv[++i];
            if (!val || parse_quota(val, &max_sessions) < 0 ||
                max_sessions > INETD_MAX_SESSIONS) {
                bad_quota("--max-sessions", val);
                return 1;
            }
            explicit_max = 1;
        } else if (strcmp(a, "--reserve-sockets") == 0 ||
                   strncmp(a, "--reserve-sockets=", 18) == 0) {
            if (a[17] == '=')
                val = a + 18;
            else if (i + 1 < argc)
                val = argv[++i];
            if (!val || parse_quota(val, &reserve_sockets) < 0) {
                bad_quota("--reserve-sockets", val);
                return 1;
            }
        } else {
            out_str(2, "usage: inetd [-f /etc/inetd.conf] [-1] [--direct|--netd] [--max-sessions N] [--reserve-sockets N]\n");
            return 1;
        }
    }
    if (!inetd_quota_valid(max_sessions, reserve_sockets)) {
        out_str(2, "inetd: invalid --max-sessions/--reserve-sockets (unsupported quota)\n");
        return 1;
    }

    /* A2-1643: open/read, not fopen -- no FILE/heap allocation. */
    fd = open(conf, O_RDONLY);
    if (fd < 0) {
        out_str(2, "inetd: cannot read ");
        out_str(2, conf);
        out_str(2, "\n");
        return 1;
    }
    n = 0;
    for (;;) {
        ssize_t r = read(fd, text + n, sizeof text - 1 - n);
        if (r <= 0)
            break;
        n += (size_t)r;
        if (n >= sizeof text - 1)
            break;
    }
    close(fd);
    text[n] = '\0';
    if (inetd_parse(text, &cfg, &err) != 0) {
        out_str(2, "inetd: ");
        out_str(2, conf);
        out_str(2, ": ");
        out_str(2, err ? err : "parse error");
        out_str(2, "\n");
        return 1;
    }
    if (cfg.n == 0) {
        out_str(2, "inetd: ");
        out_str(2, conf);
        out_str(2, " has no services\n");
        return 1;
    }

    /* A2-3525: RFC A2-3481 §3 gates a timerless kernel's *multi-session*
     * sleep target.  The event relay still serves one session on the
     * kernel's VBL-bounded SYS_POLL deadline (the deadline low byte is
     * the frame count; no elapsed-time budget is claimed on that path),
     * so a stock timerless //e keeps a single-session fallback instead
     * of refusing all transports. */
    max_sessions = ev_session_cap(max_sessions, explicit_max);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    /* A2-1246: transport. Single telnet on the chip gets the quota-aware
     * direct listener; multi-service and --netd keep the legacy path. */
    net_prefer_ksock(want == DIRECT || (want == AUTO && cfg.n == 1));
#ifndef INETD_HOST_TEST
    /* --direct: refuse the serial gateway instead of falling back to it. */
    net_refuse_gateway(want == DIRECT);
#endif
    for (i = 0; i < cfg.n; ++i) {
        unsigned actual = 0;
        int id;
        if (want != NETD && cfg.n == 1 && is_telnet(&cfg.svc[i]))
            id = net_listen_quota((unsigned)cfg.svc[i].port,
                                  reserve_sockets, &actual);
        else
            id = net_listen((unsigned)cfg.svc[i].port, &actual);
        listeners[i] = id;
        if (id < 0) {
            out_str(2, "inetd: listen :");
            out_uint(2, (unsigned)cfg.svc[i].port);
            out_str(2, " failed\n");
        } else {
            ++bound;
            out_str(1, "inetd: ");
            out_str(1, cfg.svc[i].prog);
            out_str(1, " on port ");
            out_uint(1, actual);
            out_str(1, " (listener ");
            out_uint(1, (unsigned)id);
            out_str(1, ")\n");
        }
    }
    if (bound == 0) {
        out_str(2, "inetd: no listeners bound\n");
        return 1;
    }
    if (want == DIRECT && bound != cfg.n) {
        for (i = 0; i < cfg.n; ++i)
            if (listeners[i] >= 0)
                net_listen_close((unsigned)listeners[i]);
        out_str(2, "inetd: --direct needs chip sockets for every listener\n");
        return 1;
    }
    if (want == DIRECT) {
        for (i = 0; i < cfg.n; ++i)
            if (listeners[i] >= 0 && !NET_IS_CHIP((unsigned)listeners[i]))
                break;
        if (i < cfg.n) {
            for (i = 0; i < cfg.n; ++i)
                if (listeners[i] >= 0)
                    net_listen_close((unsigned)listeners[i]);
            out_str(2, "inetd: --direct: no chip socket (gateway fallback refused)\n");
            return 1;
        }
    }

    if (cfg.n == 1 && is_telnet(&cfg.svc[0]) && listeners[0] >= 0 &&
        NET_IS_CHIP((unsigned)listeners[0]) && want != NETD) {
        int id = listeners[0];
        listeners[0] = -1;
        i = ev_run(id, (unsigned)cfg.svc[0].port, max_sessions,
                   reserve_sockets, once);
        return i < 0 ? 1 : 0;
    }

    while (!stop) {
        int served = 0;
        for (i = 0; i < cfg.n; ++i) {
            int fl;
            if (listeners[i] < 0)
                continue;
            fl = net_listen_poll((unsigned)listeners[i]);
            if (fl > 0 && (fl & NET_POLL_IN)) {
                int conn = net_accept((unsigned)listeners[i]);
                if (conn > 0) {
                    int chip = NET_IS_CHIP((unsigned)conn);
                    if (chip) {
                        net_listen_close((unsigned)listeners[i]);
                        listeners[i] = -1;
                    }
                    (void)ev_run_conn(conn, (unsigned)i);
                    served = 1;
                    if (once || stop)
                        goto done;
                    if (chip) {
                        listeners[i] = relisten(cfg.svc[i].port);
                        if (listeners[i] < 0) {
                            out_str(2, "inetd: cannot reopen port ");
                            out_uint(2, (unsigned)cfg.svc[i].port);
                            out_str(2, "\n");
                            return 1;
                        }
                    }
                }
            } else if (fl < 0 && errno == ENOSYS) {
                maux_poll(0, ev_poll_deadline(1));
            }
        }
        if (!served)
            maux_poll(0, ev_poll_deadline(INETD_LISTEN_POLL_TICKS));
    }
done:
    for (i = 0; i < cfg.n; ++i)
        if (listeners[i] >= 0)
            net_listen_close((unsigned)listeners[i]);
    return 0;
}
