/* Host unit tests for the A2-648 diagnostics cores (pure C; no maux SDK).
 *
 *   gcc -std=c99 -Wall -Wextra -Werror -O2 -I apps/maux diag_core_host_test.c
 */
#include <stdio.h>
#include <string.h>

#include "hostname_core.h"
#include "lsslot_core.h"
#include "lsblk_core.h"
#include "nc_core.h"

static int checks, fails;

static void check(int cond, const char *what)
{
    ++checks;
    if (!cond) {
        ++fails;
        printf("FAIL: %s\n", what);
    } else {
        printf("ok: %s\n", what);
    }
}

static void test_hostname(void)
{
    char out[HN_MAX + 1];

    check(hn_valid("apple2e"), "hostname: apple2e valid");
    check(hn_valid("lab-host1"), "hostname: hyphen inside valid");
    check(!hn_valid(""), "hostname: empty rejected");
    check(!hn_valid("-lead"), "hostname: leading hyphen rejected");
    check(!hn_valid("trail-"), "hostname: trailing hyphen rejected");
    check(!hn_valid("has space"), "hostname: space rejected");
    check(!hn_valid("under_score"), "hostname: underscore rejected");
    check(hn_valid("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" /*31*/), "hostname: 31 bytes valid");
    check(hn_valid("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" /*63*/),
          "hostname: 63 bytes valid");
    check(!hn_valid("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa" /*64*/),
          "hostname: 64 bytes rejected");

    check(hn_trim("lab\n", 4, out, sizeof out) == 3 && strcmp(out, "lab") == 0,
          "hostname: trim strips the newline");
    check(hn_trim("\r\nlab \n", 7, out, sizeof out) == 3 && strcmp(out, "lab") == 0,
          "hostname: trim skips leading CRLF and stops at the space");
    check(hn_trim("   ", 3, out, sizeof out) == 0, "hostname: blank body yields nothing");
    check(hn_trim("lab\n", 4, out, 0) == 0, "hostname: zero cap writes nothing");
}

static void test_lsslot(void)
{
    /* Pascal 1.1 generic firmware: $05=38 $07=18 $0B=01, then $0C picks. */
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x31) == LSS_SSC, "lsslot: SSC");
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x20) == LSS_MOUSE, "lsslot: mouse");
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x10) == LSS_PRINTER, "lsslot: printer 10");
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x11) == LSS_PRINTER, "lsslot: printer 11");
    check(lss_classify(0, 0, 0x38, 0x18, 0x01, 0x99) == LSS_PASCAL, "lsslot: other pascal");
    check(lss_classify(0, 0, 0x38, 0x18, 0x02, 0x31) == LSS_NONE, "lsslot: wrong $0B is none");
    /* Disk II / SmartPort: $05=03, $07 in {00,3C}, $03=00, $01=20. */
    check(lss_classify(0x20, 0x00, 0x03, 0x3C, 0, 0) == LSS_DISKII, "lsslot: Disk II");
    check(lss_classify(0x20, 0x00, 0x03, 0x00, 0, 0) == LSS_SMARTPORT, "lsslot: SmartPort");
    check(lss_classify(0x20, 0x00, 0x03, 0x11, 0, 0) == LSS_NONE, "lsslot: $07=11 none");
    check(lss_classify(0x00, 0x00, 0x03, 0x3C, 0, 0) == LSS_NONE, "lsslot: $01!=20 none");
    check(lss_classify(0x20, 0x01, 0x03, 0x3C, 0, 0) == LSS_NONE, "lsslot: $03!=0 none");
    check(lss_classify(0, 0, 0x00, 0, 0, 0) == LSS_NONE, "lsslot: ROM-less card is none");
    check(strcmp(lss_name(LSS_SSC), "Super Serial Card") == 0, "lsslot: SSC name");
    check(strcmp(lss_rom(0x06, 0xE0), "IIe enhanced") == 0, "lsslot: enhanced ROM pair");
    check(strcmp(lss_rom(0x06, 0x00), "IIe (unenhanced)") == 0, "lsslot: unenhanced");
    check(strcmp(lss_rom(0x00, 0x00), "unknown") == 0, "lsslot: unknown ROM");
}

