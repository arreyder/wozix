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

/* "HTTP/1.0 200 OK\r\nContent-Type: ...\r\nContent-Length: n\r\n\r\n" */
int httpd_head(int code, const char *ctype, int bodylen, char *out, int cap)
{
    int n = snprintf(out, (size_t)cap,
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
                     "Connection: close\r\n\r\n",
                     code, httpd_reason(code), ctype ? ctype : "text/plain", bodylen);
    return n > 0 ? n : 0;
}

/* A small error page (used for 400/403/404/405). */
int httpd_error(int code, char *out, int cap)
{
    char body[160];
    int bl = snprintf(body, sizeof body,
                      "<html><body><h1>%d %s</h1><p>Served by a 1983 Apple IIe (maux).</p></body></html>\n",
                      code, httpd_reason(code));
    int n = httpd_head(code, "text/html", bl, out, cap);
    if (n + bl > cap)
        return 0;
    memcpy(out + n, body, (size_t)bl);
    return n + bl;
}

/* /metrics in the Prometheus text exposition format. */
int httpd_metrics(const struct httpd_snap *s, char *out, int cap)
{
    struct { const char *name; const char *help; const char *type; unsigned long v; } m[12];
    int i, n = 0;

    m[0].name = "apple2_uptime_seconds";        m[0].help = "Seconds since boot";             m[0].type = "gauge";   m[0].v = s->ticks / 60UL;
    m[1].name = "apple2_ramworks_banks_total";  m[1].help = "RamWorks banks present";          m[1].type = "gauge";   m[1].v = s->banks_total;
    m[2].name = "apple2_ramworks_banks_used";   m[2].help = "RamWorks banks in use";           m[2].type = "gauge";   m[2].v = s->banks_total - s->banks_free;
    m[3].name = "apple2_ramworks_banks_free";   m[3].help = "RamWorks banks free";             m[3].type = "gauge";   m[3].v = s->banks_free;
    m[4].name = "apple2_syscalls_total";        m[4].help = "Syscall entries";                 m[4].type = "counter"; m[4].v = s->syscalls;
    m[5].name = "apple2_context_switches_total";m[5].help = "Scheduler switches";              m[5].type = "counter"; m[5].v = s->switches;
    m[6].name = "apple2_disk_reads_total";      m[6].help = "ProDOS MLI READ calls";           m[6].type = "counter"; m[6].v = s->mli_reads;
    m[7].name = "apple2_disk_writes_total";     m[7].help = "ProDOS MLI WRITE calls";          m[7].type = "counter"; m[7].v = s->mli_writes;
    m[8].name = "apple2_pipe_reads_total";      m[8].help = "Pipe reads";                      m[8].type = "counter"; m[8].v = s->pipe_reads;
    m[9].name = "apple2_pipe_writes_total";     m[9].help = "Pipe writes";                     m[9].type = "counter"; m[9].v = s->pipe_writes;
    m[10].name = "apple2_procs_active";         m[10].help = "Processes not unused";           m[10].type = "gauge";  m[10].v = s->procs;
    m[11].name = "apple2_serial_overruns_total";m[11].help = "Gateway serial overruns";        m[11].type = "counter";m[11].v = s->serial_overruns;

    for (i = 0; i < 12; i++) {
        int r = snprintf(out + n, (size_t)(cap - n), "# HELP %s %s\n# TYPE %s %s\n%s %lu\n",
                         m[i].name, m[i].help, m[i].name, m[i].type, m[i].name, m[i].v);
        if (r < 0 || r >= cap - n)
            return -1;
        n += r;
    }
    return n;
}

/* GET / : the live status page. */
int httpd_index(const struct httpd_snap *s, char *out, int cap)
{
    return snprintf(out, (size_t)cap,
        "<html><head><title>maux on an Apple IIe</title></head><body>\n"
        "<h1>Served by a 1983 Apple IIe (maux)</h1>\n"
        "<p>host %s &middot; uptime %lu s &middot; %lu process%s</p>\n"
        "<ul>\n"
        "<li>RamWorks banks: %lu used, %lu free of %lu</li>\n"
        "<li>syscalls %lu &middot; context switches %lu</li>\n"
        "<li>disk reads %lu &middot; disk writes %lu</li>\n"
        "<li>pipe reads %lu &middot; pipe writes %lu</li>\n"
        "<li>serial overruns %lu</li>\n"
        "</ul>\n"
        "<p><a href=\"/metrics\">/metrics</a> (Prometheus text format)</p>\n"
        "</body></html>\n",
        s->hostname ? s->hostname : "apple2e", s->ticks / 60UL, s->procs, s->procs == 1 ? "" : "es",
        s->banks_total - s->banks_free, s->banks_free, s->banks_total,
        s->syscalls, s->switches, s->mli_reads, s->mli_writes,
        s->pipe_reads, s->pipe_writes, s->serial_overruns);
}

#endif /* HTTPD_CORE_H */
