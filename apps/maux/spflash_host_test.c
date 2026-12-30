/* Host unit tests for spflash_core.h (A2-1296): pure C, no maux SDK.
 * Wire vectors are byte-exact against a2flash.py frame()/crc_hqx.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux spflash_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "spflash_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond) {
        printf("ok: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

static unsigned char buf[SP_FRAME_MAX];
static unsigned char data[SP_DATA_MAX];

/* a2flash.py: frame('S',0,pack('<BBHH',2,0,0,3)) */
static const unsigned char vec_s[] = {
    0x41,0x46,0x53,0x00, 0x00,0x00,0x06,0x00, 0x02,0x00,0x00,0x00,0x03,0x00, 0x58,0x9d
};
/* a2flash.py: frame('F',2,b'') */
static const unsigned char vec_f[] = {
    0x41,0x46,0x46,0x00, 0x02,0x00,0x00,0x00, 0x6d,0xf6
};
/* a2flash.py: frame('A',0,b'\x00\x00\x01\x00\x01') */
static const unsigned char vec_a[] = {
    0x41,0x46,0x41,0x00, 0x00,0x00,0x05,0x00, 0x00,0x00,0x01,0x00,0x01, 0xeb,0x23
};

static void test_crc(void)
{
    check(spflash_crc16((const unsigned char *)"", 0) == 0xFFFF, "crc empty = FFFF");
    check(spflash_crc16((const unsigned char *)"123456789", 9) == 0x29B1,
          "crc CCITT-FALSE check value 29B1 (crc_hqx)");
}

static void test_frame_vectors(void)
{
    struct spflash_frame fr;
    unsigned n;

    n = spflash_build('S', 0, vec_s + 8, 6, buf, sizeof buf);
    check(n == sizeof vec_s && memcmp(buf, vec_s, n) == 0, "build START == a2flash.py frame");
    n = spflash_build('F', 2, 0, 0, buf, sizeof buf);
    check(n == sizeof vec_f && memcmp(buf, vec_f, n) == 0, "build FINISH == a2flash.py frame");
    n = spflash_build('A', 0, vec_a + 8, 5, buf, sizeof buf);
    check(n == sizeof vec_a && memcmp(buf, vec_a, n) == 0, "build ACK == a2flash.py frame");

    /* full-size DATA frame (1024-byte body) round-trips */
    memset(data, 0xAA, sizeof data);
    n = spflash_build('D', 1, data, SP_DATA_MAX, buf, sizeof buf);
    check(n == SP_FRAME_MAX, "build DATA 1024 frame length");
    check(spflash_parse(buf, n, 1, &fr) == 0 && fr.kind == 'D' && fr.seq == 1 &&
              fr.len == SP_DATA_MAX && memcmp(fr.body, data, SP_DATA_MAX) == 0,
          "parse DATA 1024 round-trip");

    /* damaged CRC is detected; unchecked parse still frames it (NOCRC) */
    buf[n - 1] ^= 0xFF;
    check(spflash_parse(buf, n, 1, &fr) == -2, "bad CRC detected");
    check(spflash_parse(buf, n, 0, &fr) == 0, "NOCRC parse skips CRC");
    buf[n - 1] ^= 0xFF;

    /* truncation, bad magic, trailing junk are not frames */
    check(spflash_parse(buf, n - 1, 1, &fr) == -1, "short frame rejected");
    buf[0] = 'X';
    check(spflash_parse(buf, n, 1, &fr) == -1, "bad magic rejected");
    buf[0] = 'A';
    check(spflash_build('D', 0, data, 10, buf, 5) == 0, "cap too small refused");
}

