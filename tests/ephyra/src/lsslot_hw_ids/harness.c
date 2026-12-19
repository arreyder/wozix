/* A2-1375 ROCK-77 (lsslot_hw_ids) harness: drives the pinned A2-1373
 * lsslot_core.h -- lss_cogs_samples() (the A2CoGS eight-sample presence
 * test), lss_a2pico2() (the SmartPort ROM page CRC/tag identification),
 * lss_softsp() (the overlapping "SoftSP" tail scan) and lss_aux_kib()/
 * lss_aux_kind() (the SYS_KSTAT aux RAM summary) -- over a script of cases.
 *
 * The production header is copied verbatim into the build directory
 * (mutations patch only that copy). These four functions are pure: the
 * pages and sample arrays are built here, so no production text is
 * transcribed; the aux *line* formatting lives in lsslot.c's main() and is
 * checked as source text by the Rust side, not here.
 *
 * Input, one line per case:
 *   C <n> <ver> <sta> <flags>   CoGS samples (flags: 1 bad first ID, 2 a
 *                               VERSION that moves, 4 STATUS $FF at 0,
 *                               8 a stray ID at the middle, 16 NULL
 *                               sample pointers, 32 a stray ID at the end)
 *   P <seed> <feat> <off> <delta>  SmartPort ROM page: feat 0 raw seeded
 *                               page, 1 "A2Pico", 2 "A2retro", 3 "A2Pic",
 *                               4 last two bytes solved to CRC $B67E,
 *                               5 the bench softSP page, 6 "a2pico",
 *                               7 a tag with one byte flipped, 8 a solved
 *                               CRC page with one bit flipped
 *   A <banks>                   the aux RAM summary inputs
 * Output per case (after an `X <kind>` header line):
 *   C <ok> <id0> <ver0> <sta0> <n>
 *   P <a2pico2> <softsp> <crc> <digest>
 *   A <kib> <kindcode> <kind>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lsslot_core.h"

#ifndef LHI_BUILD_TAG
#define LHI_BUILD_TAG "?"
#endif

/* The page generator: xorshift32 seeded per case. The Rust reference
 * model produces the same 256 bytes, so a differential mismatch can only
 * come from the page-consuming production code. */
static void lhi_page(unsigned char *p, unsigned seed)
{
    unsigned x = 0x9E3779B9u ^ ((unsigned)seed * 0x01000193u);
    unsigned i;

    for (i = 0; i < 256; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        p[i] = (unsigned char)(x >> 24);
    }
}

/* A copy of the bench A2Pico2 page's second way in: the ROM tag. */
static void lhi_put(unsigned char *p, unsigned off, const char *s)
{
    size_t n = strlen(s);

    if (off + n > 256)
        off = (unsigned)(256 - n);
    memcpy(p + off, s, n);
}

/* Solve the last two bytes so the page's CRC-16/CCITT-FALSE is the bench
 * card's $B67E -- the same deterministic solve A2-1373's host test does
 * (apps/maux/lsslot_host_test.c), so both sides build the same page. */
static int lhi_solve(unsigned char *p)
{
    unsigned lo, hi;

    for (lo = 0; lo < 256; lo++) {
        for (hi = 0; hi < 256; hi++) {
            p[254] = (unsigned char)lo;
            p[255] = (unsigned char)hi;
            if (lss_crc16(p, 256) == LSS_A2PICO2_CRC)
                return 1;
        }
    }
    return 0;
}

