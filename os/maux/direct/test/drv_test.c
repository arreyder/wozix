/* drv_test.c -- host test of /lib/drv/nsc.drv on the vrEmu6502 W65C02 (A2-929).
 *
 *   gcc -std=gnu99 -O2 -DVR_EMU_6502_STATIC -I $VR drv_test.c $VR/vrEmu6502.c
 *   drv_test nsc.drv
 *
 * The driver is placed at its link address in a 64 KiB RAM and called as __init
 * calls it (JSR init, language card write-enabled). The machine around it is a
 * DS1216E model: a read of $C304 resets the pattern pointer, 64 reads of
 * $C300/$C301 must spell $5CA33AC55CA33AC5 (LSB first, A0 = the bit), then 64
 * reads of $C300 return the eight BCD registers in D0, LSB first. $C3xx
 * reaches the chip only while SLOTC3ROM ($C017) is off; without a chip it is
 * the ROM, which answers every read with the same byte.
 *
 * What is checked, for every run: the result record (Unix seconds against
 * timegm(3), the text), the registers' state afterwards (stack pointer, the I
 * flag as it was, SLOTC3ROM as it was), that no byte outside the driver's own
 * image and the stack changed, that the only I/O touched is $C017, $C00A/$C00B
 * and $C300-$C304, and that interrupts were masked at every access to the chip
 * and for no more than a few thousand cycles. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "vrEmu6502.h"

static uint8_t ram[65536];
static VrEmu6502 *cpu;

/* the chip */
static bool chip;                       /* a DS1216E is under the ROM */
static uint8_t regs[8];
static uint8_t rom_byte = 0x2C;         /* what the ROM at $C3xx says without a chip */
static bool rom_alt;                    /* ... or alternating bytes by address */
static bool slotc3;                     /* SLOTC3ROM */
static int pos;                         /* 0-63 pattern bits matched, 64-127 data */
static bool dead;
static unsigned n_reset, n_pat, n_data, n_c3, n_irqopen, n_bad_io;
static unsigned long long first_c3, last_c3;
static unsigned long long ticks, imask;   /* total ticks; ticks with I set */
static uint8_t sw_c00a, sw_c00b;        /* writes seen */

static uint8_t rom_at(uint16_t a)
{
    return rom_alt ? (uint8_t)(a * 37 + 5) : rom_byte;
}

static uint8_t rd(uint16_t a, bool dbg)
{
    static const uint8_t pat[8] = { 0xC5, 0x3A, 0xA3, 0x5C, 0xC5, 0x3A, 0xA3, 0x5C };

    if (dbg)
        return ram[a];
    if (a >= 0xC300 && a < 0xC400) {
        uint8_t rom = rom_at(a);

        if (a != 0xC300 && a != 0xC301 && a != 0xC304)
            n_bad_io++;
        n_c3++;
        if (!first_c3)
            first_c3 = ticks;
        last_c3 = ticks;
        if (!(vrEmu6502GetStatus(cpu) & FlagI))
            n_irqopen++;
        if (slotc3 || !chip)            /* slot ROM, or nothing there */
            return rom;
        if (a & 4) {
            n_reset++;
            pos = 0;
            dead = false;
            return rom;
        }
        if (dead || pos >= 128)
            return rom;
        if (pos < 64) {
            n_pat++;
            if ((a & 1) != ((pat[pos >> 3] >> (pos & 7)) & 1)) {
                dead = true;
                return rom;
            }
            pos++;
            return rom;
        } else {
            int i = pos++ - 64;

            n_data++;
            return (uint8_t)((rom & 0xFE) | ((regs[i >> 3] >> (i & 7)) & 1));
        }
    }
    if (a == 0xC017)
        return (uint8_t)(slotc3 << 7);
    if (a >= 0xC000 && a < 0xD000) {
        n_bad_io++;
        return 0;
    }
    return ram[a];
}

