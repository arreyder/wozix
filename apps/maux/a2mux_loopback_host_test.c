/* a2mux_loopback_host_test.c -- A2-1575 HOST loopback for the real
 * a2mux server/client relay (a2mux.c built as a host TU with
 * A2MUX_HOST, so it uses a Unix socket rendezvous instead of the kernel
 * PTY pair; the relay, session-file, handshake and detach code is the
 * same one the guest links).
 *
 *   gcc -std=gnu99 -Wall -Wextra -Werror -DA2MUX_HOST -DA2MUX_NO_MAIN \
 *       -DA2MUX_SESS_DIR='"/tmp/a2mux-lb"' -I apps/maux \
 *       apps/maux/a2mux.c apps/maux/a2mux_loopback_host_test.c -o t
 *
 * Covers the Phase 2 acceptance list end to end in real processes:
 * session create + attach, window 0 I/O, ^A c second window, ^A 0/n
 * redraw, ^A d detach (client exits 0, server + session survive),
 * a2mux ls, reattach redraw, abrupt stdin EOF auto-detach, stale
 * session pruning, last-window-exit teardown (session file gone), and
 * no leaked children/fds. Deterministic: fixed session dir, generous
 * deadlines, no wall-clock assertions. */
#define _GNU_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include "a2mux_session.h"

int a2mux_main(int argc, char **argv);
void a2mux_host_set_socket(const char *path);

static void wr(int fd, const void *p, size_t n);

static int checks, fails;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  BAD %s\n", what);
    }
}

struct client {
    pid_t pid;
    int in;                     /* write keystrokes here */
    int out;                    /* read the terminal stream here */
};

static long now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* Read up to cap-1 bytes for at most ms, returning when the deadline
 * passes or the writer closes. Always NUL-terminates. */
static int drain_ms(int fd, char *buf, int cap, int ms)
{
    int total = 0;
    long deadline = now_ms() + ms;

    buf[0] = 0;
    while (total < cap - 1) {
        struct pollfd p;
        long left = deadline - now_ms();
        int r;

        if (left <= 0)
            break;
        p.fd = fd;
        p.events = POLLIN;
        p.revents = 0;
        r = poll(&p, 1, (int)left);
        if (r > 0) {
            int n = (int)read(fd, buf + total, cap - 1 - total);

            if (n <= 0)
                break;
            total += n;
            buf[total] = 0;
        }
    }
    buf[total] = 0;
    return total;
}

/* Persistent capture: appends to a growing buffer so a later check
 * still sees bytes an earlier check already drained. */
struct cap { char buf[16384]; int n; };

static void pump(int fd, struct cap *c, int ms)
{
    char tmp[4096];
    int n;

    if (c->n >= (int)sizeof(c->buf) - 1)
        return;
    n = drain_ms(fd, tmp, sizeof(tmp), ms);
    if (n > 0 && c->n + n < (int)sizeof(c->buf)) {
        memcpy(c->buf + c->n, tmp, (size_t)n);
        c->n += n;
        c->buf[c->n] = 0;
    }
}

static int has(const struct cap *c, const char *needle)
{
    return strstr(c->buf, needle) != 0;
}

static int wait_status(pid_t pid, int ms)
{
    long deadline = now_ms() + ms;
    int st;

    while (now_ms() < deadline) {
        if (waitpid(pid, &st, WNOHANG) == pid)
            return st;
        usleep(10000);
    }
    return -1;
}

static int file_exists(const char *name)
{
    char path[A2MUX_SESS_LINE_MAX];
    struct stat st;

    if (a2mux_sess_path(name, path, sizeof(path)) < 0)
        return 0;
    return stat(path, &st) == 0;
}

