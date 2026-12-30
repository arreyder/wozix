/* Host unit tests for cogsctl_core.h (A2-1360): pure C, no maux SDK and no
 * card. The reply vectors are hand-built from docs/hardware/a2cogs/techref.md
 * so a change to the opcode table, a reply layout or the meter thresholds
 * fails here before the tool is ever linked for the 6502.
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux cogsctl_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "cogsctl_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (cond)
        printf("ok: %s\n", what);
    else {
        printf("FAIL: %s\n", what);
        ++fails;
    }
}

/* ---- opcode framing ----------------------------------------------------- */
static void test_opcodes(void)
{
    check(COGS_OP_PING == 0x00 && COGS_OP_STATUS == 0x01 && COGS_OP_WIFI_SCAN == 0x02 &&
              COGS_OP_WIFI_JOIN == 0x03 && COGS_OP_WIFI_SAVE == 0x04 && COGS_OP_TIME == 0x05 &&
              COGS_OP_NETINFO == 0x08 && COGS_OP_TLS_INFO == 0x09 && COGS_OP_CARD_INFO == 0x0A &&
              COGS_OP_LOCALTIME == 0x0F && COGS_OP_HASH == 0x30 && COGS_OP_RANDOM == 0x31,
          "opcodes match techref.md");
}

/* ---- WIFI_JOIN/WIFI_SAVE request --------------------------------------- */
static void test_join_build(void)
{
    unsigned char buf[128];
    int n;

    n = cogs_join_build("Home", "secret", buf, sizeof buf);
    check(n == 2 + 4 + 6, "join payload length");
    check(buf[0] == 4 && memcmp(buf + 1, "Home", 4) == 0 && buf[5] == 6 &&
              memcmp(buf + 6, "secret", 6) == 0,
          "join payload bytes (ssid_len, ssid, psk_len, psk)");

    n = cogs_join_build("Open", "", buf, sizeof buf);
    check(n == 2 + 4 && buf[0] == 4 && buf[5] == 0, "an empty psk is an open network");

    check(cogs_join_build("", "x", buf, sizeof buf) == -1, "empty ssid refused");
    {
        char ssid[COGS_SSID_MAX + 1], psk[COGS_PSK_MAX + 1];
        memset(ssid, 'a', COGS_SSID_MAX);
        ssid[COGS_SSID_MAX] = '\0';
        memset(psk, 'p', COGS_PSK_MAX);
        psk[COGS_PSK_MAX] = '\0';
        check(cogs_join_build(ssid, psk, buf, sizeof buf) == 2 + 32 + 63,
              "32-byte ssid and 63-byte psk accepted");
    }
    {
        char ssid[COGS_SSID_MAX + 2];
        memset(ssid, 'a', COGS_SSID_MAX + 1);
        ssid[COGS_SSID_MAX + 1] = '\0';
        check(cogs_join_build(ssid, "", buf, sizeof buf) == -1, "33-byte ssid refused");
    }
    {
        char psk[COGS_PSK_MAX + 2];
        memset(psk, 'p', COGS_PSK_MAX + 1);
        psk[COGS_PSK_MAX + 1] = '\0';
        check(cogs_join_build("x", psk, buf, sizeof buf) == -1, "64-byte psk refused");
    }
    check(cogs_join_build("Home", "secret", buf, 11) == -1, "a short buffer refused");
}

/* ---- HASH request ------------------------------------------------------- */
static void test_hash_build(void)
{
    unsigned char buf[64];
    static const unsigned char data[] = {0xde, 0xad, 0xbe, 0xef};
    int n;

    n = cogs_hash_build(data, 4, buf, sizeof buf);
    check(n == 7, "hash payload length");
    check(buf[0] == 0 && buf[1] == 4 && buf[2] == 0 && memcmp(buf + 3, data, 4) == 0,
          "hash payload: algo 0, LE16 length, data");
    check(cogs_hash_build(data, 0, buf, sizeof buf) == 3 && buf[0] == 0 && buf[1] == 0,
          "zero-length data is valid");
    {
        unsigned char big[COGS_HASH_MAX + 1];
        memset(big, 0x5a, sizeof big);
        check(cogs_hash_build(big, COGS_HASH_MAX, buf, 3 + COGS_HASH_MAX) == 3 + COGS_HASH_MAX,
              "2045-byte data accepted");
        check(cogs_hash_build(big, COGS_HASH_MAX + 1, buf, 3 + COGS_HASH_MAX + 1) == -1,
              "2046-byte data refused (frame limit)");
    }
    check(cogs_hash_build(data, 4, buf, 6) == -1, "a short buffer refused");
}

