/* Run the linked LC CoGS driver on a W65C02 against a mock A2CoGS: sixteen registers, two
 * FIFOs, a frame parser, deferred and trickled replies, events, errors and the buses that
 * look like a card and are not. The model is the Technical Reference's register map; it
 * answers opcode $30 with the payload it was sent (a stand-in for a round trip, not SHA-256),
 * $71 with as many bytes as it is asked for and $20 with DATA and HTTP_DONE events. */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vrEmu6502.h"

#define BASE 0xF000
#define RXSIZE 65536
#ifndef ECHO_MAX
#define ECHO_MAX 52000
#endif

static uint8_t ram[65536];
static VrEmu6502 *cpu;
static int checks, failures;
static uint16_t g_init, g_entry, g_mb;

/* ---- the card ------------------------------------------------------------- */
static int card_slot;                    /* 0: none */
static uint8_t rxq[RXSIZE];
static unsigned rx_head, rx_tail, rx_vis;  /* popped, pushed, visible */
static uint8_t txf[4200];
static unsigned txn;
static uint8_t latched_hi, sync_val, version_reg = 4;
static uint8_t fw_major = 1, fw_minor = 36;
static int flaky_reg;                    /* 0: none; 1, 5 or 6: it changes after flaky_after reads */
static unsigned flaky_after;
static unsigned long long now;
static unsigned trickle_every, trickle_bytes;  /* 0: everything is visible at once */
static bool mute, tx_full, events_first, sync_dead;
static unsigned sync_delay, sync_due;
/* what must not happen */
static unsigned empty_pops, pops, pushes, ctrl_writes, c3_access, bad_reg;
static unsigned reads_at[8][16], writes_at[8][16];
/* a bus with no CoGS on it: floating (random), or stuck at one value */
static int bus_mode;                     /* 0 nothing answers ($00), 1 random, 2 constant */
static uint8_t bus_value;
static uint32_t lfsr = 0x1234567u;
static unsigned inject_at;

