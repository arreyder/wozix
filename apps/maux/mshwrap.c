/* mshwrap -- local-console wrapper for /bin/msh (A2-1494,
 * P2-CRT-AUTO-BLANK).
 *
 * Shipped as /bin/msh on the workstation image; the real shell is
 * /bin/msh.real.  The wrapper exists because msh itself has only
 * 383 B of $BE00 headroom: the idle hook lives here instead.
 *
 * Passthrough (exec the real shell in place, zero behavior change):
 * any command-line argument (-i, -c, a script), a disabled timeout,
 * a non-console stdin/stdout (SYS_FDSTAT device byte outside the
 * console tty range $80-$83: SSC serial getty pipes, inetd sockets
 * and PTYs), a non-80-column console, or no free PTY pair.
 *
 * Relay mode (the bare local-console login shell): spawn the real
 * msh on a fresh PTY slave pair (the a2xterm A2-1383 arrangement, so
 * the real msh stages raw mode itself and kernel ^C goes to its
 * foreground job), put the console in raw mode, and relay bytes both
 * ways.  After CRTBLANK_TIMEOUT seconds (env $CRTBLANK_TIMEOUT, else
 * /etc/rc.conf, else 300; 0 disables) with no keypress AND the last
 * relayed output ending at a clean prompt, run /bin/crtblank -n -m -c
 * in the foreground: any key wakes it (the key is consumed there),
 * the screen is cleared, and the prompt is redrawn here before
 * relaying resumes -- the real msh never knows, its line state and
 * termios are untouched, and no child is left behind.
 *
 * A2-4135: at timeout expiry the wrapper defers blanking when $C01A
 * RDTEXT shows a graphics mode, or when /tmp/crtblank.inhibit exists
 * (empty = manual inhibit; PID = live-process inhibit, stale/malformed
 * files are removed).  SIGUSR1 resets the idle clock without a key.
 *
 * 0 kernel bytes, 0 msh bytes: userland wrapper only.
 */
#include <errno.h>
#include <fcntl.h>
#include <kstat.h>
#include <maux.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "crtidle_core.h"
#include "profile_core.h"   /* /etc/profile KEY=VALUE lines (A2-1814) */
#include "pty_relay_core.h"  /* pr_to_master: Enter -> $8D commit */
#include "rc_login.h"        /* LOGIN_REQUIRED (A2-1616) */
#include "ttyname.h"         /* tty_of_fd: the console's utmp line (A2-1616) */
#include "utmp.h"            /* the console session record (A2-1616) */

#define MW_REAL_SHELL "/bin/msh.real"
#define MW_BLANKER    "/bin/crtblank"
#define MW_RC_CONF    "/etc/rc.conf"
#define MW_PROFILE    "/etc/profile"

extern char **environ;
/* SYS_FDSTAT wrapper (sdk/maux/common/fdstat.c); not in a public header. */
extern int maux_fdstat(int fd);

static const char *mw_env(const char *name)
{
    unsigned n = 0;
    char **ep;

    if (!environ)
        return 0;
    while (name[n])
        ++n;
    for (ep = environ; *ep; ++ep)
        if (!strncmp(*ep, name, n) && (*ep)[n] == '=')
            return *ep + n + 1;
    return 0;
}

/* $CRTBLANK_TIMEOUT wins (invalid -> 300); else /etc/rc.conf; else 300. */
static unsigned long mw_timeout(void)
{
    unsigned long v;
    const char *e = mw_env("CRTBLANK_TIMEOUT");
    char buf[128];
    struct ci_scan s;
    int fd, n;

    if (e) {
        (void)ci_parse_timeout(e, &v);
        return v;
    }
    fd = open(MW_RC_CONF, O_RDONLY);
    if (fd < 0)
        return CI_DEFAULT_TIMEOUT;
    ci_scan_init(&s);
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        int i;
        for (i = 0; i < n; ++i) {
            ci_scan_feed(&s, buf[i]);
            if (s.phase == 2)
                break;
        }
        if (s.phase == 2)
            break;
    }
    close(fd);
    ci_scan_finish(&s);
    if (ci_scan_timeout(&s, &v))
        return v;
    return CI_DEFAULT_TIMEOUT;
}

/* A2-1814 (P2-a2e0-PS1-PROMPT): source /etc/profile assignments into the
 * environment before any mode runs, so the relay's own prompt and every
 * spawned shell -- console relay, `-i` telnet passthrough, the serial
 * getty pipes and login's /bin/msh -- see the image's PS1 ("a2e0$ ").
 * setenv(..., 0) never clobbers an inherited variable, so an explicit
 * PS1 override (a script, a test harness) wins. */
