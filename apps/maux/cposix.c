/* maux SDK POSIX layer test (sdk/maux/POSIX.md): getopt, stat/fstat,
 * mkdir/rmdir/chdir/getcwd/rename/access/unlink, opendir with two open at
 * once, isatty/dup/pipe, fork/waitpid, execvp, kill, signal/raise and
 * caught signals, clock/sleep, tcgetattr, strerror. Prints failures only,
 * then one summary line. Run as
 *   cposix -a -b val -cxyz rest      (LCPOSIX for the LLVM-MOS build) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

static unsigned char bad, checks;

#define CHECK(cond, what)                                          \
    do {                                                           \
        ++checks;                                                  \
        if (!(cond)) {                                             \
            printf("FAIL %s (errno %d %s)\n", what, errno, strerror(errno)); \
            bad = 1;                                               \
        }                                                          \
    } while (0)

static volatile unsigned char got;
static void on_usr1(int sig)
{
    got = (unsigned char)sig;
}

/* Read a pipe to EOF as text: strip bit 7, CR -> LF (maux programs write
 * high-bit text with $8D line ends to fds >= 3). */
static int slurp(int fd, char *buf, int max)
{
    int n = 0, r;
    while (n < max - 1 && (r = read(fd, buf + n, max - 1 - n)) > 0)
        n += r;
    buf[n] = 0;
    for (r = 0; r < n; ++r) {
        buf[r] &= 0x7F;
        if (buf[r] == '\r')
            buf[r] = '\n';
    }
    return n;
}

