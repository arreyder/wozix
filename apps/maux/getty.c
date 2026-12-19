/* getty -- a login shell on the serial line (A2-876).
 *
 *   getty [-1] [-F] [-l] [-h] [-s slot] [BAUD [FRAMING]]      default 9600 8n1
 *
 *   -1  one session, then exit (the default waits for the next one)
 *   -F  take the line even if netd or pppnetd is receiving on it
 *   -l  run /bin/login, which asks who you are, instead of going straight to
 *       a root msh (A2-893). login cannot hide the password from a terminal
 *       that echoes locally, and the line is not a terminal to it
 *   -h  the session also ends when the line drops carrier (DCD, status bit 5
 *       of the 6551), as a modem hangs up; not every cable carries it
 *   -P  run the session shell/login on a kernel PTY slave (A2-1383)
 *       instead of pipes: isatty()==1 with kernel canonical/raw
 *       discipline and ^C/^D, relayed serial <-> /dev/ptymN. The
 *       default pipe path (and its session ^C sweep) is unchanged
 *
 * Programs the Super Serial Card, waits for Return, then runs `msh -i` and
 * relays between it and /dev/ttya0. msh is given pipes, not the port:
 * maux programs write high-bit text with CR newlines, which a terminal
 * would show as noise, and a serial descriptor cannot be a console, so msh
 * would not be interactive on it. The session is recorded in utmp for who
 * and w. ^D at an empty prompt, or `exit`, ends the session.
 *
 * Sessions (A2-896): getty starts a session of its own (setsid), so every
 * process the shell makes, orphans included, is its to find. ^C from the line
 * is SIGINT to the session's jobs -- every member but getty and the shells that
 * read the line (msh, or login and the user's shell): the shell stays and
 * prompts again, a job dies, and so does a background job (there is no job
 * table to ask). When the session ends -- the shell exits, ^D, a signal to
 * getty, -h and the carrier gone -- whatever is left in it gets SIGHUP, then
 * SIGKILL, so a dropped line leaves no process and no bank behind. It also
 * ends when the shell is gone but a background job still holds its output.
 *
 * Limits: no ^Z from the line, an interrupted line is not cleared in the
 * shell, and a program reading stdin cannot be given end-of-file. */

#include "cli_help.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <kstat.h>
#include <maux.h>
#include <tinyfmt.h>

#include "getty_core.h"
#include "pty.h"
#include "pty_relay_core.h"
#include "rc_login.h"         /* LOGIN_REQUIRED (A2-1616) */
#include "session.h"
#include "ssc_core.h"
#include "ssc_slot.h"
#include "utmp.h"

#ifndef TTY_PATH                       /* host tests use a pseudo-terminal */
#define TTY_PATH "/dev/ttya0"
#endif
#define TTY_NAME "ttya0"
#ifndef SESS_SPINE_EXTRA                /* the host tests put a wrapper above msh */
#define SESS_SPINE_EXTRA 0
#endif

static volatile unsigned char stop;
static unsigned char use_login;         /* -l */
static unsigned char use_pty;           /* -P (A2-1383) */
static unsigned char watch_carrier;     /* -h */
static unsigned char wrap_spine;        /* /bin/msh is the wrapper (A2-1557) */
static sess_id_t sid;                   /* the session getty leads, 0 for none */
static sess_id_t top;                   /* what getty started in it: msh or login */
static volatile unsigned char *sscreg;  /* the card's registers */
static struct gt_state gt;

#define SSC_STATUS_DCD 0x20             /* 6551 status bit 5: no carrier */

static void on_stop(int sig)
{
    (void)sig;
    stop = 1;
}

static void usage(void)
{
    tf_puts(2, "usage: getty [-1] [-F] [-l] [-h] [-P] [-s slot] [BAUD [FRAMING]]\n");
}

static int write_all(int fd, const unsigned char *p, unsigned n)
{
    while (n) {
        int w = (int)write(fd, p, n);

        if (w <= 0)
            return -1;
        p += w;
        n -= (unsigned)w;
    }
    return 0;
}

/* The serial descriptor is raw: CR LF are ours to send. */
static int say_line(int tty, const char *s)
{
    return write_all(tty, (const unsigned char *)s, (unsigned)strlen(s));
}

