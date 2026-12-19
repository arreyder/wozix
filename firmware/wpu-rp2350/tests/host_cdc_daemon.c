/* host_cdc_daemon.c — A2-1905 host twin of pico/main.c.
 *
 * Runs the real USB-CDC framed device stack (wpu_usb_cdc + wpu_proto +
 * wpu_rp2350_bridge + the wpu-runtime verifier/VM) against a PTY master
 * (or a real character device with `device`), so a bench client can drive
 * PING/CAPS/ECHO and module LOAD/EXEC/REPLACE/UNLOAD over exactly the
 * bytes a Pico 2 WH exchanges on /dev/ttyACM*.
 *
 * Modes:
 *   host_cdc_daemon pty    [--seconds N]   # create a PTY pair, print path
 *   host_cdc_daemon device <path> [--seconds N]
 *   host_cdc_daemon emit-modules <dir>     # write the four demo .wpu images
 *
 * Machine-readable stdout:
 *   MODE pty
 *   PTY /dev/pts/N
 *   READY
 *   STATS in=<n> out=<n> rx_overflow=<n> tx_backpressure=<n>
 *
 * The module builders below are the A2-1865 (streaming CRC-32 scanner +
 * same-id replacement) and A2-1870 (length-aware reducer, bounded
 * byte-scanner) host-module builders, ported unchanged in image format so
 * the demo exercises the same verified images the firmware test suites do.
 *
 * Host-only, no dynamic allocation, no hardware access.
 */
#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "wpu_mod.h"
#include "wpu_rp2350_bridge.h"
#include "wpu_usb_cdc.h"

static volatile sig_atomic_t g_stop;

static void on_term(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* --- module image builder (A2-1865/A2-1870 image format) ----------------- */
typedef struct {
    uint8_t b[1024];
    size_t n;
} codebuf_t;

static void emit(codebuf_t *c, uint8_t op)
{
    c->b[c->n++] = op;
}

static void emit32(codebuf_t *c, uint32_t v)
{
    c->b[c->n++] = (uint8_t)(v & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 8) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 16) & 0xffu);
    c->b[c->n++] = (uint8_t)((v >> 24) & 0xffu);
}

static void emit_imm(codebuf_t *c, uint8_t op, uint32_t v)
{
    emit(c, op);
    emit32(c, v);
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static size_t build(uint8_t *mod, uint32_t id, const uint8_t *code,
                    size_t code_len, const wpu_import_t *imps, uint32_t nimp,
                    uint32_t caps, uint32_t mem_ceiling, uint32_t fuel)
{
    size_t off = WPU_HEADER_LEN;
    uint32_t i;

    memset(mod, 0, WPU_HEADER_LEN);
    put32(mod + 0, WPU_MAGIC);
    put16(mod + 4, (uint16_t)WPU_VERSION);
    put16(mod + 6, (uint16_t)WPU_HEADER_LEN);
    put32(mod + 8, id);
    put16(mod + 12, (uint16_t)code_len);
    put16(mod + 14, 0u);
    put32(mod + 16, mem_ceiling);
    put32(mod + 20, 8u); /* stack_ceiling */
    put32(mod + 24, fuel);
    put32(mod + 28, caps);
    put32(mod + 32, 0u); /* entrypoint */
    put32(mod + 36, wpu_crc32(code, code_len));
    put32(mod + 40, nimp);
    for (i = 0u; i < nimp; i++) {
        put32(mod + off, imps[i].host_id);
        put32(mod + off + 4u, imps[i].required_cap);
        off += WPU_IMPORT_LEN;
    }
    memcpy(mod + off, code, code_len);
    return off + code_len;
}

#define MOD_SCRC_ID 0xA207u /* streaming CRC-32 scanner (+ same-id replace) */
#define MOD_LSUM_ID 0xA205u /* length-aware reducer (sum) */
#define MOD_SCAN_ID 0xA208u /* bounded byte-scanner (count nonzero bytes) */

static size_t mod_crc32(uint8_t *out)
{
    static const wpu_import_t imp[] = {
        {WPU_HOST_CRC32, WPU_CAP_CRC32},
        {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}
    };
    codebuf_t c;

    c.n = 0u;
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_CRC32);
    emit(&c, WPU_OP_RET);
    return build(out, MOD_SCRC_ID, c.b, c.n, imp, 2u,
                 WPU_CAP_CRC32 | WPU_CAP_INPUT_LEN, 4096u, 100000u);
}

static size_t mod_crc32_len(uint8_t *out)
{
    static const wpu_import_t imp[] = {{WPU_HOST_INPUT_LEN,
                                        WPU_CAP_INPUT_LEN}};
    codebuf_t c;

    c.n = 0u;
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
    emit(&c, WPU_OP_RET);
    return build(out, MOD_SCRC_ID, c.b, c.n, imp, 1u, WPU_CAP_INPUT_LEN,
                 4096u, 100000u);
}

