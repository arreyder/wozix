/* inetd_bridge_host_test.c -- A2-1293 HOST simulation of the inetd telnet
 * bridge.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux/test-double/inetd \
 *       apps/maux/inetd_bridge_host_test.c -o inetd_bridge_host_test
 *   inetd_bridge_host_test --expect broken|streaming [--conf PATH]
 *
 * The REAL apps/maux/inetd.c is compiled in (its main renamed) and its
 * shipped A2-3525 event relay (ev_run()/ev_loop()/ev_step_session()) is
 * driven over a host socketpair standing in for the accepted W5100
 * connection; no host-only relay implementation ships. The child is a
 * stand-in for /bin/msh that
 * copies msh.c's two stdin paths:
 *
 *   no -i: tty_raw(1) fails on a pipe, so msh slurp_fd(0)s until EOF and
 *          only then evaluates -- over an open connection nothing runs and
 *          nothing is produced (the A2-1293 root cause).
 *   -i:    the interactive line loop, prompt and echo, one command per
 *          line (what etc/inetd.conf must request, as getty already does).
 *
 * The child writes maux text exactly as the SDK write() on fds 0-2 does
 * (every byte | 0x80, '\n' -> CR) and reads maux text as the SDK read()
 * does (byte & 0x7F, CR -> '\n'), so the bridge's outbound line discipline
 * is exercised for real.
 *
 * --expect broken:    the greeting and IAC negotiation come back, but no
 *                     shell prompt and no ASCII command output; the child
 *                     evaluates only after the client closes (marker file).
 * --expect streaming: greeting + IAC WILL, the "msh$ " prompt, and
 *                     "HELLO\r\n" all arrive while the connection is open.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int shim_sock = -1;                 /* the accepted connection, guest fd 4 */

/* The real relay (ev_run()/ev_run_conn() are static; main is renamed out of
 * the way). INETD_HOST_TEST keeps the pipe bridge: /dev/pty* is guest-only;
 * the PTY relay core is covered by pty_relay_host_test instead. */
#define INETD_HOST_TEST 1
/* A2-3623: the relay's reads, so --expect nulcap can feed it a child that
 * never runs out of NULs (a real pipe drains at the host's whim). */
static int nul_reads = -1;          /* >= 0: serve NULs and count the calls */
static ssize_t relay_read(int fd, void *buf, size_t n)
{
    if (nul_reads < 0)
        return read(fd, buf, n);
    if (++nul_reads > 1000) {       /* an unbounded loop ends at EOF */
        return 0;
    }
    memset(buf, 0, n);
    return (ssize_t)n;
}
#define read(fd, buf, n) relay_read(fd, buf, n)
#define main inetd_program_main
#ifndef INETD_SRC
#define INETD_SRC "inetd.c"         /* -DINETD_SRC=<pre-fix copy> (A2-1531) */
#endif
#include INETD_SRC
#undef main
#undef read

/* ------------------------------------------------------------------ */
/* POSIX doubles for the maux SDK surface inetd.c names               */
/* ------------------------------------------------------------------ */

char **maux_environ = 0;

static int env_on(const char *name)
{
    const char *s = getenv(name);
    return s && *s && strcmp(s, "0") != 0;
}

static long clock_scale(void)
{
    const char *s = getenv("A2_BRIDGE_CLOCK_SCALE");
    long v = (s && *s) ? atol(s) : 1;
    return v > 0 ? v : 1;
}

clock_t clock(void)
{
    struct timespec ts;
    long scale = clock_scale();
    if (env_on("A2_BRIDGE_TIMERLESS"))
        return (clock_t)-1;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return (clock_t)0;
    return (clock_t)(((long long)ts.tv_sec * 60 +
                      (long long)ts.tv_nsec / 16666667L) * scale);
}

static int ev_mock_arm, ev_mock_conn_ready;
static const int EV_MOCK_LISTENER = 1;

int maux_poll(unsigned char mask, unsigned long deadline)
{
    struct pollfd p[8];
    int n = 0, i, r;
    int timeout = -1;
    unsigned char ready = 0;

    if (deadline) {
        long scale = clock_scale();
        if (env_on("A2_BRIDGE_TIMERLESS")) {
            /* A2-3525: the timerless relay passes the VBL frame count. */
            long long ms = (long long)deadline * 1000 / (60 * scale);
            timeout = ms <= 0 ? 1 : (int)ms;
        } else {
            long long left = (long long)(deadline - (unsigned long)clock());
            long long ms = left * 1000 / (60 * scale);
            timeout = left <= 0 ? 0 : (ms <= 0 ? 1 : (int)ms);
        }
    }
    for (i = 0; i < 8; ++i) {
        if (!(mask & (1u << i)))
            continue;
        p[n].fd = i;
        p[n].events = POLLIN;
        p[n].revents = 0;
        ++n;
    }
    r = poll(p, (nfds_t)n, timeout);
    if (r < 0)
        return -1;
    if (r == 0)
        return 0;
    for (i = 0; i < n; ++i)
        if (p[i].revents)
            ready = (unsigned char)(ready | (1u << p[i].fd));
    return ready;
}

/* The child stand-in: msh.c's two paths, SDK text I/O. */
static void marker(void)
{
    const char *path = getenv("A2_BRIDGE_MARKER");
    FILE *f;
    if (!path || !*path)
        return;
    f = fopen(path, "w");
    if (f) {
        fputs("ran\n", f);
        fclose(f);
    }
}

static void cwrite(int fd, const char *s, int n)
{
    unsigned char buf[512];
    int i;
    if (n > (int)sizeof buf)
        n = (int)sizeof buf;
    for (i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n')
            c = 0x0D;
        buf[i] = (unsigned char)(c | 0x80);     /* SDK write() on fds 0-2 */
    }
    for (i = 0; i < n;) {
        ssize_t w = write(fd, buf + i, (size_t)(n - i));
        if (w <= 0)
            break;
        i += (int)w;
    }
}

static int cread_line(char *out, int cap)
{
    int n = 0;
    for (;;) {
        unsigned char c;
        ssize_t r = read(0, &c, 1);
        if (r <= 0)
            return -1;
        c = (unsigned char)(c & 0x7F);          /* SDK read() on fds 0-2 */
        if (c == 0x0D)
            c = '\n';
        if (c == '\n') {
            out[n] = '\0';
            return n;
        }
        if (n < cap - 1)
            out[n++] = (char)c;
    }
}

#define CHATTER_LINES 256              /* 16 KiB, far past the 512 B TX */
#define TAIL_BYTES 32

/* A2-3716: raw child output for --expect blank-lines.  Part 1 ends in
 * LF and part 2 starts with LF so the fold state must also cross a read
 * chunk boundary. */
static const unsigned char blank_wire_1[] = {
    'B','L','A','N','K','2','\n'
};
static const unsigned char blank_wire_2[] = {
    '\n','B','L','A','N','K','3','\n','\n','\n',
    'C','\r','\n','\n',
    'D','\n','\r','\n',
    'E','\n',0,'\n','T','A','I','L'
};
static const unsigned char blank_expect[] = {
    'B','L','A','N','K','2','\r','\n','\r','\n',
    'B','L','A','N','K','3','\r','\n','\r','\n','\r','\n',
    'C','\r','\n','\r','\n',
    'D','\r','\n','\r','\n',
    'E','\r','\n','\r','\n',
    'T','A','I','L'
};

