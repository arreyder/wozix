/* nbd.c -- a2nbd (A2-938): 512-byte blocks of a disk image over UDP, for a2boot and whatever
 * comes after.
 *
 * a2pxe.po fetched this like any payload (tools/a2pxed.py serves it; it runs at $4000 with the
 * Uthernet II up and socket 0 an open UDP socket to the server). It asks the server how big its
 * block device is (BLKINFO), then boots from it as a2boot's stage 1 would from a card: block 0
 * says where stage 2 is, stage 2 is read to $0C00 and entered. Stage 2 is told that the SmartPort
 * is ours (a2nbd.h: BI_SP_ENTRY, BI_BLK_ENTRY), so it reads the kernel from the network.
 *
 * Keys, in the second before it boots and while it waits for an answer: ESC or M the Monitor, B
 * Applesoft, R ask again, T a self-test of the block reads (a harness compares what it leaves
 * with the image), Return or Space boot at once. Inside a call from another program (stage 2)
 * it reads no keys and draws nothing: it answers, or fails with an error after 8 tries.
 *
 * The wire protocol is a2pxe.h's; the W5100 is set up by a2pxe (this code only uses socket 0
 * through the indirect registers, in the slot the netboot block at $0380 names). */
#include "a2pxe.h"
#include "a2boot.h"
#include "a2nbd.h"

#define IO(a)       (*(volatile u8 *)(a))
#define KBD         IO(0xC000)
#define KBDSTRB     IO(0xC010)
#define RDVBL       IO(0xC019)
#define PAGE1ON     IO(0xC054)
#define PAGE2ON     IO(0xC055)
#define BI          ((volatile u8 *)BI_ADDR)
#define INFO        ((volatile u8 *)PX_INFO)

#define REPLY_FRAMES    30      /* half a second to answer */
#define SEND_FRAMES     120
#define TRIES_BLK       8
#define TRIES_INFO      20
#define COUNTDOWN       60      /* a second to press a key before it boots */
#define FAIL_FRAMES     300

/* W5100 socket 0, as a2pxe's main.c has it */
#define S0_CR       0x0401
#define S0_IR       0x0402
#define S0_SR       0x0403
#define S0_DIPR     0x040C
#define S0_DPORT    0x0410
#define S0_TX_WR    0x0424
#define S0_RX_RSR   0x0426
#define S0_RX_RD    0x0428
#define S0_TXBUF    0x4000
#define S0_RXBUF    0x6000
#define BUFMASK     0x07FF
#define CR_SEND     0x20
#define CR_RECV     0x40
#define IR_TIMEOUT  0x08
#define IR_SEND_OK  0x10
#define SR_UDP      0x22

/* SmartPort / ProDOS errors */
#define E_BADCMD    0x01
#define E_BADPCNT   0x04
#define E_BADUNIT   0x11
#define E_BADCTL    0x21
#define E_IO        0x27
#define E_NODEV     0x28
#define E_NOWRITE   0x2B
#define E_BADBLOCK  0x2D

extern u8 boot_x;
extern u16 rx_dst, rx_cnt, rx_crc, rx_dr;
extern u8 s_inline[3], p_cmd, p_unit, p_xy[2];
extern u16 p_buf, p_blk, go_vec;
extern u8 go_x;
extern u8 t_cmd, t_list[7], t_pd[6], t_err, t_c, t_x, t_y;
void rx_pull_crc(void);
void crc_init(void);
void call_sp(void);
void call_pd(void);
void go_stage2(void) __attribute__((noreturn));
void fall_monitor(void) __attribute__((noreturn));
void fall_basic(void) __attribute__((noreturn));
u8 sp_dispatch(void);
u8 pd_dispatch(void);

u8 crc16_hi[256], crc16_lo[256];

static volatile u8 *w5;
static u8 cols, cx, cy, enhanced;
static u8 server[4], server_port[2];    /* port: big-endian, as the W5100 has it */
static u32 nblocks;
static u16 seq16, retries, bad_rx;
static u8 shim_mode;                    /* inside a call from another program: no keys, no screen */
static u8 srv_err;                      /* the server's error code, when it said no */
static u8 want_test, want_now, last_v;
static u8 txbuf[PX_HEADER + 5 + PX_TRAILER];
static u8 errtext[PX_ERRTEXT + 1], prebuf[4];