static void test_lsblk(void)
{
    uint8_t b[2048 + 64];
    struct lsblk_info info;
    char size[24];

    memset(b, 0, sizeof b);
    check(lsblk_classify(b, (unsigned)sizeof b, &info) == 0, "lsblk: blank volume unknown");
    check(info.kind == LSBK_UNKNOWN && info.blocks == 0, "lsblk: unknown has no size");

    /* s_ninodes can look like the magic. Only s_magic at +16 counts. */
    b[1024] = 0x78; b[1025] = 0x24;
    check(!lsblk_classify(b, sizeof b, &info), "lsblk: inode count is not magic");
    b[1024] = 0; b[1025] = 4;
    b[1040] = 0x78; b[1041] = 0x24;
    check(!lsblk_classify(b, 1047, &info), "lsblk: truncated s_zones");
    b[1044] = 0x00; b[1045] = 0x20;             /* 8192 zones */
    check(lsblk_classify(b, (unsigned)sizeof b, &info) == 1 && info.kind == LSBK_MINIX,
          "lsblk: Minix magic");
    check(info.blocks == 16384, "lsblk: Minix zones -> 512 B blocks");
    lsblk_size(size, sizeof size, info.blocks);
    check(strcmp(size, "8 MiB") == 0, "lsblk: 16384 blocks = 8 MiB");

    /* ProDOS: $F0-prefixed volume header at block 2, entry len $27 at +4+1F. */
    memset(b, 0, sizeof b);
    b[1028] = 0xF7;                              /* storage $F, name len 7 */
    memcpy(b + 1029, "PLAYGRD", 7);
    b[1028 + 0x1F] = 0x27;
    b[1028 + 0x25] = 0x00; b[1028 + 0x26] = 0x08;   /* 2048 blocks = 1 MiB */
    check(!lsblk_classify(b, 1066, &info), "lsblk: truncated ProDOS size");
    check(lsblk_classify(b, (unsigned)sizeof b, &info) == 1 && info.kind == LSBK_PRODOS,
          "lsblk: ProDOS volume header");
    check(strcmp(info.name, "PLAYGRD") == 0, "lsblk: ProDOS volume name");
    check(info.blocks == 2048, "lsblk: ProDOS total blocks");
    lsblk_size(size, sizeof size, info.blocks);
    check(strcmp(size, "1 MiB") == 0, "lsblk: 2048 blocks = 1 MiB");
    lsblk_size(size, sizeof size, 0);
    check(strcmp(size, "-") == 0, "lsblk: unknown size prints -");
    lsblk_size(size, sizeof size, 4);
    check(strcmp(size, "2 KiB") == 0, "lsblk: KiB branch");
}

static void test_nc(void)
{
    unsigned p = 0;
    char s[300];

    check(nc_port("80", &p) == 1 && p == 80, "nc: port 80");
    check(nc_port("65535", &p) == 1 && p == 65535, "nc: port 65535");
    check(nc_port("0", &p) == 0, "nc: port 0 rejected");
    check(nc_port("65536", &p) == 0, "nc: port 65536 rejected");
    check(nc_port("", &p) == 0, "nc: empty port rejected");
    check(nc_port("8a", &p) == 0, "nc: non-digit port rejected");
    check(nc_host_ok("203.0.113.1"), "nc: IPv4 literal ok");
    check(nc_host_ok("apple2-lab-1"), "nc: hostname ok");
    check(!nc_host_ok("bad host"), "nc: space in host rejected");
    check(!nc_host_ok(""), "nc: empty host rejected");
    check(nc_spec(s, sizeof s, "203.0.113.1", 80, 0) == 0 && strcmp(s, "tcp://203.0.113.1:80") == 0,
          "nc: tcp spec");
    check(nc_spec(s, sizeof s, "lab", 65535, 1) == 0 && strcmp(s, "udp://lab:65535") == 0,
          "nc: udp spec");
    check(nc_spec(s, 8, "203.0.113.1", 80, 0) != 0, "nc: too-small buffer fails closed");
    check(nc_spec(s, sizeof s, "203.0.113.1", 1000000u, 0) != 0, "nc: oversized port fails closed, never truncated");
}

int main(void)
{
    test_hostname();
    test_lsslot();
    test_lsblk();
    test_nc();
    printf("diag_core_host_test: %d checks, %d failures\n", checks, fails);
    return fails != 0;
}
