/* httpd_core.h -- HTTP/1.0 request parsing, routing and response building
 * (A2-670). Pure C, no allocation: the parser works on the caller's buffer and
 * every response is written into the caller's buffer with a bounds-checked
 * formatter, so the host tests check the exact bytes the Apple sends.
 */
#ifndef HTTPD_CORE_H
#define HTTPD_CORE_H

#include <stdio.h>
#include <string.h>

/* A2-1075: the new status/guestbook code overflows the flat RAM region (which
 * was ~1.3 KiB from full), so with -DHTTPD_USE_LC it is emitted into the
 * Language Card overlay at $D000+ (the httpd Makefile rule builds and loads it
 * exactly like msh/awk).  noinline keeps LTO from dragging these functions
 * back into the flat state machine. */
#if defined(HTTPD_USE_LC)
#define HTTPD_LC __attribute__((noinline, section(".lc.text")))
#define HTTPD_LC_RO __attribute__((section(".lc.rodata")))
#else
#define HTTPD_LC
#define HTTPD_LC_RO
#endif

#define HTTPD_OK       200
#define HTTPD_BADREQ   400
#define HTTPD_FORBID   403
#define HTTPD_NOTFOUND 404
#define HTTPD_METHOD   405
#define HTTPD_TOOBIG   413
#define HTTPD_CTYPE    415
#define HTTPD_TOOMANY  429
#define HTTPD_ERROR    500
#define HTTPD_BUSY     503
#define HTTPD_FULL     507

/* Guestbook bounds.  A body is at most 512 bytes, a name 24, a message 120,
 * a stored line the two plus a separator, and the file no larger than the
 * slot (2 KiB), so neither a single post nor the book itself can fill the
 * disk or a response.  The rate window is one minute. */
#define HTTPD_POST_MAX    512
#define HTTPD_NAME_MAX    24
#define HTTPD_MSG_MAX     120
#define HTTPD_LINE_MAX    (HTTPD_NAME_MAX + HTTPD_MSG_MAX + 8)
#define HTTPD_GUEST_MAX   2048      /* the slot buffer caps the book, too */
#define HTTPD_GUEST_TAIL  256
#define HTTPD_RATE_LIMIT  6

struct httpd_req {
    char method[8];
    char path[160];
    int major, minor;
    int keep_alive;
    int body_off;                       /* first body byte, 0 until the blank line */
    int body_len;                       /* Content-Length, -1 if malformed */
    int form_type;                      /* 1 = application/x-www-form-urlencoded */
};

/* The new pages' strings (A2-1075) sit in the LC overlay with their code:
 * flat .rodata was the last room the soft stack had. */
static const char L_TMPFS[] HTTPD_LC_RO = "</li>\n<li>Bank-58 tmpfs ";
static const char L_DIRS[] HTTPD_LC_RO = " dirs, ";
static const char L_DIRB[] HTTPD_LC_RO = " dir bytes</li>\n<li>Minix fs ";
static const char L_FSFREE[] HTTPD_LC_RO = " KiB free of ";
static const char L_HTTPD[] HTTPD_LC_RO = "</li>\n<li>httpd ";
static const char L_ENTRIES[] HTTPD_LC_RO = " entries, ";
static const char L_REQ[] HTTPD_LC_RO = " requests, ";
static const char L_POSTS[] HTTPD_LC_RO = " posts, ";
static const char L_REFUSED[] HTTPD_LC_RO = " refused</li>\n<li>guestbook ";
static const char L_GUESTB[] HTTPD_LC_RO = " bytes</li>\n<li>";
static const char L_BANKFREE[] HTTPD_LC_RO = " KiB bank RAM free</li>\n</ul>\n"
    "<p><a href=\"/status\">/status</a> &middot; "
    "<a href=\"/guestbook\">/guestbook</a> &middot; "
    "<a href=\"/metrics\">/metrics</a> (Prometheus text format)</p>\n"
    "</body></html>\n";
static const char L_GBHEAD[] HTTPD_LC_RO = "<html><body><h1>Guestbook</h1>\n<p>";
static const char L_GBBYTES[] HTTPD_LC_RO = " bytes. ";
static const char L_GBTRUNC[] HTTPD_LC_RO = "Older entries not shown. ";
static const char L_GBFORM[] HTTPD_LC_RO = "<a href=/>home</a> <a href=/status>status</a></p>\n"
    "<form method=post action=/guestbook>\n"
    "<input name=name maxlength=24 size=18> "
    "<input name=message maxlength=120 size=42> "
    "<input type=submit value=Sign></form>\n<ul>\n";