static void test_guard(void)
{
    check(spflash_unit_valid(1) && spflash_unit_valid(8), "units 1 and 8 valid");
    check(!spflash_unit_valid(0) && !spflash_unit_valid(9) && !spflash_unit_valid(-1),
          "units 0, 9, -1 invalid");
    check(spflash_guard_write(2, 1) == SP_GUARD_OK, "unit 2 beside root 1 allowed");
    check(spflash_guard_write(8, 1) == SP_GUARD_OK, "unit 8 beside root 1 allowed");
    check(spflash_guard_write(1, 1) == SP_GUARD_ROOT, "root unit itself refused");
    check(spflash_guard_write(0, 1) == SP_GUARD_RANGE, "unit 0 refused");
    check(spflash_guard_write(9, 1) == SP_GUARD_RANGE, "unit 9 refused");
    check(spflash_guard_write(2, -1) == SP_GUARD_ROOT_UNKNOWN, "unknown root fails closed");
    check(spflash_guard_write(2, 0) == SP_GUARD_ROOT_UNKNOWN, "root 0 fails closed");
    check(spflash_guard_write(2, 99) == SP_GUARD_ROOT_UNKNOWN, "root 99 fails closed");

    check(spflash_match_root_volume("MAUX", "MAUX", "MINIX") == 1,
          "volume match unit1");
    check(spflash_match_root_volume("MINIX", "MAUX", "MINIX") == 2,
          "volume match unit2");
    check(spflash_match_root_volume("maux", "MAUX", "") == 1,
          "volume match is case-insensitive, empty unit2 skipped");
    check(spflash_match_root_volume("MAUX2", "MAUX", "MAU") == -1,
          "prefix is not a match");
    check(spflash_match_root_volume("", "MAUX", "MINIX") == -1,
          "empty volume -> unknown");
    check(spflash_match_root_volume("MAUX", NULL, NULL) == -1,
          "no online names -> unknown");
    check(spflash_match_root_volume("MAUX", "", "MINIX") == -1,
          "empty unit1 name does not match");
    check(spflash_unit_from_devbyte(0x50) == 1, "devbyte $50 (slot5 drv1) -> unit 1");
    check(spflash_unit_from_devbyte(0xD0) == 2, "devbyte $D0 (slot5 drv2) -> unit 2");
    check(spflash_unit_from_devbyte(0x10) == -1, "devbyte slot1 -> unknown");
    check(spflash_unit_from_devbyte(0) == -1, "devbyte 0 -> unknown");
}

static void start_body(unsigned char b[6], unsigned unit, unsigned flags,
                       unsigned first, unsigned blocks)
{
    b[0] = (unsigned char)unit;
    b[1] = (unsigned char)flags;
    sp_wr16(b + 2, (unsigned short)first);
    sp_wr16(b + 4, (unsigned short)blocks);
}

static void test_session(void)
{
    struct spflash_session s;
    struct spflash_frame fr;
    unsigned char sb[6];
    int err = 0, v;

    spflash_session_init(&s);
    start_body(sb, 2, 0, 0, 3);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0, "START unit2 root1 ok");
    check(s.state == SP_ST_DATA && s.npkts == 2 && s.blocks == 3, "START sets npkts=2");
    /* ACK body: 0, unit_blocks<LE24=2048>, version 1 */
    check(spflash_parse(buf, sp_rd16(buf + 6) + SP_OVERHEAD, 1, &fr) == 0 &&
              fr.kind == 'A' && fr.len == 5 && fr.body[1] == 0x00 && fr.body[2] == 0x08 &&
              fr.body[3] == 0 && fr.body[4] == 1,
          "START ACK carries unit size + version");

    /* seq 1 first: E_SEQ answer naming expected 0 (host rewind rule) */
    v = spflash_data(&s, 1, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_SEQ, "ahead DATA -> SEQ verdict");
    check(spflash_parse(buf, sp_rd16(buf + 6) + SP_OVERHEAD, 1, &fr) == 0 &&
              fr.kind == 'E' && fr.body[0] == SP_E_SEQ && sp_rd16(fr.body + 2) == 0,
          "E_SEQ body names expected 0");

    /* in-order seq 0, 1024 bytes = 2 blocks */
    v = spflash_data(&s, 0, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_ACCEPT && spflash_data_blocks(&s) == 2, "DATA seq0 accepted, 2 blocks");
    spflash_wrote(&s);
    check(s.written == 2 && s.expected == 1, "wrote advances written/expected");

    /* duplicate seq 0: re-ACK, no rewrite */
    v = spflash_data(&s, 0, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_DUPLICATE, "duplicate DATA re-ACKed only");

    /* wrong length for the final lone block */
    v = spflash_data(&s, 1, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_ERR && err == SP_E_FRAME, "final block wrong length refused");
    v = spflash_data(&s, 1, data, 512, buf, sizeof buf, &err);
    check(v == SP_DATA_ACCEPT && spflash_data_blocks(&s) == 1, "final lone block accepted");
    spflash_wrote(&s);

    check(spflash_finish(&s, buf, sizeof buf) == 0, "FINISH ok");
    check(spflash_parse(buf, sp_rd16(buf + 6) + SP_OVERHEAD, 1, &fr) == 0 &&
              fr.kind == 'A' && fr.len == 3 && sp_rd16(fr.body + 1) == 3,
          "FINISH ACK reports 3 written");
    check(spflash_finish(&s, buf, sizeof buf) == 0, "repeated FINISH answered again");
}