static void child_eval(const char *line)
{
    int i;
    const char *lines = getenv("A2_BRIDGE_LINES");
    if (lines && *lines) {
        FILE *f = fopen(lines, "a");
        if (f) {
            fprintf(f, "%s\n", line);
            fclose(f);
        }
    }
    if (strcmp(line, "flood") != 0)
        marker();                       /* the flood marks its own ^C */
    if (strcmp(line, "exit") == 0)
        _exit(0);
    if (strcmp(line, "holdstdin") == 0) {
        /* A2-3525 backpressure case: go silent while the client fills
         * the host pipe / session RX queue, then wake and exit. */
        const char *sp = getenv("A2_BRIDGE_HOLD_START");
        const char *ms = getenv("A2_BRIDGE_HOLD_MS");
        long hold = (ms && *ms) ? atol(ms) : 1500;
        struct timespec ts;
        if (sp && *sp) {
            FILE *hf = fopen(sp, "w");
            if (hf) {
                fputs("held\n", hf);
                fclose(hf);
            }
        }
        if (hold < 0)
            hold = 0;
        ts.tv_sec = hold / 1000;
        ts.tv_nsec = (hold % 1000) * 1000000L;
        nanosleep(&ts, 0);
        return;
    }
    if (strcmp(line, "chatter") == 0) {
        /* RELAY-01: stdin is never read; once the client's paste has
         * backed up (A2_BRIDGE_GO appears), write output regardless. */
        const char *sp = getenv("A2_BRIDGE_HOLD_START");
        const char *go = getenv("A2_BRIDGE_GO");
        char b[64];
        int j;
        FILE *hf;
        /* A small stdin pipe (Linux F_SETPIPE_SZ) fills in a few relay
         * rounds, as the guest's 255 B M2S ring does. */
        if (fcntl(0, 1031, 4096) < 0)
            _exit(2);
        hf = sp && *sp ? fopen(sp, "w") : 0;
        if (hf) {
            fputs("held\n", hf);
            fclose(hf);
        }
        while (go && *go && access(go, F_OK) != 0)
            nanosleep(&(struct timespec){ 0, 5000000L }, 0);
        sleep(1);                       /* the pipe and RX queue fill */
        memset(b, 'y', sizeof b);
        b[63] = '\n';
        for (j = 0; j < CHATTER_LINES; ++j)
            cwrite(1, b, (int)sizeof b);
        sleep(2);                       /* >30 s of the scaled clock */
        /* The input side goes away with bytes still queued: the relay's
         * next write is EPIPE while output is still to come. */
        close(0);
        nanosleep(&(struct timespec){ 0, 300000000L }, 0);
        memset(b, 'z', sizeof b);
        cwrite(1, b, TAIL_BYTES);
        _exit(0);
    }
    if (strcmp(line, "short") == 0) {
        /* A2-3525 child-EOF drain case: a small burst then immediate
         * exit, so queued TX must survive a >500 ms net_write stall. */
        char b[128];
        int j;
        for (j = 0; j < 127; ++j)
            b[j] = 'A';
        b[127] = '\n';
        cwrite(1, b, 128);
        _exit(0);
    }
    if (strcmp(line, "burst") == 0) {
        /* A2-2965: 250 numbered lines for the TX-batching ratchet.
         * A2-3260: one write(), so all of it is ready at once and the
         * call count does not depend on how the host schedules us. */
        static unsigned char all[250 * 8];
        int at = 0;
        for (i = 0; i < 250; ++i) {
            char tmp[32];
            int j, m = snprintf(tmp, sizeof tmp, "line%03d\n", i);
            for (j = 0; j < m; ++j)         /* maux text, as cwrite() */
                all[at++] = (unsigned char)((tmp[j] == '\n' ? 0x0D : tmp[j]) | 0x80);
        }
        if (write(1, all, (size_t)at) != at)
            _exit(2);
    } else if (strcmp(line, "flood") == 0) {
        /* A2-3260: never go quiet; leave only when ^C arrives on stdin. */
        char block[512];
        memset(block, 'x', sizeof block);
        for (i = 63; i < (int)sizeof block; i += 64)
            block[i] = '\n';
        for (;;) {
            struct pollfd p;
            unsigned char c;
            p.fd = 0;
            p.events = POLLIN;
            p.revents = 0;
            if (poll(&p, 1, 0) > 0) {
                if (read(0, &c, 1) <= 0)
                    _exit(0);
                if ((c & 0x7F) == 3) {
                    marker();
                    _exit(0);
                }
            }
            cwrite(1, block, (int)sizeof block);
        }
    } else if (strcmp(line, "blanks") == 0) {
        /* A2-3716: raw child output with consecutive LFs / blank lines,
         * split across two writes. */
        size_t off;
        for (off = 0; off < sizeof blank_wire_1;) {
            ssize_t w = write(1, blank_wire_1 + off,
                              sizeof blank_wire_1 - off);
            if (w <= 0)
                break;
            off += (size_t)w;
        }
        nanosleep(&(struct timespec){ 0, 50000000L }, 0);
        for (off = 0; off < sizeof blank_wire_2;) {
            ssize_t w = write(1, blank_wire_2 + off,
                              sizeof blank_wire_2 - off);
            if (w <= 0)
                break;
            off += (size_t)w;
        }
        _exit(0);
    } else if (strncmp(line, "echo ", 5) == 0) {
        cwrite(1, line + 5, (int)strlen(line + 5));
        cwrite(1, "\n", 1);
    } else if (line[0]) {
        cwrite(2, "msh: not found\n", 15);
    }
}

/* A2-1531: a child that outlives its session, the way a guest shell
 * waiting on a foreground job (or a job that ignores EOF) does. */
static int bridge_stubborn(void)
{
    const char *s = getenv("A2_BRIDGE_STUBBORN");
    return s && *s && strcmp(s, "0") != 0;
}

static void child_linger(void)
{
    for (;;)
        pause();
}

static void record_child_pid(void)
{
    const char *path = getenv("A2_BRIDGE_CHILD_PID");
    FILE *f;

    if (!path || !*path)
        return;
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "%d\n", (int)getpid());
        fclose(f);
    }
}

/* A2-3514: the dump child must survive the bridge's child_terminate()
 * SIGTERM long enough to drain its stdin pipe to EOF and flush. */
static volatile sig_atomic_t dump_term;

static void dump_on_term(int sig)
{
    (void)sig;
    dump_term = 1;
}

