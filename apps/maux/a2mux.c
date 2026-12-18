/* a2mux -- lightweight terminal multiplexer (A2-1550 Phase 1,
 * A2-1575 Phase 2 detach/reattach).
 *
 *   a2mux [-e PREFIX] [-n MAXWIN] [-h|--help] [COMMAND [ARGS...]]
 *   a2mux ls                      list sessions, prune dead ones
 *   a2mux -a [NAME]               attach to NAME (default: newest)
 *   a2mux -S [NAME] [COMMAND ...] create a detached session and attach
 *   a2mux --server NAME [CMD ...] (internal) run the session server
 *
 *   A minimal tmux/screen for Wozix: run up to MAXWIN shell windows on
 *   kernel PTYs (pty_open_any, A2-1533) and relay between the user's
 *   terminal (stdin/stdout: local console, SSC serial or telnet -- all
 *   look the same from here) and the active window's PTY master.
 *   Background windows keep running; their recent output is kept in a
 *   bounded per-window redraw tail and replayed on switch-in.
 *
 *   Prefix key (default ^A, -e selects another, e.g. -e ^B):
 *     ^A c   create a window running COMMAND (default /bin/msh)
 *     ^A n   next window        ^A p   previous window
 *     ^A 0..3  switch to window N
 *     ^A w   list windows       ^A ?   help
 *     ^A d   detach (Phase 2: session keeps running, client exits 0)
 *     ^A ^A  send a literal ^A to the active window
 *   Clean exit (0) when every window has closed or stdin EOFs.
 *   Child shells get TERM=vt100 in their environment.
 *
 *   Phase 2 (A2-1575): `a2mux -S [name]` forks a background *server*
 *   (setsid, stdio on /dev/null) that owns the window PTYs and a
 *   rendezvous under /var/run/a2mux/<name>; the launching process
 *   becomes the first *client*. `^A d` (or client EOF / abrupt
 *   disconnect) drops the client and leaves the server, its children
 *   and the session file running; `a2mux -a [name]` opens the control
 *   PTY pair from any terminal and replays the active window's tail.
 *   `a2mux ls` lists sessions and prunes files whose server is gone.
 *
 *   Wozix has no mkfifo/mknod or Unix-domain sockets, so the attach
 *   channel is a kernel PTY pair: the server keeps the slave
 *   (/dev/ptyN), a client opens the master (/dev/ptymN) and relays its
 *   terminal raw. The four pairs are shared with the windows, so a
 *   session runs at most PTY_PAIRS-1 = 3 windows and the plain
 *   (no -S/-a) invocation keeps Phase 1's four-window local mode.
 *   The pair is set raw (no ICANON/ECHO); the server folds client
 *   input with pr_to_master and window output with pr_to_wire.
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
#ifdef A2MUX_HOST
#define _GNU_SOURCE 1
#endif

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <dirent.h>
#include <sys/stat.h>

#ifdef A2MUX_HOST
#include <sys/socket.h>
#include <sys/un.h>
#include "a2mux_host_compat.h"
#else
#include <maux.h>
#include <pty.h>
#endif

#include "a2mux_core.h"
#include "a2mux_session.h"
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

/* A2-1604: cold CLI/session paths go to the Language Card overlay
 * (.lc.text, $D000+) so the flat $0800-$BDFF image -- and thus the $BE00
 * margin -- keeps room for the relay loop.  The section attribute is
 * inert on the host build (A2MUX_HOST) and the host tests still link it. */
#if defined(A2MUX_USE_LC) && !defined(A2MUX_HOST)
#define A2MUX_LC __attribute__((noinline, section(".lc.text")))
#else
#define A2MUX_LC
#endif

#if defined(A2MUX_USE_LC) && !defined(A2MUX_HOST)
extern char __maux_lc_lma[], __maux_lc_vma[], __maux_lc_size[];
extern const unsigned char __maux_lc_sig_ref[8];
static char lc_self_path[] = "/bin/a2mux";
static const char lc_self_alt[] = "/mnt/MINIX/bin/a2mux";

/* A2-1604: a forked child gets a fresh bank whose Language Card RAM does
 * not carry this binary's overlay, so it must re-copy .lc from the image
 * before it calls any LC code (the msh L3 pattern).  Runs flat. */
static void maux_lc_reload(void)
{
    char fbuf[128];
    unsigned rem = (unsigned)__maux_lc_size, off = 0, i;
    unsigned char *dst = (unsigned char *)__maux_lc_vma;
    volatile unsigned char *lc = (volatile unsigned char *)0xC08B;
    unsigned skip = (unsigned)(unsigned long)__maux_lc_lma - 0x0800u;
    int fd = open(lc_self_path, O_RDONLY);

    if (fd < 0)
        fd = open(lc_self_alt, O_RDONLY);
    if (fd < 0)
        _exit(126);
    fbuf[0] = 2; fbuf[1] = (char)fd; *(unsigned *)(fbuf + 2) = skip; fbuf[4] = 0;
    if (maux_syscall(0xCE, fbuf) == 0)
        skip = 0;
    while (skip) {
        int n = (int)read(fd, fbuf, skip > 128 ? 128 : skip);
        if (n <= 0) _exit(126);
        skip -= (unsigned)n;
    }
    while (rem) {
        int n = (int)read(fd, fbuf, rem > 128 ? 128 : rem);
        if (n <= 0) break;
        (void)*lc; (void)*lc;             /* re-latch LC write-enable */
        memcpy(dst + off, fbuf, (unsigned)n);
        off += (unsigned)n; rem -= (unsigned)n;
    }
    close(fd);
    if (rem) _exit(126);
    (void)*lc; (void)*lc;
    for (i = 0; i < 8; i++)
        if (dst[i] != __maux_lc_sig_ref[i]) _exit(126);
}
#else
#define maux_lc_reload() ((void)0)
#endif

#define A2MUX_DEFAULT_PREFIX 0x01       /* ^A */
#define A2MUX_POLL_MS 200
#define A2MUX_SRV_MAXWIN (PTY_PAIRS - 1)        /* one pair: attach channel */
#define A2MUX_CLEAR "\x1b[2J\x1b[H"

