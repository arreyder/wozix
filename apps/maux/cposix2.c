/* maux SDK POSIX v2 regression tests:
 *   setenv/unsetenv, fnmatch, basename/dirname, ioctl TIOCGWINSZ,
 *   CLOCK_MONOTONIC, getppid/getuid/getgid, synthetic / and /dev readdir,
 *   consecutive-slash path collapse, mkstemp, realpath, ftruncate/fsync,
 *   >256-byte redirected stdin (regression for 8-bit wrap bug), lseek on
 *   redirected fd 0, binary mode on fds 0-2, close(fd) on redirected fd 1
 *   signaling EOF on a pipe, and fcntl(F_DUPFD). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <libgen.h>
#include <limits.h>
#include <maux.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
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

static unsigned char b300[512];
static unsigned char r256[256];

static int read_all(int fd, unsigned char *dst, unsigned n)
{
    unsigned got = 0;
    while (got < n) {
        int r = read(fd, dst + got, n - got);
        if (r <= 0)
            return -1;
        got += (unsigned)r;
    }
    return (int)got;
}

int main(void)
{
    struct stat st;
    struct winsize ws;
    DIR *d;
    struct dirent *de;
    char tmpl[32], rp[65], buf[48];
    unsigned char raw[4];
    int tfd, k, saved0, tot, n, fds[2], fd2;

    /* environment: setenv / unsetenv / getenv */
    CHECK(setenv("CPX2_K", "val1", 1) == 0 && getenv("CPX2_K") && !strcmp(getenv("CPX2_K"), "val1"), "setenv");
    CHECK(setenv("CPX2_K", "val2", 0) == 0 && !strcmp(getenv("CPX2_K"), "val1"), "setenv no-overwrite");
    CHECK(setenv("CPX2_K", "val2", 1) == 0 && !strcmp(getenv("CPX2_K"), "val2"), "setenv overwrite");
    CHECK(unsetenv("CPX2_K") == 0 && getenv("CPX2_K") == 0, "unsetenv");

    /* fnmatch */
    CHECK(fnmatch("*.txt", "hello.txt", 0) == 0, "fnmatch *");
    CHECK(fnmatch("a/[b-d]?.c", "a/cx.c", FNM_PATHNAME) == 0, "fnmatch bracket");
    CHECK(fnmatch("a*c", "a/c", FNM_PATHNAME) == FNM_NOMATCH, "fnmatch pathname");
    CHECK(fnmatch("FOO", "foo", FNM_CASEFOLD) == 0, "fnmatch casefold");
    CHECK(fnmatch("[!0-9]*", "abc", 0) == 0 && fnmatch("[!0-9]*", "5bc", 0) == FNM_NOMATCH, "fnmatch neg");

    /* libgen */
    {
        char p1[] = "/tmp/dir/file.txt", p2[] = "/tmp/dir/file.txt";
        char p3[] = "/tmp/dir/", p4[] = "plain";
        CHECK(!strcmp(basename(p1), "file.txt"), "basename");
        CHECK(!strcmp(dirname(p2), "/tmp/dir"), "dirname");
        CHECK(!strcmp(basename(p3), "dir"), "basename trailing /");
        CHECK(!strcmp(dirname(p4), "."), "dirname plain");
    }

    /* ioctl TIOCGWINSZ */
    CHECK(ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col >= 40 && ws.ws_row >= 24, "ioctl TIOCGWINSZ");

    /* process/user ids. A2-3519: the direct-boot kernel answers root; a
     * kernel without SYS_CRED (stock maux) has no credentials to give and
     * the SDK fails closed, never reporting uid/gid 0. */
    {
        uid_t u = 7;
        gid_t g = 7;

        if (maux_getcred(&u, &g) == 0)
            CHECK(getppid() > 0 && u == 0 && g == 0 && getuid() == 0 &&
                  geteuid() == 0 && getgid() == 0 && getegid() == 0, "ids");
        else
            CHECK(getppid() > 0 && errno == ENOSYS && u == 7 && g == 7 &&
                  getuid() == (uid_t)-1 && geteuid() == (uid_t)-1 &&
                  getgid() == (gid_t)-1 && getegid() == (gid_t)-1, "ids");
    }

    /* CLOCK_MONOTONIC */