static void child_main(char *const argv[])
{
    int i, opt_i = 0;
    record_child_pid();
    {
        /* A2-1533: record the exact bytes the child receives (the
         * harness compares them with cmp after the run). */
        const char *dump = getenv("A2_BRIDGE_DUMP");
        if (dump && *dump) {
            FILE *f = fopen(dump, "wb");
            struct sigaction sa;
            unsigned char c;
            /* A2-3514 (P0-INETD-BRIDGE-HOST-CRNUL-FLAKE): the old loop
             * buffered through FILE * and flushed only at fclose()
             * after EOF. serve() closes the child pipe, then
             * child_terminate() SIGTERMs ~2 ticks later; under host
             * load the child had not run yet, so SIGTERM killed it
             * before fclose and the buffered bytes (the whole 9-byte
             * crnul case) were lost -- an empty dump. Make the dump
             * unbuffered and let SIGTERM merely interrupt read():
             * keep draining to EOF (the pipe write end is already
             * closed, so EOF follows the buffered bytes), then flush. */
            memset(&sa, 0, sizeof sa);
            sa.sa_handler = dump_on_term;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;            /* no SA_RESTART: read() EINTRs */
            (void)sigaction(SIGTERM, &sa, 0);
            if (f)
                (void)setvbuf(f, 0, _IONBF, 0);
            for (;;) {
                ssize_t r = read(0, &c, 1);
                if (r > 0) {
                    if (f)
                        fputc(c, f);
                } else if (r == 0) {
                    break;              /* EOF: pipe write end closed */
                } else if (errno != EINTR) {
                    break;
                }
                /* EINTR (SIGTERM from child_terminate): loop and drain
                 * whatever the pipe still holds until true EOF. */
            }
            if (f)
                fclose(f);
            _exit(0);
        }
    }
    for (i = 0; argv && argv[i]; ++i)
        if (strcmp(argv[i], "-i") == 0)
            opt_i = 1;

    if (!opt_i) {
        /* msh.c without -i on a non-console fd 0: slurp_fd(0) to EOF. */
        char buf[4096];
        size_t n = 0;
        ssize_t r;
        char *line, *save;
        while (n < sizeof buf - 1 && (r = read(0, buf + n, sizeof buf - 1 - n)) > 0)
            n += (size_t)r;
        buf[n] = '\0';
        for (line = strtok_r(buf, "\n", &save); line; line = strtok_r(0, "\n", &save))
            child_eval(line);
        if (bridge_stubborn())
            child_linger();
        _exit(0);
    }
    for (;;) {
        char line[256];
        cwrite(1, "msh$ ", 5);
        if (cread_line(line, (int)sizeof line) < 0) {
            if (bridge_stubborn())
                child_linger();         /* A2-1531: EOF does not end it */
            _exit(0);
        }
        child_eval(line);
    }
}

int maux_spawn(const char *path, char *const argv[], const unsigned char *fdact,
               char *const envp[])
{
    pid_t pid = fork();
    (void)path;
    (void)envp;
    if (pid < 0)
        return -1;
    if (pid == 0) {
        const unsigned char *a = fdact;
        int fd;
        while (a && *a != MAUX_FDACT_END) {
            if (*a == MAUX_FDACT_DUP) {
                if (dup2(a[2], a[1]) < 0)
                    _exit(127);
            } else if (*a == MAUX_FDACT_CLOSE) {
                close(a[1]);
            }
            a += 3;
        }
        for (fd = 3; fd < 64; ++fd)             /* child inherits fds 0-2 only */
            close(fd);
        child_main(argv);
        _exit(127);
    }
    return (int)pid;
}

static int mock_listen_fail = 0, mock_listen_calls = 0;

void net_prefer_ksock(int enabled) { (void)enabled; }
int net_listen(unsigned port, unsigned *actual)
{
    ++mock_listen_calls;
    if (mock_listen_fail > 0) {         /* A2-1531: a chip still settling */
        --mock_listen_fail;
        errno = EAGAIN;
        return -1;
    }
    if (actual)
        *actual = port;
    return 1;
}
int net_listen_quota(unsigned port, unsigned reserve, unsigned *actual)
{
    (void)reserve;
    if (actual)
        *actual = port;
    if (mock_listen_fail > 0) {
        --mock_listen_fail;
        errno = EAGAIN;
        return -1;
    }
    return EV_MOCK_LISTENER;
}
int net_listen_reserved(unsigned port, unsigned reserve, unsigned *actual)
{
    return net_listen_quota(port, reserve, actual);
}
int net_listen_set_reserve(unsigned listener, unsigned reserve)
{
    (void)listener; (void)reserve;
    return 0;
}
int net_listen_arm(unsigned listener) { (void)listener; ev_mock_arm = 1; return 0; }
int net_listen_disarm(unsigned listener) { (void)listener; ev_mock_arm = 0; return 0; }
int net_listen_poll(unsigned id)
{
    (void)id;
    return ev_mock_arm && ev_mock_conn_ready ? NET_POLL_IN : 0;
}
int net_listen_close(unsigned id) { (void)id; ev_mock_arm = 0; return 0; }
int net_accept(unsigned listener) { (void)listener; errno = EAGAIN; return -1; }
int net_accept_noarm(unsigned listener)
{
    (void)listener;
    if (!ev_mock_conn_ready) {
        errno = EAGAIN;
        return -1;
    }
    ev_mock_conn_ready = 0;
    return 0x104;                       /* the host connection at fd 4 */
}
void net_nonblock(unsigned id, int set) { (void)id; (void)set; }
int maux_sigdispatch(void) { return 0; }
static struct { unsigned long ticks; } mock_tick = { 1 };
int maux_tick(struct maux_tickinfo *out)
{
    if (out) {
        out->mode = env_on("A2_BRIDGE_TIMERLESS") ? 0
                    : getenv("A2_BRIDGE_TICKMODE")
                          ? (unsigned char)atoi(getenv("A2_BRIDGE_TICKMODE"))
                          : 2;
        out->ticks = ++mock_tick.ticks;
    }
    return 0;
}
int maux_kstat_sys(struct maux_kstat_sys *out)
{
    if (out) {
        memset(out, 0, sizeof *out);
        out->oft_max = 16;
        out->oft_used = 7;
        out->pipes_max = 8;
        out->pipes_used = 4;
        out->banks_total = 48;
        out->banks_free = 10;
        out->timer_mode = 2;
    }
    return 0;
}

int net_poll(void)
{
    struct pollfd p;
    int r, f = 0;
    p.fd = shim_sock;
    p.events = POLLIN;
    p.revents = 0;
    r = poll(&p, 1, 0);
    if (r < 0)
        return -1;
    if (p.revents & POLLIN)
        f |= NET_POLL_IN;
    if (p.revents & POLLHUP)
        f |= NET_POLL_HUP;
    if (p.revents & POLLERR)
        f |= NET_POLL_ERR;
    return f;
}

int net_read(void *buf, unsigned n)
{
    ssize_t r = read(shim_sock, buf, n);
    return (int)r;
}

/* A2-2965: counting net_write() ratchet. In burst mode the counters
 * arm (reset) on the first payload carrying the burst's first line,
 * so greeting/prompt writes before the burst are not counted. */
static unsigned nw_calls, nw_bytes, nw_tiny;
static int nw_armed;
static int nw_slow;                 /* A2-3260: a link slower than the child */
static int nw_stall_init, nw_stall_started;
static long nw_stall_ms;
static struct timespec nw_stall_t0;
/* EVID-01: written by the bridge child, read by the test parent. */
struct nw_stall_stat { unsigned long calls; long max_ms; };
static struct nw_stall_stat *nw_stall_stat;

int net_write(const void *buf, unsigned n)
{
    ssize_t r;
    if (!nw_stall_init) {
        const char *sm = getenv("A2_BRIDGE_NW_STALL_MS");
        nw_stall_init = 1;
        if (sm && *sm)
            nw_stall_ms = atol(sm);
    }
    if (!nw_stall_started && nw_stall_ms > 0 &&
        env_on("A2_BRIDGE_NW_STALL_FIRST")) {
        clock_gettime(CLOCK_MONOTONIC, &nw_stall_t0);
        nw_stall_started = 1;
    }
    if (nw_stall_started && nw_stall_ms > 0) {
        struct timespec now;
        long long elapsed;
        clock_gettime(CLOCK_MONOTONIC, &now);
        elapsed = (long long)(now.tv_sec - nw_stall_t0.tv_sec) * 1000 +
                  (now.tv_nsec - nw_stall_t0.tv_nsec) / 1000000;
        if (elapsed < nw_stall_ms) {
            if (nw_stall_stat) {
                ++nw_stall_stat->calls;
                nw_stall_stat->max_ms = (long)elapsed;
            }
            errno = EAGAIN;
            return -1;
        }
    }
    if (nw_slow) {
        struct timespec ts = { 0, 2000000L };   /* 2 ms a write */
        nanosleep(&ts, 0);
    }
    if (!nw_armed && getenv("A2_BRIDGE_BURST")) {
        const unsigned char *b = buf;
        unsigned i;
        for (i = 0; i + 7 <= n; ++i) {
            if (memcmp(b + i, "line000", 7) == 0) {
                nw_calls = nw_bytes = nw_tiny = 0;
                nw_armed = 1;
                break;
            }
        }
    }
    if (nw_armed) {
        ++nw_calls;
        nw_bytes += n;
        if (n < 16)
            ++nw_tiny;
    }
    r = write(shim_sock, buf, n);
    return (int)r;
}

