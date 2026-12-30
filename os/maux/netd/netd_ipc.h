/* netd_ipc.h -- the file-backed control/state channel between netd and the IP
 * tools (A2-663).
 *
 * Batch B needs `ifconfig`, `route`, `nslookup` and `a2dump` to read and change
 * netd's configuration and counters with **0 new syscalls**, so the state is
 * plain text in three well-known files (docs/architecture/native-net-interfaces
 * .md section 2 names SYS_DEVQ/SYS_SVC as the proper interface; this is the
 * v0 file channel until that kernel work lands):
 *
 *   netd.conf   ip/mask/gw/mtu/dns, one "key value" per line
 *   netd.stat   cumulative counters, one "key value" per line
 *   netd.req    netd's outbound request queue (it is consumed: netd
 *                        truncates it after reading), one request per line
 *   netd.tap    "RX <hex>" / "TX <hex>", one datagram per line, kept
 *                        when capture is on: a2dump formats these lines and
 *                        nslookup scans them for its DNS reply
 *
 * Everything here is pure C (static inline): the host tests parse and format
 * the exact bytes the target writes, and a malformed file can never make a
 * tool misbehave -- every parse is bounds-checked and either succeeds or is
 * reported. A caller parsing a conf MUST initialise it with netd_conf_default()
 * first: a malformed or absent value leaves that field at whatever it held.
 */
#ifndef MAUX_NETD_NETD_IPC_H
#define MAUX_NETD_NETD_IPC_H

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "ipv4_core.h"

/* ---- the state directory (A2-683/A2-684) ----
 * The state has to live where the *kernel's* VFS can create a file, and no
 * other test will do:
 *
 *   - mkdir() is a raw ProDOS MLI call (sdk/maux/common/fs.c), so it happily
 *     creates /var/run on the play volume;
 *   - the same volume is mounted through the read-only ProDOS filesystem
 *     (os/maux/vfs/prodos_ro.c), so open(O_CREAT) on it fails -- which is why
 *     netd could create its own run directory, report no error at all, and
 *     still leave the tools with no netd.conf to find (A2-683: the tools all
 *     silently took the gateway path instead).
 *
 * So probe with the operation that has to work: create a marker file. The
 * Minix volume the card mounts at /mnt/MINIX is the writable one, and the
 * playground card stages <vol>/var/run there. On a host the first candidate
 * wins and the paths stay /var/run/<name>. */
#ifndef NETD_STATE_DIRS
#define NETD_STATE_DIRS "/var/run", "/mnt/MINIX/var/run"
#endif

static inline const char *netd_state_dir(void)
{
    static const char *dirs[] = { NETD_STATE_DIRS };
    static int cached = -1;
    char probe[96];
    unsigned i;

    if (cached >= 0)
        return dirs[cached];
    for (i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        int fd;
        if (snprintf(probe, sizeof probe, "%s/.netd", dirs[i]) >=
                    (int)sizeof probe)
            continue;
        fd = open(probe, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) {
            close(fd);
            cached = (int)i;
            break;
        }
    }
    if (cached < 0)
        cached = (int)(sizeof dirs / sizeof dirs[0]) - 1;
    return dirs[cached];
}

/* A2-922: SYS_POLL waits on a one-byte mask of descriptors 0..7, so a device fd
 * is pollable when it is in that range; every real open() returns 3..7 and an
 * open that failed returns -1. pppnetd carried `if (dev_fd < 8) return 0;`
 * (A2-731 fixed the same line on the playground as 0aa8d9e): the inverted test
 * refused every fd it could be given, and the daemon never read /dev/ttya0.
 * One predicate, unit-tested (netd_host_test.c) and the only form xport_poll
 * and netd's loop may use (scripts/check-net-fd-guard.py). */
static inline int netd_fd_pollable(int fd)
{
    return fd >= 0 && fd < 8;
}

/* One path rebuilt per call. Every caller uses it inside a single statement,
 * so the one static buffer is safe. */
static inline const char *netd_state_path(const char *name)
{
    static char buf[96];
    (void)snprintf(buf, sizeof buf, "%s/%s", netd_state_dir(), name);
    return buf;
}