/* Block until the terminal sends Return. -1 if stopped or the read fails. */
static int wait_return(int tty)
{
    unsigned char c;

    while (!stop) {
        int n = (int)read(tty, &c, 1);

        if (n == 1) {
            c &= 0x7F;
            if (c == '\r' || c == '\n') {
                gt.in_cr = (c == '\r');     /* swallow a following LF */
                return 0;
            }
        } else if (n < 0 && errno == EINTR) {
            maux_sigdispatch();
        } else {
            return -1;
        }
    }
    return -1;
}

static int start_shell(int in, int out)
{
    static const char *const shells[2] = {
        "/bin/msh", "/mnt/MINIX/bin/msh"
    };
    static char flag[] = "-i";
    static char lflag[] = "-l";
    static char rflag[] = "-r";
    static char login[] = "/bin/login";
    struct stat st;
    char *argv[5];
    unsigned char act[10];
    int i, pid = -1;

    /* The wrapper ships beside the real shell; its presence is the layout
     * marker (a tree without it is an old card where /bin/msh IS the shell). */
    wrap_spine = stat("/bin/msh.real", &st) == 0;
    act[0] = MAUX_FDACT_DUP; act[1] = 0; act[2] = (unsigned char)in;
    act[3] = MAUX_FDACT_DUP; act[4] = 1; act[5] = (unsigned char)out;
    act[6] = MAUX_FDACT_DUP; act[7] = 2; act[8] = (unsigned char)out;
    act[9] = MAUX_FDACT_END;
    /* A2-1616: LOGIN_REQUIRED=YES shares getty -l's path, so the serial
     * line asks for the password whenever the policy says so.  -r gives
     * the shell the A2-1293 pipe -i on the plain (pipe) path; on a PTY
     * slave it is a no-op. */
    if (use_login || rl_login_required()) {
        argv[0] = login;
        argv[1] = rflag;
        argv[2] = lflag;
        argv[3] = (char *)TTY_NAME;
        argv[4] = 0;
        return maux_spawn(login, argv, act, maux_environ);
    }
    for (i = 0; i < 2 && pid < 0; i++) {
        argv[0] = (char *)shells[i];    /* full path: msh reloads from it */
        /* On a PTY slave stdin is a tty: "-i" would stop msh staging
         * raw mode and registering fg jobs (A2-1383). */
        argv[1] = use_pty ? 0 : flag;
        argv[2] = 0;
        pid = maux_spawn(shells[i], argv, act, maux_environ);
    }
    return pid;
}

/* The line's ^C (0x03) taken out of the keys: each one is SIGINT to the
 * session. The count of what is left is returned. */
static int take_interrupts(unsigned char *key, int n)
{
    int i, k = 0;
    /* A2-1557: since A2-1516 /bin/msh is the console wrapper and the real
     * shell is /bin/msh.real, spawned one generation below it.  The wrapper
     * reads the line too, so it is part of the spine and the ^C must leave
     * the real shell alone (a ^C killed it, the wrapper saw its child go and
     * exited, and the whole session collapsed). */
    int spine = (use_login ? 1 : 0) + SESS_SPINE_EXTRA + wrap_spine;

    for (i = 0; i < n; i++) {
        if (key[i] == 0x03 && sid)
            sess_interrupt(sid, (sess_id_t)getpid(), top, spine);
        else
            key[k++] = key[i];
    }
    return k;
}

/* Relay until the shell's output closes, the shell is gone, the carrier
 * drops (-h) or we are told to stop. A second a poll is a look at the shell
 * (a background job can hold the pipe open after it has gone) and at DCD. */
static void relay(int tty, int to_shell, int from_shell, int pid, int *status,
                  int *reaped)
{
    static unsigned char in[64], out[128], key[32];
    unsigned char both = (unsigned char)(MAUX_POLL_FD(tty) |
                                         MAUX_POLL_FD(from_shell));
    struct maux_tickinfo ti;

    while (!stop) {
        unsigned long deadline = maux_tick(&ti) ? 0 : ti.ticks + 60;
        int ready = maux_poll(both, deadline);
        int n;

        if (ready < 0) {
            if (errno != EINTR)
                return;
            continue;               /* poll has run the handler */
        }
        if (!ready) {
            if (waitpid(pid, status, WNOHANG) == pid) {
                *reaped = 1;
                return;
            }
            if (watch_carrier && sscreg && (sscreg[1] & SSC_STATUS_DCD))
                return;
            continue;
        }
        if (ready & MAUX_POLL_FD(from_shell)) {
            n = (int)read(from_shell, in, sizeof in);
            if (n <= 0)
                return;             /* the shell and its children are gone */
            if (write_all(tty, out, gt_to_line(&gt, in, (unsigned)n, out)))
                return;
        }
        if (ready & MAUX_POLL_FD(tty)) {
            n = (int)read(tty, key, sizeof key);
            if (n > 0) {
                n = take_interrupts(key, n);
                n = (int)gt_from_line(&gt, key, (unsigned)n, key);
                if (n)
                    write_all(to_shell, key, (unsigned)n);
            }
        }
    }
}