static const char L_LI[] HTTPD_LC_RO = "<li>";
static const char L_B[] HTTPD_LC_RO = "<b>";
static const char L_BEND[] HTTPD_LC_RO = "</b> ";
static const char L_LIEND[] HTTPD_LC_RO = "</li>\n";
static const char L_GBTAIL[] HTTPD_LC_RO = "</ul>\n</body></html>\n";
static const char L_THANKS[] HTTPD_LC_RO = "<html><body><h1>Signed</h1><p>Thanks, <b>";
static const char L_THANKSE[] HTTPD_LC_RO = "</b>.</p><p><a href=/guestbook>guestbook</a></p></body></html>\n";
static const char L_AMP[] HTTPD_LC_RO = "&amp;";
static const char L_LT[] HTTPD_LC_RO = "&lt;";
static const char L_GT[] HTTPD_LC_RO = "&gt;";
static const char L_QUOT[] HTTPD_LC_RO = "&quot;";
static const char L_FORMCT[] HTTPD_LC_RO = "application/x-www-form-urlencoded";

/* Case-insensitive prefix match (a header name). */
static int httpd_ci(const char *s, int n, const char *lit)
{
    int i;

    for (i = 0; lit[i]; i++) {
        char c;
        if (i >= n)
            return 0;
        c = s[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != lit[i])
            return 0;
    }
    return 1;
}

/* Headers after the request line: Content-Length and Content-Type, then the
 * blank line whose end is the first body byte.  A head still arriving leaves
 * body_off 0 and the caller reads on. */
static HTTPD_LC void httpd_headers(struct httpd_req *r, const char *buf, int len, int from)
{
    int i = from;

    r->body_off = 0;
    while (i < len && buf[i] != '\n')
        i++;                                /* the rest of the request line */
    if (i < len)
        i++;
    while (i < len) {
        int e = i, l;
        while (e < len && buf[e] != '\n')
            e++;
        l = e;
        if (l > i && buf[l - 1] == '\r')
            l--;
        if (l == i) {                       /* blank line: the body starts here */
            if (e < len)
                r->body_off = e + 1;
            return;
        }
        if (httpd_ci(buf + i, l - i, "content-length:")) {
            int j = i + 15;
            unsigned long v = 0;
            while (j < l && buf[j] == ' ')
                j++;
            if (j == l)
                r->body_len = -1;           /* a number is required */
            while (j < l && buf[j] >= '0' && buf[j] <= '9') {
                if (v < 0x7FFFFFUL)
                    v = v * 10 + (unsigned)(buf[j] - '0');
                j++;
            }
            if (r->body_len != -1) {
                if (j < l && buf[j] != ' ' && buf[j] != '\r')
                    r->body_len = -1;       /* trailing junk */
                else
                    r->body_len = (int)v;
            }
        } else if (httpd_ci(buf + i, l - i, "content-type:")) {
            int j = i + 13, k;
            while (j < l && (buf[j] == ' ' || buf[j] == '\t'))
                j++;
            for (k = 0; k < 33 && j + k < l && buf[j + k] == L_FORMCT[k]; k++)
                ;
            if (k == 33)
                r->form_type = 1;
        }
        if (e >= len)
            return;
        i = e + 1;
    }
}

/* Parse one request head.  Returns 0, or one of the 4xx codes: 400 malformed,
 * 405 a method other than GET/HEAD/POST, 414 a path that does not fit. */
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
    httpd_headers(r, buf, len, i);
    if (r->method[0] == '\0' || r->path[0] != '/')
        return HTTPD_BADREQ;
    if (strcmp(r->method, "GET") != 0 && strcmp(r->method, "HEAD") != 0 &&
        strcmp(r->method, "POST") != 0)
        return HTTPD_METHOD;
    return 0;
}

/* Route: 200 for the built-in pages, 403 when the path tries to escape,
 * else 404.  A method that is not allowed for a page is the caller's call. */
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
    if (strcmp(path, "/metrics") == 0 || strcmp(path, "/status") == 0 ||
        strcmp(path, "/guestbook") == 0)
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
    unsigned long spawns, forks;
    unsigned long mli_reads, mli_writes, pipe_reads, pipe_writes;
    unsigned long procs;
    unsigned long serial_overruns;
    unsigned long tmpfs_dirs, tmpfs_bytes;      /* /tmp + /var/run on the card */
    unsigned long fs_total, fs_free;            /* the persistent Minix volume, KiB */
    unsigned long requests, posts, rejects;     /* this httpd's counters */
    unsigned long guest_files, guest_bytes;     /* guests + bytes in the book */
};

/* The per-process request counters and the one-minute guestbook window.
 * One definition per program (the host tests are one translation unit). */