static void mw_apply_profile(void)
{
    char line[128];
    unsigned len = 0;
    int fd, drop = 0;

    fd = open(MW_PROFILE, O_RDONLY);
    if (fd < 0)
        return;
    for (;;) {
        char chunk[96];
        int n = (int)read(fd, chunk, sizeof chunk), i;

        if (n <= 0)
            break;
        for (i = 0; i < n; ++i) {
            char c = chunk[i];

            if (c == '\n') {
                if (!drop) {
                    char k[32], v[96];

                    line[len] = 0;
                    if (pf_parse_line(line, (int)len, k, sizeof k,
                                      v, sizeof v))
                        (void)setenv(k, v, 0);
                }
                len = 0;
                drop = 0;
            } else if (!drop) {
                if (len < sizeof line - 1)
                    line[len++] = c;
                else
                    drop = 1;   /* overlong line: wait for its newline */
            }
        }
    }
    if (!drop && len) {
        char k[32], v[96];

        line[len] = 0;
        if (pf_parse_line(line, (int)len, k, sizeof k, v, sizeof v))
            (void)setenv(k, v, 0);
    }
    close(fd);
}

static unsigned long mw_now(void)
{
    struct maux_tickinfo t;

    return maux_tick(&t) == 0 ? t.ticks : 0;
}

/* Exec the real shell in place.  argv is rebuilt (never trusted as
 * the kernel left it: the login spawn's argv[0] names /bin/msh, and
 * the real msh reloads its LC overlay from argv[0] after fork, so it
 * must name /bin/msh.real).  environ is passed only when present. */
static int mw_passthrough(int argc, char **argv)
{
    char *av[10];
    char *empty_env[1];
    int i;

    if (argc < 1 || argc > 9) {
        av[0] = MW_REAL_SHELL;
        av[1] = 0;
    } else {
        av[0] = MW_REAL_SHELL;
        for (i = 1; i < argc; ++i)
            av[i] = argv[i];
        av[argc] = 0;
    }
    empty_env[0] = 0;
    execve(MW_REAL_SHELL, av, environ ? environ : empty_env);
    return 127;
}

/* A2-1544: the local console consumes 0x03 as an INTR before a reader
 * ever sees it (the console keeps ^C a signal in every mode), so the
 * wrapper declares ITSELF the console's foreground job and forwards the
 * SIGINT it receives as a plain 0x03 on the PTY master: the pair's
 * discipline then signals the shell's real foreground job.  Without
 * this the console ^C swept an empty fg set and killed nothing. */
static volatile unsigned char mw_intr;
static void mw_on_int(int sig) { (void)sig; mw_intr = 1; }

/* A2-4135: remote scripts poke mshwrap with SIGUSR1 to reset the idle
 * clock cleanly instead of racing the blanker spawn. */
static volatile sig_atomic_t mw_keepalive;
static void mw_on_usr1(int sig) { (void)sig; mw_keepalive = 1; }

/* A2-4135: /tmp/crtblank.inhibit defers blanking while present.  An
 * empty/whitespace file is a manual inhibit; a PID file is probed with
 * kill(pid, 0) and stale (ESRCH) or malformed files are removed so a
 * crashed process or junk file cannot disable phosphor protection
 * forever.  Returns 1 to defer, 0 to proceed with blanking.  Only
 * called at timeout expiry, so normal idle keeps 0% CPU overhead. */
static int mw_blank_inhibited(void)
{
    char buf[32];
    int fd, n = 0, pid = 0, r;

    fd = open(CI_INHIBIT_PATH, O_RDONLY);
    if (fd < 0)
        return 0;
    while (n < (int)sizeof buf) {
        int w = (int)read(fd, buf + n, (unsigned)(sizeof buf - (unsigned)n));
        if (w <= 0)
            break;
        n += w;
    }
    close(fd);
    r = ci_parse_inhibit_pid(buf, (unsigned)n, &pid);
    if (r == 0)
        return 1;               /* manual inhibit */
    if (r < 0) {
        (void)unlink(CI_INHIBIT_PATH);
        return 0;               /* malformed: never wedge protection */
    }
    if (kill((pid_t)pid, 0) == 0 || errno == EPERM)
        return 1;
    if (errno == ESRCH) {
        (void)unlink(CI_INHIBIT_PATH);
        return 0;               /* stale PID: let the saver run */
    }
    return 1;                   /* unexpected probe error: stay safe */
}

