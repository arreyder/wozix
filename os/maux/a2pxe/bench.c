/* bench.c -- a2bench (A2-944): the //e as a bench instrument with no keyboard. The protocol and
 * what each command does are in a2bench.h; tools/a2benchctl.py is the host side.
 *
 * It listens on two transports at once and answers on the one a command came by: the W5100's
 * socket 0 (a2pxe left it an open UDP socket; replies go to whoever sent the command) and the SSC in
 * slot 2 (a 6551, polled, 9600 8N1, and with the text console a2bench.h describes). Keys: ESC or M
 * the Monitor, B Applesoft; a reset comes back here ($03F2). A request repeated with the seq and
 * type of the last is answered from the cache. */
#include "a2pxe.h"
#include "a2boot.h"
#include "a2bench.h"

#define IO(a)       (*(volatile u8 *)(a))
#define KBD         IO(0xC000)
#define KBDSTRB     IO(0xC010)
#define RDVBL       IO(0xC019)
#define STORE80ON   IO(0xC001)
#define COL80ON     IO(0xC00D)
#define ALTCHARON   IO(0xC00F)
#define PAGE1ON     IO(0xC054)
#define PAGE2ON     IO(0xC055)
#define RAMRDON     IO(0xC003)
#define RAMRDOFF    IO(0xC002)
#define RAMWRTON    IO(0xC005)
#define RAMWRTOFF   IO(0xC004)
#define BI          ((volatile u8 *)BI_ADDR)
#define INFO        ((volatile u8 *)PX_INFO)

#define SSC_SLOT    2
#define SPSLOT      5                   /* the SmartPort card whose units boot: see a2flash */
#define SSC_DATA    IO(0xC0A8)
#define SSC_STATUS  IO(0xC0A9)
#define SSC_COMMAND IO(0xC0AA)
#define SSC_CONTROL IO(0xC0AB)
#define SSC_RDRF    0x08
#define SSC_TDRE    0x10

#define S0_MR       0x0400
#define S0_CR       0x0401
#define S0_IR       0x0402
#define S0_SR       0x0403
#define S0_PORT     0x0404
#define S0_DIPR     0x040C
#define S0_DPORT    0x0410
#define S0_TX_WR    0x0424
#define S0_RX_RSR   0x0426
#define S0_RX_RD    0x0428
#define S0_TXBUF    0x4000
#define S0_RXBUF    0x6000
#define BUFMASK     0x07FF
#define CR_OPEN     0x01
#define CR_SEND     0x20
#define CR_RECV     0x40
#define IR_TIMEOUT  0x08
#define IR_SEND_OK  0x10
#define SR_UDP      0x22

#define TR_UDP      0
#define TR_SSC      1
#define FRAME_MAX   (PX_HEADER + BN_BODY_MAX + PX_TRAILER)
#define SSC_GAP     30                  /* frames of silence that end a half frame */
#define SSC_QUIET   64                  /* empty polls in a row, some three byte times, that end a run */
#define SEND_FRAMES 120
#define RESIDENT_END 0xBEFF

#define CAP_UDP     1
#define CAP_SSC     2
#define CAP_ENH     4
#define CAP_AUX     8
#define CAP_80      16
#define CAP_COGS    32          /* A2-2368: an A2CoGS (W5500) card probed in slot 6 */

extern u8 boot_x;
extern u16 rx_dst, rx_cnt, rx_crc, rx_dr;
extern u8 run_in[3], run_out[4], out_buf[BN_OUT_MAX], run_active, csw_save[2];
extern u16 run_addr, out_len, out_lost, go_vec;
extern u8 go_n;
extern u8 p1_image[], p1_image_end[];
extern const u8 p1_write_off[];         /* the offset is its address */
void rx_pull_crc(void);
void crc_init(void);
void run_guarded(void);
void go_slot(void) __attribute__((noreturn));
void go_payload(void) __attribute__((noreturn));
void fall_monitor(void) __attribute__((noreturn));
void fall_basic(void) __attribute__((noreturn));
void bench_reset(void);
void go_boot(void) __attribute__((noreturn));
void sp_call(void);                     /* bench_crt.S: sp_cmd + sp_list -> sp_err */
u8 sp_cmd, sp_err, sp_list[7];
static void do_post(void);              /* the console's reboot answers before it goes */

static const char no_sp_text[] = "no SmartPort in slot 5";

u8 crc16_hi[256], crc16_lo[256];

static volatile u8 *w5;
static u8 caps, cols, cx, cy, enhanced, ssc_up, udp_up;
static u8 cfg[PXI_CFG_LEN];             /* a2pxe's netboot block, kept: the network after a W5100 reset */
static u8 srv_ip[4], srv_port[2], my_port[2];
static u8 rxbuf[FRAME_MAX], sbuf[FRAME_MAX], txbuf[2][FRAME_MAX], rbody[BN_BODY_MAX];
u8 scratch[256];                        /* also sp_call's parking space: see bench_crt.S */
static u16 txlen[2], last_seq[2], last_crc[2], sfill;
static u8 last_type[2], have_last[2], last_ip[4], last_port[2], sgap;
static u16 n_bad, n_repeat, last_run_addr;
static u32 n_cmds, frames;
static u8 last_via, last_cmd, last_a, last_ok;
static u8 post, post_n;                 /* what to do after the answer has gone: chain */
static u16 post_arg;
static u8 last_v;

