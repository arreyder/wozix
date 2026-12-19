/* End-to-end host test for sdk/maux/common/resolve.c (A2-1424).
 *
 * The shipped resolver is compiled *unmodified* against a fake ksock UDP
 * transport and a fake gateway, so the whole order is exercised deterministically:
 *
 *   numeric IPv4 literal  -> no I/O
 *   /etc/hosts            -> no I/O
 *   CoGS $0B backend      -> success short-circuits the UDP DNS path
 *   ksock UDP:53          -> fall-through on ENODEV/EBUSY/ETIMEDOUT/ERROR
 *   a2netgw gateway       -> last resort, explicitly enabled
 *
 * The resolver reads MAUX_RESOLVE_HOSTS_PATH / MAUX_RESOLVE_CONF_PATH at
 * compile time; the build passes a per-run temp dir (see
 * scripts/test-cogs-callers.py).  The fake transport wraps read/write/close
 * so real file I/O (hosts/resolv.conf) still uses libc, while the fake
 * socket fd is served from a scripted A reply.
 *
 * No card, no emulator, no network.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <resolve.h>

int _errno;                     /* SDK errno.h: errno -> _errno off-CC65 */
unsigned char __oserror;

/* ---- fake ksock UDP transport ------------------------------------------- */

#define FAKE_FD 42

static int udp_opens, udp_writes, udp_reads;
static int udp_open_errno;      /* e.g. ENODEV: no chip */
static int udp_ready = 1;       /* 0: the poll deadline passes */
static int udp_malformed;       /* build a truncated answer */
static unsigned char qbuf[300], rbuf[300];
static int qlen, rlen, rpos;

int ksock_open(int type, const unsigned char *addr, unsigned port,
               unsigned lport)
{
    (void)type; (void)addr; (void)port; (void)lport;
    ++udp_opens;
    if (udp_open_errno) {
        errno = udp_open_errno;
        return -1;
    }
    return FAKE_FD;
}

static void build_reply(void)
{
    int qend = 12, p;

    if (qlen < 16) {
        rlen = 0;
        return;
    }
    while (qend < qlen && qbuf[qend])
        qend += qbuf[qend] + 1;
    qend += 1 + 4;                       /* NUL + qtype + qclass */
    if (qend > qlen) {
        rlen = 0;
        return;
    }
    memcpy(rbuf, qbuf, (size_t)qend);
    rbuf[2] = 0x81; rbuf[3] = 0x80;      /* QR + RA + RD */
    rbuf[6] = 0; rbuf[7] = 1;            /* ancount = 1 */
    rbuf[8] = rbuf[9] = rbuf[10] = rbuf[11] = 0;
    p = qend;
    rbuf[p++] = 0xC0; rbuf[p++] = 0x0C;  /* answer: pointer to qname */
    rbuf[p++] = 0; rbuf[p++] = 1;        /* type A */
    rbuf[p++] = 0; rbuf[p++] = 1;        /* class IN */
    rbuf[p++] = 0; rbuf[p++] = 0; rbuf[p++] = 0; rbuf[p++] = 60;
    rbuf[p++] = 0; rbuf[p++] = 4;
    rbuf[p++] = 203; rbuf[p++] = 0; rbuf[p++] = 113; rbuf[p++] = 7;
    rlen = udp_malformed ? p - 2 : p;    /* truncated rdlength/address */
    rpos = 0;
}

ssize_t __real_write(int fd, const void *buf, size_t n);
ssize_t __wrap_write(int fd, const void *buf, size_t n)
{
    if (fd == FAKE_FD) {
        qlen = (int)n;
        if (qlen > (int)sizeof qbuf)
            qlen = sizeof qbuf;
        memcpy(qbuf, buf, (size_t)qlen);
        ++udp_writes;
        build_reply();
        return (ssize_t)n;
    }
    return __real_write(fd, buf, n);
}

ssize_t __real_read(int fd, void *buf, size_t n);
ssize_t __wrap_read(int fd, void *buf, size_t n)
{
    size_t left;

    if (fd != FAKE_FD)
        return __real_read(fd, buf, n);
    ++udp_reads;
    left = (size_t)(rlen - rpos);
    if (left == 0) {
        errno = EAGAIN;
        return -1;
    }
    if (n > left)
        n = left;
    memcpy(buf, rbuf + rpos, n);
    rpos += (int)n;
    return (ssize_t)n;
}

