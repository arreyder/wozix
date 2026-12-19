/* Host test for apps/maux/lanfmt.h (the shared httpget/timesync core).
 *
 * Exercises URL parsing, CRLFCRLF header/body splitting across chunked reads,
 * HTTP status parsing, RFC 868 + SNTP time decoding (known KATs incl. leap
 * years), and a live loopback TCP exchange against a tiny forked test server.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -o /tmp/lan_host \
 *       apps/maux/lan_utils_host_test.c && /tmp/lan_host
 */
#define _DEFAULT_SOURCE 1
#define _XOPEN_SOURCE 700
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "lanfmt.h"
#include "cogs_time.h"
#include "host_tmpdir.h"           /* A2-1698 */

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

static int fmt_is(unsigned long secs, int from1900, const char *want)
{
    char out[40];
    if (lan_format_unix(secs, from1900, out, sizeof out) != 0)
        return 0;
    return strcmp(out, want) == 0;
}

/* A2-1361: A2CoGS TIME ($05)/LOCALTIME ($0F)/PREFS ($06) reply parsing.
 * Builds raw frames and checks the epoch conversion, the validity gates,
 * truncated/oversize/malformed frames and the clean no-clock fallback. */
static unsigned cogs_test_frame(unsigned char *out, unsigned char op,
                                const unsigned char *p, unsigned n)
{
    unsigned i;
    out[0] = op;
    out[1] = (unsigned char)n;
    out[2] = (unsigned char)(n >> 8);
    for (i = 0; i < n; ++i)
        out[i + 3] = p[i];
    return 3u + n;
}

