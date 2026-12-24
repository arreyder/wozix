/* inetd_capacity.h -- A2-3525 bounded multi-user inetd admission policy.
 *
 * Pure C, no SDK: apps/maux/inetd.c and host tests share the quota and
 * capacity rules.  The physical socket reservation is enforced by the
 * kernel's quota-aware direct-listener API (NETOP_LISTEN_Q/ARM), while this
 * policy accounts for the OFT, pipe, descriptor, PTY and process-bank limits
 * reported by SYS_KSTAT before accepting a new remote.
 */
#ifndef A2_INETD_CAPACITY_H
#define A2_INETD_CAPACITY_H

#ifndef INETD_SESSION_SLOTS
#define INETD_SESSION_SLOTS 3       /* compiled table slots (max active 2) */
#endif
#ifndef INETD_MAX_SESSIONS
#define INETD_MAX_SESSIONS 2        /* supported concurrent sessions */
#endif
#ifndef INETD_DEFAULT_MAX_SESSIONS
#define INETD_DEFAULT_MAX_SESSIONS 2
#endif
#ifndef INETD_DEFAULT_RESERVE_SOCKETS
#define INETD_DEFAULT_RESERVE_SOCKETS 1
#endif
#ifndef INETD_MAX_RESERVE_SOCKETS
#define INETD_MAX_RESERVE_SOCKETS 3
#endif
#ifndef INETD_CHIP_SOCKETS
#define INETD_CHIP_SOCKETS 4
#endif
#ifndef INETD_OFT_LIMIT
#define INETD_OFT_LIMIT 16
#endif
#ifndef INETD_PIPE_LIMIT
#define INETD_PIPE_LIMIT 8
#endif
#ifndef INETD_FD_LIMIT
#define INETD_FD_LIMIT 8
#endif
#ifndef INETD_RX_CAP
#define INETD_RX_CAP 256
#endif
#ifndef INETD_ROUND_RX_CAP
#define INETD_ROUND_RX_CAP 128
#endif
#ifndef INETD_ROUND_CHILD_CAP
#define INETD_ROUND_CHILD_CAP 128
#endif
#ifndef INETD_ROUND_TX_CAP
#define INETD_ROUND_TX_CAP 256
#endif
#ifndef INETD_RESERVE_OFT
#define INETD_RESERVE_OFT 3             /* HTTP listener+conn+file reserve (RFC §2) */
#endif
#ifndef INETD_PIPELINE_PIPE_RESERVE
#define INETD_PIPELINE_PIPE_RESERVE 2   /* one shell pipeline (RFC §2, n<=1) */
#endif
#ifndef INETD_PTY_PAIRS
#define INETD_PTY_PAIRS 4
#endif
#ifndef INETD_PTY_RESERVED
#define INETD_PTY_RESERVED 2            /* console pair 0 + serial may use one */
#endif

struct inetd_capacity_snapshot {
    unsigned char max_sessions;
    unsigned char reserve_sockets;
    unsigned char reserve_pipes;
    unsigned char sessions;         /* occupied inetd records (incl. closing) */
    unsigned char listener_open;    /* inetd has a listener fd */
    unsigned char telnet;           /* service uses a PTY (2 pipes/OFTs) */
    unsigned char oft_used, oft_max;
    unsigned char pipes_used, pipes_max;
    unsigned char fds_used, fds_max;
    unsigned char banks_free, banks_lazy, banks_ok;
    unsigned char sockets_used, sockets_max; /* 0 = unknown; kernel also enforces */
    unsigned char ptys_free;        /* 255 = unknown; 0 = refuse */
};

/* Reject invalid or unsupported quotas before binding.  The reservation is
 * a physical socket budget: max_sessions + reserve_sockets cannot exceed the
 * chip's four sockets (the two-session default leaves one socket for HTTP or
 * an outbound probe). */
static int inetd_quota_valid(unsigned max_sessions, unsigned reserve_sockets)
{
    if (max_sessions == 0 || max_sessions > INETD_MAX_SESSIONS)
        return 0;
    if (reserve_sockets > INETD_MAX_RESERVE_SOCKETS)
        return 0;
    if (max_sessions + reserve_sockets > INETD_CHIP_SOCKETS)
        return 0;
    return 1;
}

/* Return NULL when a session may be admitted, otherwise a short reason. */
static const char *inetd_capacity_refusal(const struct inetd_capacity_snapshot *s)
{
    unsigned at_cap, listener_refund, need_fds, need_oft;
    unsigned free_fds, free_oft, free_pipes, banks;

    if (!s->max_sessions || s->sessions >= s->max_sessions)
        return "sessions";
    if (s->max_sessions + s->reserve_sockets > INETD_CHIP_SOCKETS)
        return "quota";
    if (s->sockets_max &&
        (s->sockets_used > s->sockets_max - s->reserve_sockets))
        return "sockets";
    if (!s->banks_ok)
        return "kstat";
    banks = s->banks_free + s->banks_lazy;
    if (banks < 1)
        return "banks";

    at_cap = (s->sessions + 1 >= s->max_sessions);
    listener_refund = (at_cap && s->listener_open) ? 1u : 0u;
    need_fds = 3u - listener_refund;   /* accept + PTY master/slave transient */
    need_oft = 3u - listener_refund;   /* accepted conn + two PTY OFTs */
    free_fds = (s->fds_max ? s->fds_max : INETD_FD_LIMIT) > s->fds_used
                   ? (s->fds_max ? s->fds_max : INETD_FD_LIMIT) - s->fds_used : 0;
    free_oft = (s->oft_max ? s->oft_max : INETD_OFT_LIMIT) > s->oft_used
                   ? (s->oft_max ? s->oft_max : INETD_OFT_LIMIT) - s->oft_used : 0;
    if (free_fds < need_fds)
        return "fds";
    if (free_oft < need_oft + INETD_RESERVE_OFT)
        return "oft";
    free_pipes = (s->pipes_max ? s->pipes_max : INETD_PIPE_LIMIT) > s->pipes_used
                     ? (s->pipes_max ? s->pipes_max : INETD_PIPE_LIMIT) - s->pipes_used : 0;
    if (free_pipes < 2u + s->reserve_pipes)
        return "pipes";
    if (s->telnet && s->ptys_free != 255u && s->ptys_free < 1u)
        return "ptys";
    return 0;
}

static int inetd_capacity_admit(const struct inetd_capacity_snapshot *s,
                                const char **why)
{
    const char *r = inetd_capacity_refusal(s);
    if (why)
        *why = r;
    return r == 0;
}

#endif