/* A2-691: never lseek() (or open with O_APPEND) a file under the state
 * directory. The kernel's seek family has no OFT_VFS arm -- PRC_SETMARK
 * (src/kernel/procfile3.s:642) handles OFT_BLK and otherwise hands the call to
 * the ProDOS MLI path with the caller's fd -- so a seek on a /mnt/MINIX fd
 * goes out with a VFS refnum and takes the caller down. Write records
 * sequentially on one open fd, or open without O_TRUNC and write a fixed-size
 * record from offset 0. */
#define NETD_CONF_PATH netd_state_path("netd.conf")
#define NETD_STAT_PATH netd_state_path("netd.stat")
#define NETD_REQ_PATH  netd_state_path("netd.req")
#define NETD_TAP_PATH  netd_state_path("netd.tap")
#define NETD_TAP_MAXLEN 1600   /* one RX/TX line, hex of a 576-byte MTU frame */
#define NETD_TCP_TX_MAX 600    /* NETD_REQ_TCP hex payload cap, bytes */
#define NETD_TCP_RX_MAX 2048   /* NETD_REQ_TCP reply data cap, bytes */

#define NETD_NAME_MAX  64

/* ---- dotted-quad ---- */
static inline int ip4_parse_dotted(const char *s, ip4_addr *out)
{
    unsigned parts[4];
    int i, n = 0;
    unsigned long v = 0;
    int digits = 0;

    if (!s)
        return 0;
    for (i = 0; i < 4; i++) {
        digits = 0;
        v = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10UL + (unsigned long)(*s - '0');
            if (v > 255UL || ++digits > 3)
                return 0;
            s++;
        }
        if (digits == 0)
            return 0;
        parts[n++] = (unsigned)v;
        if (i < 3) {
            if (*s != '.')
                return 0;
            s++;
        }
    }
    if (*s != '\0')
        return 0;
    *out = ((ip4_addr)parts[0] << 24) | ((ip4_addr)parts[1] << 16) |
           ((ip4_addr)parts[2] << 8) | (ip4_addr)parts[3];
    return 1;
}

static inline int ip4_format_dotted(ip4_addr a, char *out, int cap)
{
    int n;

    if (!out || cap < 8)
        return 0;
    n = snprintf(out, (size_t)cap, "%u.%u.%u.%u",
                 (unsigned)((a >> 24) & 0xFF), (unsigned)((a >> 16) & 0xFF),
                 (unsigned)((a >> 8) & 0xFF), (unsigned)(a & 0xFF));
    return n > 0 ? n : 0;
}

/* ---- netd.conf ---- */
typedef struct {
    ip4_addr ip, mask, gw, dns;
    unsigned mtu;
} netd_conf;

static inline void netd_conf_default(netd_conf *c)
{
    c->ip = IP4_A2;
    c->mask = 0xFFFFFF00u;
    c->gw = IP4_PEER;
    c->dns = IP4_PEER;
    c->mtu = 576;
}

/* One "key value" per line; unknown keys are ignored (forward compatible) and
 * a malformed value leaves that field alone. Returns the number of keys set. */
static inline int netd_conf_parse(const char *text, int len, netd_conf *c)
{
    int i = 0, set = 0;

    while (i < len) {
        char key[24];
        char val[NETD_NAME_MAX];
        int kl = 0, vl = 0, eol;
        ip4_addr a;

        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        while (i < eol && text[i] != ' ' && text[i] != '\t' && kl < 23)
            key[kl++] = text[i++];
        key[kl] = '\0';
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        while (i < eol && vl < NETD_NAME_MAX - 1)
            val[vl++] = text[i++];
        val[vl] = '\0';
        while (vl > 0 && (val[vl - 1] == '\r' || val[vl - 1] == ' '))
            val[--vl] = '\0';
        i = eol + 1;

        if (!kl)
            continue;
        if (strcmp(key, "ip") == 0 && ip4_parse_dotted(val, &a)) {
            c->ip = a; set++;
        } else if (strcmp(key, "mask") == 0 && ip4_parse_dotted(val, &a)) {
            c->mask = a; set++;
        } else if (strcmp(key, "gw") == 0 && ip4_parse_dotted(val, &a)) {
            c->gw = a; set++;
        } else if (strcmp(key, "dns") == 0 && ip4_parse_dotted(val, &a)) {
            c->dns = a; set++;
        } else if (strcmp(key, "mtu") == 0) {
            unsigned long v = 0;
            int ok = (*val != '\0');
            const char *p = val;
            for (; *p; p++) {
                if (*p < '0' || *p > '9') { ok = 0; break; }
                v = v * 10UL + (unsigned long)(*p - '0');
            }
            if (ok && v >= IP4_MTU_MIN && v <= IP4_MTU_MAX) {
                c->mtu = (unsigned)v; set++;
            }
        }
    }
    return set;
}