/* ---- the screen (the same as a2pxe's: 80-column text by the soft switches) -------------------- */
static u16 row_base(u8 row)
{
    static const u8 third[3] = { 0, 40, 80 };

    return (u16)(0x0400 + ((u16)(row & 7) << 7) + third[row >> 3]);
}

static void put_cell(u8 x, u8 y, u8 ch)
{
    u16 at = row_base(y);

    if (cols == 80) {
        at += x >> 1;
        if (!(x & 1)) {
            PAGE2ON = 0;
            *(volatile u8 *)at = ch;
            PAGE1ON = 0;
            return;
        }
    } else {
        at += x;
    }
    *(volatile u8 *)at = ch;
}

static void at(u8 x, u8 y)
{
    cx = x;
    cy = y;
}

static void putch(char c)
{
    if (cy < 24)
        put_cell(cx, cy, (u8)((u8)c | 0x80));
    if (++cx >= cols) {
        cx = 0;
        cy++;
    }
}

static void print(const char *s)
{
    while (*s)
        putch(*s++);
}

static void hex4(u8 v)
{
    putch((char)(v < 10 ? '0' + v : 'A' + v - 10));
}

static void hex8(u8 v)
{
    hex4(v >> 4);
    hex4(v & 15);
}

static void dec(u32 v)
{
    static const u32 tens[9] = { 1000000000ul, 100000000ul, 10000000ul, 1000000ul, 100000ul,
                                 10000ul, 1000ul, 100ul, 10ul };
    u8 i, shown = 0;

    for (i = 0; i < 9; i++) {
        char d = '0';

        while (v >= tens[i]) {
            v -= tens[i];
            d++;
        }
        if (d != '0' || shown) {
            putch(d);
            shown = 1;
        }
    }
    putch((char)('0' + (u8)v));
}

static void clear_row(u8 y)
{
    u8 x;

    for (x = 0; x < cols; x++)
        put_cell(x, y, 0xA0);
    at(0, y);
}

static void status(const char *s)
{
    if (shim_mode)
        return;
    clear_row(22);
    print(s);
}

/* ---- keys and time ----------------------------------------------------------------------------- */
/* 1 once a 60 Hz frame */
static u8 tick(void)
{
    u8 v = RDVBL & 0x80;

    if (v == last_v)
        return 0;
    last_v = v;
    return v != 0;
}

/* ESC and M: the Monitor; B: Applesoft; R: 1 (ask again now); T, Return, Space: noted. Other
 * keys are left where they are (a program that called us may want them); inside a call from
 * another program none are read. */
static u8 poll_keys(void)
{
    u8 k;

    if (shim_mode)
        return 0;
    k = KBD;
    if (!(k & 0x80))
        return 0;
    k &= 0x7F;
    if (k == 0x1B || k == 'M' || k == 'm') {
        KBDSTRB = 0;
        fall_monitor();
    }
    if (k == 'B' || k == 'b') {
        KBDSTRB = 0;
        fall_basic();
    }
    if (k == 'T' || k == 't')
        want_test = 1;
    else if (k == 0x0D || k == ' ')
        want_now = 1;
    else if (k != 'R' && k != 'r')
        return 0;
    KBDSTRB = 0;
    return k == 'R' || k == 'r';
}

/* ---- the W5100 (a2pxe left it up) ---------------------------------------------------------------- */
#define MR      (w5[4])
#define AR0     (w5[5])
#define AR1     (w5[6])
#define DR      (w5[7])

static void w_addr(u16 a)
{
    AR0 = (u8)(a >> 8);
    AR1 = (u8)a;
}

static void w_wr(u16 a, u8 v)
{
    w_addr(a);
    DR = v;
}

static u8 w_rd(u16 a)
{
    w_addr(a);
    return DR;
}

