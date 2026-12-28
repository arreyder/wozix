/* HOST unit test for the RamFactor 8M mock and 512-byte block driver
 * prototype (GH #78 / A2-4047).  Plain and ASan/UBSan builds. */
#include "rf8m_blk.h"
#include "rf8m_mock.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (ok) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        failures++;
    }
}

typedef struct host_ctx {
    rf8m_mock *m;
    uint16_t base;
    uint8_t ramrd, ramwrt, altzp, lcbank;
    uint32_t other_writes;
    uint32_t copy_in_calls, copy_out_calls, copy_in_64;
} host_ctx;

static uint8_t h_rom_read(void *ctx, uint8_t offset)
{
    host_ctx *c = (host_ctx *)ctx;
    return rf8m_mock_rom_read(c->m, offset);
}

static uint8_t h_reg_read(void *ctx, uint8_t reg)
{
    host_ctx *c = (host_ctx *)ctx;
    return rf8m_mock_io_read(c->m, (uint16_t)(c->base + (reg & 3u)));
}

static void h_reg_write(void *ctx, uint8_t reg, uint8_t val)
{
    host_ctx *c = (host_ctx *)ctx;
    if (reg > 3u) {
        c->other_writes++;
        return;
    }
    rf8m_mock_io_write(c->m, (uint16_t)(c->base + reg), val);
}

static void h_crit_enter(void *ctx)
{
    host_ctx *c = (host_ctx *)ctx;
    c->m->crit_depth++;
    c->m->crit_entries++;
}

static void h_crit_exit(void *ctx)
{
    host_ctx *c = (host_ctx *)ctx;
    if (c->m->crit_depth > 0)
        c->m->crit_depth--;
    c->m->crit_exits++;
    rf8m_mock_maybe_disturb(c->m);
}

static uint8_t h_copy_in(void *ctx, uint8_t *dst, uint8_t len)
{
    host_ctx *c = (host_ctx *)ctx;
    uint32_t i, n = len ? (uint32_t)len : 256u;

    c->copy_in_calls++;
    if (len == 64u)
        c->copy_in_64++;
    for (i = 0; i < n; ++i)
        dst[i] = rf8m_mock_reg_read(c->m, 3);
    return 0;
}

static uint8_t h_copy_out(void *ctx, const uint8_t *src, uint8_t len)
{
    host_ctx *c = (host_ctx *)ctx;
    uint32_t i, n = len ? (uint32_t)len : 256u;

    c->copy_out_calls++;
    for (i = 0; i < n; ++i)
        rf8m_mock_reg_write(c->m, 3, src[i]);
    return 0;
}

static void init_ctx(host_ctx *c, rf8m_mock *m)
{
    memset(c, 0, sizeof(*c));
    c->m = m;
    c->base = (uint16_t)(0xC080u + (uint16_t)m->slot * 16u);
    c->ramrd = 0x01;
    c->ramwrt = 0x02;
    c->altzp = 0x04;
    c->lcbank = 0x08;
}

static rf8m_bus make_bus(host_ctx *c)
{
    rf8m_bus b;
    memset(&b, 0, sizeof(b));
    b.ctx = c;
    b.rom_read = h_rom_read;
    b.reg_read = h_reg_read;
    b.reg_write = h_reg_write;
    b.crit_enter = h_crit_enter;
    b.crit_exit = h_crit_exit;
    return b;
}

static void set_ptr(rf8m_mock *m, uint32_t ptr)
{
    rf8m_mock_reg_write(m, 0, (uint8_t)(ptr & 0xFFu));
    rf8m_mock_reg_write(m, 1, (uint8_t)((ptr >> 8) & 0xFFu));
    rf8m_mock_reg_write(m, 2, (uint8_t)((ptr >> 16) & 0xFFu));
}

static uint32_t get_ptr(rf8m_mock *m)
{
    return ((uint32_t)rf8m_mock_reg_read(m, 2) << 16) |
           ((uint32_t)rf8m_mock_reg_read(m, 1) << 8) |
           rf8m_mock_reg_read(m, 0);
}