static size_t mod_reducer(uint8_t *out)
{
    static const wpu_import_t imp[] = {
        {WPU_HOST_REDUCE_SUM, WPU_CAP_REDUCE},
        {WPU_HOST_INPUT_LEN, WPU_CAP_INPUT_LEN}
    };
    codebuf_t c;

    c.n = 0u;
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_REDUCE_SUM);
    emit(&c, WPU_OP_RET);
    return build(out, MOD_LSUM_ID, c.b, c.n, imp, 2u,
                 WPU_CAP_REDUCE | WPU_CAP_INPUT_LEN, 4096u, 100000u);
}

/* Bounded byte-scanner: count of nonzero bytes over mem[0..INPUT_LEN).
 * Scratch lives above the 4 KiB input window (ceiling 8 KiB). */
static size_t mod_scanner(uint8_t *out)
{
    static const wpu_import_t imp[] = {{WPU_HOST_INPUT_LEN,
                                        WPU_CAP_INPUT_LEN}};
    codebuf_t c;
    size_t p_done, p_skip, p_loop, l_loop, l_skip, l_done;

    c.n = 0u;
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_CALL_HOST, WPU_HOST_INPUT_LEN);
    emit_imm(&c, WPU_OP_PUSH, 4096); /* r = input length */
    emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_PUSH, 4100); /* i = 0 */
    emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_PUSH, 0);
    emit_imm(&c, WPU_OP_PUSH, 4104); /* c = 0 */
    emit(&c, WPU_OP_STORE32);
    l_loop = c.n;
    emit_imm(&c, WPU_OP_PUSH, 4100); /* i */
    emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 4096); /* r */
    emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_LT);
    emit_imm(&c, WPU_OP_JZ, 0);
    p_done = c.n - 4u;
    emit_imm(&c, WPU_OP_PUSH, 4100);
    emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_LOAD8);
    emit_imm(&c, WPU_OP_JZ, 0);
    p_skip = c.n - 4u;
    emit_imm(&c, WPU_OP_PUSH, 4104); /* c + 1 */
    emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1);
    emit(&c, WPU_OP_ADD);
    emit_imm(&c, WPU_OP_PUSH, 4104);
    emit(&c, WPU_OP_STORE32);
    l_skip = c.n;
    emit_imm(&c, WPU_OP_PUSH, 4100); /* i + 1 */
    emit(&c, WPU_OP_LOAD32);
    emit_imm(&c, WPU_OP_PUSH, 1);
    emit(&c, WPU_OP_ADD);
    emit_imm(&c, WPU_OP_PUSH, 4100);
    emit(&c, WPU_OP_STORE32);
    emit_imm(&c, WPU_OP_JMP, 0);
    p_loop = c.n - 4u;
    l_done = c.n;
    emit_imm(&c, WPU_OP_PUSH, 4104); /* return c */
    emit(&c, WPU_OP_LOAD32);
    emit(&c, WPU_OP_RET);
    put32(c.b + p_done, (uint32_t)l_done);
    put32(c.b + p_skip, (uint32_t)l_skip);
    put32(c.b + p_loop, (uint32_t)l_loop);
    return build(out, MOD_SCAN_ID, c.b, c.n, imp, 1u, WPU_CAP_INPUT_LEN,
                 8192u, 100000u);
}

static int emit_modules(const char *dir)
{
    static const struct {
        const char *name;
        size_t (*fn)(uint8_t *);
        uint32_t id;
    } mods[] = {
        {"crc32", mod_crc32, MOD_SCRC_ID},
        {"crc32_len", mod_crc32_len, MOD_SCRC_ID},
        {"reducer", mod_reducer, MOD_LSUM_ID},
        {"scanner", mod_scanner, MOD_SCAN_ID}
    };
    uint8_t img[4096];
    size_t i;

    for (i = 0u; i < sizeof mods / sizeof mods[0]; i++) {
        char path[512];
        size_t n = mods[i].fn(img);
        FILE *f;

        if (snprintf(path, sizeof path, "%s/%s.wpu", dir, mods[i].name) >=
            (int)sizeof path) {
            return -1;
        }
        f = fopen(path, "wb");
        if (f == NULL || fwrite(img, 1u, n, f) != n || fclose(f) != 0) {
            if (f != NULL) {
                fclose(f);
            }
            fprintf(stderr, "emit-modules: cannot write %s\n", path);
            return -1;
        }
        printf("MODULE %s %08x %zu\n", mods[i].name, mods[i].id, n);
    }
    return 0;
}