static int read_rec(const char *name, struct a2mux_sess *s)
{
    char path[A2MUX_SESS_LINE_MAX], line[A2MUX_SESS_LINE_MAX];
    int fd, n;

    if (a2mux_sess_path(name, path, sizeof(path)) < 0)
        return -1;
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

static void write_rec(const struct a2mux_sess *s)
{
    char path[A2MUX_SESS_LINE_MAX], line[A2MUX_SESS_LINE_MAX];
    int fd, n;

    if (a2mux_sess_path(s->name, path, sizeof(path)) < 0)
        return;
    n = a2mux_sess_encode(s, line, sizeof(line));
    if (n < 0)
        return;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    wr(fd, line, (size_t)n);
    close(fd);
}

/* The window command also prints the env the server handed it, so the
 * test can assert TERM/COLUMNS/LINES propagation (A2-1595). */
#define SERVER_CMD "echo READY-$$ TERM=$TERM COL=$COLUMNS LIN=$LINES; (for i in 1 2 3 4 5 6 7 8 9 10 11 12; do sleep 2; echo B-$$; done) & exec cat"

static pid_t spawn_server(const char *name, const char *cmd)
{
    pid_t p = fork();

    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);

        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            if (dn > 2)
                close(dn);
        }
        {
            char *argv[] = { "a2mux", "--server", (char *)name, "/bin/sh",
                             "-c", (char *)cmd, 0 };

            _exit(a2mux_main(6, argv));
        }
    }
    return p;
}

/* cols/rows set the client's COLUMNS/LINES (NULL leaves them unset), so
 * the test can drive the A2-1600 geometry handshake. */
static struct client spawn_client(const char *name, const char *cols,
                                  const char *rows)
{
    int inp[2], outp[2];
    struct client c;

    if (pipe(inp) < 0 || pipe(outp) < 0)
        _exit(2);
    c.pid = fork();
    if (c.pid == 0) {
        dup2(inp[0], 0);
        dup2(outp[1], 1);
        close(inp[0]);
        close(inp[1]);
        close(outp[0]);
        close(outp[1]);
        if (cols)
            setenv("COLUMNS", cols, 1);
        if (rows)
            setenv("LINES", rows, 1);
        {
            char *argv[] = { "a2mux", "-a", (char *)name, 0 };

            _exit(a2mux_main(3, argv));
        }
    }
    close(inp[0]);
    close(outp[1]);
    c.in = inp[1];
    c.out = outp[0];
    return c;
}

/* Run `a2mux ls` in a child, capture its stdout. */
static int run_ls(char *buf, int cap)
{
    int p[2];
    pid_t pid;
    int n = 0;

    buf[0] = 0;
    if (pipe(p) < 0)
        return 0;
    pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        close(p[0]);
        close(p[1]);
        {
            char *argv[] = { "a2mux", "ls", 0 };

            _exit(a2mux_main(2, argv));
        }
    }
    close(p[1]);
    n = (int)read(p[0], buf, cap - 1);
    if (n < 0)
        n = 0;
    buf[n] = 0;
    close(p[0]);
    (void)wait_status(pid, 2000);
    return n;
}

/* Run `a2mux <argv...>` in a child, capture stdout+stderr, return its exit
 * status (0 = success).  Used for -h and `kill NAME` (A2-1595). */