static inline int netd_conf_format(const netd_conf *c, char *out, int cap)
{
    char a[16], m[16], g[16], d[16];
    int n;

    ip4_format_dotted(c->ip, a, sizeof a);
    ip4_format_dotted(c->mask, m, sizeof m);
    ip4_format_dotted(c->gw, g, sizeof g);
    ip4_format_dotted(c->dns, d, sizeof d);
    n = snprintf(out, (size_t)cap, "# netd.conf -- written by ifconfig/route (A2-663)\nip %s\nmask %s\ngw %s\ndns %s\nmtu %u\n",
                 a, m, g, d, c->mtu);
    return n > 0 ? n : 0;
}

/* ---- netd.stat ---- */
typedef struct {
    unsigned long rx_packets, tx_packets, rx_bytes, tx_bytes;
    unsigned long crc_errors, oversize;
    unsigned long vj_compressed, vj_uncompressed;
} netd_stat;

static inline void netd_stat_zero(netd_stat *s)
{
    memset(s, 0, sizeof *s);
}

static inline int netd_stat_parse(const char *text, int len, netd_stat *s)
{
    int i = 0, set = 0;

    while (i < len) {
        char key[24];
        unsigned long v = 0;
        int kl = 0, eol, digits = 0;

        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        while (i < eol && text[i] != ' ' && text[i] != '\t' && kl < 23)
            key[kl++] = text[i++];
        key[kl] = '\0';
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        while (i < eol && text[i] >= '0' && text[i] <= '9') {
            v = v * 10UL + (unsigned long)(text[i] - '0');
            digits++;
            i++;
        }
        i = eol + 1;
        if (!kl || !digits)
            continue;
        if (strcmp(key, "rx_packets") == 0) { s->rx_packets = v; set++; }
        else if (strcmp(key, "tx_packets") == 0) { s->tx_packets = v; set++; }
        else if (strcmp(key, "rx_bytes") == 0) { s->rx_bytes = v; set++; }
        else if (strcmp(key, "tx_bytes") == 0) { s->tx_bytes = v; set++; }
        else if (strcmp(key, "crc_errors") == 0) { s->crc_errors = v; set++; }
        else if (strcmp(key, "oversize") == 0) { s->oversize = v; set++; }
        else if (strcmp(key, "vj_compressed") == 0) { s->vj_compressed = v; set++; }
        else if (strcmp(key, "vj_uncompressed") == 0) { s->vj_uncompressed = v; set++; }
    }
    return set;
}

static inline int netd_stat_format(const netd_stat *s, char *out, int cap)
{
    int n = snprintf(out, (size_t)cap,
                     "rx_packets %lu\ntx_packets %lu\nrx_bytes %lu\ntx_bytes %lu\n"
                     "crc_errors %lu\noversize %lu\nvj_compressed %lu\nvj_uncompressed %lu\n",
                     s->rx_packets, s->tx_packets, s->rx_bytes, s->tx_bytes,
                     s->crc_errors, s->oversize, s->vj_compressed, s->vj_uncompressed);
    return n > 0 ? n : 0;
}

/* ---- netd.req: one request per line, consumed by netd ----
 *   ping <ipv4> <id> <seq>
 *   udp <ipv4> <sport> <dport> <hex payload>
 *   tcp <ipv4> <dport> <tag> [<hex tx>]   (reply: netd.tcp.<tag>, A2-715)
 * A request that does not parse is skipped (and counted by the daemon), never
 * guessed at. */