/* ---- WIFI_SCAN reply ---------------------------------------------------- */
static unsigned char scan_buf[COGS_SCAN_BUF];
static struct cogs_scan_net nets[COGS_SCAN_MAX];

static unsigned put_net(unsigned pos, int rssi, unsigned auth, const char *ssid)
{
    unsigned n = (unsigned)strlen(ssid);
    scan_buf[pos++] = (unsigned char)rssi;
    scan_buf[pos++] = (unsigned char)auth;
    scan_buf[pos++] = (unsigned char)n;
    memcpy(scan_buf + pos, ssid, n);
    return pos + n;
}

static void test_scan_parse(void)
{
    unsigned pos;
    int n;

    /* weakest first on the wire: the parser must sort strongest first */
    scan_buf[0] = 3;
    pos = 1;
    pos = put_net(pos, -81, 1, "Far");
    pos = put_net(pos, -45, 1, "Near");
    pos = put_net(pos, -67, 0, "Open");
    n = cogs_scan_parse(scan_buf, pos, nets, COGS_SCAN_MAX);
    check(n == 3, "scan count");
    check(nets[0].rssi == -45 && !strcmp(nets[0].ssid, "Near"), "strongest first");
    check(nets[1].rssi == -67 && !strcmp(nets[1].ssid, "Open"), "middle second");
    check(nets[2].rssi == -81 && !strcmp(nets[2].ssid, "Far"), "weakest last");
    check(nets[0].auth == 1 && nets[1].auth == 0, "auth byte kept");
    check(nets[0].ssid_len == 4 && nets[0].ssid[4] == '\0', "ssid NUL terminated");

    /* a stable sort keeps equal-strength order */
    scan_buf[0] = 2;
    pos = 1;
    pos = put_net(pos, -50, 0, "AAA");
    pos = put_net(pos, -50, 1, "BBB");
    n = cogs_scan_parse(scan_buf, pos, nets, COGS_SCAN_MAX);
    check(n == 2 && !strcmp(nets[0].ssid, "AAA") && !strcmp(nets[1].ssid, "BBB"),
          "equal RSSI is stable");

    /* empty scan */
    scan_buf[0] = 0;
    check(cogs_scan_parse(scan_buf, 1, nets, COGS_SCAN_MAX) == 0, "empty scan");

    /* malformed: ssid_len 0, ssid_len 33, a record past the end, count > max */
    scan_buf[0] = 1; scan_buf[1] = -50; scan_buf[2] = 0; scan_buf[3] = 0;
    check(cogs_scan_parse(scan_buf, 4, nets, COGS_SCAN_MAX) == -1, "ssid_len 0 refused");
    scan_buf[0] = 1; scan_buf[1] = -50; scan_buf[2] = 0; scan_buf[3] = 33;
    check(cogs_scan_parse(scan_buf, 5, nets, COGS_SCAN_MAX) == -1, "ssid_len 33 refused");
    scan_buf[0] = 1; scan_buf[1] = -50; scan_buf[2] = 0; scan_buf[3] = 4; scan_buf[4] = 'x';
    check(cogs_scan_parse(scan_buf, 5, nets, COGS_SCAN_MAX) == -1, "record past the end refused");
    scan_buf[0] = COGS_SCAN_MAX + 1;
    check(cogs_scan_parse(scan_buf, 1, nets, COGS_SCAN_MAX) == -1, "count above the cap refused");

    /* a full 64-network scan parses and stays in bounds */
    scan_buf[0] = COGS_SCAN_MAX;
    pos = 1;
    for (unsigned i = 0; i < COGS_SCAN_MAX; i++) {
        char name[16];
        snprintf(name, sizeof name, "net%u", i);
        pos = put_net(pos, -40 - (int)i, (unsigned)(i & 1), name);
    }
    n = cogs_scan_parse(scan_buf, pos, nets, COGS_SCAN_MAX);
    check(n == COGS_SCAN_MAX && nets[0].rssi == -40 && nets[COGS_SCAN_MAX - 1].rssi == -103,
          "a full scan sorts end to end");
}