struct a2mux_window {
    int master;
    int pid;
    int pair;
    struct pr_state pr;                 /* input fold (wire -> master) */
    struct pr_state pr_out;             /* output fold (master -> wire) */
};

static struct a2mux_window wins[A2MUX_MAXWIN];
static struct a2mux_tail tails[A2MUX_MAXWIN];   /* static: soft stack */
static struct a2mux_core core;
static struct a2mux_hs hs;
static volatile unsigned char stop_flag;
static int maxwin = A2MUX_MAXWIN;
static const char *child_path = "/bin/msh";
static char *child_argv[A2MUX_MAXWIN + 2];
static int child_argc;
static struct termios orig_tty;
static int tty_saved;
static char term_var[] = "TERM=vt100";
static char cols_var[16];               /* "COLUMNS=<n>" (A2-1600) */
static char lines_var[16];              /* "LINES=<n>" */
static char *child_env[20];
static int session_cols = A2MUX_COLS_DEF;   /* client geometry (A2-1600) */
static int session_rows = A2MUX_ROWS_DEF;
static struct a2mux_title titles[A2MUX_MAXWIN];
static int renaming = -1;               /* index being renamed, else -1 */
static int ever_attached;               /* a client has attached once */
static int help_overlay;                /* A2-1604: ^A ? overlay shown */
static int kill_confirm;                /* A2-1608: ^A k awaits y/N */
static int picker_on;                   /* A2-1611: ^A " window picker */
static int picker_sel;
static unsigned geom_seen;              /* attach geometry bytes read (A2-1600) */
static unsigned char geom_bytes[A2MUX_ATTACH_GEOM_LEN];

static int session_mode;                /* server owns a control pair */
static int out_fd = 1;                  /* where client output goes */
static int attached;                    /* a client holds the control master */
static int ctl_pair = -1;
static int ctl_slave_fd = -1;           /* the server's control slave */
static char sess_name[A2MUX_SESS_NAME_MAX + 1];

/* A2-1595: defined with the ls/prune helpers below; attach/kill need them
 * earlier. */
A2MUX_LC static int sess_alive(const struct a2mux_sess *s);
A2MUX_LC static void reap_stale(const char *name);
static void redraw_active(void);

static void on_stop(int sig)
{
    (void)sig;
    stop_flag = 1;
}

A2MUX_LC static void usage(int fd)
{
    static const char text[] =
        "usage: a2mux [-e PREFIX] [-n MAXWIN] [-h|--help] [COMMAND [ARGS...]]\n"
        "       a2mux ls | a2mux attach [NAME] | a2mux kill NAME\n"
        "       a2mux -s NAME [COMMAND...] | a2mux new -s NAME [COMMAND...]\n"
        "  terminal multiplexer; prefix ^A (or -e e.g. ^B):\n"
        "  ^A c create  ^A n/p next/prev  ^A 0-3 switch  ^A w list\n"
        "  ^A k kill window (y/N)       ^A , rename window\n"
        "  ^A \" picker  ^A ^A last window  ^A a send literal ^A\n"
        "  ^A ? help    ^A d detach\n"
        "  windows run COMMAND (default /bin/msh) with TERM=vt100\n"
        "  subcommands: ls (list), attach [NAME] (reattach, -a), kill NAME\n"
        "  -s/--name NAME names the session (1..16 of [A-Za-z0-9_.-])\n";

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

static void puts_fd(int fd, const char *s)
{
    (void)write_all(fd, (const unsigned char *)s, (unsigned)strlen(s));
}

/* Set a descriptor raw (no canonical editing, no echo). The control
 * pair must pass keystrokes through untouched; the kernel then only
 * sees the pr_to_master commit bytes the server feeds it. */
static int set_raw_fd(int fd)
{
    struct termios t;

    if (tcgetattr(fd, &t) < 0)
        return -1;
    t.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    return tcsetattr(fd, TCSANOW, &t);
}

/* ---- control channel --------------------------------------------------
 * Guest: the server keeps the pair's slave (/dev/ptyN) and a client opens
 * the master (/dev/ptymN). The host loopback test installs a Unix socket
 * rendezvous instead (a PTY master cannot be reopened by name on Linux and
 * a held master would keep the slave from ever EOF'ing); the server and
 * client relay code is identical either way. */
#ifdef A2MUX_HOST
static const char *ctl_sock_path;
static int ctl_listen_fd = -1;

void a2mux_host_set_socket(const char *path)
{
    ctl_sock_path = path;
}

static int host_listen(void)
{
    struct sockaddr_un a;
    int fd;

    (void)unlink(ctl_sock_path);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, ctl_sock_path, sizeof(a.sun_path) - 1);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 ||
        listen(fd, 1) < 0) {
        close(fd);
        return -1;
    }
    ctl_listen_fd = fd;
    return fd;
}

static int host_accept(void)
{
    int c;

    do {
        c = (int)accept(ctl_listen_fd, 0, 0);
    } while (c < 0 && errno == EINTR && !stop_flag);
    return c;
}

static int host_connect(void)
{
    struct sockaddr_un a;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if (fd < 0)
        return -1;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, ctl_sock_path, sizeof(a.sun_path) - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}
#endif

A2MUX_LC static int ctl_open_master(int pair)
{
#ifdef A2MUX_HOST
    if (ctl_sock_path)
        return host_connect();
    (void)pair;
    errno = ENODEV;             /* host runs only with the socket test */
    return -1;
#else
    char path[16];
    int i;

    for (i = 0; i < 9; i++)
        path[i] = "/dev/ptym"[i];
    path[9] = (char)('0' + pair);
    path[10] = 0;
    return open(path, O_RDWR);
#endif
}

#ifndef A2MUX_HOST
/* Guest: open the pair's slave (/dev/ptyN). */
A2MUX_LC static int ctl_open_slave_pair(int pair)
{
    char path[16];
    int i;

    for (i = 0; i < 8; i++)
        path[i] = "/dev/pty"[i];
    path[8] = (char)('0' + pair);
    path[9] = 0;
    return open(path, O_RDWR);
}
#endif

