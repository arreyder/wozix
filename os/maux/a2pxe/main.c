/* main.c -- the A2PXE loader (A2-935): bring up the Uthernet II (a WIZnet W5100 behind four
 * registers in the slot's device-select page), ask a2pxed for a 65C02 payload over UDP,
 * check it, run it. Nothing from ProDOS, SmartPort or the ROM is used after stage 1: the
 * screen is the //e's soft switches, the keyboard is $C000, time is the 60 Hz frame
 * flag. Escape hatches: ESC or M for the Monitor, B for Applesoft, at any moment; a
 * server that never answers ends in Applesoft too.
 *
 * Protocol and memory map: a2pxe.h. Built for a plain 6502 (the machine is a //e, but the
 * code does not need more). */
#include "a2pxe.h"
#include "a2boot.h"

#define IO(a)       (*(volatile u8 *)(a))
#define KBD         IO(0xC000)
#define KBDSTRB     IO(0xC010)
#define RDVBL       IO(0xC019)
#define STORE80ON   IO(0xC001)
#define COL80ON     IO(0xC00D)
#define ALTCHARON   IO(0xC00F)
#define TEXTON      IO(0xC051)
#define PAGE1ON     IO(0xC054)
#define PAGE2ON     IO(0xC055)
#define STORE80OFF  IO(0xC000)
#define COL80OFF    IO(0xC00C)
#define ALTCHAROFF  IO(0xC00E)

#define BI          ((volatile u8 *)BI_ADDR)
#define NOINL       __attribute__((noinline))   /* code size: these are called from many places */

#define REPLY_FRAMES    30      /* 0.5 s to answer a request */
#define SEND_FRAMES     120     /* 2 s for the W5100 to send (it ARPs first) */
#define TRIES_HELLO     40      /* about 20 s of asking for the manifest */
#define TRIES_DATA      8
#define REFETCH         3       /* whole transfers, if the CRC-32 says the payload changed */
#define NO_W5100_FRAMES 300     /* 5 s to read why, then Applesoft */

/* ---- the W5100 (indirect bus mode) -------------------------------------- */
#define W5_MR       0x0000      /* + the direct registers, see w5 below */
#define W5_GAR      0x0001
#define W5_SUBR     0x0005
#define W5_SHAR     0x0009
#define W5_SIPR     0x000F
#define W5_RTR      0x0017
#define W5_RCR      0x0019
#define W5_RMSR     0x001A
#define W5_TMSR     0x001B
#define S0          0x0400
#define S0_MR       (S0 + 0x00)
#define S0_CR       (S0 + 0x01)
#define S0_IR       (S0 + 0x02)
#define S0_SR       (S0 + 0x03)
#define S0_PORT     (S0 + 0x04)
#define S0_DIPR     (S0 + 0x0C)
#define S0_DPORT    (S0 + 0x10)
#define S0_TX_FSR   (S0 + 0x20)
#define S0_TX_WR    (S0 + 0x24)
#define S0_RX_RSR   (S0 + 0x26)
#define S0_RX_RD    (S0 + 0x28)
#define S0_TXBUF    0x4000
#define S0_RXBUF    0x6000
#define BUFMASK     0x07FF      /* RMSR = TMSR = $55: 2 KiB a socket */

#define CR_OPEN     0x01
#define CR_CLOSE    0x10
#define CR_SEND     0x20
#define CR_RECV     0x40
#define IR_TIMEOUT  0x08
#define IR_SEND_OK  0x10
#define SR_UDP      0x22

extern u8 boot_x;               /* crt.S: the slot * 16 stage 1 gave us */
/* crt.S's loops and the zero page they work in */
extern u16 rx_dst, rx_cnt, rx_crc, rx_dr, c32_ptr, c32_cnt;
extern u32 c32;
void rx_pull_crc(void);
void crc32_run(void);
void crc_init(void);              /* both tables */
u16 px_entry;                   /* crt.S jumps through this */
void exec_payload(void) __attribute__((noreturn));
void fall_monitor(void) __attribute__((noreturn));
void fall_basic(void) __attribute__((noreturn));

