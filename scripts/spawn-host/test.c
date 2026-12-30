#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include "shim.h"

static int count_fds(void)
{
    int n = 0;
    for (int fd = 0; fd < 256; ++fd)
        n += fcntl(fd, F_GETFD) >= 0;
    return n;
}

#define main app_main
#if defined(TEST_INETD)
#define MAUX_H
/* A2-3525: the event relay runs on apps/maux/test-double/inetd's <net.h> and
 * <kstat.h>; shim.h stays the only maux spawn surface, so its <maux.h> is
 * skipped and the few names inetd.c adds are declared here. */
#define INETD_BRIDGE_TEST_MAUX_H
#define maux_spawn_buf(path, argv, act, env, buf, cap) maux_spawn(path, argv, act, env)
/* Host pipes, not the guest /dev/pty*: without this inetd.c pulls the real
 * <pty.h>/pty_open_any path, which the host has no declaration for (A2-1474).
 * The exercised service is non-telnet, so the pipe bridge is the code under
 * test; the keep is the A2-1293 host convention (defined just above the include;
 * A2-1468 landed it for the base suite, so this harness must not repeat it). */
#define MAUX_POLL_FD(fd) (1u << (fd))
static int maux_poll(unsigned mask, unsigned long deadline);
static int maux_sigdispatch(void) { return 0; }
static int pipe_budget;
static int test_pipe(int fds[2])
{
    if (pipe_budget-- > 0)
        return maux_pipe(fds);
    errno = EMFILE;
    return -1;
}
#define pipe test_pipe
#define INETD_HOST_TEST               /* A2-1468: the pipe bridge, as the guard expects */
#include "../../apps/maux/inetd.c"
#undef pipe
#elif defined(TEST_SERVICE)
#define SERVICE_HOST
#include "../../apps/maux/service.c"
#else
static int missing_shells;
static int test_spawn(const char *path, char *const av[],
                      const unsigned char *act, char *const env[])
{
    if (missing_shells || strcmp(path, "/bin/msh") == 0) {
        errno = ENOENT;
        return -1;
    }
    return maux_spawn(path, av, act, env);
}
#define maux_spawn test_spawn
#include "../../apps/maux/awk.c"
#undef maux_spawn
#endif
#undef main

#if defined(TEST_INETD)
static unsigned conn, closed;
static int sent;
static char reply[16];
static unsigned reply_len;

void net_prefer_ksock(int enabled) { (void)enabled; }
void net_set_conn(unsigned id) { conn = id; }
int net_close(void) { assert(conn == 42); ++closed; return 0; }
int net_poll(void) { return sent ? 0 : NET_POLL_IN; }
int net_read(void *buf, unsigned n)
{
    assert(n >= 4);
    memcpy(buf, "data", 4);
    sent = 1;
    return 4;
}
int net_write(const void *buf, unsigned n)
{
    assert(reply_len + n <= sizeof reply);
    memcpy(reply + reply_len, buf, n);
    reply_len += n;
    return n;
}
/* No kernel timer: inetd.c passes VBL frame counts as poll deadlines. */
static int maux_poll(unsigned mask, unsigned long deadline)
{
    struct pollfd p[8];
    int n = 0, ready = 0;
    for (int fd = 0; fd < 8; ++fd)
        if (mask & (1u << fd))
            p[n++] = (struct pollfd){fd, POLLIN, 0};
    if (poll(p, (nfds_t)n, (int)(deadline * 1000 / 60) + 1) < 0)
        return -1;
    while (n--)
        if (p[n].revents)
            ready |= 1 << p[n].fd;
    return ready;
}
int maux_tick(struct maux_tickinfo *out) { (void)out; return -1; }
int maux_kstat_sys(struct maux_kstat_sys *out) { (void)out; return -1; }
/* The listener surface is linked but unused: ev_run_conn() has no listener. */
int net_listen(unsigned port, unsigned *actual) { (void)port; (void)actual; return -1; }
int net_listen_quota(unsigned port, unsigned reserve, unsigned *actual)
{
    (void)reserve;
    return net_listen(port, actual);
}
int net_listen_arm(unsigned id) { (void)id; return -1; }
int net_listen_poll(unsigned id) { (void)id; return -1; }
int net_accept_noarm(unsigned id) { (void)id; return -1; }
int net_listen_close(unsigned id) { (void)id; return 0; }
#endif

