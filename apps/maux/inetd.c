/* inetd -- minimal maux internet super-server (M6 item #5).
 *
 *   inetd [-f /etc/inetd.conf] [-1] [--direct|--netd]
 *
 * Reads /etc/inetd.conf (inetd_conf.h), opens one TCP listener per entry
 * (net_listen), and for each accepted connection spawns the configured
 * program: telnet services get a kernel PTY slave (A2-1383, see serve()),
 * other services get pipes. Either way the bridge is full duplex:
 * bridging socket and child in
 * TRUE FULL DUPLEX: net_poll() for the socket and
 * maux_poll(MAUX_POLL_FD(from_child[0]), deadline) for the child (pipe read
 * ends ARE pollable on maux; the console is not). Port 23 or a program named
 * *telnetd* enables the server-side RFC 854 filter (telnetd_iac.h).
 * -1 serves one connection then exits cleanly (deterministic MAME runs).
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
#include <errno.h>
#include <fcntl.h>
#include <maux.h>
#include <net.h>
#include <signal.h>
#include <stdio.h>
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

/* A2-1246: transport selection (the httpd --direct/--netd pattern). */
enum { AUTO, DIRECT, NETD };

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static int write_all(int fd, const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int w = write(fd, p + off, n - off);
        if (w <= 0)
            return -1;
        off += (unsigned)w;
    }
    return 0;
}

/* Socket -> child. On a PTY the bytes must pass pr_to_master first
 * (CRLF folds to the kernel's $8D commit, ^C/^D stay plain); on a
 * pipe the IAC-filtered bytes go through untouched. */
static int child_write(struct pr_state *pr, int use_pty, int fd,
                       const unsigned char *p, unsigned n)
{
    if (!use_pty)
        return write_all(fd, p, n);
    while (n) {
        unsigned char tmp[128];
        unsigned chunk = n > sizeof tmp ? sizeof tmp : n;
        unsigned m = pr_to_master(pr, p, chunk, tmp);

        if (m && write_all(fd, tmp, m) < 0)
            return -1;
        p += chunk;
        n -= chunk;
    }
    return 0;
}

static unsigned net_write_all(const unsigned char *p, unsigned n)
{
    unsigned off = 0;
    while (off < n) {
        int w = net_write(p + off, n - off);
        if (w <= 0)
            return off;
        off += (unsigned)w;
    }
    return off;
}

/* A2-1083: the inbound IAC filter is the identity while it is at rest and
 * the chunk holds no CR (line-ending fold) or IAC (command). Detecting
 * that lets the bridge hand a whole read to the child in one write
 * instead of looping one byte and one write per byte. */
static int ib_has_ctl(const unsigned char *p, int n)
{
    int i;

    for (i = 0; i < n; ++i)
        if (p[i] == '\r' || p[i] == TD_IAC)
            return 1;
    return 0;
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

/* A2-1293: a child's fds 0-2 are pipes, so maux programs write "maux
 * text" there -- ASCII with bit 7 set and CR as the newline (the same
 * discipline getty_core.h names). Fold it back to 7-bit text with '\n'
 * line ends; the telnet escape below turns those into NVT CRLF. A CR LF
 * pair is one line end, and NULs are dropped. */
static unsigned untext(const unsigned char *in, unsigned n, unsigned char *out,
                       int *last_cr)
{
    unsigned i, m = 0;

    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)(in[i] & 0x7F);
        if (c == '\n' && *last_cr) {
            *last_cr = 0;
            continue;
        }
        *last_cr = (c == '\r');
        if (c == '\r' || c == '\n')
            out[m++] = '\n';
        else if (c)
            out[m++] = c;
    }
    return m;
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
#define INETD_LISTEN_POLL_TICKS 12      /* idle listener: 200 ms */
/* A2-2965: telnet child->client TX is batched into a 512 B buffer
 * (the W5100 socket layer's SK_CAP in w5100.s) and flushed once per
 * full buffer, cutting a 250-line burst from ~432 net_write() calls
 * to ~24. The tail flushes before the next wait, so interactive
 * echo is never held. */
