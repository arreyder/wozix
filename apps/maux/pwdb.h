/* pwdb.h -- /etc/passwd for login, su, passwd and chpasswd (A2-893).
 *
 * Lines are name:hash:uid:gid:gecos:dir:shell; '#' lines and blank lines are
 * kept. The SDK's getpwnam cuts the second field at 7 characters, so these
 * read the file themselves. An update takes the lock file /etc/passwd.lock
 * (created with O_EXCL, so one writer at a time), writes the whole new file
 * to /etc/passwd.new and renames it over /etc/passwd: a reader sees the old
 * file or the new one, never half of one. Host tests set PWDB_FILE. */
#ifndef MAUX_PWDB_H
#define MAUX_PWDB_H

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include <maux.h>

#include "pwhash.h"

#ifndef PWDB_FILE
#define PWDB_FILE "/etc/passwd"
#endif
#ifndef PWDB_LOCK
#define PWDB_LOCK PWDB_FILE ".lock"
#define PWDB_NEW  PWDB_FILE ".new"
#endif
#define PWDB_MAX  2000                  /* a file larger than this is refused */

struct pwdb_ent {
    char name[24];
    char hash[PW_FIELD + 3];
    unsigned uid, gid;
    char dir[48];
    char shell[32];
    int hash_at, hash_len;              /* the second field, in pwdb_buf */
};

static char pwdb_buf[PWDB_MAX + 64];
static __attribute__((unused)) int pwdb_len;

/* the file into pwdb_buf: 0, or -1 (-2 when it is too big to be edited) */
static __attribute__((unused)) int pwdb_load(void)
{
    int fd = open(PWDB_FILE, O_RDONLY), n, got;

    pwdb_len = 0;
    if (fd < 0)
        return -1;
    for (n = 0; n < PWDB_MAX; n += got) {
        got = (int)read(fd, pwdb_buf + n, (unsigned)(PWDB_MAX - n));
        if (got <= 0)
            break;
    }
    got = (int)read(fd, pwdb_buf + n, 1);       /* anything beyond? */
    close(fd);
    if (got > 0)
        return -2;
    pwdb_len = n;
    pwdb_buf[n] = 0;
    return 0;
}

static __attribute__((unused)) void pwdb_copy(char *dst, int cap, const char *src, int len)
{
    int i;

    for (i = 0; i < len && i < cap - 1; i++)
        dst[i] = src[i];
    dst[i] = 0;
}

static __attribute__((unused)) unsigned pwdb_num(const char *p, int len)
{
    unsigned v = 0;
    int i;

    for (i = 0; i < len && p[i] >= '0' && p[i] <= '9'; i++)
        v = v * 10 + (unsigned)(p[i] - '0');
    return v;
}

/* The entry on the line at off, or its absence: returns the offset after the
 * line, or -1 at the end of the file. *ok is 0 for a comment or a damaged
 * line (fewer than 7 fields). */
static __attribute__((unused)) int pwdb_line(int off, struct pwdb_ent *e, int *ok)
{
    int f[8], nf = 0, end = off, i;

    while (end < pwdb_len && pwdb_buf[end] != '\n')
        end++;
    *ok = 0;
    if (pwdb_buf[off] != '#' && end > off) {
        f[nf++] = off;
        for (i = off; i < end && nf < 8; i++)
            if (pwdb_buf[i] == ':')
                f[nf++] = i + 1;
        if (nf >= 7) {                  /* field k is f[k]..f[k+1]-1 */
            f[7] = end + 1;                     /* the last field runs to the newline */
            pwdb_copy(e->name, sizeof e->name, pwdb_buf + f[0], f[1] - 1 - f[0]);
            pwdb_copy(e->hash, sizeof e->hash, pwdb_buf + f[1], f[2] - 1 - f[1]);
            e->hash_at = f[1];
            e->hash_len = f[2] - 1 - f[1];
            e->uid = pwdb_num(pwdb_buf + f[2], f[3] - 1 - f[2]);
            e->gid = pwdb_num(pwdb_buf + f[3], f[4] - 1 - f[3]);
            pwdb_copy(e->dir, sizeof e->dir, pwdb_buf + f[5], f[6] - 1 - f[5]);
            pwdb_copy(e->shell, sizeof e->shell, pwdb_buf + f[6], end - f[6]);
            *ok = 1;
        }
    }
    return end >= pwdb_len ? -1 : end + 1;
}

