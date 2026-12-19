/* a2mux_session.h -- pure detach/reattach session core for a2mux
 * Phase 2 (A2-1575), so the whole rendezvous/listing/handshake logic
 * runs in host tests with no PTY, poll or spawn.
 *
 * A detached session is a background a2mux *server* that owns the
 * child window PTYs. It publishes a one-line ASCII record under
 * /var/run/a2mux/<name>:
 *
 *   A2MUX1 <name> <pid> <pair> <nwin> <attached>\n
 *
 * name     1..15 chars of [A-Za-z0-9_.-]
 * pid      the server's process id (display; liveness is the pair probe)
 * pair     the control PTY pair number 0..PTY_PAIRS-1 the server holds
 *          (slave) and an attaching client opens (master /dev/ptym<pair>)
 * nwin     live windows
 * attached 'A' when a client holds the control master, else 'D'
 *
 * The control channel is a kernel PTY pair because Wozix has no
 * mkfifo/mknod or Unix-domain sockets and only four pairs exist; the
 * server keeps one and the windows get the rest (see a2mux.c). A
 * client announces itself with A2MUX_ATTACH_MAGIC so the server can
 * replay the active window's redraw tail before any keystroke; the
 * matcher below is a byte-at-a-time DFA a mismatch falls back from,
 * because a terminal can have typeahead in flight.
 *
 * This header owns only decisions: record encode/decode, name
 * validation, the handshake DFA, and the record's path. The guest
 * owns files, pty_open, poll and processes. */
#ifndef MAUX_A2MUX_SESSION_H
#define MAUX_A2MUX_SESSION_H

#include <string.h>

/* The rendezvous lives directly in a directory the image already stages
 * (/var/run), as /var/run/a2mux-<name>.  A subdirectory is not used:
 * the guest mkdir() is a ProDOS MLI call that does not create Minix
 * subdirectories (A2-1585; netd.c's ensure_run_dir notes the same), so
 * /var/run/a2mux could never be created at runtime.  Plain files in
 * /var/run work (netd writes its state there), and the boot clears
 * /var/run's contents, which prunes stale a2mux-* records for free. */
#ifndef A2MUX_SESS_DIR
#define A2MUX_SESS_DIR   "/var/run"
#endif
#ifndef A2MUX_SESS_PREFIX
#define A2MUX_SESS_PREFIX "a2mux-"
#endif
#define A2MUX_SESS_MAGIC "A2MUX2"    /* A2-1600: + cols rows geometry */
#define A2MUX_SESS_NAME_MAX 16   /* A2-1608: [A-Za-z0-9_.-]{1,16} */
#define A2MUX_SESS_LINE_MAX 96

/* Sent by a client the moment it opens the control master, before any
 * keystroke: the 8-byte magic, then A2MUX_ATTACH_GEOM_LEN bytes of
 * clamped client geometry (cols, rows).  The server strips it, records
 * the geometry and replays the tail (A2-1600). */
#define A2MUX_ATTACH_MAGIC "A2MUXa\r\n"
#define A2MUX_ATTACH_MAGIC_LEN 8
#define A2MUX_ATTACH_GEOM_LEN 2

enum a2mux_hs_state {
    A2MUX_HS_IDLE = 0,          /* not matching (keys flow normally) */
    A2MUX_HS_MATCHING,          /* a prefix of the magic so far */
    A2MUX_HS_DONE               /* full magic consumed */
};

struct a2mux_hs {
    unsigned char state;
    unsigned char pos;
};

struct a2mux_sess {
    char name[A2MUX_SESS_NAME_MAX + 1];
    unsigned pid;
    int pair;
    int nwin;
    int cols;                   /* A2-1600 client geometry */
    int rows;
    int attached;
};

/* A name a session file can hold: 1..16 of [A-Za-z0-9_.-]. Keeps a
 * client-supplied name from escaping A2MUX_SESS_DIR and rejects the
 * path-like "." / ".." (A2-1608). */
static __attribute__((unused)) int a2mux_name_ok(const char *s)
{
    unsigned n = 0;

    if (!s || !s[0])
        return 0;
    if ((s[0] == '.' && s[1] == 0) || (s[0] == '.' && s[1] == '.' && s[2] == 0))
        return 0;
    for (; s[n]; n++) {
        unsigned char c = (unsigned char)s[n];

        if (n >= A2MUX_SESS_NAME_MAX)
            return 0;
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'))
            return 0;
    }
    return 1;
}

/* "/var/run/a2mux-<name>" into out (>= A2MUX_SESS_LINE_MAX bytes).
 * Returns 0, or -1 for a bad name or a too-small buffer. */
static __attribute__((unused)) int a2mux_sess_path(const char *name,
                                                   char *out, unsigned max)
{
    unsigned d = sizeof(A2MUX_SESS_DIR) - 1;
    unsigned p = sizeof(A2MUX_SESS_PREFIX) - 1, i;

    if (!a2mux_name_ok(name) || !out)
        return -1;
    if (max < d + 1 + p + strlen(name) + 1)
        return -1;
    for (i = 0; i < d; i++)
        out[i] = A2MUX_SESS_DIR[i];
    out[d++] = '/';
    for (i = 0; i < p; i++)
        out[d++] = A2MUX_SESS_PREFIX[i];
    for (i = 0; name[i]; i++)
        out[d++] = name[i];
    out[d] = 0;
    return 0;
}

/* Is a directory entry a2mux session record (A2MUX_SESS_PREFIX + a valid
 * name)?  Used by ls/prune so the rendezvous directory's other files are
 * ignored. */
