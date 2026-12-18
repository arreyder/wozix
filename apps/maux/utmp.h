/* utmp.h -- the login records getty writes and who and w read (A2-876).
 *
 * One 32-byte record per terminal line, encoded byte by byte so host tests
 * and the 6502 agree on it. The file is small and rewritten whole; a line
 * has one getty, so there is no locking. A record whose process has gone
 * (getty killed) is for readers to drop: see utmp_alive in who and w. */
#ifndef MAUX_UTMP_H
#define MAUX_UTMP_H

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define UT_SIZE   32
#define UT_MAX    8
#define UT_MAGIC  0xA2
#define UT_USER   1
#define UT_LINE   10
#define UT_NAME   12

/* /var/run is on the read-only ProDOS volume on a ProDOS-root card, so the
 * Minix mount is the second place (netd keeps its state the same way). */
#ifndef UTMP_PATH0                      /* host tests use their own */
#define UTMP_PATH0 "/var/run/utmp"
#define UTMP_PATH1 "/mnt/MINIX/var/run/utmp"
#endif
static const char *const utmp_paths[2] = { UTMP_PATH0, UTMP_PATH1 };

struct utmp_ent {
    unsigned char type;             /* 0 = free, UT_USER */
    unsigned char pid;              /* the session's shell */
    unsigned char getty;            /* the getty that wrote the record */
    char line[UT_LINE];             /* "ttya0", NUL padded */
    char user[UT_NAME];
    unsigned long login;            /* seconds since 1970; 0 = no clock */
    unsigned char nomsg;            /* mesg n: write and wall leave it alone (A2-896) */
};

static __attribute__((unused)) void ut_encode(const struct utmp_ent *e, unsigned char *r)
{
    unsigned char i;

    memset(r, 0, UT_SIZE);
    r[0] = UT_MAGIC;
    r[1] = e->type;
    r[2] = e->pid;
    r[3] = e->getty;
    memcpy(r + 4, e->line, UT_LINE);
    memcpy(r + 4 + UT_LINE, e->user, UT_NAME);
    for (i = 0; i < 4; i++)
        r[26 + i] = (unsigned char)(e->login >> (8 * i));
    r[30] = e->nomsg;
}

/* 0 for a record that holds a session, -1 for anything else. */
static __attribute__((unused)) int ut_decode(const unsigned char *r, struct utmp_ent *e)
{
    if (r[0] != UT_MAGIC || r[1] != UT_USER)
        return -1;
    e->type = r[1];
    e->pid = r[2];
    e->getty = r[3];
    memcpy(e->line, r + 4, UT_LINE);
    memcpy(e->user, r + 4 + UT_LINE, UT_NAME);
    e->line[UT_LINE - 1] = 0;
    e->user[UT_NAME - 1] = 0;
    e->login = (unsigned long)r[26] | ((unsigned long)r[27] << 8) |
               ((unsigned long)r[28] << 16) | ((unsigned long)r[29] << 24);
    e->nomsg = r[30] == 1;
    return 0;
}

/* The records in `path`, at most max. 0 for an empty or unreadable file;
 * -1 only when it cannot be opened. A short tail is ignored. */
static __attribute__((noinline, unused)) int ut_read(const char *path, struct utmp_ent *out, int max)
{
    unsigned char r[UT_SIZE];
    int fd = open(path, O_RDONLY);
    int n = 0, got, have;

    if (fd < 0)
        return -1;
    for (;;) {
        for (have = 0; have < UT_SIZE; have += got) {
            got = (int)read(fd, r + have, (unsigned)(UT_SIZE - have));
            if (got <= 0)
                break;
        }
        if (have < UT_SIZE || n >= max)
            break;
        if (!ut_decode(r, &out[n]))
            n++;
    }
    close(fd);
    return n;
}

/* The records of the first utmp that has any: 0 if the files are empty,
 * -1 if there is none.  (Marked unused: the writers -- mshwrap, getty,
 * inetd, login -- include this header and never read.) */