static u16 w_rd16(u16 a)
{
    u8 hi, lo;

    w_addr(a);
    hi = DR;
    lo = DR;
    return (u16)(hi << 8 | lo);
}

static void w_wr16(u16 a, u16 v)
{
    w_addr(a);
    DR = (u8)(v >> 8);
    DR = (u8)v;
}

static u8 udp_send(const u8 *p, u8 n)
{
    u16 wr = w_rd16(S0_TX_WR);
    u16 f = SEND_FRAMES, k;
    u8 ir;

    for (k = 0; k < n; k++)
        w_wr((u16)(S0_TXBUF + ((wr + k) & BUFMASK)), p[k]);
    w_wr16(S0_TX_WR, (u16)(wr + n));
    w_wr(S0_IR, 0x1F);
    w_wr(S0_CR, CR_SEND);
    for (;;) {
        ir = w_rd(S0_IR);
        if (ir & (IR_SEND_OK | IR_TIMEOUT))
            break;
        if (tick() && !--f)
            return 0;
        poll_keys();
    }
    w_wr(S0_IR, 0x1F);
    return (ir & IR_SEND_OK) ? 1 : 0;
}

static u16 rx_rd;

static void rx_get(u8 *dst, u16 n, u8 wantcrc)
{
    while (n) {
        u16 off = rx_rd & BUFMASK;
        u16 k = (u16)(BUFMASK + 1 - off);

        if (k > n)
            k = n;
        n = (u16)(n - k);
        rx_rd = (u16)(rx_rd + k);
        w_addr((u16)(S0_RXBUF + off));
        if (dst && wantcrc) {
            rx_dst = (u16)dst;
            rx_cnt = k;
            rx_pull_crc();
            dst += k;
        } else if (dst) {
            while (k--)
                *dst++ = DR;
        } else {
            while (k--)
                (void)DR;
        }
    }
}

static u8 rtype;

#define RX_NONE     0
#define RX_DROP     1
#define RX_OK       2
#define RX_BADCRC   3

/* The next datagram off the socket: the answer when it is from the server, a whole packet of the
 * WANT type (or an error) with this SEQ and a body of PRE + LEN bytes exactly; the first PRE of
 * those go to prebuf, the rest to DST. Anything else is read and dropped. */
static u8 recv_one(u8 want, u16 seq, u8 *dst, u16 len, u8 pre)
{
    u8 uh[8], ph[8], tr[2];
    u16 rsr = w_rd16(S0_RX_RSR), base, dlen, plen, pseq;
    u8 type, st = RX_DROP;

    if (!rsr)
        return RX_NONE;
    base = rx_rd = w_rd16(S0_RX_RD);
    rx_get(uh, 8, 0);
    dlen = (u16)(uh[6] << 8 | uh[7]);
    if ((u16)(dlen + 8) > rsr || dlen < PX_HEADER + PX_TRAILER)
        goto bad;
    if (uh[0] != server[0] || uh[1] != server[1] || uh[2] != server[2] || uh[3] != server[3] ||
        uh[4] != server_port[0] || uh[5] != server_port[1])
        goto drop;
    rx_crc = 0xFFFF;
    rx_get(ph, 8, 1);
    plen = (u16)(ph[6] | ph[7] << 8);
    type = ph[2];
    pseq = (u16)(ph[4] | ph[5] << 8);
    if (ph[0] != 'A' || ph[1] != '2' || (u16)(PX_HEADER + plen + PX_TRAILER) != dlen || pseq != seq)
        goto drop;
    if (type == want) {
        if (plen != (u16)(pre + len))
            goto drop;
        if (pre)
            rx_get(prebuf, pre, 1);
        rx_get(dst, len, 1);
    } else if (type == PX_ERROR) {
        if (plen < 1 || plen > PX_ERRTEXT + 1)
            goto drop;
        rx_get(errtext, plen, 1);
        errtext[plen] = 0;
    } else {
        goto drop;
    }
    rx_get(tr, 2, 0);
    st = (tr[0] == (u8)rx_crc && tr[1] == (u8)(rx_crc >> 8)) ? RX_OK : RX_BADCRC;
    rtype = type;
drop:
    rx_rd = (u16)(base + 8 + dlen);
    goto done;
bad:
    rx_rd = (u16)(base + rsr);
done:
    w_wr16(S0_RX_RD, rx_rd);
    w_wr(S0_CR, CR_RECV);
    return st;
}

