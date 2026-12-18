/*
 * HOST unit tests for the /bin/wpupred core (A2-1670).
 *
 * A fake WPU window answers the client's E2E-CRC32 demand from a local
 * buffer, with modes for an absent card, a never-ready window and the
 * bypass environment; a fake file source feeds the file path. The core
 * must return the standard CRC32 for the CLI, the bench pattern and
 * whole/chunked files, keep the hardware and software paths identical,
 * and fall back cleanly.
 */
#include <stdio.h>
#include <string.h>

#include "wpu_e2e_client.h"
#include "wpupred_core.h"

static int checks;
static int fails;

#define CHECK(cond, msg)                                                  \
    do {                                                                  \
        checks++;                                                         \
        if (!(cond)) {                                                    \
            fails++;                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));        \
        }                                                                 \
    } while (0)

typedef struct {
    uint8_t regs[16];
    uint8_t mem[65536];
    int absent;
    int never_ready;
    const char *env_no;
    const char *env_off;
    unsigned demands;
} dev_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    int error;
} fsrc_t;

static dev_t D;
static wpu_e2e_client_t C;
static wpu_e2e_client_io_t IO;
static fsrc_t F;

static uint8_t io_rd(void *ctx, uint8_t off)
{
    dev_t *d = (dev_t *)ctx;
    if (off == WPU_E2E_REG_ID) {
        return d->absent ? 0x00u : WPU_E2E_ID_VALUE;
    }
    return d->regs[off];
}

static void io_wr(void *ctx, uint8_t off, uint8_t val)
{
    dev_t *d = (dev_t *)ctx;
    if (off == WPU_E2E_REG_CTRL && (val & WPU_E2E_CTRL_START) &&
        (val & 0x0Fu) == WPU_E2E_OP_CRC32) {
        uint16_t addr = (uint16_t)(d->regs[WPU_E2E_REG_A0] |
                                   ((uint16_t)d->regs[WPU_E2E_REG_A0 + 1] << 8));
        uint16_t len = (uint16_t)(d->regs[WPU_E2E_REG_B0] |
                                  ((uint16_t)d->regs[WPU_E2E_REG_B0 + 1] << 8));
        uint32_t crc = wpu_e2e_client_sw_crc32(&d->mem[addr], len);
        d->demands++;
        d->regs[WPU_E2E_REG_R0] = (uint8_t)(crc & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 1] = (uint8_t)((crc >> 8) & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 2] = (uint8_t)((crc >> 16) & 0xFFu);
        d->regs[WPU_E2E_REG_R0 + 3] = (uint8_t)((crc >> 24) & 0xFFu);
        if (!d->never_ready) {
            d->regs[WPU_E2E_REG_STATUS] = WPU_E2E_STATUS_READY;
        }
        d->regs[WPU_E2E_REG_CTRL] = (uint8_t)(WPU_E2E_CTRL_CACHED | 0x0Au);
        return;
    }
    d->regs[off] = val;
}

static const char *io_getenv(void *ctx, const char *name)
{
    dev_t *d = (dev_t *)ctx;
    if (strcmp(name, "WOZIX_NO_OFFLOAD") == 0) {
        return d->env_no;
    }
    if (strcmp(name, "WOZIX_OFFLOAD") == 0) {
        return d->env_off;
    }
    return NULL;
}

static uint8_t io_peek(void *ctx, uint16_t addr)
{
    return ((dev_t *)ctx)->mem[addr];
}

static uint16_t io_addr_of(void *ctx, const void *p)
{
    return (uint16_t)((const uint8_t *)p - ((dev_t *)ctx)->mem);
}

static void reset_dev(void)
{
    unsigned i;
    memset(&D, 0, sizeof(D));
    memset(&C, 0, sizeof(C));
    memset(&F, 0, sizeof(F));
    for (i = 0u; i < 65536u; i++) {
        D.mem[i] = (uint8_t)(0x33u + (uint8_t)(i * 11u) + (uint8_t)(i >> 8));
    }
    IO.ctx = &D;
    IO.rd = io_rd;
    IO.wr = io_wr;
    IO.getenv = io_getenv;
    IO.peek = io_peek;
    IO.addr_of = io_addr_of;
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "client init");
}

static int fs_read(void *ctx, int fd, uint8_t *buf, unsigned len)
{
    fsrc_t *f = (fsrc_t *)ctx;
    size_t n = f->len - f->pos;
    (void)fd;
    if (f->error) {
        return -1;
    }
    if (n > len) {
        n = len;
    }
    if (n != 0u) {
        memcpy(buf, f->data + f->pos, n);
        f->pos += n;
    }
    return (int)n;
}

static int fs_close(void *ctx, int fd)
{
    (void)ctx;
    (void)fd;
    return 0;
}

static const wpupred_file_ops_t FOPS = { fs_read, fs_close };

