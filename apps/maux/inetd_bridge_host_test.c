/* inetd_bridge_host_test.c -- A2-1293 HOST simulation of the inetd telnet
 * bridge.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux/test-double/inetd \
 *       apps/maux/inetd_bridge_host_test.c -o inetd_bridge_host_test
 *   inetd_bridge_host_test --expect broken|streaming [--conf PATH]
 *
 * The REAL apps/maux/inetd.c is compiled in (its main renamed) and its
 * static serve() is driven directly over a host socketpair standing in for
 * the accepted W5100 connection. The child is a stand-in for /bin/msh that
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
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int shim_sock = -1;                 /* the accepted connection, guest fd 4 */

/* The real bridge (serve() is static; main is renamed out of the way).
 * INETD_HOST_TEST keeps the pipe bridge: /dev/pty* is guest-only;
 * the PTY relay core is covered by pty_relay_host_test instead. */
#define INETD_HOST_TEST 1
#define main inetd_program_main
#include "inetd.c"
#undef main

/* ------------------------------------------------------------------ */
/* POSIX doubles for the maux SDK surface inetd.c names               */
/* ------------------------------------------------------------------ */

char **maux_environ = 0;

clock_t clock(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0)
        return (clock_t)0;
    return (clock_t)(ts.tv_sec * 60 + ts.tv_nsec / 16666667L);
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    struct pollfd p[8];
    int n = 0, i, r;
    int timeout = -1;
    unsigned char ready = 0;

    if (deadline) {
        long long left = (long long)(deadline - (unsigned long)clock());
        timeout = left <= 0 ? 0 : (int)(left * 1000 / 60);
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

static void child_eval(const char *line)
{
    marker();
    if (strcmp(line, "exit") == 0)
        _exit(0);
    if (strncmp(line, "echo ", 5) == 0) {
        cwrite(1, line + 5, (int)strlen(line + 5));
        cwrite(1, "\n", 1);
    } else if (line[0]) {
        cwrite(2, "msh: not found\n", 15);
    }
}

static void child_main(char *const argv[])
{
    int i, opt_i = 0;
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
        _exit(0);
    }
    for (;;) {
        char line[256];
        cwrite(1, "msh$ ", 5);
        if (cread_line(line, (int)sizeof line) < 0)
            _exit(0);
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

void net_prefer_ksock(int enabled) { (void)enabled; }
int net_listen(unsigned port, unsigned *actual) { (void)port; (void)actual; errno = ENODEV; return -1; }
int net_listen_poll(unsigned id) { (void)id; return 0; }
int net_listen_close(unsigned id) { (void)id; return 0; }
int net_accept(unsigned listener) { (void)listener; errno = EAGAIN; return -1; }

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

int net_write(const void *buf, unsigned n)
{
    ssize_t r = write(shim_sock, buf, n);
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
        if (find_bytes(rx, n, "HELLO") && find_bytes(rx, n, "msh$ "))
            break;
        end -= 50;
        if (end <= 0)
            break;
    }
    rx[n] = 0;
    return n;
}

static void check_untext(void)
{
    static const unsigned char hi[] = { 0xC8, 0xC5, 0xCC, 0xCC, 0xCF, 0x8D };
    static const unsigned char crlf[] = { 0x8D, 0x8A };
    static const unsigned char nul[] = { 0x00, 0xC1 };
    unsigned char out[16];
    int cr = 0;
    unsigned n;

    n = untext(hi, sizeof hi, out, &cr);
    check(n == 6 && memcmp(out, "HELLO\n", 6) == 0,
          "untext: high-bit text + CR -> ASCII LF");
    cr = 0;
    n = untext(crlf, sizeof crlf, out, &cr);
    check(n == 1 && out[0] == '\n', "untext: CR LF pair -> one LF");
    cr = 0;
    n = untext(nul, sizeof nul, out, &cr);
    check(n == 1 && out[0] == 'A', "untext: NUL dropped");
}

static void hexdump(const unsigned char *p, int n)
{
    int i;
    printf("RX_HEX=");
    for (i = 0; i < n; ++i)
        printf("%02x", p[i]);
    printf("\n");
}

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

    check_untext();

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

    if (marker_path)
        unlink(marker_path);

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) {
        perror("socketpair");
        return 2;
    }

    bridge = fork();
    if (bridge == 0) {
        /* Guest fd table shape: 0-2 stdio, the accepted connection at fd 4. */
        if (dup2(sv[1], 4) < 0)
            _exit(2);
        if (sv[1] != 4)
            close(sv[1]);
        close(sv[0]);
        for (i = 5; i < 64; ++i)
            close(i);
        shim_sock = 4;
        serve(0x104, &cfg.svc[idx]);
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
