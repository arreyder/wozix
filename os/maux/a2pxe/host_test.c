/* host_test.c -- A2-935: the A2PXE protocol core (a2pxe.h) on the host.
 *
 * What the loader computes with, checked against the standard check values and against what
 * the server (tools/a2pxed.py) computes: scripts/test-a2pxed.py runs this and compares the
 * "VEC" lines it prints with Python's own packets. Everything else is asserted here. */
#include <stdio.h>
#include <string.h>

#define A2PXE_HOST
#include "a2pxe.h"

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        printf("  FAIL %s\n", what);
        failures++;
    }
}

static u8 hi[256], lo[256], t32[4][256];

static void vec(const char *name, const u8 *p, u16 n)
{
    u16 i;

    printf("VEC %s ", name);
    for (i = 0; i < n; i++)
        printf("%02x", p[i]);
    printf("\n");
}

static u32 crc32_of(const u8 *p, u16 n)
{
    u32 c = 0xFFFFFFFFul;

    while (n--)
        c = px_crc32_step(t32, c, *p++);
    return ~c;
}

int main(void)
{
    u8 buf[PX_HEADER + 1100 + PX_TRAILER], body[1100], pat[1024];
    u16 i, n;
    int k;

    px_crc16_table(hi, lo);
    px_crc32_table(t32);
    for (i = 0; i < sizeof pat; i++)
        pat[i] = (u8)(i * 7 + 3);

    /* the standard check values, "123456789" */
    check(px_crc16(hi, lo, 0xFFFFu, (const u8 *)"123456789", 9) == 0x29B1u,
          "CRC-16/CCITT-FALSE check value 0x29B1");
    check(crc32_of((const u8 *)"123456789", 9) == 0xCBF43926ul, "CRC-32/IEEE check value 0xCBF43926");
    check(crc32_of((const u8 *)"", 0) == 0, "CRC-32 of nothing is 0");
    check(px_crc16(hi, lo, 0xFFFFu, (const u8 *)"", 0) == 0xFFFFu, "CRC-16 of nothing is the init");
    check(t32[0][1] == 0x96 && t32[1][1] == 0x30 && t32[2][1] == 0x07 && t32[3][1] == 0x77,
          "CRC-32 table entry 1 is $77073096, a byte a table");
    check(hi[1] == 0x10 && lo[1] == 0x21, "CRC-16 table entry 1 is $1021");

    /* the tables agree with the definition for every index */
    {
        int bad = 0;

        for (i = 0; i < 256; i++) {
            u16 c16 = px_crc16_entry((u8)i);
            u32 c32 = px_crc32_entry((u8)i);

            if (hi[i] != (u8)(c16 >> 8) || lo[i] != (u8)c16 || t32[0][i] != (u8)c32 ||
                t32[1][i] != (u8)(c32 >> 8) || t32[2][i] != (u8)(c32 >> 16) ||
                t32[3][i] != (u8)(c32 >> 24))
                bad++;
        }
        check(bad == 0, "both tables hold the entry functions' values, split a byte a table");
    }

    /* packets */
    n = px_build(hi, lo, buf, PX_GET, 5, 0, 0);
    check(n == PX_HEADER + PX_TRAILER, "an empty GET is 10 bytes");
    check(px_check(hi, lo, buf, n) == 0, "a built packet checks");
    check(buf[0] == 'A' && buf[1] == '2' && buf[2] == PX_GET && buf[3] == 0 &&
          buf[4] == 5 && buf[5] == 0 && buf[6] == 0 && buf[7] == 0, "header layout");
    vec("get5", buf, n);
    body[0] = PX_VERSION;
    body[1] = 4;
    memcpy(body + 2, "boot", 4);
    n = px_build(hi, lo, buf, PX_HELLO, 0, body, 6);
    check(n == PX_HEADER + 6 + PX_TRAILER && px_check(hi, lo, buf, n) == 0, "a HELLO");
    vec("hello", buf, n);
    n = px_build(hi, lo, buf, PX_DATA, 0x1234, pat, 1024);
    check(n == PX_HEADER + 1024 + PX_TRAILER && px_check(hi, lo, buf, n) == 0, "a 1024-byte DATA");
    check(buf[4] == 0x34 && buf[5] == 0x12 && buf[6] == 0x00 && buf[7] == 0x04,
          "seq and length are little-endian");
    vec("data1024", buf, n);
    printf("VEC crc32pat %08lx\n", (unsigned long)crc32_of(pat, sizeof pat));
    printf("VEC crc16pat %04x\n", px_crc16(hi, lo, 0xFFFFu, pat, sizeof pat));

    /* every kind of bad packet is refused, for the reason it is bad */
    n = px_build(hi, lo, buf, PX_DATA, 1, pat, 100);
    check(px_check(hi, lo, buf, n - 1) == 3, "one byte short: the length does not match");
    check(px_check(hi, lo, buf, 5) == 1, "shorter than a header");
    buf[0] = 'B';
    check(px_check(hi, lo, buf, n) == 2, "wrong magic");
    buf[0] = 'A';
    for (k = 0, i = 0; i < n; i++) {
        u8 save = buf[i];

        buf[i] = (u8)(save ^ 0x01);
        if (px_check(hi, lo, buf, n) == 0)
            k++;
        buf[i] = save;
    }
    check(k == 0, "no single flipped bit in a 110-byte packet passes");
    check(px_check(hi, lo, buf, n) == 0, "and the original still does");
    {
        u16 len = (u16)(buf[6] | buf[7] << 8);

        buf[6] = (u8)(len + 1);
        check(px_check(hi, lo, buf, n) == 3, "a length that disagrees with the datagram");
    }

    /* every pair of bit errors in a short packet is found too (CRC-16 detects all 2-bit errors
     * within its Hamming distance) */
    {
        u8 small[PX_HEADER + 8 + PX_TRAILER];
        u16 m = px_build(hi, lo, small, PX_DATA, 9, pat, 8), a, b, miss = 0;

        for (a = 0; a < m * 8u; a++)
            for (b = a + 1; b < m * 8u; b++) {
                small[a / 8] ^= (u8)(1 << a % 8);
                small[b / 8] ^= (u8)(1 << b % 8);
                if (px_check(hi, lo, small, m) == 0)
                    miss++;
                small[a / 8] ^= (u8)(1 << a % 8);
                small[b / 8] ^= (u8)(1 << b % 8);
            }
        check(miss == 0, "no two flipped bits in an 18-byte packet pass");
    }

    printf("a2pxe core tests: %d checks, %s\n", checks, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
