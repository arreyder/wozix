/* sim.c -- A2-878 test fixture: enough of an Apple //e to drive a2boot's
 * menu. a2emu65 cannot type, and does not model 80STORE or PAGE2.
 *
 *   sim BOOTSECTOR FAKESP VOLUME [options]
 *     --on TEXT KEYS   when TEXT is on the screen, type KEYS (\r \e \b); in
 *                      order, one pair after another
 *     --until TEXT     stop when TEXT is on the screen
 *     --banks N        RamWorks banks (default 64); 0 = no aux memory
 *     --nmos           an NMOS 6502
 *     --stuck N        aux bank N has a stuck bit in page $40
 *     --dump FILE      write main $0000-$BFFF there when stopping
 *     --max N          cycle limit
 * Prints the screen, the machine state and the boot-info block. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vrEmu6502.h"

static uint8_t mainm[65536], auxm[128][65536];
static int banks = 64, bank;
static bool ramrd, ramwrt, altzp, store80, page2, col80, lcread, lcbank2 = true;
static uint8_t lc[0x4000];
static int keys[256], khead, ktail, strobe_clear = 1;
static uint8_t latch;
static int stuck = -1;
static unsigned long long cycles;
static uint8_t volume[4 * 1024 * 1024];     /* the card's disk */
static VrEmu6502 *cpu;

static uint8_t *cell(uint16_t a, bool writing)
{
    bool aux;

    if (a < 0x200)
        aux = altzp;
    else if (store80 && a >= 0x400 && a < 0x800)
        aux = page2;
    else
        aux = writing ? ramwrt : ramrd;
    /* fakesp "reads aux" to fetch a sector: that is the disk, whatever
     * RamWorks this machine has */
    if (aux && !writing && a >= 0x4000 && bank >= 2) {
        uint16_t pc = vrEmu6502GetPC(cpu);

        if (pc >= 0xC700 && pc < 0xCA00)
            return &volume[((long)(bank - 2) * 0x8000 + a - 0x4000) %
                           (long)sizeof volume];
    }
    return aux && banks > 0 ? &auxm[bank % banks][a] : &mainm[a];
}

static uint8_t switches(uint16_t a)
{
    if (a == 0xC000) {
        if (strobe_clear && khead != ktail) {
            latch = (uint8_t)(keys[khead++ % 256] | 0x80);
            strobe_clear = 0;
        }
        return latch;
    }
    if (a == 0xC010) {
        latch &= 0x7F;
        strobe_clear = 1;
        return 0;
    }
    if (a == 0xC019)    /* a 60 Hz frame; low during the blanking quarter */
        return cycles % 17030 < 12480 ? 0x80 : 0;
    if (a >= 0xC080 && a <= 0xC08F) {
        lcbank2 = !(a & 8);
        lcread = (a & 3) == 0 || (a & 3) == 3;
    }
    return 0;
}

static uint8_t rd(uint16_t a, bool dbg)
{
    if (a < 0xC000)
        return *cell(a, false);
    if (a < 0xC100)
        return dbg ? 0 : switches(a);
    if (a < 0xD000)
        return mainm[a];                        /* card ROM */
    if (lcread)
        return lc[(a - 0xD000) + (a < 0xE000 && !lcbank2 ? 0x3000 : 0)];
    return mainm[a];                            /* motherboard ROM */
}

static void wr(uint16_t a, uint8_t v)
{
    if (a < 0xC000) {
        uint8_t *to = cell(a, true);

        if (stuck >= 0 && (a >> 8) == 0x40 && to == &auxm[stuck % 128][a])
            v &= 0xFE;
        *to = v;
        return;
    }
    if (a >= 0xD000) {
        lc[(a - 0xD000) + (a < 0xE000 && !lcbank2 ? 0x3000 : 0)] = v;
        return;
    }
    switch (a) {
    case 0xC000: store80 = false; break;
    case 0xC001: store80 = true; break;
    case 0xC002: ramrd = false; break;
    case 0xC003: ramrd = true; break;
    case 0xC004: ramwrt = false; break;
    case 0xC005: ramwrt = true; break;
    case 0xC008: altzp = false; break;
    case 0xC009: altzp = true; break;
    case 0xC00C: col80 = false; break;
    case 0xC00D: col80 = true; break;
    case 0xC010: (void)switches(a); break;
    case 0xC054: page2 = false; break;
    case 0xC055: page2 = true; break;
    case 0xC073: bank = v; break;
    default: break;
    }
}