/* The server's end of the rendezvous. Guest: allocate a PTY pair and
 * keep the slave (drop the master). Host test: listen and take the first
 * client. */
A2MUX_LC static int ctl_open_server(int *pair_out)
{
#ifdef A2MUX_HOST
    if (ctl_sock_path) {
        if (ctl_listen_fd < 0 && host_listen() < 0)
            return -1;
        *pair_out = 0;
        return host_accept();
    }
#endif
    {
        int m = -1, s = -1;

        if (pty_open_any(&m, &s, pair_out) < 0)
            return -1;
        close(m);
        return s;
    }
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

    if (out_fd < 0)
        return;
    status_len = 0;
    status_puts("[a2mux");
    if (sess_name[0]) {
        status_putc(' ');
        status_puts(sess_name);
    }
    if (renaming >= 0) {
        status_puts(" rename>");
        status_puts(titles[renaming].buf);
    } else if (core.active >= 0) {
        status_putc(' ');
        status_puts(titles[core.active].buf);   /* A2-1600 title */
    }
    for (i = 0; i < A2MUX_MAXWIN; i++) {
        if (!core.alive[i])
            continue;
        status_putc(' ');
        if (i == core.active)
            status_putc('*');
        status_putd(i);
        status_putc(':');
        status_puts(titles[i].buf);
        if (core.activity[i])
            status_putc('*');           /* A2-1611 unseen output */
    }
    status_puts("] ");
    status_putc('^');
    status_putc((char)(core.prefix == 0x7F ? '?' : '@' + core.prefix));
    status_puts("? help\r\n");
    write_all(out_fd, (const unsigned char *)status_buf, status_len);
}

/* A2-1600: `^A w` window list, one line per alive window with its title. */
A2MUX_LC static void show_windows(void)
{
    int i;

    if (out_fd < 0)
        return;
    status_len = 0;
    status_puts("a2mux windows:");
    for (i = 0; i < A2MUX_MAXWIN; i++) {
        if (!core.alive[i])
            continue;
        status_putc(' ');
        if (i == core.active)
            status_putc('*');
        status_putd(i);
        status_putc(':');
        status_puts(titles[i].buf);
        if (core.activity[i])
            status_putc('*');
    }
    status_puts("\r\n");
    write_all(out_fd, (const unsigned char *)status_buf, status_len);
}

/* A2-1611: `^A "` interactive window picker overlay. */
static void show_picker(void)
{
    int i;

    if (out_fd < 0)
        return;
    status_len = 0;
    status_puts("a2mux pick (j/k, Enter, q):");
    for (i = 0; i < A2MUX_MAXWIN; i++) {
        if (!core.alive[i])
            continue;
        status_puts(" [");
        status_putd(i);
        status_putc(']');
        status_putc(i == picker_sel ? '>' : ' ');
        status_puts(titles[i].buf);
        if (i == core.active)
            status_putc('*');
    }
    status_puts("\r\n");
    write_all(out_fd, (const unsigned char *)status_buf, status_len);
}

/* A2-1608: `^A k` confirmation prompt. */
static void show_confirm_kill(void)
{
    if (out_fd < 0)
        return;
    status_len = 0;
    status_puts("Kill window ");
    status_putd(core.active);
    status_puts("? (y/N)");
    status_puts("\r\n");
    write_all(out_fd, (const unsigned char *)status_buf, status_len);
}

/* A2-1595: a concise keybinding help overlay (the `^A ?` binding). */
A2MUX_LC static void show_help(void)
{
    static const char help[] =
        "-- a2mux keys (prefix ^A, -e to change) --\r\n"
        "  ^A c  create a window        ^A n / ^A p  next / prev window\r\n"
        "  ^A 0-3 switch to window N    ^A w  list windows\r\n"
        "  ^A ,  rename the active window (CR commits, ESC cancels)\r\n"
        "  ^A k  kill the active window (confirm y/N)\r\n"
        "  ^A \"  window picker (j/k move, Enter select, q cancel)\r\n"
        "  ^A ^A last window   ^A a  send a literal ^A\r\n"
        "  ^A d  detach (server stays)\r\n"
        "  ^A ?  this help -- press any key to dismiss\r\n"
        "outside: a2mux ls | a2mux attach NAME | a2mux kill NAME\r\n";

    if (out_fd >= 0)
        write_all(out_fd, (const unsigned char *)help, sizeof(help) - 1);
}

/* A2-1604: the ^A ? overlay dismisses on the next key and redraws the
 * active window (clear + tail replay in a session, status line locally). */
static void dismiss_overlay(void)
{
    help_overlay = 0;
    if (session_mode)
        redraw_active();
    else
        show_status();
}

/* ---- child environment: environ with TERM=vt100 forced ---- */
/* "KEY=<decimal>" into dst (>= 16 bytes). */
A2MUX_LC static void fmt_env(char *dst, const char *key, int v)
{
    unsigned i = 0;

    while (key[i]) {
        dst[i] = key[i];
        i++;
    }
    dst[i++] = '=';
    {
        char t[4];
        int q = 0;
        unsigned u = (unsigned)v;

        if (!u)
            t[q++] = '0';
        while (u) {
            t[q++] = (char)('0' + u % 10);
            u /= 10;
        }
        while (q)
            dst[i++] = t[--q];
    }
    dst[i] = 0;
}

/* A2-1595/1600: window shells get TERM=vt100 and the session geometry
 * (the attaching client's, defaulting to 80x24), so full-screen tools
 * (vi, top, less) that read the environment rather than the tty still
 * work.  Any inherited TERM/COLUMNS/LINES is dropped first so a stale
 * console value cannot win.  Called at startup and again before each
 * window spawn (the geometry is known only after attach). */
A2MUX_LC static void build_child_env(void)
{
    unsigned n = 0;
    char **ep;

    fmt_env(cols_var, "COLUMNS", session_cols);
    fmt_env(lines_var, "LINES", session_rows);
    if (environ) {
        for (ep = environ; *ep && n < sizeof(child_env) / sizeof(child_env[0]) - 4; ep++) {
            if (!strncmp(*ep, "TERM=", 5) || !strncmp(*ep, "COLUMNS=", 8) ||
                !strncmp(*ep, "LINES=", 6))
                continue;
            child_env[n++] = *ep;
        }
    }
    child_env[n++] = term_var;
    child_env[n++] = cols_var;
    child_env[n++] = lines_var;
    child_env[n] = 0;
}

