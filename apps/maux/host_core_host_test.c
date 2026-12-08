/* Host unit tests for the A2-652 host(1) core (pure C; no maux SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux host_core_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "host_core.h"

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

static void test_hosts(void)
{
    char out[HC_OUT_BYTES];
     int n;

    n = hc_hosts_lookup("127.0.0.1 localhost\n", 20, "localhost", out, sizeof out);
    check(n == 1, "hosts: one line, one name");
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: the address is the first field");

    n = hc_hosts_lookup("203.0.113.5 lab1 lab-host apple2e\n", 30, "lab-host", out, sizeof out);
    check(n == 1 && strcmp(out, "203.0.113.5") == 0, "hosts: several names per line");

    n = hc_hosts_lookup("127.0.0.1 lab.local\n", 21, "LAB.LOCAL", out, sizeof out);
    check(n == 1, "hosts: names match case-insensitively");

    n = hc_hosts_lookup("# a comment\n127.0.0.1 loop # trailing\n", 38, "loop", out, sizeof out);
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: comments skipped, trailing comment ignored");

    n = hc_hosts_lookup("127.0.0.1 localhost\n", 20, "nowhere.invalid", out, sizeof out);
    check(n == 0, "hosts: an absent name returns 0");

    n = hc_hosts_lookup("\r\n127.0.0.1\tlab.local\r\n\r\n", 26, "lab.local", out, sizeof out);
    check(n == 1 && strcmp(out, "127.0.0.1") == 0, "hosts: blank lines and CRLF tolerated");

    n = hc_hosts_lookup("127.0.0.1 a\n203.0.113.2 a\n", 24, "a", out, sizeof out);
    check(n == 2, "hosts: a name on two lines yields two addresses");
    check(n == 2 && strcmp(out, "127.0.0.1") == 0 &&
          strcmp(out + 10, "203.0.113.2") == 0, "hosts: both addresses in file order");

    n = hc_hosts_lookup("127.0.0.1 lab1\n", 16, "lab", out, sizeof out);
    check(n == 0, "hosts: a name must match a whole field");

    n = hc_hosts_lookup("", 0, "anything", out, sizeof out);
    check(n == 0, "hosts: empty file returns 0");

    n = hc_hosts_lookup("# only a comment\n", 17, "x", out, sizeof out);
    check(n == 0, "hosts: a comment-only file returns 0");
}

static void test_reply(void)
{
    char out[HC_OUT_BYTES];
    char longtok[80];
    const char *reply = "127.0.0.1\0::1\0";
    int n;

    n = hc_addrs_split(reply, 13, out, sizeof out);
    check(n == 2, "reply: two NUL-separated addresses");
    check(n == 2 && strcmp(out, "127.0.0.1") == 0 &&
          strcmp(out + 10, "::1") == 0, "reply: split addresses intact");

    n = hc_addrs_split("", 0, out, sizeof out);
    check(n == 0, "reply: an empty body returns 0");

    n = hc_addrs_split("\0", 1, out, sizeof out);
    check(n == 0, "reply: one empty token returns 0");

    n = hc_addrs_split("\0\0", 2, out, sizeof out);
    check(n == 0, "reply: empty runs are dropped");

    n = hc_addrs_split("1.2.3.4", 7, out, sizeof out);
    check(n == 1 && strcmp(out, "1.2.3.4") == 0,
          "reply: a final entry without a trailing NUL is accepted");

    n = hc_addrs_split("1.1.1.1\0\0\1.0.0.1\0", 14, out, sizeof out);
    check(n == 2, "reply: a doubled separator does not add an entry");

    memset(longtok, 'a', sizeof longtok - 1);
    longtok[sizeof longtok - 1] = '\0';
    n = hc_addrs_split(longtok, (unsigned int)strlen(longtok) + 1u, out, sizeof out);
    check(n == 0, "reply: a token longer than an address slot is dropped");

    n = hc_addrs_split("1.2.3.4\0", 8, out, 4);
    check(n == 0, "reply: an output cap that cannot hold the entry stores nothing");

    n = hc_addrs_split("1.2.3.4\0", 8, out, 8);
    check(n == 1 && strcmp(out, "1.2.3.4") == 0,
          "reply: an exactly-sized output cap holds the entry");
}

int main(void)
{
    test_hosts();
    test_reply();
    printf("host_core: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
