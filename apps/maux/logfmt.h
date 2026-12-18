/* logfmt.h -- shared, portable core for the maux logger/dmesg utilities.
 *
 * Pure C99 using only POSIX/POSIX-like calls that both mos-maux-clang (maux
 * SDK) and a host gcc provide, so the exact logic is unit-tested on Linux
 * (apps/maux/logger_host_test.c) and shipped unchanged on the 6502.
 *
 * RFC 3164-compatible line:  <PRI>[stamp]HOST <tag>: <message>\n
 * PRI = facility*8 + severity (user.notice = 13, kern.info = 6, daemon.err = 27).
 * A2-1818: HOST defaults to "apple2e" and is replaced by lf_set_host() with
 * the first token of /etc/hostname (logger loads it through hn_read() from
 * hostname_core.h), so a card configured as a2e0 logs as a2e0.
 */
#ifndef MAUX_LOGFMT_H
#define MAUX_LOGFMT_H

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LF_HOST        "apple2e"   /* fallback host: no /etc/hostname */
#define LF_HOST_MAX    64
#define LF_DEFAULT_MAX 8192L   /* rotate the log before ProDOS fills up */
#define LF_LINE_MAX    256
#define LF_UDP_MAX     192     /* gateway MaxPayload / net_send_udp cap */

/* Provided by sdk/maux/common/net_udp.c (and by the host test's mock).
 * Declared here rather than including <net.h> so this header stays
 * include-path-free: logger_host_test.c compiles with system headers only. */
int net_send_udp(const char *hostport, const void *data, unsigned int len);

/* The current RFC 3164 host field.  Header-local state (one instance per
 * translation unit) so logfmt.h stays include-path-free; default LF_HOST. */
static inline char *lf_host_buf(void)
{
    static char buf[LF_HOST_MAX] = LF_HOST;
    return buf;
}

/* Set the host field.  NULL/"" restores the LF_HOST fallback; a name longer
 * than LF_HOST_MAX-1 bytes is truncated (the caller's token was trimmed). */
static inline void lf_set_host(const char *host)
{
    char *buf = lf_host_buf();
    unsigned n;

    if (!host || !*host) {
        strcpy(buf, LF_HOST);
        return;
    }
    n = (unsigned)strlen(host);
    if (n >= LF_HOST_MAX)
        n = LF_HOST_MAX - 1;
    memcpy(buf, host, n);
    buf[n] = '\0';
}

/* Parse "-p": "user.notice", "kern.info", a bare facility (severity = notice)
 * or a decimal PRI 0..191. Returns 0 and sets *pri, or -1. */
static inline int lf_parse_pri(const char *s, int *pri)
{
    static const char *fac[] = { "kern", "user", "mail", "daemon", "auth",
        "syslog", "lpr", "news", "uucp", "cron", "authpriv", "ftp", "ntp",
        "security", "console", "solaris-cron", 0 };
    static const char *sev[] = { "emerg", "alert", "crit", "err", "warning",
        "notice", "info", "debug", 0 };
    char name[24], sevbuf[16];
    const char *dot;
    char *end;
    long v;
    int f = -1, sevno = 5 /* notice */, i, have_sev = 0;

    if (!s || !*s)
        return -1;
    v = strtol(s, &end, 10);
    if (end != s && *end == '\0') {
        if (v < 0 || v > 191)
            return -1;
        *pri = (int)v;
        return 0;
    }
    dot = strchr(s, '.');
    if (dot) {
        unsigned n = (unsigned)(dot - s);
        if (n == 0 || n >= sizeof name)
            return -1;
        memcpy(name, s, n);
        name[n] = '\0';
        strncpy(sevbuf, dot + 1, sizeof sevbuf - 1);
        sevbuf[sizeof sevbuf - 1] = '\0';
        have_sev = 1;
    } else {
        if (strlen(s) >= sizeof name)
            return -1;
        strcpy(name, s);
    }
    for (i = 0; fac[i]; ++i)
        if (strcmp(name, fac[i]) == 0) {
            f = i;
            break;
        }
    if (f < 0)
        return -1;
    if (have_sev) {
        for (i = 0; sev[i]; ++i)
            if (strcmp(sevbuf, sev[i]) == 0) {
                sevno = i;
                break;
            }
        if (!sev[i])                       /* unknown severity */
            return -1;
    }
    *pri = f * 8 + sevno;
    return 0;
}