#define INETD_TX_CAP 512                /* TX batch buffer bytes */
/* A2-3260: a child that never goes quiet must not keep serve() in the
 * drain loop, away from client input (^C, IAC) and stop.  A telnet
 * drain ends after this many child reads (16 x 128 B = 2 KiB in, about
 * four full buffers); any other service ends after one. */
#define INETD_DRAIN_READS 16
/* A2-2430/A2-2965: a connected but quiet session still paid ten chip
 * checks a second (sim, one idle telnet user: 89.3% -> 83.6% idle,
 * SYS_POLL 15.6 -> 30/s).  The in-session chip check now follows a
 * 3-stage adaptive cadence keyed on the tick of the last byte either
 * way: every 2 ticks (33 ms) for the first ~1.5 s after traffic
 * (actively typing -- keystroke latency cut 3x vs the old flat
 * 100 ms), then every 6 ticks (100 ms) for ~10 s, then every 18
 * ticks (300 ms) when truly idle (preserving the A2-2430 idle-CPU
 * win).  Child output is unaffected (the PTY wait returns the
 * moment it is readable); only the first keystroke after a long
 * quiet spell can wait up to 300 ms for the chip. */
#define INETD_SESSION_FAST_TICKS 2      /* actively typing: 33 ms */
#define INETD_SESSION_ACTIVE_TICKS 90   /* fast stage span: ~1.5 s */
#define INETD_SESSION_MID_TICKS 6       /* recent activity: 100 ms */
#define INETD_SESSION_MID_SPAN_TICKS 600 /* mid stage span: ~10 s */
#define INETD_SESSION_IDLE_TICKS 18     /* truly idle: 300 ms */
static void child_terminate(pid_t pid)
{
    unsigned long start = (unsigned long)clock();
    int st, termed = 0;

    for (;;) {
        unsigned long now;
        pid_t w = waitpid(pid, &st, WNOHANG);

        if (w == pid || (w < 0 && errno != EINTR))
            break;                      /* exited on its own, reaped */
        now = (unsigned long)clock();
        if (!termed && (long)(now - (start + INETD_GRACE_TICKS)) >= 0) {
            (void)kill(pid, SIGTERM);
            termed = 1;
        }
        if ((long)(now - (start + INETD_REAP_TICKS)) >= 0) {
            (void)kill(pid, SIGKILL);
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            break;
        }
        maux_poll(0, now + 1UL);        /* one tick */
    }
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
        maux_poll(0, (unsigned long)clock() + 1UL);  /* one tick */
    }
    return -1;
}

/* A2-1383: telnet services run on a kernel PTY slave (isatty() == 1,
 * 80x24, canonical/raw discipline, kernel ^C/^D) instead of pipes, so
 * vi/top/less/stty/passwd see a real terminal. Non-telnet services
 * (httpd and friends) keep pipes -- line discipline would corrupt
 * their byte stream. INETD_HOST_TEST keeps the A2-1293 pipe bridge. */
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