/* A2-1616: LOGIN_REQUIRED=YES sends the bare console to login instead of
 * the unauthenticated msh$.  One exec, so the console fds pass through and
 * login writes the session's own utmp record and runs the user's shell. */
static int mw_exec_login(void)
{
    char *av[2];
    char *empty_env[1];

    av[0] = (char *)"/bin/login";
    av[1] = 0;
    empty_env[0] = 0;
    execve("/bin/login", av, environ ? environ : empty_env);
    return 127;
}

/* A2-1616: the console relay's utmp record, so who/w list the local console
 * (tty1-tty4) beside the SSC getty (ttya0) and inetd's telnet ptysN
 * sessions.  The pid is the real shell's, which lives as long as the
 * session; the record is removed when the relay ends. */
static const char *mw_utmp_path;
static char mw_utmp_line[UT_LINE];

static void mw_utmp_add(pid_t pid)
{
    struct utmp_ent e;
    const char *user;
    time_t now;
    pid_t s;

    s = getsid(getpid());
    tty_of_fd(0, mw_utmp_line);
    memset(&e, 0, sizeof e);
    e.type = UT_USER;
    e.pid = (unsigned char)pid;
    /* The getty field is the session key: getty leads its own, login's
     * record carries login's (its setsid), and a shell the wrapper relays
     * carries whatever session it was started in (0 = the wrapper's own
     * pid, the login.c/A2-896 convention).  mesg and write match by it. */
    e.getty = (unsigned char)(s > 0 ? s : getpid()); /* A2-3519: -1 is not 255 */
    strncpy(e.line, mw_utmp_line, UT_LINE - 1);
    user = mw_env("USER");
    strncpy(e.user, user && *user ? user : "root", UT_NAME - 1);
    now = time(0);
    e.login = now == (time_t)-1 ? 0 : (unsigned long)now;
    mw_utmp_path = ut_write(&e);
}

static void mw_utmp_del(void)
{
    if (mw_utmp_path)
        ut_update(mw_utmp_path, mw_utmp_line, 0);
}

static int mw_write_all(int fd, const char *buf, int n)
{
    int off = 0;

    while (off < n) {
        int w = (int)write(fd, buf + off, n - off);
        if (w <= 0)
            return -1;
        off += w;
    }
    return 0;
}

/* A2-1557: console input the PTY master would not take yet.  The master is
 * O_NONBLOCK so a busy shell (or a full input queue) cannot stall the relay:
 * while it was blocking, the wrapper stopped draining the 64-byte console
 * ring and TTY_PUSHKEY dropped the newest keys of every long scripted line
 * (a 130-byte line lost its tail).  Queue in order, flush as the shell
 * takes it. */
#define MW_PEND_MAX 1024
static int mw_pend_flush(int fd, unsigned char *b, unsigned *n)
{
    while (*n) {
        int w = (int)write(fd, b, *n);
        if (w < 0 && errno == EAGAIN)
            return 0;           /* full: retried next round */
        if (w <= 0)
            return -1;
        *n -= (unsigned)w;
        if (*n)
            memmove(b, b + w, *n);
    }
    return 0;
}

/* A2-1544/A2-1557: drain the console's raw ring into the PTY queue.  The
 * kernel's raw type-ahead ring is 64 bytes and TTY_PUSHKEY drops the newest
 * key when it fills, so the wrapper must empty it between console writes
 * (TTY_WR_BUSY stops the tick cooking, and a write's whole length is one
 * island).  fd 0 is O_NONBLOCK: an empty ring is EAGAIN, not a wait.
 * Returns -1 on a console read error or EOF. */
static int mw_drain_console(struct pr_state *pr, int master,
                            unsigned char *pend, unsigned *pend_len,
                            unsigned long *last_key, int *at_prompt)
{
    char buf[64];
    unsigned char mbuf[64];
    unsigned mn;
    int n;

    while (*pend_len < MW_PEND_MAX) {
        n = (int)read(0, buf, sizeof buf);
        if (n < 0 && errno == EAGAIN)
            break;
        if (n <= 0)
            return -1;
        /* Console keys -> PTY master discipline (a2xterm/getty/inetd
         * shared core): CR/LF fold to the $8D commit byte the kernel
         * line discipline needs, ^C/^D stay plain. */
        mn = pr_to_master(pr, (unsigned char *)buf, (unsigned)n, mbuf);
        if (mn) {
            if (*pend_len + mn > MW_PEND_MAX)
                mn = (unsigned)(MW_PEND_MAX - *pend_len);
            memcpy(pend + *pend_len, mbuf, mn);
            *pend_len += mn;
        }
        *last_key = mw_now();
        *at_prompt = 0;
    }
    return mw_pend_flush(master, pend, pend_len);
}