static void cogs_time_checks(void)
{
    unsigned long u;
    int tz;
    unsigned char f[64];

    /* A2-1403: the OWNER.md "1904-epoch fixup" by value -- 1904-01-01 is
     * 2,082,844,800 s before 1970, not the RFC-868 2208988800, and a
     * LOCALTIME exactly at the 1904 epoch is Unix 0. */
    check(COGS_EPOCH_1904 == 2082844800UL,
          "A2-1403: COGS_EPOCH_1904 is 2082844800");
    check(COGS_EPOCH_1904 != 2208988800UL,
          "A2-1403: the 1900/RFC-868 epoch is not the CoGS epoch");
    {
        static const unsigned char epoch[] = {1, 1, 0x80, 0xB0, 0x25, 0x7C};
        check(cogs_localtime_payload(epoch, 6, 0, &u) == 0 && u == 0,
              "A2-1403: LOCALTIME at the 1904 epoch is Unix 0");
    }

    /* TIME ($85): 4-byte LE Unix UTC, leap-day KATs (2024 and 2000). */
    {
        static const unsigned char leap2024[] = {0x00, 0xC9, 0xDF, 0x65};
        static const unsigned char leap2000[] = {0xC0, 0xB4, 0xBB, 0x38};
        check(cogs_time_payload(leap2024, 4, &u) == 0 && u == 1709164800UL &&
                  fmt_is(u, 0, "2024-02-29 00:00:00 UTC"), "CoGS TIME 2024-02-29 (leap)");
        check(cogs_time_payload(leap2000, 4, &u) == 0 && u == 951825600UL &&
                  fmt_is(u, 0, "2000-02-29 12:00:00 UTC"), "CoGS TIME 2000-02-29 (century leap)");
    }
    {
        static const unsigned char zero[] = {0, 0, 0, 0};
        static const unsigned char max[] = {0x00, 0x57, 0x86, 0xF4}; /* 2100-01-01 */
        static const unsigned char over[] = {0x80, 0xA8, 0x87, 0xF4}; /* 2100-01-02 */
        check(cogs_time_payload(zero, 4, &u) != 0, "CoGS TIME zero (no NTP) rejected");
        check(cogs_time_payload(zero, 3, &u) != 0, "CoGS TIME truncated rejected");
        check(cogs_time_payload(max, 4, &u) == 0 && u == COGS_UNIX_MAX,
              "CoGS TIME upper bound accepted");
        check(cogs_time_payload(over, 4, &u) != 0, "CoGS TIME past bound rejected");
    }

    /* PREFS ($86): signed minutes at reply payload 3..4. */
    {
        static const unsigned char west[] = {0, 4, 1, 0xD4, 0xFE}; /* -300 */
        static const unsigned char east[] = {0, 4, 1, 0x4A, 0x01}; /* +330 */
        static const unsigned char failed[] = {7, 4, 1, 0xD4, 0xFE};
        check(cogs_prefs_tz(west, 5, &tz) == 0 && tz == -300, "CoGS PREFS tz -300 min");
        check(cogs_prefs_tz(east, 5, &tz) == 0 && tz == 330, "CoGS PREFS tz +330 min");
        check(cogs_prefs_tz(failed, 5, &tz) != 0, "CoGS PREFS non-zero result rejected");
        check(cogs_prefs_tz(west, 4, &tz) != 0, "CoGS PREFS truncated rejected");
    }

    /* LOCALTIME ($8F): valid,auto,secs1904; UTC = local - tz offset. */
    {
        static const unsigned char west[] = {1, 1, 0x30, 0x33, 0x05, 0xE2};
        unsigned long local = 1709164800UL + COGS_EPOCH_1904 + 330UL * 60UL;
        unsigned char e[6];
        static const unsigned char invalid[] = {0, 1, 0x30, 0x33, 0x05, 0xE2};
        static const unsigned char short5[] = {1, 1, 0x30, 0x33, 0x05};
        static const unsigned char pre[] = {1, 1, 0, 0, 0, 0};
        e[0] = 1; e[1] = 1;
        e[2] = (unsigned char)local; e[3] = (unsigned char)(local >> 8);
        e[4] = (unsigned char)(local >> 16); e[5] = (unsigned char)(local >> 24);
        check(cogs_localtime_payload(west, 6, -300, &u) == 0 && u == 1709164800UL &&
                  fmt_is(u, 0, "2024-02-29 00:00:00 UTC"), "CoGS LOCALTIME tz -300 -> UTC");
        check(cogs_localtime_payload(e, 6, 330, &u) == 0 && u == 1709164800UL,
              "CoGS LOCALTIME tz +330 -> UTC");
        check(cogs_localtime_payload(invalid, 6, 0, &u) != 0, "CoGS LOCALTIME valid=0 rejected");
        check(cogs_localtime_payload(short5, 5, 0, &u) != 0, "CoGS LOCALTIME truncated rejected");
        check(cogs_localtime_payload(pre, 6, 0, &u) != 0, "CoGS LOCALTIME pre-1904 rejected");
    }

    /* Source selection: TIME first, LOCALTIME fallback, clean no-clock. */
    {
        static const unsigned char timepay[] = {0x00, 0xC9, 0xDF, 0x65};
        static const unsigned char localpay[] = {1, 1, 0x30, 0x33, 0x05, 0xE2};
        static const unsigned char zero[] = {0, 0, 0, 0};
        check(cogs_choose_time(timepay, 4, localpay, 6, -300, &u) == 0 && u == 1709164800UL,
              "CoGS prefers TIME over LOCALTIME");
        check(cogs_choose_time(zero, 4, localpay, 6, -300, &u) == 0 && u == 1709164800UL,
              "CoGS falls back to LOCALTIME when TIME is zero");
        check(cogs_choose_time(0, 0, 0, 0, 0, &u) != 0, "CoGS absent/zero is a clean no-clock");
    }

    /* Frame scanner: an event ahead of the reply, truncation, oversize. */
    {
        static const unsigned char event[] = {0xAA, 0xBB};
        static const unsigned char timepay[] = {0x00, 0xC9, 0xDF, 0x65};
        unsigned n, pos = 0, plen, poff;
        unsigned char op;
        n = cogs_test_frame(f, 0x97, event, 2);
        n += cogs_test_frame(f + n, 0x85, timepay, 4);
        check(cogs_frame_at(f, n, &pos, &op, &plen, &poff) == 0 && op == 0x97 && plen == 2,
              "CoGS frame scan skips an event");
        check(cogs_frame_at(f, n, &pos, &op, &plen, &poff) == 0 && op == 0x85 && plen == 4 &&
                  cogs_time_payload(f + poff, plen, &u) == 0 && u == 1709164800UL,
              "CoGS frame scan reaches the TIME reply");
        check(cogs_frame_at(f, n, &pos, &op, &plen, &poff) == 1, "CoGS frame scan at end asks for more");
        {
            unsigned char g[16];
            unsigned gn = cogs_test_frame(g, 0x85, timepay, 4);
            pos = 0;
            check(cogs_frame_at(g, gn - 1, &pos, &op, &plen, &poff) == 1,
                  "CoGS truncated frame detected");
        }
        f[0] = 0x85; f[1] = 0x01; f[2] = 0x08;          /* LEN = 0x0801 > 2048 */
        pos = 0;
        check(cogs_frame_at(f, 7, &pos, &op, &plen, &poff) == -1, "CoGS oversize LEN is malformed");
    }
}

