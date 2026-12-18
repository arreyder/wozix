/* a2mux -- lightweight terminal multiplexer (A2-1550 Phase 1).
 *
 *   a2mux [-e PREFIX] [-n MAXWIN] [-h|--help] [COMMAND [ARGS...]]
 *
 *   A minimal tmux/screen for Wozix: run up to MAXWIN (1..4,
 *   bounded by the kernel PTY pairs) shell windows on kernel PTYs
 *   (pty_open_any, A2-1533) and relay between the user's terminal
 *   (stdin/stdout: local console, SSC serial or telnet -- all look
 *   the same from here) and the active window's PTY master.
 *   Background windows keep running; their output is buffered in
 *   a small per-window ring and replayed on switch-in.
 *
 *   Prefix key (default ^A, -e selects another, e.g. -e ^B):
 *     ^A c   create a window running COMMAND (default /bin/msh)
 *     ^A n   next window        ^A p   previous window
 *     ^A 0..3  switch to window N
 *     ^A w   list windows       ^A ?   help
 *     ^A ^A  send a literal ^A to the active window
 *   Clean exit (0) when every window has closed or stdin EOFs.
 *   Child shells get TERM=vt100 in their environment.
 *
 *   Pure userland: 0 kernel bytes. Relay uses the POSIX poll()
 *   wrapper with per-fd revents (each fd read only inside its own
 *   revents check, never on a bare "something is ready" mask --
 *   A2-1509) and pr_to_master discipline (Enter folds to the $8D
 *   kernel commit byte; ^C/^D stay plain for the line discipline).
 *   Children are spawned with maux_spawn (A2-994) on the PTY slave
 *   (a tty, so msh runs without -i, the getty -P arrangement) and
 *   ended TERM-then-KILL after master close (A2-1531 session rule).
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <maux.h>

#include "a2mux_core.h"
#include "pty_relay_core.h"

/* A2-1606: the console's ^C sweep now reaches the relayed shell (mshwrap
 * declares itself on the console), and the kernel's PTY arm signals the
 * foreground job the shell declared -- a2mux itself.  Catch it and forward
 * the ^C byte into the ACTIVE window, so the window shell's declared job is
 * the one interrupted (and a2mux survives). */
static volatile sig_atomic_t got_int;

static void a2mux_sigint(int sig)
{
    (void)sig;
    got_int = 1;
}

extern char **environ;

#define A2MUX_DEFAULT_PREFIX 0x01       /* ^A */
#define A2MUX_POLL_MS 200

struct a2mux_window {
    int master;
    int pid;
    struct pr_state pr;
};

static struct a2mux_window wins[A2MUX_MAXWIN];
static struct a2mux_ring rings[A2MUX_MAXWIN];   /* static: soft stack */
static struct a2mux_core core;
static volatile unsigned char stop_flag;
static int maxwin = A2MUX_MAXWIN;
static const char *child_path = "/bin/msh";
static char *child_argv[A2MUX_MAXWIN + 2];
static int child_argc;
static struct termios orig_tty;
static int tty_saved;
static char term_var[] = "TERM=vt100";
static char *child_env[18];

static void on_stop(int sig)
{
    (void)sig;
    stop_flag = 1;
}

static void usage(int fd)
{
    static const char text[] =
        "usage: a2mux [-e PREFIX] [-n MAXWIN] [-h|--help] [COMMAND [ARGS...]]\n"
        "  terminal multiplexer; prefix ^A (or -e e.g. ^B):\n"
        "  ^A c create  ^A n/p next/prev  ^A 0-3 switch  ^A w list\n"
        "  ^A ? help    ^A ^A send literal prefix\n"
        "  windows run COMMAND (default /bin/msh) with TERM=vt100\n";

    (void)write(fd, text, sizeof(text) - 1);
}

