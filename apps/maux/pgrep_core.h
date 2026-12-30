/* pgrep_core.h -- matching for pgrep/pkill (A2-1070).
 *
 * No SDK calls: the host tests drive the exact code the target runs. The
 * command string comes from maux_pstat_cmd(), which joins argv or falls back
 * to the spawn pathname tag; the process name is its first token, without a
 * directory. Matching is case-sensitive: the SDK decodes ProDOS names to
 * lower case and maux paths are lower case.
 */
#ifndef PGREP_CORE_H
#define PGREP_CORE_H

#include <string.h>

#define PG_NAME_MAX 64
#define PG_SIG_MAX  15                 /* SYS_KILL's range on maux (NSIG - 1) */

/* The process name in a command line: the first token, after its last '/'. */
static inline void pg_name(const char *cmd, char *out, unsigned cap)
{
    unsigned i = 0, end, start = 0;

    if (!cap)
        return;
    out[0] = 0;
    if (!cmd)
        return;
    while (cmd[i] && cmd[i] != ' ' && cmd[i] != '\t')
        i++;
    end = i;
    for (i = 0; i < end; i++)
        if (cmd[i] == '/')
            start = i + 1;
    for (i = 0; i < cap - 1 && start + i < end; i++)
        out[i] = cmd[start + i];
    out[i] = 0;
}

/* 1 when text matches pattern: the whole string with xflag, a substring
 * without. An empty pattern matches nothing (a pattern is required). */
static inline int pg_match(const char *text, const char *pat, int xflag)
{
    unsigned i, j;

    if (!text || !pat || !pat[0])
        return 0;
    if (xflag)
        return strcmp(text, pat) == 0;
    for (i = 0; text[i]; i++) {
        if (text[i] != pat[0])    /* A2-1792: skip the inner scan cheaply */
            continue;
        for (j = 0; pat[j] && text[i + j] == pat[j]; j++)
            ;
        if (!pat[j])
            return 1;
    }
    return 0;
}

/* Signal number from a -<sig> argument: a name with or without "SIG"
 * (HUP..TERM as in <signal.h>) or a decimal 0..15 (0 = existence check).
 * -1 for anything else. */
static inline int pg_sig(const char *s)
{
    static const struct {
        const char *name;
        int value;
    } tab[] = {
        { "HUP", 1 }, { "INT", 2 }, { "QUIT", 3 }, { "KILL", 9 },
        { "USR1", 10 }, { "SEGV", 11 }, { "USR2", 12 }, { "PIPE", 13 },
        { "TSTP", 14 }, { "TERM", 15 },
    };
    unsigned i, v = 0;

    if (!s || !s[0])
        return -1;
    if (s[0] == 'S' && s[1] == 'I' && s[2] == 'G')
        s += 3;
    if (s[0] >= '0' && s[0] <= '9') {
        for (i = 0; s[i]; i++) {
            if (s[i] < '0' || s[i] > '9')
                return -1;
            v = v * 10 + (unsigned)(s[i] - '0');
        }
        return v <= PG_SIG_MAX ? (int)v : -1;
    }
    for (i = 0; i < sizeof tab / sizeof tab[0]; i++)
        if (!strcmp(s, tab[i].name))
            return tab[i].value;
    return -1;
}

#endif /* PGREP_CORE_H */