static void test_meter(void)
{
    char m[COGS_METER_LEN];
    static const struct { int rssi; unsigned bars; const char *meter; } v[] = {
        {-30, 5, "#####"}, {-50, 5, "#####"}, {-51, 4, "####."}, {-60, 4, "####."},
        {-61, 3, "###.."}, {-70, 3, "###.."}, {-71, 2, "##..."}, {-80, 2, "##..."},
        {-81, 1, "#...."}, {-90, 1, "#...."}, {-91, 0, "....."}
    };
    for (unsigned i = 0; i < sizeof v / sizeof *v; i++) {
        cogs_meter(cogs_rssi_bars(v[i].rssi), m);
        check(cogs_rssi_bars(v[i].rssi) == v[i].bars && !strcmp(m, v[i].meter),
              "meter at a threshold");
    }
    check(!strcmp(cogs_auth_name(0), "open") && !strcmp(cogs_auth_name(1), "WPA2"),
          "auth names");
}

/* ---- NETINFO reply ------------------------------------------------------ */
static void test_netinfo_parse(void)
{
    static unsigned char p[64];
    struct cogs_netinfo ni;
    unsigned pos = 0;

    p[pos++] = 2;                               /* link up */
    for (int i = 0; i < 4; i++) p[pos++] = (unsigned char[]){203, 0, 113, 42}[i];
    for (int i = 0; i < 4; i++) p[pos++] = (unsigned char[]){255, 255, 255, 0}[i];
    for (int i = 0; i < 4; i++) p[pos++] = (unsigned char[]){203, 0, 113, 1}[i];
    for (int i = 0; i < 4; i++) p[pos++] = (unsigned char[]){8, 8, 8, 8}[i];
    for (int i = 0; i < 4; i++) p[pos++] = 0;
    for (int i = 0; i < 6; i++) p[pos++] = (unsigned char[]){0x02, 0xA2, 0x00, 0x00, 0x00, 0x01}[i];
    p[pos++] = (unsigned char)(signed char)-52;  /* rssi */
    p[pos++] = 4; p[pos++] = 'H'; p[pos++] = 'o'; p[pos++] = 'm'; p[pos++] = 'e';
    p[pos++] = 1;                                /* ll_active */
    p[pos++] = 0x80;                             /* ll_mode: NAT + poll */
    for (int i = 0; i < 4; i++) p[pos++] = (unsigned char[]){10, 42, 0, 2}[i];

    check(cogs_netinfo_parse(p, pos, &ni) == 0, "netinfo parses");
    check(ni.link_state == 2 && ni.ip[0] == 203 && ni.ip[3] == 42, "netinfo ip");
    check(ni.mask[3] == 0 && ni.gw[3] == 1 && ni.dns1[0] == 8 && ni.dns2[3] == 0, "netinfo mask/gw/dns");
    check(ni.mac[0] == 0x02 && ni.mac[1] == 0xA2 && ni.mac[5] == 0x01, "netinfo mac");
    check(ni.rssi == -52 && ni.ssid_len == 4 && !strcmp(ni.ssid, "Home"), "netinfo rssi/ssid");
    check(ni.has_ll && ni.ll_active == 1 && ni.ll_mode == 0x80 && ni.gs_ip[3] == 2, "netinfo link layer");
    check(cogs_netinfo_parse(p, 28, &ni) == -1, "netinfo short reply refused");

    /* through the ssid but without the optional link-layer tail */
    check(cogs_netinfo_parse(p, 29 + 4, &ni) == 0 && ni.ssid_len == 4 && !ni.has_ll,
          "netinfo without the link-layer tail");
    check(cogs_netinfo_parse(p, 29 + 4 - 1, &ni) == -1, "netinfo truncated ssid refused");
}

/* ---- CARD_INFO, TLS_INFO, TIME, LOCALTIME ------------------------------- */
static void test_cardinfo_parse(void)
{
    unsigned char p[13];
    struct cogs_cardinfo ci;
    for (int i = 0; i < 8; i++) p[i] = (unsigned char)("C0GS0001"[i]);
    p[8] = 3;                                   /* reset reason */
    p[9] = 0x00; p[10] = 0x36; p[11] = 0x00; p[12] = 0x00;   /* 13824 Hz? */
    check(cogs_cardinfo_parse(p, sizeof p, &ci) == 0, "cardinfo parses");
    check(memcmp(ci.serial, "C0GS0001", 8) == 0 && ci.reset_reason == 3, "cardinfo serial/reason");
    check(ci.clock_hz == 0x3600UL, "cardinfo clock LE32");
    check(cogs_cardinfo_parse(p, 12, &ci) == -1, "cardinfo short reply refused");
}