static void screen(char out[24][81])
{
    int row, c, cols = col80 ? 80 : 40;

    for (row = 0; row < 24; row++) {
        int base = 0x400 + (row % 8) * 128 + (row / 8) * 40, n;

        for (c = 0; c < cols; c++) {
            uint8_t v = cols == 40 ? mainm[base + c]
                        : (c & 1 ? mainm : auxm[0])[base + c / 2];

            v &= 0x7F;
            out[row][c] = (char)(v >= 32 && v < 127 ? v : ' ');
        }
        for (n = cols; n && out[row][n - 1] == ' '; n--)
            ;
        out[row][n] = 0;
    }
}

static bool shows(const char *text)
{
    char s[24][81];
    int row;

    screen(s);
    for (row = 0; row < 24; row++)
        if (strstr(s[row], text))
            return true;
    return false;
}

static long load(const char *path, uint8_t *to, long max)
{
    FILE *f = fopen(path, "rb");
    long n;

    if (!f) {
        perror(path);
        exit(2);
    }
    n = (long)fread(to, 1, (size_t)max, f);
    fclose(f);
    return n;
}

int main(int argc, char **argv)
{
    const char *on[16][2], *until = NULL, *dump = NULL;
    int nonk = 0, next = 0, i, nmos = 0, rebooted = 0;
    unsigned long long limit = 80000000ULL;
    char s[24][81];

    if (argc < 4)
        return 2;
    for (i = 4; i < argc; i++) {
        if (!strcmp(argv[i], "--on") && i + 2 < argc && nonk < 16) {
            on[nonk][0] = argv[++i];
            on[nonk++][1] = argv[++i];
        } else if (!strcmp(argv[i], "--until") && i + 1 < argc) {
            until = argv[++i];
        } else if (!strcmp(argv[i], "--banks") && i + 1 < argc) {
            banks = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--nmos")) {
            nmos = 1;
        } else if (!strcmp(argv[i], "--dump") && i + 1 < argc) {
            dump = argv[++i];
        } else if (!strcmp(argv[i], "--stuck") && i + 1 < argc) {
            stuck = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--max") && i + 1 < argc) {
            limit = strtoull(argv[++i], NULL, 0);
        } else {
            return 2;
        }
    }
    memset(mainm + 0xC100, 0, 0xF00);
    load(argv[1], mainm + 0x800, 512);
    load(argv[2], mainm + 0xC700, 0x300);
    load(argv[3], volume, sizeof volume);
    mainm[0xFBB3] = 0x06;
    mainm[0xFBC0] = 0xE0;
    mainm[0xFFFC] = 0x00;                       /* reset: noticed below */
    mainm[0xFFFD] = 0xFF;
    {                                           /* ldx #$70 / jmp $0801 */
        static const uint8_t go[5] = { 0xA2, 0x70, 0x4C, 0x01, 0x08 };

        memcpy(mainm + 0x220, go, sizeof go);
    }
    mainm[0xFF00] = 0x4C;
    mainm[0xFF01] = 0x00;
    mainm[0xFF02] = 0xFF;
    cpu = vrEmu6502New(nmos ? CPU_6502U : CPU_W65C02, rd, wr);
    vrEmu6502SetPC(cpu, 0x220);
    while (cycles < limit) {
        vrEmu6502Tick(cpu);
        cycles++;
        if (cycles % 5000)
            continue;
        if (next < nonk && khead == ktail && strobe_clear &&
            shows(on[next][0])) {
            const char *k = on[next++][1];

            for (; *k; k++) {
                int c = *k;

                if (c == '\\' && k[1]) {
                    k++;
                    c = *k == 'r' ? 13 : *k == 'e' ? 27 : *k == 'b' ? 8 : *k;
                }
                keys[ktail++ % 256] = c;
            }
        }
        if (vrEmu6502GetPC(cpu) >= 0xFF00 && vrEmu6502GetPC(cpu) < 0xFF03 &&
            !lcread) {
            rebooted = 1;
            break;
        }
        if (until && next == nonk && shows(until))
            break;
    }
    if (dump) {
        FILE *f = fopen(dump, "wb");

        fwrite(mainm, 1, 0xC000, f);
        fclose(f);
    }
    screen(s);
    printf("STATE cols=%d rd=%d wr=%d zp=%d bank=%d 80store=%d pc=%04X "
           "cycles=%llu typed=%d/%d rebooted=%d\n", col80 ? 80 : 40, ramrd,
           ramwrt, altzp, bank, store80, vrEmu6502GetPC(cpu), cycles, next,
           nonk, rebooted);
    printf("BOOTINFO");
    for (i = 0; i < 100; i++)
        printf(" %02X", mainm[0x300 + i]);
    printf("\n");
    for (i = 0; i < 24; i++)
        printf("SCREEN %2d|%s\n", i, s[i]);
    return 0;
}