static int write_all(int fd, const unsigned char *p, unsigned n)
{
    while (n) {
        int w = (int)write(fd, p, n);

        if (w <= 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += (unsigned)w;
        n -= (unsigned)w;
    }
    return 0;
}

/* ---- status line (1 line, <=80 cols incl. CRLF framing) ---- */
static char status_buf[80];
static unsigned status_len;

static void status_putc(char c)
{
    if (status_len < sizeof(status_buf) - 1)
        status_buf[status_len++] = c;
}

static void status_puts(const char *s)
{
    while (*s)
        status_putc(*s++);
}

static void status_putd(int v)          /* small non-negative ints */
{
    char tmp[4];
    int n = 0;

    if (v == 0) {
        status_putc('0');
        return;
    }
    while (v > 0 && n < (int)sizeof(tmp)) {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    while (n > 0)
        status_putc(tmp[--n]);
}

static void show_status(void)
{
    int i;

    status_len = 0;
    status_puts("[a2mux");
    for (i = 0; i < A2MUX_MAXWIN; i++) {
        if (!core.alive[i])
            continue;
        status_putc(' ');
        if (i == core.active)
            status_putc('*');
        status_putd(i);
    }
    status_puts("] ");
    status_putc(core.prefix == 0x01 ? '^' : '^');
    status_putc((char)(core.prefix == 0x7F ? '?' : '@' + core.prefix));
    status_puts("? help\r\n");
    write_all(1, (const unsigned char *)status_buf, status_len);
}

static void show_help(void)
{
    static const char help[] =
        "a2mux: ^A c create  ^A n/^A p next/prev  ^A 0-3 switch\r\n"
        "       ^A w windows  ^A ? help  ^A ^A literal prefix\r\n";

    write_all(1, (const unsigned char *)help, sizeof(help) - 1);
}

/* ---- child environment: environ with TERM=vt100 forced ---- */
static void build_child_env(void)
{
    unsigned n = 0;
    char **ep;
    int i;

    if (environ) {
        for (ep = environ; *ep && n < sizeof(child_env) / sizeof(child_env[0]) - 2; ep++) {
            if (!strncmp(*ep, "TERM=", 5))
                continue;
            child_env[n++] = *ep;
        }
    }
    child_env[n++] = term_var;
    child_env[n] = 0;
    for (i = 0; i < A2MUX_MAXWIN; i++)
        (void)i;
}

/* ---- window lifecycle ---- */
static int create_window(void)
{
    static const char *const shells[2] = { "/bin/msh", "/mnt/MINIX/bin/msh" };
    unsigned char acts[10];
    int idx, master = -1, slave = -1, pid = -1, i;

    if (core.nwin >= maxwin) {
        static const char msg[] = "a2mux: window limit reached\r\n";
        write_all(1, (const unsigned char *)msg, sizeof(msg) - 1);
        return -1;
    }
    idx = a2mux_add(&core);
    if (idx < 0)
        return -1;
    if (pty_open_any(&master, &slave, (int *)0) < 0) {
        static const char msg[] = "a2mux: no free PTY pair\r\n";
        write_all(1, (const unsigned char *)msg, sizeof(msg) - 1);
        a2mux_close(&core, idx);
        return -1;
    }
    acts[0] = MAUX_FDACT_DUP; acts[1] = 0; acts[2] = (unsigned char)slave;
    acts[3] = MAUX_FDACT_DUP; acts[4] = 1; acts[5] = (unsigned char)slave;
    acts[6] = MAUX_FDACT_DUP; acts[7] = 2; acts[8] = (unsigned char)slave;
    acts[9] = MAUX_FDACT_END;
    if (child_argc > 0) {
        pid = maux_spawn(child_path, child_argv, acts, child_env);
    } else {
        for (i = 0; i < 2 && pid < 0; i++) {
            char *av[3];                /* slave is a tty: no -i */

            av[0] = (char *)shells[i];
            av[1] = 0;
            av[2] = 0;
            pid = maux_spawn(shells[i], av, acts, child_env);
        }
    }
    close(slave);
    if (pid < 0) {
        static const char msg[] = "a2mux: cannot run shell\r\n";
        write_all(1, (const unsigned char *)msg, sizeof(msg) - 1);
        close(master);
        a2mux_close(&core, idx);
        return -1;
    }
    wins[idx].master = master;
    wins[idx].pid = pid;
    memset(&wins[idx].pr, 0, sizeof(wins[idx].pr));
    a2mux_ring_clear(&rings[idx]);
    /* a2mux_add already made idx active; any window it replaced is
     * untouched (its output rings on). */
    return idx;
}

/* Close window idx: master close EOFs the slave, then the A2-1531
 * ending -- short grace, SIGTERM, SIGKILL deadline -- so a shell
 * waiting on a job cannot pin a2mux. reaped=1 skips the wait. */
static void close_window(int idx, int reaped)
{
    int pid, status = 0;

    if (idx < 0 || idx >= A2MUX_MAXWIN || !core.alive[idx])
        return;
    pid = wins[idx].pid;
    if (wins[idx].master >= 0)
        close(wins[idx].master);
    wins[idx].master = -1;
    wins[idx].pid = -1;
    if (!reaped && pid > 0) {
        kill(pid, SIGTERM);
        if (waitpid(pid, &status, WNOHANG) != pid) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
                continue;
        }
    }
    a2mux_ring_clear(&rings[idx]);
    a2mux_close(&core, idx);
}

static void drain_ring(int idx)
{
    unsigned char byte;

    while (a2mux_ring_pop(&rings[idx], &byte))
        write_all(1, &byte, 1);
}

static void switch_to(int idx)
{
    if (a2mux_select(&core, idx) < 0)
        return;
    drain_ring(idx);
    show_status();
}

/* Flush accumulated wire bytes to the active window through the
 * kernel line discipline (pr_to_master). */
static unsigned char fwd_buf[32];
static unsigned fwd_len;

static void flush_forward(void)
{
    unsigned char mout[32];
    unsigned m;

    if (!fwd_len || core.active < 0) {
        fwd_len = 0;
        return;
    }
    m = pr_to_master(&wins[core.active].pr, fwd_buf, fwd_len, mout);
    if (m)
        write_all(wins[core.active].master, mout, m);
    fwd_len = 0;
}

static void handle_key(unsigned char byte)
{
    int arg = 0;
    enum a2mux_action act = a2mux_feed(&core, byte, &arg);

    switch (act) {
    case A2MUX_ACT_NONE:
        break;
    case A2MUX_ACT_FORWARD:
        if (fwd_len < sizeof(fwd_buf))
            fwd_buf[fwd_len++] = (unsigned char)arg;
        break;
    case A2MUX_ACT_CREATE:
        flush_forward();
        if (create_window() >= 0)
            show_status();
        break;
    case A2MUX_ACT_NEXT:
        flush_forward();
        if (a2mux_step(&core, 1) >= 0)
            switch_to(core.active);
        break;
    case A2MUX_ACT_PREV:
        flush_forward();
        if (a2mux_step(&core, -1) >= 0)
            switch_to(core.active);
        break;
    case A2MUX_ACT_SWITCH:
        flush_forward();
        switch_to(arg);
        break;
    case A2MUX_ACT_LIST:
        flush_forward();
        show_status();
        break;
    case A2MUX_ACT_HELP:
        flush_forward();
        show_help();
        break;
    }
}

int main(int argc, char **argv)
{
    unsigned char prefix = A2MUX_DEFAULT_PREFIX;
    int i, ncmd;

    for (i = 1; i < A2MUX_MAXWIN; i++) {
        wins[i].master = -1;
        wins[i].pid = -1;
    }
    wins[0].master = -1;
    wins[0].pid = -1;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(1);
            return 0;
        }
        if (!strcmp(argv[i], "-e") && i + 1 < argc) {
            if (a2mux_parse_prefix(argv[++i], &prefix) < 0) {
                usage(2);
                return 2;
            }
            continue;
        }
        if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            int v = atoi(argv[++i]);

            if (v < 1 || v > A2MUX_MAXWIN) {
                usage(2);
                return 2;
            }
            maxwin = v;
            continue;
        }
        if (argv[i][0] == '-' && argv[i][1]) {
            usage(2);
            return 2;
        }
        break;                          /* COMMAND starts here */
    }
    ncmd = argc - i;
    if (ncmd > 0) {
        if (ncmd > A2MUX_MAXWIN + 1) {
            usage(2);
            return 2;
        }
        child_path = argv[i];
        child_argc = ncmd;
        {
            int k;

            for (k = 0; k < ncmd; k++)
                child_argv[k] = argv[i + k];
            child_argv[ncmd] = 0;
        }
    }

    a2mux_init(&core, prefix);
    build_child_env();
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, a2mux_sigint);
    signal(SIGTERM, on_stop);
    signal(SIGHUP, on_stop);

    if (create_window() < 0)
        return 1;
    show_status();

    if (tcgetattr(0, &orig_tty) == 0) {
        struct termios raw = orig_tty;

        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0)
            tty_saved = 1;
    }

    while (!stop_flag && core.nwin > 0) {
        struct pollfd pfds[1 + A2MUX_MAXWIN];
        int fd_index[1 + A2MUX_MAXWIN];
        nfds_t np = 0;
        int r, k;

        if (got_int) {
            got_int = 0;
            if (core.active >= 0 && core.alive[core.active])
                (void)write_all(wins[core.active].master,
                                (const unsigned char *)"\003", 1);
        }

        pfds[np].fd = 0;
        pfds[np].events = POLLIN;
        pfds[np].revents = 0;
        fd_index[np] = -1;
        np++;
        for (i = 0; i < A2MUX_MAXWIN; i++) {
            if (!core.alive[i])
                continue;
            pfds[np].fd = wins[i].master;
            pfds[np].events = POLLIN;
            pfds[np].revents = 0;
            fd_index[np] = i;
            np++;
        }

        r = poll(pfds, np, A2MUX_POLL_MS);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        /* Reap any window whose shell exited (background windows
         * included); EOF on its master is the other path below. */
        for (i = 0; i < A2MUX_MAXWIN; i++) {
            int status;

            if (core.alive[i] && wins[i].pid > 0 &&
                waitpid(wins[i].pid, &status, WNOHANG) == wins[i].pid)
                close_window(i, 1);
        }
        if (core.nwin == 0)
            break;
        if (r == 0)
            continue;

        for (k = 0; k < (int)np; k++) {
            int idx = fd_index[k];
            static unsigned char in[64];
            int n;
            unsigned u;

            if (!(pfds[k].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            if (idx < 0) {              /* user terminal */
                n = (int)read(0, in, sizeof(in));
                if (n <= 0)
                    stop_flag = 1;
                for (u = 0; n > 0 && u < (unsigned)n; u++)
                    handle_key(in[u]);
                flush_forward();
                if (core.active < 0)
                    break;
            } else {                    /* a window master */
                if (!core.alive[idx])
                    continue;
                n = (int)read(wins[idx].master, in, sizeof(in));
                if (n <= 0) {
                    close_window(idx, 0);
                    continue;
                }
                if (idx == core.active)
                    write_all(1, in, (unsigned)n);
                else
                    for (u = 0; u < (unsigned)n; u++)
                        (void)a2mux_ring_push(&rings[idx], in[u]);
            }
        }
    }

    while (core.nwin > 0) {
        int idx = core.active;

        if (idx < 0)
            break;
        close_window(idx, 0);
    }
    if (tty_saved)
        tcsetattr(0, TCSANOW, &orig_tty);
    return 0;
}
