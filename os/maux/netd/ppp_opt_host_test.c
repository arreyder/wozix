/* ppp_opt_host_test.c -- A2-698: adversarial ConfReq option lengths under
 * AddressSanitizer + UndefinedBehaviorSanitizer.
 *
 * A2-681 proved three stack-buffer overflows in lcp/ipcp_eval_confreq at
 * 7e4a1e8: copy_opt() trusts the option length word, and the "does it fit"
 * guard ran after the copy, so a hostile option (well-formed within the
 * frame, longer than the response buffer) overflowed ack[]/resp[]. These
 * vectors drive ppp_input() with over-long, zero-length and ack-tail
 * stuffing options and must survive with zero sanitizer diagnostics.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *       -I os/maux/netd os/maux/netd/ppp_opt_host_test.c \
 *       os/maux/netd/ppp_core.c -o build/ppp_opt_host_test
 */
#include <stdio.h>
#include <string.h>

#include "ppp_core.h"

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

/* One unknown option with a large but in-frame length: the reject path used
 * to copy 200 bytes into a 72-byte resp[]. */
static int hostile_reject(unsigned char *info)
{
    int i;
    info[0] = 1;                 /* Configure-Request */
    info[1] = 7;
    info[2] = 0;
    info[3] = (unsigned char)(4 + 200);
    info[4] = 99;                /* unknown type -> reject */
    info[5] = 200;
    for (i = 0; i < 198; i++)
        info[6 + i] = (unsigned char)(0x41 + (i % 26));
    return 204;
}

/* 15 x MRU fills the ack tail to 64; ACCM takes it to 70; the last MRU would
 * take it to 74, past the 72-byte ack[]/resp[]. */
static int acktail(unsigned char *info)
{
    int n = 4, k;
    info[0] = 1;
    info[1] = 9;
    for (k = 0; k < 15; k++) {
        info[n++] = 1; info[n++] = 4; info[n++] = 0x01; info[n++] = 0x28;
    }
    info[n++] = 2; info[n++] = 6; info[n++] = 0; info[n++] = 0;   /* ACCM */
    info[n++] = 0; info[n++] = 0;
    info[n++] = 1; info[n++] = 4; info[n++] = 0x01; info[n++] = 0x28; /* MRU */
    info[2] = (unsigned char)(n >> 8);
    info[3] = (unsigned char)n;
    return n;
}

/* A zero-length option must be dropped as malformed, not copied. */
static int zero_len(unsigned char *info)
{
    info[0] = 1;
    info[1] = 11;
    info[2] = 0;
    info[3] = 6;
    info[4] = 1;                 /* MRU */
    info[5] = 0;                 /* zero-length option */
    return 6;
}

/* A normal ConfReq must still be answered (regression guard). */
static int valid_confreq(unsigned char *info)
{
    info[0] = 1;
    info[1] = 3;
    info[2] = 0;
    info[3] = 14;
    info[4] = 1; info[5] = 4; info[6] = 0x05; info[7] = 0xDC;    /* MRU 1500 */
    info[8] = 2; info[9] = 6; info[10] = 0; info[11] = 0;
    info[12] = 0; info[13] = 0;                                  /* ACCM 0 */
    return 14;
}

int main(void)
{
    static ppp_ctx c;
    static unsigned char info[1024], out[2048];
    static ppp_cfg cfg;
    int n, len;

    memset(&cfg, 0, sizeof cfg);
    ppp_init(&c, &cfg);

    len = hostile_reject(info);
    n = ppp_input(&c, PPP_PROTO_LCP, info, len, out, (int)sizeof out);
    check(n == 0, "LCP: an over-long unknown option is dropped, not copied");

    len = acktail(info);
    n = ppp_input(&c, PPP_PROTO_LCP, info, len, out, (int)sizeof out);
    check(n == 0, "LCP: an ack tail past the option buffer is dropped");

    len = zero_len(info);
    n = ppp_input(&c, PPP_PROTO_LCP, info, len, out, (int)sizeof out);
    check(n == 0, "LCP: a zero-length option is dropped");

    len = hostile_reject(info);
    n = ppp_input(&c, PPP_PROTO_IPCP, info, len, out, (int)sizeof out);
    check(n == 0, "IPCP: an over-long unknown option is dropped, not copied");

    ppp_init(&c, &cfg);
    len = valid_confreq(info);
    n = ppp_input(&c, PPP_PROTO_LCP, info, len, out, (int)sizeof out);
    check(n > 0, "LCP: a valid ConfReq still gets a response");

    printf("ppp_opt: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