static __attribute__((noinline, unused)) int ut_read_any(struct utmp_ent *out, int max)
{
    int i, n, found = -1;

    for (i = 0; i < 2; i++) {
        n = ut_read(utmp_paths[i], out, max);
        if (n > 0)
            return n;
        if (!n)
            found = 0;
    }
    return found;
}

/* Replace the record for `line` with *e, or drop it when e is NULL. */
static __attribute__((unused)) int ut_update(const char *path, const char *line,
                     const struct utmp_ent *e)
{
    static struct utmp_ent all[UT_MAX];
    unsigned char r[UT_SIZE];
    int n, i, fd, rc = 0;

    n = ut_read(path, all, UT_MAX);
    if (n < 0)
        n = 0;
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return -1;
    for (i = 0; i < n; i++) {
        if (!strncmp(all[i].line, line, UT_LINE))
            continue;
        ut_encode(&all[i], r);
        if (write(fd, r, UT_SIZE) != UT_SIZE)
            rc = -1;
    }
    if (e) {
        ut_encode(e, r);
        if (write(fd, r, UT_SIZE) != UT_SIZE)
            rc = -1;
    }
    close(fd);
    return rc;
}

/* A2-1616: the compact pair for a writer with a tiny $BE00 budget (inetd
 * has ~1.6 KB of soft-stack room for its whole image, which the read-all
 * rewrite machinery would eat).  ut_append adds one record; ut_drop
 * zeroes the matching line's record in place -- ut_decode skips a zeroed
 * record and the next full rewrite (ut_update) compacts it away -- so
 * neither needs ut_read/ut_update.  Both keep the file a whole number of
 * 32-byte records, so every other reader stays compatible. */
static __attribute__((unused)) const char *ut_append(const struct utmp_ent *e)
{
    unsigned char r[UT_SIZE];
    int i, fd;

    ut_encode(e, r);
    for (i = 0; i < 2; i++) {
        fd = open(utmp_paths[i], O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (fd < 0)
            continue;
        if (write(fd, r, UT_SIZE) == UT_SIZE) {
            close(fd);
            return utmp_paths[i];
        }
        close(fd);
    }
    return 0;
}

/* 1 when the line's record was zeroed, 0 when there was no such record. */
static __attribute__((unused)) int ut_drop(const char *path, const char *line)
{
    unsigned char r[UT_SIZE];
    unsigned char zero[UT_SIZE];
    int fd = open(path, O_RDWR);
    int n = 0;

    if (fd < 0)
        return 0;
    memset(zero, 0, sizeof zero);
    while (read(fd, r, UT_SIZE) == UT_SIZE) {
        if (strncmp((const char *)(r + 4), line, UT_LINE))
            continue;
        if (lseek(fd, -(int)UT_SIZE, SEEK_CUR) < 0 ||
            write(fd, zero, UT_SIZE) != UT_SIZE)
            break;
        n = 1;
        break;
    }
    close(fd);
    return n;
}

/* A2-1616: the utmp line name for a kernel PTY slave -- the inetd telnet
 * sessions -- "ptys" + the pair number pty_open_any() returned.  buf is
 * UT_LINE bytes; an out-of-range pair yields just "ptys". */
static __attribute__((unused)) void ut_pty_line(char *buf, int idx)
{
    buf[0] = 'p';
    buf[1] = 't';
    buf[2] = 'y';
    buf[3] = 's';
    buf[4] = 0;
    if (idx >= 0 && idx <= 9) {
        buf[4] = (char)('0' + idx);
        buf[5] = 0;
    }
}

/* getty's write: the first path that takes it. Returns that path, so the
 * record is removed from where it went, or NULL. */
static __attribute__((unused)) const char *ut_write(const struct utmp_ent *e)
{
    int i;

    for (i = 0; i < 2; i++)
        if (!ut_update(utmp_paths[i], e->line, e))
            return utmp_paths[i];
    return 0;
}

#endif
