/* cogs6.c -- A2-2368: A2CoGS Slot-6 FIFO shim. See cogs6.h for the contract. Freestanding;
 * every register access is an absolute offset from BASE (never an indexed store, whose dummy
 * read would pop a FIFO byte), and every wait is bounded by CG_POLL_BUDGET polls. */
#include "cogs6.h"

static volatile u8 *cg;         /* the slot base in use, set by each entry point */

static u8 rd0(u8 off)
{
    return cg[off];
}

static void wr0(u8 off, u8 v)
{
    cg[off] = v;
}

/* Bytes the card has queued for us: RXLO/RXHI is the count behind STATUS bit 7. */
static u16 rx_avail(void)
{
    return (u16)(rd0(CG_RXLO) | ((u16)rd0(CG_RXHI) << 8));
}

static u8 wait_tx_ready(void)
{
    u16 n = CG_POLL_BUDGET;

    while (n && !(rd0(CG_STATUS) & CG_ST_TXREADY))
        n--;
    return n != 0;
}

/* Pop one card-to-host byte, or -1 when the queue is empty. Gated on the queued count, so an
 * empty FIFO's $00 is never mistaken for a stream byte. */
static int rx_byte(void)
{
    if (!rx_avail())
        return -1;
    return rd0(CG_DATA);
}

u8 cogs6_probe(volatile u8 *base)
{
    u8 i, v;

    cg = base;
    v = rd0(CG_VERSION);
    for (i = 0; i < 8; i++) {
        if (rd0(CG_ID) != CG_CARD_ID || rd0(CG_STATUS) == 0xFF || rd0(CG_VERSION) != v)
            return 0;
    }
    if (!v || v == 0xFF || v == CG_CARD_ID)
        return 0;
    return v;
}

u8 cogs6_resync(volatile u8 *base)
{
    u8 before;
    u16 n = CG_POLL_BUDGET;

    cg = base;
    before = rd0(CG_SYNC);
    wr0(CG_CONTROL, CG_CTRL_FLUSH_H2C);
    wr0(CG_CONTROL, CG_CTRL_FLUSH_C2H);
    while (n && rd0(CG_SYNC) == before)
        n--;
    return n != 0;
}

u8 cogs6_send_frame(volatile u8 *base, u8 op, const u8 *payload, u16 len)
{
    u16 i;

    cg = base;
    if (len > 2048u || !wait_tx_ready())
        return 0;
    wr0(CG_DATA, op);
    wr0(CG_DATA, (u8)len);
    wr0(CG_DATA, (u8)(len >> 8));
    for (i = 0; i < len; i++)
        wr0(CG_DATA, payload[i]);
    return 1;
}

int cogs6_recv_frame(volatile u8 *base, u8 *op, u8 *buf, u16 cap, u16 *len)
{
    u16 n = CG_POLL_BUDGET, want, i;
    int b;

    cg = base;
    while (n && rx_avail() < 3)
        n--;
    if (!n)
        return 0;
    *op = (u8)rx_byte();
    want = (u16)(rx_byte() | (rx_byte() << 8));
    if (want > 16384u)
        return -1;
    *len = want;
    if (want > cap)
        want = cap;             /* the rest is consumed below so the stream stays in frame sync */
    for (i = 0; i < want; i++) {
        b = rx_byte();
        if (b < 0)
            return 0;           /* card went quiet mid-frame: bounded, caller resyncs */
        buf[i] = (u8)b;
    }
    for (; i < *len; i++) {
        if (rx_byte() < 0)
            return 0;
    }
    return 1;
}

/* DATA events that arrive while a command waits for its own reply (a SEND_ACK, say) are
 * stream bytes, not noise: stash up to four whole events here for cogs6_poll_data, in
 * arrival order. A fifth is dropped and counted in pend_drop; the payload's stream scan
 * treats a gap as garbage and the host retries, which is the fail-closed behaviour. */
#define PEND_SLOTS 4
static u8 pend_sock[PEND_SLOTS];
static u16 pend_len[PEND_SLOTS];
static u8 pend_data[PEND_SLOTS][1024];
static u8 pend_count, pend_drop;

static void stash_data(const u8 *buf, u16 len)
{
    u16 i;

    if (!len)
        return;
    if (pend_count >= PEND_SLOTS) {
        pend_drop++;
        return;
    }
    pend_sock[pend_count] = buf[0];
    pend_len[pend_count] = len - 1 > 1024 ? 1024 : (u16)(len - 1);
    for (i = 0; i < pend_len[pend_count]; i++)
        pend_data[pend_count][i] = buf[1 + i];
    pend_count++;
}

/* Remove entry I from the stash, shifting the rest down (rare, at most 3 entries). */
static void pend_remove(u8 idx)
{
    u8 j;

    for (j = idx; j + 1 < pend_count; j++) {
        u16 i;

        pend_sock[j] = pend_sock[j + 1];
        pend_len[j] = pend_len[j + 1];
        for (i = 0; i < pend_len[j]; i++)
            pend_data[j][i] = pend_data[j + 1][i];
    }
    pend_count--;
}