struct httpd_stats {
    unsigned long requests, posts, rejects;
    struct httpd_rate {
        unsigned long window, count;
    } rate;
};

struct httpd_stats httpd_stats;

/* The two file operations the guestbook needs.  The Apple build defines them
 * over /var/www/guestbook.txt; the loopback harness gives them a scratch
 * file so the state machine stays testable off-target. */
int httpd_guest_append(const char *line, int len, char *buf, int cap); /* 0 ok, -1 error, -2 full */
int httpd_guest_load(char *buf, int cap, unsigned long *bytes, int *entries);

static const char *httpd_reason(int code)
{
    switch (code) {
    case HTTPD_OK: return "OK";
    case HTTPD_BADREQ: return "Bad Request";
    case HTTPD_FORBID: return "Forbidden";
    case HTTPD_NOTFOUND: return "Not Found";
    case HTTPD_METHOD: return "Method Not Allowed";
    case HTTPD_TOOBIG: return "Payload Too Large";
    case HTTPD_CTYPE: return "Unsupported Media Type";
    case HTTPD_TOOMANY: return "Too Many Requests";
    case HTTPD_ERROR: return "Internal Server Error";
    case HTTPD_BUSY: return "Service Unavailable";
    case HTTPD_FULL: return "Insufficient Storage";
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


static void httpd_putc(struct httpd_out *o, char c)
{
    if (o->len < o->cap - 1)
        o->to[o->len] = c;
    o->len++;
}

/* Text from the guest, made safe for HTML and for the Apple: the high bit
 * off, CR/LF/TAB to a space, other controls to '?', and the four special
 * bytes as entities.  Always bounded. */
static HTTPD_LC void httpd_put_esc(struct httpd_out *o, const char *s, int n)
{
    int i;

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i] & 0x7F;
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
        else if (c < 0x20 || c == 0x7F)
            c = '?';
        switch (c) {
        case '&': httpd_put(o, L_AMP); break;
        case '<': httpd_put(o, L_LT); break;
        case '>': httpd_put(o, L_GT); break;
        case '"': httpd_put(o, L_QUOT); break;
        default: httpd_putc(o, (char)c); break;
        }
    }
}

/* At most HTTPD_RATE_LIMIT appends per minute; the wall clock is the kernel's
 * 60 Hz tick count, so the window is testable without a clock. */
static int httpd_rate_allow(struct httpd_rate *r, unsigned long ticks)
{
    unsigned long w = ticks / 60UL;

    if (w != r->window) {
        r->window = w;
        r->count = 0;
    }
    if (r->count >= HTTPD_RATE_LIMIT)
        return 0;
    r->count++;
    return 1;
}

static int httpd_hex(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* One form value: + is a space, %XX a byte, every byte normalized to what the
 * Apple can show.  A value longer than the destination is refused (413),
 * never cut. */
static HTTPD_LC int httpd_form_value(const char *s, int n, char *out, int cap)
{
    int i, o = 0;

    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            int hi, lo;
            if (i + 2 >= n || (hi = httpd_hex((unsigned char)s[i + 1])) < 0 ||
                (lo = httpd_hex((unsigned char)s[i + 2])) < 0)
                return HTTPD_BADREQ;
            c = (unsigned char)((hi << 4) | lo);
            i += 2;
        }
        c &= 0x7F;
        if (c == '\r' || c == '\n' || c == '\t')
            c = ' ';
        else if (c < 0x20 || c == 0x7F)
            c = '?';
        if (o >= cap - 1)
            return HTTPD_TOOBIG;
        out[o++] = (char)c;
    }
    out[o] = '\0';
    return 0;
}

/* name=<name>&message=<message>: both required and non-empty, each duplicate
 * or malformed field refused, unknown fields ignored. */
static HTTPD_LC int httpd_form_decode(const char *body, int len, char *name, int namesz,
                                      char *msg, int msgsz)
{
    int i = 0, got_name = 0, got_msg = 0;

    name[0] = msg[0] = '\0';
    if (len <= 0)
        return HTTPD_BADREQ;
    while (i < len) {
        int end = i, eq = -1, j, rc = 0;
        char key[8];
        while (end < len && body[end] != '&')
            end++;
        for (j = i; j < end; j++)
            if (body[j] == '=') {
                eq = j;
                break;
            }
        if (eq < 0 || eq - i > 7)
            return HTTPD_BADREQ;
        for (j = 0; j < eq - i; j++)
            key[j] = body[i + j];
        key[eq - i] = '\0';
        if (key[0] == 'n' && key[1] == 'a' && key[2] == 'm' && key[3] == 'e' && !key[4]) {
            if (got_name)
                return HTTPD_BADREQ;
            rc = httpd_form_value(body + eq + 1, end - eq - 1, name, namesz);
            got_name = 1;
        } else if (key[0] == 'm' && key[1] == 'e' && key[2] == 's' && key[3] == 's' &&
                   key[4] == 'a' && key[5] == 'g' && key[6] == 'e' && !key[7]) {
            if (got_msg)
                return HTTPD_BADREQ;
            rc = httpd_form_value(body + eq + 1, end - eq - 1, msg, msgsz);
            got_msg = 1;
        }
        if (rc)
            return rc;
        i = end + 1;
    }
    if (!got_name || !got_msg || !name[0] || !msg[0])
        return HTTPD_BADREQ;
    return 0;
}

