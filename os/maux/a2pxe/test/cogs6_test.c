/* cogs6_test.c -- A2-2368: the real cogs6.bin payload (os/maux/a2pxe/cogs6.c +
 * cogs6_payload.c) on a W65C02 with a model of the A2CoGS card at slot 6 ($C0E0-$C0EF):
 * two frame FIFOs ([OPCODE][LEN_LO][LEN_HI][PAYLOAD]), STATUS/RXLO/RXHI, CONTROL flush
 * bits with a moving SYNC, ID $A2, a steady VERSION. The model answers PING ($80, NET
 * cap), CONNECT ($90 result 0), SEND ($9A) and injects DATA ($91) events: first one for
 * socket 1 (the shim must skip it), then PING and INFO requests for socket 0.
 *
 * usage: cogs6_test cogs6.bin [--absent | --w5100]
 *   default     a good card: CONNECT wire shape, skipped foreign DATA, PONG and INFO
 *               (transport 3, CAP_COGS bit 5) come back in the SEND stream, CRC-good.
 *   --absent    STATUS/ID/VERSION float at $FF: the payload writes no frame at all.
 *   --w5100     ID reads $04 (a W5100 address byte): likewise no frame is written. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

#define CG_BASE 0xC0E0          /* $C080 + 6*16 */
#define QCAP    8192

static uint8_t mem[65536];
static VrEmu6502 *cpu;
static unsigned long long now;
static int checks, failures;
static int mode;                /* 0 good card, 1 absent ($FF), 2 W5100-shaped */

