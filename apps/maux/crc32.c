/* crc32 -- standard IEEE CRC-32 over files or stdin, offloaded to the
 * A2FPGA Proactive Streaming Reducer (A2-1679).
 *
 * The polynomial and the init/final xor are the reducer's
 * A2F_RDC_OP_CRC32 (reflected 0xEDB88320, init/final 0xFFFFFFFF), i.e.
 * the zlib/PKZIP CRC-32 -- NOT the POSIX `cksum` algorithm (which is the
 * non-reflected CRC-32/CKSUM with the length appended), so this is a
 * separate tool and not a rewrite of /bin/cksum.
 *
 * The input is read in fixed RAM windows and each window is a seeded
 * reducer op (A2-1683's CRC_SEED register): the running state is the
 * previous window's final CRC xored with 0xFFFFFFFF, so the whole file
 * streams with no crc32_combine() on the hot path.  When the card is
 * absent or
 * WOZIX_NO_OFFLOAD=1 / WOZIX_OFFLOAD=0 (or --no-offload) is set, the SDK
 * runs the identical 65C02 software path.  0 kernel bytes.
 *
 *   crc32 [--no-offload] [--lanes 1|2|4] [file ...]
 *
 * Output: one `<crc32> <bytes> <name>` line per input ("-" for stdin).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include "a2fpga_maux.h"
#include "a2fpga_reducer.h" /* A2F_RDC_LANES_* */
#include <maux.h>             /* maux_fdstat, MAUX_FDSTAT_FILE */

#include "crc32_core.h"
#include <wpu_slot1_stream.h>   /* A2-3696 Slot-1 streaming */

/* One streaming chunk (A2-3859: 2048 B, matching cat/sha256sum, so one
 * read() syscall amortizes over four 512 B kernel blocks); the guest
 * buffer is static (no allocation).  The reducer seed op accepts any
 * window length, and the state chaining is chunk-size independent. */
#define CRC32_CHUNK 2048u
static uint8_t crc_buf[CRC32_CHUNK];

static void usage(void)
{
    printf("usage: crc32 [--no-offload] [--lanes 1|2|4] [file ...]\n");
    printf("  standard IEEE CRC-32 (zlib/PKZIP polynomial)\n");
    printf("  --no-offload  force the 65C02 software path\n");
    printf("  --lanes N     reducer lanes (default: card default)\n");
    printf("  no file or \"-\": read stdin\n");
    printf("env: WOZIX_NO_OFFLOAD=1 or WOZIX_OFFLOAD=0 forces software\n");
}

static uint8_t lanes_code(unsigned lanes)
{
    if (lanes == 2u) {
        return A2F_RDC_LANES_2;
    }
    if (lanes == 4u) {
        return A2F_RDC_LANES_4;
    }
    return A2F_RDC_LANES_1;
}

/* CRC-32 of an open fd through the SDK.  Each 2048 B window is a seeded
 * reducer op (A2-1683): the running state is the previous window's final
 * CRC xored with 0xFFFFFFFF, so there is no crc32_combine on the hot path.
 * Returns 0, or -1 on a read error.  *out is the final CRC, *bytes the
 * length consumed. */
static int crc_fd(a2f_sdk_t *sdk, int fd, uint32_t *out, uint32_t *bytes)
{
    uint32_t st = 0xFFFFFFFFu; /* pre-final-xor running state */
    uint32_t nbytes = 0u;

    for (;;) {
        ssize_t n = read(fd, crc_buf, (unsigned)CRC32_CHUNK);
        uint32_t fin = 0u;
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            break;
        }
        if (a2f_sdk_crc32_seed(sdk, (uint16_t)(uintptr_t)crc_buf, (uint16_t)n,
                               A2F_SDK_SPACE_MAIN, st, &fin) != 0) {
            return -1;
        }
        st = fin ^ 0xFFFFFFFFu;
        nbytes += (uint32_t)n;
    }
    *out = st ^ 0xFFFFFFFFu; /* crc32("") == 0 */
    *bytes = nbytes;
    return 0;
}

/* A2-3696: Slot-1 WPU streaming attempt (A2-3687 RFC section 10).
 * Regular files only: gate on an explicit SYS_FDSTAT kind check rather than
 * a failing lseek (pipes/TTYs report their own kind and never attempt
 * hardware, so nothing is consumed twice).  Any hardware failure rewinds
 * to the saved offset and the caller runs the existing reducer/software
 * path unchanged.  Returns 0 = done (*out and *bytes set), -1 = read
 * error, 1 = try next. */