#define NETD_REQ_PING 1
#define NETD_REQ_UDP  2
#define NETD_REQ_TCP  3
typedef struct {
    int kind;
    ip4_addr dst;
    unsigned id, seq, sport, dport;
#ifdef NETD_NO_TCP
    unsigned char payload[256];
    int plen;
#else
    unsigned char payload[600];
    int plen;
    char tag[16];       /* NETD_REQ_TCP reply-file tag (alnum, '_', '-') */
#endif
} netd_req;

/* Decode at most `len` characters of `s` (stopping at a NUL, as the old
 * NUL-terminated form did). netd_tcp_reply_parse used to copy the "data" field
 * into a 4 KiB static just to NUL-terminate it; decoding it in place from the
 * text it already holds takes that 4,112 bytes out of every tool that links the
 * parser (A2-924: httpget's .bss was 226 bytes over its soft-stack allowance). */
static inline int netd_hex_decode_n(const char *s, int len, unsigned char *out,
                                    int cap)
{
    int n = 0, hi = -1;

    for (; len > 0 && *s; s++, len--) {
        int v;
        if (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
            continue;
        if (*s >= '0' && *s <= '9') v = *s - '0';
        else if (*s >= 'a' && *s <= 'f') v = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'F') v = *s - 'A' + 10;
        else return -1;
        if (hi < 0) hi = v;
        else {
            if (n >= cap) return -1;
            out[n++] = (unsigned char)((hi << 4) | v);
            hi = -1;
        }
    }
    return hi < 0 ? n : -1;
}

static inline int netd_hex_decode(const char *s, unsigned char *out, int cap)
{
    return netd_hex_decode_n(s, 0x7FFF, out, cap);
}

/* Decimal, digits only; returns 0 when the field is empty or malformed. */
static inline int netd_udec(const char *s, unsigned *out)
{
    unsigned long v = 0;
    int digits = 0;

    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return 0;
        v = v * 10UL + (unsigned long)(*s - '0');
        if (v > 0xFFFFUL)
            return 0;
        digits++;
    }
    if (!digits)
        return 0;
    *out = (unsigned)v;
    return 1;
}

static inline int netd_tcp_tag_ok(const char *s)
{
    int n = 0;
    for (; *s; s++) {
        char c = *s;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
        if (++n > 15)
            return 0;
    }
    return n > 0;
}

/* Mutable-buffer parse (A2-715): tokenizes the caller's line in place, so
 * a 600-byte NETD_REQ_TCP TX payload needs no copy buffer -- the daemon's
 * static request buffer is writable, and a 512 B stack copy caps TX at
 * ~230 B. buf[len] must be a writable spare byte. Kept as a separate body
 * from netd_req_parse so each binary emits only the copy it calls: the
 * two-copy version overflowed netd.bin's RAM region. */
#ifndef NETD_NO_TCP
static inline int netd_req_parse_mut(char *buf, int len, netd_req *r)
{
    char *tok[8];
    int ntok = 0;
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                       buf[len - 1] == ' ' || buf[len - 1] == '\t'))
        buf[--len] = '\0';        /* a file line carries its newline */
    {
        char *p = buf;
        while (*p && ntok < 8) {
            while (*p == ' ' || *p == '\t')
                *p++ = '\0';
            if (!*p) break;
            tok[ntok++] = p;
            while (*p && *p != ' ' && *p != '\t')
                p++;
        }
    }
    if (ntok < 2)
        return 0;
    if (strcmp(tok[0], "ping") == 0 && ntok == 4) {
        if (!ip4_parse_dotted(tok[1], &r->dst))
            return 0;
        if (!netd_udec(tok[2], &r->id) || !netd_udec(tok[3], &r->seq))
            return 0;
        r->kind = NETD_REQ_PING;
        r->plen = 0;
        return 1;
    }
    if (strcmp(tok[0], "tcp") == 0 && (ntok == 4 || ntok == 5)) {
        if (!ip4_parse_dotted(tok[1], &r->dst))
            return 0;
        if (!netd_udec(tok[2], &r->dport) || !netd_tcp_tag_ok(tok[3]))
            return 0;
        strcpy(r->tag, tok[3]);
        r->sport = 0;
        r->id = r->seq = 0;
        r->plen = 0;
        if (ntok == 5) {
            r->plen = netd_hex_decode(tok[4], r->payload, NETD_TCP_TX_MAX);
            if (r->plen < 0)
                return 0;
        }
        r->kind = NETD_REQ_TCP;
        return 1;
    }
    if (strcmp(tok[0], "udp") == 0 && ntok >= 5) {
        if (!ip4_parse_dotted(tok[1], &r->dst))
            return 0;
        if (!netd_udec(tok[2], &r->sport) || !netd_udec(tok[3], &r->dport))
            return 0;
        r->plen = ntok >= 5 ? netd_hex_decode(tok[4], r->payload, sizeof r->payload) : 0;
        if (r->plen < 0)
            return 0;
        r->kind = NETD_REQ_UDP;
        r->id = r->seq = 0;
        return 1;
    }
    return 0;
}
#endif