/* ---- window lifecycle ---- */
static int create_window(void)
{
    static const char *const shells[2] = { "/bin/msh", "/mnt/MINIX/bin/msh" };
    unsigned char acts[10];
    int idx, master = -1, slave = -1, pid = -1, i, pair = -1;

    if (core.nwin >= maxwin) {
        puts_fd(out_fd < 0 ? 2 : out_fd, "a2mux: window limit reached\r\n");
        return -1;
    }
    idx = a2mux_add(&core);
    if (idx < 0)
        return -1;
    if (pty_open_any(&master, &slave, &pair) < 0) {
        puts_fd(out_fd < 0 ? 2 : out_fd, "a2mux: no free PTY pair\r\n");
        a2mux_close(&core, idx);
        return -1;
    }
    acts[0] = MAUX_FDACT_DUP; acts[1] = 0; acts[2] = (unsigned char)slave;
    acts[3] = MAUX_FDACT_DUP; acts[4] = 1; acts[5] = (unsigned char)slave;
    acts[6] = MAUX_FDACT_DUP; acts[7] = 2; acts[8] = (unsigned char)slave;
    acts[9] = MAUX_FDACT_END;
    build_child_env();              /* A2-1600: current session geometry */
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
        puts_fd(out_fd < 0 ? 2 : out_fd, "a2mux: cannot run shell\r\n");
        close(master);
        a2mux_close(&core, idx);
        return -1;
    }
    wins[idx].master = master;
    wins[idx].pid = pid;
    wins[idx].pair = pair;
    memset(&wins[idx].pr, 0, sizeof(wins[idx].pr));
    memset(&wins[idx].pr_out, 0, sizeof(wins[idx].pr_out));
    a2mux_tail_clear(&tails[idx]);
    a2mux_title_set(&titles[idx], "sh");   /* A2-1600 default title */
    /* a2mux_add already made idx active; any window it replaced is
     * untouched (its output tail rolls on). */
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
#ifdef A2MUX_HOST
    host_pty_release(wins[idx].pair);
#endif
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
    a2mux_tail_clear(&tails[idx]);
    a2mux_close(&core, idx);
}

/* Local mode (Phase 1): replay and *consume* the buffered raw bytes. */
static void drain_tail(int idx)
{
    unsigned char byte;

    if (out_fd < 0)
        return;
    while (a2mux_tail_pop(&tails[idx], &byte))
        write_all(out_fd, &byte, 1);
}

/* Session mode: clear the client screen and replay the tail without
 * consuming it, so every switch-in/reattach rebuilds the recent view. */
static void replay_tail(int idx)
{
    unsigned i, n;

    if (out_fd < 0 || idx < 0 || idx >= A2MUX_MAXWIN)
        return;
    n = a2mux_tail_len(&tails[idx]);
    for (i = 0; i < n; i++) {
        unsigned char b;

        if (a2mux_tail_peek(&tails[idx], i, &b))
            write_all(out_fd, &b, 1);
    }
}

static void redraw_active(void)
{
    if (out_fd < 0)
        return;
    write_all(out_fd, (const unsigned char *)A2MUX_CLEAR, sizeof(A2MUX_CLEAR) - 1);
    replay_tail(core.active);
    show_status();
}

static void switch_to(int idx)
{
    if (a2mux_select(&core, idx) < 0)
        return;
    if (session_mode) {
        redraw_active();
        return;
    }
    drain_tail(idx);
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
#ifdef A2MUX_HOST
    /* The host test's window ptys are Linux ttys, whose commit byte is
     * LF, not maux's $8D. */
    { unsigned q; for (q = 0; q < m; q++) if (mout[q] == 0x8D) mout[q] = '\n'; }
#endif
    if (m)
        write_all(wins[core.active].master, mout, m);
    fwd_len = 0;
}

/* Feed one terminal byte through the prefix state machine. Returns 1
 * when the user asked to detach (^A d). */
static int feed_input(unsigned char byte)
{
    int arg = 0;
    enum a2mux_action act;

    if (help_overlay) {                 /* A2-1604: any key dismisses */
        dismiss_overlay();
        return 0;
    }
    if (kill_confirm) {                 /* A2-1608: y/N kill the window */
        kill_confirm = 0;
        if ((byte == 'y' || byte == 'Y') && core.active >= 0)
            close_window(core.active, 0);
        if (core.nwin > 0)
            show_status();
        return 0;
    }
    if (picker_on) {                    /* A2-1611: window picker keys */
        if (byte == 'j' || byte == 'n') {
            int k;
            for (k = 1; k <= A2MUX_MAXWIN; k++) {
                int j = (picker_sel + k) % A2MUX_MAXWIN;
                if (core.alive[j]) { picker_sel = j; break; }
            }
        } else if (byte == 'k' || byte == 'p') {
            int k;
            for (k = 1; k <= A2MUX_MAXWIN; k++) {
                int j = (picker_sel + A2MUX_MAXWIN - k) % A2MUX_MAXWIN;
                if (core.alive[j]) { picker_sel = j; break; }
            }
        } else if (byte == '\r' || byte == '\n' || byte == ' ') {
            picker_on = 0;
            switch_to(picker_sel);
            return 0;
        } else if (byte >= '0' && byte < '0' + A2MUX_MAXWIN) {
            int j = byte - '0';
            if (core.alive[j]) {
                picker_on = 0;
                switch_to(j);
                return 0;
            }
        } else if (byte == 'q' || byte == 0x1B) {
            picker_on = 0;
            if (session_mode)
                redraw_active();
            else
                show_status();
            return 0;
        }
        show_picker();
        return 0;
    }
    if (renaming >= 0) {                /* A2-1600: editing a title */
        int r = a2mux_title_put(&titles[renaming], byte, "sh");

        if (r != 0) {
            renaming = -1;
            show_status();
        }
        return 0;
    }
    act = a2mux_feed(&core, byte, &arg);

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
        show_windows();
        break;
    case A2MUX_ACT_RENAME:
        flush_forward();
        if (core.active >= 0) {
            renaming = core.active;
            a2mux_title_set(&titles[core.active], "");
            show_status();
        }
        break;
    case A2MUX_ACT_KILLWIN:
        flush_forward();
        if (core.active >= 0) {
            kill_confirm = 1;
            show_confirm_kill();
        }
        break;
    case A2MUX_ACT_LASTWIN:
        flush_forward();
        if (core.last_active >= 0 && core.last_active != core.active &&
            core.last_active < A2MUX_MAXWIN && core.alive[core.last_active])
            switch_to(core.last_active);    /* a2mux_select swaps last/active */
        break;
    case A2MUX_ACT_PICKER:
        flush_forward();
        if (core.nwin > 0) {
            picker_on = 1;
            picker_sel = core.active >= 0 ? core.active : 0;
            show_picker();
        }
        break;
    case A2MUX_ACT_HELP:
        flush_forward();
        show_help();
        help_overlay = 1;
        break;
    case A2MUX_ACT_DETACH:
        flush_forward();
        return 1;
    }
    return 0;
}

