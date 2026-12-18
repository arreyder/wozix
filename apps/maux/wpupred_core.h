/*
 * wpupred_core.h -- pure logic for /bin/wpupred (A2-1670, GitHub #21).
 *
 * The CLI, the deterministic synthetic buffer and the file CRC32 flow
 * over the portable wpu_e2e_client. No libc and no guest-only calls
 * live here: apps/maux/wpupred.c supplies the window IO callbacks,
 * getenv() and the file descriptors, so the same header is compiled
 * into the host unit test with a fake window and a fake file source.
 *
 * CRC32 convention: the standard IEEE reflected CRC32 (init
 * 0xFFFFFFFF, xorout 0xFFFFFFFF). The streaming update keeps the raw
 * state so a large file is bit-identical to one wpu_e2e_client_sw_crc32
 * over the whole contents; a file that fits WPUPRED_BUF_SIZE goes
 * through the client (hardware when the card is present), a larger one
 * streams in software because the window demand is single-shot.
 */
#ifndef WPUPRED_CORE_H
#define WPUPRED_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_e2e_client.h"

#define WPUPRED_BUF_SIZE    4096u
#define WPUPRED_BENCH_DEF   4096u
#define WPUPRED_BENCH_MAX   8192u
#define WPUPRED_MAX_FILES   16

typedef struct {
    uint8_t help;
    uint8_t no_offload;
    uint8_t bench;
    uint16_t bench_size;
    const char *files[WPUPRED_MAX_FILES];
    int nfiles;
} wpupred_args_t;

/* Local string equality (no libc). */
static int wpupred_streq(const char *a, const char *b)
{
    if (a == 0 || b == 0) {
        return 0;
    }
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (*a == *b) ? 1 : 0;
}

/* Parse argv. Returns 0 ok, -1 on a usage error (unknown flag, missing
 * target, bad/oversized size, too many files). -h/--help short-circuits
 * with help=1. */
static int wpupred_parse(int argc, char **argv, wpupred_args_t *a)
{
    int i;

    if (a == 0) {
        return -1;
    }
    a->help = 0u;
    a->no_offload = 0u;
    a->bench = 0u;
    a->bench_size = WPUPRED_BENCH_DEF;
    a->nfiles = 0;
    for (i = 1; i < argc; i++) {
        const char *s = argv[i];
        if (s == 0 || s[0] == '\0') {
            return -1;
        }
        if (s[0] == '-' && s[1] != '\0') {
            if (wpupred_streq(s, "-h") || wpupred_streq(s, "--help")) {
                a->help = 1u;
                return 0;
            }
            if (wpupred_streq(s, "--no-offload")) {
                a->no_offload = 1u;
                continue;
            }
            if (wpupred_streq(s, "--bench")) {
                a->bench = 1u;
                if (i + 1 < argc && argv[i + 1][0] >= '0' &&
                    argv[i + 1][0] <= '9') {
                    unsigned v = 0u;
                    const char *p = argv[++i];
                    while (*p >= '0' && *p <= '9') {
                        v = v * 10u + (unsigned)(*p - '0');
                        if (v > WPUPRED_BENCH_MAX) {
                            return -1;
                        }
                        p++;
                    }
                    if (*p != '\0' || v == 0u) {
                        return -1;
                    }
                    a->bench_size = (uint16_t)v;
                }
                continue;
            }
            return -1;
        }
        if (a->nfiles >= WPUPRED_MAX_FILES) {
            return -1;
        }
        a->files[a->nfiles++] = s;
    }
    if (a->help == 0u && a->bench == 0u && a->nfiles == 0) {
        return -1;
    }
    return 0;
}

/* Raw CRC32 state update (init 0xFFFFFFFF, finalize ^0xFFFFFFFF). The
 * byte-at-a-time recurrence is the same one wpu_e2e_client_sw_crc32
 * uses, so chunked and one-shot values agree. */