static __attribute__((unused)) int a2mux_sess_file_ok(const char *d_name)
{
    unsigned p = sizeof(A2MUX_SESS_PREFIX) - 1;

    if (!d_name || strncmp(d_name, A2MUX_SESS_PREFIX, p) != 0)
        return 0;
    return a2mux_name_ok(d_name + p);
}

/* The session name of a directory entry (the part after the prefix) into
 * out (>= A2MUX_SESS_NAME_MAX+1).  Returns 0, or -1. */
static __attribute__((unused)) int a2mux_sess_strip(const char *d_name,
                                                    char *out, unsigned max)
{
    unsigned p = sizeof(A2MUX_SESS_PREFIX) - 1, i;

    if (!a2mux_sess_file_ok(d_name) || !out || max < strlen(d_name + p) + 1)
        return -1;
    for (i = 0; d_name[p + i]; i++)
        out[i] = d_name[p + i];
    out[i] = 0;
    return 0;
}

static __attribute__((unused)) unsigned a2mux_utoa(unsigned v, char *out)
{
    char tmp[12];               /* a 32-bit unsigned is at most 10 digits */
    unsigned n = 0, i;

    if (!v) {
        out[0] = '0';
        return 1;
    }
    while (v && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    }
    for (i = 0; i < n; i++)
        out[i] = tmp[n - 1 - i];
    return n;
}

/* Serialize rec into buf; returns the length (without NUL), or -1. */
static __attribute__((unused)) int a2mux_sess_encode(const struct a2mux_sess *r,
                                                     char *buf, unsigned max)
{
    unsigned n = 0;

    if (!r || !a2mux_name_ok(r->name) || !buf || max < A2MUX_SESS_LINE_MAX)
        return -1;
    n += (unsigned)strlen(A2MUX_SESS_MAGIC);
    memcpy(buf, A2MUX_SESS_MAGIC, n);
    buf[n++] = ' ';
    { unsigned i; for (i = 0; r->name[i]; i++) buf[n++] = r->name[i]; }
    buf[n++] = ' ';
    n += a2mux_utoa(r->pid, buf + n);
    buf[n++] = ' ';
    n += a2mux_utoa((unsigned)r->pair, buf + n);
    buf[n++] = ' ';
    n += a2mux_utoa((unsigned)r->nwin, buf + n);
    buf[n++] = ' ';
    n += a2mux_utoa((unsigned)r->cols, buf + n);
    buf[n++] = ' ';
    n += a2mux_utoa((unsigned)r->rows, buf + n);
    buf[n++] = ' ';
    buf[n++] = (char)(r->attached ? 'A' : 'D');
    buf[n++] = '\n';
    buf[n] = 0;
    return (int)n;
}

/* Parse one record line (trailing newline optional). Returns 0, or -1
 * when the magic, field count or a field is malformed. */
static __attribute__((unused)) int a2mux_sess_decode(const char *line,
                                                     struct a2mux_sess *r)
{
    const char *p = line;
    unsigned i, m = sizeof(A2MUX_SESS_MAGIC) - 1;

    if (!line || !r)
        return -1;
    if (strncmp(p, A2MUX_SESS_MAGIC, m) != 0)
        return -1;
    p += m;
    if (*p++ != ' ')
        return -1;
    for (i = 0; i < A2MUX_SESS_NAME_MAX && p[i] && p[i] != ' '; i++)
        r->name[i] = p[i];
    if (i == 0 || p[i] != ' ')
        return -1;
    r->name[i] = 0;
    if (!a2mux_name_ok(r->name))
        return -1;
    p += i + 1;
    /* pid, pair, nwin, cols, rows: five unsigned fields, space separated */
    {
        unsigned v[5];
        int k;

        for (k = 0; k < 5; k++) {
            v[k] = 0;
            if (*p < '0' || *p > '9')
                return -1;
            while (*p >= '0' && *p <= '9')
                v[k] = v[k] * 10u + (unsigned)(*p++ - '0');
            if (*p++ != ' ')
                return -1;
        }
        if (*p != 'A' && *p != 'D')
            return -1;
        r->pid = v[0];
        r->pair = (int)v[1];
        r->nwin = (int)v[2];
        r->cols = (int)v[3];
        r->rows = (int)v[4];
        r->attached = (*p == 'A');
    }
    return 0;
}

/* ---- attach-handshake DFA ---------------------------------------- */

static __attribute__((unused)) void a2mux_hs_init(struct a2mux_hs *h)
{
    h->state = A2MUX_HS_IDLE;
    h->pos = 0;
}

/* Feed one byte received from a freshly-attached client. Returns:
 *   1  consumed as part of the magic (including the completing byte)
 *   0  the byte is client input. When *swallowed > 0 on return, that
 *      many bytes of A2MUX_ATTACH_MAGIC[0..n-1] were matched before
 *      this byte broke the run: the caller must replay them, in order,
 *      as input before this byte (a false start with typeahead). The
 *      DFA is reset to IDLE and *swallowed is 0 when nothing was held. */
static __attribute__((unused)) int a2mux_hs_feed(struct a2mux_hs *h,
                                                 unsigned char byte,
                                                 unsigned *swallowed)
{
    if (swallowed)
        *swallowed = 0;
    if (h->state == A2MUX_HS_DONE)
        return 0;
    if (byte == (unsigned char)A2MUX_ATTACH_MAGIC[h->pos]) {
        h->pos++;
        if (h->pos >= A2MUX_ATTACH_MAGIC_LEN) {
            h->state = A2MUX_HS_DONE;
            return 1;
        }
        h->state = A2MUX_HS_MATCHING;
        return 1;
    }
    if (swallowed)
        *swallowed = h->state == A2MUX_HS_MATCHING ? h->pos : 0;
    h->state = A2MUX_HS_IDLE;
    h->pos = 0;
    return 0;
}

#endif