static void serve(int conn, const struct inetd_service *svc)
{
    int to_child[2], from_child[2];
    int wr_fd = -1, rd_fd = -1;         /* socket->child / child->socket */
    char *argv[INETD_MAX_ARGS + 1];
    unsigned char actions[11];
    unsigned char buf[128], out[2], rpy[4];
    struct td_iac iac;
    struct pr_state pr;
    int pty_active = 0;
    pid_t pid;
    int i, telnet = is_telnet(svc);
    int out_cr = 0;                     /* untext: last byte was a line end */
    unsigned long last_act = 0;         /* A2-2965: tick of last traffic */
    static unsigned char txbuf[INETD_TX_CAP];
    unsigned txlen = 0;
    int utmp_on = 0;                    /* telnet session record is live */
    char utmp_line[UT_LINE];            /* "ptysN" */
    const char *utmp_path = 0;          /* where it was written */

    memset(&pr, 0, sizeof pr);
#ifndef INETD_HOST_TEST
    if (telnet) {
        pty_active = 1;
        int slave = -1, pty_idx = -1;

        if (pty_open_any(&wr_fd, &slave, &pty_idx) < 0) {
            /* Fail closed: all four pairs busy, drop the session. */
            fprintf(stderr, "inetd: no free PTY pair for %s\n", svc->prog);
            goto close_conn;
        }
        rd_fd = wr_fd;                  /* one master fd, read+write */
        ut_pty_line(utmp_line, pty_idx);
        {
            int na = 0;
            const char *prog = svc->prog;

            if (telnet_login_gated(svc)) {
                /* A2-1616: record the line so login names it, then run
                 * login on the session's PTY instead of the shell. */
                prog = "/bin/login";
                argv[na++] = (char *)prog;
                argv[na++] = (char *)"-r";
                argv[na++] = (char *)"-l";
                argv[na++] = utmp_line;
            } else {
                /* The slave is a tty, so the pipe workaround "-i" (msh
                 * would otherwise slurp a pipe to EOF) is dropped:
                 * without it msh stages raw mode itself and registers
                 * its fg jobs, which is what makes kernel ^C reach the
                 * running job. */
                for (i = 0; i < svc->nargs; ++i)
                    if (strcmp(svc->args[i], "-i") != 0)
                        argv[na++] = (char *)svc->args[i];
            }
            argv[na] = 0;
            actions[0] = MAUX_FDACT_DUP; actions[1] = 0; actions[2] = (unsigned char)slave;
            actions[3] = MAUX_FDACT_DUP; actions[4] = 1; actions[5] = (unsigned char)slave;
            actions[6] = MAUX_FDACT_DUP; actions[7] = 2; actions[8] = (unsigned char)slave;
            actions[9] = MAUX_FDACT_END; actions[10] = 0;
            /* Spawn inherits fds 0-2 only. The gateway connection stays here. */
            pid = maux_spawn(prog, argv, actions, maux_environ);
        }
        close(slave);
        if (pid < 0) {
            close(wr_fd);
            fprintf(stderr, "inetd: cannot spawn %s\n", svc->prog);
            goto close_conn;
        }
        /* A2-1616: the session's utmp record, so who/w list the telnet
         * line (ptysN) while it is live.  login rewrites it with the
         * real user when LOGIN_REQUIRED gated the session. */
        {
            struct utmp_ent e;
            const char *user = getenv("USER");
            unsigned n;

            if (!user || !*user)
                user = "root";
            memset(&e, 0, sizeof e);
            e.type = UT_USER;
            e.pid = (unsigned char)pid;
            e.getty = (unsigned char)getpid();
            /* memset above pads the fields; keep the strncpy helper out of
             * a tool whose whole image has ~1.4 KB of room. */
            n = (unsigned)strlen(utmp_line);
            if (n >= UT_LINE)
                n = UT_LINE - 1;
            memcpy(e.line, utmp_line, n);
            n = (unsigned)strlen(user);
            if (n >= UT_NAME)
                n = UT_NAME - 1;
            memcpy(e.user, user, n);
            /* 0 = "no clock": who/w print --:-- (wc_clock).  time()
             * drags the whole ProDOS-date module into a tool with ~5 KB
             * of total headroom; login rewrites the record with the real
             * time whenever LOGIN_REQUIRED gates the session. */
            e.login = 0;
            utmp_path = ut_append(&e);
            utmp_on = 1;
        }
        goto spawned;
    }
#endif
    if (pipe(to_child) < 0) {
        fprintf(stderr, "inetd: pipe failed\n");
        goto close_conn;
    }
    if (pipe(from_child) < 0) {
        close(to_child[0]);
        close(to_child[1]);
        fprintf(stderr, "inetd: pipe failed\n");
        goto close_conn;
    }
    wr_fd = to_child[1];
    rd_fd = from_child[0];
    for (i = 0; i < svc->nargs; ++i)
        argv[i] = (char *)svc->args[i];
    argv[svc->nargs] = 0;
    /* Spawn inherits fds 0-2 only. The gateway connection stays here. */
    actions[0] = MAUX_FDACT_DUP; actions[1] = 0; actions[2] = to_child[0];
    actions[3] = MAUX_FDACT_DUP; actions[4] = 1; actions[5] = from_child[1];
    actions[6] = MAUX_FDACT_DUP; actions[7] = 2; actions[8] = from_child[1];
    actions[9] = MAUX_FDACT_END; actions[10] = 0;
    pid = maux_spawn(svc->prog, argv, actions, maux_environ);
    close(to_child[0]);
    close(from_child[1]);
    if (pid < 0) {
        close(to_child[1]);
        close(from_child[0]);
        fprintf(stderr, "inetd: cannot spawn %s\n", svc->prog);
        goto close_conn;
    }
#ifndef INETD_HOST_TEST
spawned:
#endif
    net_set_conn((unsigned)conn);
    td_init(&iac);
    last_act = (unsigned long)clock();
    txlen = 0;
    if (telnet) {
        unsigned char init[6];
        (void)net_write_all(init, td_initial(init));
    }

    for (;;) {
        int flags;
        if (stop)
            break;
        flags = net_poll();
        if (flags < 0)
            break;
        if (flags & NET_POLL_NVAL)
            break;
        if (flags & (NET_POLL_IN | NET_POLL_ERR)) {
            int r = net_read(buf, sizeof buf);
            if (r <= 0)
                break;                      /* client EOF / error */
            last_act = (unsigned long)clock();
            if (iac.state == TDS_DATA && !ib_has_ctl(buf, r)) {
                /* A2-1083: identity chunk -- one write, not r. */
                if (child_write(&pr, pty_active, wr_fd, buf, (unsigned)r) < 0)
                    goto session_end;
            } else {
                /* A2-1083: the filter can rewrite or swallow bytes, so run
                 * it per byte, but collect its output and hand the child
                 * one write per flush instead of one write per byte. */
                unsigned char obuf[sizeof buf * 2];
                unsigned on = 0;

                for (i = 0; i < r; ++i) {
                    unsigned ol, rl;
                    td_feed(&iac, buf[i], out, &ol, rpy, &rl);
                    if (ol) {
                        if (on + 2 > sizeof obuf) {
                            if (child_write(&pr, pty_active, wr_fd, obuf, on) < 0)
                                goto session_end;
                            on = 0;
                        }
                        obuf[on++] = out[0];
                        if (ol > 1)
                            obuf[on++] = out[1];
                    }
                    if (rl) {
                        /* A2-3260: queued output goes first, so a reply
                         * never lands inside a split IAC or CR LF pair. */
                        if (txlen) {
                            if (net_write_all(txbuf, txlen) == 0)
                                goto session_end;
                            txlen = 0;
                        }
                        (void)net_write_all(rpy, rl);
                    }
                }
                if (on && child_write(&pr, pty_active, wr_fd, obuf, on) < 0)
                    goto session_end;
            }
        } else if (flags & (NET_POLL_HUP | NET_POLL_FIN)) {
            break;                          /* client closed */
        }

        /* child -> client: wait at the adaptive cadence, then drain
         * every ready chunk into the TX batch buffer (A2-2965).
         * The first wait uses the cadence stage; drain polls use a
         * zero timeout so a burst is escaped and flushed in full
         * buffers without re-waiting between pipe reads.  A drain that
         * hits INETD_DRAIN_READS goes back for client input and keeps
         * its partial buffer; the tail goes out when the child idles. */
        {
            unsigned long since = (unsigned long)clock() - last_act;
            unsigned long wait = since < INETD_SESSION_ACTIVE_TICKS
                                     ? INETD_SESSION_FAST_TICKS
                                     : since < INETD_SESSION_MID_SPAN_TICKS
                                           ? INETD_SESSION_MID_TICKS
                                           : INETD_SESSION_IDLE_TICKS;
            int drained = txlen != 0;   /* never wait on queued output */
            unsigned reads = 0;
            int more = 0;               /* left with the child still ready */

            for (;;) {
                int pr, n;

                if (stop)
                    break;
                if (reads >= (telnet ? INETD_DRAIN_READS : 1)) {
                    more = 1;
                    break;
                }
                pr = maux_poll(MAUX_POLL_FD(rd_fd),
                               (unsigned long)clock() + (drained ? 0UL : wait));

                if (pr < 0 && errno == EINTR) {
                    drained = 1;
                    continue;
                }
                if (pr <= 0)
                    break;
                ++reads;
                n = read(rd_fd, buf, sizeof buf);
                if (n == 0) {           /* child closed stdout: end */
                    if (telnet && txlen) {
                        (void)net_write_all(txbuf, txlen);
                        txlen = 0;
                    }
                    goto session_end;
                }
                if (n < 0) {
                    /* A2-2215: a readiness race can leave EAGAIN here; a
                     * negative length must never widen into the relay's
                     * unsigned length.  Retry transient, end on hard. */
                    if (errno == EAGAIN || errno == EINTR) {
                        drained = 1;
                        continue;
                    }
                    goto session_end;
                }
                last_act = (unsigned long)clock();
                drained = 1;
                if (!telnet) {
                    /* A2-1083: td_escape is the identity -- one write. */
                    if (net_write_all(buf, (unsigned)n) == 0)
                        goto session_end;
                } else {
                    /* A2-1293 + A2-2965: untext the chunk, then escape
                     * into the batch buffer; flush once per full
                     * 512 B, never per line or per escape. */
                    unsigned char abuf[sizeof buf];
                    unsigned an = untext(buf, (unsigned)n, abuf, &out_cr);
                    unsigned j;

                    for (j = 0; j < an; ++j) {
                        unsigned char c = abuf[j];
                        unsigned char esc[2];
                        unsigned el = (c == '\n' || c == TD_IAC)
                                          ? td_escape(c, esc, 1)
                                          : 0;
                        unsigned e;

                        for (e = 0; e < (el ? el : 1); ++e) {
                            if (txlen >= INETD_TX_CAP) {
                                if (net_write_all(txbuf, txlen) == 0)
                                    goto session_end;
                                txlen = 0;
                            }
                            txbuf[txlen++] = el ? esc[e] : c;
                        }
                    }
                }
            }
            if (telnet && txlen && !more) {
                if (net_write_all(txbuf, txlen) == 0)
                    goto session_end;
                txlen = 0;
            }
        }
    }
    if (txlen)                          /* A2-3260: stop or client FIN */
        (void)net_write_all(txbuf, txlen);
session_end:
    if (utmp_on && utmp_path)
        ut_drop(utmp_path, utmp_line);          /* no stale telnet record */
    if (pty_active)
        close(wr_fd);                   /* the master; slave is the child's */
    else {
        close(to_child[1]);
        close(from_child[0]);
    }
    child_terminate(pid);               /* A2-1531: no unbounded waitpid */
close_conn:
    net_set_conn((unsigned)conn);
    net_close();
}