static int run_a2mux(char **av, char *buf, int cap)
{
    int p[2];
    pid_t pid;
    int n, st = 0, argc = 0;

    buf[0] = 0;
    if (pipe(p) < 0)
        return -1;
    pid = fork();
    if (pid == 0) {
        dup2(p[1], 1);
        dup2(p[1], 2);
        close(p[0]);
        close(p[1]);
        while (av[argc])
            argc++;
        _exit(a2mux_main(argc, av));
    }
    close(p[1]);
    n = (int)read(p[0], buf, cap - 1);
    if (n < 0)
        n = 0;
    buf[n] = 0;
    close(p[0]);
    if (waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void wr(int fd, const void *p, size_t n)
{
    ssize_t r = write(fd, p, n);

    (void)r;
}

static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0;

    if (!d)
        return -1;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.')
            n++;
    closedir(d);
    return n;
}

int main(void)
{
    pid_t srv;
    struct client c1, c2, c3, c4, c5;
    struct a2mux_sess s;
    char buf[512];
    int fd_base;

    signal(SIGPIPE, SIG_IGN);
    (void)mkdir(A2MUX_SESS_DIR, 0755);
    /* clean a previous run */
    {
        DIR *d = opendir(A2MUX_SESS_DIR);
        struct dirent *e;

        if (d) {
            while ((e = readdir(d))) {
                char path[A2MUX_SESS_LINE_MAX];

                if (e->d_name[0] == '.')
                    continue;
                if (a2mux_sess_path(e->d_name, path, sizeof(path)) == 0)
                    (void)unlink(path);
            }
            closedir(d);
        }
    }
    a2mux_host_set_socket(A2MUX_SESS_DIR "/.ctl.sock");
    fd_base = count_fds();

    /* ---- A2-1595: -h/--help exits 0 with the Phase-3 subcommands ---- */
    { char *av[] = { "a2mux", "-h", 0 };
      int rc = run_a2mux(av, buf, sizeof(buf));
      check(rc == 0, "a2mux -h exits 0");
      check(strstr(buf, "kill") && strstr(buf, "attach"),
            "a2mux -h lists kill + attach");
    }
    { char *av[] = { "a2mux", "--help", 0 };
      int rc = run_a2mux(av, buf, sizeof(buf));
      check(rc == 0, "a2mux --help exits 0");
      check(strstr(buf, "kill") && strstr(buf, "attach"),
            "a2mux --help lists kill + attach");
    }

    srv = spawn_server("s1", SERVER_CMD);
    usleep(150000);                     /* let the server reach accept() */

    /* ---- create + attach ---- */
    c1 = spawn_client("s1", "132", "40");
    { struct cap cap = {{0}, 0};
      pump(c1.out, &cap, 4000);
      check(has(&cap, "READY-"), "attach: window banner redrawn");
      check(has(&cap, "[a2mux s1"), "attach: status line");
      check(has(&cap, "TERM=vt100"), "child env: TERM=vt100");
      check(has(&cap, "COL=132"), "child env: dynamic COLUMNS=132");
      check(has(&cap, "LIN=40"), "child env: dynamic LINES=40");

      /* ---- window 0 I/O ---- */
      wr(c1.in, "hello\n", 6);
      pump(c1.out, &cap, 2500);
      check(has(&cap, "hello"), "window 0 I/O echoes");

      /* ---- second window + switches ---- */
      wr(c1.in, "\x01" "c", 2);
      pump(c1.out, &cap, 4000);
      check(has(&cap, "READY-"), "window 1 created");
      wr(c1.in, "\x01" "0", 2);
      pump(c1.out, &cap, 2500);
      check(has(&cap, "hello"), "switch to window 0 redraws tail");
      wr(c1.in, "\x01" "n", 2);
      pump(c1.out, &cap, 2000);
      check(has(&cap, "[a2mux s1"), "switch to window 1");

      /* ---- A2-1600: ^A , rename + ^A w window list ---- */
      wr(c1.in, "\x01" ",", 2);
      wr(c1.in, "w1\r", 3);
      pump(c1.out, &cap, 2000);
      wr(c1.in, "\x01" "w", 2);
      pump(c1.out, &cap, 2000);
      check(has(&cap, "w1"), "^A , renames the window; ^A w lists it");

      /* ---- A2-1604: ^A ? help overlay dismisses + redraws ---- */
      wr(c1.in, "\x01" "?", 2);
      pump(c1.out, &cap, 2000);
      check(has(&cap, "a2mux keys"), "^A ? shows the help overlay");
      wr(c1.in, "x", 1);               /* any key dismisses */
      pump(c1.out, &cap, 2000);
      check(has(&cap, "\x1b[2J"), "overlay dismiss clears the screen");
      check(has(&cap, "[a2mux s1"),
            "overlay dismiss redraws the status line");

      /* ---- A2-1611: ^A a literal 0x01 ---- */
      wr(c1.in, "\x01" "a", 2);
      wr(c1.in, "x\r", 2);
      pump(c1.out, &cap, 2000);
      check(memchr(cap.buf, 0x01, (size_t)cap.n) != 0,
            "^A a forwards a literal 0x01 to the window");

      /* ---- A2-1611: ^A ^A last-window toggle ---- */
      wr(c1.in, "\x01" "\x01", 2);
      pump(c1.out, &cap, 2000);
      check(has(&cap, "*0:"), "^A ^A toggles to the last window");

      /* ---- A2-1611: background activity marker ---- */
      pump(c1.out, &cap, 5000);
      { struct cap c2 = {{0}, 0};
        wr(c1.in, "\x01" "w", 2);
        pump(c1.out, &c2, 2000);
        check(has(&c2, "1:w1*"), "background output sets the activity marker");
      }

      /* ---- A2-1611: ^A " picker cancel + select ---- */
      wr(c1.in, "\x01" "\"", 2);
      pump(c1.out, &cap, 1500);
      check(has(&cap, "a2mux pick"), "^A \" opens the picker");
      wr(c1.in, "q", 1);
      pump(c1.out, &cap, 1500);
      check(has(&cap, "[a2mux s1"), "picker q cancels and redraws");
      wr(c1.in, "\x01" "\"", 2);
      wr(c1.in, "j", 1);
      wr(c1.in, "\r", 1);
      pump(c1.out, &cap, 2000);
      check(has(&cap, "*1:"), "picker j + Enter selects window 1");

      /* ---- detach (^A d) ---- */
      wr(c1.in, "\x01" "d", 2);
      pump(c1.out, &cap, 2500);
      check(has(&cap, "detached"), "detach message");
    }
    check(wait_status(c1.pid, 5000) >= 0, "client exits after detach");
    close(c1.in);
    close(c1.out);
    usleep(300000);
    check(read_rec("s1", &s) == 0 && s.nwin == 2 && !s.attached,
          "record: 2 windows, detached");

    /* ---- ls ---- */
    check(run_ls(buf, sizeof(buf)) > 0 && strstr(buf, "s1") &&
          strstr(buf, "detached"), "ls lists the detached session");
    check(strstr(buf, "132x40") != 0, "ls summary carries the 132x40 geometry");

    /* ---- reattach + redraw ---- */
    c2 = spawn_client("s1", "132", "40");
    { struct cap cap = {{0}, 0};
      pump(c2.out, &cap, 4000);
      check(has(&cap, "READY-"), "reattach redraws the tail");
      check(has(&cap, "[a2mux s1"), "reattach status line");
    }

    /* ---- abrupt stdin EOF auto-detach ---- */
    close(c2.in);
    check(wait_status(c2.pid, 5000) >= 0, "client exits on stdin EOF");
    close(c2.out);
    usleep(300000);
    check(read_rec("s1", &s) == 0 && !s.attached, "abrupt EOF auto-detaches");

    /* ---- stale session pruning ---- */
    {
        struct a2mux_sess dead;

        memset(&dead, 0, sizeof(dead));
        strcpy(dead.name, "dead1");
        dead.pid = 999999;
        dead.pair = 3;
        dead.nwin = 1;
        dead.attached = 0;
        write_rec(&dead);
        check(file_exists("dead1"), "stale record written");
        (void)run_ls(buf, sizeof(buf));
        check(!file_exists("dead1"), "ls prunes the dead session file");
    }

    /* ---- A2-1608 teardown: ^A k kill window (cancel then confirm) ---- */
    c3 = spawn_client("s1", "132", "40");
    { struct cap cap = {{0}, 0};
      pump(c3.out, &cap, 4000);
      check(has(&cap, "READY-"), "reattach for teardown");
      wr(c3.in, "\x01" "k", 2);
      pump(c3.out, &cap, 1500);
      check(has(&cap, "Kill window"), "^A k prompts for confirmation");
      wr(c3.in, "n", 1);                /* cancel */
      pump(c3.out, &cap, 1500);
      { struct cap c2 = {{0}, 0};
        wr(c3.in, "\x01" "w", 2);
        pump(c3.out, &c2, 2000);
        check(has(&c2, "windows:") && has(&c2, "1:"),
              "^A k n cancels (window 1 stays)");
      }
      wr(c3.in, "\x01" "k", 2);
      wr(c3.in, "y", 1);                /* confirm kill of window 1 */
      pump(c3.out, &cap, 2000);
      { struct cap c2 = {{0}, 0};
        wr(c3.in, "\x01" "w", 2);
        pump(c3.out, &c2, 2000);
        check(has(&c2, "windows:") && !has(&c2, "1:"),
              "^A k y kills the active window");
      }
    }
    wr(c3.in, "\x04", 1);              /* ^D ends the remaining window 0 */
    check(wait_status(srv, 6000) >= 0, "server tears down on last window exit");
    check(!file_exists("s1"), "session file removed at teardown");
    (void)wait_status(c3.pid, 4000);
    close(c3.in);
    close(c3.out);

    /* ---- A2-1608: named session + duplicate rejection ---- */
    srv = spawn_server("mybox", SERVER_CMD);
    usleep(150000);
    c5 = spawn_client("mybox", 0, 0);
    { struct cap cap = {{0}, 0};
      pump(c5.out, &cap, 4000);
      check(has(&cap, "READY-"), "named session mybox attached");
    }
    (void)run_ls(buf, sizeof(buf));
    check(strstr(buf, "mybox") != 0, "ls lists the named session mybox");
    { char *av[] = { "a2mux", "-s", "mybox", 0 };
      int rc = run_a2mux(av, buf, sizeof(buf));
      check(rc != 0 && strstr(buf, "already exists"),
            "duplicate live name is rejected cleanly");
    }
    { char *av[] = { "a2mux", "kill", "mybox", 0 };
      (void)run_a2mux(av, buf, sizeof(buf)); }
    check(wait_status(srv, 6000) >= 0, "named session server exits on kill");
    usleep(300000);
    check(read_rec("mybox", &s) < 0, "named session record removed on kill");
    close(c5.in);
    close(c5.out);
    (void)wait_status(c5.pid, 4000);

    /* ---- A2-1595: a2mux kill NAME ---- */
    srv = spawn_server("s2", SERVER_CMD);
    usleep(150000);
    c4 = spawn_client("s2", "10", "200");
    { struct cap cap = {{0}, 0};
      pump(c4.out, &cap, 4000);
      check(has(&cap, "READY-"), "kill phase: s2 attached");
      check(has(&cap, "COL=80"), "out-of-range COLUMNS=10 falls back to 80");
      check(has(&cap, "LIN=24"), "out-of-range LINES=200 falls back to 24");
    }
    { char *av[] = { "a2mux", "kill", "s2", 0 };
      int rc = run_a2mux(av, buf, sizeof(buf));
      check(rc == 0, "a2mux kill s2 exits 0");
      check(strstr(buf, "killed") != 0, "a2mux kill reports success");
    }
    check(wait_status(srv, 6000) >= 0, "kill: the session server exits on SIGTERM");
    usleep(300000);
    check(read_rec("s2", &s) < 0, "kill: the rendezvous record is removed");
    close(c4.in);
    close(c4.out);
    (void)wait_status(c4.pid, 4000);    /* the killed server EOFs the client */

    /* ---- A2-1608: attach with no live sessions reports cleanly ---- */
    { char *av[] = { "a2mux", "attach", 0 };
      int rc = run_a2mux(av, buf, sizeof(buf));
      check(rc != 0 && strstr(buf, "no sessions"),
            "attach with no live sessions reports cleanly");
    }

    /* ---- no leaked children / fds ---- */
    {
        int st, r = waitpid(-1, &st, WNOHANG);

        check(r == -1 || r == 0, "no leaked child processes");
    }
    {
        int n = count_fds();

        check(n >= 0 && n <= fd_base + 1, "no leaked file descriptors");
    }

    (void)kill(srv, SIGKILL);        /* never leak the server on a failure */
    (void)wait_status(srv, 2000);

    printf("a2mux_loopback_host_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