int main(int argc, char *argv[])
{
    static char buf[80];
    struct stat st;
    struct termios t;
    DIR *d1, *d2;
    struct dirent *e;
    FILE *f;
    int c, fds[2], pid, status, n;
    unsigned char saw_a = 0, saw_sub = 0, saw_f2 = 0, nsub = 0;
    char *bval = 0, *cval = 0;
    pid_t me = getpid();

    /* getopt: -a -b val -cxyz rest */
    while ((c = getopt(argc, argv, "ab:c:")) != -1)
        if (c == 'a')
            saw_a = 1;
        else if (c == 'b')
            bval = optarg;
        else if (c == 'c')
            cval = optarg;
    CHECK(saw_a && bval && !strcmp(bval, "val") && cval && !strcmp(cval, "xyz"), "getopt");
    CHECK(optind == argc - 1 && !strcmp(argv[optind], "rest"), "getopt optind");
    CHECK(me >= 3 && me < 128, "getpid");

    /* directories and files */
    rmdir("/tmp/pd/sub");
    unlink("/tmp/pd/f1");
    unlink("/tmp/pd/f2");
    rmdir("/tmp/pd");
    CHECK(mkdir("/tmp/pd", 0755) == 0, "mkdir");
    CHECK(mkdir("/tmp/pd", 0755) < 0 && errno == EEXIST, "mkdir EEXIST");
    CHECK(stat("/tmp/pd", &st) == 0 && S_ISDIR(st.st_mode), "stat dir");
    CHECK(chdir("/tmp/pd") == 0, "chdir");
    /* maux returns the prefix as ProDOS stores it (upper case), like its pwd */
    CHECK(getcwd(buf, sizeof buf) && !strcasecmp(buf, "/tmp/pd"), "getcwd");
    printf("cwd %s\n", buf);
    CHECK(getcwd(buf, 4) == 0 && errno == ERANGE, "getcwd ERANGE");
    f = fopen("f1", "w");
    CHECK(f && fputs("hello\n", f) >= 0 && fclose(f) == 0, "fopen/write f1");
    CHECK(stat("f1", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 6
          && (st.st_mode & 0600) == 0600 && st.st_blocks >= 1, "stat file");
    CHECK(access("f1", R_OK | W_OK) == 0, "access");
    CHECK(access("nope", F_OK) < 0 && errno == ENOENT, "access ENOENT");
    CHECK(rename("f1", "f2") == 0, "rename");
    CHECK(stat("f1", &st) < 0 && errno == ENOENT, "stat after rename");
    CHECK(mkdir("sub") == 0, "mkdir sub");
    CHECK(rmdir("f2") < 0 && errno == ENOTDIR, "rmdir ENOTDIR");
    CHECK(rmdir("/tmp/pd") < 0 && errno == ENOTEMPTY, "rmdir ENOTEMPTY");

    /* "." and ".." are resolved by the SDK (ProDOS has neither) */
    CHECK(stat("../pd/./sub/..", &st) == 0 && S_ISDIR(st.st_mode), "stat with . and ..");

    /* two directories open at once */
    d1 = opendir(".");
    CHECK(d1 != 0, "opendir .");
    if (d1) {
        while ((e = readdir(d1)) != 0) {
            if (!strcmp(e->d_name, "f2") || !strcmp(e->d_name, "F2"))
                saw_f2 = e->d_type == DT_REG && e->d_size == 6;
            if (!strcmp(e->d_name, "sub") || !strcmp(e->d_name, "SUB")) {
                saw_sub = e->d_type == DT_DIR;
                d2 = opendir(e->d_name);
                CHECK(d2 != 0, "opendir nested");
                if (d2) {
                    while (readdir(d2))
                        ++nsub;
                    CHECK(errno == 0 && nsub == 0, "readdir empty sub");
                    closedir(d2);
                }
            }
        }
        CHECK(errno == 0 && saw_f2 && saw_sub, "readdir entries");
        rewinddir(d1);
        CHECK(readdir(d1) != 0, "rewinddir");
        closedir(d1);
    }
    CHECK(opendir("f2") == 0 && errno == ENOTDIR, "opendir ENOTDIR");
    CHECK(unlink("f2") == 0 && rmdir("sub") == 0, "unlink/rmdir");
    CHECK(chdir("/tmp") == 0 && rmdir("pd") == 0, "rmdir pd");

    /* fds */
    CHECK(fstat(0, &st) == 0 && S_ISCHR(st.st_mode) && isatty(0), "fstat/isatty tty");
    CHECK(pipe(fds) == 0, "pipe");
    CHECK(fstat(fds[0], &st) == 0 && S_ISFIFO(st.st_mode), "fstat pipe");
    CHECK(!isatty(fds[0]) && errno == ENOTTY, "isatty pipe");
    n = dup(fds[1]);
    CHECK(n > 2 && n != fds[1] && write(n, "d", 1) == 1, "dup");
    close(n);

    /* fork + waitpid: the child writes to the pipe and exits 5 */
    pid = fork();
    if (pid == 0) {
        write(fds[1], "child", 5);
        _exit(5);
    }
    CHECK(pid > 0, "fork");
    close(fds[1]);
    n = slurp(fds[0], buf, sizeof buf);
    close(fds[0]);
    CHECK(n == 6 && !strcmp(buf, "dchild"), "fork child output");
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 5,
          "waitpid exit 5");
    CHECK(wait(&status) < 0 && errno == ECHILD, "wait ECHILD");

    /* execvp: a forked child runs maux's own echo with stdout on a pipe */
    pipe(fds);
    pid = fork();
    if (pid == 0) {
        char *av[] = { "echo", "via", "execvp", 0 };
        dup2(fds[1], 1);
        close(fds[0]);
        close(fds[1]);
        execvp("echo", av);
        _exit(99);
    }
    close(fds[1]);
    slurp(fds[0], buf, sizeof buf);
    close(fds[0]);
    CHECK(!strcmp(buf, "via execvp\n"), "execvp output");
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "execvp status");
    {
        char *av[] = { "x", 0 };
        CHECK(execvp("no-such-cmd", av) < 0 && errno == ENOENT, "execvp ENOENT");
    }

    /* kill: a sleeping child dies of SIGTERM */
    pid = fork();
    if (pid == 0) {
        for (;;)
            sleep(30);
    }
    CHECK(kill(pid, SIGTERM) == 0, "kill");
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
          "waitpid signaled");

    /* signals: raise() runs a handler synchronously; a signal from another
     * process is held and interrupts waitpid with EINTR */
    CHECK(signal(SIGUSR1, on_usr1) == SIG_DFL, "signal returns SIG_DFL");
    CHECK(raise(SIGUSR1) == 0 && got == SIGUSR1, "raise -> handler");
    got = 0;
    pid = fork();
    if (pid == 0) {
        kill(me, SIGUSR1);
        sleep(1);
        _exit(0);
    }
    /* the SDK runs the handler when a call returns EINTR */
    n = waitpid(pid, &status, 0);
    if (n < 0) {
        CHECK(errno == EINTR && got == SIGUSR1, "waitpid EINTR ran the handler");
        n = waitpid(pid, &status, 0);
    }
    CHECK(got == SIGUSR1, "held signal delivered");
    CHECK(n == pid, "waitpid after signal");
    CHECK(signal(SIGUSR1, SIG_DFL) == on_usr1, "signal returns handler");
    CHECK(signal(SIGKILL, SIG_IGN) == SIG_ERR, "SIGKILL not catchable");

    /* time: the 60 Hz tick (Mockingboard or mouse); the date clock may be absent */
    {
        clock_t c0 = clock(), c1;
        CHECK(c0 != (clock_t)-1, "clock");
        CHECK(sleep(1) == 0, "sleep");
        c1 = clock();
        printf("sleep(1) = %ld ticks\n", (long)(c1 - c0));
        CHECK(c1 - c0 >= 58 && c1 - c0 <= 70, "sleep length");
        if (time(0) == (time_t)-1)
            CHECK(errno == ENOSYS, "time without a clock");
    }

    /* termios: cooked mode with echo; set and restore */
    CHECK(tcgetattr(0, &t) == 0 && (t.c_lflag & ICANON) && (t.c_lflag & ECHO), "tcgetattr");
    t.c_lflag &= ~ECHO;
    CHECK(tcsetattr(0, TCSANOW, &t) == 0, "tcsetattr");
    t.c_lflag |= ECHO;
    tcsetattr(0, TCSANOW, &t);
    CHECK(tcgetattr(1, &t) == 0 && (t.c_lflag & ECHO), "tcgetattr restored");

    CHECK(!strcmp(strerror(ENOTDIR), "Not a directory"), "strerror");

    printf("%s %u checks\n", bad ? "CPOSIX FAILED" : "CPOSIX OK", checks);
    return bad;
}
