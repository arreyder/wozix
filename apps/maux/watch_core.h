/* watch_core.h -- interval parsing and shell-wrap detection for watch
 * (A2-1070, A2-1616). No SDK calls.
 *
 * The interval is decimal seconds with at most one fractional digit, from
 * 0.1 to 3600 (usleep takes an unsigned long: 3600 s is 3.6e9 us, inside
 * the 32-bit range). No float, so "-n 0.5" becomes 500000 us exactly.
 *
 * A2-1616: a command that contains a shell metacharacter is run through
 * /bin/msh -c "<joined arguments>" so pipelines, redirections and
 * expansions work; -x forces the direct exec.  The metacharacter set is
 * the shell's parsing characters only -- '#' and '!' are literal inside a
 * command word, so `watch grep '#' file` still execs directly.
 */
#ifndef WATCH_CORE_H
#define WATCH_CORE_H

#include <string.h>

#define WT_MAX_SECS 3600
#define WT_CMD_MAX  256

/* 0 and *us on success, -1 on anything else (empty, sign, two fractional
 * digits, a value over WT_MAX_SECS, trailing junk). */
static inline int wt_interval(const char *s, unsigned long *us)
{
    unsigned long secs = 0, tenths = 0;
    int i = 0, have = 0;

    if (!s || !s[0])
        return -1;
    while (s[i] >= '0' && s[i] <= '9') {
        secs = secs * 10 + (unsigned long)(s[i] - '0');
        have = 1;
        i++;
        if (secs > WT_MAX_SECS)
            return -1;
    }
    if (s[i] == '.') {
        i++;
        if (s[i] < '0' || s[i] > '9')
            return -1;
        tenths = (unsigned long)(s[i] - '0');
        have = 1;
        i++;
    }
    if (!have || s[i] || (secs == 0 && tenths == 0))
        return -1;
    if (secs > WT_MAX_SECS || (secs == WT_MAX_SECS && tenths))
        return -1;
    *us = secs * 1000000UL + tenths * 100000UL;
    return 0;
}

/* 1 when s holds a shell metacharacter (the parsing characters the shell
 * would act on: | & ; < > $ ` \ " ' ( ) { } * ? [ ] ~ or a line end). */
static inline int wt_needs_shell(const char *s)
{
    static const char meta[] = "|&;<>$`\\\"'(){}*?[]~";

    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;

        if (c == '\n' || c == '\r')
            return 1;
        if (strchr(meta, (int)c))
            return 1;
    }
    return 0;
}

/* 1 when any of the n arguments needs a shell. */
static inline int wt_needs_shell_argv(char *const *av, int n)
{
    int i;

    for (i = 0; i < n; ++i)
        if (av[i] && wt_needs_shell(av[i]))
            return 1;
    return 0;
}

/* Join n arguments with single spaces into out (NUL-terminated). 0, or -1
 * when they do not fit: a too-long command is an error, never a silently
 * truncated line. */
static inline int wt_join(char *out, unsigned cap, char *const *av, int n)
{
    unsigned used = 0;
    int i;

    for (i = 0; i < n; ++i) {
        const char *a = av[i];

        if (i) {
            if (used + 1 >= cap)
                return -1;
            out[used++] = ' ';
        }
        while (*a) {
            if (used + 1 >= cap)
                return -1;
            out[used++] = *a++;
        }
    }
    if (used >= cap)
        return -1;
    out[used] = 0;
    return 0;
}

#endif /* WATCH_CORE_H */