/* Fork a one-shot HTTP server that sends resp in two chunks; connect, read,
 * split headers/body with the shared logic, and return the status. */
static int loopback_http(const char *resp, char *body, unsigned bodycap, int *status)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    int ls, c, cport, r, blen = 0;
    lan_hdrscan_t scan;
    static char hdr[LAN_HDR_MAX];
    static char buf[512];
    pid_t pid;

    ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0)
        return -1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(0x7f000001u); /* 127.0.0.1 */
    if (bind(ls, (struct sockaddr *)&a, sizeof a) != 0 || listen(ls, 1) != 0) {
        close(ls);
        return -1;
    }
    if (getsockname(ls, (struct sockaddr *)&a, &alen) != 0) {
        close(ls);
        return -1;
    }
    cport = ntohs(a.sin_port);

    pid = fork();
    if (pid == 0) {
        int s = accept(ls, 0, 0);
        unsigned n = (unsigned)strlen(resp), half = n / 2;
        if (s >= 0) {
            send(s, resp, half, 0);
            usleep(20000);
            send(s, resp + half, n - half, 0);
            close(s);
        }
        close(ls);
        _exit(0);
    }
    close(ls);

    c = socket(AF_INET, SOCK_STREAM, 0);
    a.sin_port = htons((unsigned short)cport);
    if (connect(c, (struct sockaddr *)&a, sizeof a) != 0) {
        close(c);
        waitpid(pid, 0, 0);
        return -1;
    }
    *status = -1;
    lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
    while ((r = (int)recv(c, buf, sizeof buf, 0)) > 0) {
        unsigned used = 0, j = 0;
        if (!scan.done) {
            if (lan_hdrscan_feed(&scan, (const unsigned char *)buf, (unsigned)r, &used) == 1) {
                hdr[scan.hlen] = '\0';
                *status = lan_http_status(hdr);
                j = used;
            } else {
                continue;
            }
        }
        while (j < (unsigned)r && (unsigned)blen + 1 < bodycap)
            body[blen++] = buf[j++];
    }
    close(c);
    waitpid(pid, 0, 0);
    body[blen < (int)bodycap ? blen : (int)bodycap - 1] = '\0';
    return 0;
}

