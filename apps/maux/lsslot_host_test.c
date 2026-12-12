/* lsslot_host_test.c -- host unit tests for the lsslot core (A2-894).
 *
 * The -v additions are a CRC and a switch decoder, so they are pure functions
 * of bytes and testable here: the CRC against its standard check value and the
 * decoder against a crafted $C011-$C01F page. */
#include <stdio.h>
#include <string.h>

#include "lsslot_core.h"

static int failures;

static void check(int ok, const char *what)
{
    if (ok) {
        printf("  ok   %s\n", what);
    } else {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

int main(void)
{
    unsigned char page[15];
    int i, seen = 0;

    printf("lsslot core tests (A2-894)\n");

    /* ---- CRC-16/CCITT-FALSE ---- */
    check(lss_crc16((const volatile unsigned char *)"123456789", 9) == 0x29B1u,
          "CRC-16/CCITT-FALSE check value (0x29B1)");
    check(lss_crc16((const volatile unsigned char *)"", 0) == 0xFFFFu,
          "an empty CRC is the init value");
    {
        static const unsigned char a[4] = { 0x00, 0x00, 0x00, 0x00 };
        static const unsigned char b[4] = { 0x00, 0x00, 0x00, 0x01 };
        check(lss_crc16(a, 4) != lss_crc16(b, 4), "one bit changes the CRC");
    }

    /* ---- the ROM byte pair ---- */
    check(strcmp(lss_rom(0x06, 0xE0), "IIe enhanced") == 0, "ROM: enhanced pair");
    check(strcmp(lss_rom(0x06, 0x00), "IIe (unenhanced)") == 0, "ROM: unenhanced");
    check(strcmp(lss_rom(0x12, 0x34), "unknown") == 0, "ROM: unknown pair");

    /* ---- classification stays as it was ---- */
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x31) == LSS_SSC, "classify: SSC");
    check(lss_classify(0x20, 0x00, 0x03, 0x00, 0x00, 0x00) == LSS_SMARTPORT,
          "classify: SmartPort");
    check(lss_classify(0, 0, 0x00, 0x00, 0x00, 0x00) == LSS_NONE, "classify: none");

    /* ---- the $C011-$C01F switch page ---- */
    check(LSS_NSWITCH == 12, "12 named switches");
    memset(page, 0, sizeof page);
    for (i = 0; i < LSS_NSWITCH; i++) {
        int j, dup = 0;
        for (j = 0; j < i; j++)
            if (strcmp(lss_switches[j].name, lss_switches[i].name) == 0)
                dup = 1;
        check(!dup, "switch names are unique");
        check(lss_switches[i].addr >= 0x11 && lss_switches[i].addr <= 0x1F,
              "switch address is in $C011-$C01F");
        check(lss_switches[i].bit != 0, "a switch has a status bit");
        check(!lss_switch_on(page, i), "a zero page reads every switch off");
    }
    /* Low status bits can contain keyboard data. */
    page[0x11 - 0x11] = 0xC0;
    check(lss_switch_on(page, 0) && !lss_switch_on(page, 1), "LC bank only");
    page[0x12 - 0x11] = 0x80;
    check(lss_switch_on(page, 0) && lss_switch_on(page, 1),
          "LCBANK2 and LCRAM use bit 7 of $C011 and $C012");
    check(!lss_switch_on(page, 2), "a set byte does not turn others on");
    /* the video/status bits the summary prints */
    page[0x13 - 0x11] = 0x80;   /* RAMRD */
    page[0x18 - 0x11] = 0x80;   /* 80STORE */
    page[0x1A - 0x11] = 0x80;   /* TEXT */
    page[0x1F - 0x11] = 0x80;   /* 80COL */
    for (i = 0; i < LSS_NSWITCH; i++) {
        const char *n = lss_switches[i].name;
        int want = (strcmp(n, "LCBANK2") == 0 || strcmp(n, "LCRAM") == 0 ||
                    strcmp(n, "RAMRD") == 0 || strcmp(n, "80STORE") == 0 ||
                    strcmp(n, "TEXT") == 0 || strcmp(n, "80COL") == 0);
        if (lss_switch_on(page, i) == want)
            seen++;
    }
    check(seen == LSS_NSWITCH, "every named switch decodes from its own bit");
    check(!lss_switch_on(page, -1) && !lss_switch_on(page, LSS_NSWITCH),
          "out-of-range indices read as off");
    check(!lss_switch_on((const unsigned char *)0, 0), "a null page reads as off");

    printf("lsslot core tests: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