static void test_crc_identity(void)
{
    static const char *s = "123456789";
    uint32_t st = 0xFFFFFFFFu;
    uint8_t chunk;

    st = wpupred_crc32_update(st, (const uint8_t *)s, 9u);
    CHECK((st ^ 0xFFFFFFFFu) == 0xCBF43926u, "update identity vector");
    CHECK(wpu_e2e_client_sw_crc32((const uint8_t *)s, 9u) == 0xCBF43926u,
          "client sw identity vector");
    st = 0xFFFFFFFFu;
    for (chunk = 0u; chunk < 3u; chunk++) {
        st = wpupred_crc32_update(st, (const uint8_t *)s + chunk * 3u, 3u);
    }
    CHECK((st ^ 0xFFFFFFFFu) == 0xCBF43926u, "chunked update identity");
}

static void test_parse(void)
{
    wpupred_args_t a;
    char *help[] = { (char *)"wpupred", (char *)"-h" };
    char *help2[] = { (char *)"wpupred", (char *)"--help" };
    char *bench[] = { (char *)"wpupred", (char *)"--bench" };
    char *bench5[] = { (char *)"wpupred", (char *)"--bench", (char *)"512" };
    char *bench0[] = { (char *)"wpupred", (char *)"--bench", (char *)"0" };
    char *benchx[] = { (char *)"wpupred", (char *)"--bench", (char *)"99999" };
    char *benchnz[] = { (char *)"wpupred", (char *)"--bench", (char *)"8x" };
    char *files[] = { (char *)"wpupred", (char *)"--no-offload",
                      (char *)"a.txt", (char *)"b.bin" };
    char *bad[] = { (char *)"wpupred", (char *)"-x" };
    char *none[] = { (char *)"wpupred" };
    char *many[2 + WPUPRED_MAX_FILES + 1];
    int i;

    CHECK(wpupred_parse(2, help, &a) == 0 && a.help == 1u, "-h help");
    CHECK(wpupred_parse(2, help2, &a) == 0 && a.help == 1u, "--help");
    CHECK(wpupred_parse(2, bench, &a) == 0 && a.bench == 1u &&
          a.bench_size == WPUPRED_BENCH_DEF, "--bench default size");
    CHECK(wpupred_parse(3, bench5, &a) == 0 && a.bench_size == 512u,
          "--bench 512");
    CHECK(wpupred_parse(3, bench0, &a) != 0, "--bench 0 rejected");
    CHECK(wpupred_parse(3, benchx, &a) != 0, "--bench too large rejected");
    CHECK(wpupred_parse(3, benchnz, &a) != 0, "--bench junk rejected");
    CHECK(wpupred_parse(4, files, &a) == 0 && a.no_offload == 1u &&
          a.nfiles == 2 && strcmp(a.files[1], "b.bin") == 0,
          "files + --no-offload");
    CHECK(wpupred_parse(2, bad, &a) != 0, "unknown flag rejected");
    CHECK(wpupred_parse(1, none, &a) != 0, "no target rejected");
    many[0] = (char *)"wpupred";
    many[1] = (char *)"--bench";
    for (i = 0; i < WPUPRED_MAX_FILES + 1; i++) {
        many[2 + i] = (char *)"f";
    }
    CHECK(wpupred_parse(2 + WPUPRED_MAX_FILES + 1, many, &a) != 0,
          "too many files rejected");
    CHECK(wpupred_parse(2, help, NULL) != 0, "NULL args rejected");
}

static void test_bench(void)
{
    uint8_t *buf = &D.mem[0x2000];
    uint32_t crc = 0u;
    uint32_t want;
    uint8_t pw = 9u;

    reset_dev();
    CHECK(wpupred_bench(&C, 1024u, buf, WPUPRED_BUF_SIZE, &crc, &pw) == 0,
          "bench ok");
    wpupred_fill_pattern(buf, 1024u, 0xA21670u);
    want = wpu_e2e_client_sw_crc32(buf, 1024u);
    CHECK(crc == want, "bench crc matches the software oracle");
    CHECK(pw == 1u && D.demands == 1u, "bench used the window");
    CHECK(strcmp(wpupred_path_name(&C, pw), "hw-cached") == 0,
          "path name hw-cached");

    /* bypass environment forces software with no window traffic */
    D.env_no = "1";
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit with bypass");
    CHECK(wpu_e2e_client_ready(&C) == 0, "bypass not ready");
    D.demands = 0u;
    CHECK(wpupred_bench(&C, 512u, buf, WPUPRED_BUF_SIZE, &crc, &pw) == 0,
          "bench bypass ok");
    CHECK(pw == 0u && D.demands == 0u, "bench bypass is software, no demand");

    /* an absent card falls back too */
    D.env_no = NULL;
    D.absent = 1;
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit absent");
    CHECK(wpupred_bench(&C, 256u, buf, WPUPRED_BUF_SIZE, &crc, &pw) == 0,
          "bench absent ok");
    CHECK(pw == 0u, "bench absent is software");

    /* --no-offload is the same forced bypass */
    D.absent = 0;
    memset(&C, 0, sizeof(C));
    CHECK(wpu_e2e_client_init(&C, &IO) == 0, "reinit no-offload");
    C.bypass = 1u;
    CHECK(wpupred_bench(&C, 256u, buf, WPUPRED_BUF_SIZE, &crc, &pw) == 0,
          "bench no-offload ok");
    CHECK(pw == 0u, "bench no-offload is software");

    reset_dev();
    CHECK(wpupred_bench(&C, 0u, buf, WPUPRED_BUF_SIZE, &crc, &pw) != 0,
          "bench size 0 rejected");
    CHECK(wpupred_bench(&C, WPUPRED_BUF_SIZE + 1u, buf, WPUPRED_BUF_SIZE,
                        &crc, &pw) != 0, "bench over cap rejected");
    CHECK(wpupred_bench(NULL, 16u, buf, WPUPRED_BUF_SIZE, &crc, &pw) != 0,
          "bench NULL client rejected");
}

