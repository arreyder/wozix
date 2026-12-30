/* demo_core_host_test.c -- host tests for the A2-670 Fun & Demo cores.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux demo_core_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "httpd_core.h"
#include "banner_core.h"
#include "fortune_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static struct httpd_snap snap(void)
{
    struct httpd_snap s;
    memset(&s, 0, sizeof s);
    s.hostname = "apple2e";
    s.ticks = 120;              /* 2 seconds */
    s.banks_total = 63;
    s.banks_free = 3;
    s.syscalls = 1234;
    s.switches = 56;
    s.mli_reads = 7;
    s.mli_writes = 8;
    s.pipe_reads = 9;
    s.pipe_writes = 10;
    s.procs = 2;
    s.serial_overruns = 1;
    return s;
}

static void test_httpd(void)
{
    struct httpd_req r;
    struct httpd_snap s = snap();
    char buf[4096];
    int n;

    check(httpd_parse("GET / HTTP/1.0\r\n\r\n", 18, &r) == 0, "httpd: a plain GET parses");
    check(strcmp(r.method, "GET") == 0 && strcmp(r.path, "/") == 0 && r.major == 1 && r.minor == 0,
          "httpd: method, path and version");
    check(httpd_parse("GET /?q=1 HTTP/1.0\r\n", 19, &r) == 0 && strcmp(r.path, "/") == 0,
          "httpd: the query string is not part of the path");
    check(httpd_parse("HEAD /metrics HTTP/1.1\r\n", 23, &r) == 0 && strcmp(r.method, "HEAD") == 0,
          "httpd: HEAD is accepted");
    check(httpd_parse("PUT / HTTP/1.0\r\n", 16, &r) == HTTPD_METHOD, "httpd: a bad method is 405");
    check(httpd_parse("POST /guestbook HTTP/1.0\r\n", 26, &r) == 0 && !strcmp(r.method, "POST") &&
          !strcmp(r.path, "/guestbook"), "httpd: POST parses (the guestbook takes it)");
    check(httpd_parse("GARBAGE\r\n", 9, &r) == HTTPD_BADREQ, "httpd: a malformed request is 400");
    check(httpd_parse("GET ", 4, &r) == HTTPD_BADREQ, "httpd: a truncated request is 400");
    check(httpd_parse("NOLEAD HTTP/1.0\r\n", 16, &r) == HTTPD_BADREQ, "httpd: a path must start with /");
    {
        char big[400];
        int i;
        for (i = 0; i < 6; i++)
            memcpy(big + i * 4, "GET ", 4);
        big[4] = '/';
        for (i = 5; i < 320; i++)
            big[i] = 'a';
        memcpy(big + 320, " HTTP/1.0\r\n", 11);
        check(httpd_parse(big, 331, &r) == 414, "httpd: a path that does not fit is 414");
    }

    check(httpd_route("/") == HTTPD_OK, "httpd: / routes");
    check(httpd_route("/index.html") == HTTPD_OK, "httpd: /index.html routes");
    check(httpd_route("/metrics") == HTTPD_OK, "httpd: /metrics routes");
    check(httpd_route("/nope") == HTTPD_NOTFOUND, "httpd: an unknown route is 404");
    check(httpd_route("/../etc/passwd") == HTTPD_FORBID, "httpd: .. is 403");
    check(httpd_route("/a/../b") == HTTPD_FORBID, "httpd: a hidden .. is 403");
    check(httpd_route("relative") == HTTPD_BADREQ, "httpd: a non-absolute path is 400");

    n = httpd_head(HTTPD_OK, "text/html", 42, buf, sizeof buf);
    check(n > 0 && strstr(buf, "HTTP/1.0 200 OK") && strstr(buf, "Content-Type: text/html") &&
          strstr(buf, "Content-Length: 42"), "httpd: the response head");
    n = httpd_error(HTTPD_NOTFOUND, buf, sizeof buf);
    check(n > 0 && strstr(buf, "404 Not Found") &&
          strstr(buf, "Served by a 1983 Apple IIe (Wozix)"), "httpd: the 404 page");
    check(httpd_error(HTTPD_OK, buf, 16) == 0, "httpd: a short buffer is refused");

    n = httpd_metrics(&s, buf, sizeof buf);
    check(n > 0, "httpd: /metrics renders");
    check(!!strstr(buf, "# HELP apple2_uptime_seconds Seconds since boot"), "httpd: a HELP line");
    check(!!strstr(buf, "# TYPE apple2_syscalls_total counter"), "httpd: a TYPE line");
    check(!!strstr(buf, "apple2_uptime_seconds 2"), "httpd: uptime is ticks/60");
    check(!!strstr(buf, "apple2_ramworks_banks_total 63") &&
          strstr(buf, "apple2_ramworks_banks_used 60") &&
          strstr(buf, "apple2_ramworks_banks_free 3"), "httpd: the bank gauges");
    check(!!strstr(buf, "apple2_syscalls_total 1234") &&
          strstr(buf, "apple2_context_switches_total 56"), "httpd: the syscall and switch counters");
    check(!!strstr(buf, "apple2_disk_reads_total 7") && strstr(buf, "apple2_disk_writes_total 8"),
          "httpd: the disk counters");
    check(!!strstr(buf, "apple2_pipe_reads_total 9") && strstr(buf, "apple2_pipe_writes_total 10"),
          "httpd: the pipe counters");
    check(!!strstr(buf, "apple2_procs_active 2"), "httpd: the process gauge");
    check(!!strstr(buf, "apple2_serial_overruns_total 1"), "httpd: the overrun counter");
    {   /* every name the brief lists must be present */
        static const char *names[] = {
            "apple2_uptime_seconds", "apple2_ramworks_banks_total", "apple2_ramworks_banks_used",
            "apple2_ramworks_banks_free", "apple2_syscalls_total", "apple2_context_switches_total",
            "apple2_disk_reads_total", "apple2_disk_writes_total", "apple2_pipe_reads_total",
            "apple2_pipe_writes_total", "apple2_procs_active", "apple2_serial_overruns_total"
        };
        int i, ok = 1;
        for (i = 0; i < 12; i++)
            if (!strstr(buf, names[i]))
                ok = 0;
        check(ok, "httpd: all twelve Prometheus metrics are exported");
    }
    check(httpd_metrics(&s, buf, 32) == -1, "httpd: a short metrics buffer is refused");

    n = httpd_index(&s, buf, sizeof buf);
    check(n > 0 && strstr(buf, "Served by a 1983 Apple IIe (Wozix)"),
          "httpd: the index page signs itself");
    check(!!strstr(buf, "apple2e") && !!strstr(buf, "uptime 2 s") && !!strstr(buf, "2 processes"),
          "httpd: the index shows the host, uptime and processes");
    check(!!strstr(buf, "60 used, 3 free of 63"), "httpd: the index bank line");
    check(!!strstr(buf, "<a href=/metrics>"), "httpd: the index links to /metrics");
    check(!!strstr(buf, "disk reads 7") && strstr(buf, "pipe writes 10"),
          "httpd: the index counters");
}