static void cogs_case(unsigned n, unsigned ver, unsigned sta, unsigned flags)
{
    unsigned char id[8], vs[8], st[8];
    unsigned i;
    int ok;

    for (i = 0; i < 8; i++) {
        id[i] = LSS_COGS_ID;
        vs[i] = (unsigned char)ver;
        st[i] = (unsigned char)sta;
    }
    if (flags & 1u)
        id[0] = 0x00;
    if (flags & 2u)
        vs[n ? n - 1 : 0] = (unsigned char)(ver ^ 0x01u);
    if (flags & 4u)
        st[0] = 0xFF;
    if (flags & 8u)
        id[n / 2] = 0x5A;
    if (flags & 32u)
        id[n ? n - 1 : 0] = 0x7E;
    if (flags & 16u)
        ok = lss_cogs_samples(0, 0, 0, (int)n);
    else
        ok = lss_cogs_samples(id, vs, st, (int)n);
    printf("C %d %u %u %u %u\n", ok, (unsigned)id[0], (unsigned)vs[0],
           (unsigned)st[0], n);
}

static void page_case(unsigned seed, unsigned feat, unsigned off, unsigned delta)
{
    unsigned char p[256];
    int ok_pico = 0, ok_soft = 0;
    unsigned dig;

    lhi_page(p, seed);
    switch (feat & 15u) {
    case 1:
        lhi_put(p, off, "A2Pico");
        break;
    case 2:
        lhi_put(p, off, "A2retro");
        break;
    case 3:
        lhi_put(p, off, "A2Pic");
        break;
    case 4:
        (void)lhi_solve(p);
        break;
    case 5:
        memset(p, 0, sizeof p);
        p[0x0A] = 0x38;
        p[0x0B] = 0x60;
        p[0x0C] = 0xEA;
        memcpy(p + 0xF0, "6ASoftSP", 8);
        p[0xFF] = 0x0A;
        break;
    case 6:
        lhi_put(p, off, "a2pico");
        break;
    case 7:
        lhi_put(p, off, "A2Pico");
        p[off & 0xFFu] ^= (unsigned char)delta;
        break;
    case 8:
        (void)lhi_solve(p);
        p[delta & 0xFFu] ^= 0x01;
        break;
    case 9:
        /* An overlapping tag: "SoftSSoftSP" only matches when the scan
         * restarts the prefix after a mismatch. */
        memset(p, 0, sizeof p);
        lhi_put(p, off, "SoftSSoftSP");
        break;
    default:
        break;
    }
    dig = lss_crc16(p, 256);
    ok_pico = lss_a2pico2(p);
    ok_soft = lss_softsp(p);
    printf("P %d %d %u %u %u %u\n", ok_pico, ok_soft, dig, (unsigned)p[0],
           (unsigned)p[254], (unsigned)p[255]);
}

static void aux_case(unsigned banks)
{
    const char *kind = lss_aux_kind(banks);
    unsigned code = strcmp(kind, "stock aux") == 0 ? 0u
                  : strcmp(kind, "expanded aux") == 0 ? 1u
                  : strcmp(kind, "RamWorks-compatible") == 0 ? 2u : 3u;

    printf("A %u %u %s\n", lss_aux_kib(banks), code, kind);
}

int main(int argc, char **argv)
{
    char line[256];

    if (argc < 0 || !argv)
        return 2;
    printf("Z %s\n", LHI_BUILD_TAG);
    while (fgets(line, (int)sizeof line, stdin)) {
        unsigned a, b, c, d;
        if (line[0] == 'C') {
            printf("X 0\n");
            if (sscanf(line, "C %u %u %u %u", &a, &b, &c, &d) != 4) {
                printf("E bad-cogs\n");
                continue;
            }
            cogs_case(a & 0xFFu, b & 0xFFu, c & 0xFFu, d & 0xFFu);
        } else if (line[0] == 'P') {
            printf("X 1\n");
            if (sscanf(line, "P %u %u %u %u", &a, &b, &c, &d) != 4) {
                printf("E bad-page\n");
                continue;
            }
            page_case(a & 0xFFu, b & 0x0Fu, c & 0xFFu, d & 0xFFu);
        } else if (line[0] == 'A') {
            printf("X 2\n");
            if (sscanf(line, "A %u", &a) != 1) {
                printf("E bad-aux\n");
                continue;
            }
            aux_case(a & 0xFFu);
        }
        fflush(stdout);
    }
    return 0;
}