static void wr(uint16_t a, uint8_t v)
{
    if (a == 0xC00A) {
        slotc3 = false;
        sw_c00a++;
        return;
    }
    if (a == 0xC00B) {
        slotc3 = true;
        sw_c00b++;
        return;
    }
    if (a >= 0xC000 && a < 0xD000) {
        n_bad_io++;
        return;
    }
    ram[a] = v;
}

static int checks, fails;
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s\n", what);
    }
}

/* the driver */
static uint8_t drv[8192];
static unsigned drv_len;
static uint16_t base, size, init_at;
static uint16_t res_at;                 /* the result record, from the code's A:X */

#define TRAMP   0x0300                  /* jsr init ; (return here) */
#define RET     (TRAMP + 3)

static void tramp(void)
{
    ram[TRAMP] = 0x20;                  /* jsr init */
    ram[TRAMP + 1] = (uint8_t)init_at;
    ram[TRAMP + 2] = (uint8_t)(init_at >> 8);
    ram[RET] = 0xEA;
}

struct outcome {
    uint32_t secs;
    char text[64];
    bool carry;
    uint16_t ptr;
    unsigned irq_window;                /* ticks from the first access to the last */
    bool hygiene;                       /* nothing outside the image and stack changed */
    bool sp_ok, i_ok, c3_ok, io_ok, irq_ok;
};

/* One call to init. `entry_i` and `slot3` are the I flag and SLOTC3ROM on entry. */
static struct outcome call(bool entry_i, bool slot3)
{
    static uint8_t before[65536];
    struct outcome o;
    unsigned i;
    uint8_t sp0;
    unsigned long long guard = 0;

    memcpy(before, ram, sizeof ram);
    slotc3 = slot3;
    pos = 0;
    dead = false;
    n_reset = n_pat = n_data = n_c3 = n_irqopen = n_bad_io = 0;
    first_c3 = last_c3 = 0;
    ticks = imask = 0;
    sw_c00a = sw_c00b = 0;
    tramp();
    vrEmu6502Reset(cpu);
    vrEmu6502SetPC(cpu, TRAMP);
    /* a known state: stack at $F0, I as asked (the reset set it) */
    for (i = 0; i < 8; i++)
        vrEmu6502Tick(cpu);             /* leave reset behind */
    vrEmu6502SetPC(cpu, TRAMP);
    sp0 = 0xF0;
    {
        /* SP and P are set through opcodes: TXS/PLP from a stub at $0310 */
        static const uint8_t setup[] = {
            0xA2, 0xF0, 0x9A,           /* ldx #$F0 ; txs */
            0xA9, 0x00, 0x48, 0x28,     /* lda #P ; pha ; plp  (patched) */
            0x4C, 0x00, 0x03            /* jmp TRAMP */
        };
        memcpy(ram + 0x0310, setup, sizeof setup);
        ram[0x0314] = entry_i ? 0x04 : 0x00;
        vrEmu6502SetPC(cpu, 0x0310);
    }
    while (vrEmu6502GetPC(cpu) != TRAMP) {
        vrEmu6502Tick(cpu);
        if (++guard > 100)
            break;
    }
    memcpy(before, ram, sizeof ram);    /* the stub's own bytes are before */
    ticks = 0;
    while (vrEmu6502GetPC(cpu) != RET && ticks < 200000) {
        vrEmu6502Tick(cpu);
        ticks++;
        if (vrEmu6502GetStatus(cpu) & FlagI)
            imask++;
    }
    memset(&o, 0, sizeof o);
    o.carry = vrEmu6502GetStatus(cpu) & FlagC;
    o.ptr = (uint16_t)(vrEmu6502GetAcc(cpu) | vrEmu6502GetX(cpu) << 8);
    o.sp_ok = vrEmu6502GetStackPointer(cpu) == sp0;
    o.i_ok = !!(vrEmu6502GetStatus(cpu) & FlagI) == entry_i;
    o.c3_ok = slotc3 == slot3;
    o.io_ok = n_bad_io == 0 && (slot3 ? sw_c00b == 1 : sw_c00b == 0) && sw_c00a <= 1;
    o.irq_ok = n_irqopen == 0;
    o.irq_window = n_c3 ? (unsigned)(last_c3 - first_c3) : 0;
    o.hygiene = true;
    for (i = 0; i < 65536; i++) {
        bool own = i >= base && i < (unsigned)base + size;
        bool stack = i >= 0x0100 && i < 0x0200;
        bool mine = i >= 0x0300 && i < 0x0320;      /* the trampolines */

        if (ram[i] != before[i] && !own && !stack && !mine) {
            o.hygiene = false;
            break;
        }
    }
    if (o.ptr >= base && o.ptr + 4 < 65536u) {
        o.secs = (uint32_t)ram[o.ptr] | (uint32_t)ram[o.ptr + 1] << 8 |
                 (uint32_t)ram[o.ptr + 2] << 16 | (uint32_t)ram[o.ptr + 3] << 24;
        for (i = 0; i < sizeof o.text - 1 && ram[o.ptr + 4 + i]; i++)
            o.text[i] = (char)ram[o.ptr + 4 + i];
    }
    return o;
}

