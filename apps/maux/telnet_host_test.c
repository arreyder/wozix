/* Host test for apps/maux/telnet_iac.h (pure RFC 854 engine + target parser).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/telnet_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "telnet_iac.h"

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

/* Feed a whole buffer; collect display bytes + concatenated replies. */
struct feed_out {
    unsigned char data[256];
    unsigned dlen;
    unsigned char rpy[64];
    unsigned rlen;
};

static void feed(struct tel_iac *s, const unsigned char *in, unsigned n, struct feed_out *fo)
{
    unsigned i;
    fo->dlen = fo->rlen = 0;
    for (i = 0; i < n; ++i) {
        unsigned char o[2], r[3];
        unsigned ol, rl, k;
        tel_iac_feed(s, in[i], o, &ol, r, &rl);
        for (k = 0; k < ol; ++k)
            fo->data[fo->dlen++] = o[k];
        for (k = 0; k < rl; ++k)
            fo->rpy[fo->rlen++] = r[k];
    }
}

int main(void)
{
    struct tel_iac s;
    struct feed_out fo;
    char spec[160];
    unsigned char send;

    /* --- target parsing --- */
    check(telnet_parse_target("example.com", 0, spec, sizeof spec) == 0 &&
              strcmp(spec, "N:TCP://example.com:23") == 0, "host default port 23");
    check(telnet_parse_target("example.com", "2323", spec, sizeof spec) == 0 &&
              strcmp(spec, "N:TCP://example.com:2323") == 0, "explicit port arg");
    check(telnet_parse_target("example.com:2323", 0, spec, sizeof spec) == 0 &&
              strcmp(spec, "N:TCP://example.com:2323") == 0, "host:port form");
    check(telnet_parse_target("", 0, spec, sizeof spec) != 0, "empty host rejected");
    check(telnet_parse_target("a b", 0, spec, sizeof spec) != 0, "space in host rejected");
    check(telnet_parse_target("a\tb", 0, spec, sizeof spec) != 0, "tab in host rejected");
    check(telnet_parse_target("h", "0", spec, sizeof spec) != 0, "port 0 rejected");
    check(telnet_parse_target("h", "65536", spec, sizeof spec) != 0, "port 65536 rejected");
    check(telnet_parse_target("h", "x", spec, sizeof spec) != 0, "non-numeric port rejected");
    check(telnet_parse_target("h:23", "24", spec, sizeof spec) != 0, "host:port + port arg rejected");

    /* --- IAC IAC -> literal 0xFF --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFF }; feed(&s, in, 2, &fo);
      check(fo.dlen == 1 && fo.data[0] == 0xFF && fo.rlen == 0, "IAC IAC -> literal 0xFF"); }

    /* --- WILL SGA -> DO SGA; WILL ECHO -> DO ECHO + remote_echo --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFB, 3 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[0] == 0xFF && fo.rpy[1] == 0xFD && fo.rpy[2] == 3,
            "WILL SGA -> IAC DO SGA"); }
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFB, 1 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == 0xFD && fo.rpy[2] == 1 && s.remote_echo == 1,
            "WILL ECHO -> IAC DO ECHO (remote_echo set)"); }

    /* --- unknown WILL -> DONT; DO -> WONT --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFB, 24 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == 0xFE && fo.rpy[2] == 24, "unknown WILL -> IAC DONT"); }
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFD, 5 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == 0xFC && fo.rpy[2] == 5, "DO -> IAC WONT"); }

    /* --- WONT/DONT never answered (loop guard) --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 0xFF, 0xFC, 1, 0xFF, 0xFE, 1 }; feed(&s, in, 6, &fo);
      check(fo.rlen == 0 && s.remote_echo == 0, "WONT/DONT produce no reply"); }

    /* --- split across chunks --- */
    tel_iac_init(&s);
    { unsigned char a[] = { 0xFF }; feed(&s, a, 1, &fo);
      check(fo.dlen == 0 && fo.rlen == 0, "split IAC consumed, no output");
      { unsigned char b[] = { 0xFB }; feed(&s, b, 1, &fo); check(fo.rlen == 0, "split WILL pending"); }
      { unsigned char c[] = { 3 }; feed(&s, c, 1, &fo);
        check(fo.rlen == 3 && fo.rpy[2] == 3, "split WILL SGA completes after 3rd byte"); } }

    /* --- SB ... IAC SE skipped, with embedded IAC IAC --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 'a', 0xFF, 0xFA, 1, 0xFF, 0xFF, 2, 0xFF, 0xF0, 'b' };
      feed(&s, in, sizeof in, &fo);
      check(fo.dlen == 2 && fo.data[0] == 'a' && fo.data[1] == 'b' && fo.rlen == 0,
            "SB payload (with IAC IAC) skipped, data preserved"); }

    /* --- CR NUL -> CR, CR LF -> LF, bare CR -> CR --- */
    tel_iac_init(&s);
    { unsigned char in[] = { 'x', '\r', 0, 'y', '\r', '\n', 'z', '\r', 'q' };
      feed(&s, in, sizeof in, &fo);
      check(fo.dlen == 7 && fo.data[0] == 'x' && fo.data[1] == '\r' && fo.data[2] == 'y' &&
                fo.data[3] == '\n' && fo.data[4] == 'z' && fo.data[5] == '\r' && fo.data[6] == 'q',
            "CR NUL -> CR, CR LF -> LF, bare CR -> CR"); }

    /* --- outgoing escaping + escape keys --- */
    { unsigned char e[2]; unsigned n = tel_iac_escape(0xFF, e);
      check(n == 2 && e[0] == 0xFF && e[1] == 0xFF, "outgoing 0xFF -> IAC IAC");
      n = tel_iac_escape('A', e);
      check(n == 1 && e[0] == 'A', "outgoing plain byte unchanged"); }

    check(tel_escape_key(0, 0x1D, &send) == TEL_KEY_ESC, "^] enters escape");
    check(tel_escape_key(1, 'q', &send) == TEL_KEY_QUIT, "^] q quits");
    check(tel_escape_key(1, 0x1D, &send) == TEL_KEY_DATA && send == 0x1D, "^] ^] sends literal 0x1D");
    check(tel_escape_key(1, 'b', &send) == TEL_KEY_BRK, "^] b -> BRK");
    check(tel_escape_key(1, '?', &send) == TEL_KEY_HELP, "^] ? -> help");
    check(tel_escape_key(1, 'z', &send) == TEL_KEY_RESUME, "^] unknown resumes");
    check(tel_escape_key(0, 'A', &send) == TEL_KEY_DATA && send == 'A', "normal key is data");

    if (fails)
        printf("telnet-host-test: %d FAILURES\n", fails);
    else
        printf("telnet-host-test: ALL PASS\n");
    return fails != 0;
}
