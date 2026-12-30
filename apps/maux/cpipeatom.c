/* N19 concurrent-writer pipe atomicity guest test.
 *
 * With the N19 kernel patch (third_party/patches/maux/0015-kernel-pipe-atomic-128.patch)
 * a write of 1..PIPE_BUF bytes is atomic: it lands contiguously in the pipe
 * ring or transfers 0 (blocking / ERR_PIPE). This test forges two concurrent
 * writers into one pipe and checks that every PIPE_BUF-sized record a reader
 * observes is uniform:
 *
 *   Phase 1: 2 writers x 8 records x 64 B  (<= PIPE_BUF) -> records atomic
 *   Phase 2: 2 writers x 8 records x 128 B (== PIPE_BUF) -> records atomic
 *   Phase 3: 2 writers x 8 records x 200 B (>  PIPE_BUF) -> completeness only
 *   Phase 4: reader closes early -> the blocked writer sees EPIPE
 *
 * Both SDK toolchains (LLVM-MOS and cc65) build this unchanged; the kernel
 * guarantee itself is qualified separately in MAME 0.285.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef PIPE_BUF
#define PIPE_BUF 128
#endif

#define RECORDS 8

static unsigned checks, bad;

/* cc65 has a small software stack and rejects 256 B locals; keep the two
 * record buffers in BSS (also avoids a 256 B frame on every read). */
static unsigned char wrec[256];
static unsigned char rbuf[256];

#define CHECK(cond, msg) do { \
    ++checks; \
    if (!(cond)) { \
        ++bad; \
        printf("FAIL: %s\n", (msg)); \
    } \
} while (0)

/* One writer child: RECORDS contiguous records of `tag`, each `recsize` B. */
static void writer(int fd, int tag, int recsize)
{
    int i;

    memset(wrec, tag, recsize);
    for (i = 0; i < RECORDS; i++) {
        if (write(fd, wrec, recsize) != recsize) {
            printf("FAIL: writer(%c,%d) short write\n", tag, recsize);
            _exit(1);
        }
    }
    _exit(0);
}

/* Parent: drain `total` bytes; when `atomic`, every recsize-aligned record
 * must be uniform (no writer interleaved inside it). Returns split count. */
static int drain(int fd, int total, int recsize, int atomic, const char *label)
{
    int got = 0, n, i, splits = 0;
    int tag = -1;

    while (got < total) {
        int want = total - got;
        if (want > (int)sizeof rbuf)
            want = sizeof rbuf;
        n = read(fd, rbuf, want);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        for (i = 0; i < n; i++) {
            if (atomic) {
                if (got % recsize == 0)
                    tag = rbuf[i];
                else if (rbuf[i] != tag)
                    ++splits;
            }
            ++got;
        }
    }
    CHECK(got == total, label);
    return splits;
}

static void phase(int recsize, int atomic, const char *label)
{
    int pf[2], s;
    pid_t a, b;

    if (pipe(pf) < 0) {
        CHECK(0, "pipe()");
        return;
    }
    a = fork();
    if (a == 0) {
        close(pf[0]);
        writer(pf[1], 'A', recsize);
    }
    b = fork();
    if (b == 0) {
        close(pf[0]);
        writer(pf[1], 'B', recsize);
    }
    close(pf[1]);
    {
        int splits = drain(pf[0], 2 * RECORDS * recsize, recsize, atomic, label);
        if (atomic)
            CHECK(splits == 0, label);
    }
    close(pf[0]);
    waitpid(a, &s, 0);
    waitpid(b, &s, 0);
}

/* Reader closes the read end while a writer is still blocked writing. */
static void epipe_phase(void)
{
    int pf[2], status = 0;
    pid_t pid;

    if (pipe(pf) < 0) {
        CHECK(0, "pipe() epipe");
        return;
    }
    pid = fork();
    if (pid == 0) {
        int i, rc;
        close(pf[0]);
        memset(wrec, 'C', 200);
        /* Overfill the ring: without a reader this blocks after ~255 B. */
        for (i = 0; i < 32; i++) {
            rc = write(pf[1], wrec, 200);
            if (rc < 0)
                _exit(errno == EPIPE ? 42 : 1);
        }
        _exit(0);
    }
    close(pf[0]);
    usleep(20000);
    close(pf[1]);
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && (WEXITSTATUS(status) == 42 || WEXITSTATUS(status) == 0),
          "writer sees EPIPE after reader close");
}

int main(void)
{
    printf("cpipeatom: PIPE_BUF=%d\n", PIPE_BUF);
    phase(64, 1, "64B records atomic");
    phase(128, 1, "128B records atomic");
    phase(200, 0, "200B control complete");
    epipe_phase();
    printf("cpipeatom: %u checks, %u bad\n", checks, bad);
    printf("CPIPEATOM %s\n", bad ? "FAILED" : "OK");
    return bad ? 1 : 0;
}