static void test_refusals(void)
{
    struct spflash_session s;
    unsigned char sb[6];
    int err = 0, v;

    spflash_session_init(&s);
    start_body(sb, 1, SP_FL_UNIT1, 0, 4);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == SP_E_UNIT,
          "START on root unit refused even with FL_UNIT1 (no bypass)");
    check(s.state == SP_ST_IDLE, "refused START leaves session idle");

    start_body(sb, 2, 0, 0, 4);
    check(spflash_start(&s, sb, 6, -1, 2048, 1, buf, sizeof buf) == SP_E_UNIT,
          "START with unknown root refused (fail closed)");

    start_body(sb, 0, 0, 0, 4);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == SP_E_UNIT,
          "START unit 0 refused");
    start_body(sb, 9, 0, 0, 4);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == SP_E_UNIT,
          "START unit 9 refused");

    start_body(sb, 2, 0, 0, 4);
    check(spflash_start(&s, sb, 6, 1, 2048, 0, buf, sizeof buf) == SP_E_PROT,
          "write-protected unit refused");
    check(spflash_start(&s, sb, 6, 1, 2, 1, buf, sizeof buf) == SP_E_SIZE,
          "image larger than unit refused");
    check(spflash_start(&s, sb, 5, 1, 2048, 1, buf, sizeof buf) == SP_E_FRAME,
          "short START body refused");

    /* DATA before START, and a held write failure */
    spflash_session_init(&s);
    v = spflash_data(&s, 0, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_ERR && err == SP_E_STATE, "DATA before START refused");

    start_body(sb, 3, 0, 10, 2);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0, "START unit3 root1 ok");
    v = spflash_data(&s, 0, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_ACCEPT, "DATA accepted before write");
    spflash_write_failed(&s, 0x2B);
    v = spflash_data(&s, 1, data, 1024, buf, sizeof buf, &err);
    check(v == SP_DATA_ERR && err == SP_E_WRITE, "held write failure reported next");
    check(spflash_finish(&s, buf, sizeof buf) == SP_E_WRITE, "FINISH with held failure -> E_WRITE");

    check(spflash_percent(0, 4) == 0 && spflash_percent(2, 4) == 50 &&
              spflash_percent(4, 4) == 100 && spflash_percent(0, 0) == 100,
          "percent math incl. empty image");
    check(spflash_check_crc(&s) == 1, "CRC required without NOCRC session");
    start_body(sb, 2, SP_FL_NOCRC, 0, 1);
    spflash_session_init(&s);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0, "START NOCRC ok");
    check(spflash_check_crc(&s) == 0, "CRC waived under FL_NOCRC");
}