/* ---- session file ---- */
A2MUX_LC static void write_session_file(int at)
{
    struct a2mux_sess s;
    char path[A2MUX_SESS_LINE_MAX], line[A2MUX_SESS_LINE_MAX];
    int fd, n;

    if (!sess_name[0] || ctl_pair < 0)
        return;
    if (a2mux_sess_path(sess_name, path, sizeof path) < 0)
        return;
    strcpy(s.name, sess_name);
    s.pid = (unsigned)getpid();
    s.pair = ctl_pair;
    s.nwin = core.nwin;
    s.cols = session_cols;
    s.rows = session_rows;
    s.attached = at;
    n = a2mux_sess_encode(&s, line, sizeof line);
    if (n < 0)
        return;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    (void)write_all(fd, (const unsigned char *)line, (unsigned)n);
    close(fd);
}

A2MUX_LC static int read_record_path(const char *path, struct a2mux_sess *s)
{
    char line[A2MUX_SESS_LINE_MAX];
    int fd, n;

    fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    n = (int)read(fd, line, sizeof(line) - 1);
    close(fd);
    if (n <= 0)
        return -1;
    line[n] = 0;
    return a2mux_sess_decode(line, s);
}

A2MUX_LC static int read_session(const char *name, struct a2mux_sess *s)
{
    char path[A2MUX_SESS_LINE_MAX];

    if (a2mux_sess_path(name, path, sizeof path) < 0)
        return -1;
    return read_record_path(path, s);
}

/* "<A2MUX_SESS_DIR>/<d_name>" for a raw directory entry. */
A2MUX_LC static int sess_entry_path(const char *d_name, char *out, unsigned max)
{
    unsigned d = sizeof(A2MUX_SESS_DIR) - 1, i;

    if (max < d + 1 + strlen(d_name) + 1)
        return -1;
    for (i = 0; i < d; i++)
        out[i] = A2MUX_SESS_DIR[i];
    out[d++] = '/';
    for (i = 0; d_name[i]; i++)
        out[d++] = d_name[i];
    out[d] = 0;
    return 0;
}

static void ctl_mark_detached(void)
{
    attached = 0;
    out_fd = -1;
    geom_seen = 0;
    a2mux_hs_init(&hs);
    write_session_file(0);
}

/* Drop the client on ^A d: tell it, then make its next read EOF. The
 * guest closes and reopens the control slave; the host closes the
 * connection and the server loop accepts the next one from the
 * listener. */
static void detach_client(void)
{
    static const char bye[] = "\r\n[a2mux detached]\r\n";

    if (attached && out_fd >= 0)
        (void)write_all(out_fd, (const unsigned char *)bye, sizeof(bye) - 1);
    ctl_mark_detached();
    if (ctl_slave_fd >= 0) {
        close(ctl_slave_fd);
        ctl_slave_fd = -1;
    }
#ifdef A2MUX_HOST
    /* listener stays; the loop accepts the next client */
#else
    ctl_slave_fd = ctl_open_slave_pair(ctl_pair);
    if (ctl_slave_fd >= 0)
        (void)set_raw_fd(ctl_slave_fd);
#endif
}

/* ---- server: owns the windows and the control channel ---- */

