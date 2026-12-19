/* wpupred -- standard CRC32 with WPU predictive offload (A2-1670).
 *
 *   wpupred [-h|--help] [--no-offload] [--bench [size]] [file...]
 *
 *  -h, --help      usage; exit 0
 *  --no-offload    force the 65C02 software path (same as the
 *                  WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 environment)
 *  --bench [size]  CRC32 a deterministic synthetic buffer
 *                  (default 4096, maximum 16384; larger buffers
 *                  stream the same 4 KiB predictive windows as files)
 *  file...         CRC32 each file; the result is the standard IEEE
 *                  reflected CRC32 (init/xorout 0xFFFFFFFF)
 *
 * The WPU window is slot 5 (A2Pico2/A2FPGA) I/O $C0D0-$C0DF. When the
 * card answers (ID 0x57) and offload is not bypassed, a buffer that
 * fits the 4 KiB staging buffer is demanded through the window; an
 * absent card, a bypass or a bounded-poll timeout silently falls back
 * to the local software loop, so the value is identical either way.
 * Output: "<crc32>  <path>  <name>" with path hw / hw-cached / sw.
 *
 * 0 kernel bytes; apps/maux/wpupred_core.h holds the host-tested logic.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "wpu_e2e_client.h"
#include "wpupred_core.h"

/* Slot 5 (A2Pico2) WPU window; override at build time if slotted
 * elsewhere (e.g. -DWPUPRED_WINDOW=0xC0E0u). */
#ifndef WPUPRED_WINDOW
#define WPUPRED_WINDOW 0xC0D0u
#endif

static uint8_t gu_rd(void *ctx, uint8_t off)
{
    (void)ctx;
    return *(volatile uint8_t *)(WPUPRED_WINDOW + (uint16_t)off);
}

static void gu_wr(void *ctx, uint8_t off, uint8_t val)
{
    (void)ctx;
    *(volatile uint8_t *)(WPUPRED_WINDOW + (uint16_t)off) = val;
}

static const char *gu_getenv(void *ctx, const char *name)
{
    (void)ctx;
    return getenv(name);
}

static int gu_read(void *ctx, int fd, uint8_t *buf, unsigned len)
{
    (void)ctx;
    return read(fd, buf, len);
}

static int gu_close(void *ctx, int fd)
{
    (void)ctx;
    return close(fd);
}

static void usage(FILE *out)
{
    fputs("wpupred -- standard CRC32 with WPU predictive offload\n\n", out);
    fputs("usage: wpupred [-h|--help] [--no-offload] [--bench [size]] "
          "[file...]\n\n", out);
    fputs("  -h, --help      this help (exit 0)\n", out);
    fputs("  --no-offload    force the 65C02 software path "
          "(also WOZIX_NO_OFFLOAD=1)\n", out);
    fputs("  --bench [size]  CRC32 a synthetic buffer "
          "(default 4096, max 16384)\n", out);
    fputs("  file...         CRC32 each file (standard IEEE CRC32)\n\n", out);
    fputs("Output: \"<crc32>  <path>  <name>\" with path hw, hw-cached "
          "or sw.\n", out);
}

int main(int argc, char **argv)
{
    static uint8_t buf[WPUPRED_BUF_SIZE];
    static const wpupred_file_ops_t fops = { gu_read, gu_close };
    wpupred_args_t a;
    wpu_e2e_client_io_t io;
    wpu_e2e_client_t c;
    int rc = 0;
    int i;

    if (wpupred_parse(argc, argv, &a) != 0) {
        usage(stderr);
        return 2;
    }
    if (a.help) {
        usage(stdout);
        return 0;
    }

    io.ctx = 0;
    io.rd = gu_rd;
    io.wr = gu_wr;
    io.getenv = gu_getenv;
    io.peek = 0;
    io.addr_of = 0;
    if (wpu_e2e_client_init(&c, &io) != 0) {
        fputs("wpupred: cannot initialize the client\n", stderr);
        return 1;
    }
    if (a.no_offload) {
        c.bypass = 1u;
    }

    if (a.bench) {
        uint32_t crc = 0u;
        uint8_t pw = 0u;
        if (wpupred_bench(&c, a.bench_size, buf, WPUPRED_BUF_SIZE, &crc,
                          &pw) != 0) {
            fputs("wpupred: bench failed\n", stderr);
            return 1;
        }
        printf("wpupred: bench size=%u path=%s crc=%08lx polls=%u cached=%u "
               "card=%s\n",
               (unsigned)a.bench_size, wpupred_path_name(&c, pw),
               (unsigned long)crc, (unsigned)c.last_polls,
               (unsigned)c.last_cached,
               c.present ? "present" : "absent");
    }

    for (i = 0; i < a.nfiles; i++) {
        const char *name = a.files[i];
        uint32_t crc = 0u;
        uint8_t pw = 0u;
        int fd = open(name, O_RDONLY);
        int r;
        if (fd < 0) {
            printf("wpupred: %s: cannot open\n", name);
            rc = 1;
            continue;
        }
        r = wpupred_crc_file(&c, &fops, 0, fd, buf, WPUPRED_BUF_SIZE, &crc,
                             &pw);
        if (fops.close != 0) {
            fops.close(0, fd);
        }
        if (r != 0) {
            printf("wpupred: %s: read error\n", name);
            rc = 1;
            continue;
        }
        printf("%08lx  %s  %s\n", (unsigned long)crc,
               wpupred_path_name(&c, pw), name);
    }
    return rc;
}
