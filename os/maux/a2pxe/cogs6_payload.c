/* cogs6_payload.c -- A2-2368: the loadable Slot-6 payload (linked at $4000 like a2nbd, entered
 * by a2bench BC_CHAIN kind 2 or by a2pxe directly). It is the guest data path the resident
 * A2BENCH window has no room for: probe Slot 6 (read-only), resync, PING, CONNECT socket 0 to
 * the host at the netboot block's gateway on port 6504, then carry A2BENCH frames over that
 * TCP stream. Subset by design: BC_PING -> BR_PONG and BC_INFO -> BR_INFO (transport 3,
 * CAP_COGS set); anything else is answered BR_ERROR unknown. A frame that does not check is
 * skipped a byte at a time, exactly as the serial scanner in bench.c does.
 *
 * Host address: PX_INFO's gateway when the A2PX netboot block is present and nonzero, else
 * the bench default 10.42.0.1 (docs/architecture/a2cogs-slot6-transport.md section 2).
 * Port 6504 is the W5100 deployment's port, kept for continuity. */
#include "cogs6.h"
#include "a2bench.h"

extern u8 boot_x;               /* nbd_crt.S: X (boot slot * 16) on entry */

#define HOST_PORT_LO    0x68    /* 6504, big-endian */
#define HOST_PORT_HI    0x19
#define FRAME_MAX       (PX_HEADER + BN_BODY_MAX + PX_TRAILER)

static u8 crc_hi[256], crc_lo[256];
static u8 stream[FRAME_MAX], tx[FRAME_MAX];
static u16 sfill;
static u8 have_last, last_type;
static u16 last_seq, last_crc;

static u16 le16(const u8 *p)
{
    return (u16)(p[0] | (u16)p[1] << 8);
}

static void put16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void reply(volatile u8 *cg, u8 type, u16 seq, const u8 *body, u16 len)
{
    u16 n = px_build(crc_hi, crc_lo, tx, type, seq, body, len);

    cogs6_send_data(cg, 0, tx, n);
}

/* One complete, CRC-good request in stream[at..]: answer PING/INFO, refuse the rest. */
static void handle(volatile u8 *cg, const u8 *pkt, u16 need)
{
    u8 type = pkt[2], body[BN_INFO_LEN];
    u16 seq = le16(pkt + 4), len = le16(pkt + 6), crc = le16(pkt + PX_HEADER + len), i;

    (void)need;
    if (have_last && last_type == type && last_seq == seq && last_crc == crc)
        return;                 /* a repeat gets no second answer on a stream: TCP is reliable */
    have_last = 1;
    last_type = type;
    last_seq = seq;
    last_crc = crc;
    if (type == BC_PING && len <= 64) {
        reply(cg, BR_PONG, seq, pkt + PX_HEADER, len);
        return;
    }
    if (type == BC_INFO && !len) {
        for (i = 0; i < BN_INFO_LEN; i++)
            body[i] = 0;
        body[0] = BN_VERSION;
        body[1] = 3;            /* transport 3: CoGS TCP (bench.c: 1 UDP, 2 SSC) */
        body[2] = CAP_COGS;
        body[3] = (u8)(boot_x >> 4);
        body[4] = COGS6_SLOT;
        put16(body + 6, 0x4000);
        put16(body + 8, 0x7FFF);
        put16(body + 14, BN_DATA_MAX);
        reply(cg, BR_INFO, seq, body, BN_INFO_LEN);
        return;
    }
    body[0] = BE_UNKNOWN;
    body[1] = 'u';
    body[2] = 'n';
    body[3] = 'k';
    body[4] = 'n';
    body[5] = 'o';
    body[6] = 'w';
    body[7] = 'n';
    reply(cg, BR_ERROR, seq, body, 8);
}

/* Scan STREAM for one whole good A2 frame; answer it and drop its bytes. Returns 1 when a
 * frame was consumed. Garbage is skipped one byte at a time (the bench.c serial rule). */
static u8 scan_once(volatile u8 *cg)
{
    u16 at, len, need, crc, k;

    for (at = 0; at + 1 < sfill; at++) {
        if (stream[at] != 'A' || stream[at + 1] != '2')
            continue;
        if (sfill < at + PX_HEADER)
            break;              /* header incomplete: wait for more stream bytes */
        len = le16(stream + at + 6);
        if (len > BN_BODY_MAX)
            continue;           /* noise: keep scanning after this 'A' */
        need = (u16)(PX_HEADER + len + PX_TRAILER);
        if (sfill < at + need)
            break;              /* frame incomplete: wait */
        crc = px_crc16(crc_hi, crc_lo, 0xFFFF, stream + at, (u16)(need - PX_TRAILER));
        if (stream[at + need - 2] == (u8)crc && stream[at + need - 1] == (u8)(crc >> 8) &&
            stream[at + 2] >= BC_PING && stream[at + 2] < 0x40 && !(stream[at + 2] & 1)) {
            handle(cg, stream + at, need);
            for (k = at + need; k < sfill; k++)
                stream[k - at - need] = stream[k];
            sfill = (u16)(sfill - at - need);
            return 1;
        }
    }
    if (at) {                   /* drop the garbage prefix, keep a possible tail */
        for (k = at; k < sfill; k++)
            stream[k - at] = stream[k];
        sfill = (u16)(sfill - at);
    }
    (void)cg;
    return 0;
}

void main(void)
{
    static const u8 dflt_ip[4] = { 10, 42, 0, 1 };
    static const u8 port[2] = { HOST_PORT_HI, HOST_PORT_LO };
    volatile u8 *cg = (volatile u8 *)COGS6_BASE;
    const u8 *ip = dflt_ip;
    u8 caps = 0, chunk[1024];
    u16 n, i;

    px_crc16_table(crc_hi, crc_lo);
    if (!cogs6_probe(cg))
        return;                 /* no card: fallthrough leaves the machine as it was */
    (void)cogs6_resync(cg);
    if (!cogs6_ping(cg, &caps) || !(caps & CG_CAP_NET))
        return;
    if (*(volatile u8 *)(PX_INFO + PXI_MAGIC) == 'A' && *(volatile u8 *)(PX_INFO + PXI_MAGIC + 1) == '2' &&
        *(volatile u8 *)(PX_INFO + PXI_MAGIC + 2) == 'P' && *(volatile u8 *)(PX_INFO + PXI_MAGIC + 3) == 'X') {
        static const u8 gw0[4] = { 0, 0, 0, 0 };

        ip = (const u8 *)(PX_INFO + PXI_GW);
        for (i = 0; i < 4; i++)
            if (ip[i] != gw0[i])
                break;
        if (i == 4)
            ip = dflt_ip;
    }
    if (!cogs6_connect(cg, 0, ip, port))
        return;
    for (;;) {
        n = cogs6_poll_data(cg, 0, chunk, sizeof chunk);
        for (i = 0; i < n; i++) {
            if (sfill < FRAME_MAX)
                stream[sfill++] = chunk[i];
        }
        while (scan_once(cg))
            ;
        if (sfill >= FRAME_MAX)
            sfill = 0;          /* a full buffer with no whole frame: start again */
    }
}