static int server_main(void)
{
    int i;

    /* No mkdir: the rendezvous is a plain file in the already-staged
     * /var/run (guest mkdir() is a ProDOS MLI call that does not create
     * Minix subdirectories -- A2-1585). */
    if (maxwin > A2MUX_SRV_MAXWIN)
        maxwin = A2MUX_SRV_MAXWIN;
    ctl_slave_fd = ctl_open_server(&ctl_pair);
    if (ctl_slave_fd < 0) {
        puts_fd(2, "a2mux: no free PTY pair for the session\r\n");
        return 1;
    }
    (void)set_raw_fd(ctl_slave_fd);
    a2mux_hs_init(&hs);
    attached = 0;
    out_fd = -1;
    geom_seen = 0;
    write_session_file(0);              /* nwin 0 until the first client */

    while (!stop_flag && !(ever_attached && core.nwin == 0)) {
        struct pollfd pfds[1 + A2MUX_MAXWIN];
        int fd_index[1 + A2MUX_MAXWIN];
        nfds_t np = 0;
        int r, k, detach_req = 0;

#ifdef A2MUX_HOST
        if (ctl_slave_fd < 0 && ctl_sock_path && ctl_listen_fd >= 0) {
            pfds[np].fd = ctl_listen_fd;    /* wait for the next client */
            pfds[np].events = POLLIN;
            pfds[np].revents = 0;
            fd_index[np] = -2;
            np++;
        } else
#endif
        if (ctl_slave_fd >= 0) {
            pfds[np].fd = ctl_slave_fd;
            pfds[np].events = POLLIN;
            pfds[np].revents = 0;
            fd_index[np] = -1;
            np++;
        }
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

        for (i = 0; i < A2MUX_MAXWIN; i++) {
            int status;

            if (core.alive[i] && wins[i].pid > 0 &&
                waitpid(wins[i].pid, &status, WNOHANG) == wins[i].pid) {
                close_window(i, 1);
            }
        }
        if (ever_attached && core.nwin == 0)
            break;
        if (r == 0)
            continue;

        for (k = 0; k < (int)np && !detach_req; k++) {
            int idx = fd_index[k];
            static unsigned char in[64];
            int n;
            unsigned u;

            if (!(pfds[k].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
#ifdef A2MUX_HOST
            if (idx == -2) {                    /* listener: next client */
                int c = host_accept();

                if (c >= 0) {
                    (void)set_raw_fd(c);
                    ctl_slave_fd = c;
                    attached = 0;
                    out_fd = -1;
                    geom_seen = 0;
                    a2mux_hs_init(&hs);
                }
                continue;
            }
#endif
            if (idx < 0) {                      /* control slave */
                n = (int)read(ctl_slave_fd, in, sizeof(in));
                if (n <= 0) {
                    if (attached) {
                        ctl_mark_detached();
#ifdef A2MUX_HOST
                        if (ctl_sock_path && ctl_slave_fd >= 0) {
                            close(ctl_slave_fd);
                            ctl_slave_fd = -1;
                        }
#endif
                    } else {
                        usleep(100000);     /* guest: no master yet */
                    }
                    continue;
                }
                for (u = 0; u < (unsigned)n && !detach_req; u++) {
                    unsigned char b = in[u];

                    if (hs.state != A2MUX_HS_DONE) {
                        unsigned sw = 0, j;

                        if (a2mux_hs_feed(&hs, b, &sw))
                            continue;
                        for (j = 0; j < sw; j++)
                            if (feed_input((unsigned char)A2MUX_ATTACH_MAGIC[j]))
                                detach_req = 1;
                    }
                    if (geom_seen < A2MUX_ATTACH_GEOM_LEN) {
                        geom_bytes[geom_seen++] = b;    /* A2-1600 */
                        if (geom_seen == A2MUX_ATTACH_GEOM_LEN) {
                            session_cols = a2mux_geom_cols(geom_bytes[0]);
                            session_rows = a2mux_geom_rows(geom_bytes[1]);
                        }
                        continue;
                    }
                    if (feed_input(b))
                        detach_req = 1;
                }
                if (!detach_req && hs.state == A2MUX_HS_DONE &&
                    geom_seen >= A2MUX_ATTACH_GEOM_LEN && !attached) {
                    attached = 1;
                    ever_attached = 1;
                    out_fd = ctl_slave_fd;
                    if (core.nwin == 0 && create_window() < 0) {
                        detach_req = 1;     /* no window: drop the client */
                    } else {
                        write_session_file(1);
                        redraw_active();
                    }
                }
                flush_forward();
            } else {                            /* a window master */
                unsigned char wout[64];
                unsigned m;

                if (!core.alive[idx])
                    continue;
                n = (int)read(wins[idx].master, in, sizeof(in));
                if (n <= 0) {
                    close_window(idx, 0);
                    continue;
                }
                m = pr_to_wire(&wins[idx].pr_out, in, (unsigned)n, wout);
                for (u = 0; u < m; u++)
                    (void)a2mux_tail_push(&tails[idx], wout[u]);
                if (idx == core.active && attached && out_fd >= 0 && m)
                    write_all(out_fd, wout, m);
                else if (idx != core.active)
                    core.activity[idx] = 1;     /* A2-1611 unseen output */
            }
        }
        if (detach_req)
            detach_client();
    }

    /* teardown: remove the rendezvous, end every child */
    {
        char path[A2MUX_SESS_LINE_MAX];

        if (sess_name[0] && a2mux_sess_path(sess_name, path, sizeof path) == 0)
            (void)unlink(path);
    }
    while (core.nwin > 0) {
        int idx = core.active;

        if (idx < 0)
            break;
        close_window(idx, 0);
    }
    if (ctl_slave_fd >= 0)
        close(ctl_slave_fd);
    return 0;
}

/* ---- client: relay the terminal to/from the control master ---- */
A2MUX_LC static int client_main(const char *name)
{
    struct a2mux_sess s;
    int mfd;

#ifdef A2MUX_HOST
    if (ctl_sock_path) {
        mfd = ctl_open_master(0);       /* connect; no record needed */
    } else
#endif
    {
        if (read_session(name, &s) < 0) {
            reap_stale(name);              /* no record or malformed */
            puts_fd(2, "a2mux: no such session\r\n");
            return 1;
        }
        if (!sess_alive(&s)) {
            reap_stale(name);              /* server gone: reap stale record */
            puts_fd(2, "a2mux: session gone; reaped\r\n");
            return 1;
        }
        mfd = ctl_open_master(s.pair);
    }
    if (mfd < 0) {
        puts_fd(2, "a2mux: session busy or gone\r\n");
        return 1;
    }
    if (tcgetattr(0, &orig_tty) == 0) {
        struct termios raw = orig_tty;

        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0)
            tty_saved = 1;
    }
    /* A2-1600: magic + 2 clamped geometry bytes from the client env. */
    {
        unsigned char hello[sizeof(A2MUX_ATTACH_MAGIC) - 1 +
                            A2MUX_ATTACH_GEOM_LEN];
        int cols = A2MUX_COLS_DEF, rows = A2MUX_ROWS_DEF;
        const char *e;

        if ((e = getenv("COLUMNS")) != 0 && atoi(e))
            cols = atoi(e);
        if ((e = getenv("LINES")) != 0 && atoi(e))
            rows = atoi(e);
        memcpy(hello, A2MUX_ATTACH_MAGIC, sizeof(A2MUX_ATTACH_MAGIC) - 1);
        hello[sizeof(A2MUX_ATTACH_MAGIC) - 1] = a2mux_geom_cols(cols);
        hello[sizeof(A2MUX_ATTACH_MAGIC)] = a2mux_geom_rows(rows);
        (void)write_all(mfd, hello, sizeof(hello));
    }

    while (!stop_flag) {
        struct pollfd pfds[2];
        int r;

        pfds[0].fd = 0;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = mfd;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;
        r = poll(pfds, 2, A2MUX_POLL_MS);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pfds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char in[64];
            int n = (int)read(0, in, sizeof(in));

            if (n <= 0)
                break;
            if (write_all(mfd, in, (unsigned)n) < 0)
                break;
        }
        if (pfds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned char in[64];
            int n = (int)read(mfd, in, sizeof(in));

            if (n <= 0)
                break;
            (void)write_all(1, in, (unsigned)n);
        }
    }
    if (tty_saved) {
        tcsetattr(0, TCSANOW, &orig_tty);
        tty_saved = 0;
    }
    close(mfd);
    return 0;
}