static void test_chunked(void)
{
    struct spflash_session s;
    struct spflash_frame fr;
    unsigned char sb[6];
    unsigned char img[2048];
    unsigned i;
    int err = 0, v;

    for (i = 0; i < sizeof img; i++)
        img[i] = (unsigned char)(i * 7 + (i >> 8));

    spflash_session_init(&s);
    start_body(sb, 2, SP_FL_CHUNK, 0, 4);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0,
          "chunked START unit2 root1 ok");
    check(s.npkts == 16, "chunked npkts = 4 blocks x 4 chunks");
    check(SP_FRAME_CHUNK_MAX <= 255, "chunk frame fits the 255-byte mailbox");

    /* ahead first: E_SEQ naming chunk 0 */
    v = spflash_data_chunk(&s, 1, img + 128, 128, buf, sizeof buf, &err);
    check(v == SP_DATA_SEQ && sp_rd16(buf + 10) == 0, "chunk ahead -> E_SEQ wants 0");

    /* chunks 0..2 append without completing a block */
    for (i = 0; i < 3; i++) {
        v = spflash_data_chunk(&s, (unsigned short)i, img + i * 128, 128,
                               buf, sizeof buf, &err);
        check(v == SP_DATA_ACCEPT && s.assembled == (i + 1) * 128,
              "chunk appends into blockbuf");
    }
    /* duplicate chunk 2: re-ACK verdict, assembled unchanged */
    v = spflash_data_chunk(&s, 2, img + 256, 128, buf, sizeof buf, &err);
    check(v == SP_DATA_DUPLICATE && s.assembled == 384, "duplicate chunk not appended");

    /* wrong chunk length refused */
    v = spflash_data_chunk(&s, 3, img + 384, 64, buf, sizeof buf, &err);
    check(v == SP_DATA_ERR && err == SP_E_FRAME, "short chunk refused");

    v = spflash_data_chunk(&s, 3, img + 384, 128, buf, sizeof buf, &err);
    check(v == SP_CHUNK_BLOCK_READY && s.assembled == 512, "4th chunk completes block");
    check(memcmp(s.blockbuf, img, 512) == 0, "reassembled block equals image block 0");
    spflash_chunk_block_done(&s);
    check(s.written == 1 && s.assembled == 0, "block done advances written");

    /* remaining 3 blocks, then FINISH */
    for (i = 4; i < 16; i++) {
        v = spflash_data_chunk(&s, (unsigned short)i, img + i * 128, 128,
                               buf, sizeof buf, &err);
        if (v == SP_CHUNK_BLOCK_READY) {
            check(memcmp(s.blockbuf, img + s.written * 512, 512) == 0,
                  "reassembled block equals image block");
            spflash_chunk_block_done(&s);
        } else if (v != SP_DATA_ACCEPT) {
            check(0, "chunk accepted in order");
            break;
        }
    }
    check(s.written == 4 && s.expected == 16, "all 4 blocks written, 16 chunks");
    check(spflash_finish(&s, buf, sizeof buf) == 0, "chunked FINISH ok");
    check(spflash_parse(buf, sp_rd16(buf + 6) + SP_OVERHEAD, 1, &fr) == 0 &&
              sp_rd16(fr.body + 1) == 4,
          "chunked FINISH ACK reports 4 written");

    /* oversize chunked image refused at START (seq would wrap) */
    spflash_session_init(&s);
    start_body(sb, 2, SP_FL_CHUNK, 0, 20000);
    check(spflash_start(&s, sb, 6, 1, 0, 1, buf, sizeof buf) == SP_E_SIZE,
          "chunked START over seq space refused");

    /* mid-block FINISH and held write failure */
    spflash_session_init(&s);
    start_body(sb, 2, SP_FL_CHUNK, 0, 1);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0, "chunked 1-block START");
    v = spflash_data_chunk(&s, 0, img, 128, buf, sizeof buf, &err);
    check(v == SP_DATA_ACCEPT, "first chunk accepted");
    check(spflash_finish(&s, buf, sizeof buf) == SP_E_SEQ, "mid-block FINISH refused");
    v = spflash_data_chunk(&s, 1, img + 128, 128, buf, sizeof buf, &err);
    v = spflash_data_chunk(&s, 2, img + 256, 128, buf, sizeof buf, &err);
    v = spflash_data_chunk(&s, 3, img + 384, 128, buf, sizeof buf, &err);
    check(v == SP_CHUNK_BLOCK_READY, "block ready before write");
    spflash_chunk_write_failed(&s, 0x2B);
    check(spflash_finish(&s, buf, sizeof buf) == SP_E_WRITE,
          "chunked held write failure at FINISH");
    v = spflash_data_chunk(&s, 4, img, 128, buf, sizeof buf, &err);
    check(v == SP_DATA_ERR && err == SP_E_WRITE, "chunked held failure reported on DATA");

    /* full-frame mode is untouched by chunk state */
    spflash_session_init(&s);
    start_body(sb, 2, 0, 0, 1);
    check(spflash_start(&s, sb, 6, 1, 2048, 1, buf, sizeof buf) == 0 &&
              s.npkts == 1 && !(s.flags & SP_FL_CHUNK),
          "full-frame START unchanged (npkts=1 for 1 block)");
}

