/* httpd_core.h -- HTTP/1.0 request parsing, routing and response building
 * (A2-670). Pure C, no allocation: the parser works on the caller's buffer and
 * every response is written into the caller's buffer with a bounds-checked
 * formatter, so the host tests check the exact bytes the Apple sends.
 */
#ifndef HTTPD_CORE_H
#define HTTPD_CORE_H

#include <stdio.h>
#include <string.h>

#define HTTPD_OK       200
#define HTTPD_BADREQ   400
#define HTTPD_FORBID   403
#define HTTPD_NOTFOUND 404
#define HTTPD_METHOD   405

struct httpd_req {
    char method[8];
    char path[160];
    int major, minor;
    int keep_alive;
    int body_len;
};

/* Parse one request line (+ headers). Returns 0, or one of the 4xx codes: 400
 * malformed, 405 a method other than GET/HEAD, 414 a path that does not fit. */
int httpd_parse(const char *buf, int len, struct httpd_req *r)
{
    int i = 0, n = 0;

    if (!r || len <= 0)
        return HTTPD_BADREQ;
    memset(r, 0, sizeof *r);
    while (i < len && buf[i] != ' ' && buf[i] != '\r' && buf[i] != '\n' && n < 7)
        r->method[n++] = buf[i++];
    r->method[n] = '\0';
    if (i >= len || buf[i] != ' ')
        return HTTPD_BADREQ;
    i++;
    n = 0;
    while (i < len && buf[i] != ' ' && buf[i] != '\r' && buf[i] != '\n') {
        if (buf[i] == '?')
            break;                      /* the query string is not part of the route */
        if (n >= (int)sizeof r->path - 1)
            return 414;
        r->path[n++] = buf[i++];
    }
    r->path[n] = '\0';
    while (i < len && buf[i] != ' ')
        i++;
    if (i < len && buf[i] == ' ') {
        i++;
        if (i + 6 <= len && !memcmp(buf + i, "HTTP/", 5)) {
            i += 5;
            r->major = 0;
            while (i < len && buf[i] >= '0' && buf[i] <= '9')
                r->major = r->major * 10 + (buf[i++] - '0');
            if (i < len && buf[i] == '.') {
                i++;
                while (i < len && buf[i] >= '0' && buf[i] <= '9')
                    r->minor = r->minor * 10 + (buf[i++] - '0');
            } else {
                return HTTPD_BADREQ;
            }
        } else {
            return HTTPD_BADREQ;
        }
    }
    if (r->method[0] == '\0' || r->path[0] != '/')
        return HTTPD_BADREQ;
    if (strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0)
        return HTTPD_METHOD;
    return 0;
}

/* Route: 200 for / and /metrics, 403 when the path tries to escape, else 404. */
int httpd_route(const char *path)
{
    const char *p;

    if (!path || path[0] != '/')
        return HTTPD_BADREQ;
    for (p = path; *p; p++) {
        if (p[0] == '.' && p[1] == '.')
            return HTTPD_FORBID;        /* "..", "./.." and "/a/../b" alike */
    }
    if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0)
        return HTTPD_OK;
    if (strcmp(path, "/metrics") == 0)
        return HTTPD_OK;
    return HTTPD_NOTFOUND;
}

/* The counters the two pages render. All values come from the kernel; the
 * formatters never call a syscall themselves, which is what makes them
 * host-testable. */
struct httpd_snap {
    const char *hostname;
    unsigned long ticks;                /* 60 Hz */
    unsigned long banks_total, banks_free;
    unsigned long syscalls, switches;
    unsigned long mli_reads, mli_writes, pipe_reads, pipe_writes;
    unsigned long procs;
    unsigned long serial_overruns;
};

static const char *httpd_reason(int code)
{
    switch (code) {
    case HTTPD_OK: return "OK";
    case HTTPD_BADREQ: return "Bad Request";
    case HTTPD_FORBID: return "Forbidden";
    case HTTPD_NOTFOUND: return "Not Found";
    case HTTPD_METHOD: return "Method Not Allowed";
    default: return "Error";
    }
}