/* the entry named `name` in the loaded file: 0, or -1 */
static __attribute__((unused)) int pwdb_find(const char *name, struct pwdb_ent *e)
{
    int off = 0, ok;

    while (off >= 0 && off < pwdb_len) {
        off = pwdb_line(off, e, &ok);
        if (ok && !strcmp(e->name, name))
            return 0;
    }
    return -1;
}

/* -- the update: lock, whole new file, rename ---------------------------- */

static __attribute__((unused)) int pwdb_lock(void)
{
    int tries, fd;

    for (tries = 0; tries < 5; tries++) {
        fd = open(PWDB_LOCK, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) {
            close(fd);
            return 0;
        }
        if (errno != EEXIST)
            return -1;
        sleep(1);
    }
    return -2;                          /* held, or left behind */
}

static __attribute__((unused)) void pwdb_unlock(void) { unlink(PWDB_LOCK); }

/* Write the loaded buffer to PWDB_NEW and rename it over PWDB_FILE (the
 * caller holds the lock). 0, or -3 when it cannot be written. adduser and
 * deluser rewrite the file through this too (A2-1070). */
static __attribute__((unused)) int pwdb_commit(void)
{
    int fd, n, r = -3;

    fd = open(PWDB_NEW, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        for (n = 0; n < pwdb_len; ) {
            int w = (int)write(fd, pwdb_buf + n, (unsigned)(pwdb_len - n));

            if (w <= 0)
                break;
            n += w;
        }
        if (close(fd) == 0 && n == pwdb_len && rename(PWDB_NEW, PWDB_FILE) == 0)
            r = 0;
        else
            unlink(PWDB_NEW);
    }
    return r;
}

/* Set the second field of `name` to `field` ("" for no password) in the file
 * as it is under the lock. 0, -1 no such user or unreadable, -2 the file or
 * the lock is in the way, -3 it cannot be written. */
static __attribute__((unused)) int pwdb_set_hash(const char *name, const char *field)
{
    struct pwdb_ent e;
    int r, flen = (int)strlen(field);

    r = pwdb_lock();
    if (r)
        return -2;
    r = pwdb_load();
    if (r) {
        pwdb_unlock();
        return r == -2 ? -2 : -1;
    }
    if (pwdb_find(name, &e)) {
        pwdb_unlock();
        return -1;
    }
    if (pwdb_len - e.hash_len + flen > PWDB_MAX + 32) {
        pwdb_unlock();
        return -2;
    }
    memmove(pwdb_buf + e.hash_at + flen, pwdb_buf + e.hash_at + e.hash_len,
            (unsigned)(pwdb_len - e.hash_at - e.hash_len));
    memcpy(pwdb_buf + e.hash_at, field, (unsigned)flen);
    pwdb_len += flen - e.hash_len;
    r = pwdb_commit();
    pwdb_unlock();
    return r;
}

/* -- the terminal --------------------------------------------------------- */

/* Read a line of at most max-1 characters into buf, without its newline,
 * with the terminal's echo off if echo is 0 and fd 0 is a terminal. 0, or
 * -1 at end of file. A line longer than the buffer is cut, not split. */
static __attribute__((unused)) int pw_readline(char *buf, int max, int echo)
{
    struct termios saved, quiet;
    int tty = isatty(0) && tcgetattr(0, &saved) == 0, n = 0, got, prev = 1;
    char c;

    /* The libc reads a line of standard input into a buffer of its own, which
     * would take what a pipe holds for the shell this one starts: read a byte
     * at a time, as it is (maux text, bit 7 set), instead. */
    if (!tty)
        prev = maux_set_binary(0, 1);

    if (tty && !echo) {
        quiet = saved;
        quiet.c_lflag &= (tcflag_t)~ECHO;
        tcsetattr(0, TCSANOW, &quiet);
    }
    for (;;) {
        got = (int)read(0, &c, 1);
        if (got <= 0) {
            if (!n) {
                n = -1;
            }
            break;
        }
        if (!tty)
            c &= 0x7F;
        if (c == '\n' || c == '\r')
            break;
        if (!tty && echo)               /* a pipe: the line is not echoed for us */
            write(1, &c, 1);
        if (n < max - 1)
            buf[n++] = c;
    }
    if (tty && !echo)
        tcsetattr(0, TCSANOW, &saved);
    if (!tty && prev == 0)
        maux_set_binary(0, 0);
    if (n >= 0)
        buf[n] = 0;
    return n < 0 ? -1 : 0;
}

#endif
