/* harness.c -- ROCK Slice 52 `a2bench_boot` host driver (A2-1305).
 *
 * One process, numeric op protocol on stdin, one `R ...` line per op:
 *
 *   B <unit> <sig> <read> <repeat>
 *     one BC_BOOT request through the transcribed `handle()` cache +
 *     `case BC_BOOT:` path, then `send_answer`/`do_post`; `repeat` 1 is
 *     the same request again, 2 is the same seq/type with a new CRC.
 *   C <hexbytes> <reset>
 *     append one serial burst and run the transcribed poll_ssc
 *     classification (`has_a2`/leading-'A' vs console), then feed the
 *     console bytes through the extracted `con_byte`.
 *   Y <hexline>
 *     load a console line (no CR) and run the extracted `con_cmd`.
 *   S
 *     run the extracted `ssc_init` and dump the 6551 registers.
 *
 * The bench.c/bench_crt.S fragments marked `pinned.inc` are extracted
 * verbatim from the sha256-pinned A2-1301 @ 4b112232 bytes at build
 * time; every transcribed statement below is anchor-checked against the
 * pinned source (exactly one occurrence in both). Mutations patch the
 * extracted fragment or this file in a temp-dir copy only.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;

/* ---- pinned constants (a2bench.h) ---------------------------------------------- */
#define BC_BOOT 0x30
#define BR_ACK 0x27
#define BR_ERROR 0x3F
#define BE_RANGE 3
#define BE_NOSMART 6
#define BE_SPFAIL 7
#define TR_SSC 1
#define CN_MAX 16

/* ---- shim state ----------------------------------------------------------------- */
static u8 rbody[264];
static u16 have_last[2];
static u16 last_seq[2], last_crc[2], n_repeat, n_cmds;
static u8 last_type[2];
static u8 last_cmd, last_via;
static u8 post, post_n;
static u16 post_arg;
static u8 last_ok;
static u8 sp_cmd, sp_err, sp_list[7];
static u8 sbuf[1300];
static u16 sfill;
static u8 cline[17];
static u8 cn;
static u8 boot_x = 0x50, ssc_up = 1, udp_up = 0;
static u8 g_sig, g_read;
static char out[1024];
static unsigned out_n;
static int ack_type = -1;
static unsigned ack_len;
static u8 ack_body[264];
static unsigned err_calls;
static unsigned calls;
static char hand[32];
static int sent_count, acted, ack_at, post_at, event_seq;
static const char no_sp_text[] = "no SmartPort in slot 5";

/* the 6551's registers and the save area (bench.c scratch[256]) */
static u8 ssc_status, ssc_command, ssc_control, ssc_data;
#define SSC_STATUS ssc_status
#define SSC_COMMAND ssc_command
#define SSC_CONTROL ssc_control
#define SSC_DATA ssc_data

/* ---- prototypes ---------------------------------------------------------------- */
static u8 lower(u8 c);
static u8 con_cmd(void);
static void con_status(void);
static void con_exec(void);
static void con_byte(u8 c);
static u8 has_a2(const u8 *p, u16 n);
static void ssc_init(void);
static u8 sp_boot_unit(u8 unit);
static void err(u8 tr, u16 seq, u8 code, const char *text);
static void souts(const char *s);
static void soutc(u8 c);
static void answer(u8 tr, u8 type, u16 seq, u16 blen);
static void con_feed(const u8 *p, u16 n);
static void go_boot(void);
static void go_slot(void);
static void go_payload(void);
static void do_post(void);
static void sp_call(void);
static void send_answer(u8 tr, const u8 *to_ip, const u8 *to_port);
static void bb_handle(u8 tr, const u8 *pkt);
static void bb_request(u8 *pkt);

/* ---- shims for what the extracted functions call ------------------------------- */
static void souts(const char *s)
{
    while (*s && out_n < sizeof out - 1)
        out[out_n++] = (u8)*s++;
}

static void soutc(u8 c)
{
    if (out_n < sizeof out - 1)
        out[out_n++] = c;
}

static void answer(u8 tr, u8 type, u16 seq, u16 blen)
{
    (void)tr;
    (void)seq;
    if (type == BR_ERROR)
        err_calls++;
    if (ack_type < 0) {
        ack_type = type;
        ack_len = blen;
        memcpy(ack_body, rbody, blen);
    }
}