static void test_banner(void)
{
    char line[256];

    check(BN_FONT_N >= 38, "banner: the font covers A-Z, 0-9 and punctuation");
    check(bn_count("APPLE IIE") == 9, "banner: the glyph count");
    check(bn_width("A", 80) == 5, "banner: one glyph is five columns");
    check(bn_width("AB", 80) == 11, "banner: two glyphs are eleven columns");
    check(bn_width("APPLE IIE", 80) == 9 * 6 - 1, "banner: APPLE IIE fits 80 columns");
    check(bn_width("ABCDEFGHIJKLM", 80) == 13 * 6 - 1, "banner: thirteen glyphs fit 80 columns");
    check(bn_width("ABCDEFGHIJKLMN", 80) < 0, "banner: fourteen glyphs are 83 columns and do not fit");
    check(bn_width("ABC", 4) < 0, "banner: a narrow -w refuses the text");
    check(BN_LINES("A") == 7, "banner: a banner is seven lines");
    check(BN_LINES("") == 0, "banner: an empty banner prints nothing");

    check(bn_line("A", 0, line, sizeof line) == 5 && strcmp(line, " ### ") == 0,
          "banner: row 0 of A");
    check(bn_line("A", 3, line, sizeof line) == 5 && strcmp(line, "#####") == 0,
          "banner: the crossbar of A");
    check(bn_line("a", 0, line, sizeof line) == 5 && strcmp(line, " ### ") == 0,
          "banner: lowercase folds to uppercase");
    check(bn_line("AB", 0, line, sizeof line) == 11 && strcmp(line, " ###  #### ") == 0,
          "banner: two glyphs are spaced by one column");
    check(bn_line("A@B", 0, line, sizeof line) == 17, "banner: an unknown glyph is a question mark");
    check(bn_line("A", 7, line, sizeof line) < 0, "banner: row 7 does not exist");
    check(bn_line("A", 0, line, 4) < 0, "banner: a short buffer is refused");
    check(bn_line("APPLE IIE", 6, line, sizeof line) > 0 &&
          strcmp(line, " # # # # #  # # #  # #### # #  #####") != 0,
          "banner: the last row renders");
}

static void test_fortune(void)
{
    static const char text[] = "%\nAlpha\nline two\n%\nBeta\n";
    char out[FORTUNE_MAX];
    int n;

    check(fortune_count(text, (int)sizeof text - 1) == 2, "fortune: two cookies are counted");
    n = fortune_get(text, (int)sizeof text - 1, 0, out, sizeof out);
    check(n > 0 && strcmp(out, "Alpha\nline two") == 0, "fortune: the first cookie (multi-line)");
    n = fortune_get(text, (int)sizeof text - 1, 1, out, sizeof out);
    check(n > 0 && strcmp(out, "Beta") == 0, "fortune: the second cookie");
    check(fortune_get(text, (int)sizeof text - 1, 2, out, sizeof out) < 0,
          "fortune: an out-of-range cookie is refused");
    check(fortune_count("", 0) == 0, "fortune: an empty file has no cookies");
    check(fortune_count("One only\n", 9) == 1, "fortune: a single cookie without a separator");
    check(fortune_get("One only\n", 9, 0, out, sizeof out) > 0 &&
          strcmp(out, "One only") == 0, "fortune: a single cookie parses");
    check(fortune_get(text, (int)sizeof text - 1, 0, out, 4) < 0,
          "fortune: a short buffer is refused");

    check(FORTUNE_BUILTIN_N == 20, "fortune: the built-in table has twenty cookies");
    check(fortune_builtin[0] != 0 && strlen(fortune_builtin[0]) > 10, "fortune: the first cookie is real");
    check(fortune_pick(7, 5) == 2 && fortune_pick(7, 5) == 2, "fortune: the choice is deterministic");
    check(fortune_pick(123456789, 20) >= 0 && fortune_pick(123456789, 20) < 20,
          "fortune: the choice is in range");
    check(fortune_pick(5, 0) == 0, "fortune: an empty table picks 0");
}

int main(void)
{
    test_httpd();
    test_banner();
    test_fortune();
    printf("demo_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