void net_set_conn(unsigned id) { (void)id; }

int net_close(void)
{
    int fd = shim_sock;
    shim_sock = -1;
    return fd >= 0 ? close(fd) : 0;
}

/* ------------------------------------------------------------------ */
/* The test: a telnet client on the other end of the socketpair       */
/* ------------------------------------------------------------------ */

static int checks, fails;

static void msleep(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, 0);
}

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        ++fails;
        printf("FAIL: %s\n", what);
    }
}

static int find_bytes(const unsigned char *hay, int n, const char *needle)
{
    int m = (int)strlen(needle), i;
    for (i = 0; i + m <= n; ++i)
        if (memcmp(hay + i, needle, (size_t)m) == 0)
            return 1;
    return 0;
}

static int rx_read(int fd, unsigned char *rx, int cap, int ms)
{
    int n = 0;
    long long end = (long long)ms;
    for (;;) {
        struct pollfd p;
        int r;
        ssize_t got;
        long long left = end;
        if (n >= cap - 1)
            break;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        r = poll(&p, 1, left > 0 ? (int)left : 0);
        if (r <= 0)
            break;
        got = read(fd, rx + n, (size_t)(cap - 1 - n));
        if (got <= 0)
            break;
        n += (int)got;
        /* A2-1537: wait for the CRLF-terminated line, not just HELLO: a
         * split between the text and its NVT CRLF made the CRLF check
         * flake (the read stopped one byte short). */
        if (find_bytes(rx, n, "HELLO\r\n") && find_bytes(rx, n, "msh$ "))
            break;
        end -= 50;
        if (end <= 0)
            break;
    }
    rx[n] = 0;
    return n;
}

static void hexdump(const unsigned char *p, int n)
{
    int i;
    printf("RX_HEX=");
    for (i = 0; i < n; ++i)
        printf("%02x", p[i]);
    printf("\n");
}

/* ------------------------------------------------------------------ */
/* A2-1531: abrupt disconnect -> teardown -> a second session         */
/* ------------------------------------------------------------------ */

#ifndef A2_1531_PRE_FIX
/* Drive the shipped A2-3525 bounded event relay with the socketpair
 * connection staged at guest fd 4 (and listener 1 accepting on demand). */
static int ev_bridge_run(const struct inetd_service *svc, unsigned max_sessions,
                         int once)
{
    cfg.n = 1;
    cfg.svc[0] = *svc;
    ev_mock_arm = 0;
    ev_mock_conn_ready = 1;
    return ev_run(EV_MOCK_LISTENER, svc->port, max_sessions, 0, once);
}
#endif

/* A2-4215: write the burst verdict atomically so the parent never reads
 * a truncated file, even if a previous run left one or a signal arrives. */
static int write_burst_verdict(const char *path, const char *text, size_t len)
{
    char tmp[1024];
    size_t plen = strlen(path);
    int fd;
    size_t off = 0;

    if (plen + 40 > sizeof tmp)
        return -1;
    memcpy(tmp, path, plen);
    snprintf(tmp + plen, sizeof tmp - plen, ".tmp.%ld", (long)getpid());
    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return -1;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            close(fd);
            unlink(tmp);
            return -1;
        }
        off += (size_t)w;
    }
    if (fsync(fd) < 0 && errno != EINVAL && errno != EROFS) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    if (close(fd) < 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) < 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int bridge_fork(int *client_fd, const struct inetd_service *svc, pid_t *out)
{
    int sv[2];
    pid_t pid;
    int i;

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return -1;
    pid = fork();
    if (pid == 0) {
        /* A2-3514: close sv[0] before dup2 -- when fd 3 is occupied
         * (e.g. a flock-held runner lock inherited by this process)
         * socketpair lands on fds 4/5 and dup2(sv[1],4) overwrites
         * sv[0]; the old close(sv[0]) then closed the shim socket. */
        if (sv[0] != 4)
            close(sv[0]);
        if (dup2(sv[1], 4) < 0)
            _exit(2);
        if (sv[1] != 4)
            close(sv[1]);
        for (i = 5; i < 64; ++i)
            close(i);
        shim_sock = 4;
        /* A2-4215: maux returns EPIPE; a host SIGPIPE must not terminate
         * the bridge before it writes the burst verdict when the client
         * closes right after line249 while the next prompt is pending. */
        signal(SIGPIPE, SIG_IGN);
#ifdef A2_1531_PRE_FIX
        serve(0x104, svc);
#else
        ev_bridge_run(svc, 1, 1);
#endif
        if (getenv("A2_BRIDGE_BURST")) {
            /* A2-2965 ratchet: calls <= ceil(bytes/512)+4, tiny <= 1. */
            const char *cp = getenv("A2_BRIDGE_COUNTS");
            unsigned bound = (nw_bytes + 511) / 512 + 4;
            int ok = nw_armed && nw_bytes >= 2000 && nw_calls <= bound &&
                     nw_tiny <= 1;
            if (cp) {
                char verdict[128];
                int vl = snprintf(verdict, sizeof verdict,
                                  "calls=%u bytes=%u tiny=%u bound=%u ok=%d\n",
                                  nw_calls, nw_bytes, nw_tiny, bound, ok);
                if (vl < 0 || vl >= (int)sizeof verdict ||
                    write_burst_verdict(cp, verdict, (size_t)vl) != 0)
                    fprintf(stderr, "failed to write burst verdict %s\n", cp);
            }
            _exit(ok ? 0 : 3);
        }
        _exit(0);
    }
    if (pid < 0) {
        close(sv[0]);
        close(sv[1]);
        return -1;
    }
    close(sv[1]);
    *client_fd = sv[0];
    *out = pid;
    return 0;
}

static int wait_exit(pid_t pid, int ms)
{
    int i, st;

    for (i = 0; i < ms / 50; ++i) {
        if (waitpid(pid, &st, WNOHANG) == pid)
            return 1;
        msleep(50);
    }
    return waitpid(pid, &st, WNOHANG) == pid;
}

static pid_t read_child_pid(void)
{
    const char *path = getenv("A2_BRIDGE_CHILD_PID");
    FILE *f;
    int pid = 0;

    if (!path || !*path)
        return 0;
    f = fopen(path, "r");
    if (!f)
        return 0;
    if (fscanf(f, "%d", &pid) != 1)
        pid = 0;
    fclose(f);
    return (pid_t)pid;
}

static int child_alive(pid_t pid)
{
    if (pid <= 0)
        return 0;
    return kill(pid, 0) == 0;
}

static void kill_hard(pid_t pid)
{
    int st;

    if (pid <= 0)
        return;
    kill(pid, SIGKILL);
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
}

static int session_roundtrip(int fd, const char *cmd, const char *want)
{
    unsigned char rx[4096];
    int n;

    if (write(fd, "\xff\xfd\x03", 3) != 3)
        return 0;
    msleep(100);
    if (write(fd, cmd, (int)strlen(cmd)) != (int)strlen(cmd))
        return 0;
    n = rx_read(fd, rx, (int)sizeof rx, 2000);
    return find_bytes(rx, n, "msh$ ") && find_bytes(rx, n, want);
}