/* ---- ls / pruning ---- */
#ifdef A2MUX_HOST
A2MUX_LC static int sess_alive(const struct a2mux_sess *s)
{
    return s->pid > 0 && kill((pid_t)s->pid, 0) == 0;
}
#else
A2MUX_LC static int sess_alive(const struct a2mux_sess *s)
{
    int fd = ctl_open_slave_pair(s->pair);

    if (fd >= 0) {              /* the pair is free: the server is gone */
        close(fd);
        return 0;
    }
    return 1;                   /* EBUSY: the server still holds it */
}
#endif

A2MUX_LC static int do_ls(void)
{
    DIR *d = opendir(A2MUX_SESS_DIR);
    struct dirent *e;
    int n = 0;

    if (!d) {
        puts_fd(1, "a2mux: no sessions\r\n");
        return 0;
    }
    while ((e = readdir(d))) {
        struct a2mux_sess s;
        char path[A2MUX_SESS_LINE_MAX];
        char line[80];

        if (!a2mux_sess_file_ok(e->d_name))
            continue;
        if (sess_entry_path(e->d_name, path, sizeof path) < 0)
            continue;
        if (read_record_path(path, &s) < 0) {
            (void)unlink(path);                 /* malformed: prune */
            continue;
        }
        if (!sess_alive(&s)) {
            (void)unlink(path);
            continue;
        }
        {
            char *p = line;
            {
                unsigned k;

                for (k = 0; s.name[k] && p < line + sizeof(line) - 24; k++)
                    *p++ = s.name[k];
            }
            *p++ = ' ';
            *p++ = 'p'; *p++ = 'i'; *p++ = 'd'; *p++ = ' ';
            { unsigned v = s.pid; char t[12]; int q = 0;
              if (!v) t[q++] = '0';
              while (v) { t[q++] = (char)('0' + v % 10); v /= 10; }
              while (q) *p++ = t[--q]; }
            *p++ = ' ';
            *p++ = 'w'; *p++ = 'i'; *p++ = 'n'; *p++ = ' ';
            *p++ = (char)('0' + (s.nwin > 9 ? 9 : s.nwin));
            *p++ = ' ';
            { unsigned v = (unsigned)(s.cols > 0 ? s.cols : A2MUX_COLS_DEF);
              char t[4]; int q = 0;
              while (v) { t[q++] = (char)('0' + v % 10); v /= 10; }
              while (q) *p++ = t[--q]; }
            *p++ = 'x';
            { unsigned v = (unsigned)(s.rows > 0 ? s.rows : A2MUX_ROWS_DEF);
              char t[4]; int q = 0;
              while (v) { t[q++] = (char)('0' + v % 10); v /= 10; }
              while (q) *p++ = t[--q]; }
            *p++ = ' ';
            if (s.attached) {
                *p++ = 'a'; *p++ = 't'; *p++ = 't'; *p++ = 'a';
                *p++ = 'c'; *p++ = 'h'; *p++ = 'e'; *p++ = 'd';
            } else {
                *p++ = 'd'; *p++ = 'e'; *p++ = 't'; *p++ = 'a';
                *p++ = 'c'; *p++ = 'h'; *p++ = 'e'; *p++ = 'd';
            }
            *p++ = '\r'; *p++ = '\n';
            (void)write_all(1, (const unsigned char *)line, (unsigned)(p - line));
        }
        n++;
    }
    closedir(d);
    if (!n)
        puts_fd(1, "a2mux: no sessions\r\n");
    return 0;
}

/* Newest session name (for `a2mux -a` with no NAME). Returns 1 found. */
A2MUX_LC static int newest_session(char *out, unsigned max)
{
    DIR *d = opendir(A2MUX_SESS_DIR);
    struct dirent *e;
    int found = 0;
    unsigned best = 0;

    if (!d)
        return 0;
    while ((e = readdir(d))) {
        struct a2mux_sess s;
        char path[A2MUX_SESS_LINE_MAX];

        if (!a2mux_sess_file_ok(e->d_name))
            continue;
        if (sess_entry_path(e->d_name, path, sizeof path) < 0)
            continue;
        if (read_record_path(path, &s) < 0 || !sess_alive(&s)) {
            (void)unlink(path);         /* A2-1595: reap stale rendezvous */
            continue;
        }
        if (!found || s.pid > best) {
            unsigned k;

            for (k = 0; s.name[k] && k + 1 < max; k++)
                out[k] = s.name[k];
            out[k] = 0;
            best = s.pid;
            found = 1;
        }
    }
    closedir(d);
    return found;
}

/* A2-1595: remove a stale rendezvous record (its server is gone). */
A2MUX_LC static void reap_stale(const char *name)
{
    char path[A2MUX_SESS_LINE_MAX];

    if (a2mux_sess_path(name, path, sizeof path) == 0)
        (void)unlink(path);
}

/* a2mux kill NAME: SIGTERM the session server, which tears its windows
 * down and unlinks the rendezvous; a record whose server is already gone
 * is reaped here instead. */
A2MUX_LC static int do_kill(const char *name)
{
    struct a2mux_sess s;

    if (!a2mux_name_ok(name)) {
        puts_fd(2, "a2mux: bad session name\r\n");
        return 2;
    }
    if (read_session(name, &s) < 0) {
        puts_fd(2, "a2mux: no such session\r\n");
        return 1;
    }
    if (!sess_alive(&s)) {
        reap_stale(name);
        puts_fd(2, "a2mux: session already gone; reaped\r\n");
        return 0;
    }
    if (kill((pid_t)s.pid, SIGTERM) < 0) {
        reap_stale(name);
        puts_fd(2, "a2mux: cannot signal the session\r\n");
        return 1;
    }
    puts_fd(1, "a2mux: killed session\r\n");
    return 0;
}

