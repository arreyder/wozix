/* Host test for apps/maux/telnetd_iac.h (pure server-side RFC 854 filter).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/telnetd_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "telnetd_iac.h"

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

struct fo {
    unsigned char data[64];
    unsigned dlen;
    unsigned char rpy[16];
    unsigned rlen;
};

static void feed(struct td_iac *s, const unsigned char *in, unsigned n, struct fo *fo)
{
    unsigned i;
    fo->dlen = fo->rlen = 0;
    for (i = 0; i < n; ++i) {
        unsigned char o[2], r[3];
        unsigned ol, rl, k;
        td_feed(s, in[i], o, &ol, r, &rl);
        for (k = 0; k < ol; ++k)
            fo->data[fo->dlen++] = o[k];
        for (k = 0; k < rl; ++k)
            fo->rpy[fo->rlen++] = r[k];
    }
}

int main(void)
{
    struct td_iac s;
    struct fo fo;
    unsigned char esc[4], init[8];

    /* IAC IAC -> literal 0xFF */
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFF }; feed(&s, in, 2, &fo);
      check(fo.dlen == 1 && fo.data[0] == 0xFF && fo.rlen == 0, "IAC IAC -> 0xFF"); }

    /* DO SGA / DO ECHO -> WILL once; second DO is silent (loop guard) */
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFD, 3 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == TD_WILL && fo.rpy[2] == 3, "DO SGA -> WILL SGA"); }
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFD, 1 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == TD_WILL && fo.rpy[2] == 1, "DO ECHO -> WILL ECHO"); }
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFD, 3, 0xFF, 0xFD, 3 }; feed(&s, in, 6, &fo);
      check(fo.rlen == 3, "second DO SGA is silent (once)"); }

    /* unknown DO -> WONT; WILL -> DONT; WONT/DONT silent */
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFD, 24 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == TD_WONT && fo.rpy[2] == 24, "unknown DO -> WONT"); }
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFB, 24 }; feed(&s, in, 3, &fo);
      check(fo.rlen == 3 && fo.rpy[1] == TD_DONT && fo.rpy[2] == 24, "WILL -> DONT"); }
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xFC, 1, 0xFF, 0xFE, 1 }; feed(&s, in, 6, &fo);
      check(fo.rlen == 0, "WONT/DONT silent"); }

    /* SB ... IAC SE skipped (with embedded IAC IAC) */
    td_init(&s);
    { unsigned char in[] = { 'a', 0xFF, 0xFA, 1, 0xFF, 0xFF, 2, 0xFF, 0xF0, 'b' };
      feed(&s, in, sizeof in, &fo);
      check(fo.dlen == 2 && fo.data[0] == 'a' && fo.data[1] == 'b' && fo.rlen == 0,
            "SB payload skipped, data preserved"); }

    /* IP / BRK -> Ctrl-C */
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xF4 }; feed(&s, in, 2, &fo);
      check(fo.dlen == 1 && fo.data[0] == 0x03, "IAC IP -> 0x03"); }
    td_init(&s);
    { unsigned char in[] = { 0xFF, 0xF3 }; feed(&s, in, 2, &fo);
      check(fo.dlen == 1 && fo.data[0] == 0x03, "IAC BRK -> 0x03"); }

    /* CR NUL / CR LF / bare CR -> '\n' */
    td_init(&s);
    { unsigned char in[] = { 'x', '\r', 0, '\r', '\n', '\r', 'y' }; feed(&s, in, 7, &fo);
      check(fo.dlen == 5 && fo.data[0] == 'x' && fo.data[1] == '\n' &&
                fo.data[2] == '\n' && fo.data[3] == '\n' && fo.data[4] == 'y',
            "CR NUL, CR LF, bare CR all -> \\n (bare CR then reprocess)"); }

    /* split across chunks */
    td_init(&s);
    { unsigned char a[] = { 0xFF }; feed(&s, a, 1, &fo);
      check(fo.dlen == 0 && fo.rlen == 0, "split IAC held");
      { unsigned char b[] = { 0xFD }; feed(&s, b, 1, &fo); check(fo.rlen == 0, "split DO pending"); }
      { unsigned char c[] = { 3 }; feed(&s, c, 1, &fo);
        check(fo.rlen == 3 && fo.rpy[1] == TD_WILL && fo.rpy[2] == 3, "split DO SGA completes"); } }

    /* outbound escaping */
    { unsigned n = td_escape('\n', esc, 1);
      check(n == 2 && esc[0] == '\r' && esc[1] == '\n', "telnet \\n -> CRLF");
      n = td_escape(0xFF, esc, 1);
      check(n == 2 && esc[0] == 0xFF && esc[1] == 0xFF, "telnet 0xFF -> IAC IAC");
      n = td_escape('\n', esc, 0);
      check(n == 1 && esc[0] == '\n', "raw mode passes \\n transparently");
      n = td_escape(0xFF, esc, 0);
      check(n == 1 && esc[0] == 0xFF, "raw mode passes 0xFF transparently"); }

    /* initial negotiation = IAC WILL SGA, IAC WILL ECHO */
    { unsigned n = td_initial(init);
      check(n == 6 && init[0] == 0xFF && init[1] == 0xFB && init[2] == 3 &&
                init[3] == 0xFF && init[4] == 0xFB && init[5] == 1,
            "initial negotiation WILL SGA + WILL ECHO"); }

    if (fails)
        printf("telnetd-host-test: %d FAILURES\n", fails);
    else
        printf("telnetd-host-test: ALL PASS\n");
    return fails != 0;
}
