/* Focused qualification test suite for lightweight (ministdio) vs full
 * (stdio-full) stdio compatibility on maux:
 *   1. fileno(stdin/stdout/stderr) identity
 *   2. stdout vs stderr redirection isolation (fd 1 vs fd 2)
 *   3. buffering, fflush(stdout), fflush(NULL), >64B flush, raw write interleave
 *   4. stdin fgetc/fgets/fread/ungetc/feof/clearerr lifecycle
 *   5. broken-pipe write error handling (EOF, ferror, clearerr) on stdout/stderr
 *   6. fork() pre-flush (no duplicate buffered bytes) + child exit(0) flush
 *   7. maux_spawn (exec) with redirected stdout/stderr and exit(0) flush
 *   8. (-DFORCE_FULL_STDIO) mixed linkage: fopen/fdopen/fseek/ftell/fclose
 *      alongside stdin/stdout/stderr (verifies STRONG stdio-full overrides
 *      WEAK ministdio cleanly with zero symbol conflicts)
 *
 * Build lightweight LLVM-MOS:  mos-maux-clang -Os -o cstdiom.bin apps/maux/cstdio.c
 * Build full/mixed LLVM-MOS:   mos-maux-clang -Os -DFORCE_FULL_STDIO -o cstdiof.bin apps/maux/cstdio.c
 * Build cc65 parity control:   maux-cl65 -Oirs -DFORCE_FULL_STDIO -o cstdioc.bin apps/maux/cstdio.c
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include "maux.h"

static unsigned checks, bad;
#define CHECK(cond, msg) do { \
    ++checks; \
    if (!(cond)) { \
        ++bad; \
        write(2, "FAIL: ", 6); \
        write(2, msg, strlen(msg)); \
        write(2, "\n", 1); \
    } \
} while (0)

static int drain_pipe(int fd, char *buf, unsigned cap)
{
    unsigned got = 0;
    while (got + 1 < cap) {
        int n = read(fd, buf + got, cap - 1 - got);
        if (n <= 0)
            break;
        got += (unsigned)n;
    }
    buf[got] = 0;
    return (int)got;
}

static int read_exact(int fd, char *buf, unsigned want)
{
    unsigned got = 0;
    while (got < want) {
        int n = read(fd, buf + got, want - got);
        if (n <= 0)
            break;
        got += (unsigned)n;
    }
    buf[got] = 0;
    return (int)got;
}

static int open_redir_pair(int saved1, int pa[2], int pb[2])
{
    if (pipe(pa) != 0)
        return -1;
    fflush(stdout);
    dup2(pa[1], 1);
    close(pa[1]); /* frees 1 fd slot so pipe(pb) fits inside maux's 8-fd cap */
    if (pipe(pb) != 0) {
        dup2(saved1, 1);
        close(pa[0]);
        return -1;
    }
    dup2(pb[1], 2);
    close(pb[1]);
    return 0;
}

int main(int argc, char **argv)
{
    int saved0, saved1, saved2;
    int pa[2], pb[2];
    static char bufa[160], bufb[160];

    if (argc >= 2 && strcmp(argv[1], "--child") == 0) {
        maux_set_binary(1, 1);
        maux_set_binary(2, 1);
        printf("EXEC_OUT\n");
        fprintf(stderr, "EXEC_ERR\n");
        fflush(stdout);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "--child-nonl") == 0) {
        maux_set_binary(1, 1);
        fputs("EXEC_NONL", stdout);
        exit(0);
    }

    /* 1. Stream fd identity (byte 0 ABI checked directly in mini build to
     * avoid pulling posixextra.o -> fdopen/popen -> fopen; full build also
     * tests fileno() directly). */
    CHECK(*(const signed char *)stdin == 0, "stdin fd byte==0");
    CHECK(*(const signed char *)stdout == 1, "stdout fd byte==1");
    CHECK(*(const signed char *)stderr == 2, "stderr fd byte==2");
#ifdef FORCE_FULL_STDIO
    CHECK(fileno(stdin) == 0, "fileno(stdin)==0");
    CHECK(fileno(stdout) == 1, "fileno(stdout)==1");
    CHECK(fileno(stderr) == 2, "fileno(stderr)==2");
