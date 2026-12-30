/* Host unit + ASan/UBSan tests for the httpd core (A2-1075): request head
 * parsing with Content-Length/Content-Type, routing, the guestbook form
 * decode (bounds, escaping, high-bit/CR, XSS), the rate window, and the
 * status/guestbook renderers.  Pure C, no sockets: the same functions the
 * Apple runs, built for the host. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "httpd_core.h"

static int failures;
static int checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAIL %s\n", what);
    }
}

static struct httpd_snap snap(void)
{
    struct httpd_snap s;
    memset(&s, 0, sizeof s);
    s.hostname = "apple2e";
    s.ticks = 420;              /* 7 s */
    s.banks_total = 64;
    s.banks_free = 59;
    s.procs = 3;
    s.syscalls = 4242;
    s.switches = 77;
    s.spawns = 5;
    s.mli_reads = 100;
    s.mli_writes = 20;
    s.pipe_reads = 7;
    s.pipe_writes = 8;
    s.serial_overruns = 1;
    s.tmpfs_dirs = 2;
    s.tmpfs_bytes = 1024;
    s.requests = 9;
    s.posts = 2;
    s.rejects = 1;
    s.guest_files = 2;
    s.guest_bytes = 40;
    return s;
}

static int contains(const char *hay, const char *needle)
{
    return strstr(hay, needle) != NULL;
}

static void test_parse(void)
{
    struct httpd_req r;
    const char *get = "GET /status HTTP/1.0\r\nHost: a2\r\n\r\n";
    const char *post = "POST /guestbook HTTP/1.1\r\nhost: a2\r\n"
                       "Content-Type: application/x-www-form-urlencoded\r\n"
                       "Content-Length: 12\r\n\r\nname=a%26b&m=1";
    const char *incomplete = "POST /guestbook HTTP/1.0\r\nHost: a2\r\n";
    const char *badcl = "POST /guestbook HTTP/1.0\r\nContent-Length: 12x\r\n\r\n";
    const char *nocl = "POST /guestbook HTTP/1.0\r\nHost: a2\r\n\r\n";
    char longpath[240];

    check(httpd_parse(get, (int)strlen(get), &r) == 0 && !strcmp(r.method, "GET") &&
          !strcmp(r.path, "/status") && r.major == 1 && r.minor == 0 &&
          r.body_off == 0 && r.body_len == 0 && !r.form_type,
          "GET: path/version, headers not walked (only POST has a body)");
    check(httpd_parse(post, (int)strlen(post), &r) == 0 && !strcmp(r.method, "POST") &&
          r.body_off == (int)(strstr(post, "\r\n\r\n") - post) + 4 && r.body_len == 12 &&
          r.form_type == 1,
          "POST: Content-Length + form Content-Type (case-insensitive header)");
    check(httpd_parse(incomplete, (int)strlen(incomplete), &r) == 0 && r.body_off == 0,
          "incomplete head leaves body_off 0");
    check(httpd_parse(badcl, (int)strlen(badcl), &r) == 0 && r.body_len == -1,
          "non-numeric Content-Length is malformed");
    check(httpd_parse(nocl, (int)strlen(nocl), &r) == 0 && !r.form_type,
          "missing Content-Type is not form-encoded");
    check(httpd_parse("PUT / HTTP/1.0\r\n\r\n", 18, &r) == HTTPD_METHOD, "PUT is 405");
    check(httpd_parse("GARBAGE", 7, &r) == HTTPD_BADREQ, "garbage is 400");
    strcpy(longpath, "GET /");
    memset(longpath + 5, 'a', 180);
    strcpy(longpath + 185, " HTTP/1.0\r\n\r\n");
    check(httpd_parse(longpath, (int)strlen(longpath), &r) == 414, "long path is 414");
}

static void test_route(void)
{
    check(httpd_route("/") == HTTPD_OK && httpd_route("/index.html") == HTTPD_OK &&
          httpd_route("/metrics") == HTTPD_OK && httpd_route("/status") == HTTPD_OK &&
          httpd_route("/guestbook") == HTTPD_OK, "built-in routes");
    check(httpd_route("/nope") == HTTPD_NOTFOUND, "unknown route is 404");
    check(httpd_route("/../etc/passwd") == HTTPD_FORBID && httpd_route("/a/../b") == HTTPD_FORBID,
          "dot-dot is 403");
    check(httpd_route("x") == HTTPD_BADREQ, "relative path is 400");
    check(!strcmp(httpd_reason(HTTPD_TOOBIG), "Payload Too Large") &&
          !strcmp(httpd_reason(HTTPD_CTYPE), "Unsupported Media Type") &&
          !strcmp(httpd_reason(HTTPD_TOOMANY), "Too Many Requests") &&
          !strcmp(httpd_reason(HTTPD_FULL), "Insufficient Storage") &&
          !strcmp(httpd_reason(HTTPD_BUSY), "Service Unavailable") &&
          !strcmp(httpd_reason(HTTPD_ERROR), "Internal Server Error"),
          "new status reasons");
}

