/* lsslot_out_host_test.c -- A2-1921 host harness for lsslot's output path.
 *
 * lsslot renders every line through tinyfmt.  A2-1921 gave it the opt-in
 * buffered layer (TF_BUFFERED: fd 1 stages in tf_buf, one write per line),
 * which is only correct if the bytes are unchanged and the write(2) count
 * drops from one per tiny piece to one per line.  This compiles lsslot.c
 * with -DLSS_HOST (the bus is the mock below, so the scan runs on the host)
 * and captures every fd-1 write.
 *
 *   gcc -std=gnu99 -D_POSIX_C_SOURCE=200809L -DLSS_HOST -Dmain=lsslot_main \
 *       -I apps/maux -I sdk/maux/include \
 *       apps/maux/lsslot_out_host_test.c -o build/lsslot_out_host_test
 *
 * LSS_OUT_DUMP=<prefix> writes the captured default and -v bytes to
 * <prefix> and <prefix>.v, for the before/after byte-identity cmp.
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <kstat.h>

unsigned char lss_host_mem[0x10000];
unsigned char lss_page[256];

void lss_read_page(unsigned char page)
{
    memset(lss_page, 0, sizeof lss_page);
    if (page == 0xFB) {
        lss_page[0xB3] = 0x06;      /* //e ROM id */
        lss_page[0xBF] = 0x00;
        lss_page[0xC0] = 0x00;
    }
}

static int stub_kstat_rc = -1;      /* -1: no kernel here ("banks unknown") */
static unsigned stub_banks_total = 0;

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    if (stub_kstat_rc == 0) {
        memset(out, 0, sizeof *out);
        out->banks_total = (unsigned char)stub_banks_total;
    }
    return stub_kstat_rc;
}

static int counting;
static unsigned nwrite;
static char cap[65536];
static unsigned cap_len;

int write(int fd, const void *buf, unsigned n)
{
    if (counting && fd == 1) {
        ++nwrite;
        if (cap_len + n <= sizeof cap) {
            memcpy(cap + cap_len, buf, n);
            cap_len += n;
        }
    }
    return (int)n;                  /* the harness's own printf uses libc's write */
}

#define main lsslot_main
#include "lsslot.c"
#undef main

static unsigned fnv(const char *p, unsigned n)
{
    unsigned h = 2166136261u;
    unsigned i;

    for (i = 0; i < n; ++i) {
        h ^= (unsigned char)p[i];
        h *= 16777619u;
    }
    return h;
}

static unsigned count_lines(const char *p, unsigned n)
{
    unsigned i, k = 0;

    for (i = 0; i < n; ++i)
        if (p[i] == '\n')
            ++k;
    return k;
}

static int fails;