/* The writable input must have room for a trailing NUL. */
static inline int netd_req_parse_inplace(char *buf, int len, netd_req *r)
{
    char *tok[8];
    int ntok = 0;

    if (len <= 0 || len >= 512)
        return 0;
    buf[len] = '\0';
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                       buf[len - 1] == ' ' || buf[len - 1] == '\t'))
        buf[--len] = '\0';        /* a file line carries its newline */
    {
        char *p = buf;
        while (*p && ntok < 8) {
            while (*p == ' ' || *p == '\t')
                *p++ = '\0';
            if (!*p) break;
            tok[ntok++] = p;
            while (*p && *p != ' ' && *p != '\t')
                p++;
        }
    }
    if (ntok < 2)
        return 0;
    if (strcmp(tok[0], "ping") == 0 && ntok == 4) {
        if (!ip4_parse_dotted(tok[1], &r->dst))
            return 0;
        if (!netd_udec(tok[2], &r->id) || !netd_udec(tok[3], &r->seq))
            return 0;
        r->kind = NETD_REQ_PING;
        r->plen = 0;
        return 1;
    }
    if (strcmp(tok[0], "udp") == 0 && ntok >= 5) {
        if (!ip4_parse_dotted(tok[1], &r->dst))
            return 0;
        if (!netd_udec(tok[2], &r->sport) || !netd_udec(tok[3], &r->dport))
            return 0;
        r->plen = ntok >= 5 ? netd_hex_decode(tok[4], r->payload, sizeof r->payload) : 0;
        if (r->plen < 0)
            return 0;
        r->kind = NETD_REQ_UDP;
        r->id = r->seq = 0;
        return 1;
    }
    return 0;
}

static inline int netd_req_parse(const char *line, int len, netd_req *r)
{
    char buf[512];
    int i;

    if (len <= 0 || len >= (int)sizeof buf)
        return 0;
    for (i = 0; i < len; i++)
        buf[i] = line[i];
    return netd_req_parse_inplace(buf, len, r);
}

static inline int netd_req_format(const netd_req *r, char *out, int cap)
{
    char a[16];
    ip4_format_dotted(r->dst, a, sizeof a);
    if (r->kind == NETD_REQ_PING)
        return snprintf(out, (size_t)cap, "ping %s %u %u\n", a, r->id, r->seq);
#ifndef NETD_NO_TCP
    if (r->kind == NETD_REQ_TCP) {
        int n = snprintf(out, (size_t)cap, "tcp %s %u %s ", a, r->dport,
                         r->tag[0] ? r->tag : "-");
        int i;
        for (i = 0; i < r->plen && n + 2 < cap; i++)
            n += snprintf(out + n, (size_t)(cap - n), "%02x", r->payload[i]);
        if (n + 1 < cap)
            n += snprintf(out + n, (size_t)(cap - n), "\n");
        return n;
    }
#endif
    if (r->kind == NETD_REQ_UDP) {
        int n = snprintf(out, (size_t)cap, "udp %s %u %u ", a, r->sport, r->dport);
        int i;
        for (i = 0; i < r->plen && n + 2 < cap; i++)
            n += snprintf(out + n, (size_t)(cap - n), "%02x", r->payload[i]);
        if (n + 1 < cap)
            n += snprintf(out + n, (size_t)(cap - n), "\n");
        return n;
    }
    return 0;
}