static void con_feed(const u8 *p, u16 n)
{
    while (n--)
        con_byte(*p++);
}

static void go_boot(void) { snprintf(hand, sizeof hand, "boot:5"); }
static void go_slot(void) { snprintf(hand, sizeof hand, "slot:%u", (unsigned)post_n); }
static void go_payload(void) { snprintf(hand, sizeof hand, "payload:%04X", post_arg); }

/* transcribed from bench_crt.S go_boot() (the handoff the post-action
 * performs). Pinned asm lines, each exactly once here and in the source:
 *
 *   ldx     #$50                    ; slot 5 * 16
 *   stx     $2B
 *   stx     $43
 *   jmp     $0801
 */
static void do_post(void)
{
    if (post == 1) {
        go_slot();
    }
    if (post == 2) {
        go_payload();
    }
    if (post == 3)                      /* the unit's block 0 is at $0800: enter it */
        go_boot();
    if (post)
        post_at = ++event_seq;
}

static u8 zp_mem[256];
static u8 scratch[256];

/* transcribed `sp_call` (bench_crt.S): the save/restore and the fail-closed
 * signature check, over the scenario's modeled card. Pinned asm lines (each
 * must occur exactly once in bench_crt.S and once here):
 *
 *   sp_call:
 *   lda     $60,x                   ; $60-$9F: the C registers and its zero page
 *   sta     scratch,x               ; into scratch[0..63] (C's, and free while we are here)
 *   lda     $C501                   ; a SmartPort: $Cn01=$20 (and $Cn05=$03: a2flash's check)
 *   cmp     #$20
 *   lda     $C505
 *   cmp     #$03
 *   lda     $C5FF                   ; the SmartPort entry is the ProDOS entry + 3
 *   clc
 *   adc     #3
 *   lda     scratch,x
 *   sta     $60,x
 */
static void sp_call(void)
{
    unsigned i;

    for (i = 0; i < 0x40; i++)
        scratch[i] = zp_mem[0x60 + i];
    calls++;
    if (g_sig != 0) {
        sp_err = 0xFF;
    } else {
        for (i = 0; i < 0x40; i++)
            zp_mem[0x60 + i] = 0xAA;    /* a real card trashes $60-$9F */
        sp_err = g_read == 0 ? 0x00 : 0x90;
    }
    for (i = 0; i < 0x40; i++)
        zp_mem[0x60 + i] = scratch[i];
}

#include "pinned.inc"

/* The transcribed `handle()` prefix: the cache check, verbatim from bench.c
 * (inside bb_handle below), then the BC_BOOT case body from pinned.inc. */
static void bb_handle(u8 tr, const u8 *pkt)
{
    u8 type = pkt[0];
    u16 seq = (u16)(pkt[1] | (pkt[2] << 8));
    u16 len = (u16)(pkt[3] | (pkt[4] << 8));
    const u8 *b = pkt + 5;
    u16 crc = (u16)(pkt[5 + len] | (pkt[6 + len] << 8));
    u8 e;

    (void)e;
    {
        /* pinned.inc: <cache> (bench.c handle() first four statements) */
    }
    if (type == BC_BOOT) {
        do {
            /* pinned.inc: <boot_case> (bench.c case BC_BOOT) */
        } while (0);
    }
    have_last[tr] = 1;
    last_seq[tr] = seq;
    last_type[tr] = type;
    last_crc[tr] = crc;
}

static void send_answer(u8 tr, const u8 *to_ip, const u8 *to_port)
{
    (void)tr;
    (void)to_ip;
    (void)to_port;
    sent_count++;
    ack_at = ++event_seq;
}

/* the answer goes out (transcribed from bench.c ssc_scan), then the
 * post-action */
static void bb_request(u8 *pkt)
{
    bb_handle(TR_SSC, pkt);
    send_answer(TR_SSC, 0, 0);
    do_post();
}

