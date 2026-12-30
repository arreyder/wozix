/* Host test for apps/maux/telnet_iac.h (pure RFC 854 engine + target parser).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 apps/maux/telnet_host_test.c
 *       && ./a.out
 */
#include <stdio.h>
#include <string.h>

#include "telnet_cli.h"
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

/* tel_args_parse over an argv built from a compound literal. The parameter is
 * char *const * (not const char *const *) because that is the one type both
 * a C main()'s char ** and a string-literal array convert to without a
 * -Wincompatible-pointer-types-discards-qualifiers warning. */
static struct tel_args run_args(char *const *av, int n)
{
    char *argv[8];
    struct tel_args a;
    int i;

    argv[0] = "telnet";
    for (i = 0; i < n && i < 7; ++i)
        argv[i + 1] = av[i];
    tel_args_parse(argv, n + 1, &a);
    return a;
}

#define PARSE(...) run_args((char *[]){ __VA_ARGS__ }, \
                            (int)(sizeof((char *[]){ __VA_ARGS__ }) / sizeof(char *)))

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

/* --- A2-1614: the resolver-aware target parse --- */
static int lit_calls, lit_rc;
static char lit_seen[64];        /* a copy: `host` lives in the caller's frame */

/* Mirrors maux_resolve_literal's contract: a dotted literal passes through
 * unchanged, a name comes back as the resolved literal, and a name it cannot
 * place is -1 with errno untouched by this test. */
static int fake_literal(const char *host, char *out, unsigned cap)
{
    ++lit_calls;
    snprintf(lit_seen, sizeof lit_seen, "%s", host);
    if (lit_rc)
        return -1;
    if (strcmp(host, "1.2.3.4") == 0) {
        snprintf(out, cap, "%s", host);
        return 0;
    }
    snprintf(out, cap, "%s", "203.0.113.9");
    return 0;
}