/* 0: the answer is in DST (and prebuf); 1 nothing came; 2 the server said no (srv_err) */
static u8 transact(u8 type, u16 seq, const u8 *body, u8 blen, u8 want, u8 *dst, u16 len, u8 pre,
                   u8 tries, const char *what)
{
    u8 t, n = (u8)px_build(crc16_hi, crc16_lo, txbuf, type, seq, body, blen);
    u16 f;
    u8 r;

    for (t = 0; t < tries; t++) {
        if (t) {
            retries++;
            if (!shim_mode) {
                at(0, 14);
                print("retries ");
                dec(retries);
                print(", bad packets ");
                dec(bad_rx);
                print("     ");
            }
        }
        if (!udp_send(txbuf, n)) {
            status("W5100 could not send (ARP?)");
            continue;
        }
        status(what);
        for (f = REPLY_FRAMES; f;) {
            r = recv_one(want, seq, dst, len, pre);
            if (r == RX_OK) {
                if (rtype == PX_ERROR) {
                    srv_err = errtext[0];
                    return 2;
                }
                return 0;
            }
            if (r == RX_NONE) {
                if (tick())
                    f--;
                if (poll_keys())
                    break;
            } else {
                bad_rx++;
            }
        }
    }
    return 1;
}

/* ---- the block device -------------------------------------------------------------------------------- */
static u32 le32(const u8 *p)
{
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/* how many blocks the server has: 0 and nblocks set, or an error */
static u8 nbd_info(void)
{
    u8 r, info[5];

    r = transact(PX_BLKINFO, ++seq16, 0, 0, PX_BLKINFOR, info, 5, 0, TRIES_INFO, "asking the server for the size");
    if (r)
        return r;
    nblocks = le32(info);
    return 0;
}

/* One block into DST: 0, or 1 (no answer), 2 (the server said no: srv_err) */
static u8 nbd_read(u32 block, u8 *dst)
{
    u8 body[5], r;

    body[0] = (u8)block;
    body[1] = (u8)(block >> 8);
    body[2] = (u8)(block >> 16);
    body[3] = (u8)(block >> 24);
    body[4] = 1;
    r = transact(PX_BLKGET, ++seq16, body, 5, PX_BLKDATA, dst, PX_BLK_LEN, 4, TRIES_BLK, "reading blocks");
    if (r)
        return r;
    if (le32(prebuf) != block) {
        srv_err = PXE_IO;           /* the right seq and the wrong block: not ours to guess */
        return 2;
    }
    return 0;
}

/* an error code a SmartPort or ProDOS caller understands, for a failed nbd_read */
static u8 blk_error(u8 r)
{
    if (r == 2 && srv_err == PXE_RANGE)
        return E_BADBLOCK;
    return E_IO;
}

static u8 blk_read_call(u32 block, u8 *buf)
{
    u8 old = shim_mode, r;

    shim_mode = 1;
    r = block >= nblocks ? E_BADBLOCK : 0;
    if (!r) {
        r = nbd_read(block, buf);
        if (r)
            r = blk_error(r);
    }
    shim_mode = old;
    return r;
}

/* SmartPort: the call is s_inline[0] = command, [1..2] = the parameter list. */
u8 sp_dispatch(void)
{
    volatile u8 *l = (volatile u8 *)(u16)(s_inline[1] | s_inline[2] << 8);
    u8 cmd = s_inline[0];
    u8 count = l[0], unit = l[1];
    u8 *buf = (u8 *)(u16)(l[2] | l[3] << 8);

    if (cmd > 2)
        return E_BADCMD;
    if (count != 3)
        return E_BADPCNT;
    if (unit != 1)
        return E_BADUNIT;
    if (cmd == 0) {                             /* STATUS: code 0, the device status */
        if (l[4] != 0)
            return E_BADCTL;
        buf[0] = 0xB4;                          /* block device, readable, online, write protected */
        buf[1] = (u8)nblocks;
        buf[2] = (u8)(nblocks >> 8);
        buf[3] = (u8)(nblocks >> 16);
        return 0;
    }
    if (cmd == 2)
        return E_NOWRITE;
    return blk_read_call((u32)l[4] | (u32)l[5] << 8 | (u32)l[6] << 16, buf);
}

/* ProDOS: p_cmd 0 status (blocks in p_xy), 1 read, 2 write; buffer p_buf, block p_blk */
u8 pd_dispatch(void)
{
    if (p_cmd == 0) {
        u32 n = nblocks > 65535ul ? 65535ul : nblocks;

        p_xy[0] = (u8)n;
        p_xy[1] = (u8)(n >> 8);
        return 0;
    }
    if (p_cmd == 2 || p_cmd == 3)
        return E_NOWRITE;
    if (p_cmd != 1)
        return E_BADCMD;
    return blk_read_call(p_blk, (u8 *)p_buf);
}

/* ---- booting an a2boot volume ------------------------------------------------------------------------- */
static void fail(const char *what)
{
    u16 f = FAIL_FRAMES;

    status(what);
    at(0, 9);
    print("Applesoft in a moment (M, B).");
    while (f) {
        if (tick())
            f--;
        poll_keys();
    }
    fall_basic();
}

static void srv_fail(const char *what)
{
    u8 i;

    status(what);
    if (srv_err) {
        at(0, 11);
        print("the server said: ");
        for (i = 1; errtext[i]; i++)
            putch((char)errtext[i]);
    }
    fail(what);
}

/* Stage 1's job, from the network: block 0 names the sectors of stage 2 (the three runs of
 * "S2@"), stage 2 goes to $0C00, and is entered as stage 1 enters it. */
static void boot_a2boot(void)
{
    volatile u8 *b0 = (volatile u8 *)0x0800;
    u8 *dst = (u8 *)0x0C00;
    u8 run, total = 0, i;
    u16 at_;
    u32 start;

    at(0, 8);
    print("Boot     reading block 0");
    if (nbd_read(0, (u8 *)0x0800))
        srv_fail("block 0 could not be read");
    for (at_ = 0; at_ + 15 < 512; at_++)
        if (b0[at_] == 'S' && b0[at_ + 1] == '2' && b0[at_ + 2] == '@')
            break;
    if (at_ + 15 >= 512)
        fail("block 0 is not an a2boot stage 1 (no S2@ table)");
    at_ += 3;
    for (run = 0; run < 3; run++)
        total = (u8)(total + b0[at_ + 4 * run + 3]);
    /* A2-2360: same bound as stage1.S MAXSECT (8.5 KiB at $0C00-$2DFF). */
    if (!total || total > 17)
        fail("stage 2 is not 1 to 17 sectors");
    clear_row(8);
    print("Boot     stage 2: ");
    dec(total);
    print(" sectors");
    for (run = 0; run < 3; run++) {
        start = (u32)b0[at_ + 4 * run] | (u32)b0[at_ + 4 * run + 1] << 8 | (u32)b0[at_ + 4 * run + 2] << 16;
        for (i = 0; i < b0[at_ + 4 * run + 3]; i++) {
            if (nbd_read(start + i, dst))
                srv_fail("a stage 2 sector could not be read");
            dst += 512;
        }
    }
    if (*(volatile u8 *)0x0C00 != 'A' || *(volatile u8 *)0x0C01 != '2' ||
        *(volatile u8 *)0x0C02 != 'S' || *(volatile u8 *)0x0C03 != '2')
        fail("what was read is not an a2boot stage 2");
    BI[BI_UNIT] = 1;
    BI[BI_SP_ENTRY] = (u8)NBD_SP_ENTRY;
    BI[BI_SP_ENTRY + 1] = (u8)(NBD_SP_ENTRY >> 8);
    BI[BI_BLK_ENTRY] = (u8)NBD_PD_ENTRY;
    BI[BI_BLK_ENTRY + 1] = (u8)(NBD_PD_ENTRY >> 8);
    BI[BI_FS_START] = BI[BI_FS_START + 1] = BI[BI_FS_START + 2] = 0;
    status("starting stage 2");
    go_vec = 0x0C04;
    go_x = boot_x;
    go_stage2();
}

/* ---- the self-test (key T) ------------------------------------------------------------------------------ */
static u8 test_failures;

static void result(u8 ok, const char *what)
{
    static u8 row = 10;

    if (row < 21) {
        at(0, row++);
        print(ok ? "ok   " : "FAIL ");
        print(what);
    }
    if (!ok)
        test_failures++;
}

static u8 same(const volatile u8 *a, const volatile u8 *b)
{
    u16 i;

    for (i = 0; i < 512; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static void selftest(void)
{
    u16 x = NBD_TEST_SEED, i, b;
    u8 ok = 1;
    volatile u8 *seq = (volatile u8 *)NBD_TEST_SEQ;

    at(0, 9);
    print("Self-test of the block reads");
    for (i = 0; i < NBD_TEST_NSEQ; i++)
        if (nbd_read(i, (u8 *)(NBD_TEST_SEQ + i * 512u)))
            ok = 0;
    result(ok, "16 blocks in a row from block 0");
    ok = 1;
    for (i = 0; i < NBD_TEST_NRND; i++) {
        x ^= (u16)(x << 7);
        x ^= (u16)(x >> 9);
        x ^= (u16)(x << 8);
        b = x;
        while (nblocks <= 0xFFFF && b >= (u16)nblocks)
            b = (u16)(b - (u16)nblocks);
        if (nbd_read(b, (u8 *)(NBD_TEST_RND + i * 512u)))
            ok = 0;
    }
    result(ok, "13 blocks at pseudo-random places");
    /* the SmartPort entry, the way a2boot's stage 2 calls it */
    t_cmd = 1;
    t_list[0] = 3;
    t_list[1] = 1;
    t_list[2] = (u8)NBD_TEST_ABI;
    t_list[3] = (u8)(NBD_TEST_ABI >> 8);
    t_list[4] = 5;
    t_list[5] = t_list[6] = 0;
    call_sp();
    result(t_err == 0 && t_c == 0 && same((volatile u8 *)NBD_TEST_ABI, seq + 5 * 512u),
           "SmartPort ReadBlock: block 5, carry clear");
    t_list[4] = 0;
    t_list[2] = (u8)NBD_TEST_ABI2;
    t_list[3] = (u8)(NBD_TEST_ABI2 >> 8);
    t_cmd = 0;
    t_list[4] = 0;
    call_sp();
    result(t_err == 0 && t_c == 0 && *(volatile u8 *)NBD_TEST_ABI2 == 0xB4 &&
           (u32)*(volatile u8 *)(NBD_TEST_ABI2 + 1) + ((u32)*(volatile u8 *)(NBD_TEST_ABI2 + 2) << 8) +
           ((u32)*(volatile u8 *)(NBD_TEST_ABI2 + 3) << 16) == nblocks, "SmartPort Status: the size");
    /* errors as firmware gives them */
    t_cmd = 1;
    t_list[4] = (u8)nblocks;
    t_list[5] = (u8)(nblocks >> 8);
    t_list[6] = (u8)(nblocks >> 16);
    call_sp();
    result(t_err == E_BADBLOCK && t_c == 1, "SmartPort: the block after the last is $2D, carry set");
    t_cmd = 2;
    call_sp();
    result(t_err == E_NOWRITE && t_c == 1, "SmartPort Write: $2B");
    t_cmd = 1;
    t_list[1] = 2;
    call_sp();
    result(t_err == E_BADUNIT && t_c == 1, "SmartPort unit 2: $11");
    t_list[1] = 1;
    t_cmd = 9;
    call_sp();
    result(t_err == E_BADCMD && t_c == 1, "SmartPort command 9: $01");
    /* the ProDOS entry */
    t_pd[0] = 1;
    t_pd[1] = 0x70;
    t_pd[2] = (u8)NBD_TEST_ABI2;
    t_pd[3] = (u8)(NBD_TEST_ABI2 >> 8);
    t_pd[4] = 11;
    t_pd[5] = 0;
    call_pd();
    result(t_err == 0 && t_c == 0 && nbd_read(11, (u8 *)NBD_TEST_ABI) == 0 &&
           same((volatile u8 *)NBD_TEST_ABI, (volatile u8 *)NBD_TEST_ABI2),
           "ProDOS read: block 11, carry clear");
    t_pd[0] = 0;
    call_pd();
    result(t_err == 0 && t_c == 0 && (nblocks > 65535ul ? (t_x == 255 && t_y == 255) :
           ((u16)(t_x | t_y << 8) == (u16)nblocks)), "ProDOS status: X, Y = the size");
    /* the server says no to a block that is not there, and the client keeps what it had */
    result(nbd_read(nblocks, (u8 *)NBD_TEST_ABI) == 2 && srv_err == PXE_RANGE, "block after the last: the server's range error");
    result(nbd_read(0xFFFFFFFFul, (u8 *)NBD_TEST_ABI) == 2 && srv_err == PXE_RANGE, "block 4294967295: the same");
    at(0, 22);
    clear_row(22);
    print(test_failures ? "A2NBD TEST FAIL" : "A2NBD TEST PASS");
    for (;;)
        poll_keys();
}

/* ---- main --------------------------------------------------------------------------------------------------- */
void main(void)
{
    u8 i, r;
    u16 f;

    crc_init();
    last_v = RDVBL & 0x80;
    cols = BI[BI_COLS] == 40 ? 40 : 80;
    enhanced = BI[BI_MACHINE] == BIM_IIE_ENH;
    for (i = 0; i < 24; i++)
        clear_row(i);
    at(0, 0);
    if (enhanced && cols == 80) {
        put_cell(0, 0, 0x40);
        put_cell(1, 0, 0x41);
        cx = 3;
    }
    print("A2NBD 1.0  block device over the network");
    at(0, 23);
    print("ESC/M Monitor   B Applesoft   T test   R ask again");
    if (INFO[PXI_MAGIC] != 'A' || INFO[PXI_MAGIC + 1] != '2' || INFO[PXI_MAGIC + 2] != 'P' ||
        INFO[PXI_MAGIC + 3] != 'X')
        fail("not started by a2pxe: no netboot block at $0380");
    w5 = (volatile u8 *)(0xC080u + ((u16)(INFO[PXI_W5100_SLOT] & 7) << 4));
    rx_dr = (u16)(w5 + 7);
    if (w_rd(S0_SR) != SR_UDP)
        fail("socket 0 is not an open UDP socket");
    for (i = 0; i < 4; i++)
        server[i] = w_rd((u16)(S0_DIPR + i));
    server_port[0] = w_rd(S0_DPORT);
    server_port[1] = w_rd(S0_DPORT + 1);
    at(0, 2);
    print("W5100    slot ");
    dec(INFO[PXI_W5100_SLOT]);
    print(", us ");
    for (i = 0; i < 4; i++) {
        if (i)
            putch('.');
        dec(INFO[PXI_IP + i]);
    }
    at(0, 3);
    print("Server   ");
    for (i = 0; i < 4; i++) {
        if (i)
            putch('.');
        dec(server[i]);
    }
    putch(':');
    dec((u16)(server_port[0] << 8 | server_port[1]));
    r = nbd_info();
    if (r)
        srv_fail(r == 2 ? "the server has no block device" : "the server did not answer");
    at(0, 4);
    print("Image    ");
    dec(nblocks);
    print(" blocks, ");
    dec(nblocks >> 1);
    print(" KiB");
    at(0, 6);
    print("Booting in a second: Return now, T to test");
    for (f = COUNTDOWN; f && !want_now && !want_test;) {
        if (tick())
            f--;
        poll_keys();
    }
    if (want_test)
        selftest();
    boot_a2boot();
    fail("nothing to boot");
}
