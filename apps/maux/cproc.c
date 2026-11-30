/* maux SDK extras test: environment, argv termination, spawn/wait, pipes
 * (to a C child and to maux's own /bin/echo), dup2 and readdir. Prints only
 * failures, then "CPROC OK" (or "CPROC FAILED"). Run as
 *   FOO=hello ; export FOO ; cproc
 * The same source builds for both toolchains (CPROC / LCPROC in /bin). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../sdk/maux/include/maux.h"

#ifdef __CC65__
#define SELF "/bin/cproc"
#else
#define SELF "/bin/lcproc"
#endif

static unsigned char bad;

static void fail(const char *what)
{
    printf("FAIL %s (errno %d, maux $%02X)\n", what, errno, maux_oserror());
    bad = 1;
}

/* Read a pipe to EOF into buf (bit 7 stripped: maux text); returns length. */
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

/* Spawn argv with its stdout on a pipe; return what it wrote. */
static int capture(const char *path, char *const argv[], char *buf, int max, unsigned char *status)
{
    int fds[2], pid, n;
    unsigned char act[7];
    if (maux_pipe(fds) < 0) {
        fail("pipe");
        return -1;
    }
    act[0] = MAUX_FDACT_DUP;   act[1] = 1; act[2] = fds[1];
    act[3] = MAUX_FDACT_CLOSE; act[4] = fds[0]; act[5] = 0;
    act[6] = MAUX_FDACT_END;
    pid = maux_spawn(path, argv, act, maux_environ);
    close(fds[1]);                       /* else read never sees EOF */
    if (pid < 0) {
        close(fds[0]);
        fail("spawn to pipe");
        return -1;
    }
    n = slurp(fds[0], buf, max);
    close(fds[0]);
    if (maux_wait(status) != pid)
        fail("wait after pipe");
    return n;
}

int main(int argc, char *argv[])
{
    static char buf[128];
    char *foo = getenv("FOO");
    unsigned char st;
    int pid, fd, n;

    if (argc > 1 && !strcmp(argv[1], "child")) {   /* spawned below */
        printf("child FOO=%s\n", foo ? foo : "(unset)");
        return argv[2] ? atoi(argv[2]) : 0;
    }

    /* environment and argv[argc] */
    if (argv[argc] != NULL)
        fail("argv[argc] != NULL");
    if (!foo || strcmp(foo, "hello"))
        fail("getenv FOO");
    if (getenv("NO_SUCH_VAR"))
        fail("getenv unset var");

    /* spawn + wait: the child inherits the environment, status comes back */
    {
        char *av[] = { "cproc", "child", "7", NULL };
        unsigned char act[1] = { MAUX_FDACT_END };
        pid = maux_spawn(SELF, av, act, maux_environ);
        if (pid <= 0)
            fail("spawn self");
        else if (maux_wait(&st) != pid || st != 7)
            fail("wait status 7");
    }
    if (maux_wait(&st) >= 0 || maux_oserror() != MAUX_ERR_CHILD)
        fail("wait with no children");
    {
        char *av[] = { "x", NULL };
        if (maux_spawn("/bin/no-such-prog", av, NULL, NULL) >= 0)
            fail("spawn missing program succeeded");
    }

    /* pipes: a C child (inherits FOO), a maux child (no environment) */
    {
        char *av[] = { "cproc", "child", "3", NULL };
        if (capture(SELF, av, buf, sizeof buf, &st) >= 0
            && (strcmp(buf, "child FOO=hello\n") || st != 3))
            fail("pipe from C child");
    }
    {
        char *av[] = { "echo", "piped", "words", NULL };
        if (capture("/bin/echo", av, buf, sizeof buf, &st) >= 0
            && (strcmp(buf, "piped words\n") || st != 0))
            fail("pipe from /bin/echo");
    }

    /* dup2: write a file through a second fd */
    fd = open("/tmp/cproc.txt", O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0 || maux_dup2(fd, 6) != 6 || write(6, "dup2", 4) != 4)
        fail("dup2 write");
    close(6);
    close(fd);
    fd = open("/tmp/cproc.txt", O_RDONLY);
    n = fd < 0 ? -1 : read(fd, buf, sizeof buf);
    if (n != 4 || memcmp(buf, "dup2", 4))
        fail("dup2 readback");
    close(fd);
    remove("/tmp/cproc.txt");

    /* readdir: /bin holds this program and maux's own echo */
    {
        MAUX_DIR *d = maux_opendir("/bin");
        struct maux_dirent *e;
        unsigned char self = 0, echo = 0;
        unsigned count = 0;
        if (!d)
            fail("opendir /bin");
        else {
            while ((e = maux_readdir(d)) != NULL) {
                ++count;
                if (!strcmp(e->d_name, &SELF[5]) || !strcmp(e->d_name, "CPROC") || !strcmp(e->d_name, "LCPROC"))
                    self = e->d_type == 0x06 && e->d_aux == 0x0800 && e->d_size > 1000;
                if (!strcmp(e->d_name, "echo") || !strcmp(e->d_name, "ECHO"))
                    echo = 1;
            }
            if (errno)
                fail("readdir error");
            maux_closedir(d);
            printf("/bin: %u entries\n", count);
            if (!self || !echo)
                fail("readdir entries");
        }
        if (maux_opendir("/tmp/no-such-dir") != NULL || errno != ENOENT)
            fail("opendir missing dir");
    }

    puts(bad ? "CPROC FAILED" : "CPROC OK");
    return bad;
}