/* ---- NETD_REQ_TCP reply: <state_dir>/netd.tcp.<tag> ----
 *   status <code>      0 ok (FIN/EOF), 1 refused (RST), 2 timeout,
 *                      3 link down, 4 busy, 5 rx overflow (data truncated)
 *   errno <code>       daemon errno at failure, 0 on success
 *   bytes <n>          payload byte count in the data line
 *   data <hex>         received bytes (possibly empty)
 * The daemon writes the file atomically enough for a polling reader: one
 * open/write/close of the whole record. */
#define NETD_TCP_OK 0
#define NETD_TCP_ERR_REFUSED 1
#define NETD_TCP_ERR_TIMEOUT 2
#define NETD_TCP_ERR_DOWN 3
#define NETD_TCP_ERR_BUSY 4
#define NETD_TCP_ERR_OVERFLOW 5

typedef struct {
    int status;
    int err;
    unsigned char data[NETD_TCP_RX_MAX];
    int dlen;
    char tag[16];
} netd_tcp_reply;

static inline const char *netd_tcp_reply_path(const char *tag)
{
    static char buf[128];
    (void)snprintf(buf, sizeof buf, "%s/netd.tcp.%s", netd_state_dir(),
                   tag && netd_tcp_tag_ok(tag) ? tag : "bad");
    return buf;
}

static inline int netd_tcp_reply_format(const netd_tcp_reply *r, char *out,
                                        int cap)
{
    int n = snprintf(out, (size_t)cap, "status %d\nerrno %d\nbytes %d\ndata ",
                     r->status, r->err, r->dlen);
    int i;
    for (i = 0; i < r->dlen && n + 2 < cap; i++)
        n += snprintf(out + n, (size_t)(cap - n), "%02x", r->data[i]);
    if (n + 1 < cap)
        n += snprintf(out + n, (size_t)(cap - n), "\n");
    return n;
}

static inline int netd_tcp_reply_parse(const char *text, int len,
                                       netd_tcp_reply *r)
{
    int i = 0, have_status = 0, have_bytes = 0, declared = -1;
    char key[24];

    memset(r, 0, sizeof *r);
    while (i < len) {
        char val[32];
        int kl = 0, vl = 0, eol;
        while (i < len && (text[i] == ' ' || text[i] == '\t' ||
                           text[i] == '\r' || text[i] == '\n'))
            i++;
        eol = i;
        while (eol < len && text[eol] != '\n')
            eol++;
        while (i < eol && text[i] != ' ' && text[i] != '\t' && kl < 23)
            key[kl++] = text[i++];
        key[kl] = '\0';
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        if (strcmp(key, "data") == 0) {
            /* The field is decoded where it sits. The old code copied at most
             * NETD_TCP_RX_MAX * 2 + 15 characters of it into a static buffer
             * first, so a longer field was cut at that point: keep that cap. */
            int hl = eol - i;
            if (hl > NETD_TCP_RX_MAX * 2 + 15)
                hl = NETD_TCP_RX_MAX * 2 + 15;
            r->dlen = netd_hex_decode_n(text + i, hl, r->data, NETD_TCP_RX_MAX);
            i = eol;
            if (r->dlen < 0)
                return 0;
        } else {
            while (i < eol && vl < (int)sizeof val - 1)
                val[vl++] = text[i++];
            val[vl] = '\0';
            if (strcmp(key, "status") == 0) {
                unsigned v;
                if (!netd_udec(val, &v))
                    return 0;
                r->status = (int)v;
                have_status = 1;
            } else if (strcmp(key, "errno") == 0) {
                unsigned v;
                if (netd_udec(val, &v))
                    r->err = (int)v;
            } else if (strcmp(key, "bytes") == 0) {
                unsigned v;
                if (!netd_udec(val, &v))
                    return 0;
                have_bytes = 1;
                declared = (int)v;
            }
        }
        i = eol + 1;
    }
    return have_status && have_bytes && declared == r->dlen;
}