static uint32_t wpupred_crc32_update(uint32_t state, const uint8_t *p,
                                     unsigned n)
{
    unsigned i;
    if (p == 0) {
        return state;
    }
    for (i = 0u; i < n; i++) {
        uint8_t k;
        state ^= p[i];
        for (k = 0u; k < 8u; k++) {
            state = (state >> 1) ^
                    (0xEDB88320u & (uint32_t)(0u - (state & 1u)));
        }
    }
    return state;
}

/* Deterministic synthetic buffer: same bytes on the host and on the
 * 65C02 (32-bit unsigned arithmetic both sides). */
static void wpupred_fill_pattern(uint8_t *buf, unsigned len, uint32_t seed)
{
    uint32_t x = seed * 2654435761u + 12345u;
    unsigned i;
    if (buf == 0) {
        return;
    }
    for (i = 0u; i < len; i++) {
        x = x * 1103515245u + 12345u;
        buf[i] = (uint8_t)(x >> 16);
    }
}

/* Minimal file source the caller injects. read() returns bytes read, 0
 * at EOF, -1 on error (as maux read(2)). close() may be NULL. */
typedef struct {
    int (*read)(void *ctx, int fd, uint8_t *buf, unsigned len);
    int (*close)(void *ctx, int fd);
} wpupred_file_ops_t;

/* CRC32 of one open file. Files that fit `cap` go through the client
 * (hardware when ready); longer files stream in software. Returns 0 ok,
 * -1 on bad arguments, -2 on a read error. *path_hw is 1 only when the
 * hardware window computed the whole result. */
static int wpupred_crc_file(wpu_e2e_client_t *c,
                            const wpupred_file_ops_t *ops, void *ctx, int fd,
                            uint8_t *buf, unsigned cap, uint32_t *crc_out,
                            uint8_t *path_hw)
{
    int n;

    if (c == 0 || ops == 0 || ops->read == 0 || buf == 0 || crc_out == 0 ||
        cap == 0u || cap > 0xFFFFu) {
        return -1;
    }
    n = ops->read(ctx, fd, buf, cap);
    if (n < 0) {
        return -2;
    }
    if (n == 0) {
        *crc_out = 0u; /* standard CRC32 of the empty file */
        if (path_hw != 0) {
            *path_hw = 0u;
        }
        return 0;
    }
    if ((unsigned)n < cap) {
        if (wpu_e2e_client_crc32_buf(c, buf, (uint16_t)n, crc_out) != 0) {
            return -1;
        }
        if (path_hw != 0) {
            *path_hw = c->hw_used;
        }
        return 0;
    }
    {
        uint32_t state = 0xFFFFFFFFu;
        state = wpupred_crc32_update(state, buf, (unsigned)n);
        for (;;) {
            n = ops->read(ctx, fd, buf, cap);
            if (n < 0) {
                return -2;
            }
            if (n == 0) {
                break;
            }
            state = wpupred_crc32_update(state, buf, (unsigned)n);
        }
        *crc_out = state ^ 0xFFFFFFFFu;
        if (path_hw != 0) {
            *path_hw = 0u;
        }
    }
    return 0;
}

/* CRC32 of a synthetic buffer of `size` bytes (pattern seed 0xA21670).
 * Returns 0 ok, -1 on bad arguments. */
static int wpupred_bench(wpu_e2e_client_t *c, unsigned size, uint8_t *buf,
                         unsigned cap, uint32_t *crc_out, uint8_t *path_hw)
{
    if (c == 0 || buf == 0 || crc_out == 0 || size == 0u || size > cap ||
        size > 0xFFFFu) {
        return -1;
    }
    wpupred_fill_pattern(buf, size, 0xA21670u);
    if (wpu_e2e_client_crc32_buf(c, buf, (uint16_t)size, crc_out) != 0) {
        return -1;
    }
    if (path_hw != 0) {
        *path_hw = c->hw_used;
    }
    return 0;
}

/* "hw" (window), "hw-cached" (precomputed cache) or "sw". */
static const char *wpupred_path_name(const wpu_e2e_client_t *c,
                                     uint8_t path_hw)
{
    if (path_hw == 0u) {
        return "sw";
    }
    return (c != 0 && c->last_cached) ? "hw-cached" : "hw";
}

#endif /* WPUPRED_CORE_H */