#ifdef CLOCK_MONOTONIC
    {
        struct timespec ts0, ts1;
        CHECK(clock_gettime(CLOCK_MONOTONIC, &ts0) == 0, "CLOCK_MONOTONIC");
        usleep(50000UL);
        CHECK(clock_gettime(CLOCK_MONOTONIC, &ts1) == 0 &&
              (ts1.tv_sec > ts0.tv_sec || (ts1.tv_sec == ts0.tv_sec && ts1.tv_nsec > ts0.tv_nsec)),
              "CLOCK_MONOTONIC advances");
    }
#endif

    /* synthetic / and /dev and /mnt directories */
    {
        int saw_bin = 0, saw_null = 0, saw_mnt = 0;
        d = opendir("/");
        CHECK(d != 0, "opendir /");
        if (d) {
            while ((de = readdir(d)) != 0)
                if (!strcasecmp(de->d_name, "bin"))
                    saw_bin = 1;
            rewinddir(d);
            CHECK(readdir(d) != 0, "rewinddir /");
            closedir(d);
        }
        CHECK(saw_bin, "readdir / saw bin");

        d = opendir("/dev");
        CHECK(d != 0, "opendir /dev");
        if (d) {
            while ((de = readdir(d)) != 0)
                if (!strcasecmp(de->d_name, "null"))
                    saw_null = 1;
            closedir(d);
        }
        CHECK(saw_null, "readdir /dev saw null");

        d = opendir("/mnt");
        CHECK(d != 0, "opendir /mnt");
        if (d) {
            while ((de = readdir(d)) != 0)
                if (de->d_name[0])
                    saw_mnt = 1;
            closedir(d);
        }
        CHECK(saw_mnt, "readdir /mnt saw volume");
    }

    /* mkstemp, >256B stdin (no premature EOF), lseek(0), binary mode, ftruncate,
     * fsync, consecutive slashes, realpath, fcntl(F_DUPFD) */
    strcpy(tmpl, "/tmp/TMXXXXXX");
    tfd = mkstemp(tmpl);
    CHECK(tfd >= 0, "mkstemp");
    if (tfd >= 0) {
        for (k = 0; k < 300; ++k)
            b300[k] = (unsigned char)(('A' + (k % 26)) | 0x80);
        CHECK(write(tfd, b300, 300) == 300, "write 300");
        CHECK(fsync(tfd) == 0, "fsync");
        CHECK(lseek(tfd, 0, SEEK_SET) == 0, "lseek tfd");

        /* fcntl F_DUPFD */
        fd2 = fcntl(tfd, F_DUPFD, 4);
        CHECK(fd2 >= 4, "fcntl F_DUPFD");
        if (fd2 >= 0)
            close(fd2);

        /* redirect fd 0 to tfd and read all 300 bytes in text mode */
        saved0 = dup(0);
        CHECK(saved0 >= 3 && dup2(tfd, 0) == 0, "dup2 stdin");
        tot = 0;
        while ((n = read(0, buf, 40)) > 0)
            tot += n;
        CHECK(tot == 300, "stdin >256B no premature EOF");
        CHECK(lseek(0, 0, SEEK_SET) == 0, "lseek redirected fd 0");

        /* binary mode on fd 0 preserves bit 7 and raw 0x0D/0x0A */
        CHECK(maux_set_binary(0, 1) == 0 && maux_get_binary(0) == 1, "set_binary 0");
        n = read(0, raw, 4);
        CHECK(n == 4 && raw[0] == ('A' | 0x80) && raw[1] == ('B' | 0x80), "binary read bit7");
        CHECK(maux_set_binary(0, 0) == 1, "restore text mode 0");

        dup2(saved0, 0);
        close(saved0);

        CHECK(ftruncate(tfd, 12) == 0, "ftruncate");
        CHECK(fstat(tfd, &st) == 0 && st.st_size == 12, "fstat after ftruncate");
        close(tfd);

        /* consecutive slashes collapsed */
        {
            char dbl[40];
            strcpy(dbl, "/tmp//");
            strcat(dbl, tmpl + 5);
            CHECK(stat(dbl, &st) == 0 && st.st_size == 12, "stat double slash");
        }
        CHECK(realpath(tmpl, rp) != 0 && rp[0] == '/', "realpath");
        unlink(tmpl);
    }

    /* close(1) on a redirected pipe fd signals EOF to reader */
    if (pipe(fds) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            close(fds[0]);
            dup2(fds[1], 1);
            close(fds[1]);
            maux_set_binary(1, 1);
            raw[0] = 0x00; raw[1] = 0x0A; raw[2] = 0x0D; raw[3] = 0xFF;
            write(1, raw, 4);
            close(1);               /* must actually SYS_CLOSE fd 1! */
            _exit(0);
        }
        close(fds[1]);
        n = read(fds[0], raw, 4);
        CHECK(n == 4 && raw[0] == 0x00 && raw[1] == 0x0A && raw[2] == 0x0D && raw[3] == 0xFF,
              "binary pipe stdout 0x00/0A/0D/FF");
        CHECK(read(fds[0], raw, 1) == 0, "pipe EOF after child close(1)");
        close(fds[0]);
        waitpid(pid, 0, 0);
    }

    /* Problem C regressions (minimal forks so both cc65 + LLVM-MOS stay fast):
     * 1) 8 KiB through a pipe in 32 x 256-byte non-looping write() calls;
     * 2) split header(2B)+body(len) reads across ring wrap on fd>=3 and binary fd 0;
     * 3) text-mode fd 1 (>255 B) redirected to pipe completes without short write;
     * 4) partial-write return then EPIPE when reader closes mid-write. */