static void checkf(bool ok, const char *fmt, ...)
{
    va_list ap;

    checks++;
    if (ok)
        return;
    failures++;
    fprintf(stderr, "FAIL ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

/* ---- the card model ------------------------------------------------------- */
static uint8_t h2c[QCAP], c2h[QCAP];        /* guest->card, card->guest frame bytes */
static unsigned h2c_len, c2h_len, c2h_pos, sync_reg;
static uint8_t sent[4096];                  /* stream bytes carried by SEND frames */
static unsigned sent_len;
static uint8_t connect_pl[16];
static unsigned connect_len, frames_seen, ping_seen, close_seen;
static bool connected;

static uint16_t crc16_plain(const uint8_t *p, unsigned n)
{
    uint16_t c = 0xFFFF;

    while (n--) {
        unsigned i;

        c ^= (uint16_t)(*p++ << 8);
        for (i = 0; i < 8; i++)
            c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}

static void queue_frame(uint8_t op, const uint8_t *pl, unsigned n)
{
    c2h[c2h_len++] = op;
    c2h[c2h_len++] = (uint8_t)n;
    c2h[c2h_len++] = (uint8_t)(n >> 8);
    memcpy(c2h + c2h_len, pl, n);
    c2h_len += n;
}

/* One A2BENCH frame, built the way tools/a2benchctl.py builds it. */
static unsigned a2_frame(uint8_t *out, uint8_t type, uint16_t seq, const uint8_t *body, unsigned n)
{
    uint16_t c;

    out[0] = 'A';
    out[1] = '2';
    out[2] = type;
    out[3] = 0;
    out[4] = (uint8_t)seq;
    out[5] = (uint8_t)(seq >> 8);
    out[6] = (uint8_t)n;
    out[7] = (uint8_t)(n >> 8);
    memcpy(out + 8, body, n);
    c = crc16_plain(out, 8 + n);
    out[8 + n] = (uint8_t)c;
    out[9 + n] = (uint8_t)(c >> 8);
    return 10 + n;
}

static void inject_requests(void)
{
    uint8_t fr[64], pl[80];
    unsigned n;

    /* a DATA event for socket 1 first: the shim must consume and skip it */
    pl[0] = 1;
    memcpy(pl + 1, "not ours", 8);
    queue_frame(0x91, pl, 9);
    /* socket 0: BC_PING seq 7, body "hi" */
    n = a2_frame(fr, 0x20, 7, (const uint8_t *)"hi", 2);
    pl[0] = 0;
    memcpy(pl + 1, fr, n);
    queue_frame(0x91, pl, 1 + n);
    /* socket 0 again: garbage bytes, then BC_INFO seq 8 */
    memcpy(pl + 1, "zz", 2);
    n = a2_frame(fr, 0x22, 8, (const uint8_t *)"", 0);
    memcpy(pl + 3, fr, n);
    pl[0] = 0;
    queue_frame(0x91, pl, 3 + n);
}

/* A whole guest frame has arrived in h2c: act on it as the card would. */
static void card_on_frame(void)
{
    uint8_t op = h2c[0];
    unsigned len = h2c[1] | (h2c[2] << 8);
    const uint8_t *pl = h2c + 3;

    frames_seen++;
    if (op == 0x00) {                       /* PING */
        static const uint8_t reply[4] = { 1, 51, 4, 0x01 };     /* fw 1.51, proto 4, CAP_NET */

        ping_seen++;
        queue_frame(0x80, reply, 4);
    } else if (op == 0x10) {                /* CONNECT */
        uint8_t r[2];

        connect_len = len;
        memcpy(connect_pl, pl, len < sizeof connect_pl ? len : sizeof connect_pl);
        r[0] = pl[0];
        r[1] = 0;
        connected = true;
        queue_frame(0x90, r, 2);
        inject_requests();
    } else if (op == 0x11) {                /* SEND: [sock][data] */
        uint8_t r[1];

        memcpy(sent + sent_len, pl + 1, len - 1);
        sent_len += len - 1;
        r[0] = pl[0];
        queue_frame(0x9A, r, 1);
    } else if (op == 0x12) {
        close_seen++;
    }
    memmove(h2c, h2c + 3 + len, h2c_len - 3 - len);
    h2c_len -= 3 + len;
}

static uint8_t rd(uint16_t a, bool dbg)
{
    unsigned off, avail;

    if (a < CG_BASE || a >= CG_BASE + 16)
        return dbg ? 0 : mem[a];
    off = a - CG_BASE;
    avail = c2h_len - c2h_pos;
    switch (off) {
    case 0:                                 /* DATA: pop one card-to-host byte */
        if (mode)
            return 0xFF;
        return avail ? c2h[c2h_pos++] : 0x00;
    case 1:                                 /* STATUS */
        if (mode == 1)
            return 0xFF;
        return (uint8_t)((avail ? 0x80 : 0) | 0x40);
    case 2:
        return mode ? 0xFF : (uint8_t)avail;
    case 3:
        return mode ? 0xFF : (uint8_t)(avail >> 8);
    case 5:                                 /* ID */
        return mode == 1 ? 0xFF : mode == 2 ? 0x04 : 0xA2;
    case 6:                                 /* VERSION: steady, not $00/$FF/$A2 */
        return mode ? 0xFF : 0x33;
    case 10:                                /* SYNC */
        return (uint8_t)sync_reg;
    default:
        return 0;
    }
}

static void wr(uint16_t a, uint8_t v)
{
    if (a >= CG_BASE && a < CG_BASE + 16) {
        unsigned off = a - CG_BASE;

        if (off == 0) {                     /* DATA: push one host-to-card byte */
            h2c[h2c_len++] = v;
            if (h2c_len >= 3 && h2c_len >= 3u + (h2c[1] | (h2c[2] << 8)))
                card_on_frame();
        } else if (off == 4) {              /* CONTROL */
            if (v & 0x08) {                 /* flush H2C + reset the parser */
                h2c_len = 0;
            }
            if (v & 0x04) {                 /* flush C2H */
                c2h_len = c2h_pos = 0;
            }
            if (v & 0x01) {
                connected = false;
            }
            sync_reg++;
        }
        return;
    }
    if (a < 0xC000)
        mem[a] = v;
}

static void run_for(unsigned long long cycles)
{
    while (cycles--) {
        vrEmu6502Tick(cpu);
        now++;
    }
}

/* Find one whole CRC-good A2 frame of TYPE/SEQ in the SEND stream. */
static bool find_frame(uint8_t type, uint16_t seq, const uint8_t **body, unsigned *blen)
{
    unsigned i;

    for (i = 0; i + 10 <= sent_len; i++) {
        unsigned n;
        uint16_t c;

        if (sent[i] != 'A' || sent[i + 1] != '2' || sent[i + 2] != type)
            continue;
        if ((sent[i + 4] | (sent[i + 5] << 8)) != seq)
            continue;
        n = sent[i + 6] | (sent[i + 7] << 8);
        if (i + 10 + n > sent_len)
            return false;
        c = crc16_plain(sent + i, 8 + n);
        if (sent[i + 8 + n] == (uint8_t)c && sent[i + 9 + n] == (uint8_t)(c >> 8)) {
            *body = sent + i + 8;
            *blen = n;
            return true;
        }
    }
    return false;
}

int main(int argc, char **argv)
{
    static uint8_t image[16384];
    const uint8_t *body;
    unsigned blen = 0, i;
    FILE *f;
    size_t n;
    unsigned long long limit;

    if (argc < 2 || !(f = fopen(argv[1], "rb")))
        return 2;
    n = fread(image, 1, sizeof image, f);
    fclose(f);
    if (argc > 2 && !strcmp(argv[2], "--absent"))
        mode = 1;
    if (argc > 2 && !strcmp(argv[2], "--w5100"))
        mode = 2;
    memcpy(mem + 0x4000, image, n);
    cpu = vrEmu6502New(CPU_W65C02, rd, wr);
    if (!cpu)
        return 2;
    /* a2pxe/a2bench enter a payload at $4000 with X = the boot slot * 16 (slot 5 here) */
    mem[0x300] = 0xA2;
    mem[0x301] = 0x50;
    mem[0x302] = 0x4C;
    mem[0x303] = 0x00;
    mem[0x304] = 0x40;
    vrEmu6502Reset(cpu);
    for (i = 0; i < 8; i++)
        vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300);

    if (mode) {
        run_for(3000000);
        checkf(frames_seen == 0, "no card: payload wrote %u frames, want 0", frames_seen);
        printf("cogs6_test: %d checks, %d failures (mode %d)\n", checks, failures, mode);
        return failures != 0;
    }

    limit = now + 20000000;
    while (now < limit) {
        const uint8_t *b1, *b2;
        unsigned n1, n2;

        run_for(10000);
        if (find_frame(0x21, 7, &b1, &n1) && find_frame(0x23, 8, &b2, &n2))
            break;
    }
    checkf(ping_seen == 1, "guest PINGed once (%u)", ping_seen);
    checkf(connected && connect_len == 9 && connect_pl[0] == 0 && connect_pl[1] == 0 &&
           connect_pl[2] == 0x19 && connect_pl[3] == 0x68 && connect_pl[4] == 4 &&
           connect_pl[5] == 10 && connect_pl[6] == 42 && connect_pl[7] == 0 && connect_pl[8] == 1,
           "CONNECT sock0 port 6504 to 10.42.0.1 (len %u)", connect_len);
    checkf(find_frame(0x21, 7, &body, &blen) && blen == 2 && !memcmp(body, "hi", 2),
           "BR_PONG seq 7 echoes the PING body (len %u)", blen);
    checkf(find_frame(0x23, 8, &body, &blen) && blen >= 6 && body[1] == 3 && (body[2] & 32) &&
           body[4] == 6,
           "BR_INFO seq 8: transport 3, CAP_COGS, slot 6 (len %u)", blen);
    checkf(sync_reg >= 2, "resync flushed both FIFOs (SYNC moved %u times)", sync_reg);
    (void)close_seen;
    printf("cogs6_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