/* --expect reconnect: both sessions must relay and both torn down.
 * --expect hang:      the pre-fix tree must stick in waitpid with the
 *                     child still alive after the abrupt close. */
static int run_reconnect(const char *expect, const struct inetd_service *svc)
{
    const char *marker_path = getenv("A2_BRIDGE_MARKER");
    const char *pid_path = getenv("A2_BRIDGE_CHILD_PID");
    pid_t b1 = -1, b2 = -1, c1, c2;
    int s1, s2 = 0, s1_ok, b1_exited, c1_gone = 0, s2_ok = 0, b2_exited = 0;
    int hang = strcmp(expect, "hang") == 0;

    if (marker_path)
        unlink(marker_path);
    if (pid_path)
        unlink(pid_path);

    if (bridge_fork(&s1, svc, &b1) < 0) {
        perror("fork");
        return 2;
    }
    s1_ok = session_roundtrip(s1, "echo HELLO1\r\n", "HELLO1");
    close(s1);                          /* no "exit": the peer just leaves */

    b1_exited = wait_exit(b1, 3000);
    c1 = read_child_pid();
    c1_gone = c1 > 0 && !child_alive(c1);

    if (!b1_exited)
        kill_hard(b1);                  /* pre-fix: stuck in waitpid */
    if (!c1_gone)
        kill_hard(c1);

    if (b1_exited) {
        if (bridge_fork(&s2, svc, &b2) < 0) {
            perror("fork");
            return 2;
        }
        s2_ok = session_roundtrip(s2, "echo HELLO2\r\n", "HELLO2");
        close(s2);
        b2_exited = wait_exit(b2, 3000);
        c2 = read_child_pid();
        if (!b2_exited)
            kill_hard(b2);
        if (c2 > 0 && child_alive(c2))
            kill_hard(c2);
    }

    printf("MODE=%s\n", expect);
    printf("S1_RELAY=%d\n", s1_ok);
    printf("S1_BRIDGE_EXITED=%d\n", b1_exited);
    printf("S1_CHILD_GONE=%d\n", c1_gone);
    printf("S2_RELAY=%d\n", s2_ok);
    printf("S2_BRIDGE_EXITED=%d\n", b2_exited);

    if (hang) {
        check(s1_ok, "session 1 relayed while connected");
        check(!b1_exited, "pre-fix serve() still stuck in waitpid after the disconnect");
        check(!c1_gone, "pre-fix child survived the disconnect");
    } else {
        check(s1_ok, "session 1 relayed while connected");
        check(b1_exited, "ev_run() returned after the abrupt disconnect");
        check(c1_gone, "child signalled and reaped at session end");
        check(s2_ok, "session 2 relayed on the re-armed listener");
        check(b2_exited, "session 2 torn down cleanly too");
    }
    return fails ? 1 : 0;
}

/* --expect bytes: send A2_BRIDGE_IN (cut into A2_BRIDGE_SPLIT writes,
 * default one) through the bridge and let the stand-in record what it
 * received (A2_BRIDGE_DUMP) or the lines it evaluated (A2_BRIDGE_LINES).
 * The byte/line content is asserted by the shell script with cmp/diff;
 * here we check the bridge relayed and tore down cleanly. */
static int run_bytes(const struct inetd_service *svc)
{
    const char *in_path = getenv("A2_BRIDGE_IN");
    const char *split_s = getenv("A2_BRIDGE_SPLIT");
    unsigned char data[512];
    int n, split = split_s ? atoi(split_s) : 1, i, fd, exited;
    pid_t pid = -1;
    FILE *f;

    if (!in_path || !*in_path) {
        fprintf(stderr, "A2_BRIDGE_IN not set\n");
        return 2;
    }
    f = fopen(in_path, "rb");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", in_path);
        return 2;
    }
    n = (int)fread(data, 1, sizeof data, f);
    fclose(f);
    if (split < 1)
        split = 1;
    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    if (split == 1) {
        if (n && write(fd, data, (size_t)n) != n)
            return 2;
    } else {
        int per = (n + split - 1) / split;
        for (i = 0; i < n; i += per) {
            int len = n - i < per ? n - i : per;
            if (write(fd, data + i, (size_t)len) != len)
                return 2;
            msleep(30);
        }
    }
    msleep(400);
    close(fd);
    exited = wait_exit(pid, 3000);
    if (!exited)
        kill_hard(pid);
    printf("MODE=bytes\n");
    printf("BYTES=%d\n", n);
    printf("SPLIT=%d\n", split);
    printf("BRIDGE_EXITED=%d\n", exited);
    check(exited, "bridge returned after the stream");
    return fails ? 1 : 0;
}

/* --expect burst (A2-2965): the child emits 250 lines; the bridge
 * process counts net_write() calls from the first burst byte and
 * asserts calls <= ceil(bytes/512)+4 with tiny_writes <= 1 in its
 * counts file / exit status. */
