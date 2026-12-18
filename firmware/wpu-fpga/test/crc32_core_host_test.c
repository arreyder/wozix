/*
 * crc32_core_host_test.c — A2-1679 host test for apps/maux/crc32_core.h.
 *
 * Pins the standard IEEE CRC-32 (the reducer's A2F_RDC_OP_CRC32) and the
 * chunked-offload join: crc32_combine(crc32(A), crc32(B), len(B)) must
 * equal crc32(A||B) for every split, which is what lets /bin/crc32 feed
 * the reducer one RAM window at a time.
 */
#include <stdio.h>
#include <string.h>

#include "crc32_core.h"

static int failures;
static int checks;

#define CHECK(cond, msg)                                                \
    do {                                                                \
        checks++;                                                       \
        if (!(cond)) {                                                  \
            failures++;                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));      \
        }                                                               \
    } while (0)

static uint8_t buf[8192];

static void seed(void)
{
    uint32_t i;
    for (i = 0u; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)(0x5Au + (uint8_t)(i * 7u) + (uint8_t)(i >> 8));
    }
}

int main(void)
{
    size_t n;
    seed();

    /* Known vectors. */
    CHECK(crc32_sw((const uint8_t *)"123456789", 9u) == 0xCBF43926u,
          "CRC-32(\"123456789\") == 0xCBF43926");
    CHECK(crc32_sw(buf, 0u) == 0u, "CRC-32(\"\") == 0");
    CHECK(crc32_sw((const uint8_t *)"a", 1u) == 0xE8B7BE43u,
          "CRC-32(\"a\") == 0xE8B7BE43");

    /* crc32_combine == concatenation, every split of a 4096 B buffer. */
    for (n = 1u; n < 4096u; n++) {
        uint32_t whole = crc32_sw(buf, 4096u);
        uint32_t a = crc32_sw(buf, (uint32_t)n);
        uint32_t b = crc32_sw(buf + n, (uint32_t)(4096u - n));
        uint32_t joined = crc32_combine(a, b, (uint32_t)(4096u - n));
        if (joined != whole) {
            CHECK(0, "crc32_combine split mismatch");
            break;
        }
        checks++;
    }

    /* Empty second part is the identity. */
    CHECK(crc32_combine(crc32_sw(buf, 64u), crc32_sw(buf + 64u, 0u), 0u) ==
          crc32_sw(buf, 64u), "combine with an empty tail is identity");

    /* Chunked 4x1024 join equals the whole 4096. */
    {
        uint32_t total = 0u;
        size_t off;
        int first = 1;
        for (off = 0u; off < 4096u; off += 1024u) {
            uint32_t c = crc32_sw(buf + off, 1024u);
            total = first ? c : crc32_combine(total, c, 1024u);
            first = 0;
        }
        CHECK(total == crc32_sw(buf, 4096u), "4x1024 chunk join equals whole");
    }

    /* zlib anchor: the same 8192-byte deterministic buffer. */
    CHECK(crc32_sw(buf, 8192u) == 0x76CC485Au,
          "CRC-32(8192-byte buffer) == zlib 0x76CC485A");

    /* Multi-window seeded streaming: the exact semantics of the reducer's
     * CRC_SEED register (and a2f_sdk_crc32_seed).  Windows of 1024 B plus
     * unaligned tails must equal the whole-buffer CRC. */
    {
        static const uint32_t wins[] = { 512u, 1024u, 4096u, 1000u, 333u,
                                         4096u, 1223u, 16u };
        size_t w;
        for (w = 0u; w < sizeof(wins) / sizeof(wins[0]); w++) {
            uint32_t st = 0xFFFFFFFFu;
            uint32_t off = 0u;
            uint32_t n = wins[w];
            while (off < 8192u) {
                uint32_t take = (off + n > 8192u) ? (8192u - off) : n;
                st = crc32_sw_update(st, buf + off, take);
                off += take;
            }
            CHECK(crc32_sw_final(st) == crc32_sw(buf, 8192u),
                  "multi-window seeded stream == whole");
        }
    }

    /* A2-1688: Adler-32 zlib anchors + seeded multi-window streaming. */
    CHECK(adler32_sw((const uint8_t *)"123456789", 9u) == 0x091E01DEu,
          "Adler-32(\"123456789\") == zlib 0x091E01DE");
    CHECK(adler32_sw(buf, 8192u) == 0x6CCFF0E2u,
          "Adler-32(8192-byte buffer) == zlib 0x6CCFF0E2");
    {
        static const uint32_t wins[] = { 512u, 1024u, 4096u, 1000u, 333u,
                                         4096u, 1223u, 16u };
        size_t w;
        for (w = 0u; w < sizeof(wins) / sizeof(wins[0]); w++) {
            uint32_t st = 1u;
            uint32_t off = 0u;
            uint32_t n = wins[w];
            while (off < 8192u) {
                uint32_t take = (off + n > 8192u) ? (8192u - off) : n;
                st = adler32_sw_update(st, buf + off, take);
                off += take;
            }
            CHECK(st == adler32_sw(buf, 8192u),
                  "multi-window seeded Adler == whole");
        }
    }

    printf("crc32_core: %d checks, %d failures\n", checks, failures);
    if (failures == 0) {
        printf("PASS\n");
    }
    return failures == 0 ? 0 : 1;
}
