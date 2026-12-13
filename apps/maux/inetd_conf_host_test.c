/* Host test for apps/maux/inetd_conf.h (pure /etc/inetd.conf parser).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/inetd_conf_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "inetd_conf.h"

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
    struct inetd_conf c;
    const char *err = 0;

    /* one service, defaults */
    check(inetd_parse("23 tcp /bin/telnetd\n", &c, &err) == 0 && c.n == 1 &&
              c.svc[0].port == 23 && strcmp(c.svc[0].proto, "tcp") == 0 &&
              strcmp(c.svc[0].prog, "/bin/telnetd") == 0 && c.svc[0].nargs == 1 &&
              strcmp(c.svc[0].args[0], "/bin/telnetd") == 0,
          "single service, argv[0]=prog");

    /* args + proto case-insensitive */
    check(inetd_parse("80 TCP /bin/httpd -r /www\n", &c, &err) == 0 && c.n == 1 &&
              c.svc[0].port == 80 && c.svc[0].nargs == 3 &&
              strcmp(c.svc[0].args[1], "-r") == 0 && strcmp(c.svc[0].args[2], "/www") == 0,
          "TCP accepted + args parsed");

    /* comments, blanks, inline comment, trimming */
    check(inetd_parse("# comment\n\n   23   tcp   /bin/telnetd   # inline\n\t\n", &c, &err) == 0 &&
              c.n == 1 && c.svc[0].port == 23,
          "comments + blank lines + whitespace trimmed");

    /* multiple services, up to the bound */
    check(inetd_parse("23 tcp /bin/telnetd\n80 tcp /bin/httpd\n", &c, &err) == 0 && c.n == 2,
          "two services");
    check(inetd_parse("", &c, &err) == 0 && c.n == 0, "empty config = 0 services");

    /* rejects */
    check(inetd_parse("0 tcp /bin/x\n", &c, &err) != 0, "port 0 rejected");
    check(inetd_parse("65536 tcp /bin/x\n", &c, &err) != 0, "port 65536 rejected");
    check(inetd_parse("40000 tcp /bin/x\n", &c, &err) == 0 && c.svc[0].port == 40000u,
          "a port above 32767");
    check(inetd_parse("x tcp /bin/x\n", &c, &err) != 0, "non-numeric port rejected");
    check(inetd_parse("23 udp /bin/x\n", &c, &err) != 0, "udp proto rejected");
    check(inetd_parse("23 tcp bin/x\n", &c, &err) != 0, "relative program rejected");
    check(inetd_parse("23 tcp /bin/telnetd\n23 tcp /bin/other\n", &c, &err) != 0,
          "duplicate port rejected");
    check(inetd_parse("23 tcp /bin/x a b c d\n", &c, &err) != 0, "too many args rejected (>4)");
    check(inetd_parse("1 tcp /a\n2 tcp /b\n3 tcp /c\n4 tcp /d\n5 tcp /e\n", &c, &err) != 0,
          "too many services rejected (>4)");
    check(inetd_parse("23 tcp\n", &c, &err) != 0, "missing program rejected");

    if (fails)
        printf("inetd_conf-host-test: %d FAILURES\n", fails);
    else
        printf("inetd_conf-host-test: ALL PASS\n");
    return fails != 0;
}