static void run(int verbose, unsigned banks_total)
{
    char aux_exp[96], banks_exp[256];
    char *argv[3];
    int argc = 1;
    unsigned w, len, nl;
    const char *dump = getenv("LSS_OUT_DUMP");

    memset(lss_host_mem, 0, sizeof lss_host_mem);
    lss_host_mem[0xFBB3] = 0x06;            /* //e ROM id */
    lss_host_mem[0xFBC0] = 0x00;
    lss_host_mem[0xC017] = 0x80;            /* $C3xx is the card's: slot 3 scanned */
    /* slot 5: SmartPort (b01 $20, b03 $00, b05 $03, b07 $00) */
    lss_host_mem[0xC501] = 0x20; lss_host_mem[0xC503] = 0x00;
    lss_host_mem[0xC505] = 0x03; lss_host_mem[0xC507] = 0x00;
    /* slot 7: RamFactor (Slinky): SmartPort signature + $FA/$FB/$FE triple;
       register window $C0F0..$C0F3 carries sentinels that must not change */
    lss_host_mem[0xC701] = 0x20; lss_host_mem[0xC703] = 0x00;
    lss_host_mem[0xC705] = 0x03; lss_host_mem[0xC707] = 0x00;
    lss_host_mem[0xC7FA] = 0xAE; lss_host_mem[0xC7FB] = 0x01;
    lss_host_mem[0xC7FE] = 0x4F; lss_host_mem[0xC7FF] = 0xDB;
    lss_host_mem[0xC0F0] = 0xCC; lss_host_mem[0xC0F1] = 0xCC;
    lss_host_mem[0xC0F2] = 0xCC; lss_host_mem[0xC0F3] = 0xCC;
    /* slot 4: RamFactor AE 1.04 (DIP-1 ON): $FA=$11 $FB=$01 $FE=$4F $FF=$4E;
       its register window $C0C0..$C0C3 carries the same sentinels */
    lss_host_mem[0xC401] = 0x20; lss_host_mem[0xC403] = 0x00;
    lss_host_mem[0xC405] = 0x03; lss_host_mem[0xC407] = 0x00;
    lss_host_mem[0xC4FA] = 0x11; lss_host_mem[0xC4FB] = 0x01;
    lss_host_mem[0xC4FE] = 0x4F; lss_host_mem[0xC4FF] = 0x4E;
    lss_host_mem[0xC0C0] = 0xCC; lss_host_mem[0xC0C1] = 0xCC;
    lss_host_mem[0xC0C2] = 0xCC; lss_host_mem[0xC0C3] = 0xCC;
    /* slot 6: Disk II (b07 $3C) */
    lss_host_mem[0xC601] = 0x20; lss_host_mem[0xC603] = 0x00;
    lss_host_mem[0xC605] = 0x03; lss_host_mem[0xC607] = 0x3C;

    stub_kstat_rc = 0;
    stub_banks_total = banks_total;
    snprintf(aux_exp, sizeof aux_exp, "aux      %u KiB (%u bank%s, SYS_KSTAT)\n",
             banks_total * 64u, banks_total, banks_total == 1 ? "" : "s");
    snprintf(banks_exp, sizeof banks_exp,
             "banks    %u total, 0 free, 0 lazy (SYS_KSTAT)\n%s", banks_total, aux_exp);

    argv[0] = "lsslot";
    if (verbose)
        argv[argc++] = "-v";
    argv[argc] = 0;

    cap_len = 0;
    nwrite = 0;
    counting = 1;
    lsslot_main(argc, argv);
    counting = 0;
    w = nwrite;
    len = cap_len;
    cap[len < sizeof cap ? len : sizeof cap - 1] = 0;
    nl = count_lines(cap, len);

    printf("lsslot%s (%u banks): %u write(1) call(s), %u line(s), %u bytes, fnv1a %08x\n",
           verbose ? " -v" : "", banks_total, w, nl, len, fnv(cap, len));
    if (!strstr(cap, banks_exp)) {
        printf("  FAIL: banks line changed or aux line missing/wrong (want %s)", banks_exp);
        ++fails;
    }
    if (w != nl) {
        printf("  FAIL: %u writes for %u lines (buffered output is one per line)\n",
               w, nl);
        ++fails;
    }
    if (lss_host_mem[0xC0F0] != 0xCC || lss_host_mem[0xC0F1] != 0xCC ||
        lss_host_mem[0xC0F2] != 0xCC || lss_host_mem[0xC0F3] != 0xCC) {
        printf("  FAIL: RamFactor slot 7 registers +0..+3 were modified\n");
        ++fails;
    }
    if (lss_host_mem[0xC0C0] != 0xCC || lss_host_mem[0xC0C1] != 0xCC ||
        lss_host_mem[0xC0C2] != 0xCC || lss_host_mem[0xC0C3] != 0xCC) {
        printf("  FAIL: RamFactor slot 4 registers +0..+3 were modified\n");
        ++fails;
    }
    if (verbose) {
        if (!strstr(cap, "CPU      65C02\n") || !strstr(cap, "SmartPort") ||
            !strstr(cap, "Disk II") ||
            !strstr(cap, "slot 7   RamFactor (Slinky)\n") ||
            !strstr(cap, "slot 4   RamFactor (AE 1.04)\n") ||
            !strstr(cap, "ramfactor slot 7  RamFactor (Slinky) sig FA AE FB 01 FE 4F FF DB (read-only)\n") ||
            !strstr(cap, "ramfactor slot 4  RamFactor (AE 1.04) sig FA 11 FB 01 FE 4F FF 4E (read-only)\n") ||
            !strstr(cap, "rom crc")) {
            printf("  FAIL: verbose output missing a known line\n");
            ++fails;
        }
    } else if (!strstr(cap, "CPU      65C02\n") ||
               !strstr(cap, "slot 5   SmartPort\n") ||
               !strstr(cap, "slot 6   Disk II\n") ||
               !strstr(cap, "slot 7   RamFactor (Slinky)\n") ||
               !strstr(cap, "slot 4   RamFactor (AE 1.04)\n") ||
               strstr(cap, "rom crc")) {
        printf("  FAIL: default output shape changed\n");
        ++fails;
    }
    if (dump) {
        char path[1024];
        FILE *f;

        snprintf(path, sizeof path, "%s%s", dump, verbose ? ".v" : "");
        f = fopen(path, "wb");
        if (f) {
            fwrite(cap, 1, len, f);
            fclose(f);
        }
    }
}