static void check_resolver_wiring(char *spec, unsigned cap)
{
    lit_calls = 0;
    lit_rc = 0;
    check(telnet_parse_target_res("example.com", 0, fake_literal, spec, cap) == 0 &&
              strcmp(spec, "N:TCP://203.0.113.9:23") == 0 &&
              lit_calls == 1 && strcmp(lit_seen, "example.com") == 0,
          "resolve: a name lands the dotted literal in the spec");
    check(telnet_parse_target_res("1.2.3.4", 0, fake_literal, spec, cap) == 0 &&
              strcmp(spec, "N:TCP://1.2.3.4:23") == 0,
          "resolve: a literal passes through byte-for-byte");
    check(telnet_parse_target_res("example.com:2323", 0, fake_literal, spec, cap) == 0 &&
              strcmp(spec, "N:TCP://203.0.113.9:2323") == 0 &&
              strcmp(lit_seen, "example.com") == 0,
          "resolve: the host:port form resolves only the host part");
    lit_rc = 1;
    check(telnet_parse_target_res("lab:23", 0, fake_literal, spec, cap) == -2 &&
              strcmp(spec, "N:TCP://lab:23") == 0,
          "resolve: an unplaced name returns -2 and keeps the name");
    check(telnet_parse_target_res("lab", "37", fake_literal, spec, cap) == -2 &&
              strcmp(spec, "N:TCP://lab:37") == 0,
          "resolve: an unplaced name with a port argument keeps both");
    {
        int before = lit_calls;

        check(telnet_parse_target_res("a b", 0, fake_literal, spec, cap) == -1 &&
                  lit_calls == before,
              "resolve: the host check runs before the callback");
    }
    check(telnet_parse_target_res(0, 0, fake_literal, spec, cap) == -1,
          "resolve: a null host is still rejected");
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

    check_resolver_wiring(spec, sizeof spec);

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

    /* --- A2-1253: CLI scan + transport guard ----------------------------------
     *
     * The bug this pins, from the bench 2026-12-16: `telnet --help` reached
     * telnet_parse_target(), became "N:TCP://--help:23" -- a non-IPv4 target --
     * and the SDK fell back to the a2netgw serial gateway, printing HDLC
     * frames ("~1 H ... ~") over the live getty on the Slot 2 SSC. Argument
     * scanning now runs first, so -h/--help never yields a host at all. */
    { struct tel_args a = PARSE("--help");
      check(a.help && !a.host && a.error == TEL_ERR_NONE,
            "args: --help sets help and yields no host"); }
    { struct tel_args a = PARSE("-h");
      check(a.help && !a.host, "args: -h sets help and yields no host"); }
    { struct tel_args a = PARSE("--help", "example.com", "23");
      check(a.help && !a.host, "args: --help wins over what follows it"); }
    { struct tel_args a = PARSE("--bogus", "example.com");
      check(a.error == TEL_ERR_OPTION && a.bad && !strcmp(a.bad, "--bogus"),
            "args: an unknown long option is reported, not treated as a host"); }
    { struct tel_args a = PARSE("-x");
      check(a.error == TEL_ERR_OPTION && !strcmp(a.bad, "-x"),
            "args: an unknown short option is reported"); }
    { struct tel_args a = PARSE("example.com", "23", "extra");
      check(a.error == TEL_ERR_EXTRA && !strcmp(a.bad, "extra"),
            "args: a third positional argument is reported"); }
    { struct tel_args a = PARSE("example.com");
      check(!strcmp(a.host, "example.com") && !a.port && !a.serial && !a.help &&
                a.error == TEL_ERR_NONE, "args: host alone"); }
    { struct tel_args a = PARSE("example.com", "2323");
      check(!strcmp(a.host, "example.com") && !strcmp(a.port, "2323"),
            "args: host and port"); }
    { struct tel_args a = PARSE("-s", "example.com");
      check(a.serial && !strcmp(a.host, "example.com") && a.error == TEL_ERR_NONE,
            "args: -s before the host"); }
    { struct tel_args a = PARSE("example.com", "--serial");
      check(a.serial && !strcmp(a.host, "example.com"), "args: --serial after the host"); }
    { struct tel_args a = PARSE("--");
      check(!a.host && a.error == TEL_ERR_NONE, "args: a bare -- is not a host"); }
    { struct tel_args a = PARSE("--", "-weird");
      check(!strcmp(a.host, "-weird"), "args: -- makes the next argument a host"); }
    { struct tel_args a = PARSE("-");
      check(a.host && !strcmp(a.host, "-"), "args: a bare - is a host"); }
    { char *argv[] = { "telnet" };
      struct tel_args a;
      tel_args_parse(argv, 1, &a);
      check(!a.host && !a.help && a.error == TEL_ERR_NONE, "args: no arguments at all"); }

    /* The guard: the chip is always preferred and the serial gateway is
     * opt-in -- the default never puts a frame on the SSC. */
    { struct tel_args a = PARSE("example.com");
      struct tel_transport t;
      tel_transport_pick(&a, &t);
      check(t.prefer_ksock == 1 && t.refuse_gateway == 1,
            "transport: the chip is preferred and the serial gateway is refused"); }
    { struct tel_args a = PARSE("example.com", "23");
      struct tel_transport t;
      tel_transport_pick(&a, &t);
      check(t.prefer_ksock == 1 && t.refuse_gateway == 1,
            "transport: a plain host:port still refuses the gateway"); }
    { struct tel_args a = PARSE("--serial", "example.com");
      struct tel_transport t;
      tel_transport_pick(&a, &t);
      check(t.prefer_ksock == 1 && t.refuse_gateway == 0,
            "transport: --serial allows the gateway and still prefers the chip"); }
    check(TEL_EXIT_OK == 0 && TEL_EXIT_NET == 1 && TEL_EXIT_USAGE == 2 &&
              TEL_EXIT_NO_SERIAL == 3,
          "exit codes: 0 session, 1 network, 2 usage, 3 needs --serial");
    /* MAUX_NET_BACKEND=netd turns the chip opt-in off inside the SDK, so the
     * guard has to catch it in the app or it never runs. */
    check(!tel_env_forces_gateway(0) && !tel_env_forces_gateway("") &&
              !tel_env_forces_gateway("ksock") && tel_env_forces_gateway("netd"),
          "env: only MAUX_NET_BACKEND=netd counts as a forced gateway");

    if (fails)
        printf("telnet-host-test: %d FAILURES\n", fails);
    else
        printf("telnet-host-test: ALL PASS\n");
    return fails != 0;
}
