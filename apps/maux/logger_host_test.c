/* Host test for apps/maux/logfmt.h (the shared logger/dmesg core).
 *
 * Compiled with the system headers, it exercises the exact RFC 3164 PRI
 * encoding, tag/message formatting, stdin-style line logging, 8 KiB-style
 * rotation, and the dmesg -n / -c tail/clear logic that ships on the 6502.
 * A2-1818 adds the runtime RFC 3164 host field: hn_read_path() first-token
 * reads (the loader logger uses on /etc/hostname), lf_set_host()/
 * lf_host_buf(), the "apple2e" fallback and host naming in every line shape.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -o /tmp/logger_host \
 *       apps/maux/logger_host_test.c && /tmp/logger_host
 */
#define _XOPEN_SOURCE 700 /* mkdtemp under -std=c99 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "logfmt.h"
#include "hostname_core.h"         /* A2-1818: hn_read_path */
#include "host_tmpdir.h"           /* A2-1698 */

/* --- mock net_send_udp sink (logfmt.h declares it; the real one is in
 * sdk/maux/common/net_udp.c) --- */
static char mu_host[64];
static unsigned char mu_data[256];
static unsigned mu_len;
static int mu_rc;

int net_send_udp(const char *hostport, const void *data, unsigned int len)
{
    snprintf(mu_host, sizeof mu_host, "%s", hostport);
    mu_len = len < sizeof mu_data ? len : (unsigned)sizeof mu_data;
    memcpy(mu_data, data, mu_len);
    return mu_rc;
}

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static long fsize(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 ? (long)st.st_size : -1;
}