static int run_burst(const struct inetd_service *svc)
{
    static unsigned char rx[65536];
    const char *cp = getenv("A2_BRIDGE_COUNTS");
    int fd, n = 0, found = 0, exited, lines = 0, i;
    pid_t pid = -1;
    FILE *f;
    char verdict[128] = "";

    if (!cp || !*cp) {
        fprintf(stderr, "A2_BRIDGE_COUNTS not set\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    unlink(cp);
    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    if (write(fd, "burst\r\n", 7) != 7)
        return 2;
    {
        long long deadline = 20000;
        while (deadline > 0 && !found) {
            struct pollfd pfd;
            int r;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            r = poll(&pfd, 1, 200);
            deadline -= 200;
            if (r > 0 && (pfd.revents & POLLIN)) {
                ssize_t got = read(fd, rx + n, (int)sizeof rx - n);
                if (got <= 0)
                    break;
                n += (int)got;
                if (find_bytes(rx, n, "line249\r\n"))
                    found = 1;
            }
        }
    }
    for (i = 0; i < n; ++i)
        if (rx[i] == '\n')
            ++lines;
    close(fd);
    /* A2-4215: wait_exit() reaps the bridge (the verdict writer) before
     * the parent reads the atomically renamed verdict.  The bridge now
     * ignores SIGPIPE so closing after line249 cannot kill it before it
     * records the counts; the 20 s budget remains a bounded timeout. */
    exited = wait_exit(pid, 20000);
    if (!exited)
        kill_hard(pid);
    f = fopen(cp, "r");
    if (f) {
        if (!fgets(verdict, sizeof verdict, f))
            verdict[0] = '\0';
        fclose(f);
    }
    printf("MODE=burst\n");
    printf("BURST_FOUND=%d\nLINES=%d\nCOUNTS=%s", found, lines, verdict);
    check(found && lines >= 250, "all 250 burst lines arrived");
    /* A2-3260: wait_exit() already reaped the bridge, so its status is
     * gone; the verdict it wrote is what counts. */
    check(exited && strstr(verdict, " ok=1") != 0,
          "TX ratchet: net_write calls <= ceil(bytes/512)+4, tiny <= 1");
    return fails ? 1 : 0;
}

/* A2-3525: child EOF must not cut off queued TX during a >500 ms
 * net_write stall.  The child emits 128 bytes then exits at once; the
 * bridge starts stalled from the first write and must flush the whole
 * 129-byte wire payload (after the 6-byte Telnet greeting) before close. */
static int run_drain_stall(const struct inetd_service *svc)
{
    unsigned char rx[4096];
    int fd, n = 0, i, exited;
    pid_t pid = -1;
    int exact;

    nw_stall_stat = mmap(0, sizeof *nw_stall_stat, PROT_READ | PROT_WRITE,
                         MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (nw_stall_stat == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    if (write(fd, "short\r\n", 7) != 7)
        return 2;
    msleep(900);
    for (i = 0; i < 20 && n < (int)sizeof rx; ++i) {
        struct pollfd p;
        int r;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        r = poll(&p, 1, 100);
        if (r <= 0)
            break;
        if (p.revents & (POLLIN | POLLHUP)) {
            ssize_t got = read(fd, rx + n, sizeof rx - (size_t)n);
            if (got <= 0)
                break;
            n += (int)got;
        }
    }
    close(fd);
    exited = wait_exit(pid, 3000);
    if (!exited)
        kill_hard(pid);
    exact = n == 140 && memcmp(rx, "\xff\xfb\x03\xff\xfb\x01", 6) == 0 &&
            memcmp(rx + 6, "msh$ ", 5) == 0 &&
            rx[11] == 'A' && rx[137] == 'A' && rx[138] == '\r' &&
            rx[139] == '\n';
    printf("MODE=drain-stall\n");
    printf("RX_BYTES=%d\n", n);
    printf("BRIDGE_EXITED=%d\n", exited);
    printf("STALLED_CALLS=%lu\nSTALLED_MAX_MS=%ld\n",
           nw_stall_stat->calls, nw_stall_stat->max_ms);
    check(nw_stall_stat->calls > 0 && nw_stall_stat->max_ms > 500,
          "net_write returned EAGAIN past the old 500 ms cutoff");
    check(exited, "bridge exited after stalled TX drain");
    check(exact, "queued TX flushed after child EOF despite >500 ms stall");
    return fails ? 1 : 0;
}

/* A2-3716: consecutive LF / blank-line regression through the real
 * inetd.c inline telnet encoder.  Every LF expands to CRLF; only the LF
 * of a CR LF pair folds away, matching main's untext(). */
static int run_blank_lines(const struct inetd_service *svc)
{
    static const unsigned char head[] = {
        0xff, 0xfb, 0x03, 0xff, 0xfb, 0x01, 'm', 's', 'h', '$', ' '
    };
    unsigned char rx[4096];
    int fd, n = 0, i, exited;
    pid_t pid = -1;
    int exact;

    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    if (write(fd, "blanks\r\n", 8) != 8)
        return 2;
    for (i = 0; i < 40 && n < (int)sizeof rx; ++i) {
        struct pollfd p;
        int r;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        r = poll(&p, 1, 100);
        if (r <= 0)
            continue;
        if (p.revents & (POLLIN | POLLHUP)) {
            ssize_t got = read(fd, rx + n, sizeof rx - (size_t)n);
            if (got <= 0)
                break;
            n += (int)got;
            if (n == (int)(sizeof head + sizeof blank_expect))
                break;
        }
    }
    close(fd);
    exited = wait_exit(pid, 3000);
    if (!exited)
        kill_hard(pid);
    exact = n == (int)(sizeof head + sizeof blank_expect) &&
            memcmp(rx, head, sizeof head) == 0 &&
            memcmp(rx + sizeof head, blank_expect, sizeof blank_expect) == 0;
    printf("MODE=blank-lines\n");
    printf("RX_BYTES=%d\n", n);
    printf("BRIDGE_EXITED=%d\n", exited);
    if (!exact)
        hexdump(rx, n);
    check(exited, "bridge exited after blank-line child");
    check(exact, "consecutive LFs and blank lines emit exact CRLF bytes");
    return fails ? 1 : 0;
}

static long client_blast(int fd, long want)
{
    char buf[4096];
    long sent = 0;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    memset(buf, 'P', sizeof buf);
    while (sent < want) {
        long left = want - sent;
        int chunk = left < (long)sizeof buf ? (int)left : (int)sizeof buf;
        ssize_t w = write(fd, buf, (size_t)chunk);
        if (w > 0) {
            sent += (long)w;
            continue;
        }
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p;
            p.fd = fd;
            p.events = POLLOUT;
            p.revents = 0;
            if (poll(&p, 1, 50) <= 0)
                break;
            continue;
        }
        break;
    }
    return sent;
}

/* A2-3525: a silent foreground child plus a large client paste fills
 * the child pipe and the 256-byte session RX queue.  With the clock
 * scaled 60x, 900 ms real is >54 simulated seconds: the old
 * any-queue no-progress timeout killed the session at 30 s. */
static int run_backpressure(const struct inetd_service *svc)
{
    const char *start = getenv("A2_BRIDGE_HOLD_START");
    pid_t pid = -1;
    int fd, i, waited = 0, alive = 0, sock_open = 0, exited;
    long sent = 0;
    unsigned char c;
    ssize_t pk;

    if (!start || !*start) {
        fprintf(stderr, "A2_BRIDGE_HOLD_START not set\n");
        return 2;
    }
    unlink(start);
    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    msleep(100);
    if (write(fd, "holdstdin\r\n", 11) != 11)
        return 2;
    for (i = 0; i < 300; ++i) {
        if (access(start, F_OK) == 0) {
            waited = 1;
            break;
        }
        msleep(10);
    }
    if (waited)
        sent = client_blast(fd, 262144L);
    msleep(900);
    alive = waitpid(pid, 0, WNOHANG) == 0;
    errno = 0;
    pk = recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT);
    sock_open = pk > 0 ||
                (pk < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
    close(fd);
    exited = wait_exit(pid, 3000);
    if (!exited)
        kill_hard(pid);
    printf("MODE=backpressure\n");
    printf("HOLD_STARTED=%d\nBLAST_BYTES=%ld\nBRIDGE_ALIVE=%d\nSOCKET_OPEN=%d\nBRIDGE_EXITED=%d\n",
           waited, sent, alive, sock_open, exited);
    check(waited, "child entered silent foreground hold");
    check(sent > 65536, "client filled child pipe and session RX under paste");
    check(alive, "session survived >30 s simulated backpressure (RX not stalled)");
    check(sock_open, "client connection stayed open during backpressure");
    check(exited, "session torn down after client close");
    return fails ? 1 : 0;
}

/* RELAY-01: full duplex under input backpressure.  The child never reads
 * the client's paste but keeps writing; the output must keep arriving and
 * the session must outlive the 30 s (scaled) no-progress bound. */
static int run_duplex(const struct inetd_service *svc)
{
    const char *start = getenv("A2_BRIDGE_HOLD_START");
    const char *go = getenv("A2_BRIDGE_GO");
    pid_t pid = -1;
    int fd, i, waited = 0, alive, exited;
    long sent = 0, got = 0, tail = 0, want = 63L * CHATTER_LINES;
    FILE *g;

    if (!start || !*start || !go || !*go) {
        fprintf(stderr, "A2_BRIDGE_HOLD_START/GO not set\n");
        return 2;
    }
    unlink(start);
    unlink(go);
    signal(SIGPIPE, SIG_IGN);           /* maux returns EPIPE, no signal */
    if (bridge_fork(&fd, svc, &pid) < 0) {
        perror("fork");
        return 2;
    }
    msleep(100);
    if (write(fd, "chatter\r\n", 9) != 9)
        return 2;
    for (i = 0; i < 300; ++i) {
        if (access(start, F_OK) == 0) {
            waited = 1;
            break;
        }
        msleep(10);
    }
    if (waited)
        sent = client_blast(fd, 262144L);
    g = fopen(go, "w");
    if (g)
        fclose(g);
    for (i = 0; i < 200 && got < want; ++i) {
        struct pollfd p;
        unsigned char b[4096];
        ssize_t n, k;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 10) <= 0)
            continue;
        n = read(fd, b, sizeof b);
        if (n <= 0 && !(n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)))
            break;
        for (k = 0; k < n; ++k)
            if ((b[k] & 0x7F) == 'y')
                ++got;
        i = 0;                          /* bound quiet time, not total */
    }
    msleep(900);
    alive = waitpid(pid, 0, WNOHANG) == 0;
    for (;;) {                          /* the tail, then the server's EOF */
        struct pollfd p;
        unsigned char b[4096];
        ssize_t n, k;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 5000) <= 0)
            break;
        n = read(fd, b, sizeof b);
        if (n <= 0)
            break;
        for (k = 0; k < n; ++k)
            if ((b[k] & 0x7F) == 'z')
                ++tail;
    }
    close(fd);
    exited = wait_exit(pid, 8000);
    if (!exited)
        kill_hard(pid);
    printf("TAIL_BYTES=%ld\n", tail);
    printf("MODE=duplex\nBLAST_BYTES=%ld\nOUTPUT_BYTES=%ld\nWANT=%ld\nBRIDGE_ALIVE=%d\nBRIDGE_EXITED=%d\n",
           sent, got, want, alive, exited);
    check(waited, "child entered the non-reading chatter command");
    check(sent > 65536, "client pasted far more than child pipe and RX hold");
    check(got == want, "all child output arrived while input was backpressured");
    check(alive, "session survived >30 s simulated input backpressure");
    check(tail == TAIL_BYTES,
          "output written just before exit survived the unread input");
    check(exited, "session torn down after the child exited");
    return fails ? 1 : 0;
}

