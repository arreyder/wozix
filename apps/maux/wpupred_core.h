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
 * 0xFFFFFFFF, xorout 0xFFFFFFFF). Since A2-1685 the file path streams
 * 4 KiB windows through the seeded (running-digest) client call: each
 * window is touched (a cheap read scan that drives the A2FPGA observer,
 * which speculates the next window) and its digest is demanded with the
 * running seed, so the result is bit-identical to one welcome CRC32 over
 * the whole contents whether the card is present or not.
 */
#ifndef WPUPRED_CORE_H
#define WPUPRED_CORE_H

#include <stddef.h>
#include <stdint.h>

#include "wpu_e2e_client.h"

#define WPUPRED_BUF_SIZE    16384u /* staging buffer (multi-window, A2-1685) */
#define WPUPRED_WIN_SIZE    4096u  /* predictive prefetch window */
#define WPUPRED_BENCH_DEF   4096u
#define WPUPRED_BENCH_MAX   16384u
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

/* Cheap read scan of one window: the application-side reads the A2FPGA
 * observer classifies as a sustained stride-1 stream, which makes it
 * speculate the NEXT 4 KiB window. The match counter keeps the reads
 * observable (no libc, no volatile barriers needed at -Os in practice,
 * but the loop reads through a volatile pointer to be explicit). */
static uint32_t wpupred_touch(const uint8_t *p, unsigned n)
{
    volatile const uint8_t *v = p;
    uint32_t hits = 0u;
    unsigned i;
    for (i = 0u; i < n; i++) {
        uint8_t b = v[i];
        hits += (b == 0x5Au) ? 1u : 0u;
    }
    return hits;
}

/* Stream `size` bytes of `buf` in WPUPRED_WIN_SIZE windows, chaining the
 * running digest (seed in/out, zlib convention). Each window is touched
 * before its demand so window N+1 is specced while N is consumed. The
 * card path is used whenever the client is ready; the client falls back
 * per window on bypass/absent/timeout. Returns the number of windows
 * that went through the window (0 = pure software). */
static unsigned wpupred_stream_windows(wpu_e2e_client_t *c,
                                       const uint8_t *buf, unsigned size,
                                       uint32_t *seed_io)
{
    unsigned off = 0u;
    unsigned hw = 0u;
    while (off < size) {
        unsigned w = size - off;
        if (w > WPUPRED_WIN_SIZE) {
            w = WPUPRED_WIN_SIZE;
        }
        if (wpu_e2e_client_ready(c)) {
            (void)wpupred_touch(buf + off, w);
            if (wpu_e2e_client_crc32_buf_seeded(c, buf + off, (uint16_t)w,
                                                *seed_io, seed_io) != 0) {
                return hw; /* should not happen */
            }
            hw += c->hw_used ? 1u : 0u;
        } else {
            *seed_io = wpu_e2e_client_sw_crc32_seeded(buf + off, (uint16_t)w,
                                                      *seed_io);
        }
        off += w;
    }
    return hw;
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

/* CRC32 of one open file. Files are streamed in WPUPRED_WIN_SIZE
 * windows (multi-window predictive prefetch when the card is ready);
 * every path returns the standard IEEE CRC32. Returns 0 ok, -1 on bad
 * arguments, -2 on a read error. *path_hw is nonzero only when every
 * window went through the hardware window. */
static int wpupred_crc_file(wpu_e2e_client_t *c,
                            const wpupred_file_ops_t *ops, void *ctx, int fd,
                            uint8_t *buf, unsigned cap, uint32_t *crc_out,
                            uint8_t *path_hw)
{
    uint32_t seed = 0u;
    unsigned hw = 0u;
    int n;

    if (c == 0 || ops == 0 || ops->read == 0 || buf == 0 || crc_out == 0 ||
        cap < WPUPRED_WIN_SIZE) {
        return -1;
    }
    for (;;) {
        n = ops->read(ctx, fd, buf, cap);
        if (n < 0) {
            return -2;
        }
        if (n == 0) {
            break;
        }
        hw += wpupred_stream_windows(c, buf, (unsigned)n, &seed);
    }
    *crc_out = seed; /* empty file: 0, the standard CRC32 of nothing */
    if (path_hw != 0) {
        *path_hw = (hw != 0u) ? 1u : 0u;
    }
    return 0;
}

/* CRC32 of a synthetic buffer of `size` bytes (pattern seed 0xA21670).
 * Up to WPUPRED_WIN_SIZE uses the one-shot client call; larger buffers
 * stream the same 4 KiB windows as the file path. Returns 0 ok, -1 on
 * bad arguments. */
static int wpupred_bench(wpu_e2e_client_t *c, unsigned size, uint8_t *buf,
                         unsigned cap, uint32_t *crc_out, uint8_t *path_hw)
{
    uint32_t seed = 0u;
    unsigned hw;

    if (c == 0 || buf == 0 || crc_out == 0 || size == 0u || size > cap ||
        cap < WPUPRED_WIN_SIZE || size > 0xFFFFu) {
        return -1;
    }
    wpupred_fill_pattern(buf, size, 0xA21670u);
    if (size <= WPUPRED_WIN_SIZE) {
        if (wpu_e2e_client_crc32_buf(c, buf, (uint16_t)size, &seed) != 0) {
            return -1;
        }
        hw = c->hw_used ? 1u : 0u;
    } else {
        hw = wpupred_stream_windows(c, buf, size, &seed);
    }
    *crc_out = seed;
    if (path_hw != 0) {
        *path_hw = (hw != 0u) ? 1u : 0u;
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
