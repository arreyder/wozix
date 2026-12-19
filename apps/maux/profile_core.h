/* profile_core.h -- /etc/profile assignment parser for the msh wrapper
 * (A2-1814, P2-a2e0-PS1-PROMPT).
 *
 * The console/serial/telnet wrapper (/bin/msh = apps/maux/mshwrap.c)
 * sources /etc/profile before it spawns /bin/msh.real, so the image sets
 * the interactive prompt with
 *
 *     PS1="a2e0$ "
 *
 * Recognised: blank lines, leading-whitespace+ '#' comments, an optional
 * "export " prefix and KEY=VALUE assignments whose key is a shell
 * identifier ([A-Za-z_][A-Za-z0-9_]*).  One layer of matching single or
 * double quotes is stripped; an unquoted value ends at a ' #' comment
 * and is trimmed, a quoted value ends at its closing quote (anything
 * after it, e.g. a comment, is ignored).  No parameter expansion and no
 * escape sequences -- the wrapper is not a shell, the file is data.
 * Keys/values are truncated into the caller's buffers, never overflowed.
 *
 * Pure C, no I/O: the caller feeds one line at a time.
 */
#ifndef PROFILE_CORE_H
#define PROFILE_CORE_H

#include <string.h>

static int pf__space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static int pf__ident0(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static int pf__ident(char c)
{
    return pf__ident0(c) || (c >= '0' && c <= '9');
}

/* Parse one line (len bytes, no NUL required).  On a recognised
 * assignment copy the key and value NUL-terminated into kout/vout
 * (capacities kcap/vcap, truncating) and return 1; otherwise return 0
 * and leave the buffers untouched. */
static int pf_parse_line(const char *line, int len, char *kout, int kcap,
                         char *vout, int vcap)
{
    int i = 0, k = 0, n = 0;

    if (kcap < 1 || vcap < 1)
        return 0;
    while (i < len && pf__space(line[i]))
        ++i;
    if (i >= len || line[i] == '#')
        return 0;
    if (i + 6 <= len && !memcmp(line + i, "export", 6) &&
        (i + 6 == len || pf__space(line[i + 6])))
        i += 6;
    while (i < len && pf__space(line[i]))
        ++i;
    if (i >= len || !pf__ident0(line[i]))
        return 0;
    while (i < len && pf__ident(line[i])) {
        if (k < kcap - 1)
            kout[k++] = line[i];
        ++i;
    }
    while (i < len && pf__space(line[i]))
        ++i;
    if (i >= len || line[i] != '=')
        return 0;
    ++i;
    while (i < len && pf__space(line[i]))
        ++i;
    if (i < len && (line[i] == '"' || line[i] == '\'')) {
        char q = line[i++];

        while (i < len && line[i] != q) {
            if (n < vcap - 1)
                vout[n++] = line[i];
            ++i;
        }
        /* a missing closing quote takes the rest of the line */
    } else {
        int end = len, j;

        for (j = i; j < end; ++j)
            if (line[j] == '#' &&
                (j == i || line[j - 1] == ' ' || line[j - 1] == '\t')) {
                end = j;
                break;
            }
        while (end > i && pf__space(line[end - 1]))
            --end;
        for (; i < end; ++i)
            if (n < vcap - 1)
                vout[n++] = line[i];
    }
    kout[k] = 0;
    vout[n] = 0;
    return 1;
}

#endif /* PROFILE_CORE_H */