/* A2-1337: SYS_DEVLIST slot/unit discovery, Minix superblock signatures and
 * the fail-closed root-unit precedence. Pure C: the same helpers the target
 * links, driven with synthetic device lists and images. */
static void sb_put16(unsigned char *p, unsigned v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void sb_put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
    p[2] = (unsigned char)(v >> 16);
    p[3] = (unsigned char)(v >> 24);
}

static void test_devlist(void)
{
    static const unsigned char one[] = {0x70};
    static const unsigned char two[] = {0x70, 0xF0};
    static const unsigned char mixed[] = {0x00, 0x70, 0xF0, 0x70, 0x80};
    static const unsigned char none[] = {0x00, 0x80};
    struct spflash_devset ds;
    unsigned s, u;

    check(spflash_dev_decode(0x70, 0, 0) == 1, "devlist $70 is a block device");
    check(spflash_dev_decode(0x00, 0, 0) == 0, "devlist $00 is not a device");
    check(spflash_dev_decode(0x80, 0, 0) == 0, "devlist $80 is not a device");
    check(spflash_dev_decode(0x70, &s, &u) && s == 7 && u == 1,
          "devlist $70 -> slot 7 unit 1");
    check(spflash_dev_decode(0xF0, &s, &u) && s == 7 && u == 2,
          "devlist $F0 -> slot 7 unit 2");
    check(spflash_dev_decode(0x50, &s, &u) && s == 5 && u == 1,
          "devlist $50 -> slot 5 unit 1 (hosted)");

    check(spflash_devset(one, sizeof one, 5, &ds) == 1 && ds.slot == 7 && ds.unit[0] == 1,
          "devset: single-unit direct-Minix card is slot 7 unit 1");
    check(spflash_devset(two, sizeof two, 5, &ds) == 2 && ds.slot == 7 &&
              ds.unit[0] == 1 && ds.unit[1] == 2,
          "devset: two-unit direct-Minix card is slot 7 units 1,2");
    check(spflash_devset(mixed, sizeof mixed, 5, &ds) == 2 && ds.slot == 7 && ds.n == 2,
          "devset: non-device bytes and duplicates collapse");
    check(spflash_devset(none, sizeof none, 5, &ds) == 0 && ds.slot == 5,
          "devset: no device -> fallback slot 5 (hosted)");
}