static void checkf(bool ok, const char *fmt, ...) {
    va_list ap;
    checks++;
    if (ok) return;
    failures++;
    if (failures > 40) return;
    fprintf(stderr, "FAIL ");
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr);
}
static void push(uint8_t b) { rxq[rx_tail % RXSIZE] = b; rx_tail++; }
/* byte i of a pattern: no two pages alike, so a byte from the wrong page shows */
static uint8_t pattern(unsigned i, unsigned seed) { return (uint8_t)(i * 31 + (i >> 8) * 13 + seed * 7 + 1); }
static void frame(uint8_t op, const uint8_t *p, unsigned n) {
    push(op); push((uint8_t)n); push((uint8_t)(n >> 8));
    for (unsigned i = 0; i < n; i++) push(p ? p[i] : pattern(i, 5));
}
static void events(void) {
    static const uint8_t wifi[] = {2}, sockerr[] = {2, 9, 0};
    frame(0x94, wifi, 1);
    frame(0x93, sockerr, 3);
    frame(0x96, NULL, 1500);
}
static void dispatch(void) {
    uint8_t op = txf[0];
    unsigned n = txf[1] | txf[2] << 8;
    const uint8_t *p = txf + 3;
    if (mute) return;
    if (events_first) events();
    if (op == 0x00 && n == 0) {
        const uint8_t pong[] = {fw_major, fw_minor, 4, 0xFF};
        frame(0x80, pong, 4);
    } else if (op == 0x30) {
        frame(0xB0, p, n);
    } else if (op == 0x71 && n == 2) {
        frame(0xF1, NULL, p[0] | p[1] << 8);
    } else if (op == 0x20) {
        static const uint8_t data[] = {0, 'h', 'i'}, done[] = {0, 200, 0, 2, 0, 0, 0};
        frame(0x91, data, 3);
        frame(0x95, done, 7);
    } else {
        static const uint8_t err[] = {0xFF, 11, 4, 'n', 'o', 'p', 'e'};
        frame(0x93, err, 7);
    }
}
static void card_tick(void) {
    now++;
    if (!trickle_every) rx_vis = rx_tail;
    else if (now % trickle_every == 0) {
        rx_vis += trickle_bytes;
        if ((int)(rx_vis - rx_tail) > 0) rx_vis = rx_tail;
    }
    if (sync_due && now >= sync_due) { sync_val++; sync_due = 0; }
}
static uint8_t card_read(unsigned reg) {
    unsigned avail = rx_vis - rx_head;
    switch (reg) {
    case 0:
        if (!avail) { empty_pops++; return 0; }
        pops++;
        return rxq[rx_head++ % RXSIZE];
    case 1: return (uint8_t)((avail ? 0x80 : 0) | (tx_full ? 0 : 0x40) | 0x10);
    case 2: latched_hi = (uint8_t)(avail >> 8); return (uint8_t)avail;
    case 3: return latched_hi;
    case 4: return 0;                                  /* LINKQ */
    case 5: return 0xA2;
    case 6: return version_reg;
    case 7: return avail >= 512 ? 0xFF : 0;
    case 0xA: return sync_val;
    default: bad_reg++; return 0;
    }
}
static void card_write(unsigned reg, uint8_t v) {
    if (reg == 0) {
        pushes++;
        if (tx_full) return;
        if (txn < sizeof txf) txf[txn++] = v;
        if (txn >= 3 && txn == 3u + (txf[1] | txf[2] << 8)) { dispatch(); txn = 0; }
    } else if (reg == 4) {
        ctrl_writes++;
        if (v & 0x08) { txn = 0; if (!sync_dead) sync_due = (unsigned)now + sync_delay + 1; }
        if (v & 0x04) rx_head = rx_vis = rx_tail;
    } else bad_reg++;
}
static uint8_t readmem(uint16_t a, bool dbg) {
    unsigned slot, reg;
    if (!dbg && a >= 0xC300 && a < 0xC400) c3_access++;
    if (a < 0xC090 || a >= 0xC100 || dbg) return ram[a];
    slot = (a - 0xC080) >> 4; reg = a & 15;
    reads_at[slot][reg]++;
    if ((int)slot == card_slot) return card_read(reg);
    if (flaky_reg && slot == 3 && (reg == 1 || reg == 5 || reg == 6)) {
        bool gone = reads_at[slot][flaky_reg] > flaky_after;
        if (reg == 5) return flaky_reg == 5 && gone ? 0xA3 : 0xA2;
        if (reg == 6) return flaky_reg == 6 && gone ? 5 : 4;
        return flaky_reg == 1 && reads_at[slot][1] > flaky_after ? 0xFF : 0x50;
    }
    if (bus_mode == 2) return bus_value;
    if (bus_mode == 1) { lfsr ^= lfsr << 13; lfsr ^= lfsr >> 17; lfsr ^= lfsr << 5; return (uint8_t)lfsr; }
    return 0;
}
static void writemem(uint16_t a, uint8_t v) {
    unsigned slot, reg;
    if (a < 0xC090 || a >= 0xC100) { ram[a] = v; return; }
    slot = (a - 0xC080) >> 4; reg = a & 15;
    writes_at[slot][reg]++;
    if ((int)slot == card_slot) card_write(reg, v);
}

/* ---- calling the driver --------------------------------------------------- */
static unsigned long long last_ticks;
static uint8_t last_a, last_x;
static bool decimal_enabled;
static bool call(uint16_t addr, uint8_t op, bool irq_enabled) {
    uint8_t stub[] = {0xA2, 0xF0, 0x9A, irq_enabled ? 0x58 : 0x78,
                      decimal_enabled ? 0xF8 : 0xD8, 0xA9, op, 0x20, (uint8_t)addr, (uint8_t)(addr >> 8),
                      0x4C, 0x20, 0x03};
    static const uint8_t isr[] = {
        0x48, 0xDA, 0x5A,           /* PHA PHX PHY */
        0xE6, 0x70,                 /* INC $70 */
        0xA5, 0x48, 0x48, 0xA9, 0x55, 0x85, 0x48, 0x68, 0x85, 0x48,
        0x7A, 0xFA, 0x68, 0x40};
    unsigned long long ticks = 0;
    memcpy(ram + 0x400, isr, sizeof isr);
    ram[0xFFFE] = 0; ram[0xFFFF] = 4; ram[0x70] = 0;
    memcpy(ram + 0x300, stub, sizeof stub);
    vrEmu6502Reset(cpu);
    for (int i = 0; i < 8; i++) vrEmu6502Tick(cpu);
    vrEmu6502SetPC(cpu, 0x300);
    while (vrEmu6502GetPC(cpu) != 0x320 && ticks++ < 60000000ull) {
        *vrEmu6502Int(cpu) = inject_at && ticks >= inject_at && !ram[0x70] ? IntRequested : IntCleared;
        card_tick();
        vrEmu6502Tick(cpu);
    }
    *vrEmu6502Int(cpu) = IntCleared;
    last_ticks = ticks;
    last_a = vrEmu6502GetAcc(cpu);
    last_x = vrEmu6502GetX(cpu);
    checkf(ticks < 60000000ull, "bounded driver call (op %u)", op);
    checkf(vrEmu6502GetStackPointer(cpu) == 0xF0, "stack restored");
    checkf(!!(vrEmu6502GetStatus(cpu) & FlagI) == !irq_enabled, "interrupt state restored");
    checkf(!!(vrEmu6502GetStatus(cpu) & FlagD) == decimal_enabled, "decimal state restored");
    return !(vrEmu6502GetStatus(cpu) & FlagC);
}

