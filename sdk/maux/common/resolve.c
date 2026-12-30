/* resolve.c -- the shared Linux-style resolver (A2-1374).
 *
 * Separate .o, exactly like net_resolve.c: the linker pulls it in only when
 * maux_resolve* is referenced, so non-callers pay 0 B and it adds zero kernel
 * bytes (it reuses ksock.c, net.c and net_resolve.c, no new syscalls).
 *
 * The steps and their failure shapes:
 *   literal      the dotted-quad parse, no I/O;
 *   /etc/hosts   up to 2 KiB read, the pure rc_hosts_lookup parser;
 *   CoGS $0B     an installed maux_resolve_chip_fn (A2-1397/A2-1416): the
 *                owned service's RESOLVE.  It runs first because the card
 *                answers from its own network; any failure (ENODEV/EBUSY/
 *                timeout/ERROR) falls through to the next step, so a machine
 *                without a card keeps the exact old behaviour;
 *   DNS          /etc/resolv.conf first `nameserver`, an A query over
 *                ksock UDP:53, `search`/`domain` suffix candidates for a bare
 *                name, 4 s per attempt; ENODEV/ENOSYS means "no chip";
 *   gateway      net_resolve() (a2netgw CmdResolve over the SSC) unless the
 *                caller refused it.
 */
#include <errno.h>
#include <fcntl.h>
#include <ksock.h>
#include <kstat.h>
#include <maux.h>
#include <net.h>
#include <string.h>
#include <unistd.h>

#include "../include/resolve.h"

#define RESOLVE_HOSTS_MAX 512      /* /etc/hosts read cap (BSS on the target) */
#define RESOLVE_CONF_MAX  256      /* /etc/resolv.conf read cap */
#define DNS_WAIT_TICKS    240UL    /* 4 s: one A query to a LAN resolver */

/* The hosts text is dead before DNS runs; the DNS resolv text and its parsed
 * result reuse the same window (hosts_lookup has copied its matches out by
 * then), which keeps the resolver's BSS one window instead of two. */
static union {
    char hosts[RESOLVE_HOSTS_MAX];
    struct {
        char resolv[RESOLVE_CONF_MAX];
        rc_resolv rv;
        char qname[RC_NAME_MAX];
    } dns;
} rtext;
static unsigned char dns_pkt[160];
static maux_resolve_chip_fn chip_backend;
static unsigned char gateway_on = 1;

static MAUX_NOINLINE int read_file(const char *path, char *buf, unsigned cap)
{
    int fd = open(path, O_RDONLY), n;

    if (fd < 0)
        return -1;
    n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0)
        return -1;
    buf[n] = '\0';
    return n;
}

static MAUX_NOINLINE int list_addrs(const ip4_addr *addrs, int n, char *out, unsigned cap)
{
    unsigned used = 0;
    int i, count = 0;

    for (i = 0; i < n; i++) {
        char t[16];
        int tl = rc_ip4_format(addrs[i], t, sizeof t);
        if (tl <= 0 || !rc_put(out, cap, &used, t, (unsigned)tl))
            break;
        count++;
    }
    if (count == 0) {      /* an output too small for a single address */
        errno = ENAMETOOLONG;
        return -1;
    }
    return count;
}

static MAUX_NOINLINE int hosts_lookup(const char *name, char *out, unsigned cap)
{
    int n = read_file(MAUX_RESOLVE_HOSTS_PATH, rtext.hosts, sizeof rtext.hosts);
    int c;

    if (n <= 0)
        return -1;
    c = rc_hosts_lookup(rtext.hosts, (unsigned)n, name, out, cap);
    return c > 0 ? c : -1;
}

/* The wire codec is a header shared with netd; compiling it once through a
 * noinline wrapper keeps LLVM-MOS LTO from planting a copy at every caller
 * (A2-1374: an inline dns_parse_reply per call site was kilobytes). */
static MAUX_NOINLINE int dns_reply_accept(const unsigned char *pkt, int len,
                                          unsigned id, const char *qname,
                                          ip4_addr *out, int max)
{
    if (max < 1)
        return -1;
    return rc_dns_first_a(pkt, len, id, qname, out) == 0 ? 1 : -1;
}

/* One A query per nameserver and search candidate. On success returns the
 * number of addresses copied; -1 otherwise, with errno from the deepest
 * failure (ENODEV/ENOSYS kept intact so "no chip" is distinguishable). */