/* Run the saver in the foreground on the inherited console fds and
 * reap it; returns when the wake key was consumed. */
static void mw_run_blank(void)
{
    /* maux_spawn like every other guest launcher (see the shell spawn
     * below): NULL fdact gives the child copies of fds 0-2, here the
     * console, and not our PTY master. */
    char *av[5];
    char *empty_env[1];
    pid_t pid;
    int st = 0;

    av[0] = MW_BLANKER; av[1] = "-n"; av[2] = "-m"; av[3] = "-c"; av[4] = 0;
    empty_env[0] = 0;
    pid = maux_spawn(MW_BLANKER, av, (const unsigned char *)0,
                     environ ? environ : empty_env);
    if (pid < 0)
        return;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            break;
}

int main(int argc, char **argv)
{
    struct maux_ttygeo geo;
    struct termios orig, raw;
    const char *prompt;
    char tail[CI_TAIL_MAX];
    unsigned tail_len = 0;
    struct pr_state pr;
    unsigned long timeout_s, last_key;
    int master = -1, slave = -1, at_prompt = 0, have_tty = 0;
    unsigned char pend[MW_PEND_MAX];
    unsigned pend_len = 0;
    pid_t pid;

    (void)argc;
    mw_apply_profile();
    if (argc > 1)
        return mw_passthrough(argc, argv);

    /* Local console only: SYS_FDSTAT device bytes $80-$83 on both
     * stdin and stdout, and an 80-column geometry. */
    if (!ci_is_local_console(maux_fdstat(0)) ||
        !ci_is_local_console(maux_fdstat(1)))
        return mw_passthrough(argc, argv);

    /* A2-1616: an explicit login policy takes the bare console over before
     * the relay's CRT-blank setup (login prompts, then runs the shell). */
    if (rl_login_required())
        return mw_exec_login();

    if (maux_ttygeo(0, &geo) != 0 || geo.cols != 80)
        return mw_passthrough(argc, argv);

    timeout_s = mw_timeout();
    if (!timeout_s)
        return mw_passthrough(argc, argv);

    if (pty_open_any(&master, &slave, (int *)0) < 0)
        return mw_passthrough(argc, argv);

    {   /* A2-1544: the shell's fd 0 is this PTY slave, not the console, so a
         * tool that names its terminal (write/wall) cannot see tty1 from the
         * fd.  Publish the console the wrapper is on; ttyname.h prefers it
         * when fdstat says PTY. */
        int kind = maux_fdstat(0);
        if (kind >= 0x80 && kind < 0x84) {
            char nm[6] = "tty1";
            nm[3] = (char)('1' + (kind - 0x80));
            (void)setenv("MAUX_TTY", nm, 1);
        }
    }
    {
        /* maux_spawn, not fork+execve: the guest fork path never
         * execve's an LC binary (msh's guest children all spawn; its
         * fork children _exit(eval(...))), and a forked child hangs
         * loading msh's LC overlay.  Spawn with the PTY slave dup'd
         * onto 0/1/2, the a2xterm arrangement. */
        char *av[2];
        unsigned char acts[10];
        char *empty_env[1];
        av[0] = MW_REAL_SHELL;
        av[1] = 0;
        acts[0] = MAUX_FDACT_DUP; acts[1] = 0; acts[2] = (unsigned char)slave;
        acts[3] = MAUX_FDACT_DUP; acts[4] = 1; acts[5] = (unsigned char)slave;
        acts[6] = MAUX_FDACT_DUP; acts[7] = 2; acts[8] = (unsigned char)slave;
        acts[9] = MAUX_FDACT_END;
        empty_env[0] = 0;
        pid = maux_spawn(MW_REAL_SHELL, av, acts, environ ? environ : empty_env);
    }
    if (pid < 0) {
        close(master);
        close(slave);
        return mw_passthrough(argc, argv);
    }
    close(slave);
    mw_utmp_add(pid);

    prompt = mw_env("PS1");
    if (!prompt || !*prompt)
        prompt = "msh$ ";

    if (tcgetattr(0, &orig) == 0) {
        raw = orig;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        if (tcsetattr(0, TCSANOW, &raw) == 0)
            have_tty = 1;
    }
    (void)fcntl(0, F_SETFL, O_NONBLOCK);   /* drain the ring without waiting */
    (void)fcntl(master, F_SETFL, O_NONBLOCK);   /* pend instead of blocking */

    last_key = mw_now();
    memset(&pr, 0, sizeof pr);
    {
        unsigned char fg[4] = {1, 0, 0, 0};
        fg[1] = (unsigned char)getpid();
        (void)maux_syscall(17, fg);      /* console's fg job: this wrapper */
        signal(SIGINT, mw_on_int);
        signal(SIGUSR1, mw_on_usr1);
    }
    for (;;) {
        struct pollfd pfd[2];
        unsigned long now;
        unsigned long deadline = 0;
        int r;

        if (mw_keepalive) {              /* A2-4135: reset idle clock */
            mw_keepalive = 0;
            last_key = mw_now();
        }
        if (mw_intr) {                   /* console ^C: relay it to the pair */
            mw_intr = 0;
            if (pend_len < MW_PEND_MAX)
                pend[pend_len++] = 0x03;
            last_key = mw_now();
            at_prompt = 0;
        }
        now = mw_now();
        if (mw_pend_flush(master, pend, &pend_len) < 0)
            break;
        /* Reap-check without blocking; a dead shell ends the relay. */
        {
            int st;
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid || (w < 0 && errno == ECHILD))
                break;
        }

        if (at_prompt && now && last_key) {
            if (ci_expired(timeout_s, last_key, now)) {
                /* A2-4135: never cover a graphics display, and honor the
                 * inhibit file; both checks run only at timeout expiry. */
                if (ci_is_graphics_mode(*(volatile unsigned char *)0xC01Au) ||
                    mw_blank_inhibited()) {
                    last_key = mw_now();
                    continue;
                }
                /* Idle at a clean prompt: blank now.  The saver owns
                 * the console until the wake key; then redraw the
                 * prompt (the real msh is still blocked reading its
                 * PTY, unaware) and resume relaying. */
                mw_run_blank();
                (void)mw_write_all(1, prompt, (int)strlen(prompt));
                last_key = mw_now();
                at_prompt = 1;
                tail_len = 0;
                continue;
            }
            deadline = ci_deadline(timeout_s, last_key);
        }

        pfd[0].fd = 0; pfd[0].events = POLLIN; pfd[0].revents = 0;
        pfd[1].fd = master; pfd[1].events = POLLIN; pfd[1].revents = 0;
        {
            /* int16_t-safe chunked timeout (ci_poll_ms): never narrow
             * a wide unsigned computation into a 16-bit int here --
             * the production 300 s timeout wrapped negative and
             * poll() blocked forever (P1-MSHWRAP-16BIT-POLL-OVERFLOW).
             * A 0 return just re-loops and re-checks expiry. */
            int ms = (deadline && now)
                         ? ci_poll_ms(timeout_s, last_key, now) : -1;
            if (pend_len && (ms < 0 || ms > 20))
                ms = 20;            /* flush the queue next round */
            r = poll(pfd, 2, ms);
        }
        if (r < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (r == 0)
            continue;           /* deadline: loop rechecks expiry */

        if (mw_drain_console(&pr, master, pend, &pend_len,
                             &last_key, &at_prompt) < 0)
            goto console_eof;
        if (pfd[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            unsigned chunks = 0;
            int eof = 0;

            /* A2-1921: drain the shell's queued output in bounded bursts
             * (up to 8 x 256 bytes) instead of one 128-byte chunk per outer
             * pass, so a large read does not pause between chunks.  The
             * console is still drained every outer pass and the burst is
             * bounded, so type-ahead keys are never dropped; the tail
             * updates in bulk (ci_tail_feed). */
            while (!eof && chunks++ < 8) {
                char buf[256];
                int n = (int)read(master, buf, sizeof buf);

                if (n < 0) {
                    if (errno == EAGAIN)
                        break;      /* raced with the poll: drained */
                    eof = 1;
                    break;
                }
                if (n == 0) {       /* shell side EOF: it exited */
                    eof = 1;
                    break;
                }
                if (mw_write_all(1, buf, n) < 0) {
                    eof = 1;
                    break;
                }
                ci_tail_feed(tail, &tail_len, buf, (unsigned)n);
                at_prompt = ci_tail_is_prompt(tail, tail_len, prompt);
            }
            if (eof)
                break;
        }
    }

console_eof:
    mw_utmp_del();
    if (have_tty)
        (void)tcsetattr(0, TCSANOW, &orig);
    /* Release the console foreground row (count 0 clears it). */
    {
        static unsigned char clear[4];

        (void)maux_syscall(17, clear);
    }
    (void)kill(pid, SIGHUP);
    {
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
            ;
    }
    close(master);
    return 0;
}
