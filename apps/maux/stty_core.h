/* stty_core.h -- stty's argument rules and register arithmetic (A2-876),
 * pure so they run in host tests. */
#ifndef MAUX_STTY_CORE_H
#define MAUX_STTY_CORE_H

#include "ssc_core.h"

/* SYS_TTYMODE bits */
#define ST_ICANON 1
#define ST_ECHO   2
#define ST_OPOST  4
#define ST_ALL    (ST_ICANON | ST_ECHO | ST_OPOST)

struct stty_req {
    unsigned char serial;       /* -f /dev/ttya0 named the target */
    unsigned char force;        /* -F: reprogram a line netd holds */
    unsigned char slot;         /* -s, or 0 to look for the card */
    unsigned char set, clr;     /* console mode bits */
    unsigned char have_code, code;
    unsigned char have_frame;
    struct ssc_line frame;      /* bits, parity, stop */
};

static int st_same(const char *a, const char *b)   /* b is lower case */
{
    for (; *a && *b; a++, b++) {
        char c = *a;

        if (c >= 'A' && c <= 'Z')
            c |= 0x20;
        if (c != *b)
            return 0;
    }
    return !*a && !*b;
}

static int st_digits(const char *s)
{
    if (!*s)
        return 0;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return 0;
    return 1;
}

/* NULL on success, else what is wrong. argv[0] is skipped. */
static const char *stty_parse(int argc, char **argv, struct stty_req *r)
{
    static const struct {
        const char *word;
        unsigned char set, clr;
    } verbs[] = {
        { "raw",    0,         ST_ICANON },
        { "-raw",   ST_ICANON, 0 },
        { "cooked", ST_ICANON, 0 },
        { "echo",   ST_ECHO,   0 },
        { "-echo",  0,         ST_ECHO },
        { "opost",  ST_OPOST,  0 },
        { "-opost", 0,         ST_OPOST },
        { "sane",   ST_ALL,    0 }
    };
    int i, v, code;
    unsigned char u = 0;

    for (; u < sizeof *r; u++)
        ((unsigned char *)r)[u] = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];

        if (a[0] == '-' && a[1] == 'f' && !a[2]) {
            if (++i >= argc || !st_same(argv[i], "/dev/ttya0"))
                return "-f takes /dev/ttya0";
            r->serial = 1;
            continue;
        }
        if (a[0] == '-' && a[1] == 'F' && !a[2]) {
            r->force = 1;
            continue;
        }
        if (a[0] == '-' && a[1] == 's' && !a[2]) {
            if (++i >= argc || argv[i][0] < '1' || argv[i][0] > '7' ||
                argv[i][1])
                return "-s takes a slot, 1 to 7";
            r->slot = (unsigned char)(argv[i][0] - '0');
            continue;
        }
        for (v = 0; v < (int)(sizeof verbs / sizeof verbs[0]); v++)
            if (st_same(a, verbs[v].word))
                break;
        if (v < (int)(sizeof verbs / sizeof verbs[0])) {
            r->set = (unsigned char)((r->set & ~verbs[v].clr) | verbs[v].set);
            r->clr = (unsigned char)((r->clr & ~verbs[v].set) | verbs[v].clr);
            continue;
        }
        if (st_digits(a)) {
            code = ssc_baud_code(a);
            if (code < 0)
                return "unsupported baud rate";
            r->have_code = 1;
            r->code = (unsigned char)code;
            continue;
        }
        if (!ssc_framing(a, &r->frame)) {
            r->have_frame = 1;
            continue;
        }
        return "unknown argument";
    }
    /* the line is raw by nature: `raw` is all that can be said about it */
    if (r->serial) {
        if (r->set || (r->clr & ~ST_ICANON))
            return "/dev/ttya0 is always raw: no console modes";
        r->clr = 0;
    }
    return 0;
}

/* New command and control from the old ones and a request. */
static void stty_registers(const struct stty_req *r, unsigned char command,
                           unsigned char control, unsigned char *new_command,
                           unsigned char *new_control)
{
    struct ssc_line l;
    unsigned char code, low;

    ssc_decode(command, control, &l);
    /* no baud generator selected: the card was never set up */
    code = (control & SSC_CTL_BRG) ? (control & 0x0F) : 14;   /* 9600 */
    if (r->have_code)
        code = r->code;
    if (r->have_frame) {
        l.bits = r->frame.bits;
        l.parity = r->frame.parity;
        l.stop = r->frame.stop;
    }
    /* Keep the current low bits, but RX IRQ always ends up on (the
     * kernel's interrupt mode, A2-1252); a never-programmed card gets
     * the same kernel-mode default. */
    low = (command & SSC_CMD_DTR) ? (unsigned char)((command & 0x1F) & ~SSC_CMD_IRD)
                                  : SSC_CMD_IRQ_ON;
    *new_control = ssc_control(&l, code);
    *new_command = ssc_command(&l, low);
}

#endif