int main(int argc, char *argv[])
{
    if (cli_help(argc, argv, CLI_H_PLAIN)) {
        fprintf(stderr, "usage: inetd [-f /etc/inetd.conf] [-1] [--direct|--netd]\n");
        return 0;
    }
    const char *conf = "/etc/inetd.conf";
    int once = 0, i, bound = 0, want = AUTO;
    /* A2-1616: static, not a 816-byte soft-stack frame -- the session utmp
     * record and LOGIN_REQUIRED scan leave inetd ~1.4 KB of room below
     * $BF00, and check-tool-stack wants frame + 256. */
    static struct inetd_conf cfg;
    const char *err = 0;
    int fd;
    static char text[INETD_CONF_TEXT_MAX];
    size_t n;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-1") == 0)
            once = 1;
        else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc)
            conf = argv[++i];
        else if (strcmp(argv[i], "--direct") == 0)
            want = DIRECT;
        else if (strcmp(argv[i], "--netd") == 0)
            want = NETD;
        else {
            fprintf(stderr, "usage: inetd [-f /etc/inetd.conf] [-1] [--direct|--netd]\n");
            return 1;
        }
    }
    /* A2-1643: open/read, not fopen -- fopen mallocs a FILE + buffer, and
     * the folded image leaves __heap_start at or past the 2 KiB soft-stack
     * reserve, so malloc had no heap: fopen failed and inetd exited at
     * boot (no port-23 listener). inetd now allocates nothing. */
    fd = open(conf, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "inetd: cannot read %s\n", conf);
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
        fprintf(stderr, "inetd: %s: %s\n", conf, err ? err : "parse error");
        return 1;
    }
    if (cfg.n == 0) {
        fprintf(stderr, "inetd: %s has no services\n", conf);
        return 1;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    /* A chip session needs four pipe fds plus its accepted socket.
     * A single-service configuration can lend the listener's fd to serve().
     * A2-1246: --direct asks for the chip for every listener; --netd forces
     * the gateway; AUTO keeps the single-service chip preference. */
    net_prefer_ksock(want == DIRECT || (want == AUTO && cfg.n == 1));
    for (i = 0; i < cfg.n; ++i) {
        unsigned actual = 0;
        int id = net_listen((unsigned)cfg.svc[i].port, &actual);
        listeners[i] = id;
        if (id < 0) {
            fprintf(stderr, "inetd: listen :%u failed\n", cfg.svc[i].port);
        } else {
            ++bound;
            printf("inetd: %s on port %u (listener %d)\n", cfg.svc[i].prog, actual, id);
        }
    }
    fflush(stdout);
    if (bound == 0) {
        fprintf(stderr, "inetd: no listeners bound\n");
        return 1;
    }
    if (want == DIRECT && bound != cfg.n) {
        for (i = 0; i < cfg.n; ++i)
            if (listeners[i] >= 0)
                net_listen_close((unsigned)listeners[i]);
        fprintf(stderr, "inetd: --direct needs chip sockets for every listener\n");
        return 1;
    }
    if (want == DIRECT) {
        /* net_listen falls back to the gateway on ENODEV/ENOSYS/EINVAL;
         * --direct must not silently accept that fallback. */
        for (i = 0; i < cfg.n; ++i)
            if (listeners[i] >= 0 && !NET_IS_CHIP((unsigned)listeners[i]))
                break;
        if (i < cfg.n) {
            for (i = 0; i < cfg.n; ++i)
                if (listeners[i] >= 0)
                    net_listen_close((unsigned)listeners[i]);
            fprintf(stderr, "inetd: --direct: no chip socket (gateway fallback refused)\n");
            return 1;
        }
    }

    while (!stop) {
        int served = 0;
        for (i = 0; i < cfg.n; ++i) {        /* listeners[i] <-> cfg.svc[i] */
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
                    serve(conn, &cfg.svc[i]);
                    served = 1;
                    if (once || stop)
                        goto done;
                    if (chip) {
                        listeners[i] = relisten(cfg.svc[i].port);
                        if (listeners[i] < 0) {
                            fprintf(stderr, "inetd: cannot reopen port %u\n", cfg.svc[i].port);
                            return 1;
                        }
                    }
                }
            } else if (fl < 0 && errno == ENOSYS) {
                maux_poll(0, (unsigned long)clock() + 1UL);   /* no SYS_POLL */
            }
        }
        if (!served)
            maux_poll(0, (unsigned long)clock() + INETD_LISTEN_POLL_TICKS);
    }
done:
    for (i = 0; i < cfg.n; ++i)
        if (listeners[i] >= 0)
            net_listen_close((unsigned)listeners[i]);
    return 0;
}