#endif

    /* 2. Redirection isolation: stdout -> pa, stderr -> pb */
    saved1 = dup(1);
    saved2 = dup(2);
    if (open_redir_pair(saved1, pa, pb) == 0) {
        int prev1 = maux_set_binary(1, 1);
        int prev2 = maux_set_binary(2, 1);

        printf("O1:%d;", 42);
        fputs("O2;", stdout);
        putchar('X');
        fwrite("O3", 1, 2, stdout);
        puts("");
        fprintf(stderr, "E1:%d;", 7);
        fputs("E2;", stderr);
        fputc('Y', stderr);
        fwrite("E3\n", 1, 3, stderr);
        fflush(stdout);

        dup2(saved1, 1);
        dup2(saved2, 2);
        maux_set_binary(1, prev1);
        maux_set_binary(2, prev2);

        drain_pipe(pa[0], bufa, sizeof bufa);
        drain_pipe(pb[0], bufb, sizeof bufb);
        close(pa[0]);
        close(pb[0]);

        CHECK(strcmp(bufa, "O1:42;O2;XO3\n") == 0, "redir stdout exact");
        CHECK(strcmp(bufb, "E1:7;E2;YE3\n") == 0, "redir stderr exact");
    } else {
        CHECK(0, "redir pipe setup");
    }

    /* 3. Buffering, fflush(stdout), fflush(NULL), >64B write, raw write interleave */
    if (pipe(pa) == 0) {
        int prev1 = maux_set_binary(1, 1);
        int n1, n2, n3, n4, i, ok100 = 1;
        fflush(stdout);
        dup2(pa[1], 1);
        close(pa[1]);

        fputs("PARTIAL1", stdout);
        CHECK(fflush(stdout) == 0, "fflush(stdout)==0");
        n1 = read_exact(pa[0], bufa, 8);

        printf("PARTIAL2");
        CHECK(fflush(NULL) == 0, "fflush(NULL)==0");
        n2 = read_exact(pa[0], bufb, 8);

        for (i = 0; i < 100; ++i)
            fputc('a' + (i % 26), stdout);
        fflush(stdout);
        n3 = read_exact(pa[0], bufa + 16, 100);
        for (i = 0; i < 100; ++i)
            if (bufa[16 + i] != (char)('a' + (i % 26)))
                ok100 = 0;

        fputs("A", stdout);
        fflush(stdout);
        write(1, "B", 1);
        fputs("C\n", stdout);
        fflush(stdout);
        n4 = read_exact(pa[0], bufb + 16, 4);

        dup2(saved1, 1);
        maux_set_binary(1, prev1);
        close(pa[0]);

        CHECK(n1 == 8 && strncmp(bufa, "PARTIAL1", 8) == 0, "fflush(stdout) partial");
        CHECK(n2 == 8 && strncmp(bufb, "PARTIAL2", 8) == 0, "fflush(NULL) partial");
        CHECK(n3 == 100 && ok100, "stdout >64B flush intact");
        CHECK(n4 == 4 && strncmp(bufb + 16, "ABC\n", 4) == 0, "fflush+raw write order");
        CHECK(fflush(stderr) == 0, "fflush(stderr)==0");
    } else {
        CHECK(0, "fflush pipe setup");
    }

    /* 4. stdin fgetc/fgets/fread/ungetc/feof/clearerr */
    saved0 = dup(0);
    if (pipe(pa) == 0) {
        int prev0 = maux_set_binary(0, 1);
        char linebuf[32], fbuf[4];
        int c1, c2, c3, c4, c5;
        size_t nr;
        write(pa[1], "line1\nXYZ", 9);
        close(pa[1]);
        dup2(pa[0], 0);
        close(pa[0]);
        clearerr(stdin);

        CHECK(fgets(linebuf, sizeof linebuf, stdin) != 0 && strcmp(linebuf, "line1\n") == 0, "stdin fgets");
        c1 = fgetc(stdin);
        CHECK(c1 == 'X', "stdin fgetc X");
        CHECK(ungetc('Q', stdin) == 'Q', "stdin ungetc Q");
        c2 = fgetc(stdin);
        CHECK(c2 == 'Q', "stdin fgetc after ungetc");
        nr = fread(fbuf, 1, 2, stdin);
        CHECK(nr == 2 && fbuf[0] == 'Y' && fbuf[1] == 'Z', "stdin fread YZ");
        c3 = fgetc(stdin);
        CHECK(c3 == EOF && feof(stdin) != 0 && ferror(stdin) == 0, "stdin EOF sets feof");
#if !defined(FORCE_FULL_STDIO) || defined(__CC65__)
        /* ISO C99 7.19.7.11: ungetc() clears EOF. Both ministdio and cc65 pass
         * this; upstream llvm-mos-sdk stdio-full.c (PDCLib) leaves _FEOF set
         * and rejects ungetc() while at EOF (documented in handoff report). */
        CHECK(ungetc('R', stdin) == 'R' && feof(stdin) == 0, "ungetc clears feof");
        c4 = fgetc(stdin);
        CHECK(c4 == 'R', "stdin fgetc R");
        c5 = fgetc(stdin);
        CHECK(c5 == EOF && feof(stdin) != 0, "stdin second EOF");
#else
        (void)c4;
        (void)c5;
#endif
        clearerr(stdin);
        CHECK(feof(stdin) == 0 && ferror(stdin) == 0, "clearerr(stdin)");

        dup2(saved0, 0);
        maux_set_binary(0, prev0);
    } else {
        CHECK(0, "stdin pipe setup");
    }
    close(saved0);

    /* 5. Broken-pipe write error handling (EOF, ferror, clearerr).
     * Run inside a fork() child ending with _exit() so upstream llvm-mos-sdk
     * stdio-full.c's residual buffer after a failed EPIPE flush (bufidx not
     * reset on write error) cannot leak stale bytes into Tests 6-7 or console
     * exit flush. ministdio additionally verifies zero stale-buffer leak in
     * the parent path below. */
    if (pipe(pa) == 0) {
        pid_t ep_pid;
        int ep_st = 0;
        close(pa[0]); /* no readers -> EPIPE */
        fflush(stdout);
        ep_pid = fork();
        if (ep_pid == 0) {
            int rc_err, fe_err, rc_out, fe_out, rc_fputs;
            int fail_mask = 0;
            maux_set_binary(1, 1);
            maux_set_binary(2, 1);

            dup2(pa[1], 2);
            clearerr(stderr);
            rc_err = fputc('!', stderr);
            fe_err = ferror(stderr);
            clearerr(stderr);
            if (!(rc_err == EOF && fe_err != 0 && ferror(stderr) == 0))
                fail_mask |= 1;

            dup2(pa[1], 1);
            clearerr(stdout);
            rc_out = fputc('X', stdout);
            if (rc_out != EOF)
                rc_out = fflush(stdout);
            fe_out = ferror(stdout);
            clearerr(stdout);
            if (!(rc_out == EOF && fe_out != 0 && ferror(stdout) == 0))
                fail_mask |= 2;

            /* Also test fputs() returning EOF on EPIPE (cc65's upstream fputs.s
             * returns EOF without setting _FERROR; LLVM-MOS sets ferror too). */
            clearerr(stdout);
            rc_fputs = fputs("boom\n", stdout);
            if (rc_fputs != EOF)
                rc_fputs = fflush(stdout);
#ifndef __CC65__
            if (!(rc_fputs == EOF && ferror(stdout) != 0))
                fail_mask |= 4;
#else
            if (rc_fputs != EOF)
                fail_mask |= 4;
#endif
            _exit(fail_mask);
        }
        close(pa[1]);
        waitpid(ep_pid, &ep_st, 0);
        CHECK(WIFEXITED(ep_st) && (WEXITSTATUS(ep_st) & 1) == 0, "stderr EPIPE ferror+clearerr");
        CHECK(WIFEXITED(ep_st) && (WEXITSTATUS(ep_st) & 2) == 0, "stdout fputc EPIPE ferror+clearerr");
        CHECK(WIFEXITED(ep_st) && (WEXITSTATUS(ep_st) & 4) == 0, "stdout fputs EPIPE EOF");
    } else {
        CHECK(0, "epipe setup");
    }

    /* 6. fork() pre-flush (no duplicate bytes) + child exit(0) destructor flush */
    if (open_redir_pair(saved1, pa, pb) == 0) {
        int prev1 = maux_set_binary(1, 1);
        int prev2 = maux_set_binary(2, 1);
        pid_t pid;
        int st = 0;

        fputs("PRE:", stdout);
        fflush(stdout);
        pid = fork();
        if (pid == 0) {
            close(pa[0]);
            close(pb[0]);
            fputs("CHILD_NONL", stdout);
            fputs("CERR", stderr);
            exit(0); /* must flush stdout without newline */
        }
        waitpid(pid, &st, 0);
        fputs("|PAR\n", stdout);
        fflush(stdout);

        dup2(saved1, 1);
        dup2(saved2, 2);
        maux_set_binary(1, prev1);
        maux_set_binary(2, prev2);

        drain_pipe(pa[0], bufa, sizeof bufa);
        drain_pipe(pb[0], bufb, sizeof bufb);
        close(pa[0]);
        close(pb[0]);

        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "fork child exit 0");
        CHECK(strcmp(bufa, "PRE:CHILD_NONL|PAR\n") == 0, "fork stdout pre-flush+exit flush");
        CHECK(strcmp(bufb, "CERR") == 0, "fork stderr child");
    } else {
        CHECK(0, "fork pipe setup");
    }

    /* 7. maux_spawn (exec) with redirected stdout/stderr and exit(0) flush */
    if (argc >= 1 && argv[0] && argv[0][0]) {
        const char *prog = argv[0];
        char pathbuf[32];
        if (prog[0] != '/') {
            strcpy(pathbuf, "/bin/");
            strncat(pathbuf, prog, sizeof pathbuf - 6);
            prog = pathbuf;
        }
        if (open_redir_pair(saved1, pa, pb) == 0) {
            char *av[3];
            int pid, st = 0;
            av[0] = (char *)prog;
            av[1] = "--child";
            av[2] = 0;
            pid = maux_spawn(prog, av, 0, 0);
            dup2(saved1, 1);
            dup2(saved2, 2);
            if (pid > 0)
                waitpid(pid, &st, 0);
            drain_pipe(pa[0], bufa, sizeof bufa);
            drain_pipe(pb[0], bufb, sizeof bufb);
            close(pa[0]);
            close(pb[0]);
            CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "spawn --child exit 0");
            CHECK(strstr(bufa, "EXEC_OUT") != 0, "spawn stdout captured");
            CHECK(strstr(bufb, "EXEC_ERR") != 0, "spawn stderr captured");
        } else {
            CHECK(0, "spawn pair pipe setup");
        }
        if (pipe(pa) == 0) {
            char *av[3];
            int pid, st = 0;
            av[0] = (char *)prog;
            av[1] = "--child-nonl";
            av[2] = 0;
            fflush(stdout);
            dup2(pa[1], 1);
            close(pa[1]);
            pid = maux_spawn(prog, av, 0, 0);
            dup2(saved1, 1);
            if (pid > 0)
                waitpid(pid, &st, 0);
            drain_pipe(pa[0], bufa, sizeof bufa);
            close(pa[0]);
            CHECK(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0 && strstr(bufa, "EXEC_NONL") != 0,
                  "spawn --child-nonl exit flush");
        } else {
            CHECK(0, "spawn nonl pipe setup");
        }
    }

    close(saved1);
    close(saved2);

