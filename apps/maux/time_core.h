/* time_core.h -- pure core for /bin/time (A2-1645).
 *
 * The guest passes 60 Hz kernel tick samples; the report is the POSIX
 * `time -p` form (`real`/`user`/`sys` to 0.01 s) or a one-line concise
 * form.  Everything is 32-bit-lane arithmetic so a counter wrap between
 * two samples is just an unsigned subtraction, and the host unit test can
 * force both the 16-bit-lane overflow and the 32-bit wrap.
 */
#ifndef MAUX_TIME_CORE_H
#define MAUX_TIME_CORE_H

#include <stdint.h>

/* Centiseconds elapsed between two 60 Hz tick samples (wrap-safe).
 * (t % 60) * 100 <= 5,900; sec * 100 wraps only past ~497 days. */
static inline uint32_t tc_cs(uint32_t end, uint32_t start)
{
    uint32_t t = (uint32_t)(end - start);

    return (t / 60u) * 100u + (t % 60u) * 100u / 60u;
}

/* "S.CC" (seconds, two decimals) into buf (12 bytes is enough);
 * returns the length written. */
static inline unsigned tc_fmt(uint32_t cs, char *buf)
{
    char tmp[12];
    uint32_t sec = cs / 100u, frac = cs % 100u;
    unsigned n = 0, i;

    if (sec == 0)
        tmp[n++] = '0';
    else
        while (sec) {
            tmp[n++] = (char)('0' + sec % 10u);
            sec /= 10u;
        }
    for (i = n; i > 0; i--)
        buf[n - i] = tmp[i - 1];
    buf[n++] = '.';
    buf[n++] = (char)('0' + frac / 10u);
    buf[n++] = (char)('0' + frac % 10u);
    buf[n] = '\0';
    return n;
}

/* Render the whole report (no trailing newline) into buf; returns the
 * length, or 0 when cap is too small (buf gets an empty string).
 * posix != 0: "real X.XX\nuser X.XX\nsys X.XX";
 * else:        "real X.XX  user X.XX  sys X.XX". */
static inline unsigned tc_render(uint32_t real_cs, uint32_t user_cs, uint32_t sys_cs,
                                 int posix, char *buf, unsigned cap)
{
    char r[12], u[12], s[12];
    unsigned n = 0, i;

    tc_fmt(real_cs, r);
    tc_fmt(user_cs, u);
    tc_fmt(sys_cs, s);
    if (cap == 0)
        return 0;
    buf[0] = '\0';
    /* 5+11 + 6+11 + 5+11 = 49 for the POSIX form; the concise form is
     * shorter.  Build at full length first so a short cap fails cleanly. */
    {
        char out[56];
        unsigned m = 0;
        const char *parts[8];
        unsigned np = 0;

        parts[np++] = "real ";
        parts[np++] = r;
        if (posix) {
            parts[np++] = "\nuser ";
            parts[np++] = u;
            parts[np++] = "\nsys ";
            parts[np++] = s;
        } else {
            parts[np++] = "  user ";
            parts[np++] = u;
            parts[np++] = "  sys ";
            parts[np++] = s;
        }
        for (i = 0; i < np; i++) {
            const char *p = parts[i];
            while (*p)
                out[m++] = *p++;
        }
        out[m] = '\0';
        if (m + 1 > sizeof out || m + 1 > cap)
            return 0;
        for (i = 0; i <= m; i++)
            buf[i] = out[i];
        n = m;
    }
    return n;
}

/* ---- A2-2000: the child-wait loop (pure) ------------------------------
 *
 * time used to wake on every 60 Hz tick to call waitpid(WNOHANG) and
 * maux_kstat_proc; the wrapper's own CPU share stretched a 14.7 s
 * `ls /bin` to ~80 s (A2-1982).  The wrapper now gives the child a
 * write-only pipe fd and blocks on the read end: the kernel reports "no
 * writer left" the moment the child exits.  The poll deadline only
 * resamples the child's billed ticks every TC_SAMPLE_TICKS, so `user`
 * keeps its resolution without a wake per tick.
 *
 * The loop lives here as a pure control flow over injected syscalls, so
 * the host test drives the exact branches with scripted events (exit
 * tick, poll results, a lost tick source, a late reap).  time.c passes
 * the maux syscalls; the MAUX_FDACT_* values are pinned by tc_fdact_dup3
 * and the TC_FDACT_* defines (time.c static-asserts them against the
 * SDK headers). */
#define TC_PIPE_CHILD_FD 3   /* fd the child inherits the pipe write end as */
#define TC_SAMPLE_TICKS  30  /* ~0.5 s between user-tick samples */
#define TC_FDACT_DUP     1   /* == MAUX_FDACT_DUP */
#define TC_FDACT_END     0   /* == MAUX_FDACT_END */

/* Fill out[0..3] with DUP(TC_PIPE_CHILD_FD, wr), END; returns the list
 * length (4), or 0 when wr cannot be a source (the kernel's
 * PRC_FDA_CHECK admits sources and targets 0..7, and pipe fds are >= 3). */
static inline int tc_fdact_dup3(unsigned char wr, unsigned char out[4])
{
    if (wr > 7)
        return 0;
    out[0] = TC_FDACT_DUP;
    out[1] = TC_PIPE_CHILD_FD;
    out[2] = wr;
    out[3] = TC_FDACT_END;
    return 4;
}

struct tc_wait_ops {
    int (*wait_nohang)(int pid, int *st);
    int (*kstat_ticks)(int pid, uint32_t *ticks);
    int (*tick)(uint32_t *now);
    int (*poll_pipe)(int fd, uint32_t deadline);
    int (*wait_block)(int pid, int *st);
};

struct tc_wait_result {
    int st;              /* child exit status when reaped */
    int reaped;          /* 1 = waitpid reported the pid */
    int have_tick;       /* 0 = tick source vanished mid-run */
    uint32_t end_tick;   /* last successful tick count */
    uint32_t user_ticks; /* last sampled child ticks */
    unsigned long polls; /* poll_pipe calls (host regression) */
};

static inline void
tc_wait_child(struct tc_wait_ops *ops, int pid, int fd, uint32_t now,
              struct tc_wait_result *out)
{
    out->st = 0;
    out->reaped = 0;
    out->have_tick = 1;
    out->end_tick = now;
    out->user_ticks = 0;
    out->polls = 0;
    for (;;) {
        int s = 0, pr;
        uint32_t ut;

        pr = ops->wait_nohang(pid, &s);
        if (pr == pid) {
            out->reaped = 1;
            out->st = s;
            return;
        }
        if (pr < 0)
            return;                 /* ECHILD: nothing left to wait for */
        if (ops->kstat_ticks(pid, &ut) == 0)
            out->user_ticks = ut;
        if (ops->tick(&now) != 0) { /* tick source vanished: block */
            out->have_tick = 0;
            if (ops->wait_block(pid, &s) == pid) {
                out->reaped = 1;
                out->st = s;
            }
            return;
        }
        out->end_tick = now;
        (void)ops->poll_pipe(fd, now + TC_SAMPLE_TICKS);
        out->polls++;
    }
}

#endif