/* Build the RFC 3164 line into out[cap]. Returns snprintf's length.
 * A2-1637: `stamp` is an optional preformatted local timestamp ("Dec 18
 * 05:45:12 ", trailing space included) placed right after the priority,
 * where RFC 3164 puts it; NULL keeps the timestamp-free wire format. */
static inline int lf_format_line_at(char *out, unsigned cap, int pri,
                                    const char *tag, const char *msg,
                                    const char *stamp)
{
    return snprintf(out, cap, "<%d>%s%s %s: %s\n", pri, stamp ? stamp : "",
                    lf_host_buf(), tag, msg);
}

static inline int lf_format_line(char *out, unsigned cap, int pri,
                                 const char *tag, const char *msg)
{
    return lf_format_line_at(out, cap, pri, tag, msg, 0);
}

/* Build the RFC 3164 UDP datagram into out[cap] with NO trailing newline. */
static inline int lf_format_udp_at(char *out, unsigned cap, int pri,
                                   const char *tag, const char *msg,
                                   const char *stamp)
{
    return snprintf(out, cap, "<%d>%s%s %s: %s", pri, stamp ? stamp : "",
                    lf_host_buf(), tag, msg);
}

static inline int lf_format_udp(char *out, unsigned cap, int pri,
                                const char *tag, const char *msg)
{
    return lf_format_udp_at(out, cap, pri, tag, msg, 0);
}

/* Normalize a -H argument to "host:port", defaulting the port to 514.
 * Rejects an empty host, a missing/invalid/out-of-range port, or overflow. */
static inline int lf_normalize_hostport(const char *in, char *out, unsigned cap)
{
    const char *colon;
    char pbuf[8];
    unsigned hlen;
    long port = 514;

    if (!in || !*in)
        return -1;
    colon = strrchr(in, ':');
    if (colon) {
        char *end;
        hlen = (unsigned)(colon - in);
        if (colon[1] == '\0')
            return -1;
        port = strtol(colon + 1, &end, 10);
        if (*end != '\0' || port < 1 || port > 65535)
            return -1;
    } else {
        hlen = (unsigned)strlen(in);
    }
    if (hlen == 0)
        return -1;
    snprintf(pbuf, sizeof pbuf, "%ld", port);
    if (hlen + 1 + (unsigned)strlen(pbuf) + 1 > cap)
        return -1;
    memcpy(out, in, hlen);
    out[hlen] = ':';
    strcpy(out + hlen + 1, pbuf);
    return 0;
}

/* Send one fire-and-forget RFC 3164 datagram via net_send_udp. The datagram
 * is truncated safely to 192 - strlen(hostport) - 1 bytes so net_send_udp
 * never overflows one MaxPayload frame. Returns 0, or < 0 (net_send_udp). */
static inline int lf_send_udp_at(const char *hostport, int pri, const char *tag,
                                 const char *msg, const char *stamp)
{
    char buf[LF_LINE_MAX];
    unsigned hn = (unsigned)strlen(hostport);
    unsigned cap;

    if (hn + 2 > LF_UDP_MAX)
        return -1;
    cap = LF_UDP_MAX - hn - 1;          /* max datagram bytes */
    if (cap > sizeof buf - 1)
        cap = sizeof buf - 1;
    lf_format_udp_at(buf, cap + 1, pri, tag, msg, stamp);   /* truncates */
    return net_send_udp(hostport, buf, (unsigned)strlen(buf));
}

static inline int lf_send_udp(const char *hostport, int pri, const char *tag,
                              const char *msg)
{
    return lf_send_udp_at(hostport, pri, tag, msg, 0);
}

