/* Host test for apps/maux/inetd_conf.h (pure /etc/inetd.conf parser).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/inetd_conf_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "inetd_conf.h"

static int checks, fails;
static char hb[INETD_LINE_MAX * 4];

/* A2-1246: every byte OR 0x80 -- what an Apple II echo/editor file looks
 * like. Lines keep their own CR/LF bytes, masked too. */
static const char *highbit(const char *text)
{
    size_t i;
    for (i = 0; text[i] && i < sizeof hb - 1; ++i)
        hb[i] = (char)((unsigned char)text[i] | 0x80);
    hb[i] = '\0';
    return hb;
}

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
    check(inetd_parse("65535 tcp /bin/x\n", &c, &err) == 0 && c.svc[0].port == 65535u,
          "port 65535 boundary accepted");
    check(inetd_parse("65536 tcp /bin/x\n", &c, &err) != 0, "port 65536 rejected");
    check(inetd_parse("65559 tcp /bin/x\n", &c, &err) != 0,
          "port 65559 rejected (does not wrap to 23)");
    check(inetd_parse("99999 tcp /bin/x\n", &c, &err) != 0, "port 99999 rejected");
    check(inetd_parse("6553 tcp /bin/x\n", &c, &err) == 0 && c.svc[0].port == 6553u,
          "port 6553 accepted");
    check(inetd_parse("6553a tcp /bin/x\n", &c, &err) != 0, "non-digit after 6553 rejected");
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

    /* A2-1246: high-bit (echo-written) and CR / CRLF line endings */
    check(inetd_parse(highbit("23 tcp /bin/telnetd\n"), &c, &err) == 0 && c.n == 1 &&
              c.svc[0].port == 23 && strcmp(c.svc[0].prog, "/bin/telnetd") == 0,
          "high-bit LF file parses");
    check(inetd_parse(highbit("23 tcp /bin/msh\r80 tcp /bin/httpd\r"), &c, &err) == 0 &&
              c.n == 2 && c.svc[0].port == 23 && c.svc[1].port == 80 &&
              strcmp(c.svc[1].prog, "/bin/httpd") == 0,
          "high-bit CR-only lines split");
    check(inetd_parse(highbit("# comment\r23 tcp /bin/msh\r"), &c, &err) == 0 && c.n == 1 &&
              c.svc[0].port == 23,
          "high-bit comment + CR");
    check(inetd_parse(highbit("23 tcp /bin/msh\r\n"), &c, &err) == 0 && c.n == 1 &&
              strcmp(c.svc[0].prog, "/bin/msh") == 0,
          "high-bit CRLF");
    check(inetd_parse(highbit("23\xa0tcp\xa0/bin/telnetd\n"), &c, &err) == 0 && c.n == 1 &&
              c.svc[0].port == 23 && strcmp(c.svc[0].prog, "/bin/telnetd") == 0,
          "high-bit spaces are separators");
    check(inetd_parse(highbit("23 TCP /bin/msh a b\n"), &c, &err) == 0 && c.n == 1 &&
              c.svc[0].nargs == 3,
          "high-bit args");
    check(inetd_parse("23 tcp /bin/msh\r", &c, &err) == 0 && c.n == 1,
          "lone CR ends a line");
    check(inetd_parse("23 tcp /bin/msh\r\n80 tcp /bin/httpd\r\n", &c, &err) == 0 && c.n == 2,
          "CRLF lines");
    check(inetd_parse("23 tcp /bin/msh\r\n\r\n# c\r\n", &c, &err) == 0 && c.n == 1,
          "blank CRLF lines + CRLF comment");
    check(inetd_parse(highbit("23 udp /bin/x\n"), &c, &err) != 0,
          "high-bit udp still rejected");
    check(inetd_parse(highbit("23 tcp bin/x\n"), &c, &err) != 0,
          "high-bit relative program still rejected");

    /* A2-1492: the shipped /etc/inetd.conf is 1538 B of mostly comments
     * with the service line past byte 1200. A conf whose first 3000
     * bytes are comments must still yield its service, and the buffer
     * main() reads the file into must hold the shipped file. */
    {
        static char big[4096];
        int i;

        big[0] = '\0';
        for (i = 0; i < 40; i++)
            strcat(big, "# a long shipped-conf comment line padding the file\n");
        strcat(big, "23 tcp /bin/msh -i\n");
        check(inetd_parse(big, &c, &err) == 0 && c.n == 1 && c.svc[0].port == 23,
              "service after 2000+ bytes of comments parses");
        check(INETD_CONF_TEXT_MAX > 1538,
              "main read buffer holds the shipped 1538-byte conf");
    }

    if (fails)
        printf("inetd_conf-host-test: %d FAILURES\n", fails);
    else
        printf("inetd_conf-host-test: ALL PASS\n");
    return fails != 0;
}
