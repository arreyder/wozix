/* netstat_core.h -- pure-C formatting for the A2-1546 W5100 chip-socket
 * summary. No SDK, no syscalls: netstat_core_host_test.c drives these with
 * synthetic register snapshots, so the row and fallback text is checked on
 * the host instead of only on a machine with a chip.
 *
 * A socket snapshot is the 18-byte register block $00-$11 of one W5100
 * socket, read through indirect auto-increment: MR, CMDR, IR, SR, PORT(2),
 * DHAR(6), DIPR(4), DPORT(2). */
#ifndef MAUX_NETSTAT_CORE_H
#define MAUX_NETSTAT_CORE_H

#include <stdio.h>
#include <string.h>

#define NS_SOCKETS 4
#define NS_SNAP    18           /* MR..DPORT, one socket block ($00-$11) */

/* Why the chip summary is not a socket table. */
#define NS_ABSENT_NO_OP   0     /* the kernel has no SYS_KSTAT op 3 */
#define NS_ABSENT_NO_CHIP 1     /* no w5100.drv / chip found at boot */
#define NS_ABSENT_NO_SLOT 2     /* resident, but its slot was not recorded */

static inline const char *netstat_chip_absent(int reason)
{
    switch (reason) {
    case NS_ABSENT_NO_OP:
        return "W5100 chip sockets: unknown (SYS_KSTAT op 3 unavailable)";
    case NS_ABSENT_NO_SLOT:
        return "W5100 chip sockets: no chip found (w5100.drv resident, no slot)";
    default:
        return "W5100 chip sockets: absent (no w5100.drv or chip at boot)";
    }
}

static inline const char *netstat_sr_name(unsigned char sr)
{
    switch (sr) {
    case 0x00: return "closed";
    case 0x13: return "init";
    case 0x14: return "listen";
    case 0x15: return "syn-sent";
    case 0x16: return "syn-recv";
    case 0x17: return "established";
    case 0x18: return "fin-wait";
    case 0x1A: return "closing";
    case 0x1B: return "time-wait";
    case 0x1C: return "close-wait";
    case 0x1D: return "last-ack";
    case 0x22: return "udp";
    case 0x32: return "ip-raw";
    case 0x42: return "mac-raw";
    case 0x5F: return "pppoe";
    default: return (const char *)0;
    }
}

static inline const char *netstat_mr_name(unsigned char mr)
{
    switch (mr & 0x0f) {
    case 1: return "tcp";
    case 2: return "udp";
    case 3: return "ip-raw";
    case 4: return "mac-raw";
    case 5: return "pppoe";
    default: return "-";
    }
}

/* One "  sockN: ..." summary line for socket n; always NUL-terminated. */
static inline char *netstat_fmt_sock(unsigned n, const unsigned char *s,
                                     char *out, unsigned outlen)
{
    unsigned sr = s[3], proto = s[0] & 0x0f;
    unsigned port = ((unsigned)s[4] << 8) | s[5];
    const char *name;

    if (sr == 0x00) {                       /* closed: no mode, port, peer */
        snprintf(out, outlen, "  sock%u: closed", n);
        return out;
    }
    name = netstat_sr_name(sr);
    if (!name)                              /* unknown status: raw byte */
        snprintf(out, outlen, "  sock%u: %s sr=0x%02X", n,
                 netstat_mr_name(proto), sr);
    else if (sr >= 0x22) {                  /* UDP/IP-raw/...: name only */
        if (port)
            snprintf(out, outlen, "  sock%u: %s port %u", n, name, port);
        else
            snprintf(out, outlen, "  sock%u: %s", n, name);
    } else if (port) {
        snprintf(out, outlen, "  sock%u: %s %s port %u", n,
                 netstat_mr_name(proto), name, port);
    } else {
        snprintf(out, outlen, "  sock%u: %s %s", n,
                 netstat_mr_name(proto), name);
    }
    if (sr >= 0x15 && sr <= 0x1D && (s[12] | s[13] | s[14] | s[15])) {
        unsigned len = (unsigned)strlen(out);
        if (len < outlen)
            snprintf(out + len, outlen - len, " <- %u.%u.%u.%u:%u",
                     s[12], s[13], s[14], s[15],
                     ((unsigned)s[16] << 8) | s[17]);
    }
    return out;
}

#endif