static int crc_fd_slot1(int fd, uint32_t *out, uint32_t *bytes)
{
    off_t pos;
    wpu_s1_crc32_ctx ctx;
    uint32_t nbytes = 0u;

    if (maux_fdstat(fd) != MAUX_FDSTAT_FILE)
        return 1;
    pos = lseek(fd, 0, SEEK_CUR);
    if (pos < 0)
        return 1;
    wpu_s1_crc32_init(&ctx);
    if (!ctx.on_device)
        return 1;
    for (;;) {
        ssize_t n = read(fd, crc_buf, (unsigned)CRC32_CHUNK);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            wpu_s1_crc32_abort(&ctx);
            return -1;
        }
        if (n == 0)
            break;
        if (wpu_s1_crc32_update(&ctx, crc_buf, (size_t)n) != 0) {
            if (lseek(fd, pos, SEEK_SET) < 0)
                return -1;
            return 1;
        }
        nbytes += (uint32_t)n;
    }
    if (wpu_s1_crc32_finish(&ctx, out) != 0) {
        if (lseek(fd, pos, SEEK_SET) < 0)
            return -1;
        return 1;
    }
    *bytes = nbytes;
    return 0;
}

static int crc_named(a2f_sdk_t *sdk, const char *name, int fd, int no_offload)
{
    uint32_t crc = 0u;
    uint32_t bytes = 0u;
    int sr = 1;

    /* A2-3761 (gh#48): fd 0 defaults to Apple II text translation (bit 7
     * masked, CR -> LF).  Hashing binary stdin (file redirect, pipe or "-")
     * requires raw pass-through; stdout stays text for the digest line. */
    if (fd == 0)
        (void)maux_set_binary(0, 1);

    if (!no_offload)
        sr = crc_fd_slot1(fd, &crc, &bytes);
    if (sr == 0) {
        if (wpu_s1_stream_trace())
            fprintf(stderr, "crc32: %s: backend=slot1-wpu-stream\n", name);
        printf("%08lx %lu %s\n", (unsigned long)crc,
               (unsigned long)bytes, name);
        return 0;
    }
    if (sr < 0) {
        fprintf(stderr, "crc32: %s: read error\n", name);
        return 1;
    }
    if (crc_fd(sdk, fd, &crc, &bytes) != 0) {
        fprintf(stderr, "crc32: %s: read error\n", name);
        return 1;
    }
    if (wpu_s1_stream_trace())
        fprintf(stderr, "crc32: %s: backend=sw\n", name);
    printf("%08lx %lu %s\n", (unsigned long)crc, (unsigned long)bytes, name);
    return 0;
}

int main(int argc, char **argv)
{
    a2f_sdk_t sdk;
    a2f_sdk_io_t io;
    int no_offload = 0;
    unsigned lanes = 0u;
    int files = 0;
    int rc = 0;
    int i;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage();
            return 0;
        } else if (strcmp(a, "--no-offload") == 0) {
            no_offload = 1;
        } else if (strcmp(a, "--lanes") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "crc32: --lanes needs 1, 2 or 4\n");
                return 2;
            }
            lanes = (unsigned)atoi(argv[++i]);
            if (lanes != 1u && lanes != 2u && lanes != 4u) {
                fprintf(stderr, "crc32: --lanes must be 1, 2 or 4\n");
                return 2;
            }
        } else if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "crc32: unknown option %s\n", a);
            usage();
            return 2;
        }
    }

    if (a2f_maux_sdk_init(&sdk, &io) != 0) {
        fprintf(stderr, "crc32: SDK init failed\n");
        return 2;
    }
    if (lanes != 0u) {
        (void)a2f_sdk_set_lanes(&sdk, lanes_code(lanes));
    }
    if (no_offload) {
        sdk.offload_disabled = 1u;
    }

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1] != '\0') {
            continue; /* option */
        }
        if (strcmp(a, "-") == 0) {
            rc |= crc_named(&sdk, "-", 0, no_offload);
            files = 1;
        } else {
            int fd = open(a, O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "crc32: %s: cannot open\n", a);
                rc = 1;
            } else {
                rc |= crc_named(&sdk, a, fd, no_offload);
                close(fd);
            }
            files = 1;
        }
    }
    if (!files) {
        rc |= crc_named(&sdk, "-", 0, no_offload);
    }
    return rc;
}