static void flood_term(int sig)
{
    (void)sig;
    stop = 1;
}

/* Read the flood for ms milliseconds, or until the marker shows up. */
static long flood_drain(int fd, int ms, const char *until)
{
    unsigned char rx[1024];
    long total = 0;
    struct timespec t0, t;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct pollfd p;
        ssize_t got;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        if (poll(&p, 1, 20) > 0) {
            got = read(fd, rx, sizeof rx);
            if (got <= 0)
                break;
            total += got;
        }
        if (until && access(until, F_OK) == 0)
            break;
        clock_gettime(CLOCK_MONOTONIC, &t);
        if ((t.tv_sec - t0.tv_sec) * 1000 +
                (t.tv_nsec - t0.tv_nsec) / 1000000 >= ms)
            break;
    }
    return total;
}

/* A2-3260 --expect fairness: while the child floods the connection, a
 * client ^C must reach it, and stop must end ev_run(). */
static int run_fairness(const struct inetd_service *svc, int telnet)
{
    const char *marker_path = getenv("A2_BRIDGE_MARKER");
    struct inetd_service s = *svc;
    int pass;

    if (!marker_path)
        return 2;
    if (!telnet)
        s.port = 79;                    /* not 23: the raw relay */
    nw_slow = 1;                        /* keeps the child's pipe full */
    for (pass = 0; pass < 2; ++pass) {
        int sv[2], i;
        pid_t bridge;
        long before, after;

        unlink(marker_path);
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
            return 2;
        bridge = fork();
        if (bridge == 0) {
            if (dup2(sv[1], 4) < 0)
                _exit(2);
            for (i = 3; i < 64; ++i)
                if (i != 4)
                    close(i);
            shim_sock = 4;
            signal(SIGTERM, flood_term);
#ifdef A2_1531_PRE_FIX
            serve(0x104, &s);
#else
            ev_bridge_run(&s, 1, 1);
#endif
            _exit(0);
        }
        close(sv[1]);
        msleep(100);
        if (write(sv[0], "flood\r\n", 7) != 7)
            return 2;
        before = flood_drain(sv[0], 500, 0);
        check(before > 8192, "flood is streaming");
        if (pass == 0) {
            if (write(sv[0], "\x03", 1) != 1)
                return 2;
            flood_drain(sv[0], 2000, marker_path);
            check(access(marker_path, F_OK) == 0,
                  "^C reached the child during continuous output");
        } else {
            /* A2-3339: flood_drain() breaks as soon as the bridge closes
             * its socket (EOF), just before the process exits, so the old
             * 100 * flood_drain(20 ms) loop collapsed to microseconds and
             * raced _exit(): waitpid() returned 0 through every iteration.
             * Keep draining the flood, but bound the wait by a monotonic
             * 2 s deadline so ev_run() really gets the full grace window. */
            struct timespec t0, t;
            long elapsed = 0;

            kill(bridge, SIGTERM);
            after = 0;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            while (elapsed < 2000) {
                if (waitpid(bridge, 0, WNOHANG) == bridge) {
                    after = 1;
                    break;
                }
                flood_drain(sv[0], 20, 0);
                clock_gettime(CLOCK_MONOTONIC, &t);
                elapsed = (t.tv_sec - t0.tv_sec) * 1000 +
                          (t.tv_nsec - t0.tv_nsec) / 1000000;
            }
            if (!after && waitpid(bridge, 0, WNOHANG) == bridge)
                after = 1;
            check(after == 1, "ev_run() returned on stop during the flood");
            if (after)
                bridge = -1;
        }
        close(sv[0]);
        if (bridge > 0 && !wait_exit(bridge, 1000))
            kill_hard(bridge);
    }
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}

#ifndef A2_1531_PRE_FIX
/* A2-3623 --expect nulcap: output the telnet relay drops never fills TX,
 * so one call must still give the loop back after a bounded number of
 * reads (the other session, client ^C and stop wait behind it). */
static int run_nulcap(void)
{
    static struct ev_store store;
    struct ev_session *s = &store.s[0];
    int r;

    ev_mem = &store;
    s->telnet = 1;
    s->rd_fd = 0;
    nul_reads = 0;
    r = ev_child_read(s);
    printf("MODE=nulcap\nREADS=%d\n", nul_reads);
    check(r == 1 && !s->child_eof, "the NUL flood is still open");
    check(nul_reads >= 1 && nul_reads <= 16, "at most 16 reads in one round");
    check(s->tx_len == 0, "NULs queue nothing for the client");
    return fails ? 1 : 0;
}

static int run_relisten(void)
{
    int id, calls;

    mock_listen_fail = 2;               /* the chip's socket still CLOSING */
    mock_listen_calls = 0;
    id = relisten(23);
    calls = mock_listen_calls;
    mock_listen_fail = 0;
    printf("MODE=relisten\n");
    printf("RELISTEN_ID=%d\n", id);
    printf("RELISTEN_CALLS=%d\n", calls);
    check(id == 1, "relisten succeeds once the chip settles");
    check(calls == 3, "relisten retries the failed binds");
    return fails ? 1 : 0;
}
#endif