/* ---- the mailbox ---------------------------------------------------------- */
#define MB(n) ram[g_mb + (n)]
static unsigned mb16(int n) { return MB(n) | MB(n + 1) << 8; }
static void mbw(int n, unsigned v) { MB(n) = (uint8_t)v; MB(n + 1) = (uint8_t)(v >> 8); }
enum { M_SLOT = 0, M_REASON, M_VERSION, M_FWMAJ, M_FWMIN, M_PROTO, M_CAPS, M_OP, M_EXPECT,
       M_TXLEN = 9, M_TXBUF = 11, M_RXBUF = 13, M_RXCAP = 15, M_ROP = 17, M_RLEN = 18,
       M_EVENTS = 20, M_BUDGET, M_CARDERR, M_STATUS };
enum { R_ABSENT = 1, R_BADOP, R_BADBUF, R_TXFULL, R_TIMEOUT, R_TRUNC, R_CARD, R_SYNC };
#define TX 0x2000
#define RX 0x4000

static void reset_card(void) {
    rx_head = rx_tail = rx_vis = txn = 0;
    trickle_every = trickle_bytes = 0;
    mute = tx_full = events_first = sync_dead = false;
    sync_delay = 40; sync_due = 0; version_reg = 4;
    empty_pops = pops = pushes = ctrl_writes = c3_access = bad_reg = 0;
    bus_mode = 0; inject_at = 0; flaky_reg = 0; fw_major = 1; fw_minor = 36;
    memset(reads_at, 0, sizeof reads_at); memset(writes_at, 0, sizeof writes_at);
}
static uint8_t image[0x1700];
static size_t image_len;
/* __init copies a fresh image to its link address before every init */
static void load(void) { memcpy(ram + BASE, image, image_len); }
/* a CoGS in the slot (0: none), a2boot's table saying so for slots 1-7 but 3 */
static bool boot_card(int slot) {
    load();
    reset_card();
    card_slot = slot;
    for (int s = 1; s <= 7; s++) ram[0x31A + s] = s == 3 ? 6 : s == slot ? 1 : 0;
    return call(g_init, 0, false);
}
static const char *message(void) { return (const char *)&ram[last_a | last_x << 8]; }
static bool command(uint8_t op, unsigned txlen, unsigned cap) {
    MB(M_OP) = op; MB(M_EXPECT) = 0;
    mbw(M_TXLEN, txlen); mbw(M_TXBUF, TX); mbw(M_RXBUF, RX); mbw(M_RXCAP, cap);
    return call(g_entry, 1, true);
}
static void fill(unsigned n, unsigned seed) {
    for (unsigned i = 0; i < n; i++) ram[TX + i] = pattern(i, seed);
}
/* A command that echoes n bytes: everything right, nothing left over, no byte out of place. */
static void echo(unsigned n, unsigned cap, unsigned seed, const char *what) {
    bool fits = n <= cap;
    unsigned stored = fits ? n : cap, i, frames0 = events_first ? 3 : 0;
    fill(n, seed);
    memset(ram + RX - 4, 0xEE, cap + 8 < 3000 ? cap + 8 : 2100);
    ram[0x48] = 0x91; ram[0x49] = 0x92;
    bool ok = command(0x30, n, cap);
    checkf(ok == fits && MB(M_REASON) == (fits ? 0 : R_TRUNC), "%s echo %u/%u: result %d reason %u", what, n, cap, ok, MB(M_REASON));
    checkf(mb16(M_RLEN) == n && MB(M_ROP) == 0xB0 && MB(M_EVENTS) == frames0,
           "%s echo %u/%u: rlen %u rop %02x events %u", what, n, cap, mb16(M_RLEN), MB(M_ROP), MB(M_EVENTS));
    for (i = 0; i < stored && ram[RX + i] == ram[TX + i]; i++) ;
    checkf(i == stored, "%s echo %u/%u: byte %u differs", what, n, cap, i);
    checkf(ram[RX - 1] == 0xEE && (cap + 8 >= 3000 || ram[RX + stored] == 0xEE),
           "%s echo %u/%u: bytes outside the buffer written", what, n, cap);
    checkf(rx_head == rx_tail && empty_pops == 0 && txn == 0,
           "%s echo %u/%u: stream left dirty (%u, %u empty pops)", what, n, cap, rx_tail - rx_head, empty_pops);
    checkf(ram[0x48] == 0x91 && ram[0x49] == 0x92, "%s echo: zero page", what);
}