/* A2-1383 PTY relay: serial <-> PTY master. Kernel discipline does
 * ^C (plain 03 via pr_to_master -> SIGINT to the fg job), ^D and
 * erase; slave output is maux text, folded to CR LF for the line by
 * gt_to_line exactly as the pipe path folds it. Session hangup,
 * carrier watch and the waitpid look-in mirror relay(). */
static void relay_pty(int tty, int master, int pid, int *status, int *reaped)
{
    static unsigned char in[64], out[128], key[32], mout[32];
    static struct pr_state pr;
    unsigned char both = (unsigned char)(MAUX_POLL_FD(tty) |
                                         MAUX_POLL_FD(master));
    struct maux_tickinfo ti;

    while (!stop) {
        unsigned long deadline = maux_tick(&ti) ? 0 : ti.ticks + 60;
        int ready = maux_poll(both, deadline);
        int n;

        if (ready < 0) {
            if (errno != EINTR)
                return;
            continue;
        }
        if (!ready) {
            if (waitpid(pid, status, WNOHANG) == pid) {
                *reaped = 1;
                return;
            }
            if (watch_carrier && sscreg && (sscreg[1] & SSC_STATUS_DCD))
                return;
            continue;
        }
        if (ready & MAUX_POLL_FD(master)) {
            n = (int)read(master, in, sizeof in);
            if (n <= 0)
                return;             /* the slave side is gone */
            if (write_all(tty, out, gt_to_line(&gt, in, (unsigned)n, out)))
                return;
        }
        if (ready & MAUX_POLL_FD(tty)) {
            n = (int)read(tty, key, sizeof key);
            if (n > 0) {
                unsigned m = pr_to_master(&pr, key, (unsigned)n, mout);

                if (m)
                    write_all(master, mout, m);
            }
        }
    }
}

