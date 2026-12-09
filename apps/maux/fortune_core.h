/* fortune_core.h -- cookie-file parsing and the built-in table (A2-670).
 * Pure C: a %-delimited file (the classic format) is parsed in place, and the
 * built-in table is used when /etc/fortunes is missing or empty.
 */
#ifndef FORTUNE_CORE_H
#define FORTUNE_CORE_H

#include <string.h>

#define FORTUNE_MAX 512

static const char *const fortune_builtin[] = {
    "The 6502 has 56 instructions and one of them is BRK. Use it wisely.",
    "Two hard things: cache invalidation, naming, and off-by-one errors.",
    "My other computer is a 1 MHz 6502 with 128 KiB of RamWorks.",
    "Real programmers count from 0.",
    "A byte saved is a byte earned. Ask any game from 1983.",
    "RAM is cheap. Bank-switched RAM is cheaper than a rewrite.",
    "The Apple IIe: 1983 hardware, 2020s deadlines.",
    "Never trust a checksum you did not compute yourself.",
    "Interrupts: the art of doing one thing while thinking about another.",
    "The serial port is a wire; the protocol is a promise.",
    "If it works on the first try, you have not tested it yet.",
    "A NULL pointer is not a personality.",
    "GOTO is a place, not a journey.",
    "The best optimization is the one you measured.",
    "Your favourite editor will be ported here eventually. Probably.",
    "Be kind to your future self: write the comment.",
    "Assembly is just C with commitment.",
    "The floppy drive still works. The cloud does not.",
    "Sleep is a syscall. Use it.",
    "Every protocol is a state machine in denial.",
};
#define FORTUNE_BUILTIN_N ((int)(sizeof fortune_builtin / sizeof fortune_builtin[0]))

/* Number of cookies in text (a cookie is separated by a line that is exactly
 * "%"). 0 for empty/absent text. */
int fortune_count(const char *text, int len)
{
    int i = 0, n = 0, in = 0;

    if (!text || len <= 0)
        return 0;
    while (i < len) {
        int eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        if (eol - i == 1 && text[i] == '%') {
            if (in)
                n++;                    /* a separator only ends a real cookie */
            in = 0;
        } else if (!in) {
            /* a non-empty line starts a cookie (blank leading lines are skipped) */
            int j = i;
            while (j < eol && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r'))
                j++;
            if (j < eol)
                in = 1;
        }
        i = eol + 1;
    }
    if (in)
        n++;                            /* the last cookie has no trailing % */
    return n;
}

/* Copy cookie `index` (0-based) without its trailing newline. Returns the
 * stored length, or -1 when the index is out of range or it does not fit. */
int fortune_get(const char *text, int len, int index, char *out, int cap)
{
    int i = 0, cur = -1, at = 0, started = 0;

    if (!text || !out || cap < 2 || len <= 0 || index < 0)
        return -1;
    out[0] = '\0';
    while (i < len) {
        int eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        if (eol - i == 1 && text[i] == '%') {
            if (started && cur == index)
                break;                  /* the cookie we wanted just ended */
            i = eol + 1;
            started = 0;                /* cur advances when the NEXT cookie starts */
            continue;
        }
        {
            int j = i;
            while (j < eol && (text[j] == ' ' || text[j] == '\t' || text[j] == '\r'))
                j++;
            if (j < eol) {
                if (!started) {
                    cur++;
                    started = 1;
                }
                if (cur == index) {
                    int k;
                    for (k = j; k < eol; k++) {
                        if (at + 1 >= cap)
                            return -1;
                        out[at++] = text[k];
                    }
                    if (at + 1 < cap)
                        out[at++] = '\n';
                }
            }
        }
        i = eol + 1;
    }
    if (!started || cur != index) {
        if (at == 0)
            return -1;
    }
    if (at > 0 && out[at - 1] == '\n')
        at--;                           /* the caller prints the newline */
    out[at] = '\0';
    return at;
}

/* A deterministic choice from a seed (the tool mixes SYS_TICK with the pid). */
int fortune_pick(unsigned long seed, int n)
{
    if (n <= 0)
        return 0;
    return (int)((seed % (unsigned long)n));
}

#endif /* FORTUNE_CORE_H */