int __real_close(int fd);
int __wrap_close(int fd)
{
    if (fd == FAKE_FD)
        return 0;
    return __real_close(fd);
}

int maux_poll(unsigned char mask, unsigned long deadline)
{
    (void)mask; (void)deadline;
    return udp_ready ? 1 : 0;
}

int maux_tick(struct maux_tickinfo *out)
{
    static unsigned long ticks;

    if (out) {
        out->mode = 0;
        out->ticks = ++ticks;
    }
    return 0;
}

/* ---- fake a2netgw gateway ----------------------------------------------- */

static int gw_calls;
static int gw_errno;
static const char *gw_answer = "198.51.100.7";

int net_resolve(const char *name, char *out, unsigned int cap)
{
    (void)name;
    ++gw_calls;
    if (gw_errno) {
        errno = gw_errno;
        return -1;
    }
    if (strlen(gw_answer) + 1 > cap) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(out, gw_answer);
    return 1;
}

/* ---- fake CoGS $0B backend ---------------------------------------------- */

static int cogs_calls, cogs_errno;
static const char *cogs_answer = "203.0.113.4";

static int fake_cogs(const char *name, ip4_addr *out)
{
    (void)name;
    ++cogs_calls;
    if (cogs_errno) {
        errno = cogs_errno;
        return -1;
    }
    return rc_ip4_parse(cogs_answer, out) ? 0 : -1;
}

/* ---- fixtures + checks --------------------------------------------------- */

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static void write_text(const char *path, const char *s)
{
    FILE *f = fopen(path, "w");

    if (!f) {
        printf("resolve fallback test: cannot write %s\n", path);
        fails++;
        return;
    }
    fputs(s, f);
    fclose(f);
}

static void reset_io(void)
{
    udp_opens = udp_writes = udp_reads = 0;
    udp_open_errno = 0;
    udp_ready = 1;
    udp_malformed = 0;
    gw_calls = 0;
    gw_errno = 0;
    cogs_calls = 0;
    cogs_errno = 0;
}

static int ip_is(ip4_addr a, const char *want)
{
    char t[24];

    if (rc_ip4_format(a, t, sizeof t) <= 0)
        return 0;
    return strcmp(t, want) == 0;
}