int main(int argc, char **argv)
{
    const char *expect = "streaming";
    const char *conf_path = "etc/inetd.conf";
    static unsigned char conftext[8192];
    struct inetd_conf cfg;
    const char *err = 0;
    FILE *f;
    size_t cn;
    int i, idx = -1;
    int sv[2];
    pid_t bridge;
    unsigned char rx[4096];
    int n;
    const char *marker_path = getenv("A2_BRIDGE_MARKER");
    int greeting, iac_reply, prompt, hello, hello_crlf, marker_seen = 0;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--expect") == 0 && i + 1 < argc)
            expect = argv[++i];
        else if (strcmp(argv[i], "--conf") == 0 && i + 1 < argc)
            conf_path = argv[++i];
    }

    /* A2-4052: quiet-session cadence ceiling and timer-gated admission. */
    if (strcmp(expect, "cadence") == 0) {
        struct ev_session cs;
        unsigned long t, worst = 0;
        int bad = 0;
        memset(&cs, 0, sizeof cs);
        for (t = 0; t < 2000u; ++t) {
            cs.stage_ticks = (unsigned)t;
            if (ev_cadence(&cs) > worst)
                worst = ev_cadence(&cs);
        }
        cs.stage_ticks = 1000u;         /* quiet ~16 s after last byte */
        printf("cadence: quiet=%u worst=%lu\n", ev_cadence(&cs), worst);
        /* <=15 ticks (250 ms) and never a 0-tick spin; the quiet tier is
         * the worst case.  Negative control: the pre-fix 30-tick tier
         * must fail the same bound. */
#define A2_4052_BOUND_OK(w) ((w) >= 2u && (w) <= 15u)
        if (!A2_4052_BOUND_OK(worst) || ev_cadence(&cs) != worst ||
            A2_4052_BOUND_OK(30u))
            bad = 1;
        {
            static const struct { const char *mode; int expl; unsigned want; }
                cases[] = { { "2", 0, 2u }, { "1", 0, 2u },
                            { "0", 0, 1u }, { "0", 1, 2u } };
            unsigned k;
            /* A2-4115/TEST-01: keep an ambient timerless override from
             * masking the ticked modes under test. */
            unsetenv("A2_BRIDGE_TIMERLESS");
            for (k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
                unsigned got;
                setenv("A2_BRIDGE_TICKMODE", cases[k].mode, 1);
                got = ev_session_cap(INETD_DEFAULT_MAX_SESSIONS, cases[k].expl);
                printf("admit: mode=%s explicit=%d max=%u reserve_ok=%d\n",
                       cases[k].mode, cases[k].expl, got,
                       inetd_quota_valid(got, INETD_DEFAULT_RESERVE_SOCKETS));
                if (got != cases[k].want ||
                    !inetd_quota_valid(got, INETD_DEFAULT_RESERVE_SOCKETS))
                    bad = 1;
            }
            unsetenv("A2_BRIDGE_TICKMODE");
        }
        puts(bad ? "cadence: FAIL" : "cadence: PASS");
        return bad;
    }

    f = fopen(conf_path, "r");
    if (!f) {
        fprintf(stderr, "cannot read %s\n", conf_path);
        return 2;
    }
    cn = fread(conftext, 1, sizeof conftext - 1, f);
    fclose(f);
    conftext[cn] = 0;
    if (inetd_parse((const char *)conftext, &cfg, &err) != 0) {
        fprintf(stderr, "parse %s: %s\n", conf_path, err ? err : "?");
        return 2;
    }
    for (i = 0; i < cfg.n; ++i)
        if (cfg.svc[i].port == 23)
            idx = i;
    if (idx < 0) {
        fprintf(stderr, "no port-23 service in %s\n", conf_path);
        return 2;
    }

    if (strcmp(expect, "hang") == 0 || strcmp(expect, "reconnect") == 0)
        return run_reconnect(expect, &cfg.svc[idx]);
    if (strcmp(expect, "bytes") == 0)
        return run_bytes(&cfg.svc[idx]);
    if (strcmp(expect, "burst") == 0)
        return run_burst(&cfg.svc[idx]);
    if (strcmp(expect, "drain-stall") == 0)
        return run_drain_stall(&cfg.svc[idx]);
    if (strcmp(expect, "blank-lines") == 0)
        return run_blank_lines(&cfg.svc[idx]);
    if (strcmp(expect, "backpressure") == 0)
        return run_backpressure(&cfg.svc[idx]);
    if (strcmp(expect, "duplex") == 0)
        return run_duplex(&cfg.svc[idx]);
    if (strcmp(expect, "fairness") == 0 || strcmp(expect, "fairness-raw") == 0)
        return run_fairness(&cfg.svc[idx], strcmp(expect, "fairness") == 0);
#ifndef A2_1531_PRE_FIX
    if (strcmp(expect, "relisten") == 0)
        return run_relisten();
    if (strcmp(expect, "nulcap") == 0)
        return run_nulcap();
#endif

    if (marker_path)
        unlink(marker_path);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        perror("socketpair");
        return 2;
    }

    bridge = fork();
    if (bridge == 0) {
        /* Guest fd table shape: 0-2 stdio, the accepted connection at fd 4.
         * A2-3514: close sv[0] before dup2 (see bridge_fork). */
        if (sv[0] != 4)
            close(sv[0]);
        if (dup2(sv[1], 4) < 0)
            _exit(2);
        if (sv[1] != 4)
            close(sv[1]);
        for (i = 5; i < 64; ++i)
            close(i);
        shim_sock = 4;
#ifdef A2_1531_PRE_FIX
        serve(0x104, &cfg.svc[idx]);
#else
        ev_bridge_run(&cfg.svc[idx], 1, 1);
#endif
        _exit(0);
    }
    close(sv[1]);

    /* Client: negotiate, then run one command, then wait for the output. */
    if (write(sv[0], "\xff\xfd\x03", 3) != 3) {
        perror("write DO SGA");
        return 2;
    }
    msleep(100);
    if (write(sv[0], "echo HELLO\r\n", 12) != 12) {
        perror("write command");
        return 2;
    }
    n = rx_read(sv[0], rx, (int)sizeof rx, 2500);

    greeting = n >= 6 && memcmp(rx, "\xff\xfb\x03\xff\xfb\x01", 6) == 0;
    iac_reply = n > 6 && find_bytes(rx + 6, n - 6, "\xff\xfb\x03");
    prompt = find_bytes(rx, n, "msh$ ");
    hello = find_bytes(rx, n, "HELLO");
    hello_crlf = find_bytes(rx, n, "HELLO\r\n");

    printf("MODE=%s\n", expect);
    printf("CONF=%s\n", conf_path);
    printf("GREETING=%d\n", greeting);
    printf("IAC_REPLY=%d\n", iac_reply);
    printf("RX_BYTES=%d\n", n);
    hexdump(rx, n);
    printf("FOUND_PROMPT=%d\n", prompt);
    printf("FOUND_HELLO=%d\n", hello);
    printf("FOUND_HELLO_CRLF=%d\n", hello_crlf);

    /* Close: in the broken mode this is the EOF that finally runs the
     * slurped script -- the owner's "verified on disk" file proof. */
    close(sv[0]);
    for (i = 0; i < 20 && !marker_seen; ++i) {
        msleep(50);
        if (marker_path && access(marker_path, F_OK) == 0)
            marker_seen = 1;
    }
    printf("MARKER=%d\n", marker_seen);

    for (i = 0; i < 20; ++i) {
        int st;
        if (waitpid(bridge, &st, WNOHANG) == bridge)
            break;
        msleep(50);
    }
    if (i == 20) {
        kill(bridge, SIGKILL);
        waitpid(bridge, 0, 0);
    }

    if (strcmp(expect, "broken") == 0) {
        check(greeting, "RFC 854 greeting on connect");
        check(!prompt, "no shell prompt while connected (msh slurps to EOF)");
        check(!hello, "no ASCII command output while connected");
        check(marker_seen, "command evaluated only after client EOF (file proof)");
    } else {
        check(greeting, "RFC 854 greeting on connect");
        check(iac_reply, "IAC WILL SGA answered");
        check(prompt, "msh$ prompt streamed while connected");
        check(hello, "ASCII command output streamed while connected");
        check(hello_crlf, "command output is NVT CRLF terminated");
        check(marker_seen, "command evaluated while connected");
    }
    printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
    return fails ? 1 : 0;
}