/* The responses are put together with these rather than snprintf, which cost about 470 cycles
 * a byte (0.66 s for /metrics). As with snprintf: len counts everything asked for, what does
 * not fit is left out, and the end is a NUL. */
struct httpd_out {
    char *to;
    int len, cap;
};

static void httpd_put(struct httpd_out *o, const char *s)
{
    int len = o->len, room = o->cap - 1;

    if (room - len >= 255) {            /* the usual case: an 8-bit index, no bound to test */
        char *to = o->to + len;
        unsigned char i = 0;
        while (i != 255 && (to[i] = s[i]) != '\0')
            i++;
        len += i;
        s += i;
    }
    while (*s) {
        if (len < room)
            o->to[len] = *s;
        len++;
        s++;
    }
    o->len = len;
}

/* Decimal, by subtracting powers of ten: far cheaper than 32-bit division. */
static void httpd_putu(struct httpd_out *o, unsigned long v)
{
    static const unsigned long ten[] = {1000000000UL, 100000000UL, 10000000UL, 1000000UL,
                                        100000UL, 10000UL, 1000UL, 100UL, 10UL};
    char digits[24];
    unsigned char i, n = 0;

    if (v > 0xFFFFFFFFUL) {             /* a host's long; never on the Apple */
        httpd_putu(o, v / 10);
        digits[n++] = (char)('0' + v % 10);
    } else {
        for (i = 0; i < 9; i++) {
            char d = '0';
            while (v >= ten[i]) {
                v -= ten[i];
                d++;
            }
            if (d != '0' || n)
                digits[n++] = d;
        }
        digits[n++] = (char)('0' + (char)v);
    }
    digits[n] = '\0';
    httpd_put(o, digits);
}

static int httpd_end(struct httpd_out *o)
{
    if (o->cap > 0)
        o->to[o->len < o->cap ? o->len : o->cap - 1] = '\0';
    return o->len;
}

/* "HTTP/1.0 200 OK\r\nContent-Type: ...\r\nContent-Length: n\r\n\r\n" */
int httpd_head(int code, const char *ctype, long bodylen, char *out, int cap)
{
    struct httpd_out o = {out, 0, cap};

    httpd_put(&o, "HTTP/1.0 ");
    httpd_putu(&o, (unsigned)code);
    httpd_put(&o, " ");
    httpd_put(&o, httpd_reason(code));
    httpd_put(&o, "\r\nContent-Type: ");
    httpd_put(&o, ctype ? ctype : "text/plain");
    httpd_put(&o, "\r\nContent-Length: ");
    httpd_putu(&o, (unsigned long)bodylen);
    httpd_put(&o, "\r\nConnection: close\r\n\r\n");
    return httpd_end(&o);
}

/* A small error page (used for 400/403/404/405). */
int httpd_error(int code, char *out, int cap)
{
    char body[160];
    struct httpd_out o = {body, 0, sizeof body};
    int bl, n;

    httpd_put(&o, "<html><body><h1>");
    httpd_putu(&o, (unsigned)code);
    httpd_put(&o, " ");
    httpd_put(&o, httpd_reason(code));
    httpd_put(&o, "</h1><p>Served by a 1983 Apple IIe (maux).</p></body></html>\n");
    bl = httpd_end(&o);
    n = httpd_head(code, "text/html", bl, out, cap);
    if (n + bl > cap)
        return 0;
    memcpy(out + n, body, (size_t)bl);
    return n + bl;
}

