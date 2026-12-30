/* a2bench on a W65C02 with a model of the slot 2 SY6551 at 9,600 baud (A2-958, A2-1301).
 *
 * A byte arrives every 531.5 cycles and the receiver holds one: a byte that completes while the
 * last is still unread is lost (overrun), as on the real card. The host here sends each request
 * the moment the last byte of the answer before it has arrived, unpaced, and repeats one that is
 * not answered, as tools/a2benchctl.py does.
 *
 * usage: ssc_burst_test a2bench.bin [--expect-overruns]
 * (--expect-overruns: the unfixed payload, to show that the model catches what the card did) */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

#define CHAR_TENTHS 10630u              /* one character at 9,600 8N1, tenths of a cycle */
#define FRAME_CYCLES 17030u             /* one video frame */

static uint8_t mem[65536], text2[0x400];
static VrEmu6502 *cpu;
static unsigned long long now;
static int checks, failures;

static void checkf(bool ok, const char *fmt, ...) {
    va_list ap;
    checks++;
    if (ok) return;
    failures++;
    if (failures > 30) return;
    fprintf(stderr, "FAIL ");
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}

static uint16_t crc16(const uint8_t *p, unsigned n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= (uint16_t)(*p++ << 8);
        for (int i = 0; i < 8; i++) c = (uint16_t)(c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1);
    }
    return c;
}

/* ---- the 6551 -------------------------------------------------------------- */
static uint8_t ctl, cmdreg, rdr, txb;
static bool rdrf, ovr, tdre = true;
static uint8_t line[1 << 16];
static unsigned long long due[1 << 16], line_free, tx_done;
static unsigned head, tail, overruns, lost_tx;
static unsigned gap_every;              /* 0: none; else about one byte in this many comes late */
static uint32_t rnd = 958;

static void to_apple(const uint8_t *p, unsigned n, unsigned long long after) {
    unsigned long long t = (now + after) * 10;
    if (t < line_free) t = line_free;
    while (n--) {
        t += CHAR_TENTHS;
        rnd = rnd * 1103515245u + 12345u;
        if (gap_every && (rnd >> 16) % gap_every == 0)          /* a USB adapter's pause */
            t += 10ull * (300 + (rnd >> 8) % 9000);
        line[tail % sizeof line] = *p++;
        due[tail % sizeof line] = t;
        tail++;
    }
    line_free = t;
}

/* ---- the host -------------------------------------------------------------- */
static uint8_t req[600], ans[600];
static unsigned req_len, ans_len, want_type, seqno, retries, answered;

static bool waiting;

static void from_apple(uint8_t b) {
    if (ans_len == 0 && b != 'A') return;
    if (ans_len == 1 && b != '2') { ans_len = 0; return; }
    ans[ans_len++] = b;
    if (ans_len >= 8) {
        unsigned n = ans[6] | ans[7] << 8;
        if (n > 300) { ans_len = 0; return; }
        if (ans_len == 10 + n) {
            uint16_t c = crc16(ans, 8 + n);
            if (ans[8 + n] == (uint8_t)c && ans[9 + n] == (uint8_t)(c >> 8) &&
                (unsigned)(ans[4] | ans[5] << 8) == seqno && ans[2] == want_type) {
                waiting = false;
                answered++;
            }
            ans_len = 0;
        }
    }
}
static void acia_tick(void) {
    while (head != tail && due[head % sizeof line] <= now * 10) {
        uint8_t b = line[head % sizeof line];
        head++;
        if (ctl != 0x1E || cmdreg != 0x01) continue;
        if (rdrf) { overruns++; ovr = true; continue; }
        rdr = b; rdrf = true;
    }
    if (!tdre && tx_done <= now * 10) { tdre = true; from_apple(txb); }
}

/* ---- the machine ----------------------------------------------------------- */
static bool store80, page2;

