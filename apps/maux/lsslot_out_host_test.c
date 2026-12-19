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

int maux_kstat_sys(struct maux_kstat_sys *out)
{
    (void)out;
    return -1;                      /* no kernel here: "banks unknown" */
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

static void run(int verbose)
{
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
    /* slot 6: Disk II (b07 $3C) */
    lss_host_mem[0xC601] = 0x20; lss_host_mem[0xC603] = 0x00;
    lss_host_mem[0xC605] = 0x03; lss_host_mem[0xC607] = 0x3C;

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

    printf("lsslot%s: %u write(1) call(s), %u line(s), %u bytes, fnv1a %08x\n",
           verbose ? " -v" : "", w, nl, len, fnv(cap, len));
    if (w != nl) {
        printf("  FAIL: %u writes for %u lines (buffered output is one per line)\n",
               w, nl);
        ++fails;
    }
    if (verbose) {
        if (!strstr(cap, "CPU      65C02\n") || !strstr(cap, "SmartPort") ||
            !strstr(cap, "Disk II") || !strstr(cap, "rom crc")) {
            printf("  FAIL: verbose output missing a known line\n");
            ++fails;
        }
    } else if (!strstr(cap, "CPU      65C02\n") || !strstr(cap, "slot 5") ||
               !strstr(cap, "slot 6") || strstr(cap, "rom crc")) {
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

int main(void)
{
    run(0);
    run(1);
    printf("lsslot_out_host_test: %s\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