int main(void)
{
    rf8m_mock *m = (rf8m_mock *)calloc(1, sizeof(*m));
    host_ctx ctx;
    rf8m_bus bus;
    rf8m_card card;
    uint8_t buf[2048], pat[2048];
    unsigned i, s;
    int rc;

    if (!m) {
        fprintf(stderr, "alloc failed\n");
        return 2;
    }

    /* ---- 1. Mock register/boundary/alias model ---- */
    rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
    m->writable_enabled = 1;
    m->writable_start_block = 0;
    m->writable_blocks = 16384;
    check(rf8m_crc16_ccitt(m->rom, 256) == 0x853Fu &&
          m->rom[0xF8] == 0x00u && m->rom[0xFA] == 0x11u &&
          m->rom[0xFB] == 0x01u && m->rom[0xFE] == 0x4Fu &&
          m->rom[0xFF] == 0x4Eu &&
          m->rom[0x01] == 0x20u && m->rom[0x03] == 0x00u &&
          m->rom[0x05] == 0x03u && m->rom[0x07] == 0x00u,
          "synthetic DIP-1 ON fixture CRC-16 == $853F "
          "($F8=$00, $FA/$FB=$11/$01, $FE/$FF=$4F/$4E, header ok)");
    rf8m_mock_build_rom(m, RF8M_ROM_DIP1_OFF_BYTES);
    check(rf8m_crc16_ccitt(m->rom, 256) == 0x945Au &&
          m->rom[0xF8] == 0x6Fu && m->rom[0xFA] == 0xAEu &&
          m->rom[0xFB] == 0x01u && m->rom[0xFF] == 0xDBu &&
          m->rom[0xFE] == 0x4Fu,
          "synthetic DIP-1 OFF fixture CRC-16 == $945A "
          "($F8=$6F, $FA/$FB=$AE/$01, $FE/$FF=$4F/$DB)");

    {
        static const uint32_t starts[] = {
            0x0000FFu, 0x00FFFFu, 0x0FFFFFu, 0x3FFFFFu, 0x7FFFFFu
        };
        static const uint32_t nexts[] = {
            0x000100u, 0x010000u, 0x100000u, 0x400000u, 0x800000u
        };
        unsigned k;
        int all_ok = 1;
        for (k = 0; k < sizeof(starts) / sizeof(starts[0]); ++k) {
            uint8_t val = (uint8_t)(0x10u + k);
            set_ptr(m, starts[k]);
            rf8m_mock_reg_write(m, 3, val);
            if (get_ptr(m) != nexts[k] ||
                rf8m_mock_peek(m, starts[k] & 0x7FFFFFu) != val)
                all_ok = 0;
        }
        check(all_ok, "DATA auto-increment crosses every power-of-2 boundary "
                      "($0000FF..$7FFFFF)");
    }
    check(rf8m_mock_reg_read(m, 2) == 0x80u,
          "ADDRH retains full 8 bits after $7FFFFF -> $800000");
    {
        uint8_t before_ro;
        uint32_t ro_before;
        rf8m_mock_poke(m, 0x000000u, 0xA5u);
        rf8m_mock_poke(m, 0x000001u, 0x5Au);
        set_ptr(m, 0x800000u);
        ro_before = m->data_reads;
        before_ro = rf8m_mock_reg_read(m, 3);
        check(before_ro == 0xA5u && m->data_reads == ro_before + 1,
              "$800000 DATA read aliases $000000 byte 0");
        set_ptr(m, 0x800000u);
        rf8m_mock_reg_write(m, 3, 0x77u);
        check(rf8m_mock_peek(m, 0x000000u) == 0x77u &&
              rf8m_mock_peek(m, 0x000001u) == 0x5Au &&
              get_ptr(m) == 0x800001u,
              "$800000 DATA write aliases $000000 and advances to $800001");
        check(m->alias_accesses > 0 && m->alias_wraps >= 1,
              "mock counts bit-23 alias accesses and $7FFFFF->$800000 wraps");
    }
    {
        uint32_t writes_before = m->data_writes;
        set_ptr(m, 0x7FFFFFu);
        rf8m_mock_reg_write(m, 3, 0x33u);
        check(get_ptr(m) == 0x800000u, "$7FFFFF writes advance to $800000");
        rf8m_mock_reg_write(m, 3, 0x44u);
        check(rf8m_mock_peek(m, 0x7FFFFFu) == 0x33u &&
              rf8m_mock_peek(m, 0u) == 0x44u &&
              m->data_writes == writes_before + 2,
              "post-wrap DATA write aliases block 0 byte 0 (modeled hazard)");
    }
    rf8m_mock_fill_block(m, 0, 0x5A);
    {
        uint8_t block0_first = rf8m_mock_peek(m, 0);
        rf8m_mock_set_present(m, 0);
        check(rf8m_mock_io_read(m, (uint16_t)(0xC080u + 7u * 16u)) == 0xFFu,
              "absent card reads open bus 0xFF");
        rf8m_mock_io_write(m, (uint16_t)(0xC080u + 7u * 16u + 3u), 0x99u);
        check(rf8m_mock_peek(m, 0) == block0_first && m->ro_violations == 0,
              "absent card ignores writes");
        rf8m_mock_set_present(m, 1);
    }

    /* ---- 2. ROM ID detection, both DIP-1 modes, zero reg access ---- */
    {
        static const struct {
            rf8m_rom_kind kind;
            int want_rc;
            uint8_t want_id;
            uint8_t want_match;
        } cases[] = {
            { RF8M_ROM_DIP1_ON_BYTES, RF8M_OK, RF8M_ROMID_DIP1_ON,
              RF8M_ROMID_BY_BYTES },
            { RF8M_ROM_DIP1_ON_CRC, RF8M_OK, RF8M_ROMID_DIP1_ON,
              RF8M_ROMID_BY_CRC16 },
            { RF8M_ROM_DIP1_OFF_BYTES, RF8M_OK, RF8M_ROMID_DIP1_OFF,
              RF8M_ROMID_BY_BYTES },
            { RF8M_ROM_DIP1_OFF_CRC, RF8M_OK, RF8M_ROMID_DIP1_OFF,
              RF8M_ROMID_BY_CRC16 },
            { RF8M_ROM_SOFTSP, RF8M_ERR_NODEV, 0, 0 },
            { RF8M_ROM_A2PICO2, RF8M_ERR_NODEV, 0, 0 },
            { RF8M_ROM_A2PICO2_CRC, RF8M_ERR_NODEV, 0, 0 },
            { RF8M_ROM_BAD_HEADER, RF8M_ERR_NODEV, 0, 0 },
            { RF8M_ROM_UNKNOWN_ID, RF8M_ERR_NODEV, 0, 0 }
        };
        unsigned k;
        int all_ok = 1;
        for (k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
            rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
            rf8m_mock_build_rom(m, cases[k].kind);
            init_ctx(&ctx, m);
            bus = make_bus(&ctx);
            memset(&card, 0, sizeof(card));
            rc = rf8m_open(&card, 7, 0, 16384, 0, RF8M_SHAPE_SIMPLE, &bus);
            if (rc != cases[k].want_rc ||
                (rc == RF8M_OK &&
                 (card.rom_id != cases[k].want_id ||
                  card.rom_match != cases[k].want_match)) ||
                m->reg_writes != 0 || m->reg_reads != 0 ||
                m->data_reads != 0 || m->data_writes != 0) {
                all_ok = 0;
                printf("  ROM case %u rc=%d regs=%u/%u data=%u/%u\n", k,
                       rc, m->reg_reads, m->reg_writes,
                       m->data_reads, m->data_writes);
            }
        }
        check(all_ok, "ROM ID accepts both synthetic a2e0-contract DIP-1 "
                      "byte/CRC fixtures and refuses overlapping "
                      "SoftSoftSP/A2Pico/A2retro (full-page scan), A2Pico2 "
                      "CRC $B67E, bad header/unknown with zero register or "
                      "DATA accesses");

        /* Explicitly prove writable rf8m_open also stays zero-register-write
         * for BOTH synthetic DIP-1 contract fixtures; SRAM layout is a
         * separate guard. */
        {
            static const rf8m_rom_kind rk[2] = {
                RF8M_ROM_DIP1_ON_BYTES, RF8M_ROM_DIP1_OFF_BYTES
            };
            static const uint8_t rid[2] = {
                RF8M_ROMID_DIP1_ON, RF8M_ROMID_DIP1_OFF
            };
            unsigned q;
            int wok = 1;
            for (q = 0; q < 2u; ++q) {
                rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
                rf8m_mock_build_rom(m, rk[q]);
                init_ctx(&ctx, m);
                bus = make_bus(&ctx);
                memset(&card, 0, sizeof(card));
                rc = rf8m_open(&card, 7, 0, 16384, 1, 0, &bus);
                if (rc != RF8M_OK || card.rom_id != rid[q] ||
                    m->reg_writes != 0 || m->reg_reads != 0 ||
                    m->data_reads != 0 || m->data_writes != 0)
                    wok = 0;
            }
            check(wok, "writable rf8m_open accepts BOTH synthetic DIP-1 "
                       "contract fixtures with zero register writes and zero "
                       "DATA accesses");
        }

        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        rf8m_mock_set_present(m, 0);
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        rc = rf8m_open(&card, 7, 0, 16384, 0, RF8M_SHAPE_SIMPLE, &bus);
        check(rc == RF8M_ERR_NODEV, "absent card refused -ENODEV");
        rf8m_mock_free(m);
    }

    /* ---- 3. Open validation ---- */
    {
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        memset(&card, 0, sizeof(card));
        check(rf8m_open(&card, 0, 0, 1, 0, 0, &bus) == RF8M_ERR_INVAL &&
              rf8m_open(&card, 3, 0, 1, 0, 0, &bus) == RF8M_ERR_INVAL &&
              rf8m_open(&card, 8, 0, 1, 0, 0, &bus) == RF8M_ERR_INVAL,
              "invalid slots 0, 3, 8 refused -EINVAL");
        check(rf8m_open(&card, 7, 0, 0, 0, 0, &bus) == RF8M_ERR_RANGE &&
              rf8m_open(&card, 7, 0, 16385, 0, 0, &bus) == RF8M_ERR_RANGE &&
              rf8m_open(&card, 7, 16384, 1, 0, 0, &bus) == RF8M_ERR_RANGE &&
              rf8m_open(&card, 7, 16000, 385, 0, 0, &bus) == RF8M_ERR_RANGE &&
              rf8m_open(&card, 7, 0xFFFFFFFFu, 1, 0, 0, &bus) ==
                  RF8M_ERR_RANGE,
              "extent overflow/wrap (start+num > 16384, num 0/>16384) refused "
              "-ERANGE");
        check(rf8m_open(&card, 7, 16000, 384, 0, 0, &bus) == RF8M_OK,
              "extent ending exactly at block 16384 accepted");
        check(rf8m_open(&card, 7, 0, 1, 0, 9, &bus) == RF8M_ERR_INVAL,
              "unknown transfer shape refused -EINVAL");
        check(m->reg_reads == 0 && m->reg_writes == 0 &&
              m->data_reads == 0 && m->data_writes == 0,
              "validation failures issue zero register/data accesses");
        rf8m_mock_free(m);
    }

    /* ---- 4. Boundary blocks, all shapes, extent isolation ---- */
    {
        static const uint32_t blocks[] = {
            0u, 1u, 127u, 128u, 2047u, 2048u, 8191u, 8192u, 16383u
        };
        int all_ok = 1;
        for (s = 0; s < 3; ++s) {
            rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
            m->writable_enabled = 1;
            m->writable_start_block = 0;
            m->writable_blocks = 16384;
            init_ctx(&ctx, m);
            bus = make_bus(&ctx);
            memset(&card, 0, sizeof(card));
            rc = rf8m_open(&card, 7, 0, 16384, 1, (uint8_t)s, &bus);
            if (rc != RF8M_OK) { all_ok = 0; continue; }
            for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i)
                rf8m_mock_fill_block(m, blocks[i], (uint8_t)(0x11u + i));
            for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
                unsigned q;
                int in_list = 0;
                uint32_t nb = blocks[i] + 1u;
                if (nb >= 16384u)
                    continue;
                for (q = 0; q < sizeof(blocks) / sizeof(blocks[0]); ++q)
                    if (blocks[q] == nb)
                        in_list = 1;
                if (!in_list)
                    rf8m_mock_fill_block(m, nb, (uint8_t)(0x90u + i));
            }
            for (i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
                unsigned j;
                uint8_t seed = (uint8_t)(0x11u + i);
                rc = rf8m_read_blocks(&card, blocks[i], buf, 1);
                if (rc != RF8M_OK) { all_ok = 0; continue; }
                for (j = 0; j < 512u; ++j)
                    if (buf[j] != (uint8_t)(seed + j * 31u))
                        all_ok = 0;
                for (j = 0; j < 512u; ++j)
                    pat[j] = (uint8_t)(0xC0u + i * 7u + j * 13u);
                rc = rf8m_write_blocks(&card, blocks[i], pat, 1);
                if (rc != RF8M_OK) { all_ok = 0; continue; }
                for (j = 0; j < 512u; ++j)
                    if (rf8m_mock_peek(m, blocks[i] * 512u + j) != pat[j])
                        all_ok = 0;
                /* Neighbor sentinel must be untouched; block 16383 must
                 * not impose a bit-23 alias access at 16384. */
                if (blocks[i] + 1u < 16384u) {
                    unsigned q;
                    int in_list = 0;
                    for (q = 0; q < sizeof(blocks) / sizeof(blocks[0]); ++q)
                        if (blocks[q] == blocks[i] + 1u)
                            in_list = 1;
                    if (!in_list) {
                        for (j = 0; j < 512u; ++j)
                            if (rf8m_mock_peek(m,
                                    (blocks[i] + 1u) * 512u + j) !=
                                (uint8_t)((0x90u + i) + j * 31u))
                                all_ok = 0;
                    }
                }
                if (blocks[i] == 16383u && m->alias_accesses != 0)
                    all_ok = 0;
            }
            rf8m_mock_free(m);
        }
        check(all_ok, "boundary blocks 0/1/127/128/2047/2048/8191/8192/16383 "
                      "read/write exactly, all shapes, neighbor sentinels "
                      "untouched");

        /* Sub-extent [100, 108) isolation. */
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        m->writable_enabled = 1;
        m->writable_start_block = 100;
        m->writable_blocks = 8;
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        memset(&card, 0, sizeof(card));
        check(rf8m_open(&card, 7, 100, 8, 1, RF8M_SHAPE_UNROLL8, &bus) ==
              RF8M_OK, "sub-extent card open [100,108)");
        rf8m_mock_fill_block(m, 99, 0xE1);
        rf8m_mock_fill_block(m, 108, 0xE2);
        for (i = 0; i < 512u; ++i)
            pat[i] = (uint8_t)(i ^ 0x5Au);
        check(rf8m_write_blocks(&card, 0, pat, 1) == RF8M_OK &&
              rf8m_write_blocks(&card, 7, pat, 1) == RF8M_OK &&
              rf8m_read_blocks(&card, 0, buf, 1) == RF8M_OK &&
              memcmp(buf, pat, 512) == 0,
              "sub-extent block 0 and 7 write/read inside disposable extent");
        {
            int untouched = 1;
            for (i = 0; i < 512u; ++i) {
                if (rf8m_mock_peek(m, 99u * 512u + i) !=
                    (uint8_t)(0xE1u + i * 31u))
                    untouched = 0;
                if (rf8m_mock_peek(m, 108u * 512u + i) !=
                    (uint8_t)(0xE2u + i * 31u))
                    untouched = 0;
            }
            check(untouched, "extent neighbors [99] and [108] untouched");
        }
        check(rf8m_read_blocks(&card, 8, buf, 1) == RF8M_ERR_RANGE &&
              rf8m_write_blocks(&card, 8, pat, 1) == RF8M_ERR_RANGE,
              "extent-relative block 8 refused -ERANGE");
        rf8m_mock_free(m);
    }

    /* ---- 5. Rejected wrap attempts leave block 0 untouched ---- */
    {
        uint32_t r0, w0, reg0;
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        m->writable_enabled = 1;
        m->writable_start_block = 0;
        m->writable_blocks = 16384;
        rf8m_mock_fill_block(m, 0, 0x33);
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        memset(&card, 0, sizeof(card));
        check(rf8m_open(&card, 7, 0, 16384, 1, RF8M_SHAPE_SIMPLE, &bus) ==
              RF8M_OK, "full 16384-block extent opens");
        r0 = m->data_reads; w0 = m->data_writes; reg0 = m->reg_writes;
        check(rf8m_read_blocks(&card, 16384, buf, 1) == RF8M_ERR_RANGE &&
              rf8m_write_blocks(&card, 16384, pat, 1) == RF8M_ERR_RANGE &&
              rf8m_read_blocks(&card, 16383, buf, 2) == RF8M_ERR_RANGE &&
              rf8m_write_blocks(&card, 0xFFFFFFFFu, pat, 1) ==
                  RF8M_ERR_RANGE &&
              rf8m_read_blocks(&card, 1, buf, 0xFFFFFFFFu) == RF8M_ERR_RANGE &&
              rf8m_write_blocks(&card, 0, pat, 0) == RF8M_OK,
              "block 16384 / wrap / count-overflow rejected -ERANGE");
        check(m->data_reads == r0 && m->data_writes == w0 &&
              m->reg_writes == reg0 &&
              rf8m_mock_peek(m, 0) == 0x33 &&
              m->alias_accesses == 0,
              "rejected accesses issue zero hardware I/O and leave block 0 "
              "sentinel untouched");
        rf8m_mock_free(m);
    }

    /* ---- 6. Read-only default, explicit writable, duplicate I/O ---- */
    {
        uint32_t r0, w0, reg0;
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        m->writable_enabled = 1;
        m->writable_start_block = 0;
        m->writable_blocks = 16384;
        rf8m_mock_fill_block(m, 0, 0x77);
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        memset(&card, 0, sizeof(card));
        check(rf8m_open(&card, 7, 0, 16384, 0, RF8M_SHAPE_UNROLL8, &bus) ==
              RF8M_OK, "read-only default card opens");
        memset(pat, 0xAA, 512);
        {
            rf8m_card absent;
            memset(&absent, 0, sizeof(absent));
            check(rf8m_write_blocks(NULL, 0, pat, 1) == RF8M_ERR_NODEV &&
                  rf8m_read_blocks(NULL, 0, buf, 1) == RF8M_ERR_NODEV &&
                  rf8m_write_blocks(&absent, 0, pat, 1) == RF8M_ERR_NODEV,
                  "NULL/unopened write and read return -ENODEV before -EROFS");
        }
        r0 = m->data_reads; w0 = m->data_writes; reg0 = m->reg_writes;
        rc = rf8m_write_blocks(&card, 0, pat, 1);
        check(rc == RF8M_ERR_ROFS && rc == -EROFS &&
              m->data_writes == w0 && m->reg_writes == reg0 &&
              m->ro_violations == 0 &&
              rf8m_mock_peek(m, 0) == 0x77u,
              "write on read-only default fails -EROFS with zero I/O, "
              "memory untouched");
        r0 = m->data_reads; w0 = m->data_writes; reg0 = m->reg_writes;
        rc = rf8m_read_blocks(&card, 0, buf, 1);
        check(rc == RF8M_OK && m->data_reads == r0 + 512u &&
              m->data_writes == w0 && m->reg_writes == reg0 + 6u,
              "512 B read issues exactly 512 DATA reads, 0 writes, 6 ADDR "
              "writes (2 chunks x 3)");
        w0 = m->data_writes; r0 = m->data_reads; reg0 = m->reg_writes;
        rc = rf8m_write_blocks(&card, 0, pat, 1);
        check(rc == RF8M_ERR_ROFS && m->data_writes == w0,
              "read-only write attempt repeats zero DATA writes");
        /* Explicit writable open. */
        rc = rf8m_open(&card, 7, 0, 16384, 1, RF8M_SHAPE_SIMPLE, &bus);
        w0 = m->data_writes; r0 = m->data_reads; reg0 = m->reg_writes;
        rc = rf8m_write_blocks(&card, 0, pat, 1);
        check(rc == RF8M_OK && m->data_writes == w0 + 512u &&
              m->data_reads == r0 && m->reg_writes == reg0 + 6u &&
              m->ro_violations == 0 && m->out_of_extent_writes == 0,
              "explicit writable 512 B write issues exactly 512 DATA writes, "
              "0 reads, 6 ADDR writes");
        check(ctx.other_writes == 0 && m->other_io_touches == 0 &&
              ctx.ramrd == 0x01 && ctx.ramwrt == 0x02 &&
              ctx.altzp == 0x04 && ctx.lcbank == 0x08,
              "bank/softswitch state and non-slot I/O untouched");
        rf8m_mock_free(m);
    }

    /* ---- 7. IRQ/preemption address clobber + save/re-seek invariant ---- */
    {
        int all_ok = 1;
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        m->writable_enabled = 1;
        m->writable_start_block = 0;
        m->writable_blocks = 16384;
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        memset(&card, 0, sizeof(card));
        rc = rf8m_open(&card, 7, 0, 16384, 1, RF8M_SHAPE_UNROLL8, &bus);
        check(rc == RF8M_OK, "interleaved card opens");
        for (i = 0; i < sizeof(pat); ++i)
            pat[i] = (uint8_t)(i * 19u + 0x21u);
        m->disturb_after = 256u;       /* clobber at every chunk boundary */
        m->next_disturb = 256u;
        m->disturb_l = 0xAAu;
        m->disturb_m = 0x55u;
        m->disturb_h = 0x01u;
        rc = rf8m_write_blocks(&card, 3, pat, 4);
        if (rc != RF8M_OK)
            all_ok = 0;
        check(m->irq_injections >= 8 && m->crit_entries == 8 &&
              m->crit_exits == 8 && m->crit_depth == 0,
              "4-block write wrapped 8 chunks and took >=8 IRQ clobbers "
              "between chunks");
        memset(buf, 0, sizeof(buf));
        rc = rf8m_read_blocks(&card, 3, buf, 4);
        if (rc != RF8M_OK)
            all_ok = 0;
        if (memcmp(buf, pat, sizeof(pat)) != 0)
            all_ok = 0;
        for (i = 0; i < sizeof(pat); ++i)
            if (rf8m_mock_peek(m, 3u * 512u + i) != pat[i])
                all_ok = 0;
        check(all_ok, "data survives ADDRL/M/H clobber at every chunk boundary "
                      "(re-seek invariant)");
        /* Pending IRQ cannot clobber inside a critical section. */
        m->disturb_after = 0;
        m->crit_depth = 1;
        m->irq_pending = 0;
        rf8m_mock_clobber_addr(m, 0x11u, 0x22u, 0x33u);
        check(m->irq_pending == 1 && m->addr_h != 0x33u,
              "IRQ clobber is deferred while crit_depth > 0");
        m->crit_depth = 0;
        rf8m_mock_maybe_disturb(m);
        check(m->addr_h == 0x01u && m->irq_pending == 0,
              "deferred IRQ clobber lands at critical-section exit");
        /* Interleaved caller re-seek between separate driver calls. */
        rf8m_mock_clobber_addr(m, 0xDEu, 0xADu, 0x04u);
        memset(buf, 0, sizeof(buf));
        rc = rf8m_read_blocks(&card, 5, buf, 1);
        check(rc == RF8M_OK &&
              memcmp(buf, pat + 2u * 512u, 512) == 0,
              "interleaved caller re-seek recovers after manual ADDR clobber");
        rf8m_mock_free(m);
    }

    /* ---- 7b. Non-NULL fast copy hooks incl. 64 B read_abs_range chunks ---- */
    {
        uint32_t r0, w0;
        int hook_ok = 1;
        rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
        m->writable_enabled = 1;
        m->writable_start_block = 0;
        m->writable_blocks = 16384;
        rf8m_mock_set_media_layout(m, RF8M_MEDIA_RAW_ZERO);
        init_ctx(&ctx, m);
        bus = make_bus(&ctx);
        bus.copy_in = h_copy_in;
        bus.copy_out = h_copy_out;
        memset(&card, 0, sizeof(card));
        rc = rf8m_open(&card, 7, 0, 16384, 1, RF8M_SHAPE_UNROLL8, &bus);
        if (rc != RF8M_OK)
            hook_ok = 0;
        rf8m_mock_fill_block(m, 10, 0x5C);
        for (i = 0; i < 512u; ++i)
            pat[i] = (uint8_t)(i * 23u + 0x41u);
        r0 = m->data_reads; w0 = m->data_writes;
        rc = rf8m_read_blocks(&card, 10, buf, 1);
        if (rc != RF8M_OK || ctx.copy_in_calls != 2u ||
            m->data_reads != r0 + 512u || m->data_writes != w0)
            hook_ok = 0;
        for (i = 0; i < 512u; ++i)
            if (buf[i] != (uint8_t)(0x5Cu + i * 31u))
                hook_ok = 0;
        r0 = m->data_reads; w0 = m->data_writes;
        rc = rf8m_write_blocks(&card, 11, pat, 1);
        if (rc != RF8M_OK || ctx.copy_out_calls != 2u ||
            m->data_writes != w0 + 512u || m->data_reads != r0)
            hook_ok = 0;
        for (i = 0; i < 512u; ++i)
            if (rf8m_mock_peek(m, 11u * 512u + i) != pat[i])
                hook_ok = 0;
        ctx.copy_in_64 = 0;
        r0 = m->data_reads; w0 = m->data_writes;
        rc = rf8m_layout_check(&card, 0);
        if (rc != RF8M_OK || ctx.copy_in_64 != 16u ||
            m->data_reads != r0 + 1024u || m->data_writes != w0)
            hook_ok = 0;
        check(hook_ok, "non-NULL copy_in/copy_out hooks dispatch block "
                       "transfers and 16 x 64 B layout_check chunks exactly");
        rf8m_mock_free(m);
    }

    /* ---- 8. SRAM block-0/1 layout guard (A2-4048 red-team fix) ---- */
    {
        static const rf8m_media_layout bad_layouts[2] = {
            RF8M_MEDIA_PRODOS, RF8M_MEDIA_RPM
        };
        static const rf8m_media_layout raw_layouts[2] = {
            RF8M_MEDIA_RAW_ZERO, RF8M_MEDIA_RAW_FF
        };
        unsigned k;
        int all_ok = 1;

        for (k = 0; k < 2u; ++k) {
            uint32_t w0, r0;
            rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
            rf8m_mock_build_rom(m, RF8M_ROM_DIP1_ON_BYTES);
            rf8m_mock_set_media_layout(m, bad_layouts[k]);
            init_ctx(&ctx, m);
            bus = make_bus(&ctx);
            memset(&card, 0, sizeof(card));

            /* Read-only inspection is allowed, zero DATA writes. */
            rc = rf8m_open(&card, 7, 0, 16384, 0, 0, &bus);
            r0 = m->data_reads; w0 = m->data_writes;
            if (rc != RF8M_OK || rf8m_layout_check(&card, 0) != RF8M_OK ||
                m->data_writes != w0 || m->data_reads <= r0)
                all_ok = 0;

            /* Writable extent covering blocks 0..1 is refused. */
            rc = rf8m_open(&card, 7, 0, 16384, 1, 0, &bus);
            w0 = m->data_writes;
            if (rc != RF8M_OK ||
                rf8m_layout_check(&card, 0) != RF8M_ERR_LAYOUT ||
                rf8m_layout_check(&card, 0) != -EOPNOTSUPP ||
                m->data_writes != w0)
                all_ok = 0;
            /* Explicit allow_raw_disposable opt-in succeeds. */
            if (rf8m_layout_check(&card, 1) != RF8M_OK ||
                m->data_writes != w0)
                all_ok = 0;
            /* Extent starting at block 2 (non-overlapping 1 KiB) allowed. */
            rc = rf8m_open(&card, 7, 2, 8, 1, 0, &bus);
            if (rc != RF8M_OK || rf8m_layout_check(&card, 0) != RF8M_OK)
                all_ok = 0;
            /* Extent starting at block 1 overlaps metadata block 1. */
            rc = rf8m_open(&card, 7, 1, 1, 1, 0, &bus);
            if (rc != RF8M_OK ||
                rf8m_layout_check(&card, 0) != RF8M_ERR_LAYOUT)
                all_ok = 0;
        }
        check(all_ok, "SRAM ProDOS/RPM non-zero metadata: read-only inspection "
                      "OK; writable blocks 0..1 refused -EOPNOTSUPP (zero DATA "
                      "writes) unless allow_raw_disposable or start_block>=2");

        all_ok = 1;
        for (k = 0; k < 2u; ++k) {
            rf8m_mock_free(m);
        rf8m_mock_init(m, 7);
            rf8m_mock_build_rom(m, RF8M_ROM_DIP1_OFF_BYTES);
            rf8m_mock_set_media_layout(m, raw_layouts[k]);
            init_ctx(&ctx, m);
            bus = make_bus(&ctx);
            memset(&card, 0, sizeof(card));
            rc = rf8m_open(&card, 7, 0, 16384, 1, 0, &bus);
            if (rc != RF8M_OK || rf8m_layout_check(&card, 0) != RF8M_OK)
                all_ok = 0;
        }
        check(all_ok, "SRAM uniformly raw media (all $00 or all $FF) allows "
                      "writable extent covering block 0");
        rf8m_mock_free(m);
    }

    check(strcmp(rf8m_strerror(RF8M_ERR_ROFS), "-EROFS") == 0 &&
          strcmp(rf8m_strerror(RF8M_OK), "ok") == 0,
          "rf8m_strerror maps key codes");

    free(m);
    if (failures) {
        printf("test_rf8m_blk: FAIL (%d of %d checks failed)\n",
               failures, checks);
        return 1;
    }
    printf("test_rf8m_blk: PASS (%d checks)\n", checks);
    return 0;
}