int main(void)
{
    char host[LAN_HOST_MAX], path[LAN_PATH_MAX];
    unsigned port;
    char body[256];
    int status;
    unsigned char pkt[48];
    const char *resp200 = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello";
    const char *resp404 = "HTTP/1.1 404 Not Found\r\nContent-Length: 3\r\n\r\noops";
    long he;

    /* URL parsing */
    check(lan_parse_url("http://example.com", host, sizeof host, &port, path, sizeof path) == 0 &&
              strcmp(host, "example.com") == 0 && port == 80 && strcmp(path, "/") == 0,
          "URL host + defaults");
    check(lan_parse_url("http://example.com:8080/a/b", host, sizeof host, &port, path, sizeof path) == 0 &&
              strcmp(host, "example.com") == 0 && port == 8080 && strcmp(path, "/a/b") == 0,
          "URL custom port + path");
    check(lan_parse_url("http://203.0.113.5/x:y", host, sizeof host, &port, path, sizeof path) == 0 &&
              strcmp(host, "203.0.113.5") == 0 && port == 80 && strcmp(path, "/x:y") == 0,
          "URL colon in path is not a port");
    check(lan_parse_url("https://example.com", host, sizeof host, &port, path, sizeof path) != 0,
          "non-http scheme rejected");
    check(lan_parse_url("http://", host, sizeof host, &port, path, sizeof path) != 0,
          "empty host rejected");
    check(lan_parse_url("http://h:8x/", host, sizeof host, &port, path, sizeof path) != 0,
          "bad port rejected");
    check(lan_parse_url("http://h:65535/", host, sizeof host, &port, path, sizeof path) == 0 &&
              port == 65535u, "the last port");

    /* CRLFCRLF split across arbitrary chunk boundaries */
    he = lan_head_end(resp200, (unsigned)strlen(resp200));
    check(he == 38, "lan_head_end finds the terminator");
    check(lan_head_end(resp200, 20) == -1, "lan_head_end -1 for a partial buffer");

    /* HTTP status parsing */
    check(lan_http_status("HTTP/1.1 200 OK\r\n") == 200, "status 200");
    check(lan_http_status("HTTP/1.0 404 Not Found\r\n") == 404, "status 404");
    check(lan_http_status("garbage") == -1, "bad status line -1");

    /* RFC 868 / unix formatting KATs */
    check(fmt_is(0, 0, "1970-01-01 00:00:00 UTC"), "unix 0");
    check(fmt_is(1000000000UL, 0, "2001-09-09 01:46:40 UTC"), "unix 1e9");
    check(fmt_is(946684800UL, 0, "2000-01-01 00:00:00 UTC"), "unix 2000-01-01");
    check(fmt_is(1582977600UL, 0, "2020-02-29 12:00:00 UTC"), "unix 2020-02-29 (leap)");
    check(fmt_is(1767225600UL, 0, "2026-01-01 00:00:00 UTC"), "unix 2026-01-01");
    check(fmt_is(2208988800UL, 1, "1970-01-01 00:00:00 UTC"), "RFC 868 epoch");
    check(fmt_is(2208988800UL + 1767225600UL, 1, "2026-01-01 00:00:00 UTC"), "RFC 868 2026");
    check(lan_format_unix(2208988799UL, 1, host, sizeof host) == -1, "RFC 868 pre-1970 rejected");

    /* settime's parser: digits, or a UTC civil date */
    {
        unsigned long u = 0;

        check(lan_parse_unix("1767225600", &u) == 0 && u == 1767225600UL, "parse digits");
        check(lan_parse_unix("2026-01-01 00:00:00", &u) == 0 && u == 1767225600UL, "parse 2026-01-01");
        check(lan_parse_unix("2026-12-11T19:30:05", &u) == 0 && u == 1797017405UL, "parse with a T");
        check(lan_parse_unix("1970-01-01", &u) == 0 && u == 0, "parse a date alone");
        check(lan_parse_unix("2024-02-29 23:59:59", &u) == 0 && u == 1709251199UL, "parse a leap day");
        check(lan_parse_unix("2026-13-01", &u) == -1 && lan_parse_unix("2026-01", &u) == -1 &&
              lan_parse_unix("junk", &u) == -1 && lan_parse_unix("", &u) == -1 &&
              lan_parse_unix("2026-01-01 25:00:00", &u) == -1 && lan_parse_unix("1969-12-31", &u) == -1,
              "parse refuses what is not a time");
        check(lan_format_unix(1797017405UL, 0, host, sizeof host) == 0 &&
              strcmp(host, "2026-12-11 19:30:05 UTC") == 0, "format agrees with parse");
    }

    /* SNTP build/parse roundtrip + fixed packet */
    lan_sntp_build(pkt, 0x12345678UL);
    check(pkt[0] == 0x1B, "SNTP client mode byte 0x1B");
    check(pkt[40] == 0x12 && pkt[41] == 0x34 && pkt[42] == 0x56 && pkt[43] == 0x78,
          "SNTP transmit timestamp big-endian");
    check(lan_sntp_parse(pkt) == 0x12345678UL, "SNTP parse roundtrip");

    /* live loopback TCP, response delivered in two chunks */
    check(loopback_http(resp200, body, sizeof body, &status) == 0 &&
              status == 200 && strcmp(body, "hello") == 0,
          "loopback HTTP 200 headers/body split");
    check(loopback_http(resp404, body, sizeof body, &status) == 0 &&
              status == 404 && strcmp(body, "oops") == 0,
          "loopback HTTP 404 split");

    /* A2-728 streaming scanner: oversized headers stream/discard past
     * the capture cap; terminator found at any chunk split; LFLF too. */
    {
        char hdr[LAN_HDR_MAX];
        lan_hdrscan_t scan;
        unsigned used = 0, off, split;
        int rc, all_ok;

        /* normal header, one shot */
        lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
        rc = lan_hdrscan_feed(&scan, (const unsigned char *)"HTTP/1.1 200 OK\r\n\r\nbody", 23, &used);
        check(rc == 1 && scan.hlen == 19 && used == 19 &&
                  strncmp(hdr, "HTTP/1.1 200 OK\r\n\r\n", 19) == 0,
              "hdrscan normal header; body offset reported");

        /* terminator straddling every split point (incl. byte-at-a-time) */
        {
            const char *resp = "HTTP/1.0 200 OK\r\nContent-Length: 5\r\n\r\nhello";
            unsigned rlen = (unsigned)strlen(resp);
            all_ok = 1;
            for (split = 0; split <= rlen; ++split) {
                unsigned u1 = 0, u2 = 0;
                int r1, r2;
                lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
                r1 = lan_hdrscan_feed(&scan, (const unsigned char *)resp, split, &u1);
                r2 = lan_hdrscan_feed(&scan, (const unsigned char *)resp + split,
                                      rlen - split, &u2);
                if (split < 38) {
                    if (r1 != 0 || u1 != split || r2 != 1 || u2 != 38 - split)
                        all_ok = 0;
                } else {
                    if (r1 != 1 || u1 != 38)
                        all_ok = 0;
                    (void)r2;
                }
                if (scan.hlen != 38)
                    all_ok = 0;
            }
            check(all_ok, "hdrscan terminator found at every chunk split");
        }

        /* LFLF terminator */
        lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
        rc = lan_hdrscan_feed(&scan, (const unsigned char *)"HTTP/1.0 200 OK\n\nx", 18, &used);
        check(rc == 1 && used == 17, "hdrscan LFLF terminator");

        /* oversized headers: 4 KiB and 12 KiB junk header lines stream
         * through; capture holds the first cap bytes; body offset exact. */
        {
            static char big[12288 + 64];
            int pass;
            for (pass = 0; pass < 2; ++pass) {
                unsigned target = pass == 0 ? 4000u : 12000u;
                unsigned blen = 0;
                int nlines;
                char label[64];
                memcpy(big, "HTTP/1.1 200 OK\r\n", 17);
                blen = 17;
                for (nlines = 0; blen < target; ++nlines) {
                    int k = snprintf(big + blen, sizeof big - blen,
                                     "X-Pad-%d: %s\r\n", nlines,
                                     "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
                    blen += (unsigned)k;
                }
                memcpy(big + blen, "\r\nBODY!", 8);
                blen += 8;
                for (off = 0; off < blen; ) {
                    unsigned step = blen - off > 250 ? 250 : blen - off;
                    if (off == 0)
                        lan_hdrscan_init(&scan, hdr, sizeof hdr - 1);
                    rc = lan_hdrscan_feed(&scan, (const unsigned char *)big + off, step, &used);
                    off += step;
                    if (rc == 1)
                        break;
                }
                snprintf(label, sizeof label,
                         "hdrscan %u B header streams; capture capped, status kept",
                         target);
                check(rc == 1 && scan.total > target && scan.hlen == sizeof hdr - 1 &&
                          strncmp(hdr, "HTTP/1.1 200 OK", 15) == 0 &&
                          lan_http_status(hdr) == 200,
                      label);
                snprintf(label, sizeof label,
                         "hdrscan body right after %u B terminator", target);
                check(memcmp(big + scan.total, "BODY!", 5) == 0, label);
            }
        }
    }

    /* A2-728 redirect diagnostics: Location capture + https predicate. */
    {
        char loc[128];
        const char *r302 = "HTTP/1.1 302 Found\r\nLocation: https://example.com/login?a=b\r\nContent-Length: 0\r\n\r\n";
        const char *r302h = "HTTP/1.1 302 Found\r\nlocation: http://example.com/\r\n\r\n";
        const char *r200 = "HTTP/1.1 200 OK\r\nLocation: https://example.com/\r\n\r\n";
        check(lan_hdr_location(r302, (unsigned)strlen(r302), loc, sizeof loc) == 0 &&
                  strcmp(loc, "https://example.com/login?a=b") == 0,
              "Location value captured + trimmed");
        check(lan_http_redirect_https(r302, (unsigned)strlen(r302), loc, sizeof loc) == 1 &&
                  strcmp(loc, "https://example.com/login?a=b") == 0,
              "302 -> https:// flagged with target");
        check(lan_http_redirect_https(r302h, (unsigned)strlen(r302h), loc, sizeof loc) == 0,
              "302 -> http:// (lowercase name) not flagged");
        check(lan_http_redirect_https(r200, (unsigned)strlen(r200), loc, sizeof loc) == 0,
              "200 with Location not flagged");
        check(lan_hdr_location(r200, 10, loc, sizeof loc) != 0,
              "Location absent in short prefix");
    }

    /* ProDOS-legal temp path + clean overwrite of an existing output. */
    {
        char dir[512];
        char tpath[640], target[600], got[16];
        FILE *w, *r;
        size_t n;
        snprintf(dir, sizeof dir, "%s/lan-test-XXXXXX", host_tmpdir());
        check(mkdtemp(dir) != NULL, "mkdtemp for the temp-path test");
        check(lan_temp_path("/usr/log/download.bin", tpath, sizeof tpath) == 0 &&
                  strcmp(tpath, "/usr/log/httpget.tmp") == 0,
              "temp path is same-dir with an 11-char basename");
        check(lan_temp_path("bare.bin", tpath, sizeof tpath) == 0 &&
                  strcmp(tpath, "httpget.tmp") == 0,
              "temp path with no directory");
        snprintf(target, sizeof target, "%s/fifteenchars1.b", dir); /* 15-char basename */
        check(lan_temp_path(target, tpath, sizeof tpath) == 0 &&
                  strlen(strrchr(tpath, '/') + 1) <= 15,
              "temp basename <= 15 even for a 15-char target");
        w = fopen(target, "wb");
        fputs("OLD", w);
        fclose(w);
        w = fopen(tpath, "wb");
        fputs("NEW", w);
        fclose(w);
        (void)remove(target);       /* ProDOS MLI_RENAME failed EEXIST otherwise */
        check(rename(tpath, target) == 0, "remove+rename overwrites an existing output");
        r = fopen(target, "rb");
        n = r ? fread(got, 1, sizeof got - 1, r) : 0;
        if (r)
            fclose(r);
        got[n] = '\0';
        check(strcmp(got, "NEW") == 0, "overwritten output holds the new body");
    }

    cogs_time_checks();

    printf("lan_utils_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