/* mkdir the leading directory chain of an absolute path (for /usr, /usr/log). */
static inline void lf_mkparents(const char *file)
{
    char buf[LF_LINE_MAX];
    char *p;

    if (!file || file[0] != '/')
        return;
    if (strlen(file) >= sizeof buf)
        return;
    strcpy(buf, file);
    for (p = buf + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
}

/* Append one line, rotating "<file>" -> "<file>.1" first when it would exceed
 * max bytes (same-directory rename, which is all ProDOS MLI_RENAME supports). */
static inline int lf_append_rotate(const char *file, const char *line, long max)
{
    struct stat st;
    long size = 0;
    long add = (long)strlen(line);

    if (stat(file, &st) == 0)
        size = (long)st.st_size;
    if (max > 0 && size > 0 && size + add > max) {
        char bak[LF_LINE_MAX + 4];
        if (strlen(file) + 3 < sizeof bak) {
            strcpy(bak, file);
            strcat(bak, ".1");
            (void)remove(bak);             /* ProDOS MLI_RENAME fails EEXIST if it exists */
            rename(file, bak);
        }
    }
    {
        int fd = open(file, O_WRONLY | O_CREAT | O_APPEND, 0644);
        int n = (int)strlen(line);
        int w;

        if (fd < 0)
            return -1;
        w = (int)write(fd, line, (unsigned)n);
        close(fd);
        return w == n ? 0 : -1;
    }
}

/* Format + append one message; echo it too when echo != NULL. */
static inline int lf_log_line_at(const char *file, long max, int pri,
                                 const char *tag, const char *msg,
                                 const char *stamp, FILE *echo)
{
    char line[LF_LINE_MAX];

    lf_mkparents(file);
    if (lf_format_line_at(line, sizeof line, pri, tag, msg, stamp) < 0)
        return -1;
    if (echo)
        fputs(line, echo);
    return lf_append_rotate(file, line, max);
}

static inline int lf_log_line(const char *file, long max, int pri,
                              const char *tag, const char *msg, FILE *echo)
{
    return lf_log_line_at(file, max, pri, tag, msg, 0, echo);
}

/* Log every line of in (strips CR/LF) -- the stdin-piping path. */
static inline int lf_log_stream_at(FILE *in, const char *file, long max, int pri,
                                   const char *tag, const char *stamp, FILE *echo)
{
    char buf[LF_LINE_MAX];

    while (fgets(buf, sizeof buf, in)) {
        size_t n = strlen(buf);
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
            buf[--n] = '\0';
        if (lf_log_line_at(file, max, pri, tag, buf, stamp, echo) < 0)
            return -1;
    }
    return 0;
}

static inline int lf_log_stream(FILE *in, const char *file, long max, int pri,
                                const char *tag, FILE *echo)
{
    return lf_log_stream_at(in, file, max, pri, tag, 0, echo);
}

/* Print the last nlines lines (nlines <= 0 = all) of file to out, then
 * truncate the file to zero when clear is set. */
static inline int lf_tail(const char *file, long nlines, int clear, FILE *out)
{
    struct stat st;
    char *buf;
    long size, end, i, start = 0, seen = 0;
    int fd;

    if (stat(file, &st) != 0)
        return -1;
    size = (long)st.st_size;
    if (size < 0)
        return -1;
    fd = open(file, O_RDONLY);
    if (fd < 0)
        return -1;
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        close(fd);
        return -1;
    }
    if (size > 0) {
        long got = 0;

        while (got < size) {
            int r = (int)read(fd, buf + got, (unsigned long)(size - got));

            if (r < 0) {
                free(buf);
                close(fd);
                return -1;
            }
            if (r == 0)
                break;
            got += r;
        }
        if (got < size)
            size = got;
    }
    close(fd);
    buf[size] = '\0';

    end = size;
    if (end > 0 && buf[end - 1] == '\n')
        --end;                             /* ignore the trailing newline */
    if (nlines > 0 && end > 0) {
        i = end;
        while (i > 0) {
            --i;
            if (buf[i] == '\n' && ++seen == nlines) {
                start = i + 1;
                break;
            }
        }
        if (seen < nlines)
            start = 0;
    }
    fputs(buf + start, out);
    free(buf);
    if (clear) {
        int tr = truncate(file, 0);
        (void)tr;                          /* best effort */
    }
    return 0;
}

#endif /* MAUX_LOGFMT_H */