static void test_file(void)
{
    static uint8_t data[10000];
    uint8_t *buf = &D.mem[0x1000];
    uint32_t crc = 0u;
    uint32_t want;
    uint8_t pw = 9u;
    unsigned i;

    for (i = 0u; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i * 7u + (i >> 4));
    }

    /* a file that fits the buffer: hardware path, exact value in the
     * window memory after the read */
    reset_dev();
    F.data = data;
    F.len = 1000u;
    F.pos = 0u;
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) == 0, "small file ok");
    want = wpu_e2e_client_sw_crc32(data, 1000u);
    CHECK(crc == want, "small file crc");
    CHECK(pw == 1u && D.demands == 1u, "small file used the window");
    CHECK(memcmp(buf, data, 1000u) == 0, "small file read back");

    /* exactly one buffer: streamed software, still the exact value */
    reset_dev();
    F.data = data;
    F.len = WPUPRED_BUF_SIZE;
    F.pos = 0u;
    D.demands = 0u;
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) == 0, "4 KiB file ok");
    CHECK(crc == wpu_e2e_client_sw_crc32(data, WPUPRED_BUF_SIZE),
          "4 KiB file crc");
    CHECK(pw == 0u && D.demands == 0u, "4 KiB file streamed in software");

    /* larger than one buffer: many chunks */
    reset_dev();
    F.data = data;
    F.len = sizeof(data);
    F.pos = 0u;
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) == 0, "large file ok");
    CHECK(crc == wpu_e2e_client_sw_crc32(data, (uint16_t)sizeof(data)),
          "large file crc matches the one-shot oracle");
    CHECK(pw == 0u && F.pos == sizeof(data), "large file fully consumed");

    /* empty file is the standard zero */
    reset_dev();
    F.data = data;
    F.len = 0u;
    F.pos = 0u;
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) == 0, "empty file ok");
    CHECK(crc == 0u && pw == 0u, "empty file crc zero");

    /* a read error surfaces as -2 */
    reset_dev();
    F.data = data;
    F.len = 100u;
    F.pos = 0u;
    F.error = 1;
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) == -2, "read error surfaces");
    F.error = 0;

    CHECK(wpupred_crc_file(NULL, &FOPS, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) != 0, "NULL client rejected");
    CHECK(wpupred_crc_file(&C, NULL, &F, 1, buf, WPUPRED_BUF_SIZE, &crc,
                           &pw) != 0, "NULL ops rejected");
    CHECK(wpupred_crc_file(&C, &FOPS, &F, 1, NULL, WPUPRED_BUF_SIZE, &crc,
                           &pw) != 0, "NULL buffer rejected");
}

static void test_timeout_fallback(void)
{
    uint8_t *buf = &D.mem[0x3000];
    uint32_t crc = 0u;
    uint32_t want;
    uint8_t pw = 9u;

    reset_dev();
    D.never_ready = 1;
    wpupred_fill_pattern(buf, 512u, 0xA21670u);
    want = wpu_e2e_client_sw_crc32(buf, 512u);
    CHECK(wpupred_bench(&C, 512u, buf, WPUPRED_BUF_SIZE, &crc, &pw) == 0,
          "bench timeout ok");
    CHECK(crc == want && pw == 0u, "bench timeout falls back with same value");
    CHECK(C.last_polls == WPU_E2E_CLIENT_POLL_LIMIT,
          "timeout consumed the full poll budget");
}

int main(void)
{
    test_crc_identity();
    test_parse();
    test_bench();
    test_file();
    test_timeout_fallback();
    printf("wpupred: %d checks, %d failures\n", checks, fails);
    return fails == 0 ? 0 : 1;
}