#ifdef PIPE_BUF
    CHECK(PIPE_BUF >= 1 && PIPE_BUF <= 255, "PIPE_BUF <= 255");
#endif
    if (pipe(fds) == 0) {
        static const unsigned char lens[12] = {
            1, 13, 10, 127, 128, 160, 200, 13, 240, 7, 129, 64
        };
        pid_t pid = fork();
        int i, st = 0, ok8k = 1, oksp0 = 1, oksp1 = 1, oktxt = 1;
        if (pid == 0) {
            close(fds[0]);
            /* Phase 1: 8 KiB in 32 x 256-byte non-looping writes */
            for (i = 0; i < 32; ++i) {
                for (k = 0; k < 256; ++k)
                    b300[k] = (unsigned char)((i * 37 + k) & 0xFF);
                if (write(fds[1], b300, 256) != 256)
                    _exit(1);
            }
            /* Phase 2 & 3: 12 header+body records x 2 (read on fd>=3 then binary fd 0) */
            for (k = 0; k < 2; ++k) {
                for (i = 0; i < 12; ++i) {
                    unsigned char len = lens[i];
                    int j;
                    b300[0] = (unsigned char)(0x80 | i);
                    b300[1] = len;
                    for (j = 0; j < len; ++j)
                        b300[2 + j] = (unsigned char)((i * 19 + j) & 0xFF);
                    if (write(fds[1], b300, (unsigned)len + 2) != (int)len + 2)
                        _exit(2);
                }
            }
            /* Phase 4: 300-byte text-mode write on fd 1 redirected to pipe */
            dup2(fds[1], 1);
            close(fds[1]);
            for (k = 0; k < 300; ++k)
                b300[k] = (unsigned char)('a' + (k % 26));
            if (write(1, b300, 300) != 300)
                _exit(3);
            close(1);
            _exit(0);
        }
        close(fds[1]);
        for (i = 0; i < 32; ++i) {
            if (read_all(fds[0], r256, 256) != 256) { ok8k = 0; break; }
            for (k = 0; k < 256; ++k)
                if (r256[k] != (unsigned char)((i * 37 + k) & 0xFF)) { ok8k = 0; break; }
            if (!ok8k) break;
        }
        for (i = 0; ok8k && i < 12; ++i) {
            unsigned char hdr[2];
            if (read_all(fds[0], hdr, 2) != 2 ||
                hdr[0] != (unsigned char)(0x80 | i) || hdr[1] != lens[i] ||
                read_all(fds[0], r256, hdr[1]) != hdr[1]) { oksp0 = 0; break; }
            for (k = 0; k < hdr[1]; ++k)
                if (r256[k] != (unsigned char)((i * 19 + k) & 0xFF)) { oksp0 = 0; break; }
            if (!oksp0) break;
        }
        saved0 = dup(0);
        dup2(fds[0], 0);
        close(fds[0]);
        maux_set_binary(0, 1);
        for (i = 0; ok8k && oksp0 && i < 12; ++i) {
            unsigned char hdr[2];
            if (read_all(0, hdr, 2) != 2 ||
                hdr[0] != (unsigned char)(0x80 | i) || hdr[1] != lens[i] ||
                read_all(0, r256, hdr[1]) != hdr[1]) { oksp1 = 0; break; }
            for (k = 0; k < hdr[1]; ++k)
                if (r256[k] != (unsigned char)((i * 19 + k) & 0xFF)) { oksp1 = 0; break; }
            if (!oksp1) break;
        }
        if (ok8k && oksp0 && oksp1) {
            if (read_all(0, b300, 300) != 300) oktxt = 0;
            for (k = 0; oktxt && k < 300; ++k)
                if (b300[k] != (unsigned char)(('a' + (k % 26)) | 0x80)) oktxt = 0;
            if (oktxt && read(0, r256, 1) != 0) oktxt = 0;
        } else {
            oktxt = 0;
        }
        maux_set_binary(0, 0);
        dup2(saved0, 0);
        close(saved0);
        waitpid(pid, &st, 0);
        CHECK(ok8k && WIFEXITED(st) && WEXITSTATUS(st) == 0, "pipe 8KiB 256B write");
        CHECK(oksp0, "pipe split hdr+body fd>=3");
        CHECK(oksp1, "pipe split hdr+body fd0 bin");
        CHECK(oktxt, "pipe text stdout 300B write");
    }
    if (pipe(fds) == 0) {
        pid_t pid = fork();
        int n1, n2, e2, st = 0;
        if (pid == 0) {
            close(fds[1]);
            read_all(fds[0], r256, 64);
            close(fds[0]);
            _exit(0);
        }
        close(fds[0]);
        memset(b300, 'Z', 512);
        n1 = write(fds[1], b300, 512);
        waitpid(pid, &st, 0);
        errno = 0;
        n2 = write(fds[1], b300, 16);
        e2 = errno;
        close(fds[1]);
        CHECK(n1 > 0 && n1 < 512 && n2 == -1 && e2 == EPIPE, "pipe partial write then EPIPE");
    }

    /* string extras */
    {
        char sbuf[8], sep[] = "a:b::c", *sp = sep, *tok;
        CHECK(strlcpy(sbuf, "hello world", sizeof sbuf) == 11 && !strcmp(sbuf, "hello w"), "strlcpy");
        CHECK(strlcat(sbuf, "!", sizeof sbuf) == 8 && !strcmp(sbuf, "hello w"), "strlcat");
        tok = strsep(&sp, ":"); CHECK(tok && !strcmp(tok, "a"), "strsep 1");
        tok = strsep(&sp, ":"); CHECK(tok && !strcmp(tok, "b"), "strsep 2");
        tok = strsep(&sp, ":"); CHECK(tok && !strcmp(tok, ""), "strsep 3");
        tok = strsep(&sp, ":"); CHECK(tok && !strcmp(tok, "c") && sp == 0, "strsep 4");
        CHECK(memmem("abcdef", 6, "cde", 3) != 0 && memmem("abcdef", 6, "xyz", 3) == 0, "memmem");
    }

    /* out-of-range fd must fail EBADF, never truncate 256 -> fd 0 or 257 -> fd 1 */
    {
        char c = 'X';
        int r1, r2, r3, r4;
        errno = 0; r1 = write(257, &c, 1);
        CHECK(r1 == -1 && errno == EBADF, "write(257) EBADF");
        errno = 0; r2 = write(-255, &c, 1);
        CHECK(r2 == -1 && errno == EBADF, "write(-255) EBADF");
        errno = 0; r3 = read(256, &c, 1);
        CHECK(r3 == -1 && errno == EBADF, "read(256) EBADF");
        errno = 0; r4 = isatty(256);
        CHECK(r4 == 0 && errno == EBADF, "isatty(256) EBADF");
    }

    printf("%s %u checks\n", bad ? "CPOSIX2 FAILED" : "CPOSIX2 OK", checks);
    return bad;
}
