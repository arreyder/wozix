/* Host test for apps/maux/ping_fmt.h (pure ping CLI/stats core).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/ping_host_test.c && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "ping_fmt.h"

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

int main(void)
{
    char t[PING_TARGET_MAX];
    struct ping_stats s;
    char line[160];

    /* target normalization */
    check(ping_normalize_target("example.com", 0, t, sizeof t) == 0 &&
              strcmp(t, "example.com:80") == 0, "host -> :80 default");
    check(ping_normalize_target("example.com", "1514", t, sizeof t) == 0 &&
              strcmp(t, "example.com:1514") == 0, "host + -p port");
    check(ping_normalize_target("203.0.113.5:2323", 0, t, sizeof t) == 0 &&
              strcmp(t, "203.0.113.5:2323") == 0, "host:port");
    check(ping_normalize_target("", 0, t, sizeof t) != 0, "empty host rejected");
    check(ping_normalize_target("a b", 0, t, sizeof t) != 0, "space rejected");
    check(ping_normalize_target("a\tb", 0, t, sizeof t) != 0, "tab rejected");
    check(ping_normalize_target("h", "0", t, sizeof t) != 0, "port 0 rejected");
    check(ping_normalize_target("h", "65536", t, sizeof t) != 0, "port 65536 rejected");
    check(ping_normalize_target("h", "x", t, sizeof t) != 0, "non-numeric port rejected");
    check(ping_normalize_target("h:80", "81", t, sizeof t) != 0, "host:port + -p rejected");
    check(ping_normalize_target("h", 0, t, 4) != 0, "overflow rejected");

    /* stats: 3 ok, 1 fail */
    ping_stats_init(&s);
    ping_stats_record_ok(&s, 5);
    ping_stats_record_ok(&s, 25);
    ping_stats_record_ok(&s, 15);
    ping_stats_record_fail(&s);
    check(s.tx == 4 && s.rx == 3, "tx/rx counts");
    check(ping_min_ms(&s) == 5 && s.max_ms == 25, "min/max");
    check(ping_avg_ms(&s) == 15, "avg = 45/3");
    check(ping_loss_pct(&s) == 25, "loss 1/4 = 25%");

    /* 0-rx safety */
    ping_stats_init(&s);
    ping_stats_record_fail(&s);
    ping_stats_record_fail(&s);
    check(ping_loss_pct(&s) == 100, "100% loss");
    check(ping_avg_ms(&s) == 0 && ping_min_ms(&s) == 0, "0-rx avg/min are 0 (no div-by-zero)");
    ping_stats_init(&s);
    check(ping_loss_pct(&s) == 0 && ping_avg_ms(&s) == 0, "empty stats are 0");

    /* formatting */
    ping_format_probe(line, sizeof line, "example.com:80", 2, 1, 7);
    check(strcmp(line, "64 bytes from example.com:80: seq=2 time=7 ms") == 0, "probe ok line");
    ping_format_probe(line, sizeof line, "example.com:80", 3, 0, 0);
    check(strcmp(line, "Request timeout for seq=3") == 0, "probe timeout line");

    ping_stats_init(&s);
    ping_stats_record_ok(&s, 10);
    ping_stats_record_ok(&s, 20);
    ping_format_summary(line, sizeof line, &s);
    check(strstr(line, "2 packets transmitted, 2 received, 0% packet loss") != NULL &&
              strstr(line, "rtt min/avg/max = 10/15/20 ms") != NULL, "summary line");

    if (fails)
        printf("ping-host-test: %d FAILURES\n", fails);
    else
        printf("ping-host-test: ALL PASS\n");
    return fails != 0;
}