static MAUX_NOINLINE int chip_dns(const char *name, ip4_addr *addrs, int max)
{
    struct maux_tickinfo tick;
    unsigned id;
    unsigned long now = 0;
    unsigned char nsb[4];
    int n, c, cands;

    n = read_file(MAUX_RESOLVE_CONF_PATH, rtext.dns.resolv, sizeof rtext.dns.resolv);
    if (n <= 0 || rc_resolv_parse(rtext.dns.resolv, n, &rtext.dns.rv) <= 0) {
        errno = ENOENT;
        return -1;
    }
    if (maux_tick(&tick) == 0)
        now = tick.ticks;
    id = (unsigned)(now ^ ((unsigned long)getpid() << 8) ^ (now >> 7)) & 0xFFFFu;
    cands = rc_candidates(name, &rtext.dns.rv);
    rc_ip4_bytes(rtext.dns.rv.ns, nsb);         /* the first nameserver */

    for (c = 0; c < cands && c <= RC_SEARCH_MAX; c++) {
        unsigned long deadline = 0;
        int qn, fd, got, rlen;

        if (rc_candidate(name, &rtext.dns.rv, c, rtext.dns.qname,
                         sizeof rtext.dns.qname) < 0)
            continue;
        qn = rc_dns_build_a(rtext.dns.qname, id, dns_pkt, (int)sizeof dns_pkt);
        if (qn < 0) {
            errno = EINVAL;
            return -1;
        }
        fd = ksock_open(KSOCK_UDP, nsb, IP4_PORT_DNS, 0);
        if (fd < 0) {
            if (errno == ENODEV || errno == ENOSYS)
                return -1;              /* no chip/driver: try the backends */
            continue;                   /* all sockets busy: next attempt */
        }
        if (write(fd, dns_pkt, (unsigned)qn) != qn) {
            close(fd);
            continue;
        }
        if (maux_tick(&tick) == 0)
            deadline = tick.ticks + DNS_WAIT_TICKS;
        for (;;) {
            int pr;
            unsigned char mask = (unsigned char)(1u << fd);

            if (deadline != 0 && maux_tick(&tick) == 0 && tick.ticks >= deadline)
                break;
            pr = maux_poll(mask, deadline);
            if (pr < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            if (pr == 0)
                break;                  /* the deadline passed */
            rlen = read(fd, dns_pkt, (int)sizeof dns_pkt);
            if (rlen <= 0)
                break;
            got = dns_reply_accept(dns_pkt, rlen, id, rtext.dns.qname, addrs, max);
            if (got > 0) {
                close(fd);
                return got;
            }
            if (rlen >= 12 &&
                (((unsigned)dns_pkt[0] << 8) | dns_pkt[1]) == id) {
                close(fd);              /* our id, unusable answer: next */
                break;
            }
            /* someone else's datagram: keep waiting for ours */
        }
        close(fd);
    }
    errno = ENOENT;
    return -1;
}

static MAUX_NOINLINE int resolve_list(const char *name, char *out, unsigned cap, int gateway)
{
    ip4_addr a;
    int n;

    if (!name || !*name || !out || cap < 2) {
        errno = EINVAL;
        return -1;
    }
    if (rc_ip4_parse(name, &a))
        return list_addrs(&a, 1, out, cap);
    n = hosts_lookup(name, out, cap);
    if (n > 0)
        return n;
    if (chip_backend) {
        ip4_addr one;
        if (chip_backend(name, &one) == 0)
            return list_addrs(&one, 1, out, cap);
        /* ENODEV/EBUSY/timeout/ERROR: keep errno for the final failure, but
         * try the W5100/65C02 DNS path exactly as before. */
    }
    {
        ip4_addr addrs[RC_MAX_ADDRS];
        int got = chip_dns(name, addrs, RC_MAX_ADDRS);
        if (got > 0)
            return list_addrs(addrs, got, out, cap);
    }
    if (gateway) {
        int g = net_resolve(name, out, cap);
        if (g > 0)
            return g;
    }
    if (errno == 0)
        errno = ENOENT;
    return -1;
}

void maux_resolve_set_chip_backend(maux_resolve_chip_fn fn)
{
    chip_backend = fn;
}

void maux_resolve_set_gateway(int enabled)
{
    gateway_on = enabled ? 1 : 0;
}

int maux_resolve_list(const char *name, char *out, unsigned cap)
{
    return resolve_list(name, out, cap, gateway_on);
}

int maux_resolve(const char *name, ip4_addr *out)
{
    char list[24];
    int n = resolve_list(name, list, sizeof list, gateway_on);

    if (n <= 0)
        return -1;
    if (!rc_ip4_parse(list, out)) {
        errno = EIO;
        return -1;
    }
    return 0;
}

/* The chip-only resolve: literal -> /etc/hosts (first address) -> chip DNS ->
 * the CoGS backend. Kept separate from resolve_list() so a client that only
 * needs one address (ksockcli.h's kc_open) does not link the gateway/list
 * machinery at all. Returns 0 with *out, or -1 with errno. */
static MAUX_NOINLINE int chip_resolve(const char *name, ip4_addr *out)
{
    ip4_addr a;
    int n;

    if (!name || !*name || !out) {
        errno = EINVAL;
        return -1;
    }
    if (rc_ip4_parse(name, &a)) {
        *out = a;
        return 0;
    }
    n = read_file(MAUX_RESOLVE_HOSTS_PATH, rtext.hosts, sizeof rtext.hosts);
    if (n > 0 && rc_hosts_first(rtext.hosts, (unsigned)n, name, out) == 0)
        return 0;
    {
        ip4_addr addrs[1];
        int got = chip_dns(name, addrs, 1);
        if (got > 0) {
            *out = addrs[0];
            return 0;
        }
    }
    if (chip_backend && chip_backend(name, out) == 0)
        return 0;
    if (errno == 0)
        errno = ENOENT;
    return -1;
}

int maux_resolve_chip(const char *name, ip4_addr *out)
{
    return chip_resolve(name, out);
}

/* The client-side bridge (A2-1614; resolve.h): the same chip-only order as
 * maux_resolve_chip, but shaped for the tools that build a "tcp://host:port"
 * spec -- a literal is copied unchanged (no I/O, so the raw-IPv4 fast path
 * stays fast) and a name becomes the dotted literal the chip transport takes.
 * `out` is written only on success. */
int maux_resolve_literal(const char *host, char *out, unsigned cap)
{
    ip4_addr a;
    unsigned n;

    if (!host || !*host || !out || cap < MAUX_RESOLVE_LITERAL_MAX) {
        errno = EINVAL;
        return -1;
    }
    if (rc_ip4_parse(host, &a)) {
        n = (unsigned)strlen(host);
        if (n >= cap) {
            errno = ENAMETOOLONG;
            return -1;
        }
        memcpy(out, host, n + 1u);
        return 0;
    }
    if (chip_resolve(host, &a) != 0)
        return -1;
    if (rc_ip4_format(a, out, (int)cap) <= 0) {
        errno = ENAMETOOLONG;
        return -1;
    }
    return 0;
}