/* --- PTY / device plumbing ------------------------------------------------ */
static int make_pty(char *path, size_t cap)
{
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    const char *name;

    if (m < 0) {
        return -1;
    }
    if (grantpt(m) != 0 || unlockpt(m) != 0) {
        close(m);
        return -1;
    }
    name = ptsname(m);
    if (name == NULL || snprintf(path, cap, "%s", name) >= (int)cap) {
        close(m);
        return -1;
    }
    return m;
}

static int set_raw(int fd)
{
    struct termios t;

    if (tcgetattr(fd, &t) != 0) {
        return -1;
    }
    cfmakeraw(&t);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    return tcsetattr(fd, TCSANOW, &t);
}

static int write_all(int fd, const uint8_t *p, size_t n)
{
    while (n > 0u) {
        ssize_t w = write(fd, p, n);

        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static wpu_usb_cdc_t g_usb;
static wpu_bridge_t g_bridge;
static uint8_t g_arena[WPU_MEM_MAX];

static int pump(int fd, int seconds)
{
    uint8_t in[1024], out[256];
    time_t deadline = time(NULL) + (time_t)seconds;

    if (wpu_usb_cdc_init(&g_usb, wpu_board_a2pico2()) != 0) {
        fprintf(stderr, "daemon: wpu_usb_cdc_init failed\n");
        return 1;
    }
    wpu_bridge_init(&g_bridge, g_arena, sizeof g_arena, 0u);
    if (wpu_bridge_attach(&g_bridge, wpu_usb_cdc_proto(&g_usb)) != 0) {
        fprintf(stderr, "daemon: wpu_bridge_attach failed\n");
        return 1;
    }
    printf("READY\n");
    fflush(stdout);

    while (!g_stop && time(NULL) < deadline) {
        struct pollfd pf = {fd, POLLIN, 0};
        int pr = poll(&pf, 1, 100);

        if (pr > 0 && (pf.revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            ssize_t n = read(fd, in, sizeof in);

            if (n > 0) {
                size_t off = 0u;

                while (off < (size_t)n && !g_stop) {
                    uint16_t got = wpu_usb_cdc_rx(&g_usb, in + off,
                                                  (uint16_t)((size_t)n - off));

                    if (got > 0u) {
                        off += got;
                    }
                    for (;;) {
                        uint16_t m = wpu_usb_cdc_poll(&g_usb, out,
                                                      sizeof out);

                        if (m == 0u) {
                            break;
                        }
                        if (write_all(fd, out, m) != 0) {
                            g_stop = 1;
                            break;
                        }
                    }
                    if (got == 0u) {
                        break; /* RX genuinely full: retry next poll round */
                    }
                }
            }
        }
        for (;;) {
            uint16_t m = wpu_usb_cdc_poll(&g_usb, out, sizeof out);

            if (m == 0u) {
                break;
            }
            if (write_all(fd, out, m) != 0) {
                g_stop = 1;
                break;
            }
        }
    }
    printf("STATS in=%lu out=%lu rx_overflow=%lu tx_backpressure=%lu\n",
           (unsigned long)g_usb.stats.bytes_in,
           (unsigned long)g_usb.stats.bytes_out,
           (unsigned long)g_usb.stats.rx_overflows,
           (unsigned long)g_usb.stats.tx_backpressure);
    fflush(stdout);
    return 0;
}

int main(int argc, char **argv)
{
    const char *mode;
    int seconds = 300;
    int fd, rc;

    if (argc < 2) {
        fprintf(stderr, "usage: %s pty|device <path>|emit-modules <dir> "
                        "[--seconds N]\n", argv[0]);
        return 2;
    }
    mode = argv[1];
    for (int i = 2; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--seconds") == 0) {
            seconds = atoi(argv[++i]);
        }
    }

    if (strcmp(mode, "emit-modules") == 0) {
        if (argc < 3) {
            return 2;
        }
        return emit_modules(argv[2]) == 0 ? 0 : 1;
    }

    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGPIPE, SIG_IGN);

    if (strcmp(mode, "pty") == 0) {
        char path[256];

        fd = make_pty(path, sizeof path);
        if (fd < 0) {
            fprintf(stderr, "daemon: PTY allocation failed\n");
            return 1;
        }
        (void)set_raw(fd);
        printf("MODE pty\nPTY %s\n", path);
    } else if (strcmp(mode, "device") == 0) {
        if (argc < 3) {
            return 2;
        }
        fd = open(argv[2], O_RDWR | O_NOCTTY);
        if (fd < 0) {
            fprintf(stderr, "daemon: cannot open %s: %s\n", argv[2],
                    strerror(errno));
            return 1;
        }
        (void)set_raw(fd);
        printf("MODE device\nDEVICE %s\n", argv[2]);
    } else {
        fprintf(stderr, "daemon: unknown mode %s\n", mode);
        return 2;
    }

    fflush(stdout);
    rc = pump(fd, seconds);
    close(fd);
    return rc;
}
