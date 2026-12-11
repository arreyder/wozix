/* who_core.h -- what who and w compute (A2-876), pure so it runs in host
 * tests. */
#ifndef MAUX_WHO_CORE_H
#define MAUX_WHO_CORE_H

#define WC_MAX 48               /* the kernel's PCB table */

struct wc_proc {
    unsigned char slot;         /* PCB slot, for the command name */
    unsigned char pid, parent;
    unsigned long cpu;          /* 60 Hz ticks */
};

/* Is a live process numbered pid in the table? */
static int wc_alive(const struct wc_proc *p, int n, unsigned char pid)
{
    int i;

    for (i = 0; i < n; i++)
        if (p[i].pid == pid)
            return i + 1;
    return 0;
}

/* For the session whose shell is `shell`: the CPU of the shell and all its
 * descendants, and the index of what it is running -- the deepest one, the
 * highest pid on a tie -- or -1 if the shell is gone. */
static int wc_session(const struct wc_proc *p, int n, unsigned char shell,
                      unsigned long *cpu)
{
    int i, best = -1, best_depth = -1;

    *cpu = 0;
    for (i = 0; i < n; i++) {
        int at = i, depth = 0;

        while (p[at].pid != shell && depth < n) {
            int up = wc_alive(p, n, p[at].parent);

            if (!up || up - 1 == at)
                break;
            at = up - 1;
            depth++;
        }
        if (p[at].pid != shell)
            continue;
        *cpu += p[i].cpu;
        if (depth > best_depth ||
            (depth == best_depth && p[i].pid > p[best].pid)) {
            best = i;
            best_depth = depth;
        }
    }
    return best;
}

static char *wc_num(char *o, unsigned long v)
{
    char d[11];
    int i = 0;

    do {
        d[i++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (i)
        *o++ = d[--i];
    *o = 0;
    return o;
}

static char *wc_two(char *o, unsigned v)
{
    *o++ = (char)('0' + v / 10 % 10);
    *o++ = (char)('0' + v % 10);
    *o = 0;
    return o;
}

/* Seconds since 1970 (ProDOS keeps local time) -> "HH:MM"; 0 -> "--:--". */
static void wc_clock(unsigned long t, char out[6])
{
    unsigned minutes;

    if (!t) {
        out[0] = out[1] = out[3] = out[4] = '-';
        out[2] = ':';
        out[5] = 0;
        return;
    }
    minutes = (unsigned)((t % 86400UL) / 60);
    wc_two(out, minutes / 60);
    out[2] = ':';
    wc_two(out + 3, minutes % 60);
}

/* A length of time: "1d 2:03", "2:03", "7 min". out holds 20. */
static void wc_span(unsigned long secs, char *out)
{
    unsigned long minutes = secs / 60, hours = minutes / 60;

    if (hours >= 24) {
        out = wc_num(out, hours / 24);
        *out++ = 'd';
        *out++ = ' ';
        hours %= 24;
    }
    if (hours || minutes >= 1440) {
        out = wc_num(out, hours);
        *out++ = ':';
        wc_two(out, (unsigned)(minutes % 60));
    } else {
        out = wc_num(out, minutes);
        *out++ = ' ';
        *out++ = 'm';
        *out++ = 'i';
        *out++ = 'n';
        *out = 0;
    }
}

#endif