static void test_tlsinfo_parse(void)
{
    unsigned char p[64];
    struct cogs_tlsinfo t;
    unsigned pos = 0;
    p[pos++] = 1; p[pos++] = 1;
    p[pos++] = 7; memcpy(p + pos, "TLSv1.2", 7); pos += 7;
    p[pos++] = 5; memcpy(p + pos, "AESGX", 5); pos += 5;
    p[pos++] = 3; memcpy(p + pos, "a.c", 3); pos += 3;
    check(cogs_tlsinfo_parse(p, pos, &t) == 0, "tlsinfo parses");
    check(t.valid == 1 && t.verified == 1 && !strcmp(t.version, "TLSv1.2") &&
              !strcmp(t.cipher, "AESGX") && !strcmp(t.cn, "a.c"),
          "tlsinfo strings");
    check(cogs_tlsinfo_parse(p, pos - 1, &t) == -1, "tlsinfo truncated CN refused");
    /* no session: three empty strings */
    p[0] = 0; p[1] = 0; p[2] = 0; p[3] = 0; p[4] = 0;
    check(cogs_tlsinfo_parse(p, 5, &t) == 0 && t.valid == 0 && t.version[0] == '\0',
          "tlsinfo with no session");
}

static void test_time_parse(void)
{
    unsigned char p[6] = {0x40, 0xE2, 0x01, 0x00, 0, 0};
    unsigned long secs;
    struct cogs_localtime lt;

    check(cogs_time_parse(p, 4, &secs) == 0 && secs == 123456UL, "time LE32");
    check(cogs_time_parse(p, 3, &secs) == -1, "short TIME refused");

    p[0] = 1; p[1] = 1; p[2] = 0x00; p[3] = 0x00; p[4] = 0x00; p[5] = 0x80;
    check(cogs_localtime_parse(p, 6, &lt) == 0, "localtime parses");
    check(lt.valid == 1 && lt.auto_sync == 1 && lt.secs1904 == 0x80000000UL, "localtime fields");
    check(cogs_localtime_parse(p, 5, &lt) == -1, "short LOCALTIME refused");
}

static void test_format_time(void)
{
    char out[24];

    check(cogs_format_time(0UL, 0, out, sizeof out) == 0 && !strcmp(out, "1970-01-01 00:00:00"),
          "epoch 0 formats");
    check(cogs_format_time(1234567890UL, 0, out, sizeof out) == 0 &&
              !strcmp(out, "2009-02-13 23:31:30"),
          "a known Unix time formats");
    /* 1904 ProDOS/Mac epoch: 1970-01-01 is 2082844800 seconds later. The
     * 1900/RFC-868 2208988800 must NOT be accepted here (A2-1379). */
    check(cogs_format_time(2082844800UL, 1, out, sizeof out) == 0 &&
              !strcmp(out, "1970-01-01 00:00:00"),
          "1904 epoch offset is removed");
    check(cogs_format_time(2082844800UL + 3600UL, 1, out, sizeof out) == 0 &&
              !strcmp(out, "1970-01-01 01:00:00"),
          "1904 epoch with an offset");
    check(cogs_format_time(2082844800UL - 1, 1, out, sizeof out) == -1,
          "a pre-1970 1904 time is refused");
    check(cogs_format_time(2208988800UL, 1, out, sizeof out) == 0 &&
              strcmp(out, "1970-01-01 00:00:00") != 0,
          "the 1900/RFC-868 epoch is not mistaken for 1904");
    check(cogs_format_time(0UL, 0, out, 19) == -1, "a short output buffer is refused");
}

/* ---- no-echo passphrase handling ---------------------------------------- */
struct src { const char *s; unsigned at; };
static int src_next(void *v)
{
    struct src *s = v;
    return s->s[s->at] ? (unsigned char)s->s[s->at++] : -1;
}

static void test_secret_read(void)
{
    char out[16];
    struct src s;

    s = (struct src){"hunter2\n", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == 7 && !strcmp(out, "hunter2"),
          "secret line without its newline");
    s = (struct src){"\n", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == 0 && out[0] == '\0',
          "an empty passphrase is allowed");
    s = (struct src){"no-newline", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == 10 && !strcmp(out, "no-newline"),
          "end of file ends the line");
    s = (struct src){"0123456789abcdefgh\n", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == 15 && strlen(out) == 15,
          "a long line is cut, not overflowed");
    s = (struct src){"", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == -1, "EOF with nothing read");
    s = (struct src){"a\rb\n", 0};
    check(cogs_secret_read(out, sizeof out, src_next, &s) == 1 && !strcmp(out, "a"),
          "a carriage return ends the line");
}

int main(void)
{
    test_opcodes();
    test_join_build();
    test_hash_build();
    test_scan_parse();
    test_meter();
    test_netinfo_parse();
    test_cardinfo_parse();
    test_tlsinfo_parse();
    test_time_parse();
    test_format_time();
    test_secret_read();
    printf("cogsctl_core: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
