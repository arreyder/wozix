/* a2flash on a W65C02 with a W5100 in slot 3 (socket 1) and a SmartPort in slot 5, both
 * modelled here, and a host that speaks the protocol and can damage, drop, repeat and reorder.
 *
 * Time is in CPU cycles: a datagram arrives after the host's latency and its time on a 10 Mbit
 * wire, while the CPU runs on, so what the early ACK overlaps is measured, not assumed. A
 * SmartPort block costs SP_BLOCK_CYCLES (an assumption: the card's firmware and its SD card are
 * not modelled).
 *
 * usage: a2flash_test a2flash.bin */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

#define CPU_HZ 1020484.0
#define HOST_LATENCY 1500ull            /* cycles: the host answers in about 1.5 ms */
#define SP_ENTRY 0xC50D
#define COUT_HOOK 0x0330                /* where CSW points: $FDED is JMP (CSW), as in the ROM */

static uint8_t mem[65536];
static VrEmu6502 *cpu;
static unsigned long long now;
static int checks, failures;
static const char *casename = "";

static void checkf(bool ok, const char *fmt, ...) {
    va_list ap;
    checks++;
    if (ok) return;
    failures++;
    if (failures > 30) return;
    fprintf(stderr, "FAIL [%s] ", casename);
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

/* ---- the W5100 ------------------------------------------------------------- */
static uint8_t w[0x8000], wmode, ar0, ar1;
static uint16_t rx_wr, rx_committed;
static unsigned dropped_full, stray_io, socket0_writes;
#define REG16(a) ((uint16_t)(w[a] << 8 | w[(a) + 1]))
static void put16(unsigned a, uint16_t v) { w[a] = (uint8_t)(v >> 8); w[a + 1] = (uint8_t)v; }

/* what the Apple sent */
static uint8_t out[2100];
static unsigned out_len, sends;

static void w_command(uint8_t c) {
    if (c == 0x01) w[0x503] = (w[0x500] & 15) == 2 ? 0x22 : 0;
    else if (c == 0x10) w[0x503] = 0;
    else if (c == 0x20) {
        uint16_t from = REG16(0x522), to = REG16(0x524);
        out_len = (uint16_t)(to - from);
        for (unsigned i = 0; i < out_len && i < sizeof out; i++) out[i] = w[0x4800 + ((from + i) & 0x7FF)];
        put16(0x522, to);
        w[0x502] |= 0x10;
        sends++;
    } else if (c == 0x40) rx_committed = REG16(0x528);
    w[0x501] = 0;
}
static uint8_t w_read(unsigned at) {
    if (at == 0x526 || at == 0x527) {
        uint16_t n = (uint16_t)(rx_wr - rx_committed);
        return (uint8_t)(at == 0x526 ? n >> 8 : n);
    }
    return w[at];
}
static void w_write(unsigned at, uint8_t v) {
    if (at >= 0x400 && at < 0x500) socket0_writes++;
    if ((at >= 0x4000 && at < 0x4800) || (at >= 0x6000 && at < 0x6800)) socket0_writes++;
    if (at == 0x502) { w[at] &= (uint8_t)~v; return; }
    w[at] = v;
    if (at == 0x501) w_command(v);
}
static uint8_t w_port(unsigned reg, bool writing, uint8_t v) {
    unsigned at = ((unsigned)(ar0 << 8 | ar1)) & 0x7FFF;
    uint8_t got = 0;
    if (reg == 4) { if (writing) wmode = v; return wmode; }
    if (reg == 5) { if (writing) ar0 = v; return ar0; }
    if (reg == 6) { if (writing) ar1 = v; return ar1; }
    if (writing) w_write(at, v); else got = w_read(at);
    if (wmode & 2) { at = (at + 1) & 0x7FFF; ar0 = (uint8_t)(at >> 8); ar1 = (uint8_t)at; }
    return got;
}

/* ---- the wire --------------------------------------------------------------- */
struct gram { unsigned long long due; unsigned n; uint8_t d[1100]; };
static struct gram wire[8];
static unsigned nwire;
static void deliver(const struct gram *g) {
    uint8_t hdr[8] = {10, 42, 0, 1, 0xC3, 0x50, (uint8_t)(g->n >> 8), (uint8_t)g->n};
    unsigned used = (uint16_t)(rx_wr - rx_committed);
    if (w[0x503] != 0x22 || used + g->n + 8 > 2048) { dropped_full++; return; }
    for (unsigned i = 0; i < 8 + g->n; i++) w[0x6800 + ((rx_wr + i) & 0x7FF)] = i < 8 ? hdr[i] : g->d[i - 8];
    rx_wr = (uint16_t)(rx_wr + 8 + g->n);
    w[0x502] |= 0x04;
}
static void send_gram(const uint8_t *d, unsigned n) {
    struct gram *g = &wire[nwire++];
    memcpy(g->d, d, n);
    g->n = n;
    g->due = now + HOST_LATENCY + (unsigned long long)((n + 66) * 8 / 10e6 * CPU_HZ);
}

/* ---- the SmartPort ---------------------------------------------------------- */
#define UNITS 3
static struct { uint8_t data[1600 * 512]; unsigned blocks; uint8_t status; unsigned writes; } disk[UNITS];
static long fail_block = -1;             /* that block of unit 2 will not write */
static unsigned sp_block_cycles = 6000, sp_bad_call;
static unsigned long long stall;         /* cycles the card keeps the CPU */

static void smartport(void) {
    uint8_t sp = vrEmu6502GetStackPointer(cpu);
    uint16_t ret = (uint16_t)(mem[0x100 + (uint8_t)(sp + 1)] | mem[0x100 + (uint8_t)(sp + 2)] << 8);
    uint8_t cmd = mem[(uint16_t)(ret + 1)];
    uint16_t list = (uint16_t)(mem[(uint16_t)(ret + 2)] | mem[(uint16_t)(ret + 3)] << 8);
    const uint8_t *p = mem + list;
    unsigned unit = p[1], buf = p[2] | p[3] << 8, err = 0;
    long block = p[4] | p[5] << 8 | (long)p[6] << 16;
    ret = (uint16_t)(ret + 3);
    mem[0x100 + (uint8_t)(sp + 1)] = (uint8_t)ret;
    mem[0x100 + (uint8_t)(sp + 2)] = (uint8_t)(ret >> 8);
    if (p[0] != 3) sp_bad_call++;
    if (!unit || unit > UNITS || !disk[unit - 1].blocks) err = 0x28;
    else if (cmd == 0 && p[4] == 0) {
        mem[buf] = disk[unit - 1].status;
        for (int i = 0; i < 3; i++) mem[buf + 1 + i] = (uint8_t)(disk[unit - 1].blocks >> (8 * i));
    } else if (cmd == 2) {
        if (!(disk[unit - 1].status & 0x40) || (disk[unit - 1].status & 0x04)) err = 0x2B;
        else if (block >= (long)disk[unit - 1].blocks) err = 0x2D;
        else if (unit == 2 && block == fail_block) err = 0x27;
        else {
            memcpy(disk[unit - 1].data + block * 512, mem + buf, 512);
            disk[unit - 1].writes++;
            stall += sp_block_cycles;
        }
    } else sp_bad_call++;
    mem[0xC5F0] = (uint8_t)err;
    for (unsigned a = 0x20; a < 0x50; a++) mem[a] = 0xEE;   /* what the lab's test card trashes (sp.S) */
    for (unsigned a = 0x60; a < 0xA0; a++) mem[a] = 0xEE;
}

/* ---- the machine ------------------------------------------------------------ */
static char screen[4096];
static unsigned screen_len;
static uint8_t kbd;

static uint8_t rd(uint16_t a, bool dbg) {
    if (a >= 0xC000 && a < 0xC100) {
        if (dbg) return 0;
        if (a == 0xC000) return kbd;
        if (a == 0xC010) { kbd &= 0x7F; return 0; }
        if (a >= 0xC0B4 && a <= 0xC0B7) return w_port(a & 7, false, 0);
        stray_io++;
        return 0;
    }
    return mem[a];
}
static void wr(uint16_t a, uint8_t v) {
    if (a >= 0xC000 && a < 0xC100) {
        if (a == 0xC010) { kbd &= 0x7F; return; }
        if (a >= 0xC0B4 && a <= 0xC0B7) { w_port(a & 7, true, v); return; }
        stray_io++;
        return;
    }
    if (a >= 0xC100) { stray_io++; return; }
    mem[a] = v;
}
static bool exited;
static void tick(void) {
    uint16_t pc = vrEmu6502GetPC(cpu);
    for (unsigned i = 0; i < nwire; i++)
        if (wire[i].due <= now) {
            deliver(&wire[i]);
            memmove(wire + i, wire + i + 1, (nwire - i - 1) * sizeof *wire);
            nwire--;
            i--;
        }
    if (stall) { stall--; now++; return; }
    if (vrEmu6502GetOpcodeCycle(cpu) == 0) {
        if (pc == SP_ENTRY) smartport();
        if (pc == COUT_HOOK && screen_len < sizeof screen - 1) {
            screen[screen_len++] = (char)(vrEmu6502GetAcc(cpu) & 0x7F);
            screen[screen_len] = 0;
        }
        if (pc == 0x0320) exited = true;
    }
    if (!exited) vrEmu6502Tick(cpu);
    now++;
}

/* ---- the host's side of the protocol ---------------------------------------- */
static uint8_t rep[64];
static unsigned rep_len;

static unsigned make(uint8_t *f, uint8_t type, unsigned seq, const uint8_t *body, unsigned n) {
    uint16_t c;
    f[0] = 'A'; f[1] = 'F'; f[2] = type; f[3] = 0;
    f[4] = (uint8_t)seq; f[5] = (uint8_t)(seq >> 8); f[6] = (uint8_t)n; f[7] = (uint8_t)(n >> 8);
    if (n) memcpy(f + 8, body, n);
    c = crc16(f, 8 + n);
    f[8 + n] = (uint8_t)c; f[9 + n] = (uint8_t)(c >> 8);
    return 10 + n;
}
/* wait for the next thing the Apple sends */
static bool hear(unsigned long long limit) {
    unsigned before = sends;
    unsigned long long end = now + limit;
    while (sends == before && now < end && !exited) tick();
    if (sends == before) return false;
    rep_len = out_len;
    memcpy(rep, out, out_len < sizeof rep ? out_len : sizeof rep);
    checkf(rep_len >= 10 && rep[0] == 'A' && rep[1] == 'F' && (unsigned)(rep[6] | rep[7] << 8) + 10 == rep_len &&
           crc16(rep, rep_len - 2) == (uint16_t)(rep[rep_len - 2] | rep[rep_len - 1] << 8), "a reply that checks");
    return true;
}
#define KIND rep[2]
#define RSEQ (unsigned)(rep[4] | rep[5] << 8)
#define CODE rep[8]
static bool ask(const uint8_t *f, unsigned n) {
    send_gram(f, n);
    return hear(4000000);
}
static bool start(unsigned unit, unsigned flags, unsigned first, unsigned blocks) {
    uint8_t f[32], b[6] = {(uint8_t)unit, (uint8_t)flags, (uint8_t)first, (uint8_t)(first >> 8),
                           (uint8_t)blocks, (uint8_t)(blocks >> 8)};
    return ask(f, make(f, 'S', 0, b, 6));
}
static uint8_t image[1600 * 512];
static unsigned data_frame(uint8_t *f, unsigned seq, unsigned blocks) {
    unsigned left = blocks - seq * 2, n = left > 1 ? 1024 : 512;
    return make(f, 'D', seq, image + seq * 1024, n);
}

/* ---- a case ----------------------------------------------------------------- */
static uint8_t bin[8192];
static size_t bin_len;
static void boot(const char *name) {
    static const uint8_t stub[] = {0x20, 0x03, 0x40, 0x4C, 0x20, 0x03};
    casename = name;
    memset(mem, 0, sizeof mem);
    memcpy(mem + 0x4000, bin, bin_len);
    mem[0xC501] = 0x20; mem[0xC503] = 0x00; mem[0xC505] = 0x03; mem[0xC507] = 0x00; mem[0xC5FF] = 0x0A;
    /* the entry: LDA $C5F0, CMP #1, RTS: A the error, carry set when it is not 0 */
    mem[SP_ENTRY] = 0xAD; mem[SP_ENTRY + 1] = 0xF0; mem[SP_ENTRY + 2] = 0xC5;
    mem[SP_ENTRY + 3] = 0xC9; mem[SP_ENTRY + 4] = 0x01; mem[SP_ENTRY + 5] = 0x60;
    mem[0xFDED] = 0x6C; mem[0xFDEE] = 0x36; mem[0xFDEF] = 0x00;    /* JMP ($0036) */
    mem[0x36] = COUT_HOOK & 0xFF; mem[0x37] = COUT_HOOK >> 8; mem[COUT_HOOK] = 0x60;
    for (unsigned a = 0x20; a < 0x36; a++) mem[a] = (uint8_t)(a + 0x55);   /* the screen's */
    memcpy(mem + 0x380, "A2PX\x03", 5);
    memcpy(mem + 0x300, stub, sizeof stub);
    memset(w, 0, sizeof w);
    w[0x17] = 0x07; w[0x18] = 0xD0; w[0x19] = 0x08; w[0x1A] = w[0x1B] = 0x55; w[0x520] = 0x08;
    /* the pointers run free in the chip: begin near the end of the ring and of 16 bits */
    put16(0x522, 0xFFF0); put16(0x524, 0xFFF0);
    rx_wr = rx_committed = 0xF7F5; put16(0x528, rx_committed);
    wmode = 0; nwire = 0; sends = 0; out_len = 0; screen_len = 0; screen[0] = 0; kbd = 0;
    dropped_full = stray_io = socket0_writes = sp_bad_call = 0; fail_block = -1; stall = 0; exited = false;
    for (int u = 0; u < UNITS; u++) { memset(disk[u].data, 0xE0 + u, sizeof disk[u].data); disk[u].writes = 0; }
    disk[0].blocks = 280; disk[0].status = 0xF8;       /* what booted the machine */
    disk[1].blocks = 1600; disk[1].status = 0xF8;      /* the target */
    disk[2].blocks = 0; disk[2].status = 0;
    vrEmu6502Reset(cpu);
    for (int i = 0; i < 8; i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300);
    now = 0;
    while (!strstr(screen, "6504\r") && !exited && now < 2000000) tick();
}
static bool finished_with(int status) {
    unsigned long long end = now + 120000000ull;
    while (!exited && now < end) tick();
    return exited && vrEmu6502GetAcc(cpu) == status;
}
static void fill_image(unsigned seed) {
    for (unsigned i = 0; i < sizeof image; i++) image[i] = (uint8_t)(i * 13 + (i >> 9) * 7 + (i >> 16) + seed);
}
/* a whole transfer; returns cycles from the START answer to the FINISH answer */
static unsigned long long flash_all(unsigned unit, unsigned flags, unsigned first, unsigned blocks) {
    uint8_t f[1100];
    unsigned seq, npk = (blocks + 1) / 2;
    unsigned long long began;
    checkf(start(unit, flags, first, blocks) && KIND == 'A', "START accepted (%c %u)", KIND, CODE);
    began = now;
    for (seq = 0; seq < npk; seq++)
        if (!(ask(f, data_frame(f, seq, blocks)) && KIND == 'A' && RSEQ == seq)) {
            checkf(false, "DATA %u acknowledged (%c seq %u code %u)", seq, KIND, RSEQ, CODE);
            return 0;
        }
    checkf(ask(f, make(f, 'F', npk, NULL, 0)) && KIND == 'A' && (unsigned)(rep[9] | rep[10] << 8) == blocks,
           "FINISH: %u blocks written", blocks);
    return now - began;
}
static void expect_screen_state(void) {
    unsigned a;
    checkf(mem[0x36] == (COUT_HOOK & 0xFF) && mem[0x37] == COUT_HOOK >> 8, "CSW as it was (%02X%02X)", mem[0x37], mem[0x36]);
    for (a = 0x20; a < 0x36 && mem[a] == (uint8_t)(a + 0x55); a++) {}
    checkf(a == 0x36, "$20-$39 given back (first changed $%02X)", a);
}
static void expect_disk(unsigned unit, unsigned first, unsigned blocks) {
    unsigned b;
    const uint8_t *d = disk[unit - 1].data;
    checkf(!memcmp(d + first * 512, image, blocks * 512), "unit %u holds the image from block %u", unit, first);
    for (b = 0; b < disk[unit - 1].blocks * 512; b++)
        if ((b < first * 512 || b >= (first + blocks) * 512) && d[b] != 0xE0 + unit - 1) break;
    checkf(b == disk[unit - 1].blocks * 512, "unit %u: nothing outside the image written (byte %u)", unit, b);
    for (unsigned u = 1; u <= 2; u++)
        if (u != unit) checkf(disk[u - 1].writes == 0, "unit %u written", u);
    checkf(socket0_writes == 0, "socket 0 and its buffers untouched (%u)", socket0_writes);
    checkf(stray_io == 0 && sp_bad_call == 0, "no other I/O (%u), no malformed SmartPort call (%u)", stray_io, sp_bad_call);
}

int main(int argc, char **argv) {
    FILE *f;
    uint8_t fr[1100];
    unsigned i;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    bin_len = fread(bin, 1, sizeof bin, f);
    fclose(f);
    cpu = vrEmu6502New(CPU_W65C02, rd, wr);
    if (!cpu) return 2;

    /* ---- whole transfers, both block counts' parity, the ends of the unit ---- */
    static const struct { unsigned first, blocks; } runs[] = {{0, 1}, {0, 2}, {0, 3}, {5, 7}, {0, 64}, {100, 129}, {1599, 1}, {1300, 300}};
    for (i = 0; i < sizeof runs / sizeof *runs; i++) {
        boot("whole");
        fill_image(i);
        checkf(strstr(screen, "LISTENING ON 6504") != NULL, "listening ('%s')", screen);
        flash_all(2, 0, runs[i].first, runs[i].blocks);
        expect_disk(2, runs[i].first, runs[i].blocks);
        checkf(rep[0] == 'A' && finished_with(0), "returns 0 after a quiet moment");
        expect_screen_state();
        checkf(strstr(screen, "WRITTEN") && strstr(screen, "END 0"), "says what happened ('%s')", screen);
        checkf(dropped_full == 0, "no datagram found the ring full (%u)", dropped_full);
    }

    /* ---- damage, loss, order ---- */
    boot("crc"); fill_image(20);
    checkf(start(2, 0, 0, 10) && KIND == 'A', "START");
    for (i = 0; i < 5; i++) {
        unsigned n = data_frame(fr, i, 10);
        if (i == 2) {
            fr[8 + 700] ^= 0x10;
            checkf(ask(fr, n) && KIND == 'E' && CODE == 7 && RSEQ == 2, "a flipped bit: E CRC (%c %u)", KIND, CODE);
            checkf(disk[1].writes == 4, "and nothing of it written (%u)", disk[1].writes);
            n = data_frame(fr, i, 10);
        }
        checkf(ask(fr, n) && KIND == 'A' && RSEQ == i, "DATA %u", i);
    }
    checkf(ask(fr, make(fr, 'F', 5, NULL, 0)) && KIND == 'A', "FINISH");
    expect_disk(2, 0, 10);

    boot("order"); fill_image(21);
    checkf(start(2, 0, 0, 10) && KIND == 'A', "START");
    checkf(start(2, 0, 0, 10) && KIND == 'A', "START again, as after a lost answer");
    checkf(ask(fr, data_frame(fr, 0, 10)) && KIND == 'A', "DATA 0");
    checkf(ask(fr, data_frame(fr, 2, 10)) && KIND == 'E' && CODE == 6 && rep[10] == 1, "ahead: E SEQ, wants 1");
    checkf(ask(fr, data_frame(fr, 1, 10)) && KIND == 'A' && RSEQ == 1, "DATA 1");
    checkf(ask(fr, data_frame(fr, 1, 10)) && KIND == 'A' && RSEQ == 1, "DATA 1 again: acknowledged, not rewritten");
    checkf(ask(fr, data_frame(fr, 0, 10)) && KIND == 'A' && RSEQ == 0, "DATA 0 again");
    checkf(ask(fr, make(fr, 'F', 5, NULL, 0)) && KIND == 'E' && CODE == 6, "FINISH too soon");
    for (i = 2; i < 5; i++) checkf(ask(fr, data_frame(fr, i, 10)) && KIND == 'A', "DATA %u", i);
    checkf(ask(fr, make(fr, 'F', 5, NULL, 0)) && KIND == 'A', "FINISH");
    checkf(disk[1].writes == 10, "every block written once (%u)", disk[1].writes);
    checkf(ask(fr, make(fr, 'F', 5, NULL, 0)) && KIND == 'A' && rep[9] == 10, "FINISH again: answered again");
    expect_disk(2, 0, 10);

    boot("junk"); fill_image(22);
    { uint8_t junk[40]; memset(junk, 'x', sizeof junk); send_gram(junk, 3); hear(200000);
      send_gram(junk, 40); hear(200000);
      memcpy(junk, "AF", 2); junk[6] = 200; send_gram(junk, 40); hear(200000); }
    checkf(!exited && sends == 0, "datagrams that are not frames are passed over (%u answers)", sends);
    checkf(ask(fr, make(fr, 'D', 0, image, 1024)) && KIND == 'E' && CODE == 9, "DATA before START: E STATE");
    checkf(ask(fr, make(fr, 'F', 0, NULL, 0)) && KIND == 'E' && CODE == 9, "FINISH before START: E STATE");
    { uint8_t b[5] = {2, 0, 0, 0, 1}; checkf(ask(fr, make(fr, 'S', 0, b, 5)) && KIND == 'E' && CODE == 1, "a short START"); }
    checkf(start(2, 0, 0, 4) && KIND == 'A', "START");
    checkf(ask(fr, make(fr, 'D', 0, image, 512)) && KIND == 'E' && CODE == 1, "512 bytes where 1,024 are due");
    flash_all(2, 0, 0, 4);
    expect_disk(2, 0, 4);

    /* ---- what must not be written ---- */
    static const struct { const char *name; unsigned unit, flags, first, blocks, code; } no[] = {
        {"unit-0", 0, 0, 0, 1, 2}, {"unit-0-allowed", 0, 1, 0, 1, 2}, {"unit-1", 1, 0, 0, 1, 2},
        {"unit-1-nocrc", 1, 2, 0, 1, 2}, {"no-unit", 3, 0, 0, 1, 3}, {"no-unit-9", 9, 0, 0, 1, 3},
        {"no-blocks", 2, 0, 0, 0, 4}, {"too-long", 2, 0, 0, 1601, 4}, {"past-end", 2, 0, 1600, 1, 4},
        {"straddles", 2, 0, 1599, 2, 4}, {"wraps", 2, 0, 65535, 2, 4}};
    for (i = 0; i < sizeof no / sizeof *no; i++) {
        boot(no[i].name);
        checkf(start(no[i].unit, no[i].flags, no[i].first, no[i].blocks) && KIND == 'E' && CODE == no[i].code,
               "refused with %u (%c %u)", no[i].code, KIND, CODE);
        checkf(ask(fr, make(fr, 'D', 0, image, 1024)) && KIND == 'E' && CODE == 9, "and takes no data");
        checkf(!disk[0].writes && !disk[1].writes, "nothing written");
    }
    boot("protected"); disk[1].status = 0xFC;
    checkf(start(2, 0, 0, 4) && KIND == 'E' && CODE == 8, "write protected (%u)", CODE);
    boot("read-only"); disk[1].status = 0xB0;
    checkf(start(2, 0, 0, 4) && KIND == 'E' && CODE == 8, "writing not allowed (%u)", CODE);

    boot("unit-1-allowed"); fill_image(23);
    flash_all(1, 1, 0, 20);
    expect_disk(1, 0, 20);

    boot("write-error"); fill_image(24); fail_block = 5;
    checkf(start(2, 0, 0, 10) && KIND == 'A', "START");
    for (i = 0; i < 3; i++) checkf(ask(fr, data_frame(fr, i, 10)) && KIND == 'A', "DATA %u", i);
    checkf(ask(fr, data_frame(fr, 3, 10)) && KIND == 'E' && CODE == 5 && rep[9] == 0x27,
           "block 5 failed: the next answer says so with the card's code (%c %u %02x)", KIND, CODE, rep[9]);
    checkf(ask(fr, make(fr, 'F', 5, NULL, 0)) && KIND == 'E' && CODE == 5, "and FINISH does not call it written");
    checkf(finished_with(6), "exit status: a block would not write");
    expect_screen_state();

    /* the last datagram's write fails after its ACK: FINISH must say so */
    boot("write-error-last"); fill_image(25); fail_block = 3;
    checkf(start(2, 0, 0, 4) && KIND == 'A', "START");
    for (i = 0; i < 2; i++) checkf(ask(fr, data_frame(fr, i, 4)) && KIND == 'A', "DATA %u", i);
    checkf(ask(fr, make(fr, 'F', 2, NULL, 0)) && KIND == 'E' && CODE == 5, "FINISH reports it");

    /* ---- leaving ---- */
    boot("esc"); kbd = 0x9B;
    checkf(finished_with(5), "Esc: status 5");
    boot("silence");
    { bool four = finished_with(4);
      checkf(four && now > 40000000ull && now < 90000000ull, "no host: status %u after %.1f s, screen '%s'",
             vrEmu6502GetAcc(cpu), now / CPU_HZ, screen); }
    boot("abandoned"); fill_image(26);
    checkf(start(2, 0, 0, 10) && ask(fr, data_frame(fr, 0, 10)), "one datagram");
    checkf(finished_with(4), "a host that stops: status 4, not success");
    boot("no-smartport"); casename = "no-smartport";
    mem[0xC505] = 0; vrEmu6502Reset(cpu); for (i = 0; i < 8; i++) vrEmu6502Tick(cpu); vrEmu6502SetPC(cpu, 0x300);
    exited = false; screen_len = 0;
    checkf(finished_with(1), "no SmartPort: status 1");
    boot("no-w5100"); w[0x18] = 0; vrEmu6502Reset(cpu); for (i = 0; i < 8; i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300); exited = false;
    checkf(finished_with(2), "no W5100: status 2");

    /* ---- speed: 512 KiB ---- */
    for (i = 0; i < 6; i++) {
        static const unsigned cost[] = {3000, 6000, 12000};
        unsigned long long t;
        unsigned nocrc = i >= 3;
        sp_block_cycles = cost[i % 3];
        boot("speed");
        fill_image(30);
        t = flash_all(2, nocrc ? 2 : 0, 0, 1024);
        expect_disk(2, 0, 1024);
        printf("a2flash: %s, %5u cycles a block in the card: %.1f KB/s\n",
               nocrc ? "UDP checksum only" : "CRC-16 checked    ", sp_block_cycles, 512.0 / (t / CPU_HZ));
    }

    printf("a2flash: %d checks, %d failed\n", checks, failures);
    vrEmu6502Destroy(cpu);
    return failures ? 1 : 0;
}