int main(void)
{
    ip4_addr a;

    /* The resolver reads these two files; the build points the macros at a
     * per-run temp dir. */
    write_text(MAUX_RESOLVE_HOSTS_PATH, "203.0.113.3 host.test\n");
    write_text(MAUX_RESOLVE_CONF_PATH, "nameserver 203.0.113.1\nsearch lan\n");

    printf("== resolve: literal, hosts, CoGS, UDP, gateway fall-through ==\n");

    /* 1. Numeric IPv4 literal: no I/O of any kind. */
    reset_io();
    maux_resolve_set_gateway(1);
    maux_resolve_set_chip_backend(NULL);
    check(maux_resolve("1.2.3.4", &a) == 0 && rc_ip4_parse("1.2.3.4", &a) &&
          udp_opens == 0 && cogs_calls == 0 && gw_calls == 0,
          "literal: 1.2.3.4 resolves with no transport call");

    /* 2. /etc/hosts: still before the card and the wire. */
    reset_io();
    check(maux_resolve("host.test", &a) == 0 && ip_is(a, "203.0.113.3") &&
          udp_opens == 0 && cogs_calls == 0 && gw_calls == 0,
          "hosts: the hosts file short-circuits before CoGS and UDP");

    /* 3. CoGS success: the card answer must short-circuit ksock UDP. */
    reset_io();
    maux_resolve_set_gateway(0);
    maux_resolve_set_chip_backend(fake_cogs);
    check(maux_resolve("cogs.test", &a) == 0 && cogs_calls == 1 &&
          udp_opens == 0 && udp_writes == 0,
          "cogs: a card answer short-circuits the UDP DNS path");

    /* 4-7. Every CoGS failure shape falls through to the UDP DNS answer. */
    {
        static const struct {
            int err;
            const char *what;
        } shapes[] = {
            { ENODEV, "ENODEV (no card)" },
            { EBUSY, "EBUSY (another owner)" },
            { ETIMEDOUT, "ETIMEDOUT (card deadline)" },
            { EHOSTUNREACH, "EHOSTUNREACH (card ERROR)" },
        };
        unsigned i;

        for (i = 0; i < sizeof shapes / sizeof shapes[0]; ++i) {
            char buf[96];

            reset_io();
            cogs_errno = shapes[i].err;
            snprintf(buf, sizeof buf, "cogs %s falls through to UDP DNS",
                     shapes[i].what);
            check(maux_resolve("fall.test", &a) == 0 && cogs_calls == 1 &&
                  udp_opens == 1 && udp_writes == 1 && ip_is(a, "203.0.113.7"),
                  buf);
        }
    }

    /* 8. A malformed/truncated DNS reply is rejected, not accepted. */
    reset_io();
    cogs_errno = ENODEV;
    udp_malformed = 1;
    check(maux_resolve("bad.test", &a) == -1,
          "udp: a truncated A reply yields no address");

    /* 9. The gateway is the last resort and only when enabled. */
    reset_io();
    maux_resolve_set_chip_backend(NULL);
    maux_resolve_set_gateway(1);
    udp_open_errno = ENODEV;             /* no W5100 chip/transport */
    check(maux_resolve("gw.test", &a) == 0 && gw_calls == 1 &&
          ip_is(a, "198.51.100.7"),
          "gateway: resolves when the chip path is absent");
    reset_io();
    maux_resolve_set_gateway(0);
    udp_open_errno = ENODEV;
    check(maux_resolve("gw.test", &a) == -1 && gw_calls == 0,
          "gateway: disabled by the caller, the resolver fails closed");

    printf("== client helper: maux_resolve_literal (A2-1614) ==\n");

    /* The tools' bridge to the chip transports: a literal must be copied with
     * no I/O at all, a name must resolve over the chip (hosts, then DNS), and
     * a name that does not resolve must fail closed -- never 0.0.0.0, never a
     * partial write, and never a single frame on the SSC gateway. */
    {
        char out[32];

        reset_io();
        maux_resolve_set_gateway(1);
        maux_resolve_set_chip_backend(NULL);
        memset(out, 'X', sizeof out);
        check(maux_resolve_literal("1.2.3.4", out, sizeof out) == 0 &&
              strcmp(out, "1.2.3.4") == 0 &&
              udp_opens == 0 && cogs_calls == 0 && gw_calls == 0,
              "literal: the client helper copies the dotted quad, no I/O");

        reset_io();
        check(maux_resolve_literal("host.test", out, sizeof out) == 0 &&
              strcmp(out, "203.0.113.3") == 0 &&
              udp_opens == 0 && cogs_calls == 0 && gw_calls == 0,
              "hosts: the client helper takes /etc/hosts before any wire call");

        reset_io();
        maux_resolve_set_chip_backend(NULL);
        check(maux_resolve_literal("fall.test", out, sizeof out) == 0 &&
              strcmp(out, "203.0.113.7") == 0 &&
              udp_opens == 1 && cogs_calls == 0,
              "resolver: the client helper lands the chip DNS A answer");

        /* The resolver's last chip step: with the W5100 gone, the installed
         * CoGS backend answers and the SSC is still untouched. */
        reset_io();
        maux_resolve_set_chip_backend(fake_cogs);
        udp_open_errno = ENODEV;
        check(maux_resolve_literal("cogs.test", out, sizeof out) == 0 &&
              strcmp(out, "203.0.113.4") == 0 &&
              cogs_calls == 1 && gw_calls == 0,
              "resolver: the client helper lands the CoGS backend answer");

        reset_io();
        maux_resolve_set_chip_backend(NULL);
        udp_open_errno = ENODEV;
        memset(out, 'X', sizeof out);
        errno = 0;
        check(maux_resolve_literal("nothing.test", out, sizeof out) == -1 &&
              errno != 0 && out[0] == 'X',
              "unresolved: the client helper fails closed and writes nothing");

        /* The A2-1253 property: even with the gateway enabled, this helper is
         * chip-only, so telnet can resolve a name without ever touching the
         * SSC that carries a getty. */
        reset_io();
        maux_resolve_set_gateway(1);
        udp_open_errno = ENODEV;
        check(maux_resolve_literal("nothing.test", out, sizeof out) == -1 &&
              gw_calls == 0,
              "chip-only: the SSC gateway is never a client-helper step");

        reset_io();
        check(maux_resolve_literal("1.2.3.4", out, 8) == -1 && errno == EINVAL &&
              out[0] == 'X',
              "caps: a buffer under MAUX_RESOLVE_LITERAL_MAX is refused");
    }

    printf("resolve fallback host test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