int main(int argc, char **argv) {
    FILE *f; size_t n; unsigned i, k;
    if (argc != 2 || !(f = fopen(argv[1], "rb"))) return 2;
    n = image_len = fread(image, 1, sizeof image, f); fclose(f);
    load();
    if (n < 40 || memcmp(ram + BASE, "A2DV", 4)) return 2;
    g_init = ram[BASE + 12] | ram[BASE + 13] << 8;
    g_entry = ram[BASE + 14] | ram[BASE + 15] << 8;
    g_mb = ram[BASE + 24] | ram[BASE + 25] << 8;
    checkf(ram[BASE + 8] == (BASE & 0xFF) && ram[BASE + 9] == BASE >> 8, "linked at $F000");
    checkf((ram[BASE + 10] | ram[BASE + 11] << 8) == (int)n && (ram[BASE + 5] & 1), "resident, size in the header");
    cpu = vrEmu6502New(CPU_W65C02, readmem, writemem);
    if (!cpu) return 2;

    /* ---- detection ---- */
    for (int slot = 1; slot <= 7; slot++) {
        char want[40];
        checkf(boot_card(slot), "slot %d init", slot);
        checkf(MB(M_SLOT) == slot && MB(M_VERSION) == 4, "slot %d found (%u)", slot, MB(M_SLOT));
        snprintf(want, sizeof want, "CoGS slot %d fw 1.36", slot);
        checkf(!strcmp(message(), want), "slot %d message '%s'", slot, message());
        checkf(MB(M_FWMAJ) == 1 && MB(M_FWMIN) == 36 && MB(M_PROTO) == 4 && MB(M_CAPS) == 0xFF, "slot %d PING fields", slot);
        checkf(c3_access == 0 && empty_pops == 0 && bad_reg == 0, "slot %d: no ROM access, no empty pop", slot);
        for (int s = 1; s <= 7; s++)
            for (int r = 0; r < 16; r++)
                if (s != slot) {
                    checkf(writes_at[s][r] == 0, "slot %d: init wrote slot %d reg %d", slot, s, r);
                    checkf(reads_at[s][r] == 0 || (s == 3 && (r == 1 || r == 5 || r == 6)),
                           "slot %d: init read slot %d reg %d", slot, s, r);
                }
        checkf(ctrl_writes == 0 && pops == 7, "slot %d: init only PINGs (%u pops)", slot, pops);
    }
    /* ---- the shared socket hook (A2-986, drv/sock-abi.md) ---- */
    ram[0xE0FE] = ram[0xE0FF] = 0;
    checkf(boot_card(3), "hook: init");
    {
        uint16_t hook = (uint16_t)(ram[0xE0FE] | ram[0xE0FF] << 8);
        checkf(hook >= BASE && hook < BASE + image_len, "a free hook is taken ($%04X)", hook);
        for (unsigned op = 0; op <= 6; op++) {
            bool done = call(hook, (uint8_t)op, false);
            checkf(!done && last_a == 0xE2, "socket op %u says ENOSYS (%02X)", op, last_a);
        }
        checkf(pops == 7 && pushes == 3 && ctrl_writes == 0, "a socket call leaves the card alone");
    }
    ram[0xE0FE] = 0x34; ram[0xE0FF] = 0xE1;     /* w5100.drv got there first */
    checkf(boot_card(3) && ram[0xE0FE] == 0x34 && ram[0xE0FF] == 0xE1, "a taken hook is left alone");
    ram[0xE0FE] = ram[0xE0FF] = 0;
    checkf(boot_card(0) && !ram[0xE0FF], "no card, no hook");

    /* only slot 3 and SmartPort slots are ever read, and another SmartPort card only +1 +5 +6 */
    reset_card(); card_slot = 6;
    for (int s = 1; s <= 7; s++) ram[0x31A + s] = (uint8_t[]){0, 1, 2, 6, 3, 4, 1, 5}[s];
    checkf(call(g_init, 0, false) && MB(M_SLOT) == 6, "found past other kinds of card");
    for (int s = 1; s <= 7; s++)
        for (int r = 0; r < 16; r++) {
            bool may = s == 6 || ((s == 1 || s == 3) && (r == 1 || r == 5 || r == 6));
            checkf(may || (reads_at[s][r] == 0 && writes_at[s][r] == 0), "slot %d reg %d touched", s, r);
        }
    checkf(writes_at[1][0] == 0 && writes_at[3][4] == 0 && reads_at[1][0] == 0, "no frame to a card not identified");

    /* ---- absent: nothing there, a floating bus, a bus stuck at one value ---- */
    for (k = 0; k < 40; k++) {
        static const uint8_t stuck[] = {0x00, 0xFF, 0xA2, 0xA0, 0x04};
        reset_card(); card_slot = 0;
        for (int s = 1; s <= 7; s++) ram[0x31A + s] = s == 3 ? 6 : 1;    /* all claim SmartPort */
        if (k < 30) { bus_mode = 1; lfsr = 0x9E3779B9u * (k + 1); }
        else if (k < 35) { bus_mode = 2; bus_value = stuck[k - 30]; }
        checkf(call(g_init, 0, false) && MB(M_SLOT) == 0, "absent, case %u", k);
        checkf(!strcmp(message(), "no CoGS found"), "absent message '%s'", message());
        unsigned w = 0, d = 0;
        for (int s = 1; s <= 7; s++) {
            for (int r = 0; r < 16; r++) w += writes_at[s][r];
            d += reads_at[s][0] + reads_at[s][3] + reads_at[s][7];
        }
        checkf(w == 0 && d == 0, "absent, case %u: %u writes, %u reads of data registers", k, w, d);
    }
    reset_card(); card_slot = 0; for (int s = 1; s <= 7; s++) ram[0x31A + s] = 1;
    call(g_init, 0, false);
    for (i = 0; i <= 5; i++)
        checkf(!call(g_entry, (uint8_t)i, true) && MB(M_REASON) == R_ABSENT, "absent, op %u: R_ABSENT", i);

    /* a bus that answers like a CoGS for a while and then does not: eight steady reads are
     * asked of it */
    for (int reg = 5; reg <= 6; reg++)
        for (unsigned after = 1; after <= 7; after++) {
            load(); reset_card(); card_slot = 0; flaky_reg = reg; flaky_after = after;
            for (int s = 1; s <= 7; s++) ram[0x31A + s] = 0;
            checkf(call(g_init, 0, false) && MB(M_SLOT) == 0, "reg %d steady for %u reads only: not a CoGS", reg, after);
        }
    /* ... and a STATUS of $FF, at any of the eight, is a bus and not a card */
    for (unsigned after = 0; after <= 7; after++) {
        load(); reset_card(); card_slot = 0; flaky_reg = 1; flaky_after = after;
        for (int s = 1; s <= 7; s++) ram[0x31A + s] = 0;
        checkf(call(g_init, 0, false) && MB(M_SLOT) == 0, "STATUS $FF after %u reads: not a CoGS", after);
    }
    load(); reset_card(); card_slot = 0; flaky_reg = 5; flaky_after = 1000;
    for (int s = 1; s <= 7; s++) ram[0x31A + s] = 0;
    checkf(call(g_init, 0, false) && MB(M_SLOT) == 3, "(the same bus, steady, is taken: the cases above test something)");

    /* the firmware version in the boot line, digit by digit */
    static const uint8_t fws[][2] = {{0, 0}, {1, 5}, {1, 10}, {9, 99}, {10, 100}, {100, 9}, {105, 200}, {255, 255}, {2, 101}};
    for (i = 0; i < sizeof fws / sizeof *fws; i++) {
        char want[40];
        load(); reset_card(); card_slot = 2; fw_major = fws[i][0]; fw_minor = fws[i][1];
        for (int s = 1; s <= 7; s++) ram[0x31A + s] = s == 2;
        call(g_init, 0, false);
        snprintf(want, sizeof want, "CoGS slot 2 fw %u.%u", fws[i][0], fws[i][1]);
        checkf(!strcmp(message(), want), "message '%s', want '%s'", message(), want);
    }

    /* a card that answers the probe and never the PING */
    load(); reset_card(); card_slot = 4; mute = true;
    for (int s = 1; s <= 7; s++) ram[0x31A + s] = s == 4;
    checkf(call(g_init, 0, false) && MB(M_SLOT) == 4, "mute card found");
    checkf(!strcmp(message(), "CoGS slot 4, no reply"), "mute message '%s'", message());
    checkf(MB(M_FWMAJ) == 0, "no firmware version from a mute card");
    checkf(!command(0x30, 4, 16) && MB(M_REASON) == R_TIMEOUT && empty_pops == 0, "mute card: R_TIMEOUT");
    { unsigned long long one = last_ticks; MB(M_BUDGET) = 2;
      checkf(!command(0x30, 4, 16) && MB(M_REASON) == R_TIMEOUT, "mute, budget 2");
      checkf(last_ticks > one * 3 / 2, "a budget of 2 waits about twice as long (%llu, %llu)", one, last_ticks);
      MB(M_BUDGET) = 1; }

    /* ---- the round trip, every size that matters ---- */
    static const unsigned sizes[] = {0, 1, 2, 3, 7, 8, 9, 15, 16, 17, 127, 254, 255, 256, 257, 263, 264,
                                     511, 512, 513, 519, 767, 768, 1023, 1024, 1025, 1535, 2040, 2047, 2048};
    checkf(boot_card(2), "boot for the round trips");
    for (i = 0; i < sizeof sizes / sizeof *sizes; i++) echo(sizes[i], 2048, i, "plain");
    for (i = 0; i <= 40; i++) echo(i, 64, i, "small");
    decimal_enabled = true;
    echo(300, 2048, 5, "decimal");
    decimal_enabled = false;
    /* truncation: the buffer is filled, the rest consumed, the next command is unharmed */
    static const unsigned cut[][2] = {{1, 0}, {10, 0}, {10, 9}, {256, 255}, {257, 256}, {513, 1}, {2048, 512}, {2048, 2047}, {600, 599}};
    for (i = 0; i < sizeof cut / sizeof *cut; i++) {
        echo(cut[i][0], cut[i][1], i, "truncated");
        echo(33, 64, i, "after truncation");
    }
    /* events ahead of the reply are skipped by their length, a socket error among them */
    events_first = true;
    for (i = 0; i < 4; i++) echo((unsigned[]){0, 5, 600, 2048}[i], 2048, i, "events");
    events_first = false;
    /* bytes arriving a few at a time */
    for (k = 0; k < 4; k++) {
        static const unsigned every[] = {37, 101, 997, 3001}, many[] = {1, 3, 300, 1200};
        trickle_every = every[k]; trickle_bytes = many[k];
        rx_vis = rx_head;
        for (i = 0; i < 5; i++) echo((unsigned[]){0, 1, 40, 256, 700}[i], 2048, i + k, "trickle");
        events_first = true; echo(300, 2048, k, "trickle+events"); events_first = false;
        echo(300, 100, k, "trickle truncated");
        trickle_every = 0;
    }
    /* a reply far longer than anything sent */
    checkf(boot_card(5), "boot for the long reply");
    ram[TX] = 0x06; ram[TX + 1] = 0x10;                 /* 4102 bytes */
    memset(ram + RX - 1, 0xEE, 4200);
    checkf(command(0x71, 2, 4102) && mb16(M_RLEN) == 4102 && MB(M_ROP) == 0xF1, "4102-byte reply");
    for (i = 0; i < 4102 && ram[RX + i] == pattern(i, 5); i++) ;
    checkf(i == 4102 && ram[RX + 4102] == 0xEE && ram[RX - 1] == 0xEE && rx_head == rx_tail, "4102 bytes right (%u)", i);
    ram[TX] = 0x00; ram[TX + 1] = 0x70;                 /* 28672 bytes into 16 */
    checkf(!command(0x71, 2, 16) && MB(M_REASON) == R_TRUNC && mb16(M_RLEN) == 0x7000 && rx_head == rx_tail && !empty_pops,
           "28K reply into 16 bytes: truncated and drained");

    /* ---- refusals ---- */
    checkf(boot_card(1), "boot for the refusals");
    checkf(!command(0x44, 0, 16) && MB(M_REASON) == R_CARD && MB(M_CARDERR) == 11 && rx_head == rx_tail,
           "a refused command: R_CARD, the code, stream clean");
    echo(20, 64, 1, "after a refusal");
    checkf(!call(g_entry, 5, true) && MB(M_REASON) == R_BADOP, "operation 5");
    checkf(!call(g_entry, 255, true) && MB(M_REASON) == R_BADOP, "operation 255");
    MB(M_REASON) = 0x55;
    checkf(call(g_entry, 4, true) && MB(M_REASON) == 0 && (MB(M_STATUS) & 0x50) == 0x50, "status op, reason cleared");
    tx_full = true;
    { unsigned was = pushes;
      checkf(!command(0x30, 4, 16) && MB(M_REASON) == R_TXFULL && pushes == was, "no room: R_TXFULL, nothing written"); }
    tx_full = false;
    mbw(M_TXBUF, TX);
    static const struct { unsigned a, len; bool ok; } bufs[] = {
        {0x0100, 1, false}, {0x01FF, 1, false}, {0x0200, 1, true}, {0xBF01, 255, true}, {0xBF02, 255, false},
        {0xBFFF, 1, true}, {0xBFFF, 2, false}, {0xBFFE, 2, true}, {0xC000, 1, false}, {0xC0B7, 1, false},
        {0xD000, 4, false}, {0xFFF0, 32, false}, {0xB800, 0x800, true}, {0xB801, 0x800, false}};
    for (i = 0; i < sizeof bufs / sizeof *bufs; i++) {
        unsigned was = pushes;
        MB(M_OP) = 0x30; MB(M_EXPECT) = 0; mbw(M_TXBUF, bufs[i].a); mbw(M_TXLEN, bufs[i].len);
        mbw(M_RXBUF, RX); mbw(M_RXCAP, 2048);
        bool ok = call(g_entry, 1, true);
        checkf(ok == bufs[i].ok && (ok || (MB(M_REASON) == R_BADBUF && pushes == was)),
               "tx buffer %04x+%u: %d reason %u", bufs[i].a, bufs[i].len, ok, MB(M_REASON));
        was = pushes;
        mbw(M_TXBUF, TX); mbw(M_TXLEN, 1); mbw(M_RXBUF, bufs[i].a); mbw(M_RXCAP, bufs[i].len);
        ok = call(g_entry, 1, true);
        /* the capacity is checked, whatever the reply's length: one byte comes back */
        checkf(ok == bufs[i].ok && (ok || (MB(M_REASON) == R_BADBUF && pushes == was)),
               "rx buffer %04x+%u: %d reason %u", bufs[i].a, bufs[i].len, ok, MB(M_REASON));
    }
    checkf(!command(0x30, 2049, 16) && MB(M_REASON) == R_BADBUF, "2049 bytes to the card");
    checkf(!command(0x30, 0x0900, 16) && MB(M_REASON) == R_BADBUF, "$0900 bytes to the card");
    checkf(command(0x30, 0, 0) && MB(M_REASON) == 0, "nothing to send, nothing to keep: no buffer checked");
    checkf(rx_head == rx_tail && empty_pops == 0, "stream clean after the refusals");

    /* ---- the expected reply can be an event; poll takes one frame ---- */
    checkf(boot_card(7), "boot for events");
    MB(M_OP) = 0x20; MB(M_EXPECT) = 0x95; mbw(M_TXLEN, 0); mbw(M_RXBUF, RX); mbw(M_RXCAP, 32);
    checkf(call(g_entry, 1, true) && MB(M_ROP) == 0x95 && mb16(M_RLEN) == 7 && ram[RX + 1] == 200 && MB(M_EVENTS) == 1,
           "HTTP: DATA skipped, HTTP_DONE taken");
    checkf(call(g_entry, 2, true) && MB(M_ROP) == 0 && mb16(M_RLEN) == 0 && empty_pops == 0, "poll with nothing pending");
    events();
    card_tick();
    memset(ram + RX, 0, 16);
    checkf(call(g_entry, 2, true) && MB(M_ROP) == 0x94 && mb16(M_RLEN) == 1 && ram[RX] == 2, "poll: WIFI_STATE");
    checkf(call(g_entry, 2, true) && MB(M_ROP) == 0x93 && mb16(M_RLEN) == 3 && ram[RX + 1] == 9, "poll: the socket error");
    checkf(!call(g_entry, 2, true) && MB(M_REASON) == R_TRUNC && MB(M_ROP) == 0x96 && mb16(M_RLEN) == 1500, "poll: a long frame is truncated");
    checkf(rx_head == rx_tail && empty_pops == 0, "poll: stream clean");

    /* ---- a FIFO left off a frame boundary (the kernel's probe of slot 5 does it) ---- */
    for (int op = 0; op <= 2; op++) {
        checkf(boot_card(5), "boot for the stray byte, op %d", op);
        txf[0] = 0xFF; txn = 1;                 /* a byte in the card's parser */
        events(); card_tick(); rx_head++;       /* and one taken from a queued frame */
        if (op == 1) {
            echo(40, 64, 7, "after a stray byte");
        } else if (op == 0) {
            checkf(call(g_entry, 0, true) && MB(M_FWMIN) == 36 && rx_head == rx_tail, "PING after a stray byte");
        } else {
            checkf(call(g_entry, 2, true) && MB(M_ROP) == 0 && empty_pops == 0, "poll after a stray byte: nothing, cleanly");
        }
        checkf(ctrl_writes == 2, "one resync, op %d (%u)", op, ctrl_writes);
        echo(9, 64, 8, "and the next");
        checkf(ctrl_writes == 2, "no resync when nothing went wrong");
    }
    /* a timeout: the next operation resynchronizes again */
    mute = true;
    checkf(!command(0x30, 4, 16) && MB(M_REASON) == R_TIMEOUT && ctrl_writes == 2, "a timeout");
    mute = false; txf[0] = 0x30; txn = 2;
    echo(5, 64, 9, "after a timeout");
    checkf(ctrl_writes == 4, "a resync after the timeout (%u)", ctrl_writes);
    checkf(boot_card(5), "boot for a card that will not re-arm");
    sync_dead = true;
    { unsigned was = pushes;
      checkf(!command(0x30, 4, 16) && MB(M_REASON) == R_SYNC && pushes == was, "no re-arm: R_SYNC, nothing sent"); }

    /* ---- resynchronize ---- */
    checkf(boot_card(6), "boot for resync");
    events(); txf[0] = 0x30; txn = 1; card_tick();
    { uint8_t was = sync_val;
      checkf(call(g_entry, 3, true) && sync_val == (uint8_t)(was + 1) && ctrl_writes == 2, "resync waits for SYNC");
      checkf(rx_head == rx_tail && txn == 0, "resync flushed both ways"); }
    echo(12, 64, 3, "after resync");
    sync_delay = 30000;
    checkf(call(g_entry, 3, true) && last_ticks > 30000, "a slow re-arm is waited for");
    sync_delay = 40; sync_dead = true;
    checkf(!call(g_entry, 3, true) && MB(M_REASON) == R_SYNC, "SYNC never moves: R_SYNC");
    MB(M_VERSION) = 3;
    checkf(call(g_entry, 3, true), "an older register map has no SYNC to wait for");

    /* ---- an interrupt anywhere in a round trip ---- */
    unsigned fired = 0;
    checkf(boot_card(2), "boot for the interrupts");
    for (unsigned at = 5; at < 16000; at += 97) {
        fill(700, at); memset(ram + RX, 0, 700); ram[0x48] = 0x91; ram[0x49] = 0x92;
        inject_at = at;
        bool ok = command(0x30, 700, 700);
        fired += ram[0x70];
        inject_at = 0;
        checkf(ok && !memcmp(ram + RX, ram + TX, 700) && ram[0x48] == 0x91 && ram[0x49] == 0x92 && !empty_pops,
               "IRQ at cycle %u", at);
    }
    checkf(fired > 150, "the interrupt did arrive during the transfers (%u)", fired);

    /* ---- cost: 2048 bytes each way ---- */
    fill(2048, 9);
    checkf(command(0x30, 2048, 2048), "2048 for the count");
    printf("cogs: 2048-byte echo %llu cycles (%.1f a byte each way)\n", last_ticks, last_ticks / 4096.0);
    checkf(last_ticks < ECHO_MAX, "2048-byte echo under %u cycles (%llu)", ECHO_MAX, last_ticks);
    checkf(c3_access == 0 && bad_reg == 0, "no slot ROM, no write to a read-only register");

    printf("cogs: %d checks, %d failed\n", checks, failures);
    vrEmu6502Destroy(cpu);
    return failures ? 1 : 0;
}