int main(int argc, char **argv)
{
    int before = count_fds();
    (void)argv;
#if defined(TEST_INETD)
    struct inetd_service *svc = &cfg.svc[0];
    *svc = (struct inetd_service){ .port = 1234, .prog = "/proc/self/exe",
                                   .args = { "inetd-test", "child" }, .nargs = 2 };
    cfg.n = 1;
    if (argc == 2) {
        char buf[4];
        assert(before == 3);
        for (size_t off = 0; off < sizeof buf;) {
            ssize_t n = read(0, buf + off, sizeof buf - off);
            assert(n > 0);
            off += (size_t)n;
        }
        assert(memcmp(buf, "data", 4) == 0);
        assert(write(1, "out", 3) == 3);
        assert(write(2, "err", 3) == 3);
        return 7;
    }
    pipe_budget = 2;
    assert(ev_run_conn(42, 0) == 0);
    assert(closed == 1 && count_fds() == before);
    assert(reply_len == 6 && memcmp(reply, "outerr", 6) == 0);
    assert(waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD);
    pipe_budget = 1;
    assert(ev_run_conn(42, 0) == 0);
    assert(closed == 2 && count_fds() == before);
    pipe_budget = 2;
    strcpy(svc->prog, "./missing-test-binary");
    assert(ev_run_conn(42, 0) == 0);
    assert(closed == 3 && count_fds() == before);
    assert(waitpid(-1, 0, WNOHANG) == -1 && errno == ECHILD);
#elif defined(TEST_SERVICE)
    char *av[] = { "service-test", "child", 0 };
    char *sig[] = { "sh", "-c", "kill -TERM $$", 0 };
    pid_t pid;
    int status;
    if (argc == 2) {
        char ch;
        assert(before == 3 && read(0, &ch, 1) == 0);
        assert(write(1, "out", 3) == 3 && write(2, "err", 3) == 3);
        return 7;
    }
    assert(spawn_prog("/proc/self/exe", av, 1, &pid) == 0);
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 7);
    assert(run_wait("/bin/sh", sig) == 128 + SIGTERM);
    sig[2] = "exit 9";
    assert(run_wait("/bin/sh", sig) == 9);
    assert(spawn_prog("./missing-test-binary", av, 1, &pid) == -1 && errno == ENOENT);
    assert(run_wait("./missing-test-binary", av) == -1 && errno == ENOENT);
    assert(count_fds() == before);
#else
    (void)argc;
    assert(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    int pid, fd, st;
    const char *cmd = "read -r line; test \"$line\" = data && cat >/dev/null && exit 7; exit 1";
    fd = spawn_pipe_w(cmd, &pid);
    assert(fd >= 0 && write(fd, "data\n", 5) == 5);
    /* Spawn while the first write end is open. An inherited write end
     * would deadlock the first shell's cat even after the parent closes it. */
    int other, other_fd = spawn_pipe_w("cat >/dev/null", &other);
    assert(other_fd >= 0);
    close(fd);
    st = wait_sh(pid);
    assert(WIFEXITED(st) && WEXITSTATUS(st) == 7);
    close(other_fd);
    assert(wait_sh(other) == 0);
    assert(wait_sh(pid) == -1 && errno == ECHILD);
    missing_shells = 1;
    assert(run_sh("exit 0", 0) == -1 && errno == ENOENT);
    assert(spawn_pipe_w("exit 0", &pid) == -1 && errno == ENOENT);
    assert(count_fds() == before);
#endif
    puts("spawn: PASS");
    return 0;
}