/* the configuration scripts/a2pxe_image.py patches into the image: defined in crt.S so that
 * the compiler cannot know its values (a const it could see would be folded away) */
extern const px_cfg cfg;

static volatile u8 *w5;         /* $C080 + slot * 16: +4 MR, +5 AR0, +6 AR1, +7 DR */
u8 crc16_hi[256], crc16_lo[256];
u8 crc32_tab[4][256] __attribute__((section(".bss.crc32tbl")));    /* $0800: a2pxe.ld */
static u8 cols, cx, cy, enhanced;
static u16 retries, bad_rx;
static u8 errtext[PX_ERRTEXT + 1];

/* ---- the screen ----------------------------------------------------------- */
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
        if (!(x & 1)) {                 /* even columns are in aux: PAGE2 with 80STORE */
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

NOINL static void hex4(u8 v)
{
    putch((char)(v < 10 ? '0' + v : 'A' + v - 10));
}

NOINL static void hex8(u8 v)
{
    hex4(v >> 4);
    hex4(v & 15);
}

NOINL static void hex16(u16 v)
{
    hex8((u8)(v >> 8));
    hex8((u8)v);
}

static void dec(u16 v)
{
    static const u16 tens[4] = { 10000, 1000, 100, 10 };
    u8 i, shown = 0;

    for (i = 0; i < 4; i++) {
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

static void ip(const u8 *a)
{
    u8 i;

    for (i = 0; i < 4; i++) {
        if (i)
            putch('.');
        dec(a[i]);
    }
}

static void clear_row(u8 y)
{
    u8 x;

    for (x = 0; x < cols; x++)
        put_cell(x, y, 0xA0);
    at(0, y);
}

/* is there auxiliary text memory? PAGE2 with 80STORE puts $0400 in aux */
static u8 have_aux(void)
{
    u8 ok = 0;

    STORE80ON = 0;
    PAGE1ON = 0;
    *(volatile u8 *)0x0400 = 0x11;
    PAGE2ON = 0;
    *(volatile u8 *)0x0400 = 0x22;
    if (*(volatile u8 *)0x0400 == 0x22) {
        *(volatile u8 *)0x0400 = 0x33;
        PAGE1ON = 0;
        if (*(volatile u8 *)0x0400 == 0x11)
            ok = 1;
    }
    PAGE1ON = 0;
    return ok;
}

static void screen_init(void)
{
    u8 y;

    TEXTON = 0;
    PAGE1ON = 0;
    enhanced = IO(0xFBB3) == 0x06 && IO(0xFBC0) == 0xE0;
    if (have_aux()) {
        cols = 80;
        COL80ON = 0;
        if (enhanced)
            ALTCHARON = 0;              /* MouseText */
    } else {
        cols = 40;
        COL80OFF = 0;
        STORE80OFF = 0;
    }
    for (y = 0; y < 24; y++)
        clear_row(y);                   /* visible cells only: the holes are the cards' */
}

/* ---- keys and time ------------------------------------------------------------ */
static u8 key(void)
{
    u8 k = KBD;

    if (!(k & 0x80))
        return 0;
    KBDSTRB = 0;
    return (u8)(k & 0x7F);
}

static u8 last_v;

/* 1 once a 60 Hz frame (bounded below: no VBL means no time, but no hang either) */
static u8 tick(void)
{
    u8 v = RDVBL & 0x80;

    if (v == last_v)
        return 0;
    last_v = v;
    return v != 0;
}

/* ESC and M: the Monitor; B: Applesoft; R: 1, ask again now */
static u8 poll_keys(void)
{
    u8 k = key();

    if (k == 0x1B || k == 'M' || k == 'm')
        fall_monitor();
    if (k == 'B' || k == 'b')
        fall_basic();
    return k == 'R' || k == 'r';
}

static void status(const char *s)
{
    clear_row(22);
    print(s);
}

static void banner(void)
{
    u8 x;

    at(0, 0);
    if (enhanced && cols == 80) {
        put_cell(0, 0, 0x40);           /* MouseText: the open and the solid apple */
        put_cell(1, 0, 0x41);
        cx = 3;
    }
    print("A2PXE 1.0  network boot");
    at(0, 1);
    for (x = 0; x < cols; x++)
        put_cell(x, 1, (u8)('-' | 0x80));
    at(0, 23);
    print("ESC/M Monitor   B Applesoft   R ask again");
}

/* ---- the W5100 ----------------------------------------------------------------- */
#define MR      (w5[4])
#define AR0     (w5[5])
#define AR1     (w5[6])
#define DR      (w5[7])

NOINL static void w_addr(u16 a)
{
    AR0 = (u8)(a >> 8);
    AR1 = (u8)a;
}

NOINL static void w_wr(u16 a, u8 v)
{
    w_addr(a);
    DR = v;
}

NOINL static u8 w_rd(u16 a)
{
    w_addr(a);
    return DR;
}

NOINL static u16 w_rd16(u16 a)
{
    u8 hi, lo;

    w_addr(a);
    hi = DR;
    lo = DR;
    return (u16)(hi << 8 | lo);
}

NOINL static void w_wr16(u16 a, u16 v)
{
    w_addr(a);
    DR = (u8)(v >> 8);
    DR = (u8)v;
}

NOINL static void w_wrn(u16 a, const u8 *p, u8 n)
{
    w_addr(a);
    while (n--)
        DR = *p++;
}

/* 0: up and the socket open; else why not */
#define W5_OK       0
#define W5_NOCHIP   1
#define W5_NETREG   2
#define W5_NOSOCK   3

static u8 w5_init(void)
{
    u16 n;
    u8 i;

    w5 = (volatile u8 *)(0xC080u + ((u16)(cfg.w5100_slot & 7) << 4));
    rx_dr = (u16)(w5 + 7);
    MR = 0x80;                          /* software reset */
    for (n = 5000; n && (MR & 0x80); n--)
        ;
    if (!n)
        return W5_NOCHIP;               /* RST never clears: no W5100 */
    MR = 0x03;                          /* indirect bus, address auto-increment */
    if (w_rd16(W5_RTR) != 0x07D0 || w_rd(W5_RCR) != 0x08)
        return W5_NOCHIP;               /* what a reset W5100 reads */
    w_wrn(W5_GAR, cfg.gw, 4);
    w_wrn(W5_SUBR, cfg.mask, 4);
    w_wrn(W5_SHAR, cfg.mac, 6);
    w_wrn(W5_SIPR, cfg.ip, 4);
    w_wr(W5_RMSR, 0x55);
    w_wr(W5_TMSR, 0x55);
    w_addr(W5_SIPR);
    for (i = 0; i < 4; i++)
        if (DR != cfg.ip[i])
            return W5_NETREG;
    w_wr(S0_MR, 0x02);                  /* UDP */
    w_wr16(S0_PORT, (u16)(cfg.local_port[0] | cfg.local_port[1] << 8));
    w_wrn(S0_DIPR, cfg.server, 4);
    w_wr16(S0_DPORT, (u16)(cfg.server_port[0] | cfg.server_port[1] << 8));
    w_wr(S0_CR, CR_OPEN);
    for (n = 5000; n && w_rd(S0_CR); n--)
        ;
    if (w_rd(S0_SR) != SR_UDP)
        return W5_NOSOCK;
    return W5_OK;
}

/* Send N bytes of P to the server: 1 sent, 0 not (the W5100 gave up on ARP, or never finished) */
static u8 udp_send(const u8 *p, u8 n)
{
    u16 wr = w_rd16(S0_TX_WR);
    u16 f = SEND_FRAMES, k;
    u8 ir;

    for (k = 0; k < n; k++) {
        w_wr((u16)(S0_TXBUF + ((wr + k) & BUFMASK)), p[k]);
    }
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

/* ---- receiving one datagram --------------------------------------------------- */
static u16 rx_rd;

/* N bytes of the receive ring into DST (none: discarded), through the CRC-16 in rx_crc when
 * WANTCRC */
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

#define RX_NONE     0           /* nothing waiting */
#define RX_DROP     1           /* a datagram that is not what we are waiting for: gone */
#define RX_OK       2           /* the wanted packet: rtype, rlen, the body in DST */
#define RX_BADCRC   3

/* Take the next datagram off the socket. It is the answer when it came from the server, is a
 * whole packet of the WANT type (or an error) with this SEQ and a body of EXACTLY LEN bytes
 * (errors: up to PX_ERRTEXT + 1); only then is the body read into DST. */
static u8 recv_one(u8 want, u16 seq, u8 *dst, u16 len)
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
        goto bad;                       /* cannot be one: drop all there is */
    if (uh[0] != cfg.server[0] || uh[1] != cfg.server[1] || uh[2] != cfg.server[2] ||
        uh[3] != cfg.server[3] || uh[4] != cfg.server_port[1] || uh[5] != cfg.server_port[0])
        goto drop;
    rx_crc = 0xFFFF;
    rx_get(ph, 8, 1);
    plen = (u16)(ph[6] | ph[7] << 8);
    type = ph[2];
    pseq = (u16)(ph[4] | ph[5] << 8);
    if (ph[0] != 'A' || ph[1] != '2' || (u16)(PX_HEADER + plen + PX_TRAILER) != dlen || pseq != seq)
        goto drop;
    if (type == want) {
        if (plen != len)
            goto drop;
        rx_get(dst, plen, 1);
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

/* ---- the conversation ----------------------------------------------------------- */
static u8 txbuf[PX_HEADER + 2 + PX_NAME_MAX + PX_TRAILER + 8];

/* 0: the answer is in DST (body LEN bytes). Else: 1 nothing came, 2 the server said no
 * (g_errcode, errtext), 3 the packet said something else */
static u8 transact(u8 type, u16 seq, const u8 *body, u8 blen, u8 want, u8 *dst, u16 len,
                   u8 tries, const char *what)
{
    u8 t, n = (u8)px_build(crc16_hi, crc16_lo, txbuf, type, seq, body, blen);
    u16 f;
    u8 r;

    for (t = 0; t < tries; t++) {
        if (t) {
            retries++;
            at(0, 14);
            print("retries ");
            dec(retries);
            print(", bad packets ");
            dec(bad_rx);
            print("     ");
        }
        if (!udp_send(txbuf, n)) {
            status("W5100 could not send (ARP?)");
            continue;
        }
        status(what);
        for (f = REPLY_FRAMES; f;) {
            r = recv_one(want, seq, dst, len);
            if (r == RX_OK) {
                if (rtype == PX_ERROR) {
                    return 2;
                }
                return 0;
            }
            if (r == RX_NONE) {
                if (tick())
                    f--;
                if (poll_keys())
                    break;              /* R: ask again now */
            } else {
                bad_rx++;
            }
        }
    }
    return 1;
}

static u8 bar_w, bar_fill;
static u16 bar_acc;

/* the bar: each finished chunk adds BAR_W; every TOTAL of those fills a cell */
static void bar_step(u16 total)
{
    bar_acc = (u16)(bar_acc + bar_w);
    while (bar_acc >= total && bar_fill < bar_w) {
        bar_acc = (u16)(bar_acc - total);
        bar_fill++;
    }
}

static void show_progress(u16 done, u16 total)
{
    u8 i;

    at(0, 12);
    print("Transfer ");
    putch('[');
    for (i = 0; i < bar_w; i++)
        putch(i < bar_fill ? '#' : '.');
    print("] ");
    dec(done);
    putch('/');
    dec(total);
    print(" chunks ");
}

static u32 le32(const u8 *p)
{
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

static void put32(volatile u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static u32 man_len, man_crc;
static u16 man_chunk, man_load, man_entry;
static u32 pay_crc;

/* the payload CRC-32 of what is in memory, with a progress mark */
static u32 crc32_mem(u16 at_, u16 n)
{
    status("checking CRC-32");
    c32 = 0xFFFFFFFFul;
    while (n) {
        u16 k = n > 1024 ? 1024 : n;

        c32_ptr = at_;
        c32_cnt = k;
        crc32_run();
        at_ = (u16)(at_ + k);
        n = (u16)(n - k);
        poll_keys();
    }
    return ~c32;
}

/* 0 = the payload is in memory and checked */
static u8 fetch(void)
{
    u8 hello[2 + PX_NAME_MAX], man[PX_MANIFEST_LEN], nl = 0, r;
    u16 total, i, left, chunk_len;
    u8 *dst;

    while (cfg.name[nl] && nl < PX_NAME_MAX) {
        hello[2 + nl] = cfg.name[nl];
        nl++;
    }
    hello[0] = PX_VERSION;
    hello[1] = nl;
    at(0, 7);
    print("Manifest ");
    r = transact(PX_HELLO, 0, hello, (u8)(2 + nl), PX_MANIFEST, man, PX_MANIFEST_LEN, TRIES_HELLO,
                 "asking the server");
    if (r == 2) {
        status("server: ");
        print((const char *)errtext + 1);
        return 2;
    }
    if (r)
        return 1;
    man_chunk = (u16)(man[2] | man[3] << 8);
    man_len = le32(man + 4);
    man_load = (u16)(man[8] | man[9] << 8);
    man_entry = (u16)(man[10] | man[11] << 8);
    man_crc = le32(man + 12);
    clear_row(7);
    print("Payload  ");
    dec((u16)man_len);
    print(" bytes at $");
    hex16(man_load);
    print(", entry $");
    hex16(man_entry);
    print(", CRC-32 ");
    hex16((u16)(man_crc >> 16));
    hex16((u16)man_crc);
    if (man[0] != PX_VERSION || man_chunk < 1 || man_chunk > PX_CHUNK_MAX || man_len == 0 ||
        man_len > (u32)(PX_LOAD_MAX - PX_LOAD_MIN) || man_load < PX_LOAD_MIN ||
        (u32)man_load + man_len > PX_LOAD_MAX || man_entry < man_load ||
        (u32)man_entry >= (u32)man_load + man_len) {
        status("manifest refused: size, load or entry");
        return 3;
    }
    bar_w = (u8)(cols == 80 ? 50 : 24);
    bar_fill = 0;
    bar_acc = 0;
    total = 0;
    for (left = (u16)man_len; left; total++)
        left = left > man_chunk ? (u16)(left - man_chunk) : 0;
    left = (u16)man_len;
    dst = (u8 *)man_load;
    for (i = 0; i < total; i++) {
        chunk_len = left > man_chunk ? man_chunk : left;
        show_progress(i, total);
        r = transact(PX_GET, i, 0, 0, PX_DATA, dst, chunk_len, TRIES_DATA, "fetching");
        if (r == 2) {
            status("server: ");
            print((const char *)errtext + 1);
            return 2;
        }
        if (r)
            return 1;
        dst += chunk_len;
        left = (u16)(left - chunk_len);
        bar_step(total);
    }
    show_progress(total, total);
    pay_crc = crc32_mem(man_load, (u16)man_len);
    if (pay_crc != man_crc) {
        status("payload CRC-32 mismatch");
        return 4;
    }
    return 0;
}

static void say_done(u8 status_byte)
{
    u8 body[5], n;

    body[0] = status_byte;
    put32(body + 1, pay_crc);
    n = (u8)px_build(crc16_hi, crc16_lo, txbuf, PX_DONE, 0, body, 5);
    udp_send(txbuf, n);
}

static void put_info(void)
{
    volatile u8 *b = BI, *p = (volatile u8 *)PX_INFO;
    u8 i;

    b[BI_MAGIC] = 'A'; b[BI_MAGIC + 1] = '2'; b[BI_MAGIC + 2] = 'B'; b[BI_MAGIC + 3] = 'I';
    b[BI_VERSION] = 1;
    b[BI_LENGTH] = BI_SIZE;
    b[BI_MACHINE] = enhanced ? BIM_IIE_ENH : BIM_UNKNOWN;
    b[BI_HW] = (u8)(cols == 80 ? BIH_80COL | BIH_AUX : 0);
    b[BI_COLS] = cols;
    p[PXI_MAGIC] = 'A'; p[PXI_MAGIC + 1] = '2'; p[PXI_MAGIC + 2] = 'P'; p[PXI_MAGIC + 3] = 'X';
    for (i = 0; i < PXI_CFG_LEN; i++)
        p[PXI_W5100_SLOT + i] = (&cfg.w5100_slot)[i];
    put32(p + PXI_LENGTH, man_len);
    put32(p + PXI_CRC32, man_crc);
    p[PXI_LOAD] = (u8)man_load;
    p[PXI_LOAD + 1] = (u8)(man_load >> 8);
    p[PXI_ENTRY] = (u8)man_entry;
    p[PXI_ENTRY + 1] = (u8)(man_entry >> 8);
}

/* wait N frames for a key: the Monitor and Applesoft keys act, others end the wait early */
static void linger(u16 frames)
{
    while (frames) {
        if (tick())
            frames--;
        if (poll_keys())
            return;
    }
}

void main(void)
{
    u8 r, tries;

    crc_init();
    last_v = RDVBL & 0x80;
    screen_init();
    banner();
    at(0, 3);
    print("Boot     slot ");
    dec((u16)(boot_x >> 4));
    print(" SmartPort unit ");
    dec(BI[BI_UNIT]);
    at(0, 4);
    print("W5100    slot ");
    dec(cfg.w5100_slot);
    print(" Uthernet II ");
    r = w5_init();
    if (r) {
        static const char *why[4] = {
            "", "no W5100 there", "network registers do not read back",
            "UDP socket would not open"
        };

        print("-- ");
        status(why[r]);
        at(0, 9);
        print("No network. Applesoft in a moment (M, B).");
        linger(NO_W5100_FRAMES);
        fall_basic();
    }
    print("RTR=");
    hex16(w_rd16(W5_RTR));
    print(" RCR=");
    hex8(w_rd(W5_RCR));
    print(" MAC ");
    {
        u8 i;

        for (i = 0; i < 6; i++) {
            if (i)
                putch(':');
            hex8(cfg.mac[i]);
        }
    }
    at(0, 5);
    print("Network  ");
    ip(cfg.ip);
    print(" mask ");
    ip(cfg.mask);
    print(" gw ");
    ip(cfg.gw);
    at(0, 6);
    print("Server   ");
    ip(cfg.server);
    putch(':');
    dec((u16)(cfg.server_port[0] | cfg.server_port[1] << 8));

    for (tries = 0; tries < REFETCH; tries++) {
        r = fetch();
        if (r == 0)
            break;
        if (r == 4)
            continue;                   /* it changed under us: all over again */
        break;
    }
    if (r) {
        at(0, 9);
        print("Nothing to run. Applesoft in a moment (M, B).");
        linger(NO_W5100_FRAMES);
        fall_basic();
    }
    put_info();
    say_done(0);
    status("running the payload");
    px_entry = man_entry;
    exec_payload();
}