/* ---- the screen: a2pxe's, 80 columns by the soft switches ------------------------------------------- */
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
            PAGE2ON = 0;                /* display page 2 (even columns) */
            RAMWRTON = 0;               /* CPU writes Aux for even columns (A2-2018) */
            *(volatile u8 *)at = ch;
            RAMWRTOFF = 0;
            PAGE1ON = 0;
            return;
        }
        PAGE1ON = 0;                    /* select Main explicitly (A2-2018) */
        RAMWRTOFF = 0;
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

static void hex16(u16 v)
{
    hex8((u8)(v >> 8));
    hex8((u8)v);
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

static u8 have_aux(void)
{
    u8 ok = 0;

    /* Probe CPU Aux access (A2-2018): set the PAGE display latch and
     * RAMWRT together, so the probe works whether the machine ties
     * CPU text-page access to PAGE2 (80STORE on) or to RAMWRT.
     * Write-only: RAMRD stays off, so instruction fetch from the
     * resident $8000+ part is never redirected to Aux (the trap
     * bench_crt.S works around with its stack-page trampoline).
     * No Aux RAM (aliasing): the Aux store lands on Main and clobbers
     * its byte; with Aux RAM, Main keeps its byte. */
    STORE80ON = 0;
    RAMRDOFF = 0;
    RAMWRTOFF = 0;
    PAGE1ON = 0;
    *(volatile u8 *)0x0400 = 0x11;          /* Main $0400 */
    PAGE2ON = 0;
    RAMWRTON = 0;
    *(volatile u8 *)0x0400 = 0x22;          /* Aux $0400 (or alias) */
    RAMWRTOFF = 0;
    PAGE1ON = 0;
    if (*(volatile u8 *)0x0400 == 0x11)     /* Main untouched: Aux is separate */
        ok = 1;
    return ok;
}

/* A2BENCH 1.2 (A2-2015 section 2, A2-2018): clear BOTH text pages
 * linearly, RamWorks bank 0, before any row drawing. PAGE1/PAGE2
 * ($C054/$C055) select the display page; CPU writes to Aux need
 * RAMWRT ($C005). Write-only clear, so RAMRD stays off and
 * instruction fetch from >= $0200 is never redirected to Aux. */
static void fill_text_page(void)
{
    volatile u8 *p = (volatile u8 *)0x0400;

    do
        *p++ = 0xA0;
    while (p < (volatile u8 *)0x0800);
}

static void clear_both_pages(void)
{
    IO(0xC073) = 0;             /* RamWorks bank 0 */
    IO(0xC001) = 0;             /* 80STORE on */
    PAGE2ON = 0;                /* PAGE2 display: Aux $0400-$07FF */
    RAMWRTON = 0;               /* CPU writes Aux */
    fill_text_page();
    RAMWRTOFF = 0;              /* CPU writes Main */
    PAGE1ON = 0;                /* PAGE1 display: Main $0400-$07FF */
    fill_text_page();
}

static void screen_setup(void)
{
    u8 y;

    IO(0xC051) = 0;                     /* text */
    PAGE1ON = 0;
    if (caps & CAP_AUX) {
        cols = 80;
        IO(0xC001) = 0;
        COL80ON = 0;
        if (enhanced)
            ALTCHARON = 0;
        clear_both_pages();             /* A2BENCH 1.2: bank 0, both pages $A0 */
    } else {
        cols = 40;
        IO(0xC00C) = 0;
        IO(0xC000) = 0;
    }
    for (y = 0; y < 24; y++)
        clear_row(y);
}

/* ---- time and keys ------------------------------------------------------------------------------------ */
static u8 tick(void)
{
    u8 v = RDVBL & 0x80;

    if (v == last_v)
        return 0;
    last_v = v;
    if (!v)
        return 0;
    frames++;
    return 1;
}

static void poll_keys(void)
{
    u8 k = KBD;

    if (!(k & 0x80))
        return;
    k &= 0x7F;
    if (k == 0x1B || k == 'M' || k == 'm') {
        KBDSTRB = 0;
        fall_monitor();
    }
    if (k == 'B' || k == 'b') {
        KBDSTRB = 0;
        fall_basic();
    }
    KBDSTRB = 0;
}

/* ---- the W5100 -------------------------------------------------------------------------------------------- */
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

static void w_wrn(u16 a, const u8 *p, u8 n)
{
    w_addr(a);
    while (n--)
        DR = *p++;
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

/* Is socket 0 an open UDP socket with our address? If not (the card was reset: the Uthernet II's
 * W5100 may be), set it up again from what a2pxe left in the netboot block. */
static u8 w5_ensure(void)
{
    u16 n;
    u8 i;

    if (w_rd(S0_SR) == SR_UDP && w_rd(0x000F) == cfg[PXI_IP - PXI_W5100_SLOT])
        return 1;
    MR = 0x80;
    for (n = 5000; n && (MR & 0x80); n--)
        ;
    if (!n)
        return 0;
    MR = 0x03;
    if (w_rd16(0x0017) != 0x07D0 || w_rd(0x0019) != 0x08)
        return 0;
    w_wrn(0x0001, cfg + (PXI_GW - PXI_W5100_SLOT), 4);
    w_wrn(0x0005, cfg + (PXI_MASK - PXI_W5100_SLOT), 4);
    w_wrn(0x0009, cfg + (PXI_MAC - PXI_W5100_SLOT), 6);
    w_wrn(0x000F, cfg + (PXI_IP - PXI_W5100_SLOT), 4);
    w_wr(0x001A, 0x55);
    w_wr(0x001B, 0x55);
    w_wr(S0_MR, 0x02);
    w_wrn(S0_PORT, my_port, 2);
    w_wrn(S0_DIPR, srv_ip, 4);
    w_wrn(S0_DPORT, srv_port, 2);
    w_wr(S0_CR, CR_OPEN);
    for (n = 5000; n && w_rd(S0_CR); n--)
        ;
    for (i = 0; i < 2; i++)
        if (w_rd(S0_SR) == SR_UDP)
            return 1;
    return 0;
}

/* Send P (N bytes) to IP:PORT (PORT as the two bytes the W5100 holds). */
static void udp_reply(const u8 *to_ip, const u8 *to_port, const u8 *p, u16 n)
{
    u16 wr, off, k, f = SEND_FRAMES;
    u8 ir;

    w_wrn(S0_DIPR, to_ip, 4);
    w_wrn(S0_DPORT, to_port, 2);
    wr = w_rd16(S0_TX_WR);
    off = wr & BUFMASK;
    k = (u16)(BUFMASK + 1 - off);
    if (k > n)
        k = n;
    w_addr((u16)(S0_TXBUF + off));
    for (wr = 0; wr < k; wr++)
        DR = p[wr];
    if (k < n) {
        w_addr(S0_TXBUF);
        for (wr = k; wr < n; wr++)
            DR = p[wr];
    }
    wr = w_rd16(S0_TX_WR);
    w_wr16(S0_TX_WR, (u16)(wr + n));
    w_wr(S0_IR, 0x1F);
    w_wr(S0_CR, CR_SEND);
    for (;;) {
        ir = w_rd(S0_IR);
        if (ir & (IR_SEND_OK | IR_TIMEOUT))
            break;
        if (tick() && !--f)
            break;
    }
    w_wr(S0_IR, 0x1F);
}

/* ---- the SSC -------------------------------------------------------------------------------------------------- */
static u8 ssc_present(void)
{
    volatile u8 *rom = (volatile u8 *)(0xC000u + ((u16)SSC_SLOT << 8));

    return rom[5] == 0x38 && rom[7] == 0x18 && rom[0x0B] == 0x01 && rom[0x0C] == 0x31;
}

/* A2-1301: the console is at 9600 8N1, the stock bench rate, and the command register leaves
 * every interrupt off. The old $0B (DTR on, RTS high, receiver interrupt ON) armed the 6551's
 * receiver: with the card's SW2-6 forwarding the line, an unserviced IRQ is a wedge waiting for
 * the first program that turns interrupts on. $01 is DTR on, RTS low, RX and TX interrupts off. */
static void ssc_init(void)
{
    SSC_STATUS = 0;                     /* programmed reset */
    SSC_COMMAND = 0x01;
    SSC_CONTROL = 0x1E;                 /* 9600 baud, 8 bits, no parity, 1 stop */
    (void)SSC_DATA;                     /* whatever the reset left in the receiver */
}

static void ssc_send(const u8 *p, u16 n)
{
    u16 w;

    while (n--) {
        for (w = 60000u; w && !(SSC_STATUS & SSC_TDRE); w--)
            ;
        SSC_DATA = *p++;
    }
}

/* ---- the SmartPort in slot 5: a boot block, and the units a status finds ------------------------- */
static u8 sp_boot_unit(u8 unit)
{
    sp_list[0] = 3;
    sp_list[1] = unit;
    sp_list[2] = 0x00;
    sp_list[3] = 0x08;                  /* the boot block goes to $0800 */
    sp_list[4] = sp_list[5] = sp_list[6] = 0;   /* block 0 */
    sp_cmd = 1;                         /* READ_BLOCK */
    sp_call();
    return sp_err;
}

/* ---- the serial console: a run of text that is no frame, one command a line ------------------------ */
#define CN_MAX      16
static u8 cline[CN_MAX + 1];
static u8 cn;

static void soutc(u8 c)
{
    ssc_send(&c, 1);
}

static void souts(const char *s)
{
    while (*s)
        soutc((u8)*s++);
}

static u8 lower(u8 c)
{
    return (u8)(c >= 'A' && c <= 'Z' ? c + 32 : c);
}

/* the commands, by their first and last letter and their length: no table of strings to haul */
static u8 con_cmd(void)
{
    u8 n = cn, a = lower(cline[0]), z = lower(cline[n - 1]);
    if (a == 'h' && z == 'p' && n == 4)
        return 1;                       /* help */
    if (a == 's' && z == 's' && n == 6)
        return 2;                       /* status (info is the same line) */
    if (a == 'i' && z == 'o' && n == 4)
        return 2;
    if (a == 'r' && z == 't' && n == 6)
        return 3;                       /* reboot */
    if (a == 'b' && (n == 4 || (z >= '0' && z <= '9')))
        return 4;                       /* boot N */
    return 0;
}

/* one line, no counters: the screen and INFO carry those (the resident window is tight) */
static void con_status(void)
{
    souts("st u");
    soutc(udp_up ? '1' : '0');
    souts(" s");
    soutc(ssc_up ? '1' : '0');
    souts(" b");
    soutc((u8)('0' + (u8)(boot_x >> 4)));
    souts("\r\n");
}

static void con_exec(void)
{
    u8 c = con_cmd();
    u16 v = 0;
    u8 i, ok = 1, e;

    if (c == 1) {
        souts("help status info boot N reboot\r\n");
    } else if (c == 2) {
        con_status();
    } else if (c == 3) {
        souts("reboot\r\n");
        post = 1;
        post_n = (u8)(boot_x >> 4);
        do_post();
    } else if (c == 4) {
        for (i = 4; i < cn; i++) {
            if (cline[i] == ' ')
                continue;
            if (cline[i] < '0' || cline[i] > '9') {
                ok = 0;
                break;
            }
            v = (u16)(v * 10 + (cline[i] - '0'));
            if (v > 300) {
                ok = 0;
                break;
            }
        }
        if (!ok || v < 1 || v > 8) {
            souts("err: unit 1-8\r\n");
        } else if ((e = sp_boot_unit((u8)v)) != 0) {
            souts("err: ");
            souts(e == 0xFF ? no_sp_text : "read failed");
            souts("\r\n");
        } else {
            souts("boot ");
            soutc((u8)('0' + (u8)v));
            souts("\r\n");
            go_boot();
        }
    } else {
        souts("err: unknown (help)\r\n");
    }
}

static void con_byte(u8 c)
{
    if (c == '\r' || c == '\n') {
        if (!cn)
            return;
        cline[cn] = 0;
        souts("\r\n");                 /* the answer starts the line: no echo (a2bench.h) */
        con_exec();
        cn = 0;
        return;
    }
    if (c >= 0x20 && c < 0x7F) {        /* printable: part of the line */
        if (cn < CN_MAX)
            cline[cn++] = c;
        return;
    }
    cn = 0;                             /* not text (the bytes of a frame): the line is no line */
}

static void con_feed(const u8 *p, u16 n)
{
    while (n--)
        con_byte(*p++);
}

static u8 has_a2(const u8 *p, u16 n)
{
    u16 i;

    for (i = 1; i < n; i++)
        if (p[i - 1] == 'A' && p[i] == '2')
            return 1;
    return 0;
}

/* ---- a command -------------------------------------------------------------------------------------------------- */
static u16 le16(const u8 *p)
{
    return (u16)(p[0] | p[1] << 8);
}

static void put16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

/* Answer to the request in the transport's cache slot: a frame in txbuf[tr] */
static void answer(u8 tr, u8 type, u16 seq, u16 blen)
{
    txlen[tr] = px_build(crc16_hi, crc16_lo, txbuf[tr], type, seq, rbody, blen);
}

static void err(u8 tr, u16 seq, u8 code, const char *text)
{
    u8 n = 1;

    rbody[0] = code;
    while (*text && n < 40)
        rbody[n++] = (u8)*text++;
    answer(tr, BR_ERROR, seq, n);
}

static void install_p1(void)
{
    u8 *src = p1_image, *dst = (u8 *)0x0100;

    while (src < p1_image_end)
        *dst++ = *src++;
}

/* aux memory: N bytes between aux ADDR and BUF in main (WRITE: BUF -> aux); the routine in page 1 */
static void aux_copy(u8 write, u16 addr, u8 *buf, u8 n)
{
    install_p1();
    *(volatile u8 *)0x9A = (u8)addr;
    *(volatile u8 *)0x9B = (u8)(addr >> 8);
    *(volatile u8 *)0x9C = (u8)(u16)buf;
    *(volatile u8 *)0x9D = (u8)((u16)buf >> 8);
    *(volatile u8 *)0x9E = n;
    ((void (*)(void))(write ? 0x0100 + (u16)p1_write_off : 0x0100))();
}

/* Memory ranges: 0 if [addr, addr + len) may be read / written, else a BE_* code */
static u8 range_ok(u8 space, u16 addr, u16 len, u8 write, u8 unsafe)
{
    u32 end = (u32)addr + len;

    if (space > 1)
        return BE_BADREQ;
    if (space == 1 && !(caps & CAP_AUX))
        return BE_NOAUX;
    if (!len || len > BN_DATA_MAX || end > 0x10000ul)
        return BE_RANGE;
    if (addr >= BN_BASE && addr <= RESIDENT_END)
        return BE_PROTECTED;
    if (end > BN_BASE && addr < BN_BASE)
        return BE_PROTECTED;
    if (space == 1)
        return 0;
    if (write && addr < 0x0200 && !unsafe)
        return BE_RANGE;                /* page 0 and 1 are read freely, written on request */
    if (addr < 0xC100 && end > 0xC000 && !unsafe)
        return BE_RANGE;                /* the soft switches and slot I/O: a read has side effects */
    if (write && addr >= 0xC000 && !unsafe)
        return BE_RANGE;
    return 0;
}

static u16 crc_of(const u8 *p, u16 n)
{
    return px_crc16(crc16_hi, crc16_lo, 0xFFFF, p, n);
}

static void status_line(void)
{
    clear_row(7);
    print("Commands ");
    dec(n_cmds);
    print("  bad frames ");
    dec(n_bad);
    print("  repeats ");
    dec(n_repeat);
    clear_row(8);
    print("Last     ");
    switch (last_cmd) {
    case BC_PING:   print("PING"); break;
    case BC_INFO:   print("INFO"); break;
    case BC_PEEK:   print("PEEK"); break;
    case BC_POKE:   print("POKE"); break;
    case BC_RUN:    print("RUN $"); hex16(last_run_addr); print("  A=$"); hex8(last_a); break;
    case BC_OUTPUT: print("OUTPUT"); break;
    case BC_CHAIN:  print("CHAIN"); break;
    case BC_REBOOT: print("REBOOT"); break;
    case BC_BOOT:   print("BOOT"); break;
    default:        print("-"); break;
    }
    if (last_cmd) {
        print(last_ok ? "  ok" : "  refused");
        print(last_via == TR_UDP ? "  via UDP" : "  via serial");
    }
}

/* The request in PKT (a good frame) from transport TR. Builds the answer in txbuf[tr]. */
static void handle(u8 tr, const u8 *pkt)
{
    u8 type = pkt[2];
    u16 seq = le16(pkt + 4), len = le16(pkt + 6), i;
    const u8 *b = pkt + PX_HEADER;
    u8 e, space, unsafe;
    u16 addr, cnt, crc = le16(pkt + PX_HEADER + len);

    if (have_last[tr] && last_seq[tr] == seq && last_type[tr] == type && last_crc[tr] == crc) {
        n_repeat++;                     /* asked again: the same answer, not the same action */
        return;
    }
    have_last[tr] = 0;
    n_cmds++;
    last_cmd = type;
    last_via = tr;
    last_ok = 1;
    switch (type) {
    case BC_PING:
        if (len > 64) {
            err(tr, seq, BE_BADREQ, "ping up to 64 bytes");
            break;
        }
        for (i = 0; i < len; i++)
            rbody[i] = b[i];
        answer(tr, BR_PONG, seq, len);
        break;
    case BC_INFO:
        rbody[0] = BN_VERSION;
        rbody[1] = (u8)(tr + 1);
        rbody[2] = caps;
        rbody[3] = (u8)(boot_x >> 4);
        rbody[4] = udp_up ? cfg[0] : 0;
        rbody[5] = ssc_up ? SSC_SLOT : 0;
        put16(rbody + 6, BN_BASE);
        put16(rbody + 8, RESIDENT_END);
        put16(rbody + 10, 0x0800);
        put16(rbody + 12, BN_BASE - 1);
        put16(rbody + 14, BN_DATA_MAX);
        rbody[16] = (u8)n_cmds;
        rbody[17] = (u8)(n_cmds >> 8);
        rbody[18] = (u8)(n_cmds >> 16);
        rbody[19] = (u8)(n_cmds >> 24);
        put16(rbody + 20, n_bad);
        put16(rbody + 22, n_repeat);
        rbody[24] = (u8)frames;
        rbody[25] = (u8)(frames >> 8);
        rbody[26] = (u8)(frames >> 16);
        rbody[27] = (u8)(frames >> 24);
        answer(tr, BR_INFO, seq, BN_INFO_LEN);
        break;
    case BC_PEEK:
        if (len != 5) {
            err(tr, seq, BE_BADREQ, "peek: space, addr, len");
            break;
        }
        space = b[0];
        addr = le16(b + 1);
        cnt = le16(b + 3);
        e = range_ok(space, addr, cnt, 0, 0);
        if (e) {
            err(tr, seq, e, "peek refused");
            last_ok = 0;
            break;
        }
        if (space == 0) {
            for (i = 0; i < cnt; i++)
                rbody[7 + i] = *(volatile u8 *)(u16)(addr + i);
        } else {
            aux_copy(0, addr, rbody + 7, (u8)cnt);
        }
        rbody[0] = space;
        put16(rbody + 1, addr);
        put16(rbody + 3, cnt);
        put16(rbody + 5, crc_of(rbody + 7, cnt));
        answer(tr, BR_DATA, seq, (u16)(7 + cnt));
        break;
    case BC_POKE:
        if (len < 5) {
            err(tr, seq, BE_BADREQ, "poke: space, flags, addr, data");
            break;
        }
        space = b[0];
        unsafe = b[1] & 1;
        addr = le16(b + 2);
        cnt = (u16)(len - 4);
        e = range_ok(space, addr, cnt, 1, unsafe);
        if (e) {
            err(tr, seq, e, "poke refused");
            last_ok = 0;
            break;
        }
        if (space == 0) {
            for (i = 0; i < cnt; i++)
                *(volatile u8 *)(u16)(addr + i) = b[4 + i];
            for (i = 0; i < cnt; i++)
                scratch[i] = *(volatile u8 *)(u16)(addr + i);
        } else {
            aux_copy(1, addr, (u8 *)b + 4, (u8)cnt);
            aux_copy(0, addr, scratch, (u8)cnt);
        }
        rbody[0] = space;
        put16(rbody + 1, addr);
        put16(rbody + 3, cnt);
        put16(rbody + 5, crc_of(scratch, cnt));
        answer(tr, BR_ACK, seq, 7);
        break;
    case BC_RUN:
        if (len != 6) {
            err(tr, seq, BE_BADREQ, "run: flags, addr, a, x, y");
            break;
        }
        addr = le16(b + 1);
        if ((addr >= BN_BASE && addr <= RESIDENT_END) || (addr >= 0xC000 && addr < 0xC100) || addr < 0x0200) {
            err(tr, seq, BE_PROTECTED, "run refused");
            last_ok = 0;
            break;
        }
        out_len = 0;
        out_lost = 0;
        run_addr = addr;
        run_in[0] = b[3];
        run_in[1] = b[4];
        run_in[2] = b[5];
        last_run_addr = addr;
        run_guarded();                  /* the program: back with its A, X, Y, P */
        install_p1();
        rbody[0] = run_out[0];
        rbody[1] = run_out[1];
        rbody[2] = run_out[2];
        rbody[3] = run_out[3];
        put16(rbody + 4, out_len);
        put16(rbody + 6, out_lost);
        cnt = out_len < BN_RUN_INLINE ? out_len : BN_RUN_INLINE;
        for (i = 0; i < cnt; i++)
            rbody[8 + i] = out_buf[i];
        last_a = run_out[0];
        answer(tr, BR_RUN, seq, (u16)(8 + cnt));
        break;
    case BC_OUTPUT:
        if (len != 4) {
            err(tr, seq, BE_BADREQ, "output: offset, len");
            break;
        }
        addr = le16(b);
        cnt = le16(b + 2);
        if (cnt > BN_DATA_MAX || addr > out_len || cnt > (u16)(out_len - addr)) {
            err(tr, seq, BE_RANGE, "output past the end");
            last_ok = 0;
            break;
        }
        put16(rbody, addr);
        put16(rbody + 2, cnt);
        for (i = 0; i < cnt; i++)
            rbody[6 + i] = out_buf[addr + i];
        put16(rbody + 4, crc_of(rbody + 6, cnt));
        answer(tr, BR_OUT, seq, (u16)(6 + cnt));
        break;
    case BC_CHAIN:
        if (len != 3 || (b[0] != 1 && b[0] != 2) || (b[0] == 1 && (b[1] < 1 || b[1] > 7 || b[2]))) {
            err(tr, seq, BE_BADREQ, "chain: kind 1 slot, or kind 2 addr");
            break;
        }
        post = b[0];
        post_n = b[1];
        post_arg = le16(b + 1);
        rbody[0] = b[0];
        put16(rbody + 1, le16(b + 1));
        answer(tr, BR_ACK, seq, 3);
        break;
    case BC_REBOOT:
        post = 1;
        post_n = (u8)(boot_x >> 4);
        rbody[0] = 1;
        put16(rbody + 1, post_n);
        answer(tr, BR_ACK, seq, 3);
        break;
    case BC_BOOT:                       /* A2-1301: block 0 of a SmartPort unit, then $0801 */
        if (len != 1 || b[0] < 1 || b[0] > 8) {
            err(tr, seq, BE_RANGE, "unit 1-8");
            last_ok = 0;
            break;
        }
        e = sp_boot_unit(b[0]);
        if (e) {
            err(tr, seq, e == 0xFF ? BE_NOSMART : BE_SPFAIL, e == 0xFF ? no_sp_text : "read failed");
            last_ok = 0;
            break;
        }
        post = 3;
        post_n = b[0];
        rbody[0] = b[0];
        answer(tr, BR_ACK, seq, 1);
        break;
    default:
        err(tr, seq, BE_UNKNOWN, "unknown command");
        last_ok = 0;
        break;
    }
    have_last[tr] = 1;
    last_seq[tr] = seq;
    last_type[tr] = type;
    last_crc[tr] = crc;
}

/* the answer in txbuf[tr] goes out, to TO (the UDP sender) or down the line */
static void send_answer(u8 tr, const u8 *to_ip, const u8 *to_port)
{
    if (tr == TR_UDP)
        udp_reply(to_ip, to_port, txbuf[tr], txlen[tr]);
    else
        ssc_send(txbuf[tr], txlen[tr]);
}

/* what a chain does, after its answer has gone */
static void do_post(void)
{
    if (post == 1) {
        go_n = post_n;
        go_slot();
    }
    if (post == 2) {                    /* a payload at post_arg: socket 0 back to the server */
        if (udp_up) {
            w_wrn(S0_DIPR, srv_ip, 4);
            w_wrn(S0_DPORT, srv_port, 2);
        }
        go_vec = post_arg;
        go_payload();
    }
    if (post == 3)                      /* the unit's block 0 is at $0800: enter it */
        go_boot();
}

static void poll_udp(void)
{
    u8 uh[8], ph[8], tr[2];
    u16 rsr = w_rd16(S0_RX_RSR), base, dlen, plen, n;
    u8 good = 0;

    if (!rsr)
        return;
    base = rx_rd = w_rd16(S0_RX_RD);
    rx_get(uh, 8, 0);
    dlen = (u16)(uh[6] << 8 | uh[7]);
    if ((u16)(dlen + 8) > rsr || dlen < PX_HEADER + PX_TRAILER) {
        rx_rd = (u16)(base + rsr);      /* nothing sane: drop all there is */
        n_bad++;
    } else {
        rx_crc = 0xFFFF;
        rx_get(ph, 8, 1);
        plen = (u16)(ph[6] | ph[7] << 8);
        if (ph[0] == 'A' && ph[1] == '2' && plen <= BN_BODY_MAX && (u16)(PX_HEADER + plen + PX_TRAILER) == dlen) {
            rx_get(rxbuf + PX_HEADER, plen, 1);
            rx_get(tr, 2, 0);
            good = tr[0] == (u8)rx_crc && tr[1] == (u8)(rx_crc >> 8);
            rxbuf[PX_HEADER + plen] = tr[0];            /* the trailer too: it is part of what a repeat is told by */
            rxbuf[PX_HEADER + plen + 1] = tr[1];
            for (n = 0; n < 8; n++)
                rxbuf[n] = ph[n];
        }
        if (!good && ph[0] == 'A' && ph[1] == '2' && ph[2] >= 0x20 && ph[2] < 0x40)
            n_bad++;                    /* a frame of ours that did not check; the others are not ours */
        rx_rd = (u16)(base + 8 + dlen);
    }
    w_wr16(S0_RX_RD, rx_rd);
    w_wr(S0_CR, CR_RECV);
    if (!good || rxbuf[2] < BC_PING || rxbuf[2] >= 0x40 || (rxbuf[2] & 1))
        return;                         /* only requests (even types $20-$3E) are answered */
    last_ip[0] = uh[0];
    last_ip[1] = uh[1];
    last_ip[2] = uh[2];
    last_ip[3] = uh[3];
    last_port[0] = uh[4];
    last_port[1] = uh[5];
    handle(TR_UDP, rxbuf);
    status_line();
    send_answer(TR_UDP, last_ip, last_port);
    do_post();
}

/* sbuf holds SFILL bytes of the line. A frame in them is an "A2" with a length and, after that
 * many bytes, a CRC that checks. The first "A2" may be noise that wants more bytes than will come,
 * so when it is not complete yet and the buffer is not full, nothing is looked at: the common
 * byte costs a compare. When it is complete, or the buffer is full, or the line has been quiet,
 * every "A2" is tried, as the host does, and what no frame can use is dropped. */
static u8 cand_done(u16 s)
{
    return sfill >= (u16)(s + PX_HEADER) && sfill >= (u16)(s + PX_HEADER + le16(sbuf + s + 6) + PX_TRAILER);
}

static void ssc_scan(u8 force)
{
    u16 s, len, need, crc, keep, k;
    u8 found;

    if (!force && sfill < FRAME_MAX && sbuf[0] == 'A' &&
        (sfill < 2 || (sbuf[1] == '2' &&
                       (sfill < PX_HEADER || (le16(sbuf + 6) <= BN_BODY_MAX && !cand_done(0))))))
        return;                         /* the usual case: the first frame is not all here yet */
    for (;;) {
        keep = (sfill && sbuf[sfill - 1] == 'A') ? (u16)(sfill - 1) : sfill;
        found = 0;
        for (s = 0; s + 1 < sfill; s++) {
            if (sbuf[s] != 'A' || sbuf[s + 1] != '2')
                continue;
            if (sfill < (u16)(s + PX_HEADER)) {
                if (s < keep)
                    keep = s;
                break;
            }
            len = le16(sbuf + s + 6);
            if (len > BN_BODY_MAX)
                continue;
            need = (u16)(PX_HEADER + len + PX_TRAILER);
            if (sfill < (u16)(s + need)) {
                if (s < keep)
                    keep = s;
                continue;
            }
            crc = crc_of(sbuf + s, (u16)(need - PX_TRAILER));
            if (sbuf[s + need - 2] != (u8)crc || sbuf[s + need - 1] != (u8)(crc >> 8) ||
                sbuf[s + 2] < BC_PING || sbuf[s + 2] >= 0x40 || (sbuf[s + 2] & 1)) {
                n_bad++;
                continue;
            }
            found = 1;
            break;
        }
        if (!found) {
            if (keep) {
                for (k = keep; k < sfill; k++)
                    sbuf[k - keep] = sbuf[k];
                sfill = (u16)(sfill - keep);
            }
            if (sfill >= FRAME_MAX)     /* all of it noise that wants more: start again */
                sfill = 0;
            return;
        }
        handle(TR_SSC, sbuf + s);
        status_line();                  /* before the answer: the next request follows the answer */
        send_answer(TR_SSC, 0, 0);
        for (k = (u16)(s + need); k < sfill; k++)
            sbuf[k - s - need] = sbuf[k];
        sfill = (u16)(sfill - s - need);
        do_post();
    }
}

/* The line's bytes are stored as they come and looked at only when it has gone quiet. At
 * 9,600 baud one arrives every 1,064 cycles and the 6551 holds one, and looking at the buffer
 * after each byte took longer than that: the real card overran on an unpaced frame
 * (test/ssc_burst_test.c). */
static void poll_ssc(void)
{
    if (SSC_STATUS & SSC_RDRF) {
        u8 quiet = 0;

        do {
            if (SSC_STATUS & SSC_RDRF) {
                sbuf[sfill++] = SSC_DATA;
                quiet = 0;
            } else {
                quiet++;
            }
        } while (quiet < SSC_QUIET && sfill < FRAME_MAX);
        sgap = (u8)frames;
        /* A frame's bytes wait in sbuf (a burst may hold part of one; a lone trailing 'A' too: the
         * frame may start with the next byte). Anything else is the console's, fed as it comes, so
         * a line typed a character at a time assembles across bursts. */
        if (sfill && (has_a2(sbuf, sfill) || sbuf[0] == 'A'))
            ssc_scan(sfill >= FRAME_MAX);   /* a full buffer is scanned and made room in */
        else {
            con_feed(sbuf, sfill);
            sfill = 0;
        }
    }
    if (sfill && (u8)((u8)frames - sgap) > SSC_GAP) {
        ssc_scan(1);                    /* half a frame, and silence: any whole frame in it, then forget it */
        sfill = 0;
    }
}

static void paint(void)
{
    u8 i;

    at(0, 0);
    if (enhanced && cols == 80) {
        put_cell(0, 0, 0x40);
        put_cell(1, 0, 0x41);
        cx = 3;
    }
    print("A2BENCH 1.1");
    at(0, 2);
    print("UDP      ");
    if (udp_up) {
        print("slot ");
        dec(cfg[0]);
        print("  ");
        for (i = 0; i < 4; i++) {
            if (i)
                putch('.');
            dec(cfg[PXI_IP - PXI_W5100_SLOT + i]);
        }
        putch(':');
        dec((u16)(my_port[0] << 8 | my_port[1]));
    } else {
        print("not available");
    }
    at(0, 3);
    print("Serial   ");
    if (ssc_up) {
        print("SSC slot ");
        dec(SSC_SLOT);
        print("  9600 8N1");
    } else {
        print("no SSC in slot 2");
    }
    at(0, 4);
    print("Memory   free $0800-$");
    hex16(BN_BASE - 1);
    print("  resident $");
    hex16(BN_BASE);
    print("-$");
    hex16(RESIDENT_END);
    at(0, 5);
    print("Booted   from slot ");
    dec(boot_x >> 4);
    at(0, 23);
    print("ESC/M Monitor  B Applesoft  Ctrl-Reset");
}

/* the reset vector: $03F2/$03F3 = bench_reset, $03F4 = $A5 xor the high byte */
static void set_reset_vector(void)
{
    u16 v = (u16)bench_reset;

    *(volatile u8 *)0x03F2 = (u8)v;
    *(volatile u8 *)0x03F3 = (u8)(v >> 8);
    *(volatile u8 *)0x03F4 = (u8)((v >> 8) ^ 0xA5);
}

static void loop(void)
{
    for (;;) {
        if (udp_up)
            poll_udp();
        if (ssc_up)
            poll_ssc();
        tick();
        poll_keys();
    }
}

/* after a reset: the soft switches are the reset's, the SSC was reset, the W5100 may have been */
void reset_main(void)
{
    if (run_active) {                   /* a reset in the middle of a program: the ROM would put CSW back, we do */
        *(volatile u8 *)0x36 = csw_save[0];
        *(volatile u8 *)0x37 = csw_save[1];
        run_active = 0;
    }
    caps &= (u8)~CAP_80;
    sfill = 0;
    screen_setup();
    if (caps & CAP_AUX)
        caps |= CAP_80;
    if (udp_up) {
        udp_up = w5_ensure();
        if (udp_up)
            caps |= CAP_UDP;
        else
            caps &= (u8)~CAP_UDP;
    }
    if (ssc_up) {
        ssc_init();
        while (SSC_STATUS & SSC_RDRF)
            (void)SSC_DATA;
    }
    if (udp_up) {                       /* what was queued while a program ran is not asked of us now */
        u16 rsr = w_rd16(S0_RX_RSR);

        if (rsr) {
            w_wr16(S0_RX_RD, (u16)(w_rd16(S0_RX_RD) + rsr));
            w_wr(S0_CR, CR_RECV);
        }
    }
    have_last[0] = have_last[1] = 0;
    install_p1();
    set_reset_vector();
    paint();
    status_line();
    loop();
}

/* A2-2368: the read-only Slot-6 presence probe (cogs-abi.md: STATUS/ID/VERSION eight times
 * each, no write, so a W5100 in the slot is never reset by it). This is detection only: the
 * CONNECT/SEND/DATA path is the loadable cogs6 payload (cogs6.c), because the resident window
 * ends 3 bytes short of its assert. Slot 6 is probed first; the W5100 and SSC paths below are
 * unchanged when it is absent. */
static u8 cogs6_present(void)
{
    volatile u8 *cg = (volatile u8 *)0xC0E0;    /* slot 6: $C080 + 6*16 */
    u8 i, v = cg[6];

    if (!v || v == 0xFF || v == 0xA2)
        return 0;
    for (i = 0; i < 8; i++)
        if (cg[5] != 0xA2 || cg[1] == 0xFF || cg[6] != v)
            return 0;
    return 1;
}

void main(void)
{
    u8 i;

    crc_init();
    last_v = RDVBL & 0x80;
    enhanced = IO(0xFBB3) == 0x06 && IO(0xFBC0) == 0xE0;
    if (have_aux())
        caps |= CAP_AUX | CAP_80;
    if (enhanced)
        caps |= CAP_ENH;
    screen_setup();
    if (cogs6_present())
        caps |= CAP_COGS;       /* slot 6 first (A2-2368); W5100/SSC selection below is unchanged */
    if (INFO[PXI_MAGIC] == 'A' && INFO[PXI_MAGIC + 1] == '2' && INFO[PXI_MAGIC + 2] == 'P' &&
        INFO[PXI_MAGIC + 3] == 'X') {
        for (i = 0; i < PXI_CFG_LEN; i++)
            cfg[i] = INFO[PXI_W5100_SLOT + i];
        w5 = (volatile u8 *)(0xC080u + ((u16)(cfg[0] & 7) << 4));
        rx_dr = (u16)(w5 + 7);
        if (w_rd(S0_SR) == SR_UDP) {
            for (i = 0; i < 4; i++)
                srv_ip[i] = w_rd((u16)(S0_DIPR + i));
            srv_port[0] = w_rd(S0_DPORT);
            srv_port[1] = w_rd(S0_DPORT + 1);
            my_port[0] = w_rd(S0_PORT);
            my_port[1] = w_rd(S0_PORT + 1);
            udp_up = 1;
            caps |= CAP_UDP;
        }
    }
    if (ssc_present()) {
        ssc_up = 1;
        caps |= CAP_SSC;
        ssc_init();
    }
    install_p1();
    set_reset_vector();
    paint();
    status_line();
    loop();
}
