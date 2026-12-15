/* userdb_core.h -- /etc/passwd editing for adduser/deluser (A2-1070).
 *
 * Builds on pwdb.h, so the same lock, whole-file rewrite and rename as
 * passwd/chpasswd: comments, damaged lines and field layout survive an
 * edit. The host tests define PWDB_FILE/PWDB_LOCK/PWDB_NEW to a scratch
 * directory and drive this code directly.
 */
#ifndef USERDB_CORE_H
#define USERDB_CORE_H

#include "pwdb.h"

#define UDB_UID_MIN 1000
#define UDB_UID_MAX 60000

/* A name is 1..16 characters, lower case, [a-z_][a-z0-9_-]*. The console
 * and ProDOS are case-insensitive, so lower case avoids two names that look
 * the same on the card. */
static inline int udb_valid_name(const char *n)
{
    int i;

    if (!n || !n[0])
        return 0;
    for (i = 0; n[i]; i++) {
        char c = n[i];

        if (i >= 16)
            return 0;
        if (i == 0) {
            if (!((c >= 'a' && c <= 'z') || c == '_'))
                return 0;
        } else if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                     c == '_' || c == '-')) {
            return 0;
        }
    }
    return 1;
}

/* 1 when the loaded file already uses this uid. */
static inline int udb_uid_used(unsigned uid)
{
    struct pwdb_ent e;
    int off = 0, ok;

    while (off >= 0 && off < pwdb_len) {
        off = pwdb_line(off, &e, &ok);
        if (ok && e.uid == uid)
            return 1;
    }
    return 0;
}

/* The first free uid at or above UDB_UID_MIN, or 0 when there is none. */
static inline unsigned udb_next_uid(void)
{
    struct pwdb_ent e;
    unsigned max = UDB_UID_MIN - 1;
    int off = 0, ok;

    while (off >= 0 && off < pwdb_len) {
        off = pwdb_line(off, &e, &ok);
        if (ok && e.uid > max)
            max = e.uid;
    }
    return max >= UDB_UID_MAX ? 0 : max + 1;
}

/* Append one complete line (with its newline) to the loaded buffer, adding a
 * newline first when the file does not end with one. 0, or -1 when it does
 * not fit. */
static inline int udb_insert(const char *line)
{
    unsigned n = (unsigned)strlen(line);

    if (!n)
        return -1;
    if (pwdb_len + (int)n + 2 > PWDB_MAX)
        return -1;
    if (pwdb_len > 0 && pwdb_buf[pwdb_len - 1] != '\n')
        pwdb_buf[pwdb_len++] = '\n';
    memcpy(pwdb_buf + pwdb_len, line, n);
    pwdb_len += (int)n;
    if (pwdb_buf[pwdb_len - 1] != '\n')
        pwdb_buf[pwdb_len++] = '\n';
    pwdb_buf[pwdb_len] = 0;
    return 0;
}

/* Remove the line holding entry e from the loaded buffer. */
static inline void udb_remove(const struct pwdb_ent *e)
{
    int start = e->hash_at, end = e->hash_at;

    while (start > 0 && pwdb_buf[start - 1] != '\n')
        start--;
    while (end < pwdb_len && pwdb_buf[end] != '\n')
        end++;
    if (end < pwdb_len)
        end++;
    memmove(pwdb_buf + start, pwdb_buf + end, (unsigned)(pwdb_len - end));
    pwdb_len -= end - start;
    pwdb_buf[pwdb_len] = 0;
}

/* Bounded appenders for udb_line. */
static inline int udb_cat(char *out, unsigned *n, unsigned cap, const char *s)
{
    while (*s) {
        if (*n + 1 >= cap)
            return -1;
        out[(*n)++] = *s++;
    }
    out[*n] = 0;
    return 0;
}

static inline int udb_cat_u(char *out, unsigned *n, unsigned cap, unsigned v)
{
    char b[12];
    int i = 0;

    if (v == 0)
        b[i++] = '0';
    while (v) {
        b[i++] = (char)('0' + (int)(v % 10));
        v /= 10;
    }
    while (i > 0) {
        if (*n + 1 >= cap)
            return -1;
        out[(*n)++] = b[--i];
    }
    out[*n] = 0;
    return 0;
}

/* Build "name:hash:uid:gid:gecos:dir:shell\n". Returns the length, or -1
 * when it does not fit. */
static inline int udb_line(char *out, unsigned cap, const char *name,
                           const char *hash, unsigned uid, unsigned gid,
                           const char *gecos, const char *dir, const char *shell)
{
    unsigned n = 0;

    if (udb_cat(out, &n, cap, name) || udb_cat(out, &n, cap, ":") ||
        udb_cat(out, &n, cap, hash) || udb_cat(out, &n, cap, ":") ||
        udb_cat_u(out, &n, cap, uid) || udb_cat(out, &n, cap, ":") ||
        udb_cat_u(out, &n, cap, gid) || udb_cat(out, &n, cap, ":") ||
        udb_cat(out, &n, cap, gecos) || udb_cat(out, &n, cap, ":") ||
        udb_cat(out, &n, cap, dir) || udb_cat(out, &n, cap, ":") ||
        udb_cat(out, &n, cap, shell) || udb_cat(out, &n, cap, "\n"))
        return -1;
    return (int)n;
}

#endif /* USERDB_CORE_H */