static void session_pty(int tty)
{
    int master = -1, slave = -1, idx = -1, pid, status = 0, reaped = 0;
    struct utmp_ent e;
    const char *user, *path;
    time_t now;

    if (pty_open_any(&master, &slave, &idx) < 0) {
        say_line(tty, "getty: no free PTY pair\r\n");
        return;
    }
    pid = start_shell(slave, slave);
    top = (sess_id_t)pid;
    close(slave);                       /* the shell has its own copies */
    if (pid < 0) {
        say_line(tty, "getty: cannot run msh\r\n");
        close(master);
        return;
    }
    memset(&e, 0, sizeof e);
    e.type = UT_USER;
    e.pid = (unsigned char)pid;
    e.getty = (unsigned char)getpid();
    strncpy(e.line, TTY_NAME, UT_LINE - 1);
    user = getenv("USER");
    strncpy(e.user, user && *user ? user : "root", UT_NAME - 1);
    now = time(0);
    e.login = now == (time_t)-1 ? 0 : (unsigned long)now;
    path = ut_write(&e);
    if (!path)
        tf_puts(2, "getty: cannot write utmp\n");
    relay_pty(tty, master, pid, &status, &reaped);
    close(master);                      /* end of input ends the shell */
    if (sid)
        sess_hangup(sid, (sess_id_t)getpid());
    else if (stop)
        kill(pid, SIGHUP);
    while (!reaped && waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    if (path)
        ut_update(path, TTY_NAME, 0);
}

static void session(int tty)
{
    if (use_pty) {
        session_pty(tty);
        return;
    }
    int in[2], out[2], pid, status = 0, reaped = 0;
    struct utmp_ent e;
    const char *user, *path;
    time_t now;

    if (maux_pipe(in)) {
        say_line(tty, "getty: no pipe\r\n");
        return;
    }
    if (maux_pipe(out)) {
        close(in[0]);
        close(in[1]);
        say_line(tty, "getty: no pipe\r\n");
        return;
    }
    pid = start_shell(in[0], out[1]);
    top = (sess_id_t)pid;
    close(in[0]);                       /* the shell has its own copies */
    close(out[1]);
    if (pid < 0) {
        say_line(tty, "getty: cannot run msh\r\n");
        close(in[1]);
        close(out[0]);
        return;
    }

    memset(&e, 0, sizeof e);
    e.type = UT_USER;
    e.pid = (unsigned char)pid;
    e.getty = (unsigned char)getpid();
    strncpy(e.line, TTY_NAME, UT_LINE - 1);
    user = getenv("USER");
    strncpy(e.user, user && *user ? user : "root", UT_NAME - 1);
    now = time(0);
    e.login = now == (time_t)-1 ? 0 : (unsigned long)now;
    path = ut_write(&e);
    if (!path)
        tf_puts(2, "getty: cannot write utmp\n");

    relay(tty, in[1], out[0], pid, &status, &reaped);

    close(in[1]);                       /* end of input ends the shell */
    close(out[0]);
    if (sid)                            /* the shell, and what it left running */
        sess_hangup(sid, (sess_id_t)getpid());
    else if (stop)
        kill(pid, SIGHUP);
    while (!reaped && waitpid(pid, &status, 0) < 0 && errno == EINTR)
        maux_sigdispatch();
    if (path)
        ut_update(path, TTY_NAME, 0);
}

int main(int argc, char **argv)
{
    if (cli_help(argc, argv, CLI_H_RESERVED_H)) {
        usage();
        return 0;
    }
    struct ssc_line line;
    volatile unsigned char *reg;
    int i, slot = 0, once = 0, force = 0, code, tty, made;
    char banner[48];

    line.baud = 9600;
    line.bits = 8;
    line.parity = 'n';
    line.stop = 1;
    for (i = 1; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-1")) {
            once = 1;
        } else if (!strcmp(argv[i], "-F")) {
            force = 1;
        } else if (!strcmp(argv[i], "-l")) {
            use_login = 1;
        } else if (!strcmp(argv[i], "-h")) {
            watch_carrier = 1;
        } else if (!strcmp(argv[i], "-P")) {
            use_pty = 1;
        } else if (!strcmp(argv[i], "-s") && i + 1 < argc &&
                   argv[i + 1][0] >= '1' && argv[i + 1][0] <= '7' &&
                   !argv[i + 1][1]) {
            slot = argv[++i][0] - '0';
        } else {
            usage();
            return 2;
        }
    }
    code = ssc_baud_code("9600");
    if (i < argc && (code = ssc_baud_code(argv[i++])) < 0) {
        usage();
        return 2;
    }
    if (i < argc && ssc_framing(argv[i++], &line)) {
        usage();
        return 2;
    }
    if (i < argc || line.bits < 7) {    /* a shell needs 7 data bits */
        usage();
        return 2;
    }

    slot = slot ? (ssc_present(slot) ? slot : 0) : ssc_find();
    if (!slot) {
        tf_puts(2, "getty: no Super Serial Card\n");
        return 1;
    }
    reg = ssc_registers(slot);
    sscreg = reg;
    /* A2-1252: ownership is a live netd/pppnetd process, not the
     * 6551 RX-IRQ bit (the kernel ttyS0 driver enables RX IRQ on a
     * free line too). Refuse only when a daemon actually holds it. */
    {
        int holder = ssc_net_holder();
        if (!force && holder && holder != (int)getpid()) {
            tf_puts(2, "getty: netd or pppnetd holds the line (-F takes it)\n");
            return 1;
        }
    }
    /* Program the line in the kernel's interrupt mode (RX IRQ on),
     * never polled: kernel RX keeps working underneath (A2-1252). */
    ssc_write(slot, ssc_control(&line, (unsigned char)code),
              ssc_command(&line, SSC_CMD_IRQ_ON));

    tty = open(TTY_PATH, O_RDWR);
    if (tty < 0) {
        tf_puts(2, "getty: cannot open " TTY_PATH "\n");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);           /* keys typed as the shell exits */
    signal(SIGTERM, on_stop);
    signal(SIGHUP, on_stop);
    signal(SIGINT, on_stop);
    made = setsid();                    /* a session of getty's own (A2-896) */
    sid = made > 0 ? (sess_id_t)made : 0;

    strcpy(banner, "\r\nWozix " TTY_NAME " -- press Return\r\n");
    while (!stop) {
        say_line(tty, banner);
        if (wait_return(tty))
            break;
        session(tty);
        if (once)
            break;
    }
    close(tty);
    return 0;
}