static uint8_t *cell(uint16_t a) {
    if (store80 && page2 && a >= 0x400 && a < 0x800) return &text2[a - 0x400];
    return &mem[a];
}
static void softswitch(uint16_t a, bool writing) {
    if (a == 0xC000 && writing) store80 = false;
    if (a == 0xC001 && writing) store80 = true;
    if (a == 0xC054) page2 = false;
    if (a == 0xC055) page2 = true;
}
static uint8_t rd(uint16_t a, bool dbg) {
    if (a >= 0xC000 && a < 0xC100) {
        if (dbg) return 0;
        if (a == 0xC019) return (now % FRAME_CYCLES) < 4550 ? 0x00 : 0x80;
        if (a == 0xC0A8) { rdrf = false; ovr = false; return rdr; }
        if (a == 0xC0A9) return (uint8_t)((tdre ? 0x10 : 0) | (rdrf ? 0x08 : 0) | (ovr ? 0x04 : 0));
        if (a == 0xC0AA) return cmdreg;
        if (a == 0xC0AB) return ctl;
        softswitch(a, false);
        return 0;
    }
    return *cell(a);
}
static void wr(uint16_t a, uint8_t v) {
    if (a >= 0xC000 && a < 0xC100) {
        if (a == 0xC0A8) {
            if (!tdre) lost_tx++;
            txb = v; tdre = false; tx_done = now * 10 + CHAR_TENTHS;
        } else if (a == 0xC0A9) { cmdreg &= 0xE0; }
        else if (a == 0xC0AA) cmdreg = v;
        else if (a == 0xC0AB) ctl = v;
        else softswitch(a, true);
        return;
    }
    if (a >= 0xC100) return;
    *cell(a) = v;
}
static void run_for(unsigned long long cycles) {
    while (cycles--) {
        acia_tick();
        vrEmu6502Tick(cpu);
        now++;
    }
}

/* One request, sent `after` cycles from now; repeated until answered. */
static bool ask(uint8_t type, const uint8_t *body, unsigned n, unsigned after) {
    uint16_t c;
    int attempt;
    seqno = (seqno + 1) & 0xFFFF;
    req[0] = 'A'; req[1] = '2'; req[2] = type; req[3] = 0;
    req[4] = (uint8_t)seqno; req[5] = (uint8_t)(seqno >> 8);
    req[6] = (uint8_t)n; req[7] = (uint8_t)(n >> 8);
    memcpy(req + 8, body, n);
    c = crc16(req, 8 + n);
    req[8 + n] = (uint8_t)c; req[9 + n] = (uint8_t)(c >> 8);
    req_len = 10 + n;
    want_type = type + 1;
    for (attempt = 0; attempt < 6; attempt++) {
        unsigned long long limit;
        waiting = true;
        ans_len = 0;
        if (attempt) retries++;
        to_apple(req, req_len, after);
        limit = now + 1500000;          /* about 1.5 s, past a2bench's half-frame timeout */
        while (waiting && now < limit) run_for(1);
        if (!waiting) return true;
    }
    return false;
}