static void test_minix_sig(void)
{
    static unsigned char sb[1024], maps[2048];
    struct spflash_sbgeo g;
    struct spflash_sig a, b;

    memset(sb, 0, sizeof sb);
    memset(maps, 0, sizeof maps);
    sb_put16(sb + 0, 16);        /* s_ninodes */
    sb_put16(sb + 4, 1);         /* s_imap_blocks */
    sb_put16(sb + 6, 1);         /* s_zmap_blocks */
    sb_put16(sb + 8, 4);         /* s_firstdatazone */
    sb_put16(sb + 10, 0);        /* s_log_zone_size */
    sb_put16(sb + 16, 0x2478);   /* s_magic */
    sb_put16(sb + 18, 1);        /* s_state */
    sb_put32(sb + 20, 16);       /* s_zones */
    check(spflash_sb_parse(sb, &g) && g.valid && g.zones == 16 && g.ninodes == 16,
          "minix v2 superblock parses");
    check(spflash_sig_maps_bytes(&g) == 2048, "maps region = (imap+zmap)*1024");

    maps[0] = 0xFF;              /* imap bits 0..7 set */
    maps[1] = 0x01;              /* bit 8 set; bits 9..16 clear */
    /* ninodes (16) < imap capacity -> range [1..16] -> 8 free;
     * zones-firstdatazone (12) < zmap capacity -> [1..12] -> 12 free. */
    check(spflash_sig_fill(&g, maps, sizeof maps, &a) && a.valid, "signature fills");
    check(a.total_blocks == 16 && a.total_inodes == 16 && a.first_data_zone == 4 &&
              a.block_size == 1024 && a.state == 1,
          "signature geometry matches the superblock");
    check(a.free_inodes == 8, "free inodes counted from the imap");
    check(a.free_blocks == 12, "free blocks counted from the zmap");
    b = a;
    check(spflash_sig_equal(&a, &b), "identical signatures compare equal");
    b.free_blocks++;
    check(!spflash_sig_equal(&a, &b), "a free-count difference compares unequal");

    sb_put16(sb + 16, 0);
    check(!spflash_sb_parse(sb, &g) && !g.valid, "bad magic is not a Minix superblock");
    sb_put16(sb + 16, 0x2478);
    sb_put16(sb + 10, 1);
    check(!spflash_sb_parse(sb, &g), "a nonzero log_zone_size is rejected");
}

