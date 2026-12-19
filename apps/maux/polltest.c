/* polltest: functional and timing checks for SYS_POLL (30), apple2-lab
 * docs/integration/netd-latency.md sec 3. Prints one "POLL <test> ..."
 * line per check and "POLLTEST OK" or "POLLTEST FAIL <test>". */
#include <kstat.h>
#include <maux.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SYS_POLL 30
#define SYS_SLPUNTIL 26

static unsigned long now(void)
{
    struct maux_tickinfo t;
    return maux_tick(&t) == 0 ? t.ticks : 0;
}

/* poll(mask, deadline): >= 0 ready mask (0 = timeout), < 0 = error code */
static int kpoll(unsigned char mask, unsigned long deadline)
{
    unsigned char p[5];
    unsigned r;
    p[0] = mask;
    p[1] = (unsigned char)deadline;
    p[2] = (unsigned char)(deadline >> 8);
    p[3] = (unsigned char)(deadline >> 16);
    p[4] = (unsigned char)(deadline >> 24);
    r = maux_syscall_a(SYS_POLL, p);
    return (r & 0x100) ? -(int)(r & 0xFF) : (int)(r & 0xFF);
}

static void sleep_ticks(unsigned long n)
{
    unsigned long t = now() + n;
    unsigned char p[4];
    p[0] = (unsigned char)t; p[1] = (unsigned char)(t >> 8);
    p[2] = (unsigned char)(t >> 16); p[3] = (unsigned char)(t >> 24);
    maux_syscall(SYS_SLPUNTIL, p);
}

static int fail(const char *t)
{
    printf("POLLTEST FAIL %s\n", t);
    return 1;
}

int main(void)
{
    int a[2], b[2], r;
    unsigned long t0, t1;
    unsigned i;
    char c = 'x';
    pid_t p;

    /* 1. timeout: empty pipe, writer still open */
    if (pipe(a)) return fail("pipe");
    t0 = now();
    r = kpoll(1 << a[0], t0 + 30);
    t1 = now();
    printf("POLL timeout r=%d waited=%lu (want 0, >=30)\n", r, t1 - t0);
    if (r != 0 || t1 - t0 < 30) return fail("timeout");

    /* 2. already ready */
    write(a[1], &c, 1);
    r = kpoll(1 << a[0], 0);
    printf("POLL ready r=%d\n", r);
    if (r != (1 << a[0])) return fail("ready");
    read(a[0], &c, 1);

    /* 3. wake on data written by another process after 20 ticks */
    p = fork();
    if (p == 0) { sleep_ticks(20); write(a[1], &c, 1); _exit(0); }
    t0 = now();
    r = kpoll(1 << a[0], t0 + 300);
    t1 = now();
    printf("POLL wake r=%d waited=%lu (want ~20)\n", r, t1 - t0);
    if (r != (1 << a[0])) return fail("wake");
    read(a[0], &c, 1);
    waitpid(p, 0, 0);

    /* 4. selective mask: data only on the second of two pipes */
    if (pipe(b)) return fail("pipe2");
    write(b[1], &c, 1);
    r = kpoll((1 << a[0]) | (1 << b[0]), 0);
    printf("POLL select r=%d (want %d)\n", r, 1 << b[0]);
    if (r != (1 << b[0])) return fail("select");
    read(b[0], &c, 1);

    /* 5. EOF: the last writer closes */
    close(b[1]);
    r = kpoll(1 << b[0], now() + 60);
    printf("POLL eof r=%d\n", r);
    if (r != (1 << b[0]) || read(b[0], &c, 1) != 0) return fail("eof");
    close(b[0]);

    /* 6. errors: a closed fd and the console tty */
    r = kpoll(1 << b[0], 0);
    printf("POLL closed r=%d\n", r);
    if (r >= 0) return fail("closed");
    r = kpoll(1, 0);
    printf("POLL tty r=%d\n", r);
    if (r >= 0) return fail("tty");

    /* 7. ping-pong through poll, byte-exact */
    if (pipe(b)) return fail("pipe3");
    p = fork();
    if (p == 0) {
        close(a[1]); close(b[0]);
        for (;;) {
            if (kpoll(1 << a[0], 0) == 0 && kpoll(1 << a[0], now() + 600) == 0) break;
            if (read(a[0], &c, 1) != 1) break;
            c = (char)(c + 1);
            write(b[1], &c, 1);
        }
        _exit(0);
    }
    close(a[0]); close(b[1]);
    t0 = now();
    for (i = 0; i < 100; ++i) {
        char out = (char)i, in;
        write(a[1], &out, 1);
        if (kpoll(1 << b[0], now() + 300) != (1 << b[0])) return fail("pingpong-poll");
        if (read(b[0], &in, 1) != 1 || in != (char)(out + 1)) return fail("pingpong-data");
    }
    t1 = now();
    printf("POLL pingpong n=100 ticks=%lu us_per_roundtrip=%lu\n", t1 - t0, (t1 - t0) * 16667UL / 100);
    close(a[1]);
    waitpid(p, 0, 0);
    puts("POLLTEST OK");
    return 0;
}