static void le16wr(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void print_hex(const u8 *p, unsigned n)
{
    unsigned i;

    if (!n) {
        printf("-");
        return;
    }
    for (i = 0; i < n; i++)
        printf("%02X", p[i]);
}

static void reset_scenario(void)
{
    have_last[0] = have_last[1] = 0;
    last_seq[0] = last_seq[1] = last_crc[0] = last_crc[1] = 0;
    n_repeat = n_cmds = 0;
    last_cmd = last_via = last_ok = 0;
    post = post_n = 0;
    post_arg = 0;
    sp_cmd = sp_err = 0;
    memset(sp_list, 0, sizeof sp_list);
    memset(rbody, 0, sizeof rbody);
    out_n = 0;
    ack_type = -1;
    ack_len = 0;
    err_calls = 0;
    calls = 0;
    hand[0] = 0;
    sent_count = acted = ack_at = post_at = event_seq = 0;
    sfill = 0;
    cn = 0;
    memset(cline, 0, sizeof cline);
}

static void dump_regs(const char *tag)
{
    printf("%s regs cmd=%02X ctl=%02X st=%02X", tag, ssc_command, ssc_control, ssc_status);
}

static void parse_hex(const char *s, u8 *outb, unsigned *n)
{
    unsigned k = 0;

    while (s[0] && s[1]) {
        unsigned v = 0;
        int j;

        for (j = 0; j < 2; j++) {
            char c = s[j];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= (unsigned)(c - 'A' + 10);
        }
        outb[k++] = (u8)v;
        s += 2;
    }
    *n = k;
}

int main(void)
{
    static char line[4096];
    static u8 bytes[1024];

    while (fgets(line, sizeof line, stdin)) {
        char op[8] = { 0 };

        if (sscanf(line, "%7s", op) != 1)
            continue;
        if (!strcmp(op, "B")) {
            unsigned unit = 0, sig = 0, rd = 0, rep = 0;
            u8 pkt[300];
            unsigned i;

            sscanf(line, "%*s %u %u %u %u", &unit, &sig, &rd, &rep);
            reset_scenario();
            g_sig = (u8)sig;
            g_read = (u8)rd;
            memset(pkt, 0, sizeof pkt);
            pkt[0] = BC_BOOT;
            le16wr(pkt + 1, 0x0102);
            le16wr(pkt + 3, 1);
            pkt[5] = (u8)unit;
            le16wr(pkt + 6, 0x00AB);
            bb_request(pkt);
            if (rep) {
                le16wr(pkt + 6, rep == 2 ? 0x00AC : 0x00AB);
                bb_request(pkt);
            }
            printf("R calls=%u reps=%u cmds=%u errs=%u", calls, (unsigned)n_repeat, (unsigned)n_cmds, err_calls);
            printf(" ack=");
            if (ack_type < 0)
                printf("-");
            else {
                printf("%02X:", ack_type);
                print_hex(ack_body, ack_len);
            }
            printf(" hand=%s", hand[0] ? hand : "-");
            printf(" order=%d", (post && ack_at < post_at) ? 1 : (post ? 0 : -1));
            printf(" list=");
            print_hex(sp_list, 7);
            printf(" sperr=%02X\n", sp_err);
        } else if (!strcmp(op, "C")) {
            char hx[2048] = { 0 };
            unsigned reset = 0, n = 0, i;
            int feed_console;

            sscanf(line, "%*s %2047s %u", hx, &reset);
            if (reset)
                sfill = 0;
            g_sig = 0;                  /* the console's card: signature present, read ok */
            g_read = 0;
            parse_hex(hx, bytes, &n);
            for (i = 0; i < n && sfill + i < sizeof sbuf; i++)
                sbuf[sfill + i] = bytes[i];
            sfill = (u16)(sfill + i);
            feed_console = 0;
            out_n = 0;
            hand[0] = 0;
            if (sfill && (has_a2(sbuf, sfill) || sbuf[0] == 'A')) {
                feed_console = 0;       /* the frame path: nothing is fed to the console */
            } else {
                con_feed(sbuf, sfill);
                sfill = 0;
                feed_console = 1;
            }
            printf("R feed=%s out=", feed_console ? "c" : "f");
            print_hex((const u8 *)out, out_n);
            printf(" hand=%s\n", hand[0] ? hand : "-");
        } else if (!strcmp(op, "Y")) {
            char hx[1024] = { 0 };
            unsigned n = 0;

            sscanf(line, "%*s %1023s", hx);
            parse_hex(hx, bytes, &n);
            if (n > sizeof cline - 1)
                n = sizeof cline - 1;
            memcpy(cline, bytes, n);
            cn = (u8)n;
            cline[cn] = 0;
            printf("R cmd=%u\n", (unsigned)con_cmd());
        } else if (!strcmp(op, "S")) {
            ssc_init();
            dump_regs("R");
            printf("\n");
        }
        fflush(stdout);
    }
    return 0;
}