/* "name: message\n", bounded.  The decoded fields are 7-bit and newline-free,
 * so one line is one entry and the file stays line-oriented.  -1 if it does
 * not fit. */
static HTTPD_LC int httpd_guest_line(const char *name, const char *msg, char *out, int cap)
{
    int n = 0, m = 0, total, i;

    while (name[n])
        n++;
    while (msg[m])
        m++;
    total = n + 2 + m + 1;
    if (n < 1 || n > HTTPD_NAME_MAX || m < 1 || m > HTTPD_MSG_MAX ||
        total > cap || total > HTTPD_GUEST_MAX)
        return -1;
    for (i = 0; i < n; i++)
        out[i] = name[i];
    out[n] = ':';
    out[n + 1] = ' ';
    for (i = 0; i < m; i++)
        out[n + 2 + i] = msg[i];
    out[n + 2 + m] = '\n';
    return total;
}

/* GET /guestbook: the form, then the entries in raw (the caller hands over the
 * last complete lines of the file).  rawlen is bounded by HTTPD_GUEST_TAIL,
 * so even an all-\"&\" book cannot push the page past its cap. */
HTTPD_LC int httpd_guest_render(const char *raw, int rawlen, unsigned long entries,
                                unsigned long bytes, int trunc, char *out, int cap)
{
    struct httpd_out o = {out, 0, cap};
    int i = 0;

    httpd_put(&o, L_GBHEAD);
    httpd_putu(&o, entries);
    httpd_put(&o, L_ENTRIES);
    httpd_putu(&o, bytes);
    httpd_put(&o, L_GBBYTES);
    if (trunc)
        httpd_put(&o, L_GBTRUNC);
    httpd_put(&o, L_GBFORM);
    while (i < rawlen) {
        int end = i, c;
        while (end < rawlen && raw[end] != '\n')
            end++;
        if (end > i) {
            httpd_put(&o, L_LI);
            for (c = i; c < end && raw[c] != ':'; c++)
                ;
            if (c < end) {
                httpd_put(&o, L_B);
                httpd_put_esc(&o, raw + i, c - i);
                httpd_put(&o, L_BEND);
                httpd_put_esc(&o, raw + c + 1, end - c - 1);
            } else {
                httpd_put_esc(&o, raw + i, end - i);
            }
            httpd_put(&o, L_LIEND);
        }
        i = end + 1;
    }
    httpd_put(&o, L_GBTAIL);
    return httpd_end(&o) < cap ? o.len : -1;
}

/* POST /guestbook: the small page after a stored entry. */
HTTPD_LC int httpd_guest_thanks(const char *name, char *out, int cap)
{
    struct httpd_out o = {out, 0, cap};
    int n = 0;

    while (name[n])
        n++;
    httpd_put(&o, L_THANKS);
    httpd_put_esc(&o, name, n);
    httpd_put(&o, L_THANKSE);
    return httpd_end(&o) < cap ? o.len : -1;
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
    httpd_put(&o, L_TMPFS);
    httpd_putu(&o, s->tmpfs_dirs);
    httpd_put(&o, L_DIRS);
    httpd_putu(&o, s->tmpfs_bytes);
    httpd_put(&o, L_DIRB);
    httpd_putu(&o, s->fs_free);
    httpd_put(&o, L_FSFREE);
    httpd_putu(&o, s->fs_total);
    httpd_put(&o, L_HTTPD);
    httpd_putu(&o, s->requests);
    httpd_put(&o, L_REQ);
    httpd_putu(&o, s->posts);
    httpd_put(&o, L_POSTS);
    httpd_putu(&o, s->rejects);
    httpd_put(&o, L_REFUSED);
    httpd_putu(&o, s->guest_files);
    httpd_put(&o, L_ENTRIES);
    httpd_putu(&o, s->guest_bytes);
    httpd_put(&o, L_GUESTB);
    httpd_putu(&o, s->banks_free * 64UL);
    httpd_put(&o, L_BANKFREE);
    return httpd_end(&o);
}



#endif /* HTTPD_CORE_H */