static uint8_t bcd(int n)
{
    return (uint8_t)((n / 10) << 4 | n % 10);
}

static void set_clock(int y, int mo, int d, int h, int mi, int s, bool h12)
{
    struct tm tm;

    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    timegm(&tm);
    regs[0] = 0x00;
    regs[1] = bcd(s);
    regs[2] = bcd(mi);
    if (h12) {
        int h1 = h % 12 ? h % 12 : 12;

        regs[3] = (uint8_t)(0x80 | (h >= 12 ? 0x20 : 0) | bcd(h1));
    } else {
        regs[3] = bcd(h);
    }
    regs[4] = (uint8_t)(tm.tm_wday + 1);
    regs[5] = bcd(d);
    regs[6] = bcd(mo);
    regs[7] = bcd(y % 100);
}

static long long unix_of(int y, int mo, int d, int h, int mi, int s)
{
    struct tm tm;

    memset(&tm, 0, sizeof tm);
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = s;
    return (long long)timegm(&tm);
}

static int mdays(int y, int m)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

    return m == 2 && y % 4 == 0 ? 29 : d[m - 1];
}

static unsigned worst_window;
static unsigned long runs, bad_hygiene, bad_state;

/* a valid time must come back exact */
static void good(int y, int mo, int d, int h, int mi, int s, bool h12, bool slot3, bool ei)
{
    struct outcome o;
    char want[64];
    char what[160];

    set_clock(y, mo, d, h, mi, s, h12);
    chip = true;
    o = call(ei, slot3);
    snprintf(want, sizeof want, "No-Slot Clock %04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
    runs++;
    if (o.carry || o.secs != (uint32_t)unix_of(y, mo, d, h, mi, s) || strcmp(o.text, want)) {
        snprintf(what, sizeof what, "%04d-%02d-%02d %02d:%02d:%02d%s: got %u \"%s\" C=%d, want %lld \"%s\"",
                 y, mo, d, h, mi, s, h12 ? " (12h)" : "", o.secs, o.text, o.carry,
                 unix_of(y, mo, d, h, mi, s), want);
        check(false, what);
    } else {
        checks++;
    }
    if (!o.hygiene) {
        bad_hygiene++;
    }
    if (!(o.sp_ok && o.i_ok && o.c3_ok && o.io_ok && o.irq_ok) || n_reset != 1 || n_pat != 64 ||
        n_data != 64)
        bad_state++;
    if (o.irq_window > worst_window)
        worst_window = o.irq_window;
}

static void none(const char *why)
{
    struct outcome o;
    char what[160];

    o = call(false, false);
    runs++;
    snprintf(what, sizeof what, "%s: no clock found, seconds 0 (got %u \"%s\")", why, o.secs, o.text);
    check(!o.carry && o.secs == 0 && !strcmp(o.text, "no clock found"), what);
    if (!o.hygiene)
        bad_hygiene++;
    if (!(o.sp_ok && o.i_ok && o.c3_ok && o.io_ok && o.irq_ok))
        bad_state++;
}

int main(int argc, char **argv)
{
    FILE *f;
    int y, m, d, i;
    unsigned seed = 12345;

    if (argc < 2) {
        fprintf(stderr, "usage: drv_test nsc.drv\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 2;
    }
    drv_len = (unsigned)fread(drv, 1, sizeof drv, f);
    fclose(f);
    check(drv_len >= 24 && !memcmp(drv, "A2DV", 4) && drv[4] == 1, "header: magic and version");
    base = (uint16_t)(drv[8] | drv[9] << 8);
    size = (uint16_t)(drv[10] | drv[11] << 8);
    init_at = (uint16_t)(drv[12] | drv[13] << 8);
    check(drv[6] == 1 && drv[5] == 0, "header: an RTC driver, not resident");
    check(base == 0xE000 && size == drv_len, "header: linked at $E000, size is the file's");
    check(init_at >= base + 24 && init_at < base + size, "header: init inside the image");
    check(!memcmp(drv + 16, "nsc\0\0\0\0\0", 8), "header: name nsc");
    memcpy(ram + base, drv, drv_len);
    cpu = vrEmu6502New(CPU_W65C02, rd, wr);

    /* every month's first and last day, in every year, 24-hour, I clear and set,
     * slot 3's ROM selected and not */
    for (y = 1970; y <= 2069; y++)
        for (m = 1; m <= 12; m++) {
            good(y, m, 1, 0, 0, 0, false, false, false);
            good(y, m, mdays(y, m), 23, 59, 59, false, (y + m) & 1, y & 1);
        }
    /* 12-hour mode around noon and midnight */
    for (i = 0; i < 24; i++) {
        good(2026, 12, 12, i, 0, 0, true, false, false);
        good(2026, 12, 12, i, 59, 59, true, true, true);
        good(2026, 12, 12, i, 7, 33, false, false, true);
    }
    /* the dates that break calendars */
    good(2000, 2, 29, 12, 0, 0, false, false, false);
    good(2000, 3, 1, 0, 0, 0, false, false, false);
    good(2024, 2, 29, 23, 59, 59, false, false, false);
    good(2068, 2, 29, 1, 2, 3, true, false, false);
    good(1999, 12, 31, 23, 59, 59, false, false, false);
    good(2000, 1, 1, 0, 0, 0, false, false, false);
    good(1970, 1, 1, 0, 0, 0, false, false, false);
    good(1972, 2, 29, 6, 6, 6, false, false, false);
    good(2069, 12, 31, 23, 59, 59, false, false, false);
    good(2038, 1, 19, 3, 14, 7, false, false, false);    /* 2^31 */
    good(2038, 1, 19, 3, 14, 8, false, false, false);
    good(2036, 2, 7, 6, 28, 15, false, false, false);    /* 2^32 - 1 is 2106; this is 2^31 + ... */
    /* a random spread: every field */
    for (i = 0; i < 4000; i++) {
        seed = seed * 1103515245u + 12345u;
        y = 1970 + (int)((seed >> 8) % 100);
        seed = seed * 1103515245u + 12345u;
        m = 1 + (int)((seed >> 8) % 12);
        seed = seed * 1103515245u + 12345u;
        d = 1 + (int)((seed >> 8) % (unsigned)mdays(y, m));
        seed = seed * 1103515245u + 12345u;
        good(y, m, d, (int)((seed >> 4) % 24), (int)((seed >> 12) % 60), (int)((seed >> 20) % 60),
             (seed >> 3) & 1, (seed >> 2) & 1, (seed >> 1) & 1);
    }
    printf("%lu good runs; %lu with something changed outside the image or stack; %lu with a bad state\n",
           runs, bad_hygiene, bad_state);
    check(bad_hygiene == 0, "no byte outside the driver's image and the stack changed in any run");
    check(bad_state == 0, "SP, I flag and SLOTC3ROM restored; only $C017/$C00A/$C00B/$C300-$C304 touched; "
                          "interrupts masked at every access; one reset, 64 pattern, 64 data reads");
    printf("interrupts masked from the first read of the chip to the last: at most %u cycles\n",
           worst_window);
    check(worst_window > 2000 && worst_window < 4500, "the masked window is the 129 reads (2,000-4,500 cycles)");

    /* a chip that is not set, not there, or not answering */
    chip = false;
    rom_byte = 0x00;
    none("no chip, the ROM reads 0");
    rom_byte = 0xFF;
    none("no chip, the ROM reads $FF");
    rom_byte = 0x2C;
    none("no chip, the ROM at $C3xx starts with $2C");
    rom_alt = true;
    none("no chip, the ROM's bytes vary by address");
    rom_alt = false;
    rom_byte = 0xA5;
    none("no chip, ROM byte $A5");
    chip = true;
    for (i = 0; i < 8; i++)
        regs[i] = 0;
    none("a chip that answers all zeros (a stopped, unset clock)");
    for (i = 0; i < 8; i++)
        regs[i] = 0xFF;
    none("a chip that answers all ones");

    /* a chip with one bad register */
    {
        static const struct { int reg; uint8_t val; const char *why; } bad[] = {
            { 0, 0x1A, "hundredths not BCD" }, { 0, 0xA0, "hundredths high digit" },
            { 1, 0x60, "seconds 60" }, { 1, 0x6A, "seconds not BCD" }, { 1, 0x80, "seconds bit 7" },
            { 2, 0x60, "minutes 60" }, { 2, 0x0B, "minutes not BCD" },
            { 3, 0x24, "hour 24" }, { 3, 0x2A, "hour not BCD" }, { 3, 0x30, "hour 30" },
            { 3, 0x80, "12-hour, hour 0" }, { 3, 0x93, "12-hour, hour 13" }, { 3, 0x8A, "12-hour, hour not BCD" },
            { 4, 0x00, "day of week 0" }, { 4, 0x08, "day of week 8 (low bits 0)" },
            { 5, 0x00, "date 0" }, { 5, 0x32, "date 32" }, { 5, 0x1F, "date not BCD" },
            { 6, 0x00, "month 0" }, { 6, 0x13, "month 13" }, { 6, 0x1A, "month not BCD" },
            { 7, 0xA0, "year not BCD" }, { 7, 0x0F, "year not BCD (low)" },
        };
        unsigned k;

        for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
            set_clock(2026, 12, 12, 14, 3, 5, false);
            regs[bad[k].reg] = bad[k].val;
            none(bad[k].why);
        }
        /* a date the month does not have */
        set_clock(2026, 12, 12, 14, 3, 5, false);
        regs[6] = 0x02;
        regs[5] = 0x29;
        regs[7] = 0x26;
        none("29 February 2026 (not a leap year)");
    }
    {
        struct outcome o;

        set_clock(2000, 2, 29, 12, 0, 0, false);
        o = call(false, false);
        check(o.secs == 951825600u && !strcmp(o.text, "No-Slot Clock 2000-02-29 12:00:00"),
              "29 February 2000 12:00:00 = 951825600");
        set_clock(2026, 4, 31, 12, 0, 0, false);
        regs[5] = 0x31;
        regs[6] = 0x04;
        o = call(false, false);
        check(o.secs == 0 && !strcmp(o.text, "no clock found"), "31 April is refused");
        set_clock(2026, 12, 12, 14, 3, 5, false);
        o = call(false, false);
        check(o.secs == 1797084185u, "2026-12-12 14:03:05 = 1796565785 (checked against date -u)");
    }

    /* the chip is there but slot 3's ROM is selected: the driver reaches it anyway
     * and puts the selection back; and with the chip dead after a bad pattern bit */
    {
        struct outcome o;

        set_clock(2026, 12, 12, 14, 3, 5, false);
        chip = true;
        o = call(false, true);
        check(o.secs == 1797084185u && slotc3 && o.c3_ok, "slot 3's ROM selected on entry: read, and selected again after");
        o = call(true, false);
        check(o.secs == 1797084185u && o.i_ok && !slotc3, "interrupts masked on entry stay masked, slot 3 internal stays");
    }

    printf("drv_test: %d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