/* /metrics in the Prometheus text exposition format. */
int httpd_metrics(const struct httpd_snap *s, char *out, int cap)
{
    static const char *const name[12][3] = {
        {"apple2_uptime_seconds", "Seconds since boot", "gauge"},
        {"apple2_ramworks_banks_total", "RamWorks banks present", "gauge"},
        {"apple2_ramworks_banks_used", "RamWorks banks in use", "gauge"},
        {"apple2_ramworks_banks_free", "RamWorks banks free", "gauge"},
        {"apple2_syscalls_total", "Syscall entries", "counter"},
        {"apple2_context_switches_total", "Scheduler switches", "counter"},
        {"apple2_disk_reads_total", "ProDOS MLI READ calls", "counter"},
        {"apple2_disk_writes_total", "ProDOS MLI WRITE calls", "counter"},
        {"apple2_pipe_reads_total", "Pipe reads", "counter"},
        {"apple2_pipe_writes_total", "Pipe writes", "counter"},
        {"apple2_procs_active", "Processes not unused", "gauge"},
        {"apple2_serial_overruns_total", "Gateway serial overruns", "counter"},
    };
    unsigned long v[12];
    struct httpd_out o = {out, 0, cap};
    int i;

    v[0] = s->ticks / 60UL;
    v[1] = s->banks_total;
    v[2] = s->banks_total - s->banks_free;
    v[3] = s->banks_free;
    v[4] = s->syscalls;
    v[5] = s->switches;
    v[6] = s->mli_reads;
    v[7] = s->mli_writes;
    v[8] = s->pipe_reads;
    v[9] = s->pipe_writes;
    v[10] = s->procs;
    v[11] = s->serial_overruns;
    for (i = 0; i < 12; i++) {
        httpd_put(&o, "# HELP ");
        httpd_put(&o, name[i][0]);
        httpd_put(&o, " ");
        httpd_put(&o, name[i][1]);
        httpd_put(&o, "\n# TYPE ");
        httpd_put(&o, name[i][0]);
        httpd_put(&o, " ");
        httpd_put(&o, name[i][2]);
        httpd_put(&o, "\n");
        httpd_put(&o, name[i][0]);
        httpd_put(&o, " ");
        httpd_putu(&o, v[i]);
        httpd_put(&o, "\n");
    }
    return httpd_end(&o) < cap ? o.len : -1;
}

/* GET / : the live status page. */
int httpd_index(const struct httpd_snap *s, char *out, int cap)
{
    struct httpd_out o = {out, 0, cap};

    httpd_put(&o, "<html><head><title>maux on an Apple IIe</title></head><body>\n"
                  "<h1>Served by a 1983 Apple IIe (maux)</h1>\n"
                  "<p>host ");
    httpd_put(&o, s->hostname ? s->hostname : "apple2e");
    httpd_put(&o, " &middot; uptime ");
    httpd_putu(&o, s->ticks / 60UL);
    httpd_put(&o, " s &middot; ");
    httpd_putu(&o, s->procs);
    httpd_put(&o, " process");
    httpd_put(&o, s->procs == 1 ? "" : "es");
    httpd_put(&o, "</p>\n<ul>\n<li>RamWorks banks: ");
    httpd_putu(&o, s->banks_total - s->banks_free);
    httpd_put(&o, " used, ");
    httpd_putu(&o, s->banks_free);
    httpd_put(&o, " free of ");
    httpd_putu(&o, s->banks_total);
    httpd_put(&o, "</li>\n<li>syscalls ");
    httpd_putu(&o, s->syscalls);
    httpd_put(&o, " &middot; context switches ");
    httpd_putu(&o, s->switches);
    httpd_put(&o, "</li>\n<li>disk reads ");
    httpd_putu(&o, s->mli_reads);
    httpd_put(&o, " &middot; disk writes ");
    httpd_putu(&o, s->mli_writes);
    httpd_put(&o, "</li>\n<li>pipe reads ");
    httpd_putu(&o, s->pipe_reads);
    httpd_put(&o, " &middot; pipe writes ");
    httpd_putu(&o, s->pipe_writes);
    httpd_put(&o, "</li>\n<li>serial overruns ");
    httpd_putu(&o, s->serial_overruns);
    httpd_put(&o, "</li>\n</ul>\n"
                  "<p><a href=\"/metrics\">/metrics</a> (Prometheus text format)</p>\n"
                  "</body></html>\n");
    return httpd_end(&o);
}

#endif /* HTTPD_CORE_H */