/* Wait for one specific event opcode. 1 with its payload in BUF when it arrives; DATA events
 * are stashed for poll_data, other events are skipped by length (recv_frame already consumed
 * them whole). A parser ERROR ($FF socket) is a refusal, not an event to skip. */
static u8 wait_event(u8 want_op, u8 *buf, u16 cap, u16 *len)
{
    static u8 ev[1025];         /* a whole DATA event, whatever the caller waits for */
    u16 guard = 64, got, i, n;
    u8 op;

    while (guard--) {
        if (cogs6_recv_frame(cg, &op, ev, sizeof ev, &got) != 1)
            return 0;
        if (op == CG_EV_ERROR && got && ev[0] == 0xFF)
            return 0;
        if (op == CG_EV_DATA) {
            stash_data(ev, got);
            continue;
        }
        if (op == want_op) {
            n = got < cap ? got : cap;
            for (i = 0; i < n; i++)
                buf[i] = ev[i];
            *len = got;
            return 1;
        }
    }
    return 0;
}

u8 cogs6_ping(volatile u8 *base, u8 *caps)
{
    u8 buf[4];
    u16 len;

    cg = base;
    if (!cogs6_send_frame(base, CG_OP_PING, (const u8 *)0, 0))
        return 0;
    if (!wait_event(CG_EV_PING, buf, sizeof buf, &len) || len != 4)
        return 0;
    *caps = buf[3];
    return 1;
}

u8 cogs6_connect(volatile u8 *base, u8 sock, const u8 *host_ip, const u8 *port_be)
{
    static u8 pl[9], buf[8];    /* host is an IPv4 literal here: 4 bytes, no DNS on the guest */
    u16 len, i;

    cg = base;
    if (sock > 3)
        return 0;
    pl[0] = sock;
    pl[1] = 0;
    pl[2] = port_be[0];
    pl[3] = port_be[1];
    pl[4] = 4;
    for (i = 0; i < 4; i++)
        pl[5 + i] = host_ip[i];
    if (!cogs6_send_frame(base, CG_OP_CONNECT, pl, 9))
        return 0;
    if (!wait_event(CG_EV_CONNECTED, buf, sizeof buf, &len))
        return 0;
    return len == 2 && buf[0] == sock && buf[1] == 0;
}

u8 cogs6_send_data(volatile u8 *base, u8 sock, const u8 *data, u16 len)
{
    static u8 buf[8];           /* SEND_ACK waits reuse this; send_frame copies out synchronously */
    u16 ack_len;
    u8 pl_head = sock;

    cg = base;
    (void)pl_head;
    while (len) {
        u16 chunk = len > CG_MAX_SEND ? (u16)CG_MAX_SEND : len;
        u16 i;

        /* SEND payload is [sock][data]: emit sock, then the chunk, as one frame. */
        if (!wait_tx_ready())
            return 0;
        wr0(CG_DATA, CG_OP_SEND);
        wr0(CG_DATA, (u8)(chunk + 1));
        wr0(CG_DATA, (u8)((chunk + 1) >> 8));
        wr0(CG_DATA, sock);
        for (i = 0; i < chunk; i++)
            wr0(CG_DATA, data[i]);
        data += chunk;
        len = (u16)(len - chunk);
        if (!wait_event(CG_EV_SEND_ACK, buf, sizeof buf, &ack_len))
            return 0;
        if (!ack_len || buf[0] != sock)
            return 0;
    }
    return 1;
}

u16 cogs6_poll_data(volatile u8 *base, u8 sock, u8 *buf, u16 cap)
{
    static u8 ev[1024];         /* one DATA event, whole: never a stack buffer on the 6502 */
    u8 op;
    u16 len, i, k, n;

    cg = base;
    for (i = 0; i < pend_count; i++) {  /* stashed while a command waited: drain first */
        if (pend_sock[i] != sock)
            continue;
        n = pend_len[i] > cap ? cap : pend_len[i];
        for (k = 0; k < n; k++)
            buf[k] = pend_data[i][k];
        pend_remove(i);
        return n;
    }
    if (rx_avail() < 3)
        return 0;
    if (cogs6_recv_frame(base, &op, ev, sizeof ev, &len) != 1 || op != CG_EV_DATA)
        return 0;               /* consumed and skipped: not stream bytes for anyone */
    if (!len || ev[0] != sock)
        return 0;
    n = (u16)(len - 1);
    if (n > cap)
        n = cap;
    for (i = 0; i < n; i++)
        buf[i] = ev[1 + i];
    return n;
}

void cogs6_close(volatile u8 *base, u8 sock)
{
    (void)cogs6_send_frame(base, CG_OP_CLOSE, &sock, 1);
}
