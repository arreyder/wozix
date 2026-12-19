/* rc_login.h -- LOGIN_REQUIRED from /etc/rc.conf, without the registry
 * (A2-1616).
 *
 * The local-console wrapper (mshwrap), getty and inetd each need one
 * boolean out of /etc/rc.conf, so they scan it byte by byte instead of
 * linking service.c's full parser and service registry.  Pure C99: the
 * host test drives the scanner directly, so the tested bytes are the
 * shipped bytes.  A missing file, a missing key or a malformed value is
 * 0 (NO, the dev/bench default that boots straight to msh$).
 *
 * Accepted spellings are rc_conf.h's rc_bool() set: YES/NO, 1/0,
 * true/false, on/off, case-insensitive.  The first well-formed assignment
 * wins; a malformed one is skipped here, while rc_conf.h's full parser
 * stays strict for the service manager.  Guest text (high-bit bytes, CR
 * line ends) is normalized like every other /etc reader.
 */
#ifndef MAUX_RC_LOGIN_H
#define MAUX_RC_LOGIN_H

#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifndef RL_RC_CONF
#define RL_RC_CONF "/etc/rc.conf"
#endif

#define RL_KEY "LOGIN_REQUIRED"
#define RL_KEY_LEN 14u
#define RL_VAL_MAX 8u

struct rl_scan {
    unsigned char idx;     /* key bytes matched on the current line */
    unsigned char phase;   /* 0 key, 1 value, 2 skip line, 3 done */
    unsigned char lead;    /* 1 = nothing but blanks on this line yet */
    unsigned char n;       /* value characters collected */
    char val[RL_VAL_MAX];  /* lower-cased value so far */
    unsigned char found;   /* a well-formed assignment was seen */
    unsigned char yes;     /* its value: 1 = YES, 0 = NO */
};

static char rl_lc(int c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
}

static void rl_scan_init(struct rl_scan *s)
{
    s->idx = 0;
    s->phase = 0;
    s->lead = 1;
    s->n = 0;
    s->found = 0;
    s->yes = 0;
}

/* 1 when v (lower-case, NUL-terminated) is a bool; *yes gets it. */
static int rl_bool_val(const char *v, int *yes)
{
    static const char *const on[] = { "yes", "1", "true", "on" };
    static const char *const off[] = { "no", "0", "false", "off" };
    int i;

    for (i = 0; i < 4; ++i)
        if (!strcmp(v, on[i])) { *yes = 1; return 1; }
    for (i = 0; i < 4; ++i)
        if (!strcmp(v, off[i])) { *yes = 0; return 1; }
    return 0;
}

/* The value hit a terminator: record it, or skip the line. */
static void rl_value_end(struct rl_scan *s)
{
    int yes = 0;
    char v[RL_VAL_MAX];

    if (s->n && s->n < RL_VAL_MAX) {
        memcpy(v, s->val, s->n);
        v[s->n] = 0;
        if (rl_bool_val(v, &yes)) {
            s->found = 1;
            s->yes = (unsigned char)yes;
            s->phase = 3;
            return;
        }
    }
    s->phase = 2;               /* unrecognized value: keep scanning */
}

static void rl_scan_feed(struct rl_scan *s, int c)
{
    c &= 0x7F;                  /* maux text may arrive high-bit set */

    if (s->phase == 3)
        return;
    if (c == '\n' || c == '\r') {
        if (s->phase == 1)
            rl_value_end(s);
        if (s->phase != 3) {
            s->phase = 0;
            s->idx = 0;
            s->lead = 1;
            s->n = 0;
        }
        return;
    }
    if (s->phase == 2)
        return;
    if (s->phase == 1) {
        if (c == '#') {
            rl_value_end(s);
            if (s->phase != 3)
                s->phase = 2;
            return;
        }
        if (c == ' ' || c == '\t') {
            if (s->n)
                rl_value_end(s);        /* blanks end a collected value */
            return;                     /* ... but may precede it */
        }
        if (s->n < RL_VAL_MAX)
            s->val[s->n++] = rl_lc(c);
        return;
    }
    /* phase 0: at a line start, match the key case-insensitively */
    if (s->lead) {
        if (c == ' ' || c == '\t')
            return;
        s->lead = 0;
    }
    if (s->idx < RL_KEY_LEN) {
        if (rl_lc(c) == rl_lc(RL_KEY[s->idx])) {
            s->idx++;
            return;
        }
        s->phase = 2;           /* this line cannot be the key */
        return;
    }
    if (c == ' ' || c == '\t')
        return;                 /* KEY = VAL is accepted, like rc_conf.h */
    s->phase = (c == '=') ? 1 : 2;
    if (s->phase == 1)
        s->n = 0;
}

/* End-of-input: a value running to EOF (no terminator) still counts. */
static void rl_scan_finish(struct rl_scan *s)
{
    if (s->phase == 1)
        rl_value_end(s);
}

/* LOGIN_REQUIRED as a 0/1 flag; 0 for a missing file, missing key or bad
 * value (the dev/bench default). */
static __attribute__((unused)) int rl_login_required(void)
{
    struct rl_scan s;
    char buf[64];
    int fd = open(RL_RC_CONF, O_RDONLY);

    if (fd < 0)
        return 0;
    rl_scan_init(&s);
    while (!s.found) {
        ssize_t n = read(fd, buf, sizeof buf);
        int i;

        if (n <= 0)
            break;
        for (i = 0; i < (int)n; ++i) {
            rl_scan_feed(&s, (unsigned char)buf[i]);
            if (s.found)
                break;
        }
    }
    close(fd);
    if (!s.found)
        rl_scan_finish(&s);
    return s.found && s.yes ? 1 : 0;
}

#endif /* MAUX_RC_LOGIN_H */