static char *slurp(const char *p)
{
    static char buf[8192];
    FILE *f = fopen(p, "r");
    size_t n;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

int main(void)
{
    char dir[512];
    char out[128], in[600];
    char log[600], bak[600], rd[600], rdout[600];
    int pri;

    check(lf_parse_pri("user.notice", &pri) == 0 && pri == 13, "PRI user.notice=13");
    check(lf_parse_pri("kern.info", &pri) == 0 && pri == 6, "PRI kern.info=6");
    check(lf_parse_pri("daemon.err", &pri) == 0 && pri == 27, "PRI daemon.err=27");
    check(lf_parse_pri("user", &pri) == 0 && pri == 13, "PRI bare facility=13 (notice)");
    check(lf_parse_pri("13", &pri) == 0 && pri == 13, "PRI numeric 13");
    check(lf_parse_pri("bogus", &pri) != 0, "PRI bogus rejected");
    check(lf_parse_pri("user.bogus", &pri) != 0, "PRI bad severity rejected");

    check(lf_format_line(out, sizeof out, 13, "boot", "hello") > 0 &&
              strcmp(out, "<13>apple2e boot: hello\n") == 0,
          "RFC 3164 format line");

    /* A2-1637: the optional local timestamp sits right after the priority. */
    check(lf_format_line_at(out, sizeof out, 13, "boot", "hello",
                            "Dec 18 05:45:12 ") > 0 &&
              strcmp(out, "<13>Dec 18 05:45:12 apple2e boot: hello\n") == 0,
          "stamped RFC 3164 line");
    check(lf_format_udp_at(out, sizeof out, 27, "crond", "job",
                           "Jan  1 00:00:00 ") > 0 &&
              strcmp(out, "<27>Jan  1 00:00:00 apple2e crond: job") == 0,
          "stamped UDP datagram (no newline)");
    check(lf_format_line(out, sizeof out, 13, "boot", "hello") > 0 &&
              strcmp(out, "<13>apple2e boot: hello\n") == 0,
          "NULL stamp keeps the old wire format");

    snprintf(dir, sizeof dir, "%s/logfmt-test-XXXXXX", host_tmpdir());
    if (!mkdtemp(dir)) {
        printf("FAIL: mkdtemp\n");
        return 2;
    }
    snprintf(log, sizeof log, "%s/messages", dir);
    snprintf(bak, sizeof bak, "%s/messages.1", dir);
    snprintf(rd, sizeof rd, "%s/dmesg", dir);
    snprintf(rdout, sizeof rdout, "%s/out", dir);

    /* Rotation: cap 40 B; line "<13>apple2e t: a\n" is 18 B, so the 3rd write
     * (18+18+18=54 > 40) rotates messages -> messages.1 first. */
    lf_log_line(log, 40, 13, "t", "a", 0);
    lf_log_line(log, 40, 13, "t", "b", 0);
    lf_log_line(log, 40, 13, "t", "c", 0);
    /* each line is 17 B, so at max=40 the 3rd write (51 > 40) rotates first */
    check(strstr(slurp(bak), "<13>apple2e t: a\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: b\n") != NULL,
          "rotation moved the two prior lines to messages.1");
    check(fsize(log) == 17 && strcmp(slurp(log), "<13>apple2e t: c\n") == 0,
          "post-rotation messages holds only the new line");

    /* Second rotation must overwrite messages.1 cleanly (ProDOS MLI_RENAME
     * returns EEXIST when the target already exists, so a remove must precede
     * it). "d" -> 34 B (no rotate), "e" -> 51 B > 40 (rotate again). */
    lf_log_line(log, 40, 13, "t", "d", 0);
    lf_log_line(log, 40, 13, "t", "e", 0);
    check(strstr(slurp(bak), "<13>apple2e t: c\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: d\n") != NULL &&
              strstr(slurp(bak), "<13>apple2e t: a\n") == NULL,
          "second rotation overwrites messages.1 (no stale lines)");
    check(strcmp(slurp(log), "<13>apple2e t: e\n") == 0,
          "post-second-rotation messages holds only the new line");

    /* stdin-style line logging through lf_log_stream. */
    snprintf(in, sizeof in, "%s/stdin.txt", dir);
    {
        FILE *w = fopen(in, "w");
        fputs("line one\r\nline two\n", w);
        fclose(w);
    }
    {
        FILE *r = fopen(in, "r");
        lf_log_stream(r, log, 0, 14, "pipe", 0);
        fclose(r);
    }
    check(strstr(slurp(log), "<14>apple2e pipe: line one\n") != NULL &&
              strstr(slurp(log), "<14>apple2e pipe: line two\n") != NULL,
          "lf_log_stream logged both stdin lines (CR stripped)");

    /* dmesg: build 3 lines, tail last 2 (-n 2), then tail all + clear (-c). */
    {
        FILE *w = fopen(rd, "w");
        fputs("boot 1\nboot 2\nboot 3\n", w);
        fclose(w);
    }
    {
        FILE *o = fopen(rdout, "w");
        lf_tail(rd, 2, 0, o);
        fclose(o);
    }
    check(strcmp(slurp(rdout), "boot 2\nboot 3\n") == 0, "dmesg -n 2 prints last 2 lines");
    check(fsize(rd) == 21, "dmesg (no -c) leaves the file intact");
    {
        FILE *o = fopen(rdout, "w");
        lf_tail(rd, 0, 1, o);
        fclose(o);
    }
    check(strcmp(slurp(rdout), "boot 1\nboot 2\nboot 3\n") == 0, "dmesg prints all with no -n");
    check(fsize(rd) == 0, "dmesg -c truncates the file after printing");

    /* -H host[:port] normalization. */
    {
        char hp[64];
        check(lf_normalize_hostport("127.0.0.1", hp, sizeof hp) == 0 &&
                  strcmp(hp, "127.0.0.1:514") == 0, "-H host defaults to :514");
        check(lf_normalize_hostport("203.0.113.10:1514", hp, sizeof hp) == 0 &&
                  strcmp(hp, "203.0.113.10:1514") == 0, "-H host:1514 kept");
        check(lf_normalize_hostport("", hp, sizeof hp) != 0, "empty -H rejected");
        check(lf_normalize_hostport(":514", hp, sizeof hp) != 0, "empty host rejected");
        check(lf_normalize_hostport("h:", hp, sizeof hp) != 0, "missing port rejected");
        check(lf_normalize_hostport("h:0", hp, sizeof hp) != 0, "port 0 rejected");
        check(lf_normalize_hostport("h:70000", hp, sizeof hp) != 0, "port >65535 rejected");
        check(lf_normalize_hostport("h:abc", hp, sizeof hp) != 0, "non-numeric port rejected");
    }

    /* RFC 3164 UDP datagram + error propagation via the mock. */
    mu_rc = 0;
    check(lf_send_udp("127.0.0.1:514", 13, "boot", "hello") == 0, "UDP send ok");
    check(strcmp(mu_host, "127.0.0.1:514") == 0 && mu_len == 23 &&
              memcmp(mu_data, "<13>apple2e boot: hello", 23) == 0,
          "UDP payload is <pri>host tag: msg (no trailing newline)");
    {
        char msgbuf[400], hp[64];
        memset(msgbuf, 'x', sizeof msgbuf - 1);
        msgbuf[sizeof msgbuf - 1] = '\0';
        lf_normalize_hostport("203.0.113.1:1514", hp, sizeof hp);
        lf_send_udp(hp, 13, "t", msgbuf);
        check(mu_len <= 192 - strlen(hp) - 1, "UDP payload capped to 192 - len(hostport) - 1");
    }
    mu_rc = -1;
    check(lf_send_udp("127.0.0.1:514", 13, "t", "x") < 0, "net_send_udp < 0 propagates");

    /* A2-1818: the RFC 3164 host field is runtime state -- the first token
     * of /etc/hostname (hn_read_path, the loader logger calls at startup)
     * with the LF_HOST "apple2e" fallback when it is missing/empty. */
    {
        char hf[600], hb[LF_HOST_MAX], hlog[600];
        FILE *f;

        snprintf(hf, sizeof hf, "%s/hostname", dir);

        /* hn_read_path: first token, leading/trailing whitespace + CRLF. */
        f = fopen(hf, "w");
        fputs("a2e0\n", f);
        fclose(f);
        check(hn_read_path(hf, hb, sizeof hb) == 4 && strcmp(hb, "a2e0") == 0,
              "hn_read_path: a2e0 from an /etc/hostname body");
        f = fopen(hf, "w");
        fputs("  a2e0.wozix.org \r\n", f);
        fclose(f);
        check(hn_read_path(hf, hb, sizeof hb) == 14 &&
                  strcmp(hb, "a2e0.wozix.org") == 0,
              "hn_read_path: whitespace-skipped first token (FQDN kept whole)");
        f = fopen(hf, "w");
        fclose(f);
        check(hn_read_path(hf, hb, sizeof hb) == 0, "hn_read_path: empty file -> 0");
        f = fopen(hf, "w");
        fputs(" \t\r\n", f);
        fclose(f);
        check(hn_read_path(hf, hb, sizeof hb) == 0, "hn_read_path: blank file -> 0");
        check(hn_read_path("/nonexistent/a21818", hb, sizeof hb) == 0,
              "hn_read_path: missing file -> 0");

        /* Loader -> formatter: a2e0 reaches every line shape. */
        lf_set_host(NULL);
        check(strcmp(lf_host_buf(), "apple2e") == 0, "host defaults to apple2e");
        f = fopen(hf, "w");
        fputs("a2e0\n", f);
        fclose(f);
        if (hn_read_path(hf, hb, sizeof hb) > 0)
            lf_set_host(hb);
        check(strcmp(lf_host_buf(), "a2e0") == 0, "hn_read_path -> lf_set_host picks a2e0");
        check(lf_format_line(out, sizeof out, 13, "boot", "hello") > 0 &&
                  strcmp(out, "<13>a2e0 boot: hello\n") == 0,
              "line names the configured host (a2e0)");
        check(lf_format_line_at(out, sizeof out, 13, "boot", "hello",
                                "Dec 18 05:45:12 ") > 0 &&
                  strcmp(out, "<13>Dec 18 05:45:12 a2e0 boot: hello\n") == 0,
              "stamped line names the configured host");
        check(lf_format_udp_at(out, sizeof out, 27, "crond", "job",
                               "Jan  1 00:00:00 ") > 0 &&
                  strcmp(out, "<27>Jan  1 00:00:00 a2e0 crond: job") == 0,
              "UDP datagram names the configured host");

        /* Custom hostnames, reset semantics, over-long truncation. */
        lf_set_host("lab-42");
        check(lf_format_line(out, sizeof out, 13, "t", "m") > 0 &&
                  strcmp(out, "<13>lab-42 t: m\n") == 0,
              "custom hostname (lab-42) respected");
        lf_set_host("a2e0.wozix.org");
        check(strcmp(lf_host_buf(), "a2e0.wozix.org") == 0, "dotted FQDN token kept whole");
        lf_set_host("");
        check(strcmp(lf_host_buf(), "apple2e") == 0, "empty host -> apple2e");
        lf_set_host(NULL);
        check(strcmp(lf_host_buf(), "apple2e") == 0, "NULL host -> apple2e");
        {
            char big[LF_HOST_MAX + 16];

            memset(big, 'a', sizeof big - 1);
            big[sizeof big - 1] = '\0';
            lf_set_host(big);
            check(strlen(lf_host_buf()) == LF_HOST_MAX - 1,
                  "over-long host truncated to LF_HOST_MAX-1");
        }
        lf_set_host(NULL);

        /* The whole write paths use the host field too. */
        lf_set_host("a2e0");
        snprintf(hlog, sizeof hlog, "%s/hostlog", dir);
        check(lf_log_line_at(hlog, 0, 13, "boot", "hello", NULL, NULL) == 0 &&
                  strcmp(slurp(hlog), "<13>a2e0 boot: hello\n") == 0,
              "lf_log_line_at writes the configured host");
        mu_rc = 0;
        check(lf_send_udp("127.0.0.1:514", 13, "boot", "hello") == 0 &&
                  mu_len == 20 &&
                  memcmp(mu_data, "<13>a2e0 boot: hello", 20) == 0,
              "UDP payload carries the configured host");
        lf_set_host(NULL);
        mu_rc = 0;
    }

    printf("logger_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