static void test_root_resolution(void)
{
    static const unsigned char one[] = {0x70};
    static const unsigned char two[] = {0x70, 0xF0};
    struct spflash_devset ds;
    struct spflash_sig mounted, s1, s2, ss[2], bad;
    struct spflash_root r;

    memset(&mounted, 0, sizeof mounted);
    mounted.valid = 1;
    mounted.total_blocks = 16384;
    mounted.free_blocks = 100;
    mounted.total_inodes = 1024;
    mounted.free_inodes = 900;
    mounted.block_size = 1024;
    mounted.first_data_zone = 26;
    mounted.state = 1;
    s1 = mounted;                 /* unit 1 carries the live mount */
    s2 = mounted;
    s2.free_blocks += 3;          /* unit 2 is a different volume */

    /* rule 1: hosted ProDOS volume name wins, and only by name */
    spflash_devset(one, sizeof one, 5, &ds);
    r = spflash_resolve_root("MAUX", "MAUX", "MINIX", &ds, &mounted, &s1);
    check(r.unit == 1 && r.via == SP_ROOT_NAME && r.slot == 7,
          "ProDOS volume match -> unit 1 by name");
    check(spflash_guard_write(r.unit, r.unit) == SP_GUARD_ROOT,
          "hosted root unit write refused");
    r = spflash_resolve_root("MAUX", "OTHER", "MINIX", &ds, &mounted, &s1);
    check(r.unit == -1, "a named prefix with no ONLINE match fails closed");

    /* rule 2: exactly one online unit -> the direct-Minix root */
    spflash_devset(one, sizeof one, 5, &ds);
    r = spflash_resolve_root("", "", "", &ds, &mounted, &s1);
    check(r.unit == 1 && r.via == SP_ROOT_SINGLE && r.slot == 7,
          "single-unit SYS_DEVLIST -> unit 1 (direct-Minix root)");
    check(spflash_guard_write(r.unit, r.unit) == SP_GUARD_ROOT,
          "direct-Minix root unit write refused");
    check(spflash_guard_write(2, r.unit) == SP_GUARD_OK,
          "a non-root unit is still writable");

    /* rule 3: multi-unit, the live mount matches exactly one unit */
    spflash_devset(two, sizeof two, 5, &ds);
    ss[0] = s1; ss[1] = s2;
    r = spflash_resolve_root("", "", "", &ds, &mounted, ss);
    check(r.unit == 1 && r.via == SP_ROOT_GEOM,
          "multi-unit vstatfs superblock match -> unit 1");
    check(spflash_guard_write(8, r.unit) == SP_GUARD_OK, "non-root write allowed");

    ss[0] = s1; ss[1] = s1;       /* both match: ambiguous */
    r = spflash_resolve_root("", "", "", &ds, &mounted, ss);
    check(r.unit == -1 && r.via == 0, "ambiguous multi-unit match fails closed");

    ss[0] = s2; ss[1] = s2;       /* neither matches */
    r = spflash_resolve_root("", "", "", &ds, &mounted, ss);
    check(r.unit == -1, "no multi-unit match fails closed");

    memset(&bad, 0, sizeof bad);  /* live mount unknown */
    ss[0] = s1; ss[1] = s2;
    r = spflash_resolve_root("", "", "", &ds, &bad, ss);
    check(r.unit == -1, "an unknown live mount fails closed");

    /* A2-1355: the real-silicon multi-unit catch -- booted on slot 5
     * unit 4, SYS_DEVLIST lists only s5d1/s5d2, and both A/B units hold
     * identical cloned images, so rules 1-3 above all fail closed
     * (root unit -1). The kernel stamp is the only unambiguous source. */
    {
        static const unsigned char s5two[] = {0x50, 0xD0};
        unsigned ks, ku;
        unsigned long stamp = 0x50530000ul | (4ul << 8) | 5ul;   /* slot5 unit4 */
        check(spflash_kernel_root_decode(stamp, &ks, &ku) && ks == 5 && ku == 4,
              "kernel stamp decodes slot 5 unit 4");
        check(!spflash_kernel_root_decode(0, &ks, &ku),
              "old-kernel reserved 0 -> no stamp");
        check(!spflash_kernel_root_decode(0x50530000ul, &ks, &ku),
              "stamp with slot 0/unit 0 rejected");
        check(!spflash_kernel_root_decode(0x50530000ul | (9ul << 8) | 5ul, &ks, &ku),
              "stamp with unit 9 rejected");
        check(!spflash_kernel_root_decode(0x50530000ul | (4ul << 8) | 8ul, &ks, &ku),
              "stamp with slot 8 rejected");
        check(!spflash_kernel_root_decode(0x12340405ul, &ks, &ku),
              "stamp with wrong magic rejected");

        spflash_devset(s5two, sizeof s5two, 5, &ds);
        ss[0] = s1; ss[1] = s1;       /* identical cloned A/B images */
        r = spflash_resolve_root("", "", "", &ds, &mounted, ss);
        check(r.unit == -1, "cloned A/B units stay ambiguous without the stamp");

        /* With the stamp spflash.c returns via SP_ROOT_KERNEL before
         * the devset/signature rules; pin the resulting guard here. */
        r.slot = ks; r.unit = (int)ku; r.via = SP_ROOT_KERNEL;
        check(r.unit == 4 && r.slot == 5 && r.via == SP_ROOT_KERNEL,
              "kernel-stamped root is unit 4 (slot 5)");
        check(spflash_guard_write(4, r.unit) == SP_GUARD_ROOT,
              "stamped root unit 4 write refused");
        check(spflash_guard_write(1, r.unit) == SP_GUARD_OK,
              "clone unit 1 beside stamped root 4 writable");
        check(spflash_guard_write(8, r.unit) == SP_GUARD_OK,
              "unit 8 beside stamped root 4 writable");
    }
}

int main(void)
{
    test_crc();
    test_frame_vectors();
    test_guard();
    test_session();
    test_refusals();
    test_chunked();
    test_devlist();
    test_minix_sig();
    test_root_resolution();
    printf("spflash: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