static void test_form(void)
{
    char name[HTTPD_NAME_MAX], msg[HTTPD_MSG_MAX], line[HTTPD_LINE_MAX];
    int ln = 0;
    const char *ok = "name=apple&message=hello+world";
    const char *esc = "message=%3Cscript%3Ealert(1)%3C%2Fscript%3E&name=%26%22%3E";
    const char *empty = "name=&message=x";
    const char *missing = "name=apple";
    const char *dup = "name=a&name=b&message=x";
    const char *badpct = "name=a&message=%zz";
    const char *rawcr = "name=a&message=one%0D%0Atwo";
    const char *highbit = "name=apple&message=h%C1llo%80";
    const char *unk = "name=apple&extra=1&message=hi";
    char big[HTTPD_POST_MAX + HTTPD_MSG_MAX];
    int i;

    check(httpd_form_decode(ok, (int)strlen(ok), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(name, "apple") && !strcmp(msg, "hello world"),
          "form: + is space");
    check(httpd_form_decode(esc, (int)strlen(esc), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(name, "&\">") , "form: %XX in the name");
    check(httpd_form_decode(esc, (int)strlen(esc), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(msg, "<script>alert(1)</script>"), "form: XSS payload decodes raw (escaped at render)");
    check(httpd_form_decode(empty, (int)strlen(empty), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "form: empty name refused");
    check(httpd_form_decode(missing, (int)strlen(missing), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "form: missing message refused");
    check(httpd_form_decode(dup, (int)strlen(dup), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "form: duplicate field refused");
    check(httpd_form_decode(badpct, (int)strlen(badpct), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "form: bad percent escape refused");
    check(httpd_form_decode(rawcr, (int)strlen(rawcr), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(msg, "one  two"), "form: raw CR/LF become spaces (one line stays one entry)");
    check(httpd_form_decode(highbit, (int)strlen(highbit), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(msg, "hAllo?"), "form: high bit stripped, 0x80 to '?'");
    check(httpd_form_decode(unk, (int)strlen(unk), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          !strcmp(name, "apple") && !strcmp(msg, "hi"), "form: unknown field ignored");
    strcpy(big, "name=apple&message=");
    for (i = 0; i < HTTPD_MSG_MAX + 1; i++)
        strcat(big, "x");
    check(httpd_form_decode(big, (int)strlen(big), name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_TOOBIG,
          "form: an over-long value is 413, not cut");
    check(httpd_form_decode("message=x", 9, name, sizeof name, msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "form: missing name refused");
}

static void test_guest_line(void)
{
    char name[HTTPD_NAME_MAX], msg[HTTPD_MSG_MAX], line[HTTPD_LINE_MAX], body[192];
    int ln = 0, i;

    check(httpd_form_decode("name=apple&message=hello", 24, name, sizeof name,
                            msg, sizeof msg, line, sizeof line, &ln) == 0 &&
          ln == 13 && !memcmp(line, "apple: hello\n", 13), "merged decode builds the line");
    check(httpd_form_decode("name=a&message=", 15, name, sizeof name,
                            msg, sizeof msg, line, sizeof line, &ln) == HTTPD_BADREQ,
          "merged decode: empty message");
    strcpy(body, "name=a&message=");
    for (i = 0; i < HTTPD_MSG_MAX + 1; i++)
        strcat(body, "x");
    check(httpd_form_decode(body, (int)strlen(body), name, sizeof name, msg, sizeof msg,
                            line, sizeof line, &ln) == HTTPD_TOOBIG,
          "merged decode: an over-long message is 413");
}

static void test_render_escape(void)
{
    struct httpd_snap s = snap();
    char out[2048];
    char tail[HTTPD_GUEST_TAIL];
    int n;

    memset(tail, '&', sizeof tail);
    n = httpd_guest_render(tail, (int)sizeof tail, 3, 300, 0, out, sizeof out);
    check(n > 0 && n < 2048, "guest render: worst-case 256 escaped bytes fit");
    check(contains(out, "&amp;&amp;&amp;"), "guest render: & escaped");
    check(contains(out, "maxlength=24") && contains(out, "method=post"), "guest render: the form");
    check(contains(out, "<a href=/>home</a>"), "guest render: links");

    n = httpd_guest_render("apple: <b>x</b>\n", (int)strlen("apple: <b>x</b>\n"), 1, 16, 0, out, sizeof out);
    check(contains(out, "apple</b> &lt;b&gt;x&lt;/b&gt;") || contains(out, "&lt;b&gt;"),
          "guest render: stored text escaped");
    /* A2-1227: the truncation banner sits before the entries and blank lines
     * are not entries (the selector hands over whole lines only). */
    n = httpd_guest_render("a&b\n\nlast\n", (int)strlen("a&b\n\nlast\n"), 4, 40, 1,
                           out, sizeof out);
    check(n > 0 && contains(out, "older entries not shown"), "guest render: trunc banner");
    check(strstr(out, "older entries not shown") < strstr(out, "<li>"),
          "guest render: banner before the entries");
    check(contains(out, "<li>a&amp;b</li>\n") && contains(out, "<li>last</li>\n") &&
          !contains(out, "<li></li>"), "guest render: blank lines are not entries");
    n = httpd_guest_render("a&b\n\nlast\n", (int)strlen("a&b\n\nlast\n"), 4, 40, 0,
                           out, sizeof out);
    check(n > 0 && !contains(out, "older entries not shown"), "guest render: no banner when complete");

    n = httpd_guest_thanks(out, sizeof out);
    check(contains(out, "Signed") && contains(out, "/guestbook"), "thanks: the small page");

    n = httpd_index(&s, out, sizeof out);
    check(n > 0 && contains(out, "tmpfs") && contains(out, "dirs") &&
          contains(out, "bank RAM free") && contains(out, "/guestbook") &&
          contains(out, "requests"), "index/status: live tmpfs, fs, counters, links");
    /* A2-1250: GET / and GET /status render this one page, so both carry the
     * tmpfs and guestbook numbers, and the byte count carries its unit. The
     * physical //e showed "tmpfs 0 dirs, 0" on GET / before the snapshot fix. */
    check(contains(out, "tmpfs 2 dirs, 1024 B</li>"),
          "index/status: the tmpfs byte count carries its unit (B)");
    check(contains(out, "guestbook 2 entries, 40 bytes</li>"),
          "index/status: the guestbook line is populated, not empty");
    check(contains(out, "httpd 9 requests, 2 posts, 1 refused</li>"),
          "index/status: this server's counters are unchanged");
        n = httpd_metrics(&s, out, sizeof out);
    check(n > 0 && contains(out, "apple2_uptime_seconds") &&
          contains(out, "apple2_serial_overruns_total"), "metrics unchanged");

    /* small caps truncate safely, never overrun */
    n = httpd_index(&s, out, 32);
    check(n > 0 && out[31] == '\0', "render truncates at a small cap");
    n = httpd_guest_render(tail, (int)sizeof tail, 1, 1, 1, out, 64);
    check(n < 0, "guest render reports a cap that cannot hold the page");
}

static void test_rate(void)
{
    struct httpd_rate r = {0, 0};
    struct httpd_rate edge = {0, 0};
    int i;

    /* A2-3615: one minute of 60 Hz ticks anchored at the first append. */
    for (i = 0; i < HTTPD_RATE_LIMIT; i++)
        check(httpd_rate_allow(&r, 60) == 1, "rate: under the limit");
    check(httpd_rate_allow(&r, 60) == 0, "rate: the 7th in the window is refused");
    check(httpd_rate_allow(&r, 120) == 0,
          "rate: a 1 s boundary does not reset the window");
    check(httpd_rate_allow(&r, 60 + HTTPD_RATE_TICKS - 1) == 0,
          "rate: still refused just before one minute");
    check(httpd_rate_allow(&r, 60 + HTTPD_RATE_TICKS) == 1,
          "rate: next minute resets");

    /* A burst straddling an absolute wall-clock minute boundary stays
     * refused instead of resetting on ticks / HTTPD_RATE_TICKS. */
    for (i = 0; i < HTTPD_RATE_LIMIT; i++)
        check(httpd_rate_allow(&edge, 3590) == 1, "rate: boundary burst under the limit");
    check(httpd_rate_allow(&edge, 3605) == 0,
          "rate: absolute minute boundary does not reset");
    check(httpd_rate_allow(&edge, 3590 + HTTPD_RATE_TICKS) == 1,
          "rate: burst window resets after a minute");
}

int main(void)
{
    test_parse();
    test_route();
    test_form();
    test_guest_line();
    test_render_escape();
    test_rate();
    printf("httpd_core: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