static void run_wpu(int verbose)
{
    char *argv[3];
    int argc = 1;
    unsigned w, len, nl, i;

    memset(lss_host_mem, 0, sizeof lss_host_mem);
    lss_host_mem[0xFBB3] = 0x06;
    lss_host_mem[0xFBC0] = 0x00;
    lss_host_mem[0xC017] = 0x00;            /* $C3xx is the internal 80-column ROM */

    /* slot 1: Slot-1 fast WPU, ID W/P/1, CAPS 1F; sentinel registers 4..7 */
    lss_host_mem[0xC090] = 0x57; lss_host_mem[0xC091] = 0x50;
    lss_host_mem[0xC092] = 0x01; lss_host_mem[0xC093] = 0x1F;
    for (i = 4; i <= 7; i++)
        lss_host_mem[0xC090 + i] = 0xCC;
    /* slot 2: framed v1 WPU (ABI 0001), ID W/P/$01/$00 */
    lss_host_mem[0xC0A0] = 0x57; lss_host_mem[0xC0A1] = 0x50;
    lss_host_mem[0xC0A2] = 0x01; lss_host_mem[0xC0A3] = 0x00;
    /* slot 3: internal-ROM slot still decodes the MMIO v1 window at $C0B0 */
    lss_host_mem[0xC0B0] = 0x57; lss_host_mem[0xC0B1] = 0x80;
    /* slot 4: MMIO v1 in a plain slot */
    lss_host_mem[0xC0C0] = 0x57; lss_host_mem[0xC0C1] = 0x81;
    /* slot 7: a CoGS ID $A2 at +5 must suppress both the +0 WPU read and the
     * W5100 writes; the sentinels around DATA/CONTROL stay untouched */
    lss_host_mem[0xC0F0] = 0x12; lss_host_mem[0xC0F1] = 0x50;
    lss_host_mem[0xC0F4] = 0xCC; lss_host_mem[0xC0F5] = 0xA2;
    lss_host_mem[0xC0F6] = 0x04; lss_host_mem[0xC0F7] = 0xCC;

    stub_kstat_rc = -1;             /* SYS_KSTAT unavailable fixture */
    argv[0] = "lsslot";
    if (verbose)
        argv[argc++] = "-v";
    argv[argc] = 0;

    cap_len = 0;
    nwrite = 0;
    counting = 1;
    lsslot_main(argc, argv);
    counting = 0;
    w = nwrite;
    len = cap_len;
    cap[len < sizeof cap ? len : sizeof cap - 1] = 0;
    nl = count_lines(cap, len);

    printf("lsslot%s WPU: %u write(1) call(s), %u line(s), %u bytes\n",
           verbose ? " -v" : "", w, nl, len);
    if (!strstr(cap, "banks    unknown (SYS_KSTAT unavailable)\naux      unknown (SYS_KSTAT unavailable)\n")) {
        printf("  FAIL: unavailable aux line missing or banks line changed\n");
        ++fails;
    }
    if (w != nl) {
        printf("  FAIL: %u writes for %u lines (buffered output is one per line)\n",
               w, nl);
        ++fails;
    }
    if (!strstr(cap, "slot 1   WPU (slot-1 fast)\n") ||
        !strstr(cap, "slot 2   WPU (framed v1)\n") ||
        !strstr(cap, "slot 3   internal 80-column ROM (not scanned) + WPU (MMIO v1)\n") ||
        !strstr(cap, "slot 4   WPU (MMIO v1)\n") ||
        !strstr(cap, "slot 7   none\n")) {
        printf("  FAIL: WPU slot lines missing or wrong\n");
        ++fails;
    }
    if (verbose) {
        if (!strstr(cap, "wpu      slot 1  slot-1 fast  CAPS 1F mailbox,fifo,crc32,sha256,stream\n") ||
            !strstr(cap, "wpu      slot 2  framed v1  ABI 0001\n") ||
            !strstr(cap, "wpu      slot 3  MMIO v1\n") ||
            !strstr(cap, "wpu      slot 4  MMIO v1\n")) {
            printf("  FAIL: lsslot -v WPU detail lines missing or wrong\n");
            ++fails;
        }
    } else if (strstr(cap, "wpu      slot")) {
        printf("  FAIL: default output contains a -v WPU detail line\n");
        ++fails;
    }
    if (strstr(cap, "Uthernet II") || strstr(cap, "w5100") ||
        strstr(cap, "Mockingboard") || strstr(cap, "A2CoGS")) {
        printf("  FAIL: WPU / CoGS-guarded slots were claimed by another probe\n");
        ++fails;
    }
    for (i = 4; i <= 7; i++) {
        if (lss_host_mem[0xC090 + i] != 0xCC) {
            printf("  FAIL: WPU slot 1 registers +4..+7 were modified\n");
            ++fails;
        }
    }
    if (lss_host_mem[0xC0F0] != 0x12 || lss_host_mem[0xC0F1] != 0x50 ||
        lss_host_mem[0xC0F4] != 0xCC || lss_host_mem[0xC0F5] != 0xA2 ||
        lss_host_mem[0xC0F6] != 0x04 || lss_host_mem[0xC0F7] != 0xCC) {
        printf("  FAIL: CoGS guard registers changed\n");
        ++fails;
    }
}

int main(void)
{
    run(0, 1);
    run(1, 1);
    run(0, 64);
    run(1, 64);
    run_wpu(0);
    run_wpu(1);
    printf("lsslot_out_host_test: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