A2MUX_LC static void wait_for_session(const char *name)
{
    int i;

    for (i = 0; i < 100; i++) {         /* ~10 s at 100 ms (warp-safe) */
        struct a2mux_sess s;

        if (read_session(name, &s) == 0)
            return;
        usleep(100000);
    }
}

static int do_session(void)
{
    struct a2mux_sess s;
    pid_t pid;

    /* A2-1608: never clobber a live session with the same name. */
    if (read_session(sess_name, &s) == 0 && sess_alive(&s)) {
        puts_fd(2, "a2mux: session already exists (attach or kill it first)\r\n");
        return 1;
    }
    pid = fork();

    if (pid < 0) {
        puts_fd(2, "a2mux: fork failed\r\n");
        return 1;
    }
    if (pid == 0) {
        int dn;

        maux_lc_reload();               /* fresh bank: restore the overlay */
        (void)setsid();
        dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, 0);
            (void)dup2(dn, 1);
            (void)dup2(dn, 2);
            if (dn > 2)
                close(dn);
        }
        _exit(server_main());
    }
    wait_for_session(sess_name);
    return client_main(sess_name);
}

/* ---- local mode (Phase 1) ---- */
static int local_main(void)
{
    int i;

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

        for (i = 0; i < A2MUX_MAXWIN; i++) {
            int status;

            if (core.alive[i] && wins[i].pid > 0 &&
                waitpid(wins[i].pid, &status, WNOHANG) == wins[i].pid) {
                close_window(i, 1);
            }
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
                    if (feed_input(in[u]))
                        puts_fd(1, "a2mux: not a session (start with -S)\r\n");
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
                else {
                    core.activity[idx] = 1;     /* A2-1611 unseen output */
                    for (u = 0; u < (unsigned)n; u++)
                        (void)a2mux_tail_push(&tails[idx], in[u]);
                }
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

int a2mux_main(int argc, char **argv)
{
    unsigned char prefix = A2MUX_DEFAULT_PREFIX;
    int i, cmd_start;
    const char *attach_name = 0;
    const char *session_name = 0;
    int server_direct = 0;

    for (i = 0; i < A2MUX_MAXWIN; i++) {
        wins[i].master = -1;
        wins[i].pid = -1;
        wins[i].pair = -1;
    }

    for (i = 1; i < argc; ) {
        const char *a = argv[i];

        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(1);
            return 0;
        }
        if (!strcmp(a, "ls"))
            return do_ls();
        if (!strcmp(a, "attach")) {
            i++;
            if (i < argc && argv[i][0] != '-')
                attach_name = argv[i++];
            else
                attach_name = "";
            break;
        }
        if (!strcmp(a, "kill") || !strcmp(a, "-k") || !strcmp(a, "--kill")) {
            i++;
            if (i >= argc) {
                usage(2);
                return 2;
            }
            return do_kill(argv[i]);
        }
        if (!strcmp(a, "-e") && i + 1 < argc) {
            if (a2mux_parse_prefix(argv[i + 1], &prefix) < 0) {
                usage(2);
                return 2;
            }
            i += 2;
            continue;
        }
        if (!strcmp(a, "-n") && i + 1 < argc) {
            int v = atoi(argv[i + 1]);

            if (v < 1 || v > A2MUX_MAXWIN) {
                usage(2);
                return 2;
            }
            maxwin = v;
            i += 2;
            continue;
        }
        if (!strcmp(a, "-a") || !strcmp(a, "--attach")) {
            i++;
            if (i < argc && argv[i][0] != '-')
                attach_name = argv[i++];
            else
                attach_name = "";
            break;
        }
        if (!strcmp(a, "new")) {            /* A2-1608: create a session */
            i++;
            if (!session_name)
                session_name = "main";
            continue;
        }
        if (!strcmp(a, "-s") || !strcmp(a, "--name") ||
            !strcmp(a, "-S") || !strcmp(a, "--session")) {
            i++;
            if (i < argc && argv[i][0] != '-')
                session_name = argv[i++];
            else
                session_name = "main";
            continue;
        }
        if (!strcmp(a, "--server")) {
            i++;
            if (i >= argc) {
                usage(2);
                return 2;
            }
            session_name = argv[i++];
            server_direct = 1;
            break;
        }
        if (a[0] == '-' && a[1]) {
            usage(2);
            return 2;
        }
        break;                          /* COMMAND starts here */
    }
    cmd_start = i;

    a2mux_init(&core, prefix);
    build_child_env();
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, a2mux_sigint);   /* A2-1606: forward ^C to the active window */
    signal(SIGTERM, on_stop);
    signal(SIGHUP, on_stop);

    if (attach_name) {
        char name[A2MUX_SESS_NAME_MAX + 1];

        if (attach_name[0]) {
            strncpy(name, attach_name, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
        } else if (!newest_session(name, sizeof(name))) {
            puts_fd(2, "a2mux: no sessions\r\n");
            return 1;
        }
        return client_main(name);
    }

    /* The rest of argv is the window command (session or local mode). */
    if (cmd_start < argc) {
        int k, n = argc - cmd_start;

        if (n > A2MUX_MAXWIN + 1) {
            usage(2);
            return 2;
        }
        child_path = argv[cmd_start];
        child_argc = n;
        for (k = 0; k < n; k++)
            child_argv[k] = argv[cmd_start + k];
        child_argv[n] = 0;
    }

    if (session_name) {
        if (!a2mux_name_ok(session_name)) {
            puts_fd(2, "a2mux: bad session name\r\n");
            return 2;
        }
        strncpy(sess_name, session_name, sizeof(sess_name) - 1);
        sess_name[sizeof(sess_name) - 1] = 0;
        session_mode = 1;
        if (server_direct)
            return server_main();
        return do_session();
    }

    return local_main();
}

#ifndef A2MUX_NO_MAIN
int main(int argc, char **argv)
{
    return a2mux_main(argc, argv);
}
#endif