int main(int argc, char **argv) {
    static const unsigned turn[] = {0, 40, 200, 700, 1500, 4000, 12000, 40000};
    bool expect = argc > 2 && !strcmp(argv[2], "--expect-overruns");
    static uint8_t image[32768], body[300];
    FILE *f;
    size_t n;
    unsigned i, t, total = 0, failed = 0;
    if (argc < 2 || !(f = fopen(argv[1], "rb"))) return 2;
    n = fread(image, 1, sizeof image, f);
    fclose(f);
    memcpy(mem + 0x4000, image, n);
    mem[0xC205] = 0x38; mem[0xC207] = 0x18; mem[0xC20B] = 0x01; mem[0xC20C] = 0x31;
    mem[0xFBB3] = 0x06; mem[0xFBC0] = 0xE0;
    cpu = vrEmu6502New(CPU_W65C02, rd, wr);
    if (!cpu) return 2;
    /* as a2pxe enters a payload: at $4000 with X = the boot slot * 16 */
    mem[0x300] = 0xA2; mem[0x301] = 0x50; mem[0x302] = 0x4C; mem[0x303] = 0x00; mem[0x304] = 0x40;
    vrEmu6502Reset(cpu);
    for (i = 0; i < 8; i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300);
    while (now < 8000000 && !(ctl == 0x1E && cmdreg == 0x01)) run_for(1000);   /* up to the SSC set-up ... */
    run_for(2000000);                   /* ... and the screen painted, the loop running */
    checkf(ctl == 0x1E && cmdreg == 0x01, "a2bench set the 6551 to 9,600 (%02x %02x)", ctl, cmdreg);
    for (i = 0; i < 256; i++) mem[0x2000 + i] = (uint8_t)(i * 37 + 11);

    for (t = 0; t < sizeof turn / sizeof *turn; t++) {
        unsigned r;
        for (r = 0; r < 12; r++) {
            bool ok = true;
            unsigned len = (unsigned[]){0, 1, 7, 16, 40, 64}[r % 6];
            for (i = 0; i < len; i++) body[i] = (uint8_t)(i * 5 + r);
            ok = ask(0x20, body, len, turn[t]);                       /* PING */
            checkf(ok && !memcmp(ans + 8, body, len), "ping %u, turnaround %u", len, turn[t]);
            total++; failed += !ok;
            /* POKE 251 bytes to $3000: the longest frame there is */
            body[0] = 0; body[1] = 0; body[2] = 0x00; body[3] = 0x30;
            for (i = 0; i < 251; i++) body[4 + i] = (uint8_t)(i + r + t);
            ok = ask(0x26, body, 255, turn[t]);
            checkf(ok && !memcmp(mem + 0x3000, body + 4, 251), "poke, turnaround %u", turn[t]);
            total++; failed += !ok;
            /* PEEK 255 bytes back */
            body[0] = 0; body[1] = 0x00; body[2] = 0x20; body[3] = 255; body[4] = 0;
            ok = ask(0x24, body, 5, turn[t]);
            checkf(ok && !memcmp(ans + 8 + 7, mem + 0x2000, 255), "peek, turnaround %u", turn[t]);
            total++; failed += !ok;
            ok = ask(0x22, body, 0, turn[t]);                         /* INFO */
            checkf(ok, "info, turnaround %u", turn[t]);
            total++; failed += !ok;
        }
    }
    /* bytes that come late inside a frame: a pause longer than the quiet that ends a run */
    for (gap_every = 40; gap_every >= 3; gap_every /= 3)
        for (i = 0; i < 40; i++) {
            bool ok;
            unsigned len = (i * 7) % 65, k;
            for (k = 0; k < len; k++) body[k] = (uint8_t)(k + i);
            ok = ask(0x20, body, len, 0);
            checkf(ok && !memcmp(ans + 8, body, len), "ping with gaps, one byte in %u late", gap_every);
            total++; failed += !ok;
        }
    gap_every = 0;
    /* noise ahead of a frame */
    for (i = 0; i < 20; i++) {
        static const uint8_t junk[] = {0x00, 0x41, 0x32, 0x99, 0x41};
        to_apple(junk, 1 + i % sizeof junk, 0);
        checkf(ask(0x22, body, 0, 0), "info after %u bytes of noise", 1 + i % 5);
        total++;
    }
    printf("ssc burst: %u requests, %u answered, %u repeats, %u overruns, %u lost in transmit\n",
           total, answered, retries, overruns, lost_tx);
    if (expect) {
        /* the model has to catch the fault, or the fixed payload's zero means nothing */
        printf("ssc burst: the unfixed payload %s\n", overruns && retries ? "overruns, as on the card"
                                                                           : "did NOT overrun");
        return overruns && retries ? 0 : 1;
    }
    checkf(overruns == 0, "%u overruns", overruns);
    checkf(retries == 0 && failed == 0, "%u repeats, %u unanswered", retries, failed);
    checkf(lost_tx == 0, "%u bytes written over in the transmitter", lost_tx);
    printf("ssc burst: %d checks, %d failed\n", checks, failures);
    vrEmu6502Destroy(cpu);
    return failures ? 1 : 0;
}
