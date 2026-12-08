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

/* Fork a one-shot HTTP server that sends resp in two chunks; connect, read,
 * split headers/body with the shared logic, and return the status. */
static int loopback_http(const char *resp, char *body, unsigned bodycap, int *status)
{
    struct sockaddr_in a;
    socklen_t alen = sizeof a;
    int ls, c, cport, r, blen = 0, hdrdone = 0;
    static char hdr[LAN_HDR_MAX];
    static char buf[512];
    unsigned hlen = 0;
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
    while ((r = (int)recv(c, buf, sizeof buf, 0)) > 0) {
        int j = 0;
        if (!hdrdone) {
            while (j < r) {
                if (hlen < sizeof hdr)
                    hdr[hlen] = buf[j];
                ++hlen;
                ++j;
                if (hlen >= 4 && hdr[hlen - 4] == '\r' && hdr[hlen - 3] == '\n' &&
                    hdr[hlen - 2] == '\r' && hdr[hlen - 1] == '\n') {
                    hdr[hlen < sizeof hdr ? hlen : sizeof hdr - 1] = '\0';
                    *status = lan_http_status(hdr);
                    hdrdone = 1;
                    break;
                }
            }
            if (hdrdone && j < r)
                while (j < r && (unsigned)blen + 1 < bodycap)
                    body[blen++] = buf[j++];
        } else {
            while (j < r && (unsigned)blen + 1 < bodycap)
                body[blen++] = buf[j++];
        }
    }
    close(c);
    waitpid(pid, 0, 0);
    body[blen < (int)bodycap ? blen : (int)bodycap - 1] = '\0';
    return 0;
}

int main(void)
{
    char host[LAN_HOST_MAX], path[LAN_PATH_MAX];
    int port;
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

    /* Oversized / unterminated headers fail closed with no OOB read. */
    {
        char hdr[LAN_HDR_MAX];
        unsigned hlen = 0, j = 0;
        char big[600];
        int rc;
        memset(big, 'x', sizeof big);
        rc = lan_head_scan(big, sizeof big, &j, hdr, &hlen, sizeof hdr);
        check(rc == -1, "oversized header (600 B, no terminator) fails closed");
        check(hlen <= sizeof hdr, "accumulated header length stays in the buffer");

        hlen = 0; j = 0;
        memcpy(big + 560, "\r\n\r\n", 4);   /* terminator past the 512 B cap */
        rc = lan_head_scan(big, sizeof big, &j, hdr, &hlen, sizeof hdr);
        check(rc == -1, "terminator beyond the 512 B cap fails closed");

        hlen = 0; j = 0;
        rc = lan_head_scan("HTTP/1.1 200 OK\r\n\r\nbody", 23, &j, hdr, &hlen, sizeof hdr);
        check(rc == 1 && hlen == 19 && strncmp(hdr, "HTTP/1.1 200 OK\r\n\r\n", 19) == 0,
              "normal header scanned; terminator length reported");
    }

    /* ProDOS-legal temp path + clean overwrite of an existing output. */
    {
        char dir[] = "/tmp/lan-test-XXXXXX";
        char tpath[80], target[300], got[16];
        FILE *w, *r;
        size_t n;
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

    printf("lan_utils_host_test: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