/* ---- netd.tap: "RX <hex>" / "TX <hex>" lines ---- */
static inline int netd_tap_line(int tx, const unsigned char *pkt, int len,
                                char *out, int cap)
{
    int n, i;

    if (len < 0 || 2 + len * 2 + 2 > cap)
        return -1;
    n = snprintf(out, (size_t)cap, "%s ", tx ? "TX" : "RX");
    for (i = 0; i < len; i++)
        n += snprintf(out + n, (size_t)(cap - n), "%02x", pkt[i]);
    if (n + 1 < cap)
        n += snprintf(out + n, (size_t)(cap - n), "\n");
    return n;
}

/* Read the newest records of the tap file into buf (NUL-terminated).
 *
 * A2-698: a bounded tap holds far more bytes than a tool's scan buffer, and
 * the record a tool waits for is always the newest one, so read the tail --
 * chunked, because A2-691 forbids lseek() on a /mnt/MINIX fd (the kernel
 * seek has no VFS arm and takes the caller down). When the read starts
 * mid-file the partial first line is dropped so netd_tap_next() begins on a
 * line boundary. Returns the bytes kept, 0 for an absent or empty file. */
static inline int netd_tap_read_recent(const char *path, char *buf, int cap)
{
    char chunk[256];
    int fd, n, have = 0, dropped = 0;

    if (cap < 2)
        return 0;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    while ((n = (int)read(fd, chunk, sizeof chunk)) > 0) {
        int keep;
        if (n > (int)sizeof chunk)
            n = (int)sizeof chunk;    /* read() cannot, but prove the range */
        if (n >= cap - 1) {
            /* A2-709: bound the copy against chunk[] explicitly so
             * -O2 fortify / -Werror=array-bounds can prove the range. */
            keep = cap - 1;
            if (keep > n)
                keep = n;
            memcpy(buf, chunk + n - keep, (size_t)keep);
            have = keep;
            dropped = 1;
            continue;
        }
        if (have + n > cap - 1) {
            int drop = have + n - (cap - 1);
            memmove(buf, buf + drop, (size_t)(have - drop));
            have -= drop;
            dropped = 1;
        }
        memcpy(buf + have, chunk, (size_t)n);
        have += n;
    }
    close(fd);
    if (dropped) {
        int i = 0;
        while (i < have && buf[i] != '\n')
            i++;
        if (i < have) {
            memmove(buf, buf + i + 1, (size_t)(have - i - 1));
            have -= i + 1;
        } else {
            have = 0;
        }
    }
    buf[have] = '\0';
    return have;
}

/* Read the next "RX/TX <hex>" line. *off is advanced. Returns 1 on a decoded
 * datagram, 0 at the end of the text, -1 on a malformed line (skipped). */
static inline int netd_tap_next(const char *text, int len, int *off, int *tx,
                                unsigned char *pkt, int *plen)
{
    while (*off < len) {
        int start = *off, eol = start, i = start;
        int dirlen = 0;

        while (eol < len && text[eol] != '\n')
            eol++;
        *off = eol + 1;
        while (i < eol && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r'))
            i++;
        if (i + 2 > eol)
            continue;
        if (text[i] == 'R' && text[i + 1] == 'X') { *tx = 0; dirlen = 2; }
        else if (text[i] == 'T' && text[i + 1] == 'X') { *tx = 1; dirlen = 2; }
        else
            return -1;
        i += dirlen;
        while (i < eol && (text[i] == ' ' || text[i] == '\t'))
            i++;
        {
            int hl = eol - i, n;
            if (hl >= NETD_TAP_MAXLEN)
                hl = NETD_TAP_MAXLEN - 1;
            n = netd_hex_decode_n(text + i, hl, pkt, *plen > 0 ? *plen : 1200);
            if (n < 0)
                return -1;
            *plen = n;
            return 1;
        }
    }
    return 0;
}

#endif /* MAUX_NETD_NETD_IPC_H */