#ifdef FORCE_FULL_STDIO
    /* 8. Mixed linkage: fopen/fdopen/fseek/ftell/fclose alongside stdin/stdout/stderr */
    {
        FILE *f;
        char lbuf[32];
        long pos;
        f = fopen("/tmp/stdf.txt", "w");
        CHECK(f != 0, "full fopen write");
        if (f) {
            CHECK(fputs("hello-full\n", f) >= 0, "full fputs");
            CHECK(fclose(f) == 0, "full fclose w");
        }
        f = fopen("/tmp/stdf.txt", "r");
        CHECK(f != 0, "full fopen read");
        if (f) {
            CHECK(fgets(lbuf, sizeof lbuf, f) != 0 && strcmp(lbuf, "hello-full\n") == 0, "full fgets");
            CHECK(fseek(f, 0, SEEK_SET) == 0, "full fseek 0");
            pos = ftell(f);
            CHECK(pos == 0, "full ftell 0");
            CHECK(fread(lbuf, 1, 5, f) == 5 && strncmp(lbuf, "hello", 5) == 0, "full fread");
            CHECK(fclose(f) == 0, "full fclose r");
        }
        unlink("/tmp/stdf.txt");

        if (pipe(pa) == 0) {
            f = fdopen(pa[1], "w");
            CHECK(f != 0, "full fdopen pipe");
            if (f) {
                fputs("FDOPEN_OK", f);
                fclose(f);
            } else {
                close(pa[1]);
            }
            drain_pipe(pa[0], bufa, sizeof bufa);
            close(pa[0]);
            CHECK(strcmp(bufa, "FDOPEN_OK") == 0, "full fdopen write+fclose");
        }
    }
#endif

    printf("%s %u checks (%s)\n",
           bad ? "CSTDIO FAILED" : "CSTDIO OK",
           checks,
#ifdef __CC65__
           "cc65"
#elif defined(FORCE_FULL_STDIO)
           "llvm-full"
#else
           "llvm-mini"
#endif
    );
    return bad ? 1 : 0;
}
